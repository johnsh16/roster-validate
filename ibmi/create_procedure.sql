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

-- RETURN_CODE
--   0  every row valid; output written, error file has only its header
--   1  completed; some rows dropped or fields cleared (see the error file)
--   2  completed, but no rows were written (empty input, or every row dropped)
--  10  missing or conflicting parameters                \
--  11  config file cannot be read                        |
--  12  config file is invalid (MESSAGE says where)       |  nothing written,
--  20  input file cannot be opened or read               |  input unchanged
--  21  input does not match the schema / no delimiter    |
--  30  output or error file cannot be written            |
--  40  out of memory                                     /
--  31  error file written, but the output (or the replaced input) could not be put in place
