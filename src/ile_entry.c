/*
 * IBM i entry point: the program behind the SQL external procedure
 * (ibmi/create_procedure.sql). Native module.
 *
 * PARAMETER STYLE GENERAL, LANGUAGE C: Db2 passes one pointer per parameter
 * in argv[1..], VARCHAR as NUL-terminated strings and INTEGER as int.
 *
 *   argv[1]  IN  VARCHAR  input file path (IFS)
 *   argv[2]  IN  VARCHAR  config file path
 *   argv[3]  IN  VARCHAR  output file path ('' = replace the input file,
 *                         '*NONE' = errors only: no cleaned file)
 *   argv[4]  IN  VARCHAR  error file path
 *   argv[5]  OUT INTEGER  return code (see rv.h / docs/IBMI.md)
 *   argv[6]  OUT VARCHAR(1024) message
 *   argv[7]  OUT INTEGER  rows read
 *   argv[8]  OUT INTEGER  rows written
 *   argv[9]  OUT INTEGER  rows dropped (including duplicates)
 *   argv[10] OUT INTEGER  duplicates
 *   argv[11] OUT INTEGER  errors logged
 */
#include <stdio.h>
#include <string.h>
#include "rv.h"

#define MSG_MAX 1024
#define NPARMS 11

static char *trim_path(char *s)
{
    size_t n;
    if (!s)
        return s;
    while (*s == ' ')
        s++;
    n = strlen(s);
    while (n && s[n - 1] == ' ')
        s[--n] = 0;
    return s;
}

static void set_int(char *p, long v)
{
    int i = (int)v;
    if (p)
        memcpy(p, &i, sizeof i);
}

int main(int argc, char *argv[])
{
    rv_paths paths;
    rv_result res;
    char msg[RV_DETAIL_MAX + 256];
    size_t n;

    if (argc < NPARMS + 1) {
        /* Called with the wrong parameter list: nothing safe to write to. */
        return RV_E_ARGS;
    }
    memset(&paths, 0, sizeof paths);
    paths.input_path = trim_path(argv[1]);
    paths.config_path = trim_path(argv[2]);
    paths.output_path = trim_path(argv[3]);
    paths.error_path = trim_path(argv[4]);

    rv_run(&paths, &res);
    rv_message(&res, msg, sizeof msg);

    set_int(argv[5], res.code);
    n = strlen(msg);
    if (n > MSG_MAX)
        n = MSG_MAX;
    memcpy(argv[6], msg, n);
    argv[6][n] = 0;
    set_int(argv[7], res.rows_read);
    set_int(argv[8], res.rows_written);
    set_int(argv[9], res.rows_dropped);
    set_int(argv[10], res.duplicates);
    set_int(argv[11], res.errors_logged);
    return 0;
}
