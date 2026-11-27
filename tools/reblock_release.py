"""Recompress a TRA release archive while preserving its virtual files and Opus spans."""

import argparse
from compression import zstd
from concurrent.futures import ThreadPoolExecutor
from os import link
from pathlib import Path
from tempfile import TemporaryDirectory

from bigfile import VOLUME_SIZE, read_exact
from pack_release import BLOCK, CLIP, HEADER, SPAN


def reblock(source, destination, block_size, level, workers):
    with source.open("rb") as stream:
        magic, old_size, volumes, clips, spans, sizes_at, blocks_at, clips_at, spans_at = (
            HEADER.unpack(read_exact(stream, HEADER.size))
        )
        if magic != b"TRAZREL1" or old_size not in (262144, 524288, 1048576, 2097152):
            raise ValueError("Unsupported TRA release archive")
        stream.seek(sizes_at)
        sizes = read_exact(stream, 4 * volumes)
        stream.seek(blocks_at)
        blocks = list(BLOCK.iter_unpack(read_exact(stream, BLOCK.size * volumes * (VOLUME_SIZE // old_size))))
        stream.seek(clips_at)
        clip_records = list(CLIP.iter_unpack(read_exact(stream, CLIP.size * clips)))
        stream.seek(spans_at)
        span_data = read_exact(stream, SPAN.size * spans)

        chunk_size = max(old_size, block_size)
        old_blocks_per_chunk = chunk_size // old_size

        def compressed_chunks():
            for index in range(0, len(blocks), old_blocks_per_chunk):
                chunk = []
                for offset, length in blocks[index:index + old_blocks_per_chunk]:
                    stream.seek(offset)
                    chunk.append(read_exact(stream, length))
                yield chunk

        def transcode(chunk):
            plain = [zstd.decompress(frame) for frame in chunk]
            if any(len(frame) != old_size for frame in plain):
                raise ValueError("Archive block expanded to an unexpected size")
            data = b"".join(plain)
            options = {
                zstd.CompressionParameter.compression_level: level,
                zstd.CompressionParameter.checksum_flag: 1,
            }
            return [zstd.compress(data[start:start + block_size], options=options)
                    for start in range(0, len(data), block_size)]

        with (TemporaryDirectory(dir=destination.parent, prefix=".reblock-") as temporary):
            candidate = Path(temporary) / destination.name
            with candidate.open("xb") as output, ThreadPoolExecutor(max_workers=workers) as pool:
                output.write(bytes(HEADER.size))
                records = []
                for chunk in pool.map(transcode, compressed_chunks(), buffersize=2 * workers):
                    for block in chunk:
                        records.append(BLOCK.pack(output.tell(), len(block)))
                        output.write(block)
                    if len(records) % (10 * (VOLUME_SIZE // block_size)) == 0:
                        print(f"Recompressed {len(records) * block_size // VOLUME_SIZE}/{volumes} volumes",
                              flush=True)
                new_clips = []
                for offset, length, rate, channels, frames in clip_records:
                    stream.seek(offset)
                    new_clips.append(CLIP.pack(output.tell(), length, rate, channels, frames))
                    output.write(read_exact(stream, length))
                index_offsets = []
                for table in (sizes, b"".join(records), b"".join(new_clips), span_data):
                    index_offsets.append(output.tell())
                    output.write(table)
                output.seek(0)
                output.write(HEADER.pack(magic, block_size, volumes, clips, spans, *index_offsets))
            link(candidate, destination)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("destination", type=Path)
    parser.add_argument("--block-kib", type=int, choices=(256, 512, 1024, 2048), required=True)
    parser.add_argument("--level", type=int, choices=range(1, 23), required=True)
    parser.add_argument("--workers", type=int, default=4)
    args = parser.parse_args()
    if args.destination.exists():
        raise FileExistsError(args.destination)
    reblock(args.source, args.destination, args.block_kib * 1024, args.level, args.workers)
