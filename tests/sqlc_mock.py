#!/usr/bin/env python3
"""Turn src/ile_clob.sqlc into plain C that runs against an in-memory LOB
mock (tests/clob_driver.c), so the CLOB entry point can be tested off IBM i.

Usage: python3 tests/sqlc_mock.py src/ile_clob.sqlc build/ile_clob_mock.c

Every EXEC SQL statement must match one of the forms below: a new form fails
the translation, so the mock cannot silently drift from the real program.
"""
import re
import sys

SIZES = {"K": 1024, "M": 1024 * 1024, "G": 1024 * 1024 * 1024}

STATEMENTS = [
    (r"INCLUDE SQLCA", '#include "clob_mock.h"'),
    (r"BEGIN DECLARE SECTION", ""),
    (r"END DECLARE SECTION", ""),
    (r"DECLARE :(\w+) VARIABLE CCSID 1208", ""),
    (r"SET :(\w+) = SUBSTR\(:(\w+), :(\w+), :(\w+)\)",
     r"mock_substr(\2, \3, \4, &\1.length, \1.data, sizeof \1.data);"),
    (r"SET :(\w+) = LENGTH\(:(\w+)\)", r"\1 = mock_length(\2);"),
    (r"SET :(\w+) = CAST\('' AS CLOB\(2G\) CCSID 1208\)", r"mock_empty(&\1);"),
    (r"SET :(\w+) = :\1 CONCAT :(\w+)", r"mock_concat(&\1, \2.data, \2.length);"),
]


def size(s):
    return int(s[:-1]) * SIZES[s[-1]] if s[-1] in SIZES else int(s)


def translate(src):
    def stmt(m):
        body = " ".join(m.group(1).split())
        for pat, rep in STATEMENTS:
            mm = re.fullmatch(pat, body)
            if mm:
                return mm.expand(rep)
        sys.exit("sqlc_mock: no mock for: EXEC SQL %s" % body)

    src = re.sub(r"EXEC SQL\s+(.*?);", stmt, src, flags=re.S)
    src = re.sub(r"SQL TYPE IS CLOB_LOCATOR", "unsigned long", src)
    src = re.sub(r"SQL TYPE IS CLOB\((\w+)\)",
                 lambda m: "struct { unsigned long length; char data[%d]; }" % size(m.group(1)),
                 src)
    if "SQL " in re.sub(r"/\*.*?\*/", "", src, flags=re.S).replace("SQLCODE", ""):
        sys.exit("sqlc_mock: untranslated SQL left")
    return src


if __name__ == "__main__":
    with open(sys.argv[1]) as f:
        out = translate(f.read())
    with open(sys.argv[2], "w") as f:
        f.write('#line 1 "%s"\n' % sys.argv[1])
        f.write(out)
