"""Build the Bink-free i686 patch for the supplied TRA executable."""

import argparse
from hashlib import sha256
import json
from pathlib import Path
import re
from struct import pack, pack_into, unpack_from
from subprocess import run
from tempfile import TemporaryDirectory

from PIL import Image


SOURCE_SHA256 = "5ca17c3a1e40d12a54392b984aa2df0d2ecfbc65c8eab0f06e361a195525e2ed"
IMAGE_BASE = 0x400000
BINK_ADDRESSES = {
    0x64F2FC: ("Close", 4, [0x418188]),
    0x64F300: ("Wait", 4, [0x417F06]),
    0x64F304: ("DoFrame", 4, [0x417F79]),
    0x64F308: ("CopyToBuffer", 28, [0x417FC7]),
    0x64F30C: ("NextFrame", 4, [0x417FE2]),
    0x64F310: ("SetVolume", 12, [0x417F6C]),
    0x64F314: ("OpenDirectSound", 4, [0x417DCA, 0x417DD4]),
    0x64F318: ("SetSoundSystem", 8, [0x417DDD]),
    0x64F31C: ("Open", 8, [0x417DEA]),
    0x64F320: ("Pause", 8, [0x418245]),
}


def compile_noops(directory):
    obj = directory / "bink_noop.obj"
    source = Path(__file__).with_name("bink_noop.c")
    run(["clang", "-target", "i686-pc-windows-msvc", "-O2", "-c", str(source), "-o", str(obj)], check=True)
    dump = run(["llvm-objdump", "-d", str(obj)], check=True, capture_output=True, text=True).stdout
    binary = directory / "bink_noop.bin"
    run(["llvm-objcopy", f"--dump-section=.text={binary}", str(obj)], check=True)
    code = binary.read_bytes()
    symbols = {int(arg): int(offset, 16) for offset, arg in
               re.findall(r"(?m)^([0-9a-f]+) <_bink_noop\d+@(\d+)>:", dump)}
    if set(symbols) != {4, 8, 12, 28} or len(code) > 128:
        raise ValueError("Unexpected Clang stub output")
    for args, offset in symbols.items():
        if code[offset:offset + 5] not in (b"\x31\xc0\xc2" + pack("<H", args),
                                           b"\x33\xc0\xc2" + pack("<H", args)):
            raise ValueError(f"Unexpected machine code for stdcall @{args}")
    return code, symbols


def patch_video(image, code, symbols):
    pe, = unpack_from("<I", image, 0x3C)
    optional_header = pe + 24
    optional_size, = unpack_from("<H", image, pe + 20)
    text = optional_header + optional_size
    text_size, text_rva, raw_size, raw_offset = unpack_from("<IIII", image, text + 8)
    if image[text:text + 8] != b".text\0\0\0" or text_rva != raw_offset:
        raise ValueError("Unexpected layout of the .text section")
    stub_offset = (raw_offset + text_size + 15) & ~15
    if stub_offset + len(code) > raw_offset + raw_size or any(image[stub_offset:stub_offset + len(code)]):
        raise ValueError("No free space for Bink stubs in .text")

    for address, (name, args, sites) in BINK_ADDRESSES.items():
        absolute = pack("<I", address)
        references = [match.start() - 2 + IMAGE_BASE for match in re.finditer(re.escape(absolute), image)]
        if references != sites:
            raise ValueError(f"Unexpected references to Bink{name}: {references}")
        target = IMAGE_BASE + stub_offset + symbols[args]
        for site in sites:
            offset = site - IMAGE_BASE
            opcode = image[offset:offset + 2]
            if opcode == b"\xff\x15":
                image[offset:offset + 6] = b"\xe8" + pack("<i", target - site - 5) + b"\x90"
            elif opcode[0] == 0x8B and opcode[1] & 0xC7 == 5:
                register = (opcode[1] >> 3) & 7
                image[offset:offset + 6] = bytes([0xB8 + register]) + pack("<I", target) + b"\x90"
            else:
                raise ValueError(f"Unexpected Bink opcode at {site:#x}")

    import_rva, import_size = unpack_from("<II", image, optional_header + 104)
    for descriptor in range(import_rva, import_rva + import_size - 20, 20):
        lookup, _, _, name_rva, iat = unpack_from("<5I", image, descriptor)
        if image[name_rva:name_rva + 12].lower() == b"binkw32.dll\x00":
            if iat + IMAGE_BASE != min(BINK_ADDRESSES):
                raise ValueError("Unexpected Bink import slots")
            break
    else:
        raise ValueError("Bink import descriptor missing")
    for index, (name, args, _) in enumerate(BINK_ADDRESSES.values()):
        name_pointer, = unpack_from("<I", image, lookup + index * 4)
        expected = f"_Bink{name}@{args}".encode("ascii") + b"\x00"
        if image[name_pointer + 2:name_pointer + 2 + len(expected)] != expected:
            raise ValueError(f"Unexpected Bink import for {name}")
        image[name_pointer:name_pointer + 2 + len(expected)] = bytes(2 + len(expected))
    slots = len(BINK_ADDRESSES) * 4
    image[iat:iat + slots] = bytes(slots)
    image[lookup:lookup + slots] = bytes(slots)
    image[name_rva:name_rva + 12] = bytes(12)
    end = import_rva + import_size
    image[descriptor:end] = image[descriptor + 20:end] + bytes(20)
    pack_into("<I", image, optional_header + 108, import_size - 20)
    pack_into("<I", image, text + 8, stub_offset + len(code) - raw_offset)
    image[stub_offset:stub_offset + len(code)] = code


