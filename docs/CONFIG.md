# Config file

The config is a JSON file in UTF-8. It may also be EBCDIC or UTF-16, as when
edited with EDTF; the program detects that. `//` and `/* */` comments and
trailing commas are allowed.

```json
{
  "options": { ... },
  "columns": [ { ... }, { ... } ]
}
```

A bare array of columns (`[ {...}, {...} ]`) also works; every option then has
its default value.

## Columns

| Key | Required | Meaning |
|---|---|---|
| `sequence` | no | 1-based position of the field in each row. If omitted, the column's position in the list is used. Also accepted: `seq`, `sequenceNumber`. |
| `name` | yes | Used in the error message: `<name> not formatted correctly`. |
| `regex` | no | A pattern, or a list of patterns. The field passes if **any** pattern matches. |
| `ifFail` | yes | `clearColumn` or `dropRow` (any letter case). |
| `transform` | no | A transform step, or a list of steps (below). |
| `validateAfterTransform` | no | `true`: also test the transformed value against `regex`. Default `false`. |

Each row has as many fields as the highest sequence number (or
`options.columns`). A row may have fewer: the missing fields at its end are
taken to be empty, are checked as empty fields, and are written as empty
fields in the cleaned file. A row with more fields is dropped. Fields without
a column entry are passed through unchecked.

### What happens to a field

1. If the column has a `transform`, the transform runs on the field and its
   output replaces the field. The transform takes precedence: `regex` is not
   tested unless `validateAfterTransform` is `true`. If a step cannot convert
   the value, the field **fails**.
2. Otherwise, if the column has `regex`, the field fails when no pattern
   matches.
3. A column with neither always passes.

When a field fails, a row is added to the error CSV with the field's original
value, and then:

| `ifFail` | Effect | Error CSV outcome |
|---|---|---|
| `clearColumn` | The field is emptied and the row is kept. | `Field cleared and uploaded` |
| `dropRow` | The row is not written. | `Patient not uploaded` |

All fields of a row are checked, so one row can produce several error rows. If
a row is dropped, its `clearColumn` errors also show `Patient not uploaded`,
because that data was not uploaded either.

The rules below apply to whole rows. They write an error row with an empty
`column` and `value`, and the outcome `Patient not uploaded`:

| Problem | `error` text |
|---|---|
| Too many fields. Extra empty fields at the end, from a trailing delimiter, are ignored. (Too few is not an error: the missing fields are empty.) | `Row has 35 fields; expected 33` |
| A quoted field is never closed, so it runs to the end of the file. | `Unterminated quoted field (missing closing quote)` |
| Duplicate (see below). | `Duplicate of row 12` |

Rows where every field is empty (`,,,,`, or only spaces) are skipped without
an error, and counted in the message (`3 empty rows skipped`). Blank lines,
with nothing on them at all, are skipped too, but are not counted. Both still
count as lines for the `row` numbers.

The `row` value is the line number in the input file where the record starts,
counting the header line. It matches the row number a spreadsheet shows,
unless an earlier quoted field contains line breaks.

### Regex syntax

Patterns are JavaScript regular expressions, tested as `RegExp.test` does: a
pattern matches anywhere in the field unless it is anchored with `^` and `$`.
Inside JSON every backslash must be doubled: `"^\\d{5}$"`.

The following syntax is supported:

- characters, including UTF-8 text such as `é`, and `.`;
- classes `[...]` and `[^...]` with ranges, and the escapes `\d \D \w \W \s \S`;
- `\b \B ^ $`;
- groups `( )`, `(?: )` and `(?<name> )`, alternation `|`, and lookahead
  `(?= )` and `(?! )`;
- quantifiers `* + ? {n} {n,} {n,m}` and their lazy forms;
- the escapes `\t \n \r \xHH \uHHHH \u{...}`;
- flags: write the pattern as `"/^[a-z]+$/i"`, or start it with `(?i)`.
  The flags `i`, `m` and `s` are supported.

Backreferences (`\1`) and lookbehind (`(?<= )`) are not supported. The config
is rejected with an error naming the column.

`i` folds case for ASCII letters only. Patterns run in time proportional to
pattern size × field length, so a pattern cannot hang the job.

## Transforms

A step is a name (`"trim"`) or an object with a `name` and options. A list of
steps runs in order. Empty values pass through `date`, `phone`, `zip` and
`pad` unchanged; add `required` before them to reject empty values.

