"""Decode extracted Anniversary audio and write deduplicated Ogg Opus files."""

import argparse
from _ctypes import FreeLibrary
from concurrent.futures import ThreadPoolExecutor
import ctypes as ct
from hashlib import sha256
import json
from pathlib import Path
from struct import unpack_from
import subprocess
from tempfile import TemporaryDirectory

from audit_audio import drm_wave_sections, ima_frames, mul_blocks, mul_header, pcm_riff_offsets


def compile_decoder(directory):
    library = directory / "tra-ima.dll"
    subprocess.run([
        "clang", "-O3", "-Wall", "-Wextra", "-Werror", "-shared", "-nostdlib",
        "-fuse-ld=lld", "-Wl,/noentry", "-o", str(library),
        str(Path(__file__).with_name("tra_ima.c")),
    ], check=True)
    module = ct.CDLL(str(library))
    decode = module.tra_decode_ima
    decode.argtypes = [ct.c_char_p, ct.c_size_t, ct.c_size_t, ct.c_void_p]
    decode.restype = None
    return module, decode


def decode_blocks(blocks, channels, decode):
    pcm = bytearray()
    for block in blocks:
        frames = len(block) // (36 * channels)
        output = ct.create_string_buffer(frames * 64 * channels * 2)
        decode(block, frames, channels, output)
        pcm.extend(output.raw)
    return pcm


def inventory(source):
    references = []
    tasks = {}
    for path in sorted(source.glob("*.bin")):
        data = path.read_bytes()
        if data.startswith(b"\x0e\0\0\0"):
            for index, offset, size in drm_wave_sections(data):
                rate, loop, declared = unpack_from("<3I", data, offset)
                payload = data[offset + 12:offset + size]
                if not ima_frames(payload, 1):
                    raise ValueError(f"Unknown sound format in {path.name}:{index}")
                frames = len(payload) // 36 * 64
                if declared not in (0, frames):
                    raise ValueError(f"Unexpected sample count in {path.name}:{index}")
                identity = sha256(data[offset:offset + size]).hexdigest()
                target = f"banks/{identity}.opus"
                row = dict(entry=path.name, section=index, offset=offset, file=target, rate=rate,
                           channels=1, frames=frames, declared_frames=declared, source_loop_field=loop)
                references.append(row)
                tasks.setdefault(target, (path, row))
        else:
            header = mul_header(data)
            if header is not None:
                rate, loop, declared, channels = header
                available = sum(len(block) // (36 * channels) * 64
                                for block in mul_blocks(data, channels, declared))
                if not available:
                    raise ValueError(f"MUL has no decodable audio in {path.name}")
                identity = sha256(data).hexdigest()
                target = f"streams/{path.stem}.opus"
                row = dict(entry=path.name, file=target, rate=rate, channels=channels,
                           frames=min(available, declared), declared_frames=declared,
                           loop_start=None if loop == 0xFFFFFFFF else loop, source_sha256=identity)
                references.append(row)
                tasks[target] = (path, row)
        if any(pcm_riff_offsets(data)):
            raise ValueError(f"PCM WAVE detected in {path.name} and needs an encoder path")
    return references, tasks


def inspect_opus(path, channels, frames=None, rate=None):
    data = path.read_bytes()
    cursor = 0
    sequence = 0
    final = False
    while cursor < len(data):
        if data[cursor:cursor + 5] != b"OggS\x00" or final:
            raise ValueError(f"Invalid Ogg page in {path.name}")
        flags, granule, serial, number = unpack_from("<BQII", data, cursor + 5)
        segments = data[cursor + 26]
        body = cursor + 27 + segments
        end = body + sum(data[cursor + 27:body])
        if end > len(data) or number != sequence:
            raise ValueError(f"Invalid Ogg page extent or sequence in {path.name}")
        if sequence == 0:
            stream_serial = serial
            if data[body:body + 8] != b"OpusHead" or data[body + 9] != channels or not flags & 2:
                raise ValueError(f"Invalid Opus header or channel count in {path.name}")
            preskip, = unpack_from("<H", data, body + 10)
        if serial != stream_serial:
            raise ValueError(f"Unexpected second logical stream in {path.name}")
        final = bool(flags & 4)
        cursor = end
        sequence += 1
    if not final or granule <= preskip:
        raise ValueError(f"Missing audio or final Ogg page in {path.name}")
    output_frames = granule - preskip
    if frames is not None and abs(output_frames * rate - frames * 48000) > 2 * rate:
        raise ValueError(f"Opus duration mismatch in {path.name}")
    return output_frames