def icon_data(logo, width, height, depth, old):
    header = old[:40]
    if unpack_from("<IiiHHI", header) != (40, width, height * 2, 1, depth, 0):
        raise ValueError("Unexpected DIB header")
    thumb = logo.copy()
    thumb.thumbnail((width, height), Image.Resampling.LANCZOS)
    x = (width - thumb.width) // 2
    y = (height - thumb.height) // 2
    canvas = Image.new("RGB", (width, height))
    canvas.paste(thumb, (x, y))
    xor_bitmap = bytearray()
    and_bitmap = bytearray()
    palette = b""
    if depth == 4:
        canvas = canvas.quantize(colors=16, dither=Image.Dither.NONE)
        colors = canvas.getpalette()[:48]
        palette = b"".join(bytes((b, g, r, 0)) for r, g, b in zip(colors[::3], colors[1::3], colors[2::3]))
    elif depth != 24:
        raise ValueError("Unexpected DIB bit depth")
    pixels = canvas.load()
    mask_stride = ((width + 31) // 32) * 4
    pixel_stride = ((width * depth + 31) // 32) * 4
    for row in reversed(range(height)):
        mask = bytearray(mask_stride)
        bitmap = bytearray(pixel_stride)
        for col in range(width):
            if not (x <= col < x + thumb.width and y <= row < y + thumb.height):
                mask[col // 8] |= 128 >> (col % 8)
            if depth == 4:
                bitmap[col // 2] |= pixels[col, row] << (4 if col % 2 == 0 else 0)
            else:
                bitmap[col * 3:col * 3 + 3] = bytes(reversed(pixels[col, row]))
        xor_bitmap.extend(bitmap)
        and_bitmap.extend(mask)
    result = header + palette + xor_bitmap + and_bitmap
    if len(result) != len(old):
        raise ValueError("Replacement icon would change the resource size")
    return result


def patch_icons(image, logo, evidence):
    resources = evidence["normalized_result"]
    if resources["artifact"]["sha256"] != SOURCE_SHA256:
        raise ValueError("Resource evidence does not match the original executable")
    replaced = set()
    for group in resources["icon_groups"]:
        for icon in group["images"]:
            index = icon["same_language_resource_index"]
            if index in replaced:
                continue
            payload = resources["resources"][index]["payload"]
            start = payload["location"]["offset"]
            end = start + payload["location"]["bytes"]
            old = image[start:end]
            if sha256(old).hexdigest() != payload["sha256"]:
                raise ValueError(f"Resource digest mismatch for icon {index}")
            image[start:end] = icon_data(logo, icon["width"], icon["height"], icon["bit_count"], old)
            replaced.add(index)
    expected = {resource["index"] for resource in resources["resources"] if resource["type"].get("id") == 3}
    if replaced != expected:
        raise ValueError("Some icon resources were not replaced")
    return len(replaced)


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("source", type=Path)
    cli.add_argument("logo", type=Path)
    cli.add_argument("resource_evidence", type=Path)
    cli.add_argument("destination", type=Path)
    args = cli.parse_args()
    image = bytearray(args.source.read_bytes())
    if sha256(image).hexdigest() != SOURCE_SHA256:
        raise ValueError("Source executable SHA-256 does not match the analyzed build")
    evidence = json.loads(args.resource_evidence.read_text(encoding="utf-8-sig"))
    with TemporaryDirectory(prefix="tra-patch-") as temporary, Image.open(args.logo) as logo:
        code, symbols = compile_noops(Path(temporary))
        patch_video(image, code, symbols)
        count = patch_icons(image, logo.convert("RGB"), evidence)
    with args.destination.open("xb") as output:
        output.write(image)
    print(f"Patched {len(BINK_ADDRESSES)} Bink imports and replaced {count} icon resources")


if __name__ == "__main__":
    main()
