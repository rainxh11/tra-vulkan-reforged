"""Extract Anniversary Bigfile entries and pack them into an indexed Zstd archive."""

import argparse
from collections import Counter
from contextlib import ExitStack
from dataclasses import asdict, dataclass
from hashlib import sha256
import json
from pathlib import Path
from struct import Struct, iter_unpack
from tempfile import TemporaryDirectory

from compression import zstd


SECTOR_SIZE = 2048
VOLUME_SIZE = 0x9600000
RECORD = Struct("<IIIi")
BLOCK_SIZE = 1024 * 1024
HEADER = Struct("<8sI")
FOOTER = Struct("<8sQQ32s")
MAGIC = b"TRAZST01"
INDEX_MAGIC = b"TRAZIDX1"
MAX_INDEX = 64 * 1024 * 1024


@dataclass(frozen=True)
class Entry:
    ordinal: int
    name_hash: int
    size: int
    sector: int
    spec_mask: int
    compressed_size: int

    @property
    def filename(self):
        return f"{self.ordinal:05d}-{self.name_hash:08x}-{self.spec_mask:08x}.bin"

    @property
    def location(self):
        return divmod(self.sector * SECTOR_SIZE, VOLUME_SIZE)


def read_exact(stream, size):
    data = stream.read(size)
    if len(data) != size:
        raise ValueError(f"Unexpected end of {stream.name}")
    return data


def read_bigfile(first_part):
    with first_part.open("rb") as stream:
        count, = Struct("<I").unpack(read_exact(stream, 4))
        if not 0 < count <= (first_part.stat().st_size - 4) // (4 + RECORD.size):
            raise ValueError("Invalid Bigfile allocation table size")
        hashes = iter_unpack("<I", read_exact(stream, count * 4))
        records = RECORD.iter_unpack(read_exact(stream, count * RECORD.size))
        entries = [Entry(i, key, *record) for i, ((key,), record) in
                   enumerate(zip(hashes, records, strict=True))]
    if any(left.name_hash > right.name_hash for left, right in zip(entries, entries[1:])):
        raise ValueError("Bigfile hash table is out of order")
    volumes = {entry.location[0] for entry in entries}
    parts = {volume: first_part.with_suffix(f".{volume:03d}") for volume in sorted(volumes)}
    lengths = {volume: path.stat().st_size for volume, path in parts.items()}
    for entry in entries:
        volume, offset = entry.location
        if entry.compressed_size != 0:
            raise ValueError(f"Compressed source entry {entry.ordinal} is outside this PC layout")
        if offset + entry.size > min(lengths[volume], VOLUME_SIZE):
            raise ValueError(f"Entry {entry.ordinal} exceeds volume {volume}")
        if volume == 0 and offset < 4 + count * (4 + RECORD.size):
            raise ValueError(f"Entry {entry.ordinal} overlaps the allocation table")
    return entries, parts


def extract(first_part, destination):
    entries, parts = read_bigfile(first_part)
    with TemporaryDirectory(dir=destination.parent, prefix=".extract-") as temporary, ExitStack() as stack:
        staging = Path(temporary) / "files"
        staging.mkdir()
        streams = {volume: stack.enter_context(path.open("rb")) for volume, path in parts.items()}
        manifest = []
        for entry in entries:
            volume, offset = entry.location
            source = streams[volume]
            source.seek(offset)
            digest = sha256()
            with (staging / entry.filename).open("xb") as output:
                remaining = entry.size
                while remaining:
                    block = read_exact(source, min(remaining, BLOCK_SIZE))
                    output.write(block)
                    digest.update(block)
                    remaining -= len(block)
            manifest.append({**asdict(entry), "filename": entry.filename, "sha256": digest.hexdigest()})
        (staging / "manifest.json").write_bytes(encode(manifest) + b"\n")
        staging.rename(destination)
    print(f"Extracted {len(entries):,} entries from {len(parts)} volumes")


def encode(value):
    return json.dumps(value, separators=(",", ":"), ensure_ascii=True).encode("ascii")


def pack(source, destination):
    manifest = json.loads((source / "manifest.json").read_bytes())
    if destination.exists():
        raise FileExistsError(destination)
    with TemporaryDirectory(dir=destination.parent, prefix=".pack-") as temporary:
        staged = Path(temporary) / destination.name
        directory = write_archive(source, manifest, staged)
        staged.rename(destination)
    print(f"Packed {len(directory):,} entries into {destination.stat().st_size:,} bytes")


def write_archive(source, manifest, staged):
    with staged.open("xb") as archive:
        archive.write(HEADER.pack(MAGIC, BLOCK_SIZE))
        directory = []
        for ordinal, entry in enumerate(manifest):
            original = Entry(**{field: entry[field] for field in Entry.__dataclass_fields__})
            if original.ordinal != ordinal or entry["filename"] != original.filename:
                raise ValueError(f"Invalid manifest identity for entry {ordinal}")
            if original.size < 0:
                raise ValueError(f"Invalid size for entry {ordinal}")
            blocks = []
            digest = sha256()
            with (source / original.filename).open("rb") as stream:
                for position in range(0, original.size, BLOCK_SIZE):
                    block = read_exact(stream, min(BLOCK_SIZE, original.size - position))
                    frame = zstd.compress(block, options={
                        zstd.CompressionParameter.compression_level: 5,
                        zstd.CompressionParameter.checksum_flag: 1,
                    })
                    blocks.append([archive.tell(), len(frame)])
                    archive.write(frame)
                    digest.update(block)
                if stream.read(1) or digest.hexdigest() != entry["sha256"]:
                    raise ValueError(f"Extracted entry changed: {original.filename}")
            directory.append({**entry, "blocks": blocks})
        index = encode(directory)
        if len(index) > MAX_INDEX:
            raise ValueError("Archive index exceeds the supported size")
        archive.write(index)
        archive.write(FOOTER.pack(INDEX_MAGIC, archive.tell() - len(index), len(index), sha256(index).digest()))
    return directory


