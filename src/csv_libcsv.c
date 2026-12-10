/*
 * A record reader built on libcsv (third_party/libcsv), with the contract of
 * rv_csv_next (csv.c): it reads from the same rv_csv (the detection sample
 * first, then the decoder) and fills the same rv_record. Used by
 * roster-clean. Data module.
 *
 * libcsv does the quoting: a field that starts with " (spaces and tabs
 * before it allowed) is quoted, "" inside it is a literal quote, and it may
 * hold the delimiter and line breaks; records end at LF, CRLF or a lone CR;
 * blank lines are not reported. This module then cleans each field as csv.c
 * does: line breaks inside quoted fields become one space, control
 * characters (C0, DEL, C1) a space, and with trim on, spaces and no-break
 * spaces around the value are removed.
 *
 * Where libcsv differs from csv.c (see docs/CLEAN.md):
 *  - text after a closing quote is kept together with that quote
 *    ("abc"x gives abc"x; csv.c gives abcx);
 *  - tabs before an opening quote are skipped (csv.c: only spaces);
 *  - libcsv always drops spaces and tabs around an unquoted field and
 *    before or after a quoted one, so with trim off only the spaces inside
 *    quotes are kept (csv.c keeps them all).
 *
 * Feeding: input is passed to csv_parse one line at a time (up to and
 * including the next CR or LF), so a call can return as soon as libcsv has
 * completed a record. A record can only end on a CR or LF, the last byte of
 * a piece, so no piece ever holds the start of the next record.
 */
#include <stdlib.h>
#include <string.h>
#include "rv.h"
#include "csv.h"
#ifdef __ILEC400__
#pragma convert(819)
#endif

/* libcsv's parser states (libcsv.c 3.0.3; not in csv.h). */
#define LC_ROW_NOT_BEGUN 0
#define LC_FIELD_BEGUN   2

typedef struct {
    struct csv_parser p;
    rv_record *r;  /* record being filled            */
    int trim;
    int row_done;  /* libcsv completed a record      */
    int last_cr;   /* the last piece ended with a CR */
    int finished;  /* csv_fini has been called       */
} lc_state;

static void push_field(rv_record *r, size_t off, size_t len)
{
    if (r->n == r->cap) {
        r->cap = r->cap ? r->cap * 2 : 64;
        r->off = (size_t *)rv_realloc(r->off, r->cap * sizeof *r->off);
        r->flen = (size_t *)rv_realloc(r->flen, r->cap * sizeof *r->flen);
    }
    r->off[r->n] = off;
    r->flen[r->n] = len;
    r->n++;
}

/* libcsv field callback: clean the field and append it to the record. */
static void on_field(void *field, size_t n, void *data)
{
    lc_state *st = (lc_state *)data;
    rv_record *r = st->r;
    const unsigned char *s = (const unsigned char *)field;
    unsigned char *p;
    size_t start = r->text.len, i, j, a, b;

    rv_buf_reserve(&r->text, n + 1);
    p = (unsigned char *)r->text.p;
    j = start;
    for (i = 0; i < n; i++) {
        unsigned char ch = s[i];
        if (ch == 0x0D && i + 1 < n && s[i + 1] == 0x0A) {
            p[j++] = ' '; /* CRLF inside quotes: one space */
            i++;
        } else if (ch < 0x20 || ch == 0x7F) {
            p[j++] = ' ';
        } else if (ch == 0xC2 && i + 1 < n && s[i + 1] >= 0x80 && s[i + 1] <= 0x9F) {
            p[j++] = ' '; /* C1 control */
            i++;
        } else {
            p[j++] = ch;
        }
    }
    a = start;
    b = j;
    if (st->trim) {
        for (;;) {
            if (a < b && p[a] == ' ')
                a++;
            else if (a + 1 < b && p[a] == 0xC2 && p[a + 1] == 0xA0)
                a += 2;
            else
                break;
        }
        for (;;) {
            if (b > a && p[b - 1] == ' ')
                b--;
            else if (b >= a + 2 && p[b - 2] == 0xC2 && p[b - 1] == 0xA0)
                b -= 2;
            else
                break;
        }
        if (a > start)
            memmove(p + start, p + a, b - a);
    }
    p[start + (b - a)] = 0;
    r->text.len = start + (b - a) + 1;
    push_field(r, start, b - a);
}

/* libcsv record callback. */
static void on_row(int term, void *data)
{
    (void)term;
    ((lc_state *)data)->row_done = 1;
}

static void lc_free(void *ext)
{
    lc_state *st = (lc_state *)ext;
    csv_free(&st->p);
    free(st);
}

static lc_state *lc_start(rv_csv *c)
{
    lc_state *st = (lc_state *)rv_calloc(1, sizeof *st);
    csv_init(&st->p, 0); /* lenient: no CSV_STRICT */
    csv_set_delim(&st->p, c->delim);
    csv_set_realloc_func(&st->p, rv_realloc); /* out of memory: rv_oom_jmp */
    /* libcsv's own space handling (space and tab) is kept even with trim
     * off: it is what lets a field end with spaces after its closing quote.
     * Otherwise such a space is stray text and the field stays open. */
    csv_set_blk_size(&st->p, 4096);
    st->trim = c->trim;
    c->ext = st;
    c->ext_free = lc_free;
    return st;
}

int rv_csv_next_libcsv(rv_csv *c, rv_record *r, int *err)
{
    lc_state *st = (lc_state *)c->ext;
    long got;

    if (!st)
        st = lc_start(c);
    r->n = 0;
    r->text.len = 0;
    r->unterminated = 0;
    r->line = c->line;
    if (st->finished)
        return 0;
    st->r = r;
    st->row_done = 0;
    for (;;) {
        const unsigned char *b, *e, *t;
        size_t len;

        if (c->pos == c->len) {
            if (c->eof) {
                r->unterminated = st->p.pstate == LC_FIELD_BEGUN && st->p.quoted;
                csv_fini(&st->p, on_field, on_row, st);
                st->finished = 1;
                return st->row_done ? 1 : 0;
            }
            c->pos = c->len = 0;
            got = rv_dec_read(c->dec, c->buf, c->cap, err);
            if (got < 0) {
                c->err = 1;
                return -1;
            }
            if (got == 0)
                c->eof = 1;
            else
                c->len = (size_t)got;
            continue;
        }
        /* The next piece: up to and including the next CR or LF. */
        b = c->buf + c->pos;
        e = c->buf + c->len;
        for (t = b; t < e && *t != 0x0A && *t != 0x0D; t++)
            ;
        if (t < e)
            t++;
        len = (size_t)(t - b);
        if (st->p.pstate == LC_ROW_NOT_BEGUN)
            r->line = c->line; /* the record starts in this piece, if anywhere */
        if (csv_parse(&st->p, b, len, on_field, on_row, st) != len) {
            /* only CSV_ETOOBIG is possible here (rv_realloc never fails) */
            *err = 0;
            c->err = 1;
            return -1;
        }
        c->pos += len;
        if (t[-1] == 0x0D) {
            c->line++;
            st->last_cr = 1;
        } else {
            if (t[-1] == 0x0A && !(len == 1 && st->last_cr))
                c->line++; /* the LF of a CRLF was counted with its CR */
            st->last_cr = 0;
        }
        if (st->row_done)
            return 1;
    }
}
