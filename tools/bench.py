#!/usr/bin/env python3
"""Benchmark roster-validate on generated rosters.

    python3 tools/bench.py [--errors-only] BINARY [ROWS] [REPEATS]

Generates a roster matching examples/roster-config.json (33 columns, about 5%
of rows with a bad field and about 2% duplicates) in several encodings, runs
the binary on each REPEATS times, and prints the best wall time and the
throughput. The input is deterministic (fixed seed), so runs are comparable
across builds. Set RV_BENCH_KEEP=DIR to keep the generated files there.
--errors-only runs with -o *NONE: the error file only, no cleaned file.
"""
import os
import random
import shutil
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
CONFIG = os.path.join(HERE, "..", "examples", "roster-config.json")

LAST = ["Smith", "Johnson", "O'Brien", "García", "Nguyen", "Lee", "Brown-Jones", "Müller", "Davis", "St. James"]
FIRST = ["Ann", "Bob", "Chloé", "David", "Eve", "Frank", "Grace", "Héctor", "Ivy", "Jo"]
CITIES = ["Springfield", "Portland", "Salem", "Fort Worth", "St. Louis", "Coeur d'Alene"]
STATES = ["or", "WA", "TX", "mo", "ID", "NY"]
GENDERS = ["M", "F", "Male", "Female", "U", "X", "Unknown"]
COVER = ["MED", "den", "VIS", "rx"]


def row(rnd, i):
    bad = rnd.random() < 0.05
    dob = "%02d/%02d/%04d" % (rnd.randint(1, 12), rnd.randint(1, 28), rnd.randint(1930, 2020))
    f = [
        "M%08d" % i,
        rnd.choice(LAST),
        rnd.choice(FIRST),
        rnd.choice(["", "A", "Q"]),
        rnd.choice(["", "jr", "Sr.", "III"]),
        dob if not (bad and rnd.random() < 0.3) else "13/45/1980",
        rnd.choice(GENDERS),
        "%03d-%02d-%04d" % (rnd.randint(100, 665), rnd.randint(1, 99), rnd.randint(1, 9999)),
        "%d %s St, Apt %d" % (rnd.randint(1, 9999), rnd.choice(LAST), rnd.randint(1, 99)),
        rnd.choice(["", "Suite 100", "Bldg \"B\", floor 2"]),
        rnd.choice(CITIES),
        rnd.choice(STATES),
        rnd.choice(["2134", "97201", "97201-1234", "021341234"]),
        "(%03d) %03d-%04d" % (rnd.randint(200, 999), rnd.randint(200, 999), rnd.randint(0, 9999)),
        rnd.choice(["", "555.123.4567", "1-555-123-4567 x12"]),
        rnd.choice(["", "someone@example.com", "first.last@mail.example.org"]),
        rnd.choice(["", "en", "spa"]),
        str(rnd.randint(1, 15)),
        rnd.choice("HNU"),
        rnd.choice(["", "AB12345678"]),
        rnd.choice(["", "1EG4TE5MK73"]),
        rnd.choice(["PLAN01", "GOLD", "SILVER9"]),
        rnd.choice(["", "GRP-1234", "G99"]),
        "%d/%d/%02d" % (rnd.randint(1, 12), rnd.randint(1, 28), rnd.randint(0, 99)),
        rnd.choice(["", "12/31/2025"]),
        rnd.choice(["", "1234567890"]),
        rnd.choice(["", "Dr. Who", "Jane Q. Public, MD"]),
        rnd.choice(["", "12-3456789"]),
        rnd.choice(["1", "01", "18"]),
        rnd.choice(["", "SUB12345"]),
        rnd.choice(COVER),
        rnd.choice(["", "1.25", "0.9876"]),
        "2024-%02d-%02d" % (rnd.randint(1, 12), rnd.randint(1, 28)),
    ]
    if bad:
        k = rnd.randrange(len(f))
        f[k] = f[k] + "!!"
    return f


def csv_line(fields, delim):
    out = []
    for v in fields:
        if delim in v or '"' in v or "\n" in v:
            out.append('"' + v.replace('"', '""') + '"')
        else:
            out.append(v)
    return delim.join(out)


def generate(rows, delim=","):
    rnd = random.Random(12345)
    lines = []
    prev = []
    for i in range(rows):
        if prev and rnd.random() < 0.02:
            lines.append(rnd.choice(prev))
            continue
        line = csv_line(row(rnd, i), delim)
        lines.append(line)
        if len(prev) < 100:
            prev.append(line)
    return "\r\n".join(lines) + "\r\n"


def main():
    errors_only = "--errors-only" in sys.argv
    if errors_only:
        sys.argv.remove("--errors-only")
    if len(sys.argv) < 2:
        print(__doc__)
        sys.exit(2)
    binary = os.path.abspath(sys.argv[1])
    rows = int(sys.argv[2]) if len(sys.argv) > 2 else 200000
    repeats = int(sys.argv[3]) if len(sys.argv) > 3 else 3
    keep = os.environ.get("RV_BENCH_KEEP")
    work = keep or tempfile.mkdtemp(prefix="rv-bench-")
    os.makedirs(work, exist_ok=True)
    text = generate(rows)
    cases = [
        ("utf8-comma", text.encode("utf-8")),
        ("utf8-pipe", generate(rows, "|").encode("utf-8")),
        ("cp1252", text.encode("cp1252", "replace")),
        ("utf16le", b"\xff\xfe" + text.encode("utf-16-le")),
        ("ebcdic37", text.encode("cp037", "replace")),
    ]
    print("%-12s %10s %10s %10s" % ("case", "MB", "best s", "MB/s"))
    try:
        for name, data in cases:
            src = os.path.join(work, name + ".csv")
            with open(src, "wb") as f:
                f.write(data)
            best = None
            for _ in range(repeats):
                t = time.perf_counter()
                p = subprocess.run([binary, "-c", CONFIG, "-e", os.path.join(work, name + ".err.csv"),
                                    "-o", "*NONE" if errors_only else os.path.join(work, name + ".out.csv"), src],
                                   stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
                dt = time.perf_counter() - t
                if p.returncode not in (0, 1):
                    sys.exit("%s: exit %d: %s" % (name, p.returncode, p.stderr.decode(errors="replace")))
                best = dt if best is None else min(best, dt)
            mb = len(data) / 1e6
            print("%-12s %10.1f %10.3f %10.1f" % (name, mb, best, mb / best))
    finally:
        if not keep:
            shutil.rmtree(work)


if __name__ == "__main__":
    main()
