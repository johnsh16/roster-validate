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
#include <stdlib.h>
#include <string.h>
#include "rv.h"

/* --memory and --clob: the input is read from memory and the error CSV is
 * collected in memory, the way RSTVALCLOB (ile_clob.sqlc) reads a CLOB in
 * 1 MB pieces and returns the errors as a CLOB. For testing that path on
 * any platform. */
#define PIECE (1024 * 1024)

typedef struct {
    const unsigned char *p;
    size_t n, pos;
} mem_in;

static long mem_read(void *ctx, unsigned char *buf, size_t n, int *err)
{
    mem_in *m = (mem_in *)ctx;
    size_t k = m->n - m->pos;
    (void)err;
    if (k > n)
        k = n;
    if (k > PIECE - m->pos % PIECE)
        k = PIECE - m->pos % PIECE; /* never across a piece boundary */
    memcpy(buf, m->p + m->pos, k);
    m->pos += k;
    return (long)k;
}

static int mem_rewind(void *ctx, int *err)
{
    (void)err;
    ((mem_in *)ctx)->pos = 0;
    return 0;
}

typedef struct {
    rv_buf b;
    const char *path; /* written there on commit */
    int done;         /* 1 committed, 2 aborted */
} mem_err;

static int sink_write(void *ctx, const char *p, size_t n)
{
    rv_buf_put(&((mem_err *)ctx)->b, p, n);
    return 0;
}

static int sink_commit(void *ctx, int *err)
{
    mem_err *e = (mem_err *)ctx;
    FILE *f = fopen(e->path, "wb");
    e->done = 1;
    if (!f || fwrite(e->b.p ? e->b.p : "", 1, e->b.len, f) != e->b.len || fclose(f) != 0) {
        *err = 5; /* EIO */
        return -1;
    }
    return 0;
}

static void sink_abort(void *ctx)
{
    ((mem_err *)ctx)->done = 2;
}

static void usage(void)
{
    fprintf(stderr,
            "usage: roster-validate -c CONFIG.json -e ERRORS.csv [-o OUTPUT.csv] [-v] INPUT.csv\n"
            "  -c FILE  config file (JSON)\n"
            "  -e FILE  error CSV to write (row,column,value,error,outcome)\n"
            "  -o FILE  cleaned CSV to write; without -o the input file is replaced;\n"
            "           -o '*NONE' writes only the error file (no cleaned file)\n"
            "  -v       print the counts\n");
    fprintf(stderr,
            "  --memory read the input from memory and collect the errors in memory\n"
            "           (the path the CLOB procedure takes); -o is then required\n"
            "  --clob   --memory, and the input is taken as UTF-8 without detection,\n"
            "           exactly as RSTVALCLOB does\n"
            "exit status: 0 ok, 1 ok with errors logged, 2 no rows written,\n"
            "             10 bad arguments, 11/12 config, 20/21 input, 30/31 output, 40 memory\n");
}

int main(int argc, char **argv)
{
    rv_paths p;
    rv_result res;
    char msg[RV_DETAIL_MAX + 256];
    int i, verbose = 0, memory = 0, clob = 0, err = 0;
    rv_src src;
    rv_sink sink;
    mem_in in;
    mem_err errs;
    char *data = NULL;
    size_t len = 0;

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
        else if (!strcmp(argv[i], "--memory"))
            memory = 1;
        else if (!strcmp(argv[i], "--clob"))
            memory = clob = 1;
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
    if (memory) {
        if (rv_read_file(p.input_path, (size_t)-1, &data, &len, &err) != 0) {
            fprintf(stderr, "cannot read %s\n", p.input_path);
            return RV_E_INPUT_IO;
        }
        in.p = (const unsigned char *)data;
        in.n = len;
        in.pos = 0;
        src.read = mem_read;
        src.rewind = mem_rewind;
        src.ctx = &in;
        rv_buf_init(&errs.b);
        errs.path = p.error_path;
        errs.done = 0;
        sink.write = sink_write;
        sink.commit = sink_commit;
        sink.abort = sink_abort;
        sink.ctx = &errs;
        p.input_src = &src;
        p.input_is_utf8 = clob;
        p.error_sink = &sink;
    }
    rv_run(&p, &res);
    if (memory) {
        free(data);
        rv_buf_free(&errs.b);
    }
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
