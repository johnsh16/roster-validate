#!/usr/bin/env python3
"""Regenerate src/tables.c: byte -> Unicode code point tables for the EBCDIC
code pages the program can read (CCSID 37, 1140, 500, 273) and Windows-1252.

Run from the repository root:  python3 tools/gen_tables.py
"""
import codecs

HEADER = [
    "/* EBCDIC and Windows-1252 code page tables, generated from Python's codecs.",
    " * Each entry is the Unicode code point for that byte. Do not edit by hand:",
    " * regenerate with tools/gen_tables.py. */",
    "",
    '#include "rv.h"',
    "#ifdef __ILEC400__",
    "#pragma convert(819)",
    "#endif",
    "",
]


def emit(name, vals):
    lines = [f"const unsigned short {name}[256] = {{"]
    for i in range(0, 256, 8):
        lines.append("    " + ", ".join(f"0x{v:04X}" for v in vals[i:i + 8]) + ",")
    lines.append("};")
    return lines


def main():
    out = list(HEADER)
    for name, codec in [("rv_cp037", "cp037"), ("rv_cp1140", "cp1140"),
                        ("rv_cp500", "cp500"), ("rv_cp273", "cp273")]:
        codecs.lookup(codec)
        out += emit(name, [ord(bytes([b]).decode(codec)) for b in range(256)]) + [""]
    # Windows-1252: the five undefined bytes map to the C1 control of the same
    # value, as encoding_rs (and so roster-normalize) does.
    cp1252 = []
    for b in range(256):
        try:
            cp1252.append(ord(bytes([b]).decode("cp1252")))
        except UnicodeDecodeError:
            cp1252.append(b)
    out += emit("rv_cp1252", cp1252)
    with open("src/tables.c", "w", newline="\n") as f:
        f.write("\n".join(out) + "\n")


if __name__ == "__main__":
    main()
