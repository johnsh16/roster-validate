/*
 * The validation run: read the input CSV, check every field against the
 * config, write the cleaned CSV and the error CSV. Data module.
 */
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "rv.h"
#ifdef __ILEC400__
#pragma convert(819)
#endif

#define CANDIDATES ",;\t|: "

static const char OUT_CLEARED[] = "Field cleared and uploaded";
static const char OUT_DROPPED[] = "Patient not uploaded";
static const char ERR_SUFFIX[] = " not formatted correctly";
static const char MSG_UNTERMINATED[] = "Unterminated quoted field (missing closing quote)";

typedef struct {
    int seq;          /* 0 = whole row */
    size_t val_off, val_len;
    size_t msg_off, msg_len;
    int clear;        /* 1 = clearColumn error */
} row_err;

typedef struct {
    rv_config cfg;
    int cfg_loaded;
    rv_in *in;
    rv_src src;
    rv_dec *dec;
    rv_csv csv;
    int csv_ready;
    rv_out *out, *errf;
    rv_record rec, hdr;
    rv_dedup *dd;
    rv_buf scratch, ebuf;
    rv_buf line;      /* one output line, built before it is written */
    row_err *errs;
    size_t nerr, errcap;
    int year;
} ctx;

static long file_read(void *c, unsigned char *buf, size_t n, int *err)
{
    return rv_in_read((rv_in *)c, buf, n, err);
}

static int file_rewind(void *c, int *err)
{
    return rv_in_rewind((rv_in *)c, err);
}

static void set_detail(rv_result *res, const char *s, size_t n)
{
    if (n >= RV_DETAIL_MAX)
        n = RV_DETAIL_MAX - 1;
    memcpy(res->detail, s, n);
    res->detail[n] = 0;
}

static void detail_buf(rv_result *res, rv_buf *b)
{
    set_detail(res, b->p ? b->p : "", b->len);
    rv_buf_free(b);
}

static void cleanup(ctx *c)
{
    if (c->out)
        rv_out_abort(c->out);
    if (c->errf)
        rv_out_abort(c->errf);
    c->out = c->errf = NULL;
    if (c->csv_ready)
        rv_csv_free(&c->csv);
    c->csv_ready = 0;
    free(c->dec);
    c->dec = NULL;
    if (c->in)
        rv_in_close(c->in);
    c->in = NULL;
    if (c->cfg_loaded)
        rv_config_free(&c->cfg);
    c->cfg_loaded = 0;
    rv_record_free(&c->rec);
    rv_record_free(&c->hdr);
    rv_dedup_free(c->dd);
    c->dd = NULL;
    rv_buf_free(&c->scratch);
    rv_buf_free(&c->ebuf);
    rv_buf_free(&c->line);
    free(c->errs);
    c->errs = NULL;
}

/* ------------------------------------------------------------ writing */

/* Append s[0..n) to b in double quotes, doubling any quote inside. */
static void put_quoted(rv_buf *b, const char *s, size_t n)
{
    const char *end = s + n, *q;
    rv_buf_reserve(b, n + 3); /* room for the usual case: no quote inside */
    b->p[b->len++] = '"';
    while (s < end && (q = (const char *)memchr(s, '"', (size_t)(end - s))) != NULL) {
        rv_buf_put(b, s, (size_t)(q - s) + 1); /* up to and including the quote */
        rv_buf_putc(b, '"');
        s = q + 1;
    }
    rv_buf_put(b, s, (size_t)(end - s));
    RV_BUF_PUTC(b, '"');
}

/* Error CSV: quote only when needed, so numbers stay plain. */
static void put_err_field(rv_buf *b, const char *s, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (s[i] == ',' || s[i] == '"' || s[i] == 0x0A || s[i] == 0x0D)
            break;
    if (i < n || (n && (s[0] == ' ' || s[n - 1] == ' ')))
        put_quoted(b, s, n);
    else
        rv_buf_put(b, s, n);
}

static void put_eol(ctx *c, rv_buf *b)
{
    if (c->cfg.crlf)
        rv_buf_put(b, "\r\n", 2);
    else
        rv_buf_putc(b, '\n');
}

/* Write the line built in c->line to o, and empty it. */
static void flush_line(ctx *c, rv_out *o)
{
    rv_out_write(o, c->line.p, c->line.len);
    c->line.len = 0;
}

