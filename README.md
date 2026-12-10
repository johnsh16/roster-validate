# roster-validate

Validates roster CSV files on IBM i before they are loaded into Db2. Written
in C for ILE, and called from SQL as an external procedure.

For each row of the input file, every field is checked against the config
entry with the same sequence number. The check is a regex, a list of regexes
(any one may match), or a transform. A field that fails is cleared
(`clearColumn`) or its whole row is dropped (`dropRow`). Every failure is
written to an error CSV:

```
row,column,value,error,outcome
3,2,Sm1th,Last Name not formatted correctly,Field cleared and uploaded
5,1,1002,Member ID not formatted correctly,Patient not uploaded
7,,,Duplicate of row 2,Patient not uploaded
```

The cleaned rows are written as RFC 4180 CSV (UTF-8, comma-delimited, every
field quoted, CRLF), to a separate file or over the input file.

Input files can be messy. As in
[roster-normalize](https://github.com/johnsh16/roster-normalize), the program
detects:

- the encoding: UTF-8 (with or without a BOM), UTF-16, EBCDIC (CCSID 37,
  1140, 500, 273), UTF-8 with stray Windows-1252 bytes, and Windows-1252;
- the delimiter: comma, semicolon, tab, pipe, colon or space;
- a header row.

It also handles quoted fields with embedded delimiters, quotes and line
breaks, any line ending, blank lines, control characters, and padding around
values.

## Calling it from SQL

```sql
CALL ROSTERLIB.ROSTER_VALIDATE('/rosters/in/acme.csv', '/rosters/config/roster.json',
                               '/rosters/clean/acme.csv', '/rosters/errors/acme.csv',
                               :RC, :MSG, :READ, :WRITTEN, :DROPPED, :DUPS, :ERRORS);
```

| `RC` | Meaning | Next step |
|---|---|---|
| 0 | Every row was valid. | Load the cleaned file. |
| 1 | Completed. Some fields were cleared or rows dropped (see the error file). | Load the cleaned file and handle the error file. |
| 2 | Completed, but no rows were written (empty input, or every row dropped). | Stop; report the error file. |
| 10–40 | Failed: bad parameters (10), config (11, 12), input (20, 21), output (30), memory (40). Nothing was written and the input is unchanged. | Stop; `MSG` says why. |
| 31 | The error file was written, but the cleaned file could not be put in place. | Stop; `MSG` says why. |

`MSG` always holds a summary, such as `Validated 1200 rows: 1150 written, 50
dropped (3 duplicates), 12 fields cleared, 400 transformed; 65 errors logged.
Input: UTF-8, delimiter '|', header row skipped.` For a failure it describes
the problem, such as `config: column 6 (Date of Birth): bad regex "(": missing )`
or `cannot open the input file: No such file or directory`.

### Errors first, cleaned file later

When the error file is needed quickly and the cleaned file is not, pass
`'*NONE'` as the output path:

```sql
CALL ROSTERLIB.ROSTER_VALIDATE('/rosters/in/acme.csv', '/rosters/config/roster.json',
                               '*NONE', '/rosters/errors/acme.csv',
                               :RC, :MSG, :READ, :WRITTEN, :DROPPED, :DUPS, :ERRORS);
```

The rows are validated exactly as in a full run, and the error file and the
counts are the same, but no cleaned file is written and the input file is not
touched. `WRITTEN` is the number of rows a full run will write, and the return
codes mean the same (2: no row would be written). `MSG` says `to write`
instead of `written` and ends with `Errors only: no cleaned file was written.`
Later, when convenient, make the ordinary call with an output path (or `''`)
to write the cleaned file. That call validates the file again, so it gives the
same results as long as the input and config have not changed. (One exception:
with the default date pivot, a two-digit year is read against the current
year, so the two calls can differ if a new year starts in between.)

### The roster as a CLOB

When the roster arrives in a CLOB, `ROSTER_VALIDATE_CLOB` takes it directly
and returns the error CSV as a CLOB. Nothing is written to the IFS, except a
cleaned file if you ask for one:

```sql
CALL ROSTERLIB.ROSTER_VALIDATE_CLOB(:ROSTER, '/rosters/config/roster.json', '*NONE',
                                    :ERRORS, :RC, :MSG, :READ, :WRITTEN, :DROPPED, :DUPS, :ERRORS_LOGGED);
```

Both CLOBs can be up to 2 GB. The roster is passed by locator and read in
1 MB pieces, so it is never copied whole. Each piece is converted from the
CLOB's CCSID to UTF-8 as it is read, so `options.encoding` does not apply. Any
single-byte CCSID and UTF-8 (1208) work; mixed double-byte CCSIDs are not
supported. The output path is `'*NONE'` (errors
only) or an IFS file; `''` is refused (return code 10), because there is no
input file to replace. Return codes and counts are as for `ROSTER_VALIDATE`.
For codes 10 and above, except 31, `ERRORS` is an empty CLOB.

For building, the procedure definition and an example calling procedure, see
[docs/IBMI.md](docs/IBMI.md). The config format is in [docs/CONFIG.md](docs/CONFIG.md).

## The config file

The config is JSON. Comments and trailing commas are allowed. Each column has
a sequence number, a name, a regex or a list of regexes, an `ifFail`, and
optionally a `transform`:

```json
{
  "options": { "header": "auto", "dedupe": "row" },
  "columns": [
    { "sequence": 1, "name": "Member ID", "regex": "^[A-Za-z0-9]{6,15}$", "ifFail": "dropRow" },
    { "sequence": 8, "name": "SSN", "regex": ["^$", "^\\d{3}-?\\d{2}-?\\d{4}$"], "ifFail": "clearColumn" },
    { "sequence": 6, "name": "Date of Birth", "ifFail": "dropRow",
      "transform": ["required", { "name": "date", "format": "YYYY-MM-DD" }] }
  ]
}
```

Regexes use JavaScript syntax and semantics. A transform takes precedence over
the regexes: its output replaces the field, and the regexes are not checked
unless the column sets `"validateAfterTransform": true`. If a transform cannot
convert the value (for example, `13/45/1980` for `date`), the field fails and
its `ifFail` applies.

[examples/roster-config.json](examples/roster-config.json) is a complete
33-column example.

## Duplicate rows

By default an exact duplicate row is dropped and logged as `Duplicate of row
N`, and the first occurrence is kept. Rows are compared after transforms and
cleared fields are applied, so `02/09/1980` and `1980-02-09` count as the same
date. See [Removing duplicates](docs/CONFIG.md#removing-duplicates) for
dropping rows by key instead, and for which kind of duplicate is best handled
in SQL.

## Cleaning only: roster-clean

`roster-clean -c CONFIG [-o OUTPUT.csv] INPUT.csv` writes only the cleaned
file, with no error CSV. It parses the rows with the vendored
[libcsv](third_party/libcsv) instead of `src/csv.c`, and then cleans them
with the same code as roster-validate, so the cleaned file is the same,
except on malformed quoting such as `"Smith"Jr`, which libcsv reads
differently. See [docs/CLEAN.md](docs/CLEAN.md).

## Local development

```
make test        # build, unit tests, end-to-end tests (both programs), regex vs JavaScript, portability check
make test-asan   # the same under AddressSanitizer and UBSan
python3 tests/fuzz.py build/asan/roster-validate 2000
make bench       # throughput on generated rosters (tools/bench.py --errors-only for -o *NONE)
python3 tools/compare_builds.py OLD_BINARY build/roster-validate   # outputs must not change
```

See [docs/PERFORMANCE.md](docs/PERFORMANCE.md) for where the time goes and how
it was reduced.

The program builds with any C compiler (C89 plus `long long`). The
command-line front end (`build/roster-validate -c CONFIG -e ERRORS [-o OUT]
INPUT`) behaves exactly like the procedure; its exit status is the return code.
The regex differential test needs Node.js; without it, the test falls back to
Python's `re`.
