#!/usr/bin/env python3
"""Tests for roster-clean (libcsv reader, no error CSV), mostly by comparing
its cleaned file with roster-validate's on the same input.

Usage: python3 tests/test_clean.py build/roster-clean build/roster-validate [N]
       N: random inputs for the differential test (default 1500)
"""
import json
import os
import random
import subprocess
import sys
import tempfile
import unittest

CLEAN = VALIDATE = None
N_RANDOM = 1500
HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
EXAMPLE = os.path.join(ROOT, "examples", "patient-roster-errors")

CONFIG = {
    "columns": [
        {"sequence": 1, "name": "Member ID", "regex": "^\\d{5}$", "ifFail": "dropRow"},
        {"sequence": 2, "name": "Last Name", "regex": "^[A-Za-z' ,\"-]*$", "ifFail": "clearColumn"},
        {"sequence": 3, "name": "DOB", "ifFail": "dropRow", "transform": "date"},
        {"sequence": 4, "name": "Note", "regex": ".*", "ifFail": "clearColumn"},
    ]
}


class Case(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = self.tmp.name

    def tearDown(self):
        self.tmp.cleanup()

    def path(self, name):
        return os.path.join(self.dir, name)

    def write(self, name, data):
        with open(self.path(name), "wb") as f:
            f.write(data.encode("utf-8") if isinstance(data, str) else data)
        return self.path(name)

    def config(self, options=None, cfg=None):
        cfg = json.loads(json.dumps(cfg or CONFIG))
        if options:
            cfg["options"] = options
        return self.write("config.json", json.dumps(cfg))

    def read(self, name):
        with open(self.path(name), "rb") as f:
            return f.read()

    def clean(self, data, options=None, args=None):
        """Run roster-clean on data; returns (code, cleaned bytes or None)."""
        inp = self.write("in.csv", data)
        conf = self.config(options)
        out = self.path("clean.csv")
        if os.path.exists(out):
            os.remove(out)
        p = subprocess.run([CLEAN, "-v", "-c", conf, "-o", out] + (args or []) + [inp], capture_output=True)
        self.stderr = p.stderr.decode("utf-8", "replace")
        return p.returncode, (self.read("clean.csv") if os.path.exists(out) else None)

    def validate(self, data, options=None):
        inp = self.write("in.csv", data)
        conf = self.config(options)
        out = self.path("valid.csv")
        if os.path.exists(out):
            os.remove(out)
        p = subprocess.run([VALIDATE, "-c", conf, "-e", self.path("errors.csv"), "-o", out, inp],
                           capture_output=True)
        return p.returncode, (self.read("valid.csv") if os.path.exists(out) else None)

    def same(self, data, options=None):
        a = self.clean(data, options)
        b = self.validate(data, options)
        self.assertEqual(a, b, "input %r options %r\n%s" % (data, options, self.stderr))
        return a


class Program(Case):
    def test_no_error_file(self):
        code, out = self.clean("12345,Smith,1980-02-09,x\n1234,Jones,1980-02-09,y\n")
        self.assertEqual(code, 1)
        self.assertEqual(out, b'"12345","Smith","1980-02-09","x"\r\n')
        self.assertEqual(sorted(os.listdir(self.dir)), ["clean.csv", "config.json", "in.csv"])
        self.assertIn("Cleaned 2 rows: 1 written, 1 dropped", self.stderr)
        self.assertNotIn("error", self.stderr)

    def test_in_place(self):
        inp = self.write("in.csv", "12345,Smith,1980-02-09,x\n")
        subprocess.run([CLEAN, "-c", self.config(), inp], check=True, capture_output=True)
        self.assertEqual(self.read("in.csv"), b'"12345","Smith","1980-02-09","x"\r\n')

    def test_none_refused(self):
        self.assertEqual(self.clean("12345,a,1980-01-01,x\n", args=["-o", "*NONE"])[0], 10)

    def test_missing_arguments(self):
        self.assertEqual(subprocess.run([CLEAN, self.write("in.csv", "x")], capture_output=True).returncode, 10)

    def test_failures_keep_their_codes(self):
        self.assertEqual(self.clean("only-one-field\nanother\n")[0], 21)
        p = subprocess.run([CLEAN, "-c", self.config(), self.path("missing.csv")], capture_output=True)
        self.assertEqual(p.returncode, 20)
        self.assertIn("cannot open the input file", p.stderr.decode())

    def test_example_matches_expected(self):
        conf = os.path.join(ROOT, "examples", "patient-roster-config.json")
        out = self.path("clean.csv")
        p = subprocess.run([CLEAN, "-c", conf, "-o", out, os.path.join(EXAMPLE, "roster.csv")], capture_output=True)
        self.assertEqual(p.returncode, 1)
        with open(os.path.join(EXAMPLE, "expected-clean.csv"), "rb") as f:
            self.assertEqual(self.read("clean.csv"), f.read())


class SameAsValidate(Case):
    """Inputs on which both readers must give the same cleaned file."""

    CASES = [
        "12345,Smith,1980-02-09,x\n",
        "12345,Smith,1980-02-09,x",                       # no final newline
        "12345,Smith,1980-02-09,x\r\n12346,Jones,02/09/1980,y\r\n",
        "12345,Smith,1980-02-09,x\r12346,Jones,02/09/1980,y\r",  # CR only
        '12345,"Smith, Jr",1980-02-09,"say ""hi"""\n',
        '12345,"O\'Neil\r\nII",1980-02-09,"a\nb\rc"\n',       # line breaks inside quotes
        '12345,  "Smith"  ,1980-02-09,x\n',                 # spaces around a quoted field
        "12345,Sm\"ith,1980-02-09,x\n",                     # quote inside an unquoted field
        "\n\n12345,Smith,1980-02-09,x\n\n\r\n,,,\n",        # blank and empty rows
        "Member ID,Last Name,DOB,Note\n12345,Smith,1980-02-09,x\n",  # header
        "12345,Smith,1980-02-09\n12346,Jones\n",            # short rows
        "12345,Smith,1980-02-09,x,,,\n",                    # trailing delimiters
        "12345,Smith,1980-02-09,x,extra\n12346,A,1980-01-01,y\n",
        "12345,\x01Sm\x7fith\t,1980-02-09, x \n",  # controls, tab, no-break spaces
        "12345,Smith,1980-02-09,\u0085x\n",                 # C1 control
        '12345,Smith,1980-02-09,"unterminated\n12346,A,1980-01-01,y\n',
        "12345,Smith,1980-02-09,x\n12345,Smith,02/09/1980,x\n",  # duplicates
        "﻿12345,Smïth,1980-02-09,x\n",            # BOM, UTF-8
    ]

    def test_cases(self):
        for data in self.CASES:
            self.same(data)

    def test_delimiters(self):
        for d in [";", "\t", "|", ":"]:
            self.same(d.join(["12345", '"Smith%sJr"' % d, "1980-02-09", "x"]) + "\n12346" + d + "A" + d + "1980-01-01" + d + "y\n")
            self.same("12345,Smith,1980-02-09,x\n", {"delimiter": d})

    def test_encodings(self):
        row = "12345,Müller,1980-02-09,x\r\n12346,A,1980-01-01,é\r\n"
        for enc in ["utf-16", "cp1252", "cp037"]:
            self.same(row.encode(enc))

    def test_options(self):
        data = "Member ID,Last Name,DOB,Note\n  12345 , Smith ,1980-02-09,x\n12346,A,1980-01-01,y\n"
        for opts in [{"header": True}, {"header": False}, {"outputHeader": "input"},
                     {"lineEnding": "lf"}, {"dedupe": "none"}]:
            self.same(data, opts)

    def test_large(self):
        rows = ["%05d,Name%d,1980-%02d-%02d,\"note, %d\"" % (i % 100000, i, i % 12 + 1, i % 28 + 1, i)
                for i in range(30000)]
        self.same("\r\n".join(rows) + "\r\n")

    def test_long_field(self):
        self.same('12345,Smith,1980-02-09,"%s"\n' % ("x\"\"y, " * 40000))

    def test_random(self):
        rnd = random.Random(1234)

        def field(trim):
            k = rnd.random()
            if k < 0.25:
                return rnd.choice(["12345", "1234", "54321", "abcde"])
            if k < 0.4:
                return rnd.choice(["1980-02-09", "02/09/1980", "13/45/1980", ""])
            body = "".join(rnd.choice("aB ,;\"'\t\x01 \u0085\r\n\r\nxyz")
                           for _ in range(rnd.randint(0, 12)))
            if k < 0.75:
                # with trim off, csv.c keeps spaces around the quotes and libcsv does not
                pad = (lambda: " " * rnd.randint(0, 2)) if trim else (lambda: "")
                return pad() + '"' + body.replace('"', '""') + '"' + pad()
            # unquoted: no line breaks or delimiters, and no quote where a
            # quoted field would start (the readers differ there, see docs/CLEAN.md)
            body = body.replace("\r", "").replace("\n", "").replace(",", "").lstrip(' \t"')
            return body if trim else body.strip(" \t")

        for _ in range(N_RANDOM):
            # The delimiter is fixed: on a detected one, the readers differ
            # wherever a quoted field is followed by other text.
            opts = {"delimiter": ","}
            opts.update(rnd.choice([{}, {"header": False}, {"trimFields": False}, {"dedupe": "none"}]))
            trim = opts.get("trimFields", True)
            rows = []
            for _ in range(rnd.randint(0, 6)):
                rows.append(",".join(field(trim) for _ in range(rnd.choice([1, 3, 4, 4, 4, 5]))))
            eol = rnd.choice(["\n", "\r\n", "\r"])
            data = eol.join(rows) + rnd.choice(["", eol, eol + eol])
            if rnd.random() < 0.1:
                data += '12345,"open'
            self.same(data, opts)


class KnownDifferences(Case):
    """Where libcsv reads a field differently from csv.c (docs/CLEAN.md)."""

    def test_text_after_closing_quote(self):
        # libcsv takes the quote before J as literal and stays inside the
        # quoted field, which then runs on to the next lone quote, here to
        # the end of the file: rows 2 and 3 become one unterminated record.
        data = '12345,A,1980-01-01,y\n12346,"Smith"Jr,1980-02-09,x\n12347,B,1980-01-01,z\n'
        code, out = self.clean(data)
        self.assertEqual((code, out), (1, b'"12345","A","1980-01-01","y"\r\n'))
        code, out = self.validate(data)
        self.assertEqual(out.count(b"\r\n"), 3)
        self.assertIn(b'"SmithJr"', out)

    def test_no_trim_drops_spaces_outside_quotes(self):
        data = '12345,  Smith  ,1980-02-09,"  x  "\n'
        opts = {"trimFields": False}
        self.assertEqual(self.clean(data, opts)[1], b'"12345","Smith","1980-02-09","  x  "\r\n')
        self.assertEqual(self.validate(data, opts)[1], b'"12345","  Smith  ","1980-02-09","  x  "\r\n')

    def test_tab_before_quote(self):
        _, out = self.clean('12345,\t"Smith, Jr",1980-02-09\n')
        self.assertEqual(out, b'"12345","Smith, Jr","1980-02-09",""\r\n')


if __name__ == "__main__":
    CLEAN = os.path.abspath(sys.argv.pop(1))
    VALIDATE = os.path.abspath(sys.argv.pop(1))
    if len(sys.argv) > 1 and sys.argv[1].isdigit():
        N_RANDOM = int(sys.argv.pop(1))
    unittest.main(verbosity=1)