static void write_error(ctx *c, long row, int seq, const char *val, size_t vlen,
                        const char *msg, size_t mlen, const char *outcome)
{
    rv_buf *b = &c->line;
    b->len = 0;
    rv_buf_putl(b, row);
    rv_buf_putc(b, ',');
    if (seq > 0)
        rv_buf_putl(b, seq);
    rv_buf_putc(b, ',');
    put_err_field(b, val, vlen);
    rv_buf_putc(b, ',');
    put_err_field(b, msg, mlen);
    rv_buf_putc(b, ',');
    put_err_field(b, outcome, strlen(outcome));
    put_eol(c, b);
    flush_line(c, c->errf);
}

static void write_row(ctx *c, const rv_record *r)
{
    size_t i;
    rv_buf *b = &c->line;
    if (!c->out)
        return; /* errors only */
    b->len = 0;
    for (i = 0; i < r->n; i++) {
        if (i)
            RV_BUF_PUTC(b, ',');
        put_quoted(b, r->text.p + r->off[i], r->flen[i]);
    }
    put_eol(c, b);
    flush_line(c, c->out);
}

static void write_header(ctx *c)
{
    size_t i;
    const rv_record *h = &c->hdr;
    rv_buf *b = &c->line;
    size_t hn = h->n;
    int use_input;
    while (hn > c->cfg.ncols && h->flen[hn - 1] == 0)
        hn--;
    /* A short input header is completed from the config's names. */
    use_input = c->cfg.output_header == RV_OUTHDR_INPUT && hn > 0 && hn <= c->cfg.ncols;
    if (!c->out)
        return; /* errors only */
    b->len = 0;
    for (i = 0; i < c->cfg.ncols; i++) {
        if (i)
            rv_buf_putc(b, ',');
        if (use_input && i < hn) {
            put_quoted(b, h->text.p + h->off[i], h->flen[i]);
        } else if (c->cfg.cols[i]) {
            put_quoted(b, c->cfg.cols[i]->name, strlen(c->cfg.cols[i]->name));
        } else {
            char num[40] = "Column ";
            size_t n = 7 + rv_fmt_long(num + 7, (long)i + 1);
            put_quoted(b, num, n);
        }
    }
    put_eol(c, b);
    flush_line(c, c->out);
}

/* ------------------------------------------------------------ checks */

static void add_err(ctx *c, int seq, const char *val, size_t vlen, const char *m1, size_t m1len,
                    const char *m2, int clear)
{
    row_err *e;
    if (c->nerr == c->errcap) {
        c->errcap = c->errcap ? c->errcap * 2 : 16;
        c->errs = (row_err *)rv_realloc(c->errs, c->errcap * sizeof *c->errs);
    }
    e = &c->errs[c->nerr++];
    e->seq = seq;
    e->clear = clear;
    e->val_off = c->ebuf.len;
    rv_buf_put(&c->ebuf, val, vlen);
    e->val_len = vlen;
    e->msg_off = c->ebuf.len;
    rv_buf_put(&c->ebuf, m1, m1len);
    if (m2)
        rv_buf_puts(&c->ebuf, m2);
    e->msg_len = c->ebuf.len - e->msg_off;
}

/* 1 if any pattern matches, 0 if none, -1 if a pattern gave up. */
static int test_regexes(const rv_item *it, const char *s, size_t n)
{
    size_t i, ms, me;
    int r, gave_up = 0;
    for (i = 0; i < it->nre; i++) {
        r = rv_re_search(it->res[i], s, n, 0, &ms, &me);
        if (r > 0)
            return 1;
        if (r < 0)
            gave_up = 1;
    }
    return gave_up ? -1 : 0;
}

/* Lower-case letters and digits only, for comparing a header to names. */
static void norm_name(rv_buf *b, const char *s, size_t n)
{
    size_t i;
    b->len = 0;
    for (i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)s[i];
        if (RV_ISALNUM(ch) || ch >= 0x80)
            rv_buf_putc(b, RV_TOLOWER(ch));
    }
}