def read_index(archive):
    if HEADER.unpack(read_exact(archive, HEADER.size)) != (MAGIC, BLOCK_SIZE):
        raise ValueError("Unsupported TRA Zstd archive header")
    end = archive.seek(0, 2)
    if end < HEADER.size + FOOTER.size:
        raise ValueError("Truncated TRA Zstd archive")
    archive.seek(-FOOTER.size, 2)
    magic, offset, length, digest = FOOTER.unpack(read_exact(archive, FOOTER.size))
    if magic != INDEX_MAGIC or offset < HEADER.size or length > MAX_INDEX or offset + length != end - FOOTER.size:
        raise ValueError("Invalid TRA Zstd archive footer")
    archive.seek(offset)
    index = read_exact(archive, length)
    if sha256(index).digest() != digest:
        raise ValueError("Corrupt archive index")
    directory = json.loads(index)
    if not isinstance(directory, list):
        raise ValueError("Invalid archive directory")
    cursor = HEADER.size
    for ordinal, entry in enumerate(directory):
        identity = Entry(**{field: entry[field] for field in Entry.__dataclass_fields__})
        if identity.ordinal != ordinal or entry["filename"] != identity.filename or identity.size < 0:
            raise ValueError(f"Invalid archive entry {ordinal}")
        if len(entry["blocks"]) != (identity.size + BLOCK_SIZE - 1) // BLOCK_SIZE:
            raise ValueError(f"Invalid block count for entry {ordinal}")
        for position, size in entry["blocks"]:
            if position != cursor or not 0 < size <= BLOCK_SIZE + 8192 or position + size > offset:
                raise ValueError(f"Invalid block extent for entry {ordinal}")
            cursor += size
    if cursor != offset:
        raise ValueError("Unexpected gap before the archive index")
    return directory


def unpack_blocks(archive, entry):
    remaining = entry["size"]
    for offset, length in entry["blocks"]:
        archive.seek(offset)
        frame = read_exact(archive, length)
        expected = min(BLOCK_SIZE, remaining)
        if zstd.get_frame_info(frame).decompressed_size != expected:
            raise ValueError(f"Invalid frame size for entry {entry['ordinal']}")
        decoder = zstd.ZstdDecompressor()
        block = decoder.decompress(frame, max_length=expected + 1)
        if len(block) != expected or not decoder.eof or decoder.unused_data:
            raise ValueError(f"Invalid frame boundaries for entry {entry['ordinal']}")
        yield block
        remaining -= expected


def unpack(path, destination):
    with path.open("rb") as archive, TemporaryDirectory(dir=destination.parent, prefix=".unpack-") as temporary:
        directory = read_index(archive)
        staging = Path(temporary) / "files"
        staging.mkdir()
        for entry in directory:
            digest = sha256()
            with (staging / entry["filename"]).open("xb") as output:
                for block in unpack_blocks(archive, entry):
                    output.write(block)
                    digest.update(block)
            if digest.hexdigest() != entry["sha256"]:
                raise ValueError(f"Archive digest mismatch for entry {entry['ordinal']}")
            del entry["blocks"]
        (staging / "manifest.json").write_bytes(encode(directory) + b"\n")
        staging.rename(destination)
    print(f"Unpacked {len(directory):,} entries")


def verify(path, first_part):
    originals, parts = read_bigfile(first_part)
    with path.open("rb") as archive, ExitStack() as stack:
        directory = read_index(archive)
        streams = {volume: stack.enter_context(part.open("rb")) for volume, part in parts.items()}
        for original, entry in zip(originals, directory, strict=True):
            if any(entry[field] != value for field, value in asdict(original).items()):
                raise ValueError(f"Archive metadata differs from Bigfile entry {original.ordinal}")
            volume, offset = original.location
            source = streams[volume]
            source.seek(offset)
            digest = sha256()
            for block in unpack_blocks(archive, entry):
                if block != read_exact(source, len(block)):
                    raise ValueError(f"Archive payload differs from Bigfile entry {original.ordinal}")
                digest.update(block)
            if digest.hexdigest() != entry["sha256"]:
                raise ValueError(f"Archive digest mismatch for entry {original.ordinal}")
    print(f"Verified {len(originals):,} entries and {sum(entry.size for entry in originals):,} bytes against Bigfile")


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("action", choices=("info", "extract", "pack", "unpack", "verify"))
    cli.add_argument("source", type=Path)
    cli.add_argument("destination", type=Path, nargs="?")
    args = cli.parse_args()
    if args.action == "info":
        if args.destination is not None:
            cli.error("info takes only the first Bigfile volume")
        entries, parts = read_bigfile(args.source)
        counts = Counter(entry.location[0] for entry in entries)
        print(f"{len(entries):,} entries, {len({entry.name_hash for entry in entries}):,} hashes, "
              f"{sum(entry.size for entry in entries):,} payload bytes")
        for volume, path in parts.items():
            print(f"{path.name}: {counts[volume]:,} entries")
    else:
        if args.destination is None:
            cli.error(f"{args.action} requires two paths")
        actions = {"extract": extract, "pack": pack, "unpack": unpack, "verify": verify}
        actions[args.action](args.source, args.destination)


if __name__ == "__main__":
    main()
