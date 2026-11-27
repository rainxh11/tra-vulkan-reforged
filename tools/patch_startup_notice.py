"""Shorten the copyright screen in the known portable x86 build."""

import argparse
from hashlib import sha256
from pathlib import Path
from struct import pack_into, unpack_from


SOURCE = "d36506a67f770cd815a910678f02840044e62edd5d21d46d65573984f7dd85ce"
NOTICE = 0x2667C0


def patch(data):
    if (sha256(data).hexdigest() != SOURCE or data[NOTICE:NOTICE + 6] != b"legal\0"
            or unpack_from("<HHhhffI", data, NOTICE + 48) != (300, 300, 1, 1, 16.0, 16.0, 1008)):
        raise ValueError("Unsupported game executable")
    image = bytearray(data)
    # The engine advances this timer by two units per 30 ms. Keep the
    # original fade speeds and message, with a shorter display timeout and
    # an earlier optional button skip.
    pack_into("<HH", image, NOTICE + 48, 150, 67)
    return image


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("destination", type=Path)
    args = parser.parse_args()
    image = patch(args.source.read_bytes())
    with args.destination.open("xb") as output:
        output.write(image)