/* Is the first record a header row? */
static int looks_like_header(ctx *c, const rv_record *r)
{
    size_t i, names = 0, named = 0, tested = 0, failed = 0;
    rv_buf a, b;
    rv_buf_init(&a);
    rv_buf_init(&b);
    for (i = 0; i < r->n && i < c->cfg.ncols; i++) {
        const rv_item *it = c->cfg.cols[i];
        const char *s = r->text.p + r->off[i];
        size_t n = r->flen[i];
        if (!it)
            continue;
        named++;
        norm_name(&a, s, n);
        norm_name(&b, it->name, strlen(it->name));
        if (a.len && a.len == b.len && !memcmp(a.p, b.p, a.len))
            names++;
        if (!n)
            continue;
        if (it->xf) {
            /* a transform that cannot handle the value (a date column
             * holding "Birth Date") is evidence too */
            tested++;
            if (!rv_xf_apply(it->xf, s, n, &c->scratch, c->year))
                failed++;
            else if (it->validate_after_transform && it->nre &&
                     test_regexes(it, c->scratch.p ? c->scratch.p : "", c->scratch.len) == 0)
                failed++;
        } else if (it->nre) {
            tested++;
            if (test_regexes(it, s, n) == 0)
                failed++;
        }
    }
    rv_buf_free(&a);
    rv_buf_free(&b);
    /* Column names match the config's... */
    if (names && names * 3 >= named)
        return 1;
    /* ...or the row fails most of the patterns its fields were tested with. */
    return r->n <= c->cfg.ncols && failed >= 2 && failed * 2 >= tested;
}

static int all_empty(const rv_record *r)
{
    size_t i;
    for (i = 0; i < r->n; i++)
        if (r->flen[i])
            return 0;
    return 1;
}

static void delim_name(rv_buf *b, unsigned char d)
{
    if (d == 0x09)
        rv_buf_puts(b, "tab");
    else if (d == ' ')
        rv_buf_puts(b, "space");
    else {
        rv_buf_putc(b, '\'');
        rv_buf_putc(b, d);
        rv_buf_putc(b, '\'');
    }
}

static void plural(rv_buf *b, long n, const char *one, const char *many)
{
    rv_buf_putl(b, n);
    rv_buf_putc(b, ' ');
    rv_buf_puts(b, n == 1 ? one : many);
}

/* Validate one data record in place. Returns 1 to keep it, 0 to drop it. */
static int check_record(ctx *c, rv_result *res, rv_record *r)
{
    rv_config *cfg = &c->cfg;
    size_t i;
    int drop = 0, ok;

    c->nerr = 0;
    c->ebuf.len = 0;

    if (r->unterminated) {
        add_err(c, 0, "", 0, MSG_UNTERMINATED, sizeof MSG_UNTERMINATED - 1, NULL, 0);
        return 0;
    }
    /* Trailing empty fields beyond the schema (a trailing delimiter) are harmless. */
    while (r->n > cfg->ncols && r->flen[r->n - 1] == 0)
        r->n--;
    /* A short row is complete: the missing fields at its end are empty. */
    rv_record_pad(r, cfg->ncols);
    if (r->n != cfg->ncols) {
        rv_buf m;
        rv_buf_init(&m);
        rv_buf_puts(&m, "Row has ");
        plural(&m, (long)r->n, "field", "fields");
        rv_buf_puts(&m, "; expected ");
        rv_buf_putl(&m, (long)cfg->ncols);
        add_err(c, 0, "", 0, m.p, m.len, NULL, 0);
        rv_buf_free(&m);
        return 0;
    }
    for (i = 0; i < r->n; i++) {
        const rv_item *it = cfg->cols[i];
        const char *s;
        size_t n;
        if (!it)
            continue;
        s = r->text.p + r->off[i];
        n = r->flen[i];
        ok = 1;
        if (it->xf) {
            /* The transform takes precedence: its output replaces the field.
             * The regexes are checked afterwards only if validateAfterTransform. */
            ok = rv_xf_apply(it->xf, s, n, &c->scratch, c->year);
            if (ok) {
                if (c->scratch.len != n || memcmp(c->scratch.p ? c->scratch.p : "", s, n) != 0) {
                    /* keep the original for the error report: it stays in text */
                    size_t orig_off = r->off[i], orig_len = n;
                    rv_record_set(r, i, c->scratch.p ? c->scratch.p : "", c->scratch.len);
                    res->fields_transformed++;
                    if (it->validate_after_transform && it->nre) {
                        int t = test_regexes(it, r->text.p + r->off[i], r->flen[i]);
                        if (t < 0)
                            res->regex_limit_hits++;
                        ok = t > 0;
                    }
                    s = r->text.p + orig_off;
                    n = orig_len;
                } else if (it->validate_after_transform && it->nre) {
                    int t = test_regexes(it, s, n);
                    if (t < 0)
                        res->regex_limit_hits++;
                    ok = t > 0;
                }
            }
        } else if (it->nre) {
            int t = test_regexes(it, s, n);
            if (t < 0)
                res->regex_limit_hits++;
            ok = t > 0;
        }
        if (ok)
            continue;
        add_err(c, it->seq, s, n, it->name, strlen(it->name), ERR_SUFFIX, it->if_fail == RV_FAIL_CLEAR);
        if (it->if_fail == RV_FAIL_DROP) {
            drop = 1;
        } else {
            rv_record_set(r, i, "", 0);
            res->fields_cleared++;
        }
    }
    return !drop;
}

