"""Verify the packaged virtual volumes and Opus payloads against their inputs."""

import argparse
from compression import zstd
from hashlib import file_digest
import json
from pathlib import Path
from struct import unpack

from bigfile import BLOCK_SIZE, VOLUME_SIZE
from pack_release import BLOCK, CLIP, HEADER, SPAN, inventory


def verify(archive, source, extracted, opus, reference):
    parts, clips, spans = inventory(source, extracted, opus, reference)
    return verify_parts(archive, parts, clips, spans)


def verify_parts(archive, parts, clips, spans, logical_sizes=None):
    volumes = len(parts)
    total_blocks = volumes * (VOLUME_SIZE // BLOCK_SIZE)
    with archive.open("rb") as stream:
        magic, block_size, count, clip_count, span_count, sizes_at, blocks_at, clips_at, spans_at = (
            HEADER.unpack(stream.read(HEADER.size))
        )
        if (magic, block_size, count, clip_count, span_count) != (
            b"TRAZREL1", BLOCK_SIZE, volumes, len(clips), len(spans)
        ):
            raise ValueError("Release header does not match the source inventory")
        stream.seek(sizes_at)
        sizes = unpack(f"<{volumes}I", stream.read(4 * volumes))
        expected_sizes = logical_sizes or [parts[index].stat().st_size for index in range(volumes)]
        if list(sizes) != expected_sizes:
            raise ValueError("Virtual volume sizes changed")
        stream.seek(blocks_at)
        blocks = list(BLOCK.iter_unpack(stream.read(total_blocks * BLOCK.size)))
        stream.seek(clips_at)
        recorded_clips = list(CLIP.iter_unpack(stream.read(clip_count * CLIP.size)))
        stream.seek(spans_at)
        if list(SPAN.iter_unpack(stream.read(span_count * SPAN.size))) != spans or stream.read(1):
            raise ValueError("Release audio index differs from the source inventory")

        cursor = 0
        for volume, source_path in parts.items():
            with source_path.open("rb") as original:
                for local in range(0, VOLUME_SIZE, BLOCK_SIZE):
                    start = volume * VOLUME_SIZE + local
                    end = start + BLOCK_SIZE
                    raw = bytearray(original.read(BLOCK_SIZE))
                    raw.extend(bytes(BLOCK_SIZE - len(raw)))
                    while cursor < len(spans) and spans[cursor][0] < end:
                        audio_start, length, _, _ = spans[cursor]
                        left, right = max(start, audio_start), min(end, audio_start + length)
                        raw[left - start:right - start] = bytes(right - left)
                        if audio_start + length > end:
                            break
                        cursor += 1
                    address, length = blocks[start // BLOCK_SIZE]
                    stream.seek(address)
                    if raw != zstd.decompress(stream.read(length)):
                        raise ValueError(f"Archive block differs from volume {volume:03d} at {local:#x}")
            if (volume + 1) % 5 == 0:
                print(f"Verified {volume + 1} volumes", flush=True)
        if cursor != len(spans):
            raise ValueError("Audio spans extend past the final volume")
        for (offset, length, rate, channels, frames), (original, r, c, f) in zip(
            recorded_clips, clips, strict=True
        ):
            stream.seek(offset)
            if (rate, channels, frames) != (r, c, f) or stream.read(length) != original.read_bytes():
                raise ValueError(f"Opus payload is different for {original.name}")
        stream.seek(0)
        digest = file_digest(stream, "sha256").hexdigest()
    return dict(volumes_verified=volumes, zstd_blocks_verified=total_blocks, opus_files_verified=len(clips),
                replaced_adpcm_spans=len(spans), archive_bytes=archive.stat().st_size, archive_sha256=digest)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archive", type=Path)
    parser.add_argument("source", type=Path)
    parser.add_argument("extracted", type=Path)
    parser.add_argument("opus", type=Path)
    parser.add_argument("report", type=Path)
    parser.add_argument("--reference-volume", type=Path)
    args = parser.parse_args()
    result = verify(args.archive, args.source, args.extracted, args.opus, args.reference_volume)
    report = json.dumps(result, indent=2) + "\n"
    args.report.write_text(report, encoding="utf-8")
    print(report, end="")
