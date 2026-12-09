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

This compiles the modules with `CRTCMOD` and creates two programs:

| Object | What it is |
|---|---|
| `ROSTERLIB/RSTVALID` | The program behind the SQL procedure. |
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
the return code.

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

With `OUTPUT_PATH = '*NONE'`, "written" means the error file only: codes 0–2
are returned as for a full run (`ROWS_WRITTEN` counts the rows a full run would
write), and code 31 cannot occur.
| 40 | none | Out of memory. |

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

- **Activation group.** The program runs in `ACTGRP(*NEW)`, so every call
  starts clean and all of its storage is freed when it returns.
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