static void flush_errors(ctx *c, rv_result *res, long row, int kept)
{
    size_t i;
    for (i = 0; i < c->nerr; i++) {
        const row_err *e = &c->errs[i];
        /* A cleared field in a row that is dropped anyway was not uploaded. */
        const char *outcome = (e->clear && kept) ? OUT_CLEARED : OUT_DROPPED;
        write_error(c, row, e->seq, c->ebuf.p + e->val_off, e->val_len, c->ebuf.p + e->msg_off,
                    e->msg_len, outcome);
        res->errors_logged++;
    }
    c->nerr = 0;
}

/* ------------------------------------------------------------ run */

static int fail_io(rv_result *res, int code, int err, const char *what)
{
    res->code = code;
    res->sys_errno = err;
    set_detail(res, what, strlen(what));
    return code;
}

static int do_run(ctx *c, const rv_paths *p, rv_result *res)
{
    int err = 0, r, in_place, rc, errors_only;
    long rows_fitting = 0, first_width = -1;
    const char *final_out;
    rv_dscore ds;
    rv_buf m;

    /* --- parameters --- */
    if (!p->input_src && rv_path_empty(p->input_path))
        return fail_io(res, RV_E_ARGS, 0, "no input file given");
    if (rv_path_empty(p->config_path))
        return fail_io(res, RV_E_ARGS, 0, "no config file given");
    if (!p->error_sink && rv_path_empty(p->error_path))
        return fail_io(res, RV_E_ARGS, 0, "no error file given");
    if (p->input_src && rv_path_empty(p->output_path) && !rv_path_none(p->output_path))
        return fail_io(res, RV_E_ARGS, 0, "the input is not a file, so it cannot be replaced: "
                                          "give an output file, or *NONE for errors only");
    /* *NONE: errors only. The rows are validated exactly as in a full run,
     * but no cleaned file is written and the input is left alone; a later
     * full run writes the cleaned file. */
    errors_only = rv_path_none(p->output_path);
    res->errors_only = errors_only;
    in_place = !errors_only && !p->input_src &&
               (rv_path_empty(p->output_path) || rv_same_file(p->input_path, p->output_path));
    final_out = errors_only ? NULL : in_place ? p->input_path : p->output_path;
    if (rv_same_file(p->error_path, p->input_path) || (final_out && rv_same_file(p->error_path, final_out)) ||
        rv_same_file(p->error_path, p->config_path))
        return fail_io(res, RV_E_ARGS, 0, "the error file must be a different file from the input, output and config files");
    if (final_out && !in_place && rv_same_file(p->output_path, p->config_path))
        return fail_io(res, RV_E_ARGS, 0, "the output file must not be the config file");

    /* --- config --- */
    rc = rv_config_load(p->config_path, &c->cfg, res);
    if (rc != 0) {
        res->code = rc;
        return rc;
    }
    c->cfg_loaded = 1;

    /* --- input: encoding --- */
    if (p->input_src) {
        c->src = *p->input_src;
    } else {
        if (rv_in_open(p->input_path, &c->in, &err) != 0)
            return fail_io(res, RV_E_INPUT_IO, err, "cannot open the input file");
        c->src.read = file_read;
        c->src.rewind = file_rewind;
        c->src.ctx = c->in;
    }
    {
        rv_plan plan;
        /* Input that is UTF-8 already (a CLOB with CCSID 1208) is not
         * analysed: that would be a whole extra pass over the data. */
        const char *forced = p->input_src && p->input_is_utf8 ? "utf-8"
                             : c->cfg.encoding[0] ? c->cfg.encoding : NULL;
        r = rv_analyze(&c->src, forced, &plan, &err);
        if (r == -2) {
            rv_buf_init(&m);
            rv_buf_puts(&m, "config: options.encoding \"");
            rv_buf_puts(&m, c->cfg.encoding);
            rv_buf_puts(&m, "\" is not a known encoding (use utf-8, utf-16le, utf-16be, windows-1252, or CCSID 37, 1140, 500, 273)");
            detail_buf(res, &m);
            res->code = RV_E_CONFIG;
            return RV_E_CONFIG;
        }
        if (r != 0 || (c->src.rewind && c->src.rewind(c->src.ctx, &err) != 0))
            return fail_io(res, RV_E_INPUT_IO, err, "cannot read the input file");
        set_detail(res, plan.name, strlen(plan.name));
        memcpy(res->encoding, plan.name, strlen(plan.name) + 1);
        res->detail[0] = 0;
        c->dec = (rv_dec *)rv_malloc(sizeof *c->dec);
        rv_dec_init(c->dec, &c->src, &plan);
    }

    /* --- input: delimiter --- */
    if (rv_csv_init(&c->csv, c->dec, &err) != 0) {
        c->csv_ready = 1;
        return fail_io(res, RV_E_INPUT_IO, err, "cannot read the input file");
    }
    c->csv_ready = 1;
    c->csv.trim = c->cfg.trim;
    if (c->cfg.delimiter) {
        c->csv.delim = c->cfg.delimiter;
    } else if (c->cfg.ncols > 1 && c->csv.len > 0) {
        ds = rv_csv_detect(&c->csv, CANDIDATES, c->cfg.ncols);
        if (ds.score <= 0) {
            rv_buf_init(&m);
            rv_buf_puts(&m, "could not detect the input's delimiter (every line is a single field); "
                            "set options.delimiter in the config");
            detail_buf(res, &m);
            res->code = RV_E_INPUT_FORMAT;
            return RV_E_INPUT_FORMAT;
        }
        c->csv.delim = ds.delim;
    }
    res->delimiter = c->csv.delim;

    /* --- outputs --- */
    if (p->error_sink)
        rv_out_from_sink(p->error_sink, &c->errf);
    else if (rv_out_create(p->error_path, NULL, &c->errf, &err) != 0)
        return fail_io(res, RV_E_OUTPUT_IO, err, "cannot create the error file");
    if (final_out && rv_out_create(final_out, in_place ? p->input_path : NULL, &c->out, &err) != 0)
        return fail_io(res, RV_E_OUTPUT_IO, err, in_place ? "cannot create a temporary file beside the input file"
                                                          : "cannot create the output file");
    c->line.len = 0;
    rv_buf_put(&c->line, "row,column,value,error,outcome", 30);
    put_eol(c, &c->line);
    flush_line(c, c->errf);
    if (c->cfg.dedupe != RV_DEDUPE_NONE)
        c->dd = rv_dedup_new();

    /* --- records --- */
    {
        int first = 1, header_written = 0;
        for (;;) {
            r = p->read_record ? p->read_record(&c->csv, &c->rec, &err) : rv_csv_next(&c->csv, &c->rec, &err);
            if (r < 0)
                return fail_io(res, RV_E_INPUT_IO, err, "error reading the input file");
            if (r == 0)
                break;
            if (first) {
                first = 0;
                if (c->cfg.header == RV_HDR_YES ||
                    (c->cfg.header == RV_HDR_AUTO && !c->rec.unterminated && looks_like_header(c, &c->rec))) {
                    size_t i;
                    res->header_skipped = 1;
                    c->hdr.n = 0;
                    c->hdr.text.len = 0;
                    for (i = 0; i < c->rec.n; i++) {
                        rv_buf_reserve(&c->hdr.text, 0);
                        if (c->hdr.n == c->hdr.cap) {
                            c->hdr.cap = c->hdr.cap ? c->hdr.cap * 2 : 64;
                            c->hdr.off = (size_t *)rv_realloc(c->hdr.off, c->hdr.cap * sizeof(size_t));
                            c->hdr.flen = (size_t *)rv_realloc(c->hdr.flen, c->hdr.cap * sizeof(size_t));
                        }
                        c->hdr.n++;
                        rv_record_set(&c->hdr, i, c->rec.text.p + c->rec.off[i], c->rec.flen[i]);
                    }
                    continue;
                }
            }
            if (!header_written && c->cfg.output_header != RV_OUTHDR_NONE) {
                write_header(c);
                header_written = 1;
            }
            if (!c->rec.unterminated && all_empty(&c->rec)) {
                res->blank_rows++;
                continue;
            }
            res->rows_read++;
            if (first_width < 0)
                first_width = (long)c->rec.n;
            {
                size_t w = c->rec.n;
                while (w > c->cfg.ncols && c->rec.flen[w - 1] == 0)
                    w--;
                /* Short rows fit (their missing fields are empty), but a
                 * single field fits a wider schema only by accident. */
                if (w <= c->cfg.ncols && (w > 1 || c->cfg.ncols == 1) && !c->rec.unterminated)
                    rows_fitting++;
            }
            if (check_record(c, res, &c->rec)) {
                long dup = 0;
                if (c->dd) {
                    if (c->cfg.dedupe == RV_DEDUPE_KEY) {
                        size_t k, filled = 0;
                        for (k = 0; k < c->cfg.ndedupe_cols; k++)
                            filled += c->rec.flen[c->cfg.dedupe_cols[k]] > 0;
                        if (filled) /* rows with no key at all are not compared */
                            dup = rv_dedup_check(c->dd, &c->rec, c->cfg.dedupe_cols, c->cfg.ndedupe_cols, c->rec.line);
                    } else {
                        dup = rv_dedup_check(c->dd, &c->rec, NULL, 0, c->rec.line);
                    }
                }
                if (dup) {
                    rv_buf_init(&m);
                    rv_buf_puts(&m, c->cfg.dedupe == RV_DEDUPE_KEY ? "Duplicate key of row " : "Duplicate of row ");
                    rv_buf_putl(&m, dup);
                    /* errors for this row (cleared fields) are moot: it is not uploaded */
                    flush_errors(c, res, c->rec.line, 0);
                    write_error(c, c->rec.line, 0, "", 0, m.p, m.len, OUT_DROPPED);
                    rv_buf_free(&m);
                    res->errors_logged++;
                    res->duplicates++;
                    res->rows_dropped++;
                } else {
                    flush_errors(c, res, c->rec.line, 1);
                    write_row(c, &c->rec);
                    res->rows_written++;
                }
            } else {
                flush_errors(c, res, c->rec.line, 0);
                res->rows_dropped++;
            }
            if ((c->out && rv_out_error(c->out)) || rv_out_error(c->errf))
                break;
        }
        if (!header_written && c->cfg.output_header != RV_OUTHDR_NONE)
            write_header(c);
    }
    res->chars_replaced = c->dec->replaced;
    if (c->out && rv_out_error(c->out))
        return fail_io(res, RV_E_OUTPUT_IO, rv_out_error(c->out), "error writing the output file");
    if (rv_out_error(c->errf))
        return fail_io(res, RV_E_OUTPUT_IO, rv_out_error(c->errf), "error writing the error file");

    /* A file where no row has the schema's width is the wrong file, or the
     * delimiter was misdetected: fail rather than log every row. */
    if (res->rows_read > 0 && rows_fitting == 0) {
        rv_buf_init(&m);
        rv_buf_puts(&m, "no row fits the ");
        rv_buf_putl(&m, (long)c->cfg.ncols);
        rv_buf_puts(&m, " fields the config describes (the first has ");
        rv_buf_putl(&m, first_width);
        rv_buf_puts(&m, " with delimiter ");
        delim_name(&m, c->csv.delim);
        rv_buf_puts(&m, "): wrong file, or set options.delimiter in the config");
        detail_buf(res, &m);
        res->code = RV_E_INPUT_FORMAT;
        return RV_E_INPUT_FORMAT;
    }

    /* --- put the files in place --- */
    rv_in_close(c->in); /* the output may replace it */
    c->in = NULL;
    rc = rv_out_commit(c->errf, &err);
    c->errf = NULL;
    if (rc != 0)
        return fail_io(res, RV_E_OUTPUT_IO, err, "cannot write the error file");
    rc = c->out ? rv_out_commit(c->out, &err) : 0;
    c->out = NULL;
    if (rc != 0)
        return fail_io(res, RV_E_REPLACE, err, in_place
            ? "the error file was written, but the input file could not be replaced with the cleaned rows"
            : "the error file was written, but the output file could not be written");

    /* --- summary --- */
    rv_buf_init(&m);
    if (res->rows_read == 0)
        rv_buf_puts(&m, "Input has no data rows. ");
    rv_buf_puts(&m, "Validated ");
    plural(&m, res->rows_read, "row", "rows");
    rv_buf_puts(&m, ": ");
    rv_buf_putl(&m, res->rows_written);
    rv_buf_puts(&m, errors_only ? " to write, " : " written, ");
    rv_buf_putl(&m, res->rows_dropped);
    rv_buf_puts(&m, " dropped");
    if (res->duplicates) {
        rv_buf_puts(&m, " (");
        plural(&m, res->duplicates, "duplicate", "duplicates");
        rv_buf_putc(&m, ')');
    }
    rv_buf_puts(&m, ", ");
    plural(&m, res->fields_cleared, "field", "fields");
    rv_buf_puts(&m, " cleared, ");
    rv_buf_putl(&m, res->fields_transformed);
    rv_buf_puts(&m, " transformed; ");
    plural(&m, res->errors_logged, "error", "errors");
    rv_buf_puts(&m, " logged. Input: ");
    rv_buf_puts(&m, res->encoding);
    rv_buf_puts(&m, ", delimiter ");
    delim_name(&m, res->delimiter);
    if (res->header_skipped)
        rv_buf_puts(&m, ", header row skipped");
    if (res->blank_rows) {
        rv_buf_puts(&m, ", ");
        plural(&m, res->blank_rows, "empty row", "empty rows");
        rv_buf_puts(&m, " skipped");
    }
    if (res->chars_replaced) {
        rv_buf_puts(&m, ", ");
        plural(&m, res->chars_replaced, "undecodable character", "undecodable characters");
        rv_buf_puts(&m, " replaced");
    }
    if (res->regex_limit_hits) {
        rv_buf_puts(&m, ", ");
        plural(&m, res->regex_limit_hits, "regex test", "regex tests");
        rv_buf_puts(&m, " too complex (counted as failures)");
    }
    rv_buf_putc(&m, '.');
    if (errors_only)
        rv_buf_puts(&m, " Errors only: no cleaned file was written.");
    detail_buf(res, &m);
    if (res->rows_written == 0)
        res->code = RV_NO_DATA;
    else if (res->errors_logged)
        res->code = RV_OK_WITH_ERRORS;
    else
        res->code = RV_OK;
    return res->code;
}

int rv_run(const rv_paths *paths, rv_result *res)
{
    jmp_buf jb;
    ctx *volatile c;
    time_t now;
    struct tm *tm;

    memset(res, 0, sizeof *res);
    c = (ctx *)calloc(1, sizeof *c);
    if (!c) {
        res->code = RV_E_MEMORY;
        set_detail(res, "out of memory", 13);
        return res->code;
    }
    rv_record_init(&c->rec);
    rv_record_init(&c->hdr);
    rv_buf_init(&c->scratch);
    rv_buf_init(&c->ebuf);
    rv_buf_init(&c->line);
    now = time(NULL);
    tm = localtime(&now);
    c->year = tm ? tm->tm_year + 1900 : 2026;

    rv_oom_jmp = &jb;
    if (setjmp(jb) != 0) {
        rv_oom_jmp = NULL;
        cleanup(c);
        free(c);
        memset(res, 0, sizeof *res);
        res->code = RV_E_MEMORY;
        set_detail(res, "out of memory", 13);
        return res->code;
    }
    do_run(c, paths, res);
    rv_oom_jmp = NULL;
    cleanup(c);
    free(c);
    return res->code;
}