def encode_task(task, directory, decode):
    source, row = task
    channels = row["channels"]
    target = directory / row["file"]
    if target.exists():
        inspect_opus(target, channels, row["frames"], row["rate"])
        return
    data = source.read_bytes()
    if "section" in row:
        offset = row["offset"] + 12
        blocks = [data[offset:offset + 36 * row["frames"] // 64]]
    else:
        blocks = mul_blocks(data, channels, row["declared_frames"])
    pcm = decode_blocks(blocks, channels, decode)
    length = row["frames"] * channels * 2
    if len(pcm) < length:
        raise ValueError(f"Short PCM decode for {source.name}")
    del pcm[length:]
    command = [
        "ffmpeg", "-nostdin", "-hide_banner", "-loglevel", "error", "-xerror",
        "-filter_threads", "1", "-f", "s16le", "-ar", str(row["rate"]),
        "-ch_layout", f"{channels}C", "-i", "pipe:0", "-ar", "48000",
        "-c:a", "libopus", "-b:a", str(channels * 64000), "-vbr", "on",
        "-mapping_family", "255" if channels > 2 else "0",
    ]
    temporary = target.with_suffix(".part")
    subprocess.run(command + ["-f", "opus", "-y", str(temporary)], input=pcm, check=True)
    inspect_opus(temporary, channels, row["frames"], row["rate"])
    temporary.replace(target)


def encode_movies(game, directory):
    rows = []
    silent = []
    for source in sorted(game.glob("*.bik")):
        command = ["ffprobe", "-v", "error", "-select_streams", "a", "-show_streams", "-of", "json", str(source)]
        tracks = json.loads(subprocess.check_output(command))["streams"]
        if not tracks:
            silent.append(source.name)
        for track in tracks:
            name = f"movies/{source.stem}-track-{track['index']}.opus"
            target = directory / name
            if not target.exists():
                temporary = target.with_suffix(".part")
                subprocess.run([
                    "ffmpeg", "-nostdin", "-hide_banner", "-loglevel", "error", "-xerror",
                    "-i", str(source), "-map", f"0:{track['index']}", "-c:a", "libopus",
                    "-b:a", str(64000 * track["channels"]), "-ar", "48000", "-f", "opus",
                    "-y", str(temporary),
                ], check=True)
                inspect_opus(temporary, track["channels"])
                temporary.replace(target)
            frames = inspect_opus(target, track["channels"])
            rows.append(dict(entry=source.name, stream=track["index"], file=name,
                             channels=track["channels"], source_codec=track["codec_name"],
                             opus_frames=frames))
    return rows, silent


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("extracted", type=Path)
    parser.add_argument("game", type=Path)
    parser.add_argument("destination", type=Path)
    parser.add_argument("--workers", type=int, default=6)
    args = parser.parse_args()
    references, tasks = inventory(args.extracted)
    if not tasks:
        raise ValueError("No extracted audio found")
    for folder in ("banks", "streams", "movies"):
        (args.destination / folder).mkdir(parents=True, exist_ok=True)
    print(f"Queued {len(tasks):,} files for {len(references):,} archive references", flush=True)
    with TemporaryDirectory(prefix="tra-ima-") as temporary:
        module, decode = compile_decoder(Path(temporary))
        try:
            with ThreadPoolExecutor(args.workers) as pool:
                results = pool.map(lambda task: encode_task(task, args.destination, decode),
                                   tasks.values(), buffersize=args.workers * 2)
                for index, _ in enumerate(results, start=1):
                    if index % 200 == 0 or index == len(tasks):
                        print(f"{index:,}/{len(tasks):,} archive files encoded and checked", flush=True)
        finally:
            # Release the Windows DLL before TemporaryDirectory removes it.
            FreeLibrary(module._handle)
    movies, silent = encode_movies(args.game, args.destination)
    manifest = {"archive_audio": references, "movie_audio": movies, "movies_without_audio": silent}
    path = args.destination / "manifest.json"
    temporary = path.with_suffix(".tmp")
    temporary.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    temporary.replace(path)
    print(f"Finished {len(tasks):,} archive files and {len(movies)} movie tracks", flush=True)


if __name__ == "__main__":
    main()
