#!/usr/bin/env python3
"""Generate a large patient roster full of validation errors, and the output
roster-validate is expected to give for it with examples/patient-roster-config.json.

    python3 tools/gen_patient_roster.py [--rows N] [--seed S] OUTDIR

Writes to OUTDIR:

    roster.csv               the input roster (UTF-8, comma-delimited, CRLF, header row)
    expected-errors.csv      the error CSV
    expected-clean.csv       the cleaned roster
    expected-summary.txt     the return code, the message and the counts

The expected output is not produced by running roster-validate. It is worked
out here from the rules in the config (regexes and the Gender map, read from
the config file) and the documented behavior in docs/CONFIG.md: trimming, the
order of error rows, outcomes, duplicates compared after cleared fields and
transforms, short and long rows, blank rows, row numbers that count the lines
of multi-line fields, and an unterminated quote at the end of the file. The
output is deterministic for a given --rows and --seed.

Two-digit years are never used, so the expected output does not depend on
the year the check is run.
"""
import argparse
import json
import os
import random
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
CONFIG = os.path.join(HERE, "..", "examples", "patient-roster-config.json")

OUT_CLEARED = "Field cleared and uploaded"
OUT_DROPPED = "Patient not uploaded"

FIRST = ["Ann", "Bob", "Chloé", "David", "Eve", "Frank", "Grace", "Héctor", "Ivy", "Jo", "Zoë", "Łukasz",
         "Mary Kate", "José", "Siobhán", "Nguyễn Văn", "O'Neil"]
MIDDLE = ["", "", "", "A", "Lee", "Marie", "J.", "Ann-Marie"]
LAST = ["Smith", "Johnson", "O'Brien", "García", "Nguyen", "Lee", "Brown-Jones", "Müller", "Davis",
        "St. James", "van der Berg", "Ødegaard", "Smith, Jr."]
STREETS = ["Main St", "Oak Ave", "Elm St", "Maple Dr", "Cedar Ln", "1st Ave NE", "Martin Luther King Jr Blvd"]
CITIES = [("Portland", "OR"), ("Salem", "OR"), ("Seattle", "WA"), ("Fort Worth", "TX"), ("St. Louis", "MO"),
          ("Coeur d'Alene", "ID"), ("Winston-Salem", "NC"), ("Boise", "ID")]
INSURERS = [("AET01", "Aetna"), ("BCBS7", "Blue Cross Blue Shield"), ("UHC22", "UnitedHealthcare"),
            ("CIG03", "Cigna"), ("MCD00", "Medicaid, State of Oregon")]
CREDS = ["MD", "DO", "NP", "PA-C", "RN", "MD, PhD"]
LISTS = ["", "Diabetes", "CHF", "High Risk", "Annual Wellness"]
MONTHS = ["Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"]

# Valid Gender inputs (they are mapped to M, F or U by the transform).
GENDERS = ["M", "F", "Male", "Female", "m", "f", "male", "FEMALE", "U", "X", "Unknown", "Other", ""]
CONSENT_OK = ["Y", "Yes", "yes", "Permit", "1", "N", "No", "Deny", "0", "N/A", "NA", "na", "not asked", "NOT ASKED", ""]


def load_config(path):
    with open(path, encoding="utf-8") as f:
        cfg = json.load(f)  # plain JSON: the config has no comments
    cols = {}
    for c in cfg["columns"]:
        regs = c.get("regex", [])
        if isinstance(regs, str):
            regs = [regs]
        cols[c["sequence"]] = {
            "name": c["name"],
            "clear": c["ifFail"].lower() == "clearcolumn",
            "regex": [js_regex(r) for r in regs],
            "map": c.get("transform"),
        }
    ncols = max(cols)
    assert sorted(cols) == list(range(1, ncols + 1))
    return cfg, cols, ncols


def js_regex(p):
    """A config pattern as a Python regex with JavaScript's meaning for the
    patterns used here: (?i) at the start, and $ only at the very end of the
    field (Python's $ would also match before a final newline)."""
    flags = 0
    if p.startswith("(?i)"):
        flags = re.IGNORECASE
        p = p[4:]
    return re.compile(p.replace("$", r"\Z"), flags)


def parsed(v):
    """A field as the parser hands it on: control characters (C0, DEL, C1),
    line breaks in a quoted field included (CRLF as one), become spaces; then the field is
    trimmed (trimFields)."""
    v = v.replace("\r\n", "\n")
    v = "".join(" " if ord(c) < 0x20 or 0x7F <= ord(c) <= 0x9F else c for c in v)
    return v.strip(" \u00a0")


