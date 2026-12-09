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
