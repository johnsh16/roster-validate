# IBM i: build, register, call

## Build

Requirements: IBM i 7.3 or later with the ILE C compiler (5770-WDS).

1. Copy the repository to the IFS, for example with `git clone` in PASE or
   with `scp`.
2. From QSH or an SSH shell, run:

   ```
   cd /home/JSMITH/roster-validate
   ibmi/build.sh ROSTERLIB
   ```

This compiles the modules with `CRTCMOD`, and the CLOB entry point with
`CRTSQLCI` (it contains embedded SQL), and creates three programs:

| Object | What it is |
|---|---|
| `ROSTERLIB/RSTVALID` | The program behind `ROSTER_VALIDATE` (IFS files). |
| `ROSTERLIB/RSTVALCLOB` | The program behind `ROSTER_VALIDATE_CLOB` (CLOB in, error CSV back as a CLOB). |
| `ROSTERLIB/RSTVALCLI` | A command-line version for testing: `CALL ROSTERLIB/RSTVALCLI PARM('-c' '/cfg.json' '-e' '/err.csv' '-o' '/out.csv' '/in.csv')`. |

The compile options are explained at the top of `ibmi/build.sh`. Listings go
to the spool file.

## Register the procedure

Replace `ROSTERLIB` in `ibmi/create_procedure.sql` with your library, then
run:

```
RUNSQLSTM SRCSTMF('/home/JSMITH/roster-validate/ibmi/create_procedure.sql') COMMIT(*NONE) NAMING(*SQL)
```

`ibmi/example_caller.sql` shows an SQL procedure that calls it and branches on
the return code, `LOAD_ROSTER_CLOB`, which does the same with the roster
passed as a CLOB, and `CHECK_ROSTER`, which calls `ROSTER_VALIDATE_CLOB` and
reports what happened whichever way the call goes:

| `P_RC` | `P_OUTCOME` | What happened |
|---|---|---|
| 0, 1, 2 | `VALID`, `CORRECTED`, `NO_ROWS` | The roster was validated; `P_ERRORS` holds the error CSV. |
| 10 and above | `CONFIG_INVALID`, `INPUT_MISMATCH`, ... | The program ran but could not validate. `P_MSG` says why; if a LOB operation failed, `P_SQLCODE` is its SQLCODE. |
| -1 | `SQL_ERROR` | The `CALL` itself failed (procedure or program missing, no authority, the program crashed, a bad locator). `P_SQLSTATE`, `P_SQLCODE` and `P_MSG` give Db2's error with a hint. |
| -2 | `NO_RESULT` | The program returned without setting its outputs. |

Every call is also written to `ROSTERLIB.ROSTER_RUN_LOG` (job, user, code,
message, SQLSTATE, sizes and counts) by an `AUTONOMOUS` procedure, so the row
stays even if the caller rolls back. Create the table once; the `CREATE TABLE`
fails if it already exists.

## Parameters

| # | Parameter | Type | |
|---|---|---|---|
| 1 | `INPUT_PATH` | IN VARCHAR(1024) | The CSV to validate. |
| 2 | `CONFIG_PATH` | IN VARCHAR(1024) | The JSON config. |
| 3 | `OUTPUT_PATH` | IN VARCHAR(1024) | Where to write the cleaned rows. `''` replaces the input file. `'*NONE'` writes no cleaned file: errors only (see the README). |
| 4 | `ERROR_PATH` | IN VARCHAR(1024) | Where to write the error CSV. It must not be the input, output or config file. |
| 5 | `RETURN_CODE` | OUT INTEGER | See below. |
| 6 | `MESSAGE` | OUT VARCHAR(1024) | Summary, or what went wrong, in the job's CCSID. |
| 7–11 | `ROWS_READ`, `ROWS_WRITTEN`, `ROWS_DROPPED`, `DUPLICATES`, `ERRORS_LOGGED` | OUT INTEGER | Counts. `ROWS_DROPPED` includes duplicates. The header row and empty rows are not counted. |

Paths are IFS paths in the job's CCSID. They are trimmed of leading and
trailing blanks.

### ROSTER_VALIDATE_CLOB

