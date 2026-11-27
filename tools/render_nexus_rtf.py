"""Render the Nexus Markdown subset to RTF, retaining Unicode and hyperlinks."""
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def escape(value):
    result = []
    for char in value:
        code = ord(char)
        if char in "\\{}":
            result.append("\\" + char)
        elif code < 128:
            result.append(char)
        else:
            for offset in range(0, len(encoded := char.encode("utf-16-le")), 2):
                unit = int.from_bytes(encoded[offset:offset + 2], "little")
                result.append(f"\\u{unit if unit < 32768 else unit - 65536}?")
    return "".join(result)


def inline(value):
    pattern = r"(\[[^\]]+\]\([^)]+\)|\*\*[^*]+\*\*|`[^`]+`)"
    output = []
    for piece in re.split(pattern, value):
        if match := re.fullmatch(r"\[([^\]]+)\]\(([^)]+)\)", piece):
            label, url = match.groups()
            output.append('{\\field{\\*\\fldinst{\\v HYPERLINK "' + escape(url) +
                          '"}}{\\fldrslt{\\ul\\cf1 ' + escape(label) + '}}}')
        elif piece.startswith("**"):
            output.append("{\\b " + inline(piece[2:-2]) + "}")
        elif piece.startswith("`"):
            output.append("{\\f1 " + escape(piece[1:-1]) + "}")
        else:
            output.append(escape(piece))
    return "".join(output)


def render(markdown):
    lines = [r"{\rtf1\ansi\ansicpg1252\uc1\deff0"
             r"{\fonttbl{\f0 Segoe UI;}{\f1 Consolas;}}"
             r"{\colortbl;\red35\green89\blue145;}"
             r"\paperw12240\paperh15840\margl900\margr900\margt900\margb900\f0\fs22"]
    for line in markdown.splitlines():
        if not line.strip():
            continue
        if match := re.match(r"^(#{1,4}) (.*)", line):
            level, value = len(match[1]), match[2]
            size = {1: 36, 2: 30, 3: 27, 4: 23}[level]
            lines.append(r"\pard\keepn\sb200\sa100" + f"{{\\b\\fs{size} " + inline(value) + r"}\par")
        elif line.startswith("- "):
            lines.append(r"\pard\li300\fi-220\sa100\bullet\tab " + inline(line[2:]) + r"\par")
        else:
            lines.append(r"\pard\sa110 " + inline(line) + r"\par")
    return "\n".join(lines) + "\n}\n"


if __name__ == "__main__":
    source = ROOT / "NEXUS_DESCRIPTION.md"
    destination = ROOT / "NEXUS_DESCRIPTION.rtf"
    destination.write_text(render(source.read_text(encoding="utf-8")), encoding="ascii")
    print(destination)
