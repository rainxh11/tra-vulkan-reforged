"""Inventory PCM WAVE, MUL streams, MUS controls and WAVE sound bank sections."""

import argparse
from collections import Counter
import json
from pathlib import Path
from struct import unpack_from


def mul_header(data):
    if len(data) < 0x820:
        return None
    rate, loop, samples, channels, *reserved = unpack_from("<8I", data)
    gain, next_gain = unpack_from("<2f", data, 0x38)
    if not (8000 <= rate <= 48000 and 1 <= channels <= 8 and samples
            and not any(reserved) and (1 <= gain <= 3000 or next_gain == 1)):
        return None
    return rate, loop, samples, channels


def mul_blocks(data, channels, samples):
    position = 0x800
    remaining = samples
    while position + 16 <= len(data) and remaining > 0:
        kind, block_size = unpack_from("<2I", data, position)
        end = position + 16 + block_size
        if not block_size or end > len(data):
            raise ValueError(f"Invalid MUL block at {position:#x}")
        if kind == 0:
            payload = data[position + 32:end]
            expected, = unpack_from("<I", data, position + 16)
            if len(payload) != expected or not ima_frames(payload, channels):
                raise ValueError(f"Invalid MUL audio payload at {position:#x}")
            yield payload
            remaining -= len(payload) // (36 * channels) * 64
        position = end


def mul(data):
    header = mul_header(data)
    if header is None:
        return None
    _, _, samples, channels = header
    try:
        frames = sum(len(block) // (36 * channels) for block in mul_blocks(data, channels, samples))
    except ValueError:
        return "mul_unconfirmed"
    if not frames:
        return "mul_unconfirmed"
    return "mul_ima_adpcm" if frames * 64 >= samples else "mul_ima_adpcm_short"


def ima_frames(payload, channels):
    return (bool(payload) and not len(payload) % (36 * channels)
            and max(payload[2::36]) <= 88 and not any(payload[3::36]))


def drm_wave_sections(data):
    if len(data) < 8:
        raise ValueError("Truncated DRM header")
    count, = unpack_from("<I", data, 4)
    offset = 8 + 20 * count
    if offset > len(data):
        raise ValueError("Truncated DRM section table")
    for index in range(count):
        size, kind, _, packed, _, _ = unpack_from("<IBxHIII", data, 8 + 20 * index)
        offset += (packed >> 8) * 8
        end = offset + size
        if end > len(data):
            raise ValueError("DRM section exceeds the source file")
        if kind == 6:
            yield index, offset, size
        offset = end
    if offset != len(data):
        raise ValueError("Trailing data after DRM sections")


def drm_waves(data):
    for _, offset, size in drm_wave_sections(data):
        samples, = unpack_from("<I", data, offset + 8)
        payload = data[offset + 12:offset + size]
        if ima_frames(payload, 1) and samples in (0, len(payload) // 36 * 64):
            yield "drm_wave_ima_adpcm"
        else:
            yield "drm_wave_unconfirmed"


def pcm_riff_offsets(data):
    offset = data.find(b"RIFF")
    while offset >= 0:
        if offset + 12 <= len(data) and data[offset + 8:offset + 12] == b"WAVE":
            end = offset + 8 + unpack_from("<I", data, offset + 4)[0]
            cursor = offset + 12
            pcm = False
            has_samples = False
            while cursor + 8 <= end <= len(data):
                kind, length = unpack_from("<4sI", data, cursor)
                body = cursor + 8
                if body + length > end:
                    break
                if kind == b"fmt " and length >= 16:
                    fmt, channels, rate, _, alignment, bits = unpack_from("<HHIIHH", data, body)
                    if fmt == 0xFFFE and length >= 40:
                        subtype = data[body + 24:body + 40]
                        if subtype[4:] == bytes.fromhex("00001000800000aa00389b71"):
                            fmt, = unpack_from("<I", subtype)
                    pcm = fmt in (1, 3) and bool(channels and rate and alignment and bits)
                if kind == b"data" and length:
                    has_samples = True
                cursor = body + length + (length & 1)
            if cursor == end and pcm and has_samples:
                yield offset
        offset = data.find(b"RIFF", offset + 1)


def audit(directory):
    counts = Counter()
    pcm = []
    incomplete = []
    for file in sorted(directory.glob("*.bin")):
        data = file.read_bytes()
        counts["files"] += 1
        if data.startswith(b"Mus!"):
            counts["mus_control_files"] += 1
        elif data.startswith(b"\x0e\0\0\0"):
            counts["drm_containers"] += 1
            counts.update(drm_waves(data))
        else:
            codec = mul(data)
            if codec is not None:
                counts[codec] += 1
                if codec != "mul_ima_adpcm":
                    incomplete.append(file.name)
        pcm.extend({"entry": file.name, "offset": offset} for offset in pcm_riff_offsets(data))
    return {"counts": counts, "mul_with_incomplete_or_unconfirmed_data": incomplete, "pcm_riff": pcm}


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("directory", type=Path)
    print(json.dumps(audit(cli.parse_args().directory), indent=2, sort_keys=True))
