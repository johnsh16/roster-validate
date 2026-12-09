#!/usr/bin/env python3
"""End-to-end tests: run the roster-validate binary on generated files.

Usage: python3 tests/test_cli.py build/roster-validate
"""
import csv
import io
import json
import os
import stat
import subprocess
import sys
import tempfile
import time
import unittest

EXE = None
HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)

# A small schema used by most tests.
CONFIG = {
    "columns": [
        {"sequence": 1, "name": "Member ID", "regex": "^\\d{5}$", "ifFail": "dropRow"},
        {"sequence": 2, "name": "Last Name", "regex": "^[A-Za-z' -]+$", "ifFail": "clearColumn"},
        {"sequence": 3, "name": "DOB", "ifFail": "dropRow", "transform": "date"},
        {"sequence": 4, "name": "State", "regex": ["^$", "^[A-Z]{2}$"], "ifFail": "clearColumn"},
    ]
}
HEADER = "row,column,value,error,outcome"


class Case(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = self.tmp.name

    def tearDown(self):
        self.tmp.cleanup()

    def path(self, name):
        return os.path.join(self.dir, name)

    def write(self, name, data):
        p = self.path(name)
        with open(p, "wb") as f:
            f.write(data.encode("utf-8") if isinstance(data, str) else data)
        return p

    def config(self, cfg=None, options=None):
        cfg = json.loads(json.dumps(cfg or CONFIG))
        if options:
            cfg.setdefault("options", {}).update(options)
        return self.write("config.json", json.dumps(cfg, indent=1))

    def run_rv(self, data, cfg=None, options=None, out=True, extra=None):
        inp = self.write("in.csv", data)
        conf = self.config(cfg, options)
        args = [EXE, "-c", conf, "-e", self.path("errors.csv")]
        if out:
            args += ["-o", self.path("out.csv")]
        args += (extra or []) + [inp]
        p = subprocess.run(args, capture_output=True)
        self.stderr = p.stderr.decode("utf-8", "replace")
        return p.returncode

    def read(self, name):
        with open(self.path(name), "rb") as f:
            return f.read().decode("utf-8")

    def rows(self, name="out.csv"):
        return list(csv.reader(io.StringIO(self.read(name), newline="")))

    def errors(self):
        rows = self.rows("errors.csv")
        self.assertEqual(rows[0], HEADER.split(","))
        return rows[1:]


class Basics(Case):
    def test_valid_file(self):
        rc = self.run_rv("Member ID,Last Name,DOB,State\n10001,Smith,1980-02-09,OH\n10002,O'Brien,1975-12-31,\n")
        self.assertEqual(rc, 0, self.stderr)
        self.assertEqual(self.read("out.csv"),
                         '"10001","Smith","1980-02-09","OH"\r\n"10002","O\'Brien","1975-12-31",""\r\n')
        self.assertEqual(self.read("errors.csv"), HEADER + "\r\n")
        self.assertIn("Validated 2 rows: 2 written, 0 dropped", self.stderr)
        self.assertIn("header row skipped", self.stderr)

    def test_clear_column(self):
        rc = self.run_rv("10001,Sm1th,1980-02-09,OH\n10002,Jones,1980-02-09,Ohio\n")
        self.assertEqual(rc, 1)
        self.assertEqual(self.rows(), [["10001", "", "1980-02-09", "OH"], ["10002", "Jones", "1980-02-09", ""]])
        self.assertEqual(self.errors(), [
            ["1", "2", "Sm1th", "Last Name not formatted correctly", "Field cleared and uploaded"],
            ["2", "4", "Ohio", "State not formatted correctly", "Field cleared and uploaded"],
        ])

    def test_drop_row(self):
        rc = self.run_rv("10001,Smith,1980-02-09,OH\n1002,Sm1th,1980-02-09,OH\n10003,Lee,1980-02-09,OH\n")
        self.assertEqual(rc, 1)
        self.assertEqual([r[0] for r in self.rows()], ["10001", "10003"])
        # The clearColumn error in a dropped row says the patient was not uploaded.
        self.assertEqual(self.errors(), [
            ["2", "1", "1002", "Member ID not formatted correctly", "Patient not uploaded"],
            ["2", "2", "Sm1th", "Last Name not formatted correctly", "Patient not uploaded"],
        ])

    def test_regex_array_any_match(self):
        rc = self.run_rv("10001,Smith,1980-02-09,\n10002,Smith,1980-02-09,OH\n10003,Smith,1980-02-09,O\n")
        self.assertEqual(rc, 1)
        self.assertEqual(self.errors(), [["3", "4", "O", "State not formatted correctly", "Field cleared and uploaded"]])

    def test_transform_takes_precedence(self):
        # DOB has a transform and no regex: the transform output replaces the field.
        rc = self.run_rv("10001,Smith,2/9/1980,OH\n10002,Smith,Feb 30 1980,OH\n")
        self.assertEqual(rc, 1)
        self.assertEqual(self.rows(), [["10001", "Smith", "1980-02-09", "OH"]])
        self.assertEqual(self.errors(), [["2", "3", "Feb 30 1980", "DOB not formatted correctly", "Patient not uploaded"]])

    def test_transform_skips_regex_unless_asked(self):
        cfg = json.loads(json.dumps(CONFIG))
        cfg["columns"][3] = {"sequence": 4, "name": "State", "regex": "^[A-Z]{2}$", "ifFail": "clearColumn",
                             "transform": "upper"}
        rc = self.run_rv("10001,Smith,1980-02-09,ohio\n", cfg)
        self.assertEqual(rc, 0)  # regex not checked after the transform
        self.assertEqual(self.rows()[0][3], "OHIO")
        cfg["columns"][3]["validateAfterTransform"] = True
        rc = self.run_rv("10001,Smith,1980-02-09,ohio\n10002,Smith,1980-02-09,oh\n", cfg)
        self.assertEqual(rc, 1)
        self.assertEqual(self.rows(), [["10001", "Smith", "1980-02-09", ""], ["10002", "Smith", "1980-02-09", "OH"]])
        self.assertEqual(self.errors(), [["1", "4", "ohio", "State not formatted correctly", "Field cleared and uploaded"]])

    def test_error_values_are_quoted(self):
        rc = self.run_rv('10001,"Smith, Jr ""J""",1980-02-09,OH\n')
        self.assertEqual(rc, 1)
        raw = self.read("errors.csv").splitlines()[1]
        self.assertEqual(raw, '1,2,"Smith, Jr ""J""",Last Name not formatted correctly,Field cleared and uploaded')

    def test_counts_in_verbose(self):
        self.run_rv("10001,Smith,1980-02-09,OH\n10001,Smith,1980-02-09,OH\nx,Smith,1980-02-09,OH\n", extra=["-v"])
        self.assertIn("rows_read=3 rows_written=1 rows_dropped=2 duplicates=1", self.stderr)


class Duplicates(Case):
    def test_exact_duplicates(self):
        rc = self.run_rv("10001,Smith,1980-02-09,OH\n10002,Lee,1980-02-09,OH\n10001,Smith,1980-02-09,OH\n")
        self.assertEqual(rc, 1)
        self.assertEqual(len(self.rows()), 2)
        self.assertEqual(self.errors(), [["3", "", "", "Duplicate of row 1", "Patient not uploaded"]])

    def test_duplicates_after_normalising(self):
        # Same patient, different date format and padding: the same row once cleaned.
        rc = self.run_rv("10001,Smith,1980-02-09,OH\n 10001 ,Smith,02/09/1980,OH\n")
        self.assertEqual(rc, 1)
        self.assertEqual(self.errors(), [["2", "", "", "Duplicate of row 1", "Patient not uploaded"]])

    def test_dedupe_by_key(self):
        rc = self.run_rv("10001,Smith,1980-02-09,OH\n10001,Smyth,1980-02-09,IN\n10002,Smith,1980-02-09,OH\n",
                         options={"dedupe": [1, 3]})
        self.assertEqual(rc, 1)
        self.assertEqual([r[1] for r in self.rows()], ["Smith", "Smith"])
        self.assertEqual(self.errors(), [["2", "", "", "Duplicate key of row 1", "Patient not uploaded"]])

    def test_dedupe_off(self):
        rc = self.run_rv("10001,Smith,1980-02-09,OH\n10001,Smith,1980-02-09,OH\n", options={"dedupe": "none"})
        self.assertEqual(rc, 0)
        self.assertEqual(len(self.rows()), 2)

    def test_dropped_rows_are_not_remembered(self):
        rc = self.run_rv("1,Smith,1980-02-09,OH\n1,Smith,1980-02-09,OH\n")
        self.assertEqual(rc, 2)
        self.assertEqual([e[3] for e in self.errors()], ["Member ID not formatted correctly"] * 2)


class Shapes(Case):
    def test_delimiters(self):
        for d in ["|", "\t", ";", ","]:
            with self.subTest(delimiter=repr(d)):
                data = "\n".join(d.join(r) for r in [
                    ["10001", "Smith", "1980-02-09", "OH"], ["10002", "Lee", "1981-03-10", "IN"]]) + "\n"
                self.assertEqual(self.run_rv(data), 0, self.stderr)
                self.assertEqual(self.rows()[1], ["10002", "Lee", "1981-03-10", "IN"])

    def test_quoted_fields(self):
        data = '10001,"Smith ""Jr""",1980-02-09,OH\r\n"10002","Lee\r\nAnn",1980-02-09,"IN"\r\n'
        cfg = json.loads(json.dumps(CONFIG))
        cfg["columns"][1]["regex"] = "^.+$"
        self.assertEqual(self.run_rv(data, cfg), 0, self.stderr)
        self.assertEqual(self.rows(), [["10001", 'Smith "Jr"', "1980-02-09", "OH"],
                                       ["10002", "Lee Ann", "1980-02-09", "IN"]])

    def test_pipe_with_commas_in_data(self):
        data = "10001|Smith, John|1980-02-09|OH\n10002|Lee, Ann|1980-02-09|IN\n"
        cfg = json.loads(json.dumps(CONFIG))
        cfg["columns"][1]["regex"] = "^.+$"
        self.assertEqual(self.run_rv(data, cfg), 0, self.stderr)
        self.assertIn("delimiter '|'", self.stderr)
        self.assertEqual(self.rows()[0][1], "Smith, John")

    def test_no_final_newline_bom_cr_only(self):
        self.assertEqual(self.run_rv("﻿10001,Smith,1980-02-09,OH\r10002,Lee,1980-02-09,IN"), 0, self.stderr)
        self.assertEqual([r[0] for r in self.rows()], ["10001", "10002"])

    def test_wrong_field_count(self):
        rc = self.run_rv("10001,Smith,1980-02-09,OH\n10002,Lee,1980-02-09,OH,extra\n"
                         "10004,Park,1980-02-09,OH,,\n")
        self.assertEqual(rc, 1)
        self.assertEqual([r[0] for r in self.rows()], ["10001", "10004"])  # trailing empty fields are fine
        self.assertEqual(self.errors(), [
            ["2", "", "", "Row has 5 fields; expected 4", "Patient not uploaded"],
        ])

    def test_short_rows_padded(self):
        # Missing fields at the end of a row are empty, and checked as empty fields.
        rc = self.run_rv("10001,Smith,1980-02-09,OH\n10002,Lee,1980-02-09\n10003\n")
        self.assertEqual(rc, 1, self.stderr)
        self.assertEqual(self.rows(), [["10001", "Smith", "1980-02-09", "OH"],
                                       ["10002", "Lee", "1980-02-09", ""],
                                       ["10003", "", "", ""]])
        self.assertEqual(self.errors(), [["3", "2", "", "Last Name not formatted correctly",
                                          "Field cleared and uploaded"]])
        # Every row short: still a fit.
        rc = self.run_rv("10002,Lee,1980-02-09\n10003,Kim,1980-02-09\n")
        self.assertEqual(rc, 0, self.stderr)
        self.assertEqual(self.rows()[1], ["10003", "Kim", "1980-02-09", ""])

    def test_unterminated_quote(self):
        rc = self.run_rv('10001,Smith,1980-02-09,OH\n10002,"Lee,1980-02-09,OH\n10003,Kim,1980-02-09,OH\n')
        self.assertEqual(rc, 1)
        self.assertEqual(len(self.rows()), 1)
        self.assertEqual(self.errors(), [["2", "", "", "Unterminated quoted field (missing closing quote)",
                                          "Patient not uploaded"]])

    def test_blank_and_empty_rows_skipped(self):
        rc = self.run_rv("10001,Smith,1980-02-09,OH\n\n,,,\n   \n10002,Lee,1980-02-09,IN\n,,,\n")
        self.assertEqual(rc, 0)
        self.assertEqual(len(self.rows()), 2)
        self.assertIn("3 empty rows skipped", self.stderr)

    def test_row_numbers_are_input_lines(self):
        data = '10001,"Smith\nJr",1980-02-09,OH\n\n10002,Le3,1980-02-09,IN\n'
        cfg = json.loads(json.dumps(CONFIG))
        cfg["columns"][1]["regex"] = "^[A-Za-z ]+$"
        self.assertEqual(self.run_rv(data, cfg), 1)
        self.assertEqual(self.errors()[0][0], "4")

    def test_trimming_and_controls(self):
        # A tab and a control character become spaces, then fields are trimmed.
        rc = self.run_rv("  10001\t,Smith\x01,1980-02-09,OH\n", options={"delimiter": ","})
        self.assertEqual(rc, 0, self.stderr)
        self.assertEqual(self.rows()[0][:2], ["10001", "Smith"])

    def test_no_trim(self):
        rc = self.run_rv(" 10001,Smith,1980-02-09,OH\n", options={"trimFields": False})
        self.assertEqual(rc, 2)
        self.assertEqual(self.errors()[0][2], " 10001")

    def test_header_detection(self):
        # No header: the first row is data.
        self.assertEqual(self.run_rv("10001,Smith,1980-02-09,OH\n"), 0)
        self.assertNotIn("header", self.stderr)
        self.assertEqual(len(self.rows()), 1)
        # A header with different names still fails the patterns: skipped.
        self.assertEqual(self.run_rv("ID,Surname,Birth Date,ST\n10001,Smith,1980-02-09,OH\n"), 0)
        self.assertIn("header row skipped", self.stderr)
        # header: false keeps it (and it fails validation).
        rc = self.run_rv("ID,Surname,Birth Date,ST\n10001,Smith,1980-02-09,OH\n", options={"header": False})
        self.assertEqual(rc, 1)

    def test_output_header(self):
        self.run_rv("ID,Surname,Birth Date,ST\n10001,Smith,1980-02-09,OH\n", options={"outputHeader": "config"})
        self.assertEqual(self.rows()[0], ["Member ID", "Last Name", "DOB", "State"])
        self.run_rv("ID,Surname,Birth Date,ST\n10001,Smith,1980-02-09,OH\n", options={"outputHeader": "input"})
        self.assertEqual(self.rows()[0], ["ID", "Surname", "Birth Date", "ST"])

    def test_lf_output(self):
        self.run_rv("10001,Smith,1980-02-09,OH\n", options={"lineEnding": "lf"})
        self.assertEqual(self.read("out.csv"), '"10001","Smith","1980-02-09","OH"\n')
        self.assertEqual(self.read("errors.csv"), HEADER + "\n")


class Encodings(Case):
    ROWS = "10001,García,1980-02-09,OH\n10002,Zoë,1980-02-09,IN\n"

    def check(self, data):
        cfg = json.loads(json.dumps(CONFIG))
        cfg["columns"][1]["regex"] = "^[A-Za-z\\u00C0-\\u00FF]+$"
        self.assertEqual(self.run_rv(data, cfg), 0, self.stderr)
        self.assertEqual([r[1] for r in self.rows()], ["García", "Zoë"])

    def test_utf8(self):
        self.check(self.ROWS.encode("utf-8"))

    def test_utf16(self):
        self.check(b"\xff\xfe" + self.ROWS.encode("utf-16-le"))
        self.check(self.ROWS.encode("utf-16-be"))

    def test_windows_1252(self):
        self.check(self.ROWS.encode("cp1252"))
        self.assertIn("Windows-1252", self.stderr)

    def test_mixed(self):
        data = ("10003,José,1980-02-09,OH\n10004,Renée,1980-02-09,OH\n10005,André,1980-02-09,OH\n"
                .encode("utf-8") + self.ROWS.encode("cp1252"))
        cfg = json.loads(json.dumps(CONFIG))
        cfg["columns"][1]["regex"] = "^[A-Za-z\\u00C0-\\u00FF]+$"
        self.assertEqual(self.run_rv(data, cfg), 0, self.stderr)
        self.assertEqual(self.rows()[3][1], "García")

    def test_ebcdic(self):
        self.check(self.ROWS.replace("\n", "\x85").encode("cp037"))
        self.assertIn("EBCDIC", self.stderr)

    def test_forced_encoding(self):
        data = self.ROWS.encode("cp500")
        cfg = json.loads(json.dumps(CONFIG))
        cfg["columns"][1]["regex"] = "^[A-Za-z\\u00C0-\\u00FF]+$"
        cfg["options"] = {"encoding": "500"}
        self.assertEqual(self.run_rv(data, cfg), 0, self.stderr)

    def test_config_in_ebcdic(self):
        inp = self.write("in.csv", "10001,Smith,1980-02-09,OH\n")
        conf = self.write("config.json", json.dumps(CONFIG, indent=1).encode("cp037"))
        p = subprocess.run([EXE, "-c", conf, "-e", self.path("errors.csv"), "-o", self.path("out.csv"), inp],
                           capture_output=True)
        self.assertEqual(p.returncode, 0, p.stderr)


class Files(Case):
    def test_in_place(self):
        inp = self.write("in.csv", "10001,Smith,1980-02-09,OH\n1,Lee,1980-02-09,OH\n")
        os.chmod(inp, 0o640)
        conf = self.config()
        p = subprocess.run([EXE, "-c", conf, "-e", self.path("errors.csv"), inp], capture_output=True)
        self.assertEqual(p.returncode, 1, p.stderr)
        self.assertEqual(self.read("in.csv"), '"10001","Smith","1980-02-09","OH"\r\n')
        self.assertEqual(stat.S_IMODE(os.stat(inp).st_mode), 0o640)
        self.assertEqual(sorted(os.listdir(self.dir)), ["config.json", "errors.csv", "in.csv"])

    def assert_untouched(self, original):
        self.assertEqual(self.read("in.csv"), original)
        self.assertFalse(os.path.exists(self.path("out.csv")))
        self.assertFalse(os.path.exists(self.path("errors.csv")))
        self.assertEqual([f for f in os.listdir(self.dir) if f.endswith(".tmp")], [])

    def test_missing_input(self):
        conf = self.config()
        p = subprocess.run([EXE, "-c", conf, "-e", self.path("e.csv"), self.path("nope.csv")], capture_output=True)
        self.assertEqual(p.returncode, 20)
        self.assertIn("cannot open the input file: No such file", p.stderr.decode())

    def test_missing_config(self):
        inp = self.write("in.csv", "x")
        p = subprocess.run([EXE, "-c", self.path("nope.json"), "-e", self.path("errors.csv"), inp], capture_output=True)
        self.assertEqual(p.returncode, 11)
        self.assert_untouched("x")

    def test_bad_config(self):
        inp = self.write("in.csv", "10001,Smith,1980-02-09,OH\n")
        conf = self.write("config.json", '{"columns": [{"name": "A", "regex": "(", "ifFail": "dropRow"}]}')
        p = subprocess.run([EXE, "-c", conf, "-e", self.path("errors.csv"), inp], capture_output=True)
        self.assertEqual(p.returncode, 12)
        self.assertIn("column 1 (A): bad regex", p.stderr.decode())
        self.assert_untouched("10001,Smith,1980-02-09,OH\n")

    def test_bad_encoding_option(self):
        rc = self.run_rv("10001,Smith,1980-02-09,OH\n", options={"encoding": "klingon"})
        self.assertEqual(rc, 12)

    def test_error_file_same_as_input(self):
        inp = self.write("in.csv", "10001,Smith,1980-02-09,OH\n")
        conf = self.config()
        p = subprocess.run([EXE, "-c", conf, "-e", inp, inp], capture_output=True)
        self.assertEqual(p.returncode, 10)
        self.assertEqual(self.read("in.csv"), "10001,Smith,1980-02-09,OH\n")

    def test_missing_arguments(self):
        p = subprocess.run([EXE, "-c", "x"], capture_output=True)
        self.assertEqual(p.returncode, 10)

    def test_wrong_file(self):
        rc = self.run_rv("a,b,c,d,e,f\ng,h,i,j,k,l\n")
        self.assertEqual(rc, 21)
        self.assertIn("no row fits the 4 fields", self.stderr)
        self.assert_untouched("a,b,c,d,e,f\ng,h,i,j,k,l\n")

    def test_single_column_file(self):
        rc = self.run_rv("abc\ndef\n")
        self.assertEqual(rc, 21)
        self.assertIn("could not detect the input's delimiter", self.stderr)

    def test_empty_input(self):
        self.assertEqual(self.run_rv(""), 2)
        self.assertEqual(self.read("out.csv"), "")
        self.assertEqual(self.read("errors.csv"), HEADER + "\r\n")
        self.assertIn("no data rows", self.stderr)

    def test_all_rows_dropped(self):
        self.assertEqual(self.run_rv("1,Smith,1980-02-09,OH\n2,Lee,1980-02-09,OH\n"), 2)

    def test_unwritable_output(self):
        inp = self.write("in.csv", "10001,Smith,1980-02-09,OH\n")
        conf = self.config()
        p = subprocess.run([EXE, "-c", conf, "-e", self.path("errors.csv"), "-o", "/nonexistent/dir/out.csv", inp],
                           capture_output=True)
        self.assertEqual(p.returncode, 30)
        self.assertIn("cannot create the output file", p.stderr.decode())
        self.assertFalse(os.path.exists(self.path("errors.csv")))

    def test_input_is_directory(self):
        conf = self.config()
        p = subprocess.run([EXE, "-c", conf, "-e", self.path("errors.csv"), self.dir], capture_output=True)
        self.assertEqual(p.returncode, 20)


class Example(Case):
    def test_example_config_33_columns(self):
        with open(os.path.join(ROOT, "examples", "roster-config.json")) as f:
            cfg_text = f.read()
        conf = self.write("config.json", cfg_text)
        good = ["A10001", "García", "José", "M", "jr", "2/9/1980", "Male", "123-45-6789", "1 Main St", "",
                "Springfield", "oh", "2134", "(555) 123-4567", "", "jose@example.com", "en", "1", "H", "",
                "1EG4TE5MK73", "PLAN1", "G-100", "01/01/2025", "", "1234567890", "Dr Who", "12-3456789", "1",
                "S10001", "med", "1.25", "2025-06-30 10:15:00"]
        bad = list(good)
        bad[0] = "B20002"
        bad[7] = "000-12-3456"   # SSN: cleared
        bad[12] = "123"          # zip padded to 00123
        bad[13] = "555-1234"     # phone: cleared
        bad[5] = "13/45/1980"    # DOB: row dropped
        out = io.StringIO()
        w = csv.writer(out, delimiter="|", lineterminator="\n")
        w.writerow(["Member ID", "Last Name"] + ["c%d" % i for i in range(3, 34)])
        w.writerow(good)
        w.writerow(bad)
        w.writerow(good)  # duplicate
        inp = self.write("in.csv", out.getvalue())
        p = subprocess.run([EXE, "-c", conf, "-e", self.path("errors.csv"), "-o", self.path("out.csv"), inp],
                           capture_output=True)
        self.assertEqual(p.returncode, 1, p.stderr)
        rows = self.rows()
        self.assertEqual(len(rows), 1)
        r = rows[0]
        self.assertEqual(r[4], "JR")
        self.assertEqual(r[5], "1980-02-09")
        self.assertEqual(r[6], "M")
        self.assertEqual(r[11], "OH")
        self.assertEqual(r[12], "02134")
        self.assertEqual(r[13], "5551234567")
        self.assertEqual(r[23], "2025-01-01")
        self.assertEqual(r[28], "01")
        self.assertEqual(r[30], "MED")
        self.assertEqual(r[32], "2025-06-30")
        errs = self.errors()
        self.assertEqual(errs, [
            ["3", "6", "13/45/1980", "Date of Birth not formatted correctly", "Patient not uploaded"],
            ["3", "8", "000-12-3456", "SSN not formatted correctly", "Patient not uploaded"],
            ["3", "14", "555-1234", "Home Phone not formatted correctly", "Patient not uploaded"],
            ["4", "", "", "Duplicate of row 2", "Patient not uploaded"],
        ])


class Large(Case):
    def test_large_file(self):
        n = 200000
        parts = ["Member ID,Last Name,DOB,State\n"]
        for i in range(n):
            if i % 100 == 99:
                parts.append(parts[-1])  # an exact duplicate
                continue
            state = "OH" if i % 1000 else "Ohio"
            parts.append(f'{10000 + i % 90000},"Smith-{chr(97 + i % 26)}",{1 + i % 12}/{1 + i % 28}/19{50 + i % 50},{state}\n')
        data = "".join(parts)
        t = time.time()
        rc = self.run_rv(data, extra=["-v"])
        elapsed = time.time() - t
        self.assertEqual(rc, 1, self.stderr)
        rows = self.rows()
        errs = self.errors()
        state_errs = [e for e in errs if e[3] == "State not formatted correctly"]
        dups = [e for e in errs if e[3].startswith("Duplicate")]
        self.assertEqual(len(errs), len(state_errs) + len(dups))
        self.assertEqual(len(dups), n // 100)
        self.assertEqual(len(rows) + len(dups), n)
        # a cleared State in a row that is then a duplicate is reported as not uploaded
        self.assertLessEqual(len(state_errs), n // 1000)
        print(f"\n  {n} rows in {elapsed:.2f}s", file=sys.stderr)


class ErrorsOnly(Case):
    """-o *NONE: the error file and counts of a full run, and no cleaned file."""

    DATA = ("Member ID,Last Name,DOB,State\n10001,Smith,1980-02-09,oh\n10002,Lee,02/30/1980,IN\n"
            "10003,O'Brien,1975-12-31,\n10001,Smith,1980-02-09,oh\nx,Kim,1980-01-01,TX\n")

    def test_same_errors_as_full_run(self):
        rc_full = self.run_rv(self.DATA, extra=["-v"])
        full_err, full_msg = self.read("errors.csv"), self.stderr
        os.remove(self.path("out.csv"))
        rc = self.run_rv(self.DATA, out=False, extra=["-o", "*NONE", "-v"])
        self.assertEqual(rc, rc_full, self.stderr)
        self.assertEqual(self.read("errors.csv"), full_err)
        self.assertEqual(self.stderr.splitlines()[1], full_msg.splitlines()[1])  # the counts
        self.assertIn("2 to write, 3 dropped", self.stderr)
        self.assertIn("Errors only: no cleaned file was written.", self.stderr)
        self.assertFalse(os.path.exists(self.path("out.csv")))
        self.assertEqual([f for f in os.listdir(self.dir) if f.endswith(".tmp")], [])

    def test_input_is_not_replaced(self):
        rc = self.run_rv(self.DATA, out=False, extra=["-o", " *none "])
        self.assertEqual(rc, 1, self.stderr)
        self.assertEqual(self.read("in.csv"), self.DATA)

    def test_no_rows_to_write(self):
        rc = self.run_rv("1,Smith,1980-02-09,OH\n", out=False, extra=["-o", "*NONE"])
        self.assertEqual(rc, 2)
        self.assertIn("0 to write", self.stderr)

    def test_error_file_still_checked(self):
        inp = self.write("in.csv", self.DATA)
        p = subprocess.run([EXE, "-c", self.config(), "-e", inp, "-o", "*NONE", inp], capture_output=True)
        self.assertEqual(p.returncode, 10)
        self.assertEqual(self.read("in.csv"), self.DATA)


class MemoryInput(Case):
    """--memory and --clob: the input read through a source callback and the
    error CSV written through a sink, as the CLOB procedure does."""

    DATA = ErrorsOnly.DATA

    def test_memory_same_as_file(self):
        for data in (self.DATA, self.DATA.encode("cp1252") + b"10004,M\xfcller,1980-01-01,OH\n"):
            rc_file = self.run_rv(data)
            want = self.read("errors.csv"), self.read("out.csv"), self.stderr
            os.remove(self.path("out.csv"))
            os.remove(self.path("errors.csv"))
            rc = self.run_rv(data, extra=["--memory"])
            self.assertEqual(rc, rc_file, self.stderr)
            self.assertEqual((self.read("errors.csv"), self.read("out.csv"), self.stderr), want)

    def test_clob_reads_utf8_without_detection(self):
        rc = self.run_rv(self.DATA, extra=["--clob"])
        self.assertEqual(rc, 1, self.stderr)
        self.assertIn("Input: UTF-8,", self.stderr)

    def test_no_file_to_replace(self):
        rc = self.run_rv(self.DATA, out=False, extra=["--memory"])
        self.assertEqual(rc, 10)
        self.assertIn("cannot be replaced", self.stderr)
        self.assertFalse(os.path.exists(self.path("errors.csv")))
        self.assertEqual(self.read("in.csv"), self.DATA)


class ClobEntry(Case):
    """src/ile_clob.sqlc, translated by tests/sqlc_mock.py and run against an
    in-memory LOB mock by tests/clob_driver.c (built by make)."""

    DATA = ErrorsOnly.DATA

    def driver(self, data, output="*NONE", env=None, small=False, cfg=None):
        inp = self.write("in.csv", data)
        exe = os.path.join(os.path.dirname(EXE), "clob-driver-small" if small else "clob-driver")
        if not os.path.exists(exe):
            self.skipTest("%s not built" % exe)
        e = dict(os.environ, **(env or {}))
        p = subprocess.run([exe, self.config(cfg), output, inp, self.path("clob.csv")],
                           capture_output=True, env=e)
        self.assertEqual(p.returncode, 0, p.stderr)
        out = p.stdout.decode("utf-8").split("\n")
        self.stats = p.stderr.decode("utf-8")
        return int(out[0]), out[1], [int(x) for x in out[2:7]], self.read("clob.csv")

    def cli(self, data, output="*NONE"):
        rc = self.run_rv(data, out=False, extra=["--clob", "-o", output if output != "out" else self.path("out.csv")])
        return rc, self.stderr.strip(), self.read("errors.csv") if os.path.exists(self.path("errors.csv")) else ""

    def test_same_as_cli(self):
        for output in ("*NONE", "out"):
            rc, msg, counts, errs = self.driver(self.DATA, output if output == "*NONE" else self.path("c-out.csv"))
            crc, cmsg, cerrs = self.cli(self.DATA, output)
            self.assertEqual((rc, msg, errs), (crc, cmsg, cerrs))
            self.assertEqual(counts, [5, 2, 3, 1, 5])
        self.assertEqual(self.read("c-out.csv"), self.read("out.csv"))

    def test_large_error_csv_in_pieces(self):
        # About 6 MB of errors: more than one 4 MB CONCAT, and several SUBSTRs.
        rows = "".join("%d,Sm1th,1980-02-%02d,Ohio\n" % (10000 + i % 90000, 1 + i % 28) for i in range(60000))
        rc, msg, counts, errs = self.driver(rows, env={"MOCK_STATS": "1"})
        self.assertEqual(rc, 1, msg)
        self.assertGreater(len(errs), 4 * 1024 * 1024)
        self.assertRegex(self.stats, r"concat [2-9]")
        self.cli(rows)
        self.assertEqual(errs, self.read("errors.csv"))

    def test_empty_output_path_refused(self):
        rc, msg, counts, errs = self.driver(self.DATA, output="")
        self.assertEqual(rc, 10)
        self.assertIn("cannot be replaced", msg)
        self.assertEqual(errs, "")

    def test_bad_config(self):
        rc, msg, counts, errs = self.driver(self.DATA, cfg={"columns": []})
        self.assertEqual(rc, 12)
        self.assertEqual(errs, "")

    def test_length_fails(self):
        rc, msg, counts, errs = self.driver(self.DATA, env={"MOCK_FAIL_LENGTH": "1"})
        self.assertEqual(rc, 20)
        self.assertEqual(msg, "Cannot read the input CLOB (SQLCODE -423).")
        self.assertEqual(errs, "")

    def test_read_once(self):
        # UTF-8 is not analysed: the CLOB is read once, front to back (the
        # mock fails the run if a SUBSTR goes back or skips ahead).
        rows = "10001,Smith,1980-02-09,OH\n" * 100000
        rc, msg, counts, errs = self.driver(rows, env={"MOCK_STATS": "1"})
        self.assertEqual(rc, 1, msg)
        self.assertIn("substr %d " % ((len(rows) + 1048575) // 1048576), self.stats)

    def test_character_split_between_pieces(self):
        # A 2-byte character across the 1 MB SUBSTR boundary, at each offset.
        cfg = {"columns": [{"sequence": 1, "name": "ID", "regex": "^\\d{5}$", "ifFail": "dropRow"},
                           {"sequence": 2, "name": "Name", "regex": "^(M\u00fcller)+ *$", "ifFail": "clearColumn"}]}
        body = "".join("%05d,%s\n" % (10000 + i % 90000, "M\u00fcller" * (1 + i % 3)) for i in range(70000))
        for pad in range(4):
            rc, msg, counts, errs = self.driver("99999,M\u00fcller" + " " * pad + "\n" + body, cfg=cfg)
            self.assertEqual(rc, 0, msg)
            self.assertEqual(errs, HEADER + "\r\n")

    def test_single_byte_ccsid(self):
        # A Windows-1252 CLOB: Db2 converts each 1 MB piece to UTF-8, which is
        # longer (\u00e9 is 2 bytes, \u20ac 3), and the read position must
        # still advance by the CLOB's own bytes.
        rows = "".join("%05d,M\u00fcller \u20ac,1980-02-%02d,%s\n" % (10000 + i % 90000, 1 + i % 28, "OH" if i % 7 else "Ohio")
                       for i in range(100000))
        data = rows.encode("cp1252")
        self.assertGreater(len(data), 2 * 1048576)
        rc, msg, counts, errs = self.driver(data, env={"MOCK_CCSID": "1252", "MOCK_STATS": "1"})
        self.assertRegex(self.stats, r"substr [3-9]")
        rc_file = self.run_rv(data, out=False, extra=["-o", "*NONE"])
        self.assertEqual(rc, rc_file, msg)
        self.assertEqual(errs, self.read("errors.csv"))
        self.assertEqual(msg.split(" Input:")[0], self.stderr.strip().split(" Input:")[0])
        self.assertIn("Input: Windows-1252", self.stderr)

    def test_substr_fails(self):
        # The first piece, and a piece after the error CSV has started.
        rows = "10001,Smith,1980-02-09,OH\n" + "10002,Sm1th,1980-02-09,OH\n" * 100000
        for n in ("1", "2"):
            rc, msg, counts, errs = self.driver(rows, env={"MOCK_FAIL_SUBSTR": n})
            self.assertEqual(rc, 20, msg)
            self.assertIn("(SQLCODE -423)", msg)
            self.assertEqual(errs, "")

    def test_concat_fails(self):
        rc, msg, counts, errs = self.driver(self.DATA, env={"MOCK_FAIL_CONCAT": "1"})
        self.assertEqual(rc, 30, msg)
        self.assertIn("(SQLCODE -904)", msg)
        self.assertEqual(errs, "")

    def test_error_csv_too_large_for_a_clob(self):
        # clob-driver-small allows a 300 KB CLOB.
        rows = "".join("%d,Sm1th,1980-02-09,Ohio\n" % (10000 + i) for i in range(5000))
        rc, msg, counts, errs = self.driver(rows, small=True)
        self.assertEqual(rc, 30, msg)
        self.assertNotIn("SQLCODE", msg)
        self.assertEqual(errs, "")


class PatientRosterExample(Case):
    """examples/patient-roster-errors: a 5000-row roster with every kind of
    error, and the output worked out by tools/gen_patient_roster.py."""
    EXAMPLE = os.path.join(ROOT, "examples", "patient-roster-errors")

    def expected(self, name):
        with open(os.path.join(self.EXAMPLE, name), "rb") as f:
            return f.read().decode("utf-8")

    def test_generator_reproduces_the_example(self):
        subprocess.run([sys.executable, os.path.join(ROOT, "tools", "gen_patient_roster.py"), self.dir],
                       check=True, capture_output=True)
        for name in ("roster.csv", "expected-errors.csv", "expected-clean.csv", "expected-summary.txt"):
            self.assertEqual(self.read(name), self.expected(name), name)

    def test_output_matches_expected(self):
        conf = os.path.join(ROOT, "examples", "patient-roster-config.json")
        p = subprocess.run([EXE, "-c", conf, "-e", self.path("errors.csv"), "-o", self.path("out.csv"),
                            os.path.join(self.EXAMPLE, "roster.csv")], capture_output=True)
        summary = dict(l.split("=", 1) for l in self.expected("expected-summary.txt").splitlines())
        self.assertEqual(p.returncode, int(summary["RC"]))
        self.assertEqual(p.stderr.decode("utf-8").strip(), summary["MSG"])
        self.assertEqual(self.read("errors.csv"), self.expected("expected-errors.csv"))
        self.assertEqual(self.read("out.csv"), self.expected("expected-clean.csv"))


if __name__ == "__main__":
    EXE = os.path.abspath(sys.argv.pop(1))
    unittest.main(verbosity=1)
