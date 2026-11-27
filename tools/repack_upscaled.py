"""Rebuild the Opus-backed release archive with 4× texture images."""

import argparse
from bisect import bisect_right
from collections import Counter, defaultdict
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
from hashlib import sha256
import json
from pathlib import Path
import shutil
from struct import pack, pack_into, unpack_from
import subprocess
from tempfile import TemporaryDirectory

from PIL import Image

from bigfile import RECORD, VOLUME_SIZE, read_bigfile
from pack_release import drm_sections, inventory, write_archive
from verify_release_archive import verify_parts


def aligned(value, alignment):
    return (value + alignment - 1) // alignment * alignment


def level_size(fmt, width, height):
    if fmt == 21:
        return width * height * 4
    return ((width + 3) // 4) * ((height + 3) // 4) * (8 if fmt == int.from_bytes(b"DXT1", "little") else 16)


def pcd_levels(fmt, width, height, length):
    for level in range(max(width, height).bit_length()):
        length -= level_size(fmt, max(1, width >> level), max(1, height >> level))
        if length == 0:
            return level + 1
        if length < 0:
            break
    raise ValueError("PCD9 has an invalid mip chain")


def encode_texture(task, work, texconv, corrected=None):
    identity, (header, row) = task
    target = work / "encoded" / identity
    input_path = work / "upscaled" / f"{row['image']}.png"
    if corrected is not None and (corrected / input_path.name).is_file():
        input_path = corrected / input_path.name
    width, height = (d * 4 for d in row["dimensions"])
    raw = header.startswith(b"!WAR")
    if raw:
        expected_length = len(header) + width * height * 4
    else:
        fmt, length, _, old_w, old_h = unpack_from("<IIIHH", header, 4)
        old_levels = pcd_levels(fmt, old_w, old_h, length)
        levels = old_levels + 2 if old_levels > 1 else 1
        chain_bytes = sum(level_size(fmt, max(1, width >> i), max(1, height >> i)) for i in range(levels))
        expected_length = len(header) + chain_bytes
    if target.exists():
        if target.stat().st_size != expected_length:
            raise ValueError(f"Cached texture has an invalid length: {target}")
        return
    revised = bytearray(header)
    with TemporaryDirectory(dir=target.parent, prefix=".texture-") as temporary:
        slot = Path(temporary)
        pending = slot / "texture"
        with Image.open(input_path) as input_image:
            if input_image.size != (width, height):
                raise ValueError(f"Incorrect upscaled dimensions in {input_path}")
            if raw:
                pack_into("<I", revised, 8, width * height * 4)
                pack_into("<III", revised, 20, width, height, width * 4)
                pending.write_bytes(revised + input_image.convert("RGBA").tobytes())
            else:
                pack_into("<I", revised, 8, chain_bytes)
                pack_into("<HH", revised, 16, width, height)
                if revised[21]:
                    revised[21] = levels - 1
                with pending.open("xb") as output:
                    output.write(revised)
                    if fmt == 21:
                        image = input_image.convert("RGBA")
                        for i in range(levels):
                            size = (max(1, width >> i), max(1, height >> i))
                            level = image if i == 0 else image.resize(size, Image.Resampling.LANCZOS)
                            output.write(level.tobytes("raw", "BGRA"))
                    else:
                        bc = "BC1_UNORM" if header[4:8] == b"DXT1" else "BC3_UNORM"
                        process = subprocess.run([str(texconv), "-nologo", "-f", bc, "-m", str(levels),
                                                  "-sepalpha", "-o", str(slot), str(input_path)],
                                                 stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
                        if process.returncode:
                            raise ValueError(process.stdout.decode(errors="replace"))
                        with (slot / (input_path.stem + ".dds")).open("rb") as dds:
                            metadata = dds.read(128)
                            if (metadata[:4] != b"DDS " or metadata[84:88] != header[4:8]
                                    or unpack_from("<II", metadata, 12) != (height, width)):
                                raise ValueError(f"Unexpected DDS output for {input_path}")
                            shutil.copyfileobj(dds, output)
        if pending.stat().st_size != expected_length:
            raise ValueError(f"Incorrect encoded size for {input_path}")
        pending.rename(target)


def read_entry(entry, parts):
    volume, position = entry.location
    stream = parts[volume]
    stream.seek(position)
    data = stream.read(entry.size)
    if len(data) != entry.size:
        raise ValueError(f"Cannot read {entry.filename}")
    return data


def texture_headers(entries, parts, work):
    report = json.loads((work / "manifest.json").read_bytes())
    refs = {(row["entry"], row["section"]): row for row in report["references"]}
    headers = {}
    for entry in entries:
        data = read_entry(entry, parts)
        if data.startswith(b"\x0e\0\0\0"):
            textures = ((index, texture, 24) for index, kind, _, _, texture in drm_sections(data) if kind == 5)
        elif data.startswith(b"!WAR"):
            textures = [(None, data, unpack_from("<I", data, 4)[0])]
        else:
            continue
        for index, texture, size in textures:
            row = refs.pop((entry.filename, index))
            identity = sha256(texture).hexdigest()
            if identity != row["source_sha256"]:
                raise ValueError(f"Texture inputs changed for {entry.filename}:{index}")
            headers.setdefault(identity, (texture[:size], row))
    if refs:
        raise ValueError("Some texture references were not found")
    return headers


class VolumeWriter:
    def __init__(self, directory):
        self.directory = directory
        self.position = 0
        self.paths = {}
        self.stream = None

    def close(self):
        if self.stream is not None:
            self.stream.close()
            self.stream = None

    def write(self, payload):
        data = memoryview(payload)
        while data:
            volume, local = divmod(self.position, VOLUME_SIZE)
            if volume not in self.paths:
                self.close()
                self.paths[volume] = self.directory / f"bigfile.{volume:03d}"
                self.stream = self.paths[volume].open("xb")
            length = min(VOLUME_SIZE - local, len(data))
            self.stream.write(data[:length])
            self.position += length
            data = data[length:]

    def copy(self, path):
        with path.open("rb") as source:
            while data := source.read(1024 * 1024):
                self.write(data)


def rebuild(entries, parts, old_spans, work, directory, retained_textures):
    texture_dir = work / "encoded"
    writer = VolumeWriter(directory)
    spans_by_entry = defaultdict(list)
    physical_entries = sorted(entries, key=lambda record: record.sector)
    positions = [entry.sector * 2048 for entry in physical_entries]
    for position, length, clip, sample in old_spans:
        block = bisect_right(positions, position) - 1
        record = physical_entries[block]
        offset = position - positions[block]
        if block < 0 or offset + length > record.size:
            raise ValueError("Audio span outside its source asset")
        spans_by_entry[record.ordinal].append((offset, length, clip, sample))

    new_spans = []
    records = []
    volume_end = Counter()
    try:
        writer.write(bytes(4 + 20 * len(entries)))
        for entry in entries:
            writer.write(bytes(aligned(writer.position, 2048) - writer.position))
            start = writer.position
            source = read_entry(entry, parts)
            shifts = []
            if source.startswith(b"\x0e\0\0\0"):
                sections = list(drm_sections(source))
                headers = bytearray(source[:8 + 20 * len(sections)])
                items = []
                original_position = len(headers)
                offset_delta = 0
                for index, kind, _, reloc, data in sections:
                    original_position += len(reloc) + len(data)
                    if kind == 5 and (entry.filename, index) not in retained_textures:
                        target = texture_dir / sha256(data).hexdigest()
                        length = target.stat().st_size
                        offset_delta += length - len(data)
                        shifts.append((original_position, offset_delta))
                        pack_into("<I", headers, 8 + 20 * index, length)
                        items.append((reloc, target))
                    else:
                        items.append((reloc, data))
                writer.write(headers)
                for reloc, payload in items:
                    writer.write(reloc)
                    writer.copy(payload) if isinstance(payload, Path) else writer.write(payload)
            elif source.startswith(b"!WAR") and (entry.filename, None) not in retained_textures:
                writer.copy(texture_dir / sha256(source).hexdigest())
            else:
                writer.write(source)

            changes = [offset for offset, _ in shifts]
            for offset, length, clip, sample in spans_by_entry[entry.ordinal]:
                index = bisect_right(changes, offset) - 1
                delta = shifts[index][1] if index >= 0 else 0
                new_spans.append((start + offset + delta, length, clip, sample))
            size = writer.position - start
            volume = start // VOLUME_SIZE
            volume_end[volume] = max(volume_end[volume], writer.position - volume * VOLUME_SIZE)
            records.append(RECORD.pack(size, start // 2048, entry.spec_mask, 0))
            if (entry.ordinal + 1) % 250 == 0:
                print(f"Rebuilt {entry.ordinal + 1:,}/{len(entries):,} assets", flush=True)
    finally:
        writer.close()
    with writer.paths[0].open("r+b") as first:
        first.write(pack(f"<{len(entries) + 1}I", len(entries), *(e.name_hash for e in entries)))
        first.write(b"".join(records))
    sizes = [max(path.stat().st_size, volume_end[i]) for i, path in writer.paths.items()]
    if len(sizes) > 256 or max(sizes) > 0x40000000:
        raise ValueError("Rebuilt files exceed the x86 adapter's virtual volume limits")
    return writer.paths, sizes, new_spans


def main(args):
    entries, sources = read_bigfile(args.source)
    manifest = json.loads((args.work / "manifest.json").read_bytes())
    retained_textures = set()
    if args.retain_textures:
        selected = json.loads(args.retain_textures.read_bytes())
        retained_textures = {(row["entry"], row["section"]) for row in selected}
        known = {(row["entry"], row["section"]) for row in manifest["references"]}
        if len(retained_textures) != len(selected) or retained_textures - known:
            raise ValueError("The retained texture list contains duplicate or unknown entries")
    with ExitStack() as stack:
        parts = {i: stack.enter_context(path.open("rb")) for i, path in sources.items()}
        headers = texture_headers(entries, parts, args.work)
        (args.work / "encoded").mkdir(exist_ok=True)
        tasks = headers.items()
        if args.encode_ready_only:
            pending = {path.stem for path in (args.work / "pending").glob("*.png")}
            ready = {path.stem for path in (args.work / "upscaled").glob("*.png")} - pending
            tasks = [(key, value) for key, value in tasks
                     if value[1]["image"] in ready and not (args.work / "encoded" / key).exists()]
        with ThreadPoolExecutor(args.workers) as pool:
            for index, _ in enumerate(pool.map(lambda task: encode_texture(task, args.work, args.texconv),
                                               tasks, buffersize=2 * args.workers), 1):
                if index % 100 == 0:
                    print(f"Encoded {index:,}/{len(tasks):,} native texture records in this pass", flush=True)
        if args.encode_ready_only:
            return
        _, clips, audio_spans = inventory(args.source, args.extracted, args.opus, args.reference_volume)
        with TemporaryDirectory(dir=args.work, prefix="rebuilt-volumes-") as virtual:
            volumes, lengths, spans = rebuild(entries, parts, audio_spans, args.work, Path(virtual),
                                              retained_textures)
            print(f"Rebuilt {len(volumes)} virtual volumes, largest logical extent {max(lengths):,} bytes", flush=True)
            with TemporaryDirectory(dir=args.destination.parent, prefix=".texture-archive-") as temporary:
                archive = Path(temporary) / args.destination.name
                write_archive(archive, volumes, clips, spans, logical_sizes=lengths, workers=args.workers)
                report = verify_parts(archive, volumes, clips, spans, logical_sizes=lengths)
                archive.rename(args.destination)
        report.update(texture_payloads_encoded=len(headers), texture_references=manifest["texture_counts"],
                      unique_ai_images=manifest["unique_images"], scale=manifest["scale"],
                      retained_texture_references=len(retained_textures),
                      logical_volume_lengths=lengths)
        (args.work / "repack.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("source", "reference_volume", "extracted", "opus", "work", "texconv", "destination"):
        parser.add_argument(name, type=Path)
    parser.add_argument("--workers", type=int, default=4)
    parser.add_argument("--encode-ready-only", action="store_true")
    parser.add_argument("--retain-textures", type=Path)
    args = parser.parse_args()
    if args.destination.exists():
        raise FileExistsError(args.destination)
    main(args)
