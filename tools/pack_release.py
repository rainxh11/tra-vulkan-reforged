"""Build the release's block-compressed archive with Opus-backed audio extents."""

import argparse
from collections import defaultdict, deque
from compression import zstd
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
from hashlib import sha256
import json
from pathlib import Path
from struct import Struct, pack, unpack_from
from tempfile import TemporaryDirectory

from audit_audio import drm_wave_sections, ima_frames, mul_header
from bigfile import BLOCK_SIZE, VOLUME_SIZE, read_bigfile


HEADER = Struct("<8s4I4Q")
BLOCK = Struct("<QI")
CLIP = Struct("<QIIII")
SPAN = Struct("<QIII")


def mul_spans(data, channels):
    offset = 0x800
    frames = 0
    while offset + 16 <= len(data):
        kind, size = unpack_from("<II", data, offset)
        end = offset + 16 + size
        if end > len(data):
            raise ValueError("Invalid MUL block extent")
        if kind == 0 and size:
            length, = unpack_from("<I", data, offset + 16)
            if length != size - 16 or not ima_frames(data[offset + 32:end], channels):
                raise ValueError("Invalid MUL audio block")
            yield offset + 32, length, frames
            frames += length // (36 * channels) * 64
        offset = end
    if any(data[offset:]):
        raise ValueError("Unexpected nonempty MUL tail")


def drm_sections(data):
    count, = unpack_from("<I", data, 4)
    offset = 8 + count * 20
    for index in range(count):
        header = data[8 + index * 20:28 + index * 20]
        size, kind, _, packed, _, _ = unpack_from("<IBxHIII", header)
        start = offset + (packed >> 8) * 8
        end = start + size
        if end > len(data):
            raise ValueError("DRM resource exceeds entry size")
        yield index, kind, header, data[offset:start], data[start:end]
        offset = end
    if offset != len(data):
        raise ValueError("DRM entry has trailing data")


def hd_sources(reference, parts, entries):
    """Match a texture pack by hash and specialisation, and verify texture-only edits."""
    originals, original_parts = read_bigfile(reference)
    groups = defaultdict(deque)
    for entry in originals:
        groups[entry.name_hash, entry.spec_mask].append(entry)
    matched = {}
    replacements = 0
    changed_members = 0
    with ExitStack() as stack:
        handles = [{i: stack.enter_context(path.open("rb")) for i, path in source.items()}
                   for source in (original_parts, parts)]

        def read(entry, files):
            volume, offset = entry.location
            files[volume].seek(offset)
            result = files[volume].read(entry.size)
            if len(result) != entry.size:
                raise ValueError(f"Short read for {entry.filename}")
            return result

        for entry in entries:
            group = groups[entry.name_hash, entry.spec_mask]
            if not group:
                raise ValueError(f"No original asset matches {entry.filename}")
            original = group.popleft()
            matched[entry.ordinal] = original.filename
            before, after = read(original, handles[0]), read(entry, handles[1])
            if before == after:
                continue
            if not (before.startswith(b"\x0e\0\0\0") and after.startswith(b"\x0e\0\0\0")):
                raise ValueError(f"Nontexture asset changed: {entry.filename}")
            changed_members += 1
            for left, right in zip(drm_sections(before), drm_sections(after), strict=True):
                if left == right:
                    continue
                _, kind, header, relocations, texture = left
                _, revised_kind, revised_header, revised_relocations, revised_texture = right
                if (kind != 5 or revised_kind != kind or header[4:] != revised_header[4:]
                        or relocations != revised_relocations or not texture.startswith(b"PCD9")
                        or not revised_texture.startswith(b"PCD9")):
                    raise ValueError(f"Nontexture section changed: {entry.filename}:{left[0]}")
                replacements += 1
    if any(groups.values()) or not replacements:
        raise ValueError("The texture pack is missing original assets or contains no replacements")
    print(f"Verified {replacements} texture replacements in {changed_members} matching assets", flush=True)
    return matched


def inventory(first, extracted, opus, reference=None):
    entries, parts = read_bigfile(first)
    matched = hd_sources(reference, parts, entries) if reference else {}
    manifest = json.loads((opus / "manifest.json").read_bytes())
    references = defaultdict(list)
    for row in manifest["archive_audio"]:
        references[row["entry"]].append(row)
    clips = []
    clip_ids = {}
    spans = {}

    def clip(row):
        path = row["file"]
        signature = (path, row["rate"], row["channels"], row["frames"])
        if signature not in clip_ids:
            clip_ids[signature] = len(clips)
            clips.append((opus / path, *signature[1:]))
        return clip_ids[signature]

    with ExitStack() as stack:
        source_parts = ({i: stack.enter_context(path.open("rb")) for i, path in parts.items()}
                        if reference else {})
        for entry in entries:
            name = matched.get(entry.ordinal, entry.filename)
            rows = references.pop(name, [])
            if not rows:
                continue
            if reference:
                volume, offset = entry.location
                stream = source_parts[volume]
                stream.seek(offset)
                source = stream.read(entry.size)
            else:
                source = (extracted / entry.filename).read_bytes()
            collect_spans(entry, rows, source, clip, spans, reference is not None)
    if references:
        raise ValueError("The audio manifest contains unknown archive entries")
    spans = [(position, *details) for position, details in sorted(spans.items())]
    if any(left[0] + left[1] > right[0] for left, right in zip(spans, spans[1:])):
        raise ValueError("Overlapping audio extents")
    return parts, clips, spans


