"""Create the 512px logo and add Windows-compatible icons to an executable copy."""

import argparse
from ctypes import WinDLL, WinError, c_void_p, cast, create_string_buffer, get_last_error, wintypes
from io import BytesIO
from pathlib import Path
from shutil import copyfile
from struct import pack, pack_into, unpack_from
from tempfile import TemporaryDirectory

from PIL import Image, ImageOps


SIZES = (16, 32, 48, 64, 128, 256)


def icon_payloads(logo):
    for size in SIZES:
        png = BytesIO()
        logo.resize((size, size), Image.Resampling.LANCZOS).save(png, format="PNG", optimize=True)
        yield size, png.getvalue()


def update_icons(path, groups, payloads):
    kernel = WinDLL("kernel32", use_last_error=True)
    begin = kernel.BeginUpdateResourceW
    begin.argtypes = (wintypes.LPCWSTR, wintypes.BOOL)
    begin.restype = wintypes.HANDLE
    update = kernel.UpdateResourceW
    update.argtypes = (wintypes.HANDLE, wintypes.LPCWSTR, wintypes.LPCWSTR,
                       wintypes.WORD, wintypes.LPVOID, wintypes.DWORD)
    finish = kernel.EndUpdateResourceW
    finish.argtypes = (wintypes.HANDLE, wintypes.BOOL)
    handle = begin(str(path), False)
    if not handle:
        raise WinError(get_last_error())

    def resource_id(number):
        return cast(c_void_p(number), wintypes.LPCWSTR)

    def put(kind, name, language, data):
        name = resource_id(name) if isinstance(name, int) else name
        if not update(handle, resource_id(kind), name, language, create_string_buffer(data), len(data)):
            raise WinError(get_last_error())

    try:
        for language in sorted({language for _, language in groups}):
            for ident, (_, data) in enumerate(payloads, 200):
                put(3, ident, language, data)
        entries = [pack("<BBBBHHIH", size % 256, size % 256, 0, 0, 1, 32, len(data), ident)
                   for ident, (size, data) in enumerate(payloads, 200)]
        group_data = pack("<HHH", 0, 1, len(entries)) + b"".join(entries)
        for name, language in groups:
            put(14, name, language, group_data)
    except BaseException:
        finish(handle, True)
        raise
    if not finish(handle, False):
        raise WinError(get_last_error())


def sections(path):
    data = path.read_bytes()
    pe, = unpack_from("<I", data, 0x3C)
    count, = unpack_from("<H", data, pe + 6)
    optional_size, = unpack_from("<H", data, pe + 20)
    start = pe + 24 + optional_size
    result = {}
    for header in range(start, start + 40 * count, 40):
        name = data[header:header + 8].rstrip(b"\0")
        size, address, length, location = unpack_from("<IIII", data, header + 8)
        result[name] = (size, address, data[location:location + length])
    return result


def append_resource_section(original, updated):
    """Preserve existing RVAs by placing the rewritten resources after the last section."""
    image = bytearray(original.read_bytes())
    pe, = unpack_from("<I", image, 0x3C)
    count, = unpack_from("<H", image, pe + 6)
    optional_size, = unpack_from("<H", image, pe + 20)
    optional = pe + 24
    section_align, file_align = unpack_from("<II", image, optional + 32)
    size_headers, = unpack_from("<I", image, optional + 60)
    new_header = optional + optional_size + 40 * count
    if new_header + 40 > size_headers or any(image[new_header:new_header + 40]):
        raise ValueError("Missing space for the new PE section header")
    if len(image) % file_align:
        raise ValueError("Original PE file size is unaligned")
    address, = unpack_from("<I", image, optional + 56)
    virtual_size, old_address, resource_bytes = sections(updated)[b".rsrc"]
    updated_bytes = updated.read_bytes()
    updated_pe, = unpack_from("<I", updated_bytes, 0x3C)
    directory_rva, directory_size = unpack_from("<II", updated_bytes, updated_pe + 24 + 112)
    if directory_rva != old_address or directory_size > len(resource_bytes):
        raise ValueError("Unexpected layout of rewritten PE resources")
    resources = bytearray(resource_bytes)
    visited = set()

    def rebase(directory):
        if directory in visited:
            return
        visited.add(directory)
        names, numbers = unpack_from("<HH", resources, directory + 12)
        for entry in range(directory + 16, directory + 16 + 8 * (names + numbers), 8):
            link, = unpack_from("<I", resources, entry + 4)
            if link & 0x80000000:
                rebase(link & 0x7FFFFFFF)
            else:
                payload, length = unpack_from("<II", resources, link)
                offset = payload - old_address
                if not 0 <= offset <= offset + length <= len(resources):
                    raise ValueError("Resource payload is outside the new resource section")
                pack_into("<I", resources, link, address + offset)

    rebase(0)
    pack_into("<8sIIIIIIHHI", image, new_header, b".rsrc2", virtual_size, address,
              len(resources), len(image), 0, 0, 0, 0, 0x40000040)
    initial_data, = unpack_from("<I", image, optional + 8)
    pack_into("<I", image, optional + 8, initial_data + len(resources))
    pack_into("<H", image, pe + 6, count + 1)
    end = address + max(virtual_size, len(resources))
    pack_into("<I", image, optional + 56, (end + section_align - 1) // section_align * section_align)
    pack_into("<I", image, optional + 64, 0)
    pack_into("<II", image, optional + 112, address, directory_size)
    image.extend(resources)
    return image


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("jpg", type=Path)
    parser.add_argument("png", type=Path)
    parser.add_argument("source", type=Path)
    parser.add_argument("destination", type=Path)
    args = parser.parse_args()
    if args.png.exists() or args.destination.exists():
        raise FileExistsError("Choose new PNG and executable destinations")
    with Image.open(args.jpg) as original:
        logo = ImageOps.pad(ImageOps.exif_transpose(original).convert("RGBA"), (512, 512),
                            method=Image.Resampling.LANCZOS, color=(0, 0, 0, 0))
    with TemporaryDirectory(dir=args.destination.parent) as folder:
        candidate = Path(folder) / args.destination.name
        copyfile(args.source, candidate)
        languages = (10, 1024, 1029, 1031, 1033, 1036, 1040, 1045, 1049)
        groups = [("ID_ICON", language) for language in languages] + [(102, 1033), (124, 1033)]
        update_icons(candidate, groups, list(icon_payloads(logo)))
        candidate.write_bytes(append_resource_section(args.source, candidate))
        if any(sections(candidate).get(name) != section for name, section in sections(args.source).items()):
            raise ValueError("Icon replacement changed an original PE section")
        candidate.rename(args.destination)
    with args.png.open("xb") as png:
        logo.save(png, format="PNG", optimize=True)


if __name__ == "__main__":
    main()
