"""Keep the default font's glyph coordinates when its two atlases are 4×."""

import argparse
from hashlib import sha256
from pathlib import Path
from struct import pack, pack_into, unpack_from


SOURCE = "fda251d15d98604f92baeec1c0af491e7be2477a37d9aed3f8f800791a6062f8"
GLYPH_SCALE_OFFSET = 0x33DA8
ORIGINAL = bytes.fromhex("db44243883c420")


def jump(begin, end):
    return b"\xe9" + pack("<i", end - begin - 5)


def patch(data):
    if sha256(data).hexdigest() != SOURCE:
        raise ValueError("Unsupported source executable")
    image = bytearray(data)
    pe, = unpack_from("<I", image, 0x3C)
    optional = pe + 24
    optional_size, = unpack_from("<H", image, pe + 20)
    text_header = optional + optional_size
    length, rva, raw_size, raw = unpack_from("<4I", image, text_header + 8)
    offset = GLYPH_SCALE_OFFSET
    if image[text_header:text_header + 8] != b".text\0\0\0" or rva != raw:
        raise ValueError("Unexpected code section")
    if image[offset:offset + len(ORIGINAL)] != ORIGINAL:
        raise ValueError("Unexpected font size instructions")

    # The font loader stores physical width and height on the stack. For these
    # two 4× atlas sizes, normalize the dimensions used for the UV conversion.
    # The actual texture and the glyph layout in screen space are unaffected.
    cave = (raw + length + 15) & ~15
    code = bytes.fromhex(
        "817c243800080000"  # cmp dword ptr [esp + 0x38], 2048
        "751e"              # jne original
        "817c243000040000"  # cmp dword ptr [esp + 0x30], 1024
        "740a"              # je scale
        "817c243000020000"  # cmp dword ptr [esp + 0x30], 512
        "750a"              # jne original
        "c16c243802"        # shr dword ptr [esp + 0x38], 2
        "c16c243002"        # shr dword ptr [esp + 0x30], 2
    ) + ORIGINAL
    code += jump(cave + len(code), offset + len(ORIGINAL))
    end = cave + len(code)
    if end > raw + raw_size or set(image[cave:end]) - {0, 0xCC}:
        raise ValueError("No unused code padding for the font patch")
    image[cave:end] = code
    image[offset:offset + len(ORIGINAL)] = jump(offset, cave) + b"\x90\x90"
    pack_into("<I", image, text_header + 8, end - raw)
    return image


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("destination", type=Path)
    args = parser.parse_args()
    result = patch(args.source.read_bytes())
    with args.destination.open("xb") as output:
        output.write(result)