class Oracle:
    """Applies the config the way docs/CONFIG.md describes."""

    def __init__(self, cols, ncols):
        self.cols = cols
        self.ncols = ncols
        self.line = 2  # the first data row; line 1 is the header
        self.seen = {}  # fingerprint of a written row -> its row number
        self.errors = []
        self.clean = []
        self.n = dict(read=0, written=0, dropped=0, dups=0, cleared=0, transformed=0, errors=0, blank=0)

    def field(self, seq, value):
        """-> (ok, output value, transformed)"""
        col = self.cols[seq]
        if col["map"]:
            t = col["map"]
            out = t["default"]
            for k, v in t["values"].items():
                if k.lower() == value.lower():
                    out = v
                    break
            return True, out, out != value
        ok = any(r.search(value) for r in col["regex"])
        return ok, value, False

    def record(self, fields, nlines=1, unterminated=False):
        """fields: the record's field values as the parser gives them (untrimmed).
        Returns "kept", "cleared" (kept, with a field cleared), "dropped" (for a
        field error), "dup", or None (a blank, too long or unterminated row)."""
        row = self.line
        self.line += nlines
        if fields == []:
            return  # a blank line is not a record: skipped, and not counted
        if not unterminated and all(parsed(f) == "" for f in fields):
            self.n["blank"] += 1
            return
        self.n["read"] += 1
        if unterminated:
            self.err(row, "", "", "Unterminated quoted field (missing closing quote)", OUT_DROPPED)
            self.n["dropped"] += 1
            return
        fields = [parsed(f) for f in fields]
        while len(fields) > self.ncols and fields[-1] == "":
            fields.pop()
        if len(fields) > self.ncols:
            self.err(row, "", "", "Row has %d fields; expected %d" % (len(fields), self.ncols), OUT_DROPPED)
            self.n["dropped"] += 1
            return
        fields += [""] * (self.ncols - len(fields))
        out, errs, drop = [], [], False
        for seq in range(1, self.ncols + 1):
            ok, v, xf = self.field(seq, fields[seq - 1])
            self.n["transformed"] += xf
            if ok:
                out.append(v)
                continue
            col = self.cols[seq]
            errs.append((seq, fields[seq - 1], col["name"] + " not formatted correctly", col["clear"]))
            if col["clear"]:
                self.n["cleared"] += 1
                out.append("")
            else:
                drop = True
                out.append(v)
        dup = None if drop else self.seen.get(tuple(out))
        kept = not drop and dup is None
        for seq, val, msg, clear in errs:
            self.err(row, seq, val, msg, OUT_CLEARED if clear and kept else OUT_DROPPED)
        if dup is not None:
            self.err(row, "", "", "Duplicate of row %d" % dup, OUT_DROPPED)
            self.n["dups"] += 1
        if kept:
            self.seen[tuple(out)] = row
            self.clean.append(out)
            self.n["written"] += 1
            return "cleared" if errs else "kept"
        self.n["dropped"] += 1
        return "dup" if dup is not None else "dropped"

    def err(self, row, seq, val, msg, outcome):
        self.errors.append((row, seq, val, msg, outcome))
        self.n["errors"] += 1


# ------------------------------------------------------------ CSV text

def csv_in(v):
    """Quote a field for the input file when it needs it."""
    if any(c in v for c in ',"\n\r'):
        return '"' + v.replace('"', '""') + '"'
    return v


def csv_err(v):
    """The error CSV quotes only when needed (see put_err_field)."""
    v = str(v)
    if any(c in v for c in ',"\n\r') or (v and (v[0] == " " or v[-1] == " ")):
        return '"' + v.replace('"', '""') + '"'
    return v


def csv_clean(v):
    return '"' + v.replace('"', '""') + '"'


# ------------------------------------------------------------ values

def long_text(rnd, n, alphabet="abcdefghijklmnopqrstuvwxyz "):
    s = "".join(rnd.choice(alphabet) for _ in range(n))
    return "X" + s[1:-1] + "Z"  # no space at either end: it would be trimmed


def date_forms(rnd, y, m, d):
    """y-m-d written in one of the seven formats the date regexes accept."""
    mon = MONTHS[m - 1]
    return rnd.choice([
        "%02d/%02d/%04d" % (m, d, y), "%d/%d/%04d" % (m, d, y), "%d %s %04d" % (d, mon, y),
        "%04d-%02d-%02d" % (y, m, d), "%02d/%02d/%04d" % (d, m, y) if d > 12 else "%04d-%d-%d" % (y, m, d),
        "%s %d, %04d" % (mon, d, y), "%s %02d %04d" % (mon, d, y), "%04d%02d%02d" % (y, m, d),
    ])


