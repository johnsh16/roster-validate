# roster-clean: the cleaned file only, read with libcsv

`roster-clean` writes the cleaned CSV and nothing else: no error CSV. The
rows are parsed by [libcsv](https://github.com/rgamble/libcsv) 3.0.3
(vendored in `third_party/libcsv`), a widely packaged C CSV parser, instead
of the reader in `src/csv.c`. Everything after the parse is the same code as
`roster-validate`: encoding and delimiter detection, header detection, the
regexes and transforms, `clearColumn` and `dropRow`, and duplicate removal.

`roster-validate` is unchanged and still uses `src/csv.c`.

```
make                       # builds build/roster-validate and build/roster-clean
build/roster-clean -c examples/patient-roster-config.json -o clean.csv roster.csv
```

| Option | |
|---|---|
| `-c FILE` | the config, exactly as for roster-validate |
| `-o FILE` | the cleaned CSV; without `-o` the input file is replaced |
| `-v` | print the counts |

The exit status is roster-validate's return code: 0 every row was valid, 1
some fields were cleared or rows dropped, 2 no rows written, 10 and above a
failure (nothing written, the input unchanged). `-o '*NONE'` is refused,
since it would write nothing. The summary on stderr says what happened to the
rows:

```
Cleaned 5001 rows: 4050 written, 951 dropped (331 duplicates), 1551 fields cleared, 3867 transformed. Input: UTF-8, delimiter ',', header row skipped.
```

On IBM i, `ibmi/build.sh` also builds it as `LIBRARY/RSTCLEAN`:
`CALL LIBRARY/RSTCLEAN PARM('-c' '/cfg.json' '-o' '/out.csv' '/in.csv')`.
There is no SQL procedure for it.

## Same output as roster-validate, with three exceptions

`tests/test_clean.py` runs both programs on the same inputs and requires
byte-identical cleaned files and the same return code: the 5000-row example
in `examples/patient-roster-errors`, a set of hand-written cases (quoted
fields with delimiters, quotes and line breaks, every line ending, blank
rows, short and long rows, controls, no-break spaces, BOMs, UTF-16,
Windows-1252, EBCDIC, header and dedupe options), and 1500 random files
(`make test`; pass a larger count to run more).

The readers differ only on malformed or unusual quoting:

1. **Text after a closing quote.** In `"Smith"Jr,...` libcsv takes the
   quote before `J` as a literal quote and stays inside the quoted field,
   which then runs on, across delimiters and lines, to the next quote that
   is followed by a delimiter or a line end, or to the end of the file. The
   rows it swallows become one record. If it runs to the end of the file,
   the record is dropped as unterminated; otherwise it is dropped for having
   the wrong number of fields or, if the count happens to fit, written with
   the swallowed text in one field. Either way there is no message, since
   there is no error file. roster-validate
   reads the same field as `SmithJr` and goes on with the next field. **If a
   sender's files can have stray quotes, use roster-validate**, or check
   `rows_read` (with `-v`) against the input's line count.
2. **`trimFields: false`.** libcsv always removes spaces and tabs around an
   unquoted field and around the quotes of a quoted one; only spaces inside
   quotes are kept. roster-validate keeps them all.
3. **Tabs before an opening quote.** libcsv skips them, so `<tab>"a,b"` is
   the quoted field `a,b`; roster-validate reads only spaces there, so it is
   two unquoted fields.

## How the libcsv reader works

`src/csv_libcsv.c` implements the reader interface of `src/csv.c`
(`rv_csv_next`) on libcsv's callback parser. It feeds libcsv one line at a
time, up to the next CR or LF, so it can return each record as soon as
libcsv completes it. Each field libcsv reports is then cleaned as
`src/csv.c` does: a line break inside quotes becomes one space, control
characters become a space, and with trim on, spaces and no-break spaces
around the value are removed. libcsv's buffer grows through the program's
own allocator, so running out of memory ends the run with return code 40, as
elsewhere. libcsv is used in its lenient mode (no `CSV_STRICT`): strict mode
rejects a whole file at the first malformed quote.

## Licence

libcsv is under the GNU LGPL 2.1 or later (`third_party/libcsv/COPYING.LESSER`).
The rest of this repository is not affected, but anyone who receives a
roster-clean binary must be able to relink it with a modified libcsv: keep
the sources (as in this repository) or the object files available to them.