| # | Parameter | Type | |
|---|---|---|---|
| 1 | `INPUT_CSV` | IN CLOB AS LOCATOR | The roster, up to 2 GB, in the caller's CCSID: any single-byte CCSID or UTF-8 (1208). It is converted to UTF-8 as it is read; `options.encoding` is ignored. Mixed double-byte CCSIDs are not supported. |
| 2 | `CONFIG_PATH` | IN VARCHAR(1024) | The JSON config. |
| 3 | `OUTPUT_PATH` | IN VARCHAR(1024) | `'*NONE'` (errors only), or an IFS file for the cleaned rows. `''` is refused with code 10: there is no input file to replace. |
| 4 | `ERRORS_CSV` | OUT CLOB AS LOCATOR | The error CSV (CCSID 1208, up to 2 GB), byte for byte what `ROSTER_VALIDATE` writes to its error file. Empty for codes 10 and above, except 31. |
| 5–11 | | | As parameters 5–11 of `ROSTER_VALIDATE`. If a LOB operation failed, `MESSAGE` ends with `(SQLCODE n)`. |

How the CLOBs are handled:

- **In.** `LENGTH` once, then `SUBSTR` in 1 MB pieces, front to back, into a
  3 MB host variable declared CCSID 1208, so Db2 converts each piece to UTF-8
  (one byte can become up to three). The read position advances by the bytes
  of the roster asked for, not by the converted length. Being UTF-8 once
  fetched, the roster needs no encoding detection, so the CLOB is read exactly
  once and never copied whole. A failed `SUBSTR` gives code 20.
- **Out.** The error CSV is collected in a 4 MB buffer, which is appended to
  the result locator with `CONCAT` each time it fills (at most 512 times for a
  full 2 GB result; a typical error CSV needs one). An error CSV over 2 GB
  gives code 30 (`File too large`). A failed `CONCAT` gives code 30 with the
  SQLCODE. Either way the result is an empty CLOB, never a partial one.
- **Activation group.** `RSTVALCLOB` runs in `ACTGRP(*CALLER)`, because the
  result locator must outlive the program. It frees everything it allocates
  and resets its static storage on every call.

## Return codes

| Code | Files | Meaning |
|---|---|---|
| 0 | written | Every row was valid. The error file has only its header. |
| 1 | written | Some fields were cleared or rows dropped. |
| 2 | written | No rows were written: the input was empty, or every row was dropped. |
| 10 | none | A parameter is missing, or the error file would overwrite the input, output or config. |
| 11 | none | The config file cannot be read. `MESSAGE` gives the system reason. |
| 12 | none | The config is invalid. `MESSAGE` names the column and the problem, or gives the JSON line number. |
| 20 | none | The input cannot be opened or read. |
| 21 | none | The input does not fit the schema: no delimiter could be found, or no row has the expected number of fields (the wrong file, or the wrong delimiter). |
| 30 | none | The output or error file cannot be created or written (permissions, missing folder, disk full). |
| 31 | error file only | The error file was written, but the cleaned file could not be renamed into place. |
| 40 | none | Out of memory. |

With `OUTPUT_PATH = '*NONE'`, "written" means the error file only: codes 0–2
are returned as for a full run (`ROWS_WRITTEN` counts the rows a full run would
write), and code 31 cannot occur. For `ROSTER_VALIDATE_CLOB`, "the error file"
is the `ERRORS_CSV` CLOB.

"None" means that no output or error file is created or changed, and the input
file is unchanged.

## How the files are written

- Both files are written under a temporary name in the target folder
  (`<name>.<pid>.<n>.tmp`). Each is then renamed over the target with
  `Qp0lRenameUnlink`, which replaces an existing file in one step. A failure
  partway never leaves a half-written file, and on failure the temporary
  files are removed.
- New files are tagged CCSID 1208 (UTF-8), so `CPYFRMIMPF`, `QSYS2.IFS_READ`
  and EDTF read them correctly.
- When the input file is replaced, it keeps its permissions. The rewritten
  file is owned by the user who ran the job.
- The input is read as raw bytes, whatever its CCSID tag. The encoding is
  detected from its contents, or taken from `options.encoding`.