def good_row(rnd, i):
    city, state = rnd.choice(CITIES)
    ins_id, ins_name = rnd.choice(INSURERS)
    first, last = rnd.choice(FIRST), rnd.choice(LAST)
    f = [
        date_forms(rnd, 2026, rnd.randint(1, 11), rnd.randint(1, 28)),        # 1 File Date
        rnd.choice(["", "ACME", "2.16.840.1.113883.3.1234", "ST-MARYS"]),       # 2 Assigning Authority Code
        "MRN%07d" % i,                                                          # 3 Facility MRN
        first,                                                                  # 4 First Name
        rnd.choice(MIDDLE),                                                     # 5 Middle Name
        last,                                                                   # 6 Last Name
        rnd.choice(GENDERS),                                                    # 7 Gender
        "%d %s" % (rnd.randint(1, 9999), rnd.choice(STREETS)),                  # 8 Address 1
        rnd.choice(["", "", "Apt %d" % rnd.randint(1, 400), 'Bldg "B", floor 2']),  # 9 Address 2
        city,                                                                   # 10 City
        state,                                                                  # 11 State
        rnd.choice(["97201", "97201-1234", "02134", "83814"]),                  # 12 Zip
        rnd.choice(["", "(503) 555-%04d" % rnd.randint(0, 9999), "503.555.0100"]),  # 13 Home Phone
        date_forms(rnd, rnd.randint(1930, 2024), rnd.randint(1, 12), rnd.randint(1, 28)),  # 14 DOB
        rnd.choice(["", "INS%08d" % rnd.randint(0, 99999999)]),                 # 15 Insurance ID
        ins_id,                                                                 # 16 Insurance Company ID
        ins_name,                                                               # 17 Insurance Company Name
        rnd.choice(["", "%03d-%02d-%04d" % (rnd.randint(100, 665), rnd.randint(1, 99), rnd.randint(1, 9999)),
                    "%09d" % rnd.randint(100000000, 665999999)]),               # 18 SSN
        rnd.choice(CONSENT_OK),                                                 # 19 Consent
        rnd.choice(["", "%010d" % rnd.randint(1000000000, 1999999999)]),        # 20 PCP NPI
        rnd.choice(["", "R%06d" % rnd.randint(0, 999999)]),                     # 21 Receiving MRN
        rnd.choice(["", "HIE-NW"]),                                             # 22 Receiving AA Code
        rnd.choice(["", "Pat", "Sam"]),                                         # 23 Receiving User First
        rnd.choice(["", "Reyes", "Okafor"]),                                    # 24 Receiving User Last
        rnd.choice(["", ""] + CREDS),                                           # 25 Credentials
        rnd.choice(["", "care.team@example.org"]),                              # 26 Email
        rnd.choice(["", "dr.reyes@direct.example.org"]),                        # 27 Direct Email
        rnd.choice(["", "%010d" % rnd.randint(1000000000, 1999999999)]),        # 28 Provider NPI
        rnd.choice(LISTS),                                                      # 29 Assigned List 1
        rnd.choice(LISTS),                                                      # 30 Assigned List 2
        rnd.choice(["", "VIP", "Spanish speaker"]),                             # 31 Custom 1
        rnd.choice(["", "x"]),                                                  # 32 Custom 2
        "",                                                                     # 33 Custom 3
    ]
    # Padding around a plain value is trimmed before it is checked.
    if rnd.random() < 0.05:
        k = rnd.choice([3, 4, 6, 10, 17])
        f[k] = "  " + f[k] + " "
    return f


