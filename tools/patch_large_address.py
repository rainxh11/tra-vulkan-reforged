"""Enable the Windows large-address-aware flag on a 32-bit PE executable copy."""

import argparse
from pathlib import Path
from struct import pack_into, unpack_from


def patch(data):
    image = bytearray(data)
    pe, = unpack_from("<I", image, 0x3C)
    if image[:2] != b"MZ" or image[pe:pe + 4] != b"PE\0\0":
        raise ValueError("Invalid PE signature")
    if unpack_from("<H", image, pe + 4)[0] != 0x14C or unpack_from("<H", image, pe + 24)[0] != 0x10B:
        raise ValueError("Input must be a 32-bit x86 PE")
    flags, = unpack_from("<H", image, pe + 22)
    pack_into("<H", image, pe + 22, flags | 0x20)
    pack_into("<I", image, pe + 24 + 64, 0)
    return image


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("destination", type=Path)
    args = parser.parse_args()
    image = patch(args.source.read_bytes())
    with args.destination.open("xb") as output:
        output.write(image)
