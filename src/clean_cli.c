/*
 * roster-clean: write the cleaned CSV only, with no error CSV. Native
 * module.
 *
 *   roster-clean -c CONFIG [-o OUTPUT.csv] [-v] INPUT.csv
 *
 * The rows are read with libcsv (src/csv_libcsv.c) and then validated
 * exactly as by roster-validate: fields that fail are cleared or their rows
 * dropped, transforms are applied and duplicates removed. Only the cleaned
 * file is written; what would have gone to the error CSV is discarded.
 * Without -o the input file is replaced. The exit status is the return code
 * of roster-validate (0, 1 = fields cleared or rows dropped, 2 = no rows
 * written, 10 and above for failures); the summary goes to stderr.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rv.h"

/* The error CSV goes nowhere. */
static int null_write(void *ctx, const char *p, size_t n)
{
    (void)ctx;
    (void)p;
    (void)n;
    return 0;
}

static int null_commit(void *ctx, int *err)
{
    (void)ctx;
    (void)err;
    return 0;
}

static void null_abort(void *ctx)
{
    (void)ctx;
}

static void usage(void)
{
    fprintf(stderr,
            "usage: roster-clean -c CONFIG.json [-o OUTPUT.csv] [-v] INPUT.csv\n"
            "  -c FILE  config file (JSON), as for roster-validate\n"
            "  -o FILE  cleaned CSV to write; without -o the input file is replaced\n"
            "  -v       print the counts\n"
            "No error CSV is written: use roster-validate for that.\n"
            "exit status: 0 ok, 1 fields cleared or rows dropped, 2 no rows written,\n"
            "             10 bad arguments, 11/12 config, 20/21 input, 30/31 output, 40 memory\n");
}

static const char *delim_name(unsigned char d, char *buf)
{
    if (d == '\t')
        return "tab";
    if (d == ' ')
        return "space";
    buf[0] = '\'';
    buf[1] = (char)d;
    buf[2] = '\'';
    buf[3] = 0;
    return buf;
}

int main(int argc, char **argv)
{
    rv_paths p;
    rv_result res;
    rv_sink sink;
    char msg[RV_DETAIL_MAX + 256], d[4];
    int i, verbose = 0;

    memset(&p, 0, sizeof p);
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-c") && i + 1 < argc)
            p.config_path = argv[++i];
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
    if (!p.input_path || !p.config_path) {
        usage();
        return RV_E_ARGS;
    }
    if (rv_path_none(p.output_path)) {
        fprintf(stderr, "-o *NONE would write nothing: roster-clean writes no error file\n");
        return RV_E_ARGS;
    }
    sink.write = null_write;
    sink.commit = null_commit;
    sink.abort = null_abort;
    sink.ctx = NULL;
    p.error_sink = &sink;
    p.read_record = rv_csv_next_libcsv;

    rv_run(&p, &res);
    if (res.code >= RV_E_ARGS) {
        rv_message(&res, msg, sizeof msg);
        fprintf(stderr, "%s\n", msg);
    } else {
        /* roster-validate's summary counts the errors logged; there is no
         * error file here, so say what was done to the rows instead. */
        fprintf(stderr, "Cleaned %ld %s: %ld written, %ld dropped", res.rows_read,
                res.rows_read == 1 ? "row" : "rows", res.rows_written, res.rows_dropped);
        if (res.duplicates)
            fprintf(stderr, " (%ld duplicate%s)", res.duplicates, res.duplicates == 1 ? "" : "s");
        fprintf(stderr, ", %ld field%s cleared, %ld transformed. Input: %s, delimiter %s%s.\n",
                res.fields_cleared, res.fields_cleared == 1 ? "" : "s", res.fields_transformed,
                res.encoding, delim_name(res.delimiter, d),
                res.header_skipped ? ", header row skipped" : "");
    }
    if (verbose)
        fprintf(stderr,
                "code=%d rows_read=%ld rows_written=%ld rows_dropped=%ld duplicates=%ld "
                "fields_cleared=%ld fields_transformed=%ld\n",
                res.code, res.rows_read, res.rows_written, res.rows_dropped, res.duplicates,
                res.fields_cleared, res.fields_transformed);
    return res.code;
}