# One bad value per column: (sequence, value or function of rnd).
BAD = [
    (1, ""), (1, "2026/03/27"), (1, "13/45/2026"), (1, "March 27, 2026"), (1, "27-Mar-2026"),
    (1, "03/27/26"), (1, "Mar 07, 2026"), (1, "3/27/2026 10:30"), (1, "TBD"),
    (2, lambda r: long_text(r, 51)), (2, lambda r: long_text(r, 49) + "\nW"),
    (3, ""), (3, lambda r: long_text(r, 257)),
    (4, ""), (4, lambda r: long_text(r, 257, "éa")),
    (5, lambda r: long_text(r, 257)),
    (6, ""), (6, lambda r: long_text(r, 300)),
    (8, lambda r: long_text(r, 257)),
    (9, lambda r: long_text(r, 257)), (10, lambda r: long_text(r, 257)), (11, lambda r: long_text(r, 257)),
    (12, lambda r: long_text(r, 257, "0123456789")), (13, lambda r: long_text(r, 257, "0123456789-")),
    (14, ""), (14, "13/45/1980"), (14, "1980/02/09"), (14, "02-09-1980"), (14, "February 9, 1980"),
    (14, "Feb 09, 1980"), (14, "02/09/80"), (14, "1980-02-09T00:00"), (14, "0/1/1980"), (14, "unknown"),
    (15, lambda r: long_text(r, 257)), (16, lambda r: long_text(r, 257)), (17, lambda r: long_text(r, 257)),
    (18, "123-45-67890"), (18, "SSN 123-45-6789"), (18, "123 - 45 - 6789"),
    (19, "Maybe"), (19, "2"), (19, "Yes please"), (19, "T"), (19, "Y/N"), (19, "Denied"),
    (20, lambda r: long_text(r, 33, "0123456789")),
    (21, lambda r: long_text(r, 257)), (22, lambda r: long_text(r, 257)), (23, lambda r: long_text(r, 257)),
    (24, lambda r: long_text(r, 257)), (25, lambda r: long_text(r, 257)), (26, lambda r: long_text(r, 257)),
    (27, lambda r: long_text(r, 257)), (28, lambda r: long_text(r, 257)), (29, lambda r: long_text(r, 257)),
    (30, lambda r: long_text(r, 257)), (31, lambda r: long_text(r, 257)), (32, lambda r: long_text(r, 257)),
    (33, lambda r: long_text(r, 257)),
]

# Values at the edge that pass: the regexes count characters, not bytes, and
# do not check the calendar. A line break in a quoted field becomes a space,
# so it passes too (and the record spans two lines of the file).
EDGE_OK = [
    (2, lambda r: long_text(r, 50)), (3, lambda r: long_text(r, 256)),
    (4, lambda r: long_text(r, 256, "éa")), (6, lambda r: long_text(r, 256, "ü")),
    (18, "123-45-6789"), (20, lambda r: long_text(r, 32, "0123456789")),
    (1, "02/30/2026"), (14, "2/31/1999"), (14, "31/12/1999"), (14, "Jul 1, 1997"), (14, "19970701"),
    (8, "123 Main St\nApt 4"), (4, "Mary\nKate"), (10, "Port\r\nland"), (29, "Diabetes\nCHF"),
    (32, "line one\nline two"), (2, lambda r: long_text(r, 48) + "\n"), (5, "\tTab\x01"),
]


def pick(rnd, v):
    return v(rnd) if callable(v) else v


# ------------------------------------------------------------ the roster