def collect_spans(entry, rows, source, clip, spans, remapped):
    if len(source) != entry.size:
        raise ValueError(f"Source size changed for {entry.filename}")
    base = entry.sector * 2048
    if "section" in rows[0]:
        sections = {index: (offset, size) for index, offset, size in drm_wave_sections(source)}
        for row in rows:
            offset, size = sections.pop(row["section"])
            if ((not remapped and offset != row["offset"])
                    or sha256(source[offset:offset + size]).hexdigest() != Path(row["file"]).stem):
                raise ValueError(f"Source bank identity changed for {entry.filename}")
            key = base + offset + 12
            value = (size - 12, clip(row), 0)
            if spans.setdefault(key, value) != value:
                raise ValueError(f"Conflicting audio references for {entry.filename}")
        if sections:
            raise ValueError(f"Unmapped audio sections in {entry.filename}")
    else:
        row, = rows
        if sha256(source).hexdigest() != row["source_sha256"] or mul_header(source) is None:
            raise ValueError(f"Source MUL identity changed for {entry.filename}")
        identity = clip(row)
        for offset, length, sample in mul_spans(source, row["channels"]):
            key = base + offset
            value = (length, identity, sample)
            if spans.setdefault(key, value) != value:
                raise ValueError(f"Conflicting MUL references for {entry.filename}")


def iter_blocks(parts, lengths, spans):
    cursor = 0
    for index, length in enumerate(lengths):
        with parts[index].open("rb") as source:
            for local in range(0, VOLUME_SIZE, BLOCK_SIZE):
                base = index * VOLUME_SIZE + local
                end = base + BLOCK_SIZE
                block = bytearray(source.read(min(BLOCK_SIZE, max(0, length - local))))
                block.extend(bytes(BLOCK_SIZE - len(block)))
                while cursor < len(spans) and spans[cursor][0] < end:
                    start, size, _, _ = spans[cursor]
                    left, right = max(start, base), min(start + size, end)
                    if right > left:
                        block[left - base:right - base] = bytes(right - left)
                    if start + size > end:
                        break
                    cursor += 1
                yield block
    if cursor != len(spans):
        raise ValueError("Audio extent outside the input volumes")


def compress_block(block):
    return zstd.compress(block, options={
        zstd.CompressionParameter.compression_level: 5,
        zstd.CompressionParameter.checksum_flag: 1,
    })


def write_archive(target, parts, clips, spans, logical_sizes=None, workers=1):
    lengths = [parts[index].stat().st_size for index in range(len(parts))]
    frames = []
    audio = []
    with target.open("xb") as output, ThreadPoolExecutor(max_workers=workers) as pool:
        output.write(bytes(HEADER.size))
        for index, compressed in enumerate(pool.map(compress_block, iter_blocks(parts, lengths, spans),
                                                    buffersize=workers * 2), 1):
            frames.append((output.tell(), len(compressed)))
            output.write(compressed)
            if index % (VOLUME_SIZE // BLOCK_SIZE) == 0:
                print(f"Packed volume {index // (VOLUME_SIZE // BLOCK_SIZE) - 1:03d}", flush=True)
        for path, rate, channels, samples in clips:
            payload = path.read_bytes()
            if not payload.startswith(b"OggS"):
                raise ValueError(f"Invalid Opus file {path}")
            audio.append((output.tell(), len(payload), rate, channels, samples))
            output.write(payload)
        size_index = output.tell()
        output.write(pack(f"<{len(lengths)}I", *(logical_sizes if logical_sizes is not None else lengths)))
        block_index = output.tell()
        output.write(b"".join(BLOCK.pack(*frame) for frame in frames))
        clip_index = output.tell()
        output.write(b"".join(CLIP.pack(*clip) for clip in audio))
        span_index = output.tell()
        output.write(b"".join(SPAN.pack(*span) for span in spans))
        output.seek(0)
        output.write(HEADER.pack(b"TRAZREL1", BLOCK_SIZE, len(lengths), len(clips), len(spans),
                                 size_index, block_index, clip_index, span_index))
    print(f"{len(frames):,} Zstandard blocks, {len(audio):,} Opus streams, {len(spans):,} replaced audio extents")


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("first_volume", type=Path)
    cli.add_argument("extracted", type=Path)
    cli.add_argument("opus", type=Path)
    cli.add_argument("destination", type=Path)
    cli.add_argument("--reference-volume", type=Path, help="Original volume for validating a texture-only pack")
    args = cli.parse_args()
    if args.destination.exists():
        raise FileExistsError(args.destination)
    parts, clips, spans = inventory(args.first_volume, args.extracted, args.opus, args.reference_volume)
    with TemporaryDirectory(dir=args.destination.parent, prefix=".release-") as temporary:
        archive = Path(temporary) / args.destination.name
        write_archive(archive, parts, clips, spans)
        archive.rename(args.destination)
