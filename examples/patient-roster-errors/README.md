# Patient roster with validation errors

A 5000-row roster for [`../patient-roster-config.json`](../patient-roster-config.json)
with every kind of error the service reports, and the output the service is
expected to give for it.

| File | What it is |
|---|---|
| `roster.csv` | The input: UTF-8, comma-delimited, CRLF, with a header row (5,131 lines). |
| `expected-errors.csv` | The error CSV (2,562 error rows). |
| `expected-clean.csv` | The cleaned roster (4,050 rows). |
| `expected-summary.txt` | The return code, `MSG` and the counts. |

Expected result:

```
RC=1
MSG=Validated 5001 rows: 4050 written, 951 dropped (331 duplicates), 1551 fields cleared, 3867 transformed; 2562 errors logged. Input: UTF-8, delimiter ',', header row skipped, 40 empty rows skipped.
```

To check a build:

```bash
build/roster-validate -c examples/patient-roster-config.json -e /tmp/errors.csv -o /tmp/clean.csv examples/patient-roster-errors/roster.csv
```

```bash
cmp /tmp/errors.csv examples/patient-roster-errors/expected-errors.csv && cmp /tmp/clean.csv examples/patient-roster-errors/expected-clean.csv
```

`make test` does this too (`PatientRosterExample` in `tests/test_cli.py`).

## How it was made

`python3 tools/gen_patient_roster.py examples/patient-roster-errors` writes all
four files. It is deterministic (fixed seed), so running it again gives the same
bytes. The expected output is **not** produced by running roster-validate. The
generator works it out from the rules in the config (it reads the regexes and
the Gender map from the config file) and from docs/CONFIG.md. Every difference
between it and the service was traced to a case the generator had not modeled.

## What is in it

About 62% of rows are valid. The rest:

**Field errors** (one to three bad fields in a row), for every column with a rule:

| Column | Bad values used | `ifFail` |
|---|---|---|
| 1 File Date | empty, `2026/03/27`, `13/45/2026`, `March 27, 2026`, `27-Mar-2026`, `03/27/26`, `Mar 07, 2026` (a leading zero with a comma matches no pattern), `3/27/2026 10:30`, `TBD` | clear |
| 2 Assigning Authority Code | 51 characters | clear |
| 3 Facility MRN, 4 First Name, 6 Last Name | empty; over 256 characters (including 257 accented characters) | drop |
| 14 Patient DOB | empty, `13/45/1980`, `1980/02/09`, `02-09-1980`, `February 9, 1980`, `Feb 09, 1980`, `02/09/80`, `1980-02-09T00:00`, `0/1/1980`, `unknown` | drop |
| 18 SSN | `123-45-67890`, `SSN 123-45-6789`, `123 - 45 - 6789` (over 11 characters) | clear |
| 19 Consent | `Maybe`, `2`, `Yes please`, `T`, `Y/N`, `Denied` | clear |
| 20 Primary Care Provider NPI | 33 digits | clear |
| 5, 8–13, 15–17, 21–33 | 257 characters | clear |

A `clearColumn` error in a row that is dropped anyway shows `Patient not uploaded`.

**Values at the limit that pass:** exactly 50, 256 and 32 characters (also with
multi-byte characters such as `é` and `ü`, since the regexes count characters,
not bytes), an 11-character SSN, `02/30/2026` and `2/31/1999` (the date regexes
do not check the calendar), `31/12/1999`, `Jul 1, 1997`, `19970701`.

**Gender** (column 7) never fails: the map turns anything else, empty
included, into `U`. Each value it changes (`m`, `Male`, `X`, `Other`, empty)
counts as transformed.

**Whole-row problems:**

- Too many fields (`Row has 34 fields; expected 33` or `35`).
- A trailing delimiter (34 fields, the last empty): accepted.
- Short rows (3, 6, 10, 13, 20 or 32 fields): the missing fields count as
  empty, so rows shorter than 14 fields lose the required DOB and are dropped,
  and the others are written with 33 fields.
- Exact duplicates: `Duplicate of row N`.
- Duplicates once normalized: Gender written differently (`M` and `male`)
  and padding around First Name.
- A duplicate of a row that had a field cleared: the copy's field errors show
  `Patient not uploaded`, followed by its `Duplicate of row N` line.
- Two rows that differ only in a File Date that both have cleared (for example
  `TBD` and `Jan 5th 2026`): the second is a duplicate, because rows are compared
  after clearing.
- A copy of a row that was dropped for an error: dropped again with the same
  errors, and not counted as a duplicate (dropped rows are not remembered).
- Rows of only commas or only spaces: skipped and counted as empty rows.
  Fully blank lines: skipped and **not** counted (see below).
- Quoted fields with embedded line breaks (LF and CRLF), tabs and control
  characters: they become spaces, so the value passes, and every later row
  number moves down one line, matching the line in the file.
- The last record opens a quote that never closes, so it runs to the end of
  the file: `Unterminated quoted field (missing closing quote)`.

## Behavior worth knowing

These are from the service as it is, and the expected files follow it:

- A line break in a quoted field becomes a space before the regex is checked.
  So `^.{0,256}$` accepts `"123 Main St` + line break + `Apt 4"`, and the
  cleaned file has `123 Main St Apt 4`.
- A completely empty line is skipped without being counted in
  `N empty rows skipped`. A line of spaces or of commas is counted. Here 9
  blank lines are not in the count of 40. docs/CONFIG.md says blank lines are
  counted.
