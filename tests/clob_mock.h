/* In-memory stand-ins for the SQL that src/ile_clob.sqlc uses (see
 * tests/sqlc_mock.py and tests/clob_driver.c). */
extern long SQLCODE;
long mock_length(unsigned long loc);
void mock_substr(unsigned long loc, long pos, long want, unsigned long *len, char *data,
                 unsigned long cap);
void mock_empty(unsigned long *loc);
void mock_concat(unsigned long *loc, const char *data, unsigned long n);