| Step | Options | Result | Fails when |
|---|---|---|---|
| `trim` | | Removes leading and trailing whitespace. | |
| `upper`, `lower` | | Changes case (ASCII and Latin-1 letters). | |
| `collapseSpaces` | | Turns runs of whitespace into one space, and trims. | |
| `digits` | | Keeps only the digits. | |
| `remove` | `chars` | Removes every character listed in `chars`. | |
| `replace` | `pattern`, `with` | Replaces every regex match with `with` (literal text). | |
| `pad` | `length`, `char` (default `"0"`), `side` (`left`/`right`) | Pads a non-empty value to `length` characters. | |
| `truncate` | `length` | Keeps the first `length` characters. | |
| `default` | `value` | Uses `value` if the field is empty. | |
| `constant` | `value` | Always `value`. | |
| `map` | `values` (`{"from": "to"}`), `default`, `caseSensitive` (default `false`), `keepUnmapped` | Looks the value up in `values`. | The value is not in `values` and there is no `default` or `keepUnmapped`. |
| `required` | | Leaves the value unchanged. | The field is empty. |
| `date` | `format` (default `YYYY-MM-DD`; tokens `YYYY YY MM M DD D`), `order` (`MDY` default, or `DMY`), `pivot` | Reads `1980-02-09`, `2/9/1980`, `02-09-80`, `19800209`, `02091980`, `9-Feb-1980`, `Feb 9, 1980` and `1980-02-09 10:30:00`, and writes them in `format`. | The value is not a real calendar date. |
| `phone` | `format`, e.g. `"(###) ###-####"` (default: 10 digits) | Keeps the 10 digits. A leading 1 and an extension (`x123`) are dropped. | The value does not have 10 digits. |
| `zip` | `plus4` (default `true`) | Returns `12345` or `12345-6789`. Pads 3–4 digit and 8-digit ZIP codes that lost their leading zeros in a spreadsheet. | The value contains letters, or has the wrong number of digits. |

A two-digit year is read as 20YY if it is no greater than `pivot`, else as
19YY. The default `pivot` is the current year (in 2026: `26` → 2026, `27` →
1927). This suits dates of birth. For dates that may be in the future, such
as termination dates, set a higher `pivot`, for example 50.

## Options

| Option | Default | Meaning |
|---|---|---|
| `header` | `"auto"` | `true`: the first row is a header and is skipped. `false`: it is data. `"auto"`: the first row is skipped if a third or more of its fields equal the column names (ignoring case, spaces and punctuation), or if it has no more than the full number of fields and at least half of its checked fields fail (at least 2). |
| `delimiter` | `"auto"` | One ASCII character, or `"tab"`, `"comma"`, `"pipe"`, `"semicolon"` or `"space"`. Auto-detection scores `, ; tab \| : space` on the first 64 KB, as roster-normalize does, and strongly prefers the delimiter that gives the schema's field count. |
| `encoding` | `"auto"` | `utf-8`, `utf-16le`, `utf-16be`, `windows-1252` (also `latin1`), or a CCSID: `1208`, `1200`, `1252`, `819`, `37`, `1140`, `500`, `273`. |
| `trimFields` | `true` | Trims spaces and no-break spaces around every field before it is checked. |
| `dedupe` | `"row"` | `"row"`, `"none"`, or a list of key sequence numbers such as `[1, 6]`. See below. |
| `outputHeader` | `"none"` | Header row in the cleaned file: `"none"`, `"config"` (the column names), or `"input"` (the input's header row, if it had one; names it lacks at the end come from the config). |
| `lineEnding` | `"crlf"` | `"crlf"` or `"lf"`, for both output files. |
| `columns` | highest sequence | Fields per row, if it is more than the highest sequence number. |

Encoding detection does not guess between legacy encodings, as
roster-normalize does with chardetng. A file that is not UTF-8, UTF-16 or
EBCDIC is read as Windows-1252. Set `encoding` for anything else.

## Removing duplicates

**`"dedupe": "row"` (the default)** drops a row that is identical to an
earlier row that was written. Rows are compared after transforms and cleared
fields are applied, so differences in date format, phone punctuation or
padding do not hide a duplicate. Rows that were dropped for errors are not
compared. Each row is kept as a 128-bit fingerprint (MurmurHash3, 24 bytes per
row), so a million rows need about 24 MB. The chance of two different rows
having the same fingerprint is negligible (about one in 10²⁶ for a million
rows).

**`"dedupe": [1, 6]`** drops a row whose key columns (here 1 and 6) equal
those of an earlier row, and keeps the first. Use this when the same member
can appear twice with small differences elsewhere in the row. Rows whose key
columns are all empty are never treated as duplicates.

**What belongs in SQL instead:**

- **Duplicates of rows already in the table** (the same member in last month's
  file). The program sees one file only. Use `MERGE` when loading, or an
  `EXISTS` check against the target table.
- **Choosing which of two rows wins** (the newest `Last Updated`, or the most
  complete row). The program always keeps the first row. Load into a staging
  table and keep one row per key with
  `ROW_NUMBER() OVER (PARTITION BY member_id ORDER BY last_updated DESC) = 1`.
