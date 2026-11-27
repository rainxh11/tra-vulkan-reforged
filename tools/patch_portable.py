"""Route the known TRA build's settings and save root to tra_port.dll."""

import argparse
from hashlib import sha256
from pathlib import Path
from struct import pack, pack_into, unpack_from


SOURCE = "a007b77061c22b21beff0c351ef2e7d205fd877c556ab40a0ba09dc8661d751f"
IMPORTS = {
    "RegSetValueExW": ("TraSetW", 24),
    "RegOpenKeyW": ("TraOpenSimpleW", 12),
    "RegQueryValueExW": ("TraQueryW", 24),
    "RegEnumValueA": ("TraEnumA", 32),
    "RegCreateKeyExA": ("TraCreateA", 36),
    "RegSetValueExA": ("TraSetA", 24),
    "RegOpenKeyExA": ("TraOpenA", 20),
    "RegQueryValueExA": ("TraQueryA", 24),
    "RegCloseKey": ("TraClose", 4),
    "RegCreateKeyExW": ("TraCreateW", 36),
    "RegOpenKeyExW": ("TraOpenW", 20),
}


def align(value, boundary):
    return (value + boundary - 1) // boundary * boundary


def patch(source):
    image = bytearray(source.read_bytes())
    if sha256(image).hexdigest() != SOURCE:
        raise ValueError("Unsupported source executable")

    pe, = unpack_from("<I", image, 0x3C)
    count, = unpack_from("<H", image, pe + 6)
    optional = pe + 24
    optional_size, = unpack_from("<H", image, pe + 20)
    section_alignment, file_alignment = unpack_from("<II", image, optional + 32)
    address, headers = unpack_from("<II", image, optional + 56)
    section_header = optional + optional_size + 40 * count
    if section_header + 40 > headers or any(image[section_header:section_header + 40]):
        raise ValueError("No room for a new PE section")
    if len(image) % file_alignment:
        raise ValueError("Misaligned source file")

    # The original .text and .rdata section RVAs equal their physical offsets.
    table, table_size = unpack_from("<II", image, optional + 104)
    descriptors = [unpack_from("<5I", image, offset)
                   for offset in range(table, table + table_size - 20, 20)]
    if any(image[table + table_size - 20:table + table_size]):
        raise ValueError("Missing PE import table terminator")

    section = bytearray()

    def append(data, alignment=1):
        section.extend(bytes(align(len(section), alignment) - len(section)))
        rva = address + len(section)
        section.extend(data)
        return rva

    dll_name = append(b"tra_port.dll\0")

    def symbol(name, stack_bytes):
        return append(b"\0\0" + f"_{name}@{stack_bytes}".encode("ascii") + b"\0", 2)

    for index, (lookup, _, _, name_rva, iat) in enumerate(descriptors):
        if image[name_rva:name_rva + 13].lower() != b"advapi32.dll\0":
            continue
        relocated = []
        names = set()
        slot = lookup
        while True:
            name_pointer, = unpack_from("<I", image, slot)
            if not name_pointer:
                break
            end = image.index(0, name_pointer + 2)
            name = image[name_pointer + 2:end].decode("ascii")
            relocated.append(symbol(*IMPORTS[name]))
            names.add(name)
            slot += 4
        if names != set(IMPORTS):
            raise ValueError("Unexpected registry import list")
        new_lookup = append(pack(f"<{len(relocated) + 1}I", *relocated, 0), 4)
        descriptors[index] = (new_lookup, 0, 0, dll_name, iat)
        break
    else:
        raise ValueError("Could not find the registry import descriptor")

    helper_symbols = pack("<III", symbol("TraDataPath", 0), symbol("TraInitialize", 0), 0)
    path_lookup = append(helper_symbols, 4)
    path_iat = append(helper_symbols, 4)
    descriptors.append((path_lookup, 0, 0, dll_name, path_iat))
    imports = b"".join(pack("<5I", *descriptor) for descriptor in descriptors) + bytes(20)
    import_address = append(imports, 4)

    # Replace the game's central save/profile directory routine. All its
    # callers retain the original pointer return ABI and trailing separator.
    site = 0x1BE650
    if image[site:site + 8] != bytes.fromhex("66833d08e5880000"):
        raise ValueError("Save path routine does not match")
    image_base, = unpack_from("<I", image, optional + 28)
    image[site:site + 8] = b"\xff\x25" + pack("<I", image_base + path_iat) + b"\x90\x90"

    # Set the working directory before the original entry point opens assets.
    # Preserve all registers and EFLAGS around the call to the helper DLL.
    text_header = optional + optional_size
    virtual_size, text_address, text_raw_size, text_raw = unpack_from("<IIII", image, text_header + 8)
    if image[text_header:text_header + 8] != b".text\0\0\0" or text_address != text_raw:
        raise ValueError("Unexpected .text section layout")
    entry, = unpack_from("<I", image, optional + 16)
    thunk = align(text_address + virtual_size, 16)
    code = b"\x9c\x60\xff\x15" + pack("<I", image_base + path_iat + 4) + b"\x61\x9d\xe9"
    code += pack("<i", entry - (thunk + len(code) + 4))
    if thunk + len(code) > text_raw + text_raw_size or any(image[thunk:thunk + len(code)]):
        raise ValueError("No room for the startup trampoline")
    image[thunk:thunk + len(code)] = code
    pack_into("<I", image, text_header + 8, thunk + len(code) - text_address)
    pack_into("<I", image, optional + 16, thunk)

    size = len(section)
    raw_size = align(size, file_alignment)
    pack_into("<8sIIIIIIHHI", image, section_header, b".traport", size, address, raw_size,
              len(image), 0, 0, 0, 0, 0xC0000040)
    pack_into("<H", image, pe + 6, count + 1)
    total_data, = unpack_from("<I", image, optional + 8)
    pack_into("<I", image, optional + 8, total_data + raw_size)
    pack_into("<I", image, optional + 56, align(address + max(size, raw_size), section_alignment))
    pack_into("<I", image, optional + 64, 0)
    pack_into("<II", image, optional + 104, import_address, len(imports))
    image.extend(section)
    image.extend(bytes(raw_size - size))
    return image


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("source", type=Path)
    cli.add_argument("destination", type=Path)
    args = cli.parse_args()
    result = patch(args.source)
    with args.destination.open("xb") as target:
        target.write(result)
