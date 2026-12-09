-- Register the external procedure that runs roster-validate.
-- Replace ROSTERLIB with the library you built into (ibmi/build.sh ROSTERLIB).
-- Run with RUNSQLSTM SRCSTMF('ibmi/create_procedure.sql') COMMIT(*NONE),
-- or paste into ACS Run SQL Scripts.

CREATE OR REPLACE PROCEDURE ROSTERLIB.ROSTER_VALIDATE (
    IN  INPUT_PATH     VARCHAR(1024),  -- IFS path of the CSV to validate
    IN  CONFIG_PATH    VARCHAR(1024),  -- IFS path of the JSON config
    IN  OUTPUT_PATH    VARCHAR(1024),  -- cleaned CSV; '' = replace the input file;
                                       -- '*NONE' = errors only, no cleaned file
    IN  ERROR_PATH     VARCHAR(1024),  -- error CSV: row,column,value,error,outcome
    OUT RETURN_CODE    INTEGER,        -- see below
    OUT MESSAGE        VARCHAR(1024),  -- summary, or what went wrong
    OUT ROWS_READ      INTEGER,
    OUT ROWS_WRITTEN   INTEGER,
    OUT ROWS_DROPPED   INTEGER,        -- includes duplicates
    OUT DUPLICATES     INTEGER,
    OUT ERRORS_LOGGED  INTEGER
)
    LANGUAGE C
    SPECIFIC ROSTERLIB.ROSTER_VALIDATE
    NOT DETERMINISTIC
    NO SQL
    EXTERNAL NAME 'ROSTERLIB/RSTVALID'
    PARAMETER STYLE GENERAL
    PROGRAM TYPE MAIN;

-- The same validation with the roster passed as a CLOB and the error CSV
-- returned as a CLOB: no IFS files, unless a cleaned file is asked for.
-- The roster can be in any single-byte CCSID or in UTF-8 (1208): it is
-- converted to UTF-8 as it is read, and options.encoding in the config is
-- ignored. Db2 does not allow a length or CCSID on a LOB passed AS LOCATOR
-- (SQL0441); both CLOBs can still be up to 2 GB.
CREATE OR REPLACE PROCEDURE ROSTERLIB.ROSTER_VALIDATE_CLOB (
    IN  INPUT_CSV      CLOB AS LOCATOR,  -- the roster
    IN  CONFIG_PATH    VARCHAR(1024),  -- IFS path of the JSON config
    IN  OUTPUT_PATH    VARCHAR(1024),  -- cleaned CSV on the IFS, or
                                       -- '*NONE' = errors only (fastest);
                                       -- '' is refused: there is no input file
    OUT ERRORS_CSV     CLOB AS LOCATOR,  -- row,column,value,error,outcome (CCSID 1208)
                                       -- (empty when RETURN_CODE is 10 or more,
                                       --  except 31)
    OUT RETURN_CODE    INTEGER,        -- as for ROSTER_VALIDATE
    OUT MESSAGE        VARCHAR(1024),  -- ends "(SQLCODE n)" if a LOB operation failed
    OUT ROWS_READ      INTEGER,
    OUT ROWS_WRITTEN   INTEGER,
    OUT ROWS_DROPPED   INTEGER,
    OUT DUPLICATES     INTEGER,
    OUT ERRORS_LOGGED  INTEGER
)
    LANGUAGE C
    SPECIFIC ROSTERLIB.ROSTER_VALIDATE_CLOB
    NOT DETERMINISTIC
    CONTAINS SQL
    EXTERNAL NAME 'ROSTERLIB/RSTVALCLOB'
    PARAMETER STYLE GENERAL
    PROGRAM TYPE MAIN;

-- RETURN_CODE
--   0  every row valid; output written, error file has only its header
--   1  completed; some rows dropped or fields cleared (see the error file)
--   2  completed, but no rows were written (empty input, or every row dropped)
--  10  missing or conflicting parameters                \
--  11  config file cannot be read                        |
--  12  config file is invalid (MESSAGE says where)       |  nothing written,
--  20  input file (or CLOB) cannot be opened or read     |  input unchanged
--  21  input does not match the schema / no delimiter    |
--  30  output or error file (or CLOB) cannot be written  |
--  40  out of memory                                     /
--  31  error file written, but the output (or the replaced input) could not be put in place
