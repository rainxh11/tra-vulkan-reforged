"""Route the known 32-bit TRA build's XInput lookups to the local SDL bridge."""

import argparse
from hashlib import sha256
from pathlib import Path


SOURCE = "7b7be0943702e918853f9c298d293b00e72fbc09556af0ef0b37d51b03eb2f25"
OFFSET = 0x24FE9C
OLD = b"xinput9_1_0.dll\0"


def patch(data):
    if sha256(data).hexdigest() != SOURCE or data[OFFSET:OFFSET + len(OLD)] != OLD:
        raise ValueError("Unsupported source executable")
    name = b"tra_pad.dll".ljust(len(OLD), b"\0")
    return data[:OFFSET] + name + data[OFFSET + len(OLD):]


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("destination", type=Path)
    args = parser.parse_args()
    image = patch(args.source.read_bytes())
    with args.destination.open("xb") as output:
        output.write(image)
