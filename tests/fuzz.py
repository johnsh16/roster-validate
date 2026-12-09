#!/usr/bin/env python3
"""Fuzz the binary (build it with sanitizers: make build/asan/roster-validate)
with mutated inputs and configs. Every run must end with a documented exit
code and no sanitizer report.

Usage: python3 tests/fuzz.py build/asan/roster-validate [iterations]
"""
import json
import os
import random
import subprocess
import sys
import tempfile

CODES = {0, 1, 2, 10, 11, 12, 20, 21, 30, 31, 40}
BASE_ROWS = [
    '10001,Smith,1980-02-09,OH',
    '"10002","Lee, Ann","2/9/1980",IN',
    '10003|Kim|19800209|TX',
    '10004;"García ""JR""";Feb 9 1980;',
    '"10005\r\nx",Park,,OH',
]
CONFIG = {
    "options": {"dedupe": "row"},
    "columns": [
        {"sequence": 1, "name": "ID", "regex": "^\\d{5}$", "ifFail": "dropRow"},
        {"sequence": 2, "name": "Name", "regex": ["^[A-Za-z' -]+$", "^(?=.*a).+$"], "ifFail": "clearColumn",
         "transform": [{"name": "replace", "pattern": "\\s+|(?:)", "with": " "}, "trim"]},
        {"sequence": 3, "name": "DOB", "ifFail": "dropRow", "transform": "date"},
        {"sequence": 4, "name": "ST", "regex": "^$|^[A-Z]{2}$", "ifFail": "clearColumn",
         "transform": ["upper", {"name": "pad", "length": 2, "char": "é"}], "validateAfterTransform": True},
    ],
}


def mutate(rng, data: bytes) -> bytes:
    b = bytearray(data)
    for _ in range(rng.randint(1, 20)):
        op = rng.random()
        if not b or op < 0.3:
            b[rng.randint(0, len(b)):rng.randint(0, len(b))] = bytes(rng.randint(0, 255) for _ in range(rng.randint(1, 6)))
        elif op < 0.5:
            i = rng.randrange(len(b))
            b[i] = rng.choice(b'",;|\t\r\n \xef\xbb\xbf\xc3\x00\xff\xfe' + bytes([rng.randint(0, 255)]))
        elif op < 0.7:
            i = rng.randrange(len(b))
            del b[i:i + rng.randint(1, 8)]
        else:
            i = rng.randrange(len(b))
            j = rng.randrange(len(b))
            b[i:i] = b[j:j + rng.randint(1, 40)]
    return bytes(b)


def main():
    exe = sys.argv[1]
    iters = int(sys.argv[2]) if len(sys.argv) > 2 else 500
    rng = random.Random(7)
    cfg_text = json.dumps(CONFIG).encode()
    failures = 0
    with tempfile.TemporaryDirectory() as d:
        inp, conf, err, out = (os.path.join(d, n) for n in ("in.csv", "c.json", "e.csv", "o.csv"))
        for i in range(iters):
            rows = [rng.choice(BASE_ROWS) for _ in range(rng.randint(0, 30))]
            data = "\n".join(rows).encode("utf-8")
            enc = rng.random()
            if enc < 0.1:
                data = data.decode().encode("utf-16")
            elif enc < 0.15:
                data = data.decode().encode("cp037", "replace")
            data = mutate(rng, data) if rng.random() < 0.8 else data
            c = mutate(rng, cfg_text) if rng.random() < 0.25 else cfg_text
            with open(inp, "wb") as f:
                f.write(data)
            with open(conf, "wb") as f:
                f.write(c)
            # some runs are errors only (-o *NONE): no cleaned file
            o = "*NONE" if rng.random() < 0.2 else out
            # and some read from memory, as the CLOB procedure does
            how = rng.random()
            mode = ["--clob"] if how < 0.15 else ["--memory"] if how < 0.25 else []
            p = subprocess.run([exe] + mode + ["-c", conf, "-e", err, "-o", o, inp], capture_output=True)
            text = p.stderr.decode("utf-8", "replace")
            if p.returncode not in CODES or "Sanitizer" in text or "runtime error" in text:
                failures += 1
                keep = os.path.join(os.getcwd(), f"fuzz-fail-{i}")
                os.makedirs(keep, exist_ok=True)
                for src, name in ((inp, "in.csv"), (conf, "c.json")):
                    with open(src, "rb") as fi, open(os.path.join(keep, name), "wb") as fo:
                        fo.write(fi.read())
                print(f"iteration {i}: exit {p.returncode}\n{text[:2000]}")
                if failures >= 5:
                    break
    print(f"fuzz: {iters} runs, {failures} failures")
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
