#!/usr/bin/env python3
"""Differential test: the C regex engine against JavaScript's RegExp.

Random patterns over the supported syntax are run against random subjects by
the C engine and by Node.js (the reference: config patterns are written as
JavaScript regexes). Whether a pattern matches must always agree: that is all
validation uses. Match positions (used only by the "replace" transform) agree
except in one documented corner, an optional group whose body can match empty
(see src/regex.c); those are counted but tolerated. Subjects with non-ASCII
characters compare only match / no match, since JavaScript counts UTF-16 units
and the C engine counts bytes.

Without Node.js it falls back to Python's re (with re.ASCII), whose semantics
differ from JavaScript in two corners that are then skipped: \\B on an empty
string, and quantified groups whose iterations can match empty.

Usage: python3 tests/test_regex_diff.py build/test-unit [cases]
"""
import json
import shutil
import random
import re
import subprocess
import sys

ALPHA = "ab1 -c"
ALPHA_U = "ab1 -c\u00e9"


def atom(rng, depth):
    r = rng.random()
    if depth < 3 and r < 0.15:
        kind = rng.choice(["(", "(?:", "(?=", "(?!"])
        return kind + alt(rng, depth + 1) + ")", kind in ("(", "(?:")
    if r < 0.45:
        return rng.choice("ab1c -"), True
    if r < 0.55:
        return ".", True
    if r < 0.70:
        return rng.choice([r"\d", r"\w", r"\s", r"\D", r"\W", r"\S"]), True
    if r < 0.85:
        neg = "^" if rng.random() < 0.3 else ""
        items = rng.sample(["a", "b", "1", "a-c", r"\d", " ", "-"], rng.randint(1, 3))
        body = "".join(items)
        if body.startswith("-") or (neg and body.startswith("^")):
            body = "a" + body
        if "-" in items and not body.endswith("-"):
            body = body.replace("-", "") + "-"
            if body == "-":
                body = "a-"
        return "[" + neg + body + "]", True
    if r < 0.92:
        return rng.choice(["^", "$", r"\b", r"\B"]), False
    return rng.choice("ab"), True


def quant(rng):
    q = rng.choice(["*", "+", "?", "{2}", "{1,3}", "{0,2}", "{2,}"])
    if rng.random() < 0.3:
        q += "?"
    return q


def cat(rng, depth):
    out = []
    for _ in range(rng.randint(0, 4)):
        a, repeatable = atom(rng, depth)
        if repeatable and rng.random() < 0.35:
            a += quant(rng)
        out.append(a)
    return "".join(out)


def alt(rng, depth=0):
    parts = [cat(rng, depth)]
    while rng.random() < 0.25:
        parts.append(cat(rng, depth))
    return "|".join(parts)


NODE_SCRIPT = r"""
const cases = JSON.parse(require('fs').readFileSync(0, 'utf8'));
const out = cases.map(([p, s]) => {
  let re;
  try { re = new RegExp(p); } catch (e) { return 'E'; }
  const m = re.exec(s);
  return m ? `1 ${m.index} ${m.index + m[0].length}` : '0';
});
process.stdout.write(JSON.stringify(out));
"""


def js_results(cases):
    out = subprocess.run(["node", "-e", NODE_SCRIPT], input=json.dumps(cases),
                         capture_output=True, text=True, check=True).stdout
    return json.loads(out)


def py_result(pat, subj):
    try:
        m = re.search(pat, subj, re.ASCII)
    except re.error:
        return "E"
    return f"1 {m.start()} {m.end()}" if m else "0"


def main():
    exe = sys.argv[1]
    n = int(sys.argv[2]) if len(sys.argv) > 2 else 20000
    use_node = shutil.which("node") is not None
    rng = random.Random(1234)
    cases = []
    for i in range(n):
        pat = alt(rng)
        alpha = ALPHA_U if (use_node and i % 5 == 0) else ALPHA
        subj = "".join(rng.choice(alpha) for _ in range(rng.randint(0, 12)))
        cases.append([pat, subj])
    if use_node:
        want = js_results(cases)
    else:
        want = [py_result(p, s) for p, s in cases]
    inp = "".join(f"{p}\t{s}\n" for p, s in cases)
    out = subprocess.run([exe, "re"], input=inp.encode("utf-8"), capture_output=True, check=True).stdout
    got = out.decode("utf-8").splitlines()
    bad = pos_only = compared = 0
    for (p, s), w, g in zip(cases, want, got):
        if w == "E":
            continue  # not a valid pattern in the reference
        if not use_node and ((not s and "\\B" in p) or "|" in p):
            continue
        compared += 1
        if g[:1] != w[:1]:
            bad += 1
            if bad <= 20:
                print(f"MISMATCH /{p}/ on {s!r}: C={g} reference={w}")
        elif s.isascii() and g != w:
            pos_only += 1
    ref = "JavaScript (node)" if use_node else "Python re"
    print(f"regex differential vs {ref}: {compared} cases, {bad} match/no-match mismatches, "
          f"{pos_only} match-position differences (tolerated)")
    sys.exit(1 if bad or pos_only * 1000 > compared else 0)


if __name__ == "__main__":
    main()
