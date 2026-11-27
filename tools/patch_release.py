"""Route the known portable executable's Bigfile I/O through tra_io.dll."""

import argparse
from hashlib import sha256
from pathlib import Path
from struct import unpack_from


SOURCE = "2bf79ab290ed310ffa55da5696e03509f3ec9ddb115f6bc326cfb215d4579ba8"
HOOKS = {
    "CreateFileA": 28, "CreateFileW": 28, "ReadFile": 20,
    "SetFilePointer": 16, "GetFileSize": 8, "GetFileType": 4,
    "GetFileAttributesW": 4, "GetOverlappedResult": 16, "CloseHandle": 4,
}


def patch(source):
    image = bytearray(source.read_bytes())
    if sha256(image).hexdigest() != SOURCE:
        raise ValueError("Unsupported portable executable")
    pe, = unpack_from("<I", image, 0x3C)
    sections, = unpack_from("<H", image, pe + 6)
    optional_size, = unpack_from("<H", image, pe + 20)
    start = pe + 24 + optional_size
    entries = [unpack_from("<IIII", image, start + 40 * index + 8) for index in range(sections)]

    def offset(rva):
        for _, address, size, raw in entries:
            if address <= rva < address + size:
                return raw + rva - address
        raise ValueError(f"Unmapped address {rva:#x}")

    table_rva, size = unpack_from("<II", image, pe + 24 + 104)
    table = offset(table_rva)
    for descriptor in range(table, table + size - 20, 20):
        lookup, _, _, library, _ = unpack_from("<5I", image, descriptor)
        name = offset(library)
        if image[name:name + 13].lower() != b"kernel32.dll\0":
            continue
        image[name:name + 13] = b"tra_io.dll\0\0\0"
        names = set()
        slot = offset(lookup)
        while entry := unpack_from("<I", image, slot)[0]:
            position = offset(entry) + 2
            names.add(image[position:image.index(0, position)].decode("ascii"))
            slot += 4
        if len(names) != 105 or not set(HOOKS).issubset(names):
            raise ValueError("Unexpected kernel32 imports")
        exports = ["LIBRARY tra_io", "EXPORTS"]
        for name in sorted(names):
            if name in HOOKS:
                exports.append(f"    {name}=_Tra{name}@{HOOKS[name]}")
            else:
                exports.append(f"    {name}=KERNEL32.{name}")
        return image, "\n".join(exports) + "\n"
    raise ValueError("KERNEL32 import descriptor missing")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("destination", type=Path)
    parser.add_argument("exports", type=Path)
    args = parser.parse_args()
    image, exports = patch(args.source)
    with args.destination.open("xb") as output:
        output.write(image)
    args.exports.write_text(exports, encoding="ascii")