## Notes for operations

- **Activation group.** `RSTVALID` runs in `ACTGRP(*NEW)`, so every call
  starts clean and all of its storage is freed when it returns. `RSTVALCLOB`
  runs in `ACTGRP(*CALLER)` (see above).
- **Memory.** Memory use is a few hundred KB plus 24 bytes per distinct written
  row (for duplicate detection), whatever the file size.
- **Errors first.** A call with `OUTPUT_PATH = '*NONE'` returns once the error
  file is written, without writing or syncing the cleaned file. The cleaned
  file can then be produced by a later ordinary call, for example from a
  batch job submitted with `SBMJOB`, off the caller's critical path. The modules are
  compiled with `TERASPACE(*YES *TSIFC)`, so very large files are not limited
  by the 16 MB single-level-storage allocation limit.
- **Locks.** If another job has locked the input file, the run fails with
  code 20 (open) or, when replacing the input in place, code 31 (rename).
- **Job CCSID.** `MESSAGE` is converted from UTF-8 to the job CCSID with
  iconv. If that conversion fails (for example, CCSID 65535), the message is
  converted as CCSID 37, and non-ASCII characters become `?`.

## What has not been verified on IBM i

This code was developed and tested on Linux: unit tests, end-to-end tests,
200,000-row files, sanitizers, fuzzing, strict C89 and a static check of the
ILE rules. It has not yet been compiled by ILE C. Check these on the first
build:

1. `PARAMETER STYLE GENERAL` with `LANGUAGE C` should pass `VARCHAR`
   parameters as NUL-terminated strings, and `MESSAGE` must accept 1024
   characters plus the NUL. If the message arrives empty or garbled, Db2 is
   passing VARCHAR with a 2-byte length prefix; switching the procedure to
   `PARAMETER STYLE SQL` or changing `ile_entry.c` fixes that.
2. `#pragma convert(819)` makes the literals in the data modules ASCII. Test
   with a small file containing `"`, `|`, `{`, `[` and `\`: these characters
   move between EBCDIC code pages.
3. `Qp0lRenameUnlink`, `O_CCSID`, `fchmod` and `QtqIconvOpen` are used
   through their documented headers (`Qp0lstdi.h`, `fcntl.h`, `sys/stat.h`,
   `qtqiconv.h`).
4. **The CLOB procedure** (`src/ile_clob.sqlc`). On Linux its C is tested
   by translating each SQL statement into a call to an in-memory LOB mock
   (`tests/sqlc_mock.py`, `tests/clob_driver.c`): it gives the same error CSV,
   counts and message as the command line on every test roster, and the
   failure paths (`LENGTH`, `SUBSTR` and `CONCAT` failing, an error CSV too
   large for a CLOB) return the right codes and an empty CLOB. What the mock
   cannot show, and needs checking on the first build:
   - that `CRTSQLCI` accepts the `COMPILEOPT` string in `ibmi/build.sh`;
   - that a locator passed `AS LOCATOR` with `PARAMETER STYLE GENERAL` arrives
     as a 4-byte value in `argv[1]`, and that one stored in `argv[4]` comes
     back to the caller;
   - that the result locator is still valid after the program returns.
     `ACTGRP(*CALLER)` and `COMMIT(*NONE)` are meant to ensure this. If the
     caller gets SQLCODE -423 (invalid locator), try compiling with
     `COMMIT(*CHG)`;
   - the procedure registers: `AS LOCATOR` takes a bare `CLOB`, with no
     length or CCSID (SQL0441 otherwise);
   - that `SUBSTR` and `LENGTH` count bytes, not characters, for a UTF-8 CLOB,
     and that a piece converted from a single-byte CCSID comes back whole in
     the 3 MB host variable. A test with `é` or `ü` near the 1 MB boundary, in
     a UTF-8 CLOB and in a CCSID 37 CLOB, shows it: those rows must not be
     reported as `not formatted correctly`;
   - the time `CONCAT` takes for a very large error CSV. If each append copies
     the whole CLOB so far, a 2 GB result costs about 512 GB of copying. A
     typical error CSV of a few MB is not affected.
