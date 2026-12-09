/*
 * Command-line front end, for testing on any platform (Linux, PASE, QSH).
 * Native module.
 *
 *   roster-validate -c CONFIG -e ERRORS.csv [-o OUTPUT.csv] INPUT.csv
 *
 * Without -o the input file is replaced by the cleaned rows. The exit status
 * is the return code (0, 1, 2, or 10 and above for failures); the message
 * goes to stderr, and with -v the counts as well.
 */
#include <stdio.h>
#include <string.h>
#include "rv.h"

static void usage(void)
{
    fprintf(stderr,
            "usage: roster-validate -c CONFIG.json -e ERRORS.csv [-o OUTPUT.csv] [-v] INPUT.csv\n"
            "  -c FILE  config file (JSON)\n"
            "  -e FILE  error CSV to write (row,column,value,error,outcome)\n"
            "  -o FILE  cleaned CSV to write; without -o the input file is replaced;\n"
            "           -o '*NONE' writes only the error file (no cleaned file)\n"
            "  -v       print the counts\n"
            "exit status: 0 ok, 1 ok with errors logged, 2 no rows written,\n"
            "             10 bad arguments, 11/12 config, 20/21 input, 30/31 output, 40 memory\n");
}

int main(int argc, char **argv)
{
    rv_paths p;
    rv_result res;
    char msg[RV_DETAIL_MAX + 256];
    int i, verbose = 0;

    memset(&p, 0, sizeof p);
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-c") && i + 1 < argc)
            p.config_path = argv[++i];
        else if (!strcmp(argv[i], "-e") && i + 1 < argc)
            p.error_path = argv[++i];
        else if (!strcmp(argv[i], "-o") && i + 1 < argc)
            p.output_path = argv[++i];
        else if (!strcmp(argv[i], "-v"))
            verbose = 1;
        else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
            usage();
            return 0;
        } else if (argv[i][0] == '-' && argv[i][1]) {
            fprintf(stderr, "unknown option %s\n", argv[i]);
            usage();
            return RV_E_ARGS;
        } else if (!p.input_path)
            p.input_path = argv[i];
        else {
            usage();
            return RV_E_ARGS;
        }
    }
    if (!p.input_path || !p.config_path || !p.error_path) {
        usage();
        return RV_E_ARGS;
    }
    rv_run(&p, &res);
    rv_message(&res, msg, sizeof msg);
    fprintf(stderr, "%s\n", msg);
    if (verbose)
        fprintf(stderr,
                "code=%d rows_read=%ld rows_written=%ld rows_dropped=%ld duplicates=%ld "
                "fields_cleared=%ld fields_transformed=%ld errors_logged=%ld\n",
                res.code, res.rows_read, res.rows_written, res.rows_dropped, res.duplicates,
                res.fields_cleared, res.fields_transformed, res.errors_logged);
    return res.code;
}
