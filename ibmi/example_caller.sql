-- Example: calling ROSTER_VALIDATE from your own SQL procedure and deciding
-- what to do next from its return code. Adapt names and paths.

CREATE OR REPLACE PROCEDURE ROSTERLIB.LOAD_ROSTER (
    IN P_FILE VARCHAR(1024)
)
LANGUAGE SQL
MODIFIES SQL DATA
BEGIN
    DECLARE V_RC       INTEGER DEFAULT 0;
    DECLARE V_MSG      VARCHAR(1024) DEFAULT '';
    DECLARE V_READ     INTEGER DEFAULT 0;
    DECLARE V_WRITTEN  INTEGER DEFAULT 0;
    DECLARE V_DROPPED  INTEGER DEFAULT 0;
    DECLARE V_DUPS     INTEGER DEFAULT 0;
    DECLARE V_ERRORS   INTEGER DEFAULT 0;
    DECLARE V_CLEAN    VARCHAR(1024);
    DECLARE V_ERRFILE  VARCHAR(1024);

    SET V_CLEAN   = P_FILE CONCAT '.clean.csv';
    SET V_ERRFILE = P_FILE CONCAT '.errors.csv';

    CALL ROSTERLIB.ROSTER_VALIDATE(P_FILE, '/rosters/config/roster.json', V_CLEAN, V_ERRFILE,
                                   V_RC, V_MSG, V_READ, V_WRITTEN, V_DROPPED, V_DUPS, V_ERRORS);

    CASE
      WHEN V_RC IN (0, 1) THEN
        -- Load the cleaned rows (UTF-8, comma-delimited, every field quoted,
        -- no header row unless options.outputHeader is set), e.g.:
        --   CALL QSYS2.QCMDEXC('CPYFRMIMPF FROMSTMF(''' CONCAT V_CLEAN CONCAT ''') TOFILE(ROSTERLIB/ROSTER) '
        --        CONCAT 'MBROPT(*ADD) RCDDLM(*CRLF) DTAFMT(*DLM) STRDLM(''"'') FLDDLM('','') RPLNULLVAL(*FLDDFT)');
        -- and, when V_RC = 1, load or report the error file V_ERRFILE.
        SET V_MSG = V_MSG;
      WHEN V_RC = 2 THEN
        -- Nothing to load: every row was rejected or the file was empty.
        SIGNAL SQLSTATE '75002' SET MESSAGE_TEXT = 'Roster has no loadable rows; see the error file';
      ELSE
        -- 10 and above: the run failed and wrote nothing. V_MSG says why.
        SIGNAL SQLSTATE '75001' SET MESSAGE_TEXT = V_MSG;
    END CASE;
END;

-- Example: the same as LOAD_ROSTER, with the roster passed as a CLOB.
-- The cleaned rows go to an IFS file (there is no input file to replace),
-- which is loaded and then removed; the error CSV comes back as a CLOB.

CREATE OR REPLACE PROCEDURE ROSTERLIB.LOAD_ROSTER_CLOB (
    IN  P_ROSTER  CLOB(2G),
    OUT P_ERRORS  CLOB(2G)            -- the error CSV (CCSID 1208)
)
LANGUAGE SQL
MODIFIES SQL DATA
BEGIN
    DECLARE V_RC       INTEGER DEFAULT 0;
    DECLARE V_MSG      VARCHAR(1024) DEFAULT '';
    DECLARE V_READ     INTEGER DEFAULT 0;
    DECLARE V_WRITTEN  INTEGER DEFAULT 0;
    DECLARE V_DROPPED  INTEGER DEFAULT 0;
    DECLARE V_DUPS     INTEGER DEFAULT 0;
    DECLARE V_ERRORS   INTEGER DEFAULT 0;
    DECLARE V_CLEAN    VARCHAR(1024);

    -- A cleaned file of its own for each call, so that calls running at the
    -- same time do not overwrite each other's.
    SET V_CLEAN = '/rosters/work/roster_'
                  CONCAT VARCHAR_FORMAT(CURRENT TIMESTAMP, 'YYYYMMDDHH24MISSFF6')
                  CONCAT '.clean.csv';

    CALL ROSTERLIB.ROSTER_VALIDATE_CLOB(P_ROSTER, '/rosters/config/roster.json', V_CLEAN,
                                        P_ERRORS, V_RC, V_MSG,
                                        V_READ, V_WRITTEN, V_DROPPED, V_DUPS, V_ERRORS);

    CASE
      WHEN V_RC IN (0, 1) THEN
        -- Load the cleaned rows (UTF-8, comma-delimited, every field quoted,
        -- no header row unless options.outputHeader is set), then remove the
        -- file, e.g.:
        --   CALL QSYS2.QCMDEXC('CPYFRMIMPF FROMSTMF(''' CONCAT V_CLEAN CONCAT ''') TOFILE(ROSTERLIB/ROSTER) '
        --        CONCAT 'MBROPT(*ADD) RCDDLM(*CRLF) DTAFMT(*DLM) STRDLM(''"'') FLDDLM('','') RPLNULLVAL(*FLDDFT)');
        --   CALL QSYS2.QCMDEXC('RMVLNK OBJLNK(''' CONCAT V_CLEAN CONCAT ''')');
        -- When V_RC = 1, P_ERRORS lists the fields cleared and rows dropped.
        SET V_MSG = V_MSG;
      WHEN V_RC = 2 THEN
        -- Nothing to load: every row was rejected or the roster was empty.
        -- The cleaned file exists but is empty; remove it (RMVLNK as above).
        -- Return normally, so the caller gets P_ERRORS, which says why.
        SET V_MSG = V_MSG;
      ELSE
        -- 10 and above: the run failed and wrote nothing (31: P_ERRORS was
        -- written, but the cleaned file could not be put in place). V_MSG
        -- says why. SIGNAL ends the call with an error, and the caller does
        -- not get P_ERRORS; see CHECK_ROSTER below to return it instead.
        SIGNAL SQLSTATE '75001' SET MESSAGE_TEXT = V_MSG;
    END CASE;
END;

-- Example: the roster arrives as a CLOB and the errors go back as a CLOB,
-- with error handling that tells you what happened, whatever happened.
-- Nothing touches the IFS; the cleaned file can be written later.
--
-- There are three ways a call can go wrong, and each is reported differently:
--   1. The CALL itself fails (procedure or program missing, no authority,
--      the program crashed, a bad locator). Db2 raises an SQL exception:
--      P_RC = -1, P_OUTCOME = 'SQL_ERROR', and P_SQLSTATE, P_SQLCODE and
--      P_MSG say what Db2 reported, with a hint.
--   2. The program ran but could not validate (config unreadable, input not
--      matching the schema, ...): P_RC 10 or above, P_MSG from the program.
--      If a LOB operation failed, P_SQLCODE is the SQLCODE in that message.
--   3. The program returned without setting its outputs: P_RC = -2,
--      P_OUTCOME = 'NO_RESULT'.
-- Every call, good or bad, is also written to ROSTERLIB.ROSTER_RUN_LOG.

-- The log. Run this CREATE TABLE once: it fails if the table exists.
CREATE TABLE ROSTERLIB.ROSTER_RUN_LOG (
    RUN_ID         BIGINT GENERATED ALWAYS AS IDENTITY,
    RUN_TS         TIMESTAMP NOT NULL DEFAULT CURRENT TIMESTAMP,
    JOB_NAME       VARCHAR(28),
    RUN_USER       VARCHAR(128),
    RETURN_CODE    INTEGER,
    OUTCOME        VARCHAR(20),
    MESSAGE        VARCHAR(1024),
    SQL_STATE      CHAR(5),
    SQL_CODE       INTEGER,
    ROSTER_BYTES   BIGINT,
    ERRORS_BYTES   BIGINT,
    ROWS_READ      INTEGER,
    ROWS_WRITTEN   INTEGER,
    ROWS_DROPPED   INTEGER,
    DUPLICATES     INTEGER,
    ERRORS_LOGGED  INTEGER,
    PRIMARY KEY (RUN_ID)
);

-- Writes one row to the log. AUTONOMOUS: the row is committed in its own
-- unit of work, so it survives even if the caller rolls back. A failed insert
-- is ignored, so that logging can never hide the real outcome.
CREATE OR REPLACE PROCEDURE ROSTERLIB.LOG_ROSTER_RUN (
    IN P_RC            INTEGER,
    IN P_OUTCOME       VARCHAR(20),
    IN P_MSG           VARCHAR(1024),
    IN P_SQLSTATE      CHAR(5),
    IN P_SQLCODE       INTEGER,
    IN P_ROSTER_BYTES  BIGINT,
    IN P_ERRORS_BYTES  BIGINT,
    IN P_READ          INTEGER,
    IN P_WRITTEN       INTEGER,
    IN P_DROPPED       INTEGER,
    IN P_DUPS          INTEGER,
    IN P_ERRORS        INTEGER
)
LANGUAGE SQL
MODIFIES SQL DATA
AUTONOMOUS
BEGIN
    DECLARE V_IGNORED INTEGER DEFAULT 0;
    DECLARE CONTINUE HANDLER FOR SQLEXCEPTION SET V_IGNORED = 1;

    INSERT INTO ROSTERLIB.ROSTER_RUN_LOG
           (JOB_NAME, RUN_USER, RETURN_CODE, OUTCOME, MESSAGE, SQL_STATE, SQL_CODE,
            ROSTER_BYTES, ERRORS_BYTES, ROWS_READ, ROWS_WRITTEN, ROWS_DROPPED,
            DUPLICATES, ERRORS_LOGGED)
    VALUES (QSYS2.JOB_NAME, SESSION_USER, P_RC, P_OUTCOME, P_MSG, P_SQLSTATE, P_SQLCODE,
            P_ROSTER_BYTES, P_ERRORS_BYTES, P_READ, P_WRITTEN, P_DROPPED,
            P_DUPS, P_ERRORS);
END;

CREATE OR REPLACE PROCEDURE ROSTERLIB.CHECK_ROSTER (
    IN  P_ROSTER    CLOB(2G),
    OUT P_ERRORS    CLOB(2G),        -- the error CSV (CCSID 1208); empty on failure
    OUT P_RC        INTEGER,         -- ROSTER_VALIDATE_CLOB's code, or -1 / -2 (above)
    OUT P_OUTCOME   VARCHAR(20),     -- the code as a word: VALID, CORRECTED, ...
    OUT P_MSG       VARCHAR(1024),   -- what happened, in words
    OUT P_SQLSTATE  CHAR(5),         -- '00000' unless an SQL operation failed
    OUT P_SQLCODE   INTEGER          -- 0 unless an SQL operation failed
)
LANGUAGE SQL
MODIFIES SQL DATA                    -- it writes the log
BEGIN
    DECLARE V_CONFIG   VARCHAR(1024) DEFAULT '/rosters/config/roster.json';
    DECLARE V_READ     INTEGER DEFAULT 0;
    DECLARE V_WRITTEN  INTEGER DEFAULT 0;
    DECLARE V_DROPPED  INTEGER DEFAULT 0;
    DECLARE V_DUPS     INTEGER DEFAULT 0;
    DECLARE V_ERRORS   INTEGER DEFAULT 0;
    DECLARE V_DIAG     VARCHAR(1024) DEFAULT '';
    DECLARE V_HINT     VARCHAR(200) DEFAULT '';
    DECLARE V_TAIL     VARCHAR(1024) DEFAULT '';
    DECLARE V_AT       INTEGER DEFAULT 0;

    -- 1. The CALL (or anything else here) raised an SQL exception.
    DECLARE EXIT HANDLER FOR SQLEXCEPTION
    BEGIN
        GET DIAGNOSTICS CONDITION 1      -- must be the handler's first statement
            P_SQLSTATE = RETURNED_SQLSTATE,
            P_SQLCODE  = DB2_RETURNED_SQLCODE,
            V_DIAG     = MESSAGE_TEXT;

        SET V_HINT = CASE
            WHEN P_SQLSTATE = '42884' THEN
                'ROSTER_VALIDATE_CLOB was not found with these parameters: run ibmi/create_procedure.sql and check the library'
            WHEN P_SQLSTATE = '42724' THEN
                'The program behind the procedure (RSTVALCLOB) was not found: run ibmi/build.sh'
            WHEN P_SQLSTATE = '42501' THEN
                'Not authorized to the procedure, the program or its library'
            WHEN P_SQLSTATE = '0F001' THEN
                'A CLOB locator was not valid (SQLCODE -423): see docs/IBMI.md'
            WHEN P_SQLSTATE LIKE '38%' THEN
                'RSTVALCLOB ended with an error: see the job log'
            ELSE 'The call to ROSTER_VALIDATE_CLOB failed'
        END;

        SET P_RC      = -1;
        SET P_OUTCOME = 'SQL_ERROR';
        SET P_MSG     = CAST(V_HINT CONCAT ' (SQLSTATE ' CONCAT P_SQLSTATE
                             CONCAT ', SQLCODE ' CONCAT CAST(P_SQLCODE AS VARCHAR(11))
                             CONCAT '): ' CONCAT V_DIAG AS VARCHAR(1024));
        SET P_ERRORS  = '';
        CALL ROSTERLIB.LOG_ROSTER_RUN(P_RC, P_OUTCOME, P_MSG, P_SQLSTATE, P_SQLCODE,
                                      LENGTH(P_ROSTER), 0, V_READ, V_WRITTEN,
                                      V_DROPPED, V_DUPS, V_ERRORS);
    END;

    SET P_ERRORS   = '';
    SET P_RC       = -2;                 -- the program always overwrites this
    SET P_MSG      = '';
    SET P_SQLSTATE = '00000';
    SET P_SQLCODE  = 0;

    -- PARAMETER STYLE GENERAL cannot pass a NULL, so catch it here.
    IF P_ROSTER IS NULL THEN
        SET P_RC      = 10;
        SET P_OUTCOME = 'BAD_PARAMETERS';
        SET P_MSG     = 'No roster was passed (P_ROSTER is NULL).';
        CALL ROSTERLIB.LOG_ROSTER_RUN(P_RC, P_OUTCOME, P_MSG, P_SQLSTATE, P_SQLCODE,
                                      NULL, 0, 0, 0, 0, 0, 0);
        RETURN;
    END IF;

    -- '*NONE': errors only, the fastest call. For a cleaned file pass an IFS
    -- path instead, now or in a later call (for example from a batch job).
    CALL ROSTERLIB.ROSTER_VALIDATE_CLOB(P_ROSTER, V_CONFIG, '*NONE',
                                        P_ERRORS, P_RC, P_MSG,
                                        V_READ, V_WRITTEN, V_DROPPED, V_DUPS, V_ERRORS);

    -- 2. and 3. The program ran: name its return code.
    SET P_OUTCOME = CASE P_RC
        WHEN  0 THEN 'VALID'              -- every row valid; P_ERRORS is the header only
        WHEN  1 THEN 'CORRECTED'          -- some fields cleared or rows dropped
        WHEN  2 THEN 'NO_ROWS'            -- empty roster, or every row dropped
        WHEN 10 THEN 'BAD_PARAMETERS'
        WHEN 11 THEN 'CONFIG_UNREADABLE'
        WHEN 12 THEN 'CONFIG_INVALID'     -- P_MSG names the column or JSON line
        WHEN 20 THEN 'INPUT_UNREADABLE'
        WHEN 21 THEN 'INPUT_MISMATCH'     -- wrong file or wrong delimiter
        WHEN 30 THEN 'WRITE_FAILED'
        WHEN 31 THEN 'RENAME_FAILED'
        WHEN 40 THEN 'OUT_OF_MEMORY'
        WHEN -2 THEN 'NO_RESULT'
        ELSE 'UNKNOWN_CODE'
    END;

    IF P_RC = -2 THEN
        SET P_MSG = 'RSTVALCLOB returned without setting its outputs: check that the '
                    CONCAT 'procedure was created from ibmi/create_procedure.sql, and see the job log.';
    END IF;

    -- A failed LOB operation inside the program ends the message "(SQLCODE n)".
    SET V_AT = LOCATE('(SQLCODE ', P_MSG);
    IF V_AT > 0 THEN
        SET V_TAIL = SUBSTR(P_MSG, V_AT + 9);
        IF LOCATE(')', V_TAIL) > 1 THEN
            SET P_SQLCODE = CAST(SUBSTR(V_TAIL, 1, LOCATE(')', V_TAIL) - 1) AS INTEGER);
        END IF;
    END IF;

    CALL ROSTERLIB.LOG_ROSTER_RUN(P_RC, P_OUTCOME, P_MSG, P_SQLSTATE, P_SQLCODE,
                                  LENGTH(P_ROSTER), LENGTH(P_ERRORS), V_READ, V_WRITTEN,
                                  V_DROPPED, V_DUPS, V_ERRORS);
END;

-- Using it: carry on for P_RC 0-2, stop otherwise. For example, in the
-- procedure that calls CHECK_ROSTER:
--
--   CALL ROSTERLIB.CHECK_ROSTER(V_ROSTER, V_ERRS, V_RC, V_OUTCOME, V_MSG, V_STATE, V_CODE);
--   IF V_RC NOT BETWEEN 0 AND 2 THEN
--       SIGNAL SQLSTATE '75001' SET MESSAGE_TEXT = V_OUTCOME CONCAT ': ' CONCAT V_MSG;
--   END IF;
--
-- Recent runs, newest first:
--
--   SELECT RUN_TS, JOB_NAME, RETURN_CODE, OUTCOME, MESSAGE, SQL_STATE, SQL_CODE,
--          ROWS_READ, ROWS_WRITTEN, ROWS_DROPPED, ERRORS_LOGGED
--     FROM ROSTERLIB.ROSTER_RUN_LOG
--    ORDER BY RUN_ID DESC
--    FETCH FIRST 20 ROWS ONLY;
