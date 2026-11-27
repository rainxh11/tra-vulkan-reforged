"""Export all unique release texture images and run the installed Upscayl model."""

import argparse
from collections import Counter
from contextlib import ExitStack
from hashlib import sha256
from io import BytesIO
import json
from pathlib import Path
from struct import pack, unpack_from
import subprocess

from PIL import Image

from bigfile import read_bigfile
from pack_release import drm_sections


def pcd_image(data):
    format_id, length, palette, width, height = unpack_from("<IIIHH", data, 4)
    if palette or len(data) != 24 + length:
        raise ValueError("Unexpected PCD9 palette or payload size")
    if format_id == 21:
        return Image.frombytes("RGBA", (width, height), data[24:24 + width * height * 4], "raw", "BGRA")
    fourcc = data[4:8]
    if fourcc not in (b"DXT1", b"DXT5"):
        raise ValueError(f"Unsupported PCD9 format {fourcc!r}")
    size = ((width + 3) // 4) * ((height + 3) // 4) * (8 if fourcc == b"DXT1" else 16)
    dds = (b"DDS " + pack("<7I", 124, 0x81007, height, width, size, 0, 1) + bytes(44)
           + pack("<4I", 32, 4, format_id, 0) + bytes(16) + pack("<5I", 0x1000, 0, 0, 0, 0))
    with Image.open(BytesIO(dds + data[24:24 + size])) as image:
        return image.convert("RGBA")


def raw_image(data):
    header, length, _, _, width, height, stride, bits = unpack_from("<8I", data, 4)
    masks = unpack_from("<4I", data, 52)
    if (bits, stride, length, masks) != (32, width * 4, width * height * 4,
                                        (0xFF000000, 0xFF, 0xFF00, 0xFF0000)):
        raise ValueError("Unexpected RAW texture layout")
    if header + length != len(data):
        raise ValueError("Unexpected RAW texture length")
    return Image.frombytes("RGBA", (width, height), data[header:])


def export(first, work):
    entries, volumes = read_bigfile(first)
    target = work / "inputs"
    target.mkdir(parents=True, exist_ok=True)
    refs = []
    unique = {}
    types = Counter()

    def add(entry, section, payload, decode):
        source_hash = sha256(payload).hexdigest()
        record = unique.get(source_hash)
        if record is None:
            image = decode(payload)
            identity = sha256(pack("<II", *image.size) + image.tobytes()).hexdigest()
            image_path = target / f"{identity}.png"
            if not image_path.exists():
                image.save(image_path, compress_level=2)
            record = {"image": identity, "dimensions": image.size}
            unique[source_hash] = record
        refs.append(dict(entry=entry.filename, section=section, source_sha256=source_hash, **record))
        types["RAW" if section is None else "PCD9"] += 1

    with ExitStack() as stack:
        files = {i: stack.enter_context(path.open("rb")) for i, path in volumes.items()}
        for entry in entries:
            volume, offset = entry.location
            files[volume].seek(offset)
            data = files[volume].read(entry.size)
            if data.startswith(b"\x0e\0\0\0"):
                for section, kind, _, _, texture in drm_sections(data):
                    if kind == 5:
                        add(entry, section, texture, pcd_image)
            elif data.startswith(b"!WAR"):
                add(entry, None, data, raw_image)
    images = {row["image"]: row["dimensions"] for row in refs}
    report = dict(scale=4, texture_counts=dict(types), unique_images=len(images),
                  output_pixels=sum(w * h * 16 for w, h in images.values()), references=refs)
    (work / "manifest.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(f"Exported {len(refs):,} texture references, {len(images):,} distinct images "
          f"and {report['output_pixels']:,} requested output pixels", flush=True)


def upscale(work, install, tile, batch_size, model="upscayl-lite-4x", selected=None):
    executable = install / "resources/bin/upscayl-bin.exe"
    models = install / "resources/models"
    target = work / "upscaled"
    target.mkdir(exist_ok=True)
    pending = work / "pending"
    pending.mkdir(exist_ok=True)
    manifest = json.loads((work / "manifest.json").read_bytes())
    dimensions = {row["image"]: row["dimensions"] for row in manifest["references"]}
    if selected is not None:
        if selected - dimensions.keys():
            raise ValueError("Unknown image selected for upscaling")
        dimensions = {name: dimensions[name] for name in sorted(selected)}
    for name in pending.glob("*.png"):
        if name.stem not in dimensions:
            raise ValueError(f"Unrecognized batch file: {name.name}")
        name.unlink()

    def verified(path, size):
        try:
            with Image.open(path) as image:
                if image.size != (size[0] * 4, size[1] * 4):
                    return False
                image.verify()
            return True
        except (FileNotFoundError, OSError, SyntaxError):
            return False

    missing = [name for name, size in dimensions.items() if not verified(target / f"{name}.png", size)]
    for begin in range(0, len(missing), batch_size):
        batch = missing[begin:begin + batch_size]
        for name in batch:
            (pending / f"{name}.png").hardlink_to(work / "inputs" / f"{name}.png")
        with (work / "upscayl.log").open("ab") as log:
            subprocess.run([str(executable), "-i", str(pending), "-o", str(target), "-m", str(models),
                            "-n", model, "-g", "0", "-z", "4", "-s", "4",
                            "-t", str(tile), "-j", "2:2:2", "-f", "png"],
                           stdout=log, stderr=log, check=True)
        for name in batch:
            if not verified(target / f"{name}.png", dimensions[name]):
                raise ValueError(f"Upscayl produced an invalid output for {name}")
            (pending / f"{name}.png").unlink()
        print(f"Verified {min(begin + len(batch), len(missing)) + len(dimensions) - len(missing):,}"
              f"/{len(dimensions):,} 4× AI images", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("work", type=Path)
    parser.add_argument("upscayl", type=Path)
    parser.add_argument("--tile", type=int, default=512)
    parser.add_argument("--batch-size", type=int, default=48)
    args = parser.parse_args()
    args.work.mkdir(parents=True, exist_ok=True)
    if not (args.work / "manifest.json").exists():
        export(args.source, args.work)
    upscale(args.work, args.upscayl, args.tile, args.batch_size)
