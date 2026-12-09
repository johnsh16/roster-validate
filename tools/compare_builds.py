#!/usr/bin/env python3
"""Check that two builds behave identically: same exit code, same cleaned CSV,
same error CSV and same message, byte for byte.

    python3 tools/compare_builds.py OLD_BINARY NEW_BINARY [ITERATIONS] [ROWS]

Runs both on messy inputs from the fuzzer (mutated rows and configs, several
encodings) and on the benchmark rosters (examples/roster-config.json, every
encoding tools/bench.py makes). Use it for changes meant to make the program
faster without changing what it does.
"""
import json
import os
import random
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "tests"))
sys.path.insert(0, HERE)
import bench  # noqa: E402
import fuzz  # noqa: E402

EXAMPLE = os.path.join(HERE, "..", "examples", "roster-config.json")


def run(exe, d, tag, conf, inp):
    err, out = os.path.join(d, tag + ".e"), os.path.join(d, tag + ".o")
    for f in (err, out):
        if os.path.exists(f):
            os.remove(f)
    p = subprocess.run([exe, "-c", conf, "-e", err, "-o", out, inp], capture_output=True)
    files = []
    for f in (out, err):
        with open(f, "rb") if os.path.exists(f) else open(os.devnull, "rb") as fh:
            files.append(fh.read())
    return p.returncode, p.stderr, files[0], files[1]


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        sys.exit(2)
    old, new = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
    iters = int(sys.argv[3]) if len(sys.argv) > 3 else 1000
    rows = int(sys.argv[4]) if len(sys.argv) > 4 else 20000
    rng = random.Random(11)
    cfg_text = json.dumps(fuzz.CONFIG).encode()
    diffs = cases = 0
    with tempfile.TemporaryDirectory() as d:
        inp, conf = os.path.join(d, "in.csv"), os.path.join(d, "c.json")

        def check(name, cfg):
            nonlocal diffs, cases
            cases += 1
            a = run(old, d, "a", cfg, inp)
            b = run(new, d, "b", cfg, inp)
            if a != b:
                diffs += 1
                what = [k for k, x, y in zip(("exit code", "message", "output", "errors"), a, b) if x != y]
                print(f"{name}: differs in {', '.join(what)}")

        for i in range(iters):
            data = "\n".join(rng.choice(fuzz.BASE_ROWS) for _ in range(rng.randint(0, 30))).encode("utf-8")
            enc = rng.random()
            if enc < 0.1:
                data = data.decode().encode("utf-16")
            elif enc < 0.15:
                data = data.decode().encode("cp037", "replace")
            data = fuzz.mutate(rng, data) if rng.random() < 0.8 else data
            c = fuzz.mutate(rng, cfg_text) if rng.random() < 0.25 else cfg_text
            with open(inp, "wb") as f:
                f.write(data)
            with open(conf, "wb") as f:
                f.write(c)
            check(f"fuzz iteration {i}", conf)

        text = bench.generate(rows)
        for name, data in (("utf8", text.encode()), ("pipe", bench.generate(rows, "|").encode()),
                           ("cp1252", text.encode("cp1252", "replace")),
                           ("utf16", b"\xff\xfe" + text.encode("utf-16-le")),
                           ("ebcdic", text.encode("cp037", "replace"))):
            with open(inp, "wb") as f:
                f.write(data)
            check(f"bench roster {name}", EXAMPLE)
    print(f"compare: {cases} cases, {diffs} differences")
    sys.exit(1 if diffs else 0)


if __name__ == "__main__":
    main()