def generate(rows, seed):
    cfg, cols, ncols = load_config(CONFIG)
    rnd = random.Random(seed)
    o = Oracle(cols, ncols)
    lines = [",".join(csv_in(cols[s]["name"]) for s in range(1, ncols + 1))]
    kept_rows, dropped_rows, cleared_rows = [], [], []

    def emit(fields, text=None):
        text = text if text is not None else ",".join(csv_in(v) for v in fields)
        what = o.record(fields, nlines=text.count("\n") + 1)
        lines.append(text)
        if what in ("kept", "cleared"):
            kept_rows.append(fields)
        if what == "cleared":
            cleared_rows.append(fields)
        elif what == "dropped":
            dropped_rows.append(fields)

    i = 0
    while o.n["read"] < rows:
        i += 1
        r = rnd.random()
        if r < 0.62 or not kept_rows:
            emit(good_row(rnd, i))
        elif r < 0.84:
            # one to three bad fields
            f = good_row(rnd, i)
            for seq, v in rnd.sample(BAD, rnd.choice([1, 1, 1, 2, 3])):
                f[seq - 1] = pick(rnd, v)
            emit(f)
        elif r < 0.87:
            f = good_row(rnd, i)
            seq, v = rnd.choice(EDGE_OK)
            f[seq - 1] = pick(rnd, v)
            emit(f)
        elif r < 0.90:
            emit(list(rnd.choice(kept_rows)))  # exact duplicate
        elif r < 0.92:
            # duplicate after normalising: Gender spelled differently, padding
            f = list(rnd.choice(kept_rows))
            g = {"M": "male", "F": "Female"}.get(o.field(7, f[6].strip(" "))[1], "unknown")
            f[6] = g
            f[3] = "  " + f[3].strip(" ") + "  " if "," not in f[3] and "\n" not in f[3] else f[3]
            emit(f)
        elif r < 0.93 and cleared_rows:
            # duplicate of a row with a cleared field: the copy's errors say
            # "Patient not uploaded", then "Duplicate of row N"
            emit(list(rnd.choice(cleared_rows)))
        elif r < 0.94 and dropped_rows:
            emit(list(rnd.choice(dropped_rows)))  # a copy of a dropped row is not a duplicate
        elif r < 0.95:
            f = good_row(rnd, i)
            f[0] = rnd.choice(["2026/01/05", "TBD", ""])  # two rows differing only in a cleared field
            emit(f)
            g = list(f)
            g[0] = "Jan 5th 2026"
            emit(g)
        elif r < 0.96:
            emit(good_row(rnd, i) + ["extra", "fields"][: rnd.choice([1, 2])])  # too many fields
        elif r < 0.965:
            emit(good_row(rnd, i) + [""])  # trailing delimiter: fine
        elif r < 0.975:
            # short row: the missing fields at the end are empty
            emit(good_row(rnd, i)[: rnd.choice([3, 6, 10, 13, 20, 32])])
        elif r < 0.985:
            # empty rows: skipped and counted; a blank line is skipped, not counted
            text = rnd.choice(["", ",,,,", ",".join([""] * 33), "  "])
            emit([] if text == "" else [""], text=text)
        else:
            emit(good_row(rnd, i))

    # The last record: a quote that is never closed runs to the end of the file.
    f = good_row(rnd, i + 1)
    # The rest of the file has no quote, so nothing closes it.
    text = ",".join(csv_in(v) for v in f[:8]) + ',"Suite 200, rear entrance\r\n' + \
        "use the side door, ring twice\r\n"
    o.record(None, unterminated=True)
    lines.append(text)
    roster = "\r\n".join(lines[:-1]) + "\r\n" + lines[-1]
    return roster, o


def write_expected(o, outdir):
    with open(os.path.join(outdir, "expected-errors.csv"), "w", encoding="utf-8", newline="") as f:
        f.write("row,column,value,error,outcome\r\n")
        for row, seq, val, msg, outcome in o.errors:
            f.write(",".join([str(row), str(seq), csv_err(val), csv_err(msg), csv_err(outcome)]) + "\r\n")
    with open(os.path.join(outdir, "expected-clean.csv"), "w", encoding="utf-8", newline="") as f:
        for r in o.clean:
            f.write(",".join(csv_clean(v) for v in r) + "\r\n")
    n = o.n
    plural = lambda k, one, many: "%d %s" % (k, one if k == 1 else many)
    msg = "Validated %s: %d written, %d dropped" % (plural(n["read"], "row", "rows"), n["written"], n["dropped"])
    if n["dups"]:
        msg += " (%s)" % plural(n["dups"], "duplicate", "duplicates")
    msg += ", %s cleared, %d transformed; %s logged. Input: UTF-8, delimiter ',', header row skipped" % (
        plural(n["cleared"], "field", "fields"), n["transformed"], plural(n["errors"], "error", "errors"))
    if n["blank"]:
        msg += ", %s skipped" % plural(n["blank"], "empty row", "empty rows")
    msg += "."
    rc = 2 if n["written"] == 0 else 1 if n["errors"] else 0
    with open(os.path.join(outdir, "expected-summary.txt"), "w", encoding="utf-8", newline="") as f:
        f.write("RC=%d\nMSG=%s\nREAD=%d\nWRITTEN=%d\nDROPPED=%d\nDUPS=%d\nERRORS=%d\n" % (
            rc, msg, n["read"], n["written"], n["dropped"], n["dups"], n["errors"]))
        f.write("FIELDS_CLEARED=%d\nFIELDS_TRANSFORMED=%d\nEMPTY_ROWS_SKIPPED=%d\n" % (
            n["cleared"], n["transformed"], n["blank"]))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--rows", type=int, default=5000)
    ap.add_argument("--seed", type=int, default=20261209)
    ap.add_argument("outdir")
    a = ap.parse_args()
    os.makedirs(a.outdir, exist_ok=True)
    roster, o = generate(a.rows, a.seed)
    with open(os.path.join(a.outdir, "roster.csv"), "w", encoding="utf-8", newline="") as f:
        f.write(roster)
    write_expected(o, a.outdir)
    print("%d rows read, %d written, %d dropped, %d errors" % (
        o.n["read"], o.n["written"], o.n["dropped"], o.n["errors"]), file=sys.stderr)


if __name__ == "__main__":
    main()
