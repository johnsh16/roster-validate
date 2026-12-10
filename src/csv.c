/*
 * Delimiter detection and a streaming, quote-aware CSV record reader.
 * Data module. Ported from roster-normalize (src/lib.rs: field_counts,
 * score_delimiter, convert) with these rules:
 *
 *  - a field that starts with " (spaces before it allowed) is quoted; "" inside
 *    it is a literal quote; it may contain the delimiter and line breaks;
 *  - a quote in the middle of an unquoted field is literal data;
 *  - text after a closing quote is kept (lenient), up to the next delimiter;
 *  - records end at LF, CRLF or a lone CR; blank lines are skipped;
 *  - line breaks inside quoted fields become a space;
 *  - control characters (C0, DEL, C1) become a space;
 *  - fields are trimmed of spaces (and no-break spaces) when trim is on.
 */
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "rv.h"
#ifdef __ILEC400__
#pragma convert(819)
#endif

#define SAMPLE 65536
#define DQ 0x22

void rv_record_init(rv_record *r)
{
    rv_buf_init(&r->text);
    r->off = NULL;
    r->flen = NULL;
    r->n = r->cap = 0;
    r->line = 0;
    r->unterminated = 0;
}

void rv_record_free(rv_record *r)
{
    rv_buf_free(&r->text);
    free(r->off);
    free(r->flen);
    rv_record_init(r);
}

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

void rv_record_set(rv_record *r, size_t i, const char *s, size_t n)
{
    /* Append the new value at the end of the text buffer and repoint. */
    size_t off;
    rv_buf_reserve(&r->text, n + 1);
    off = r->text.len;
    if (n)
        memcpy(r->text.p + off, s, n);
    r->text.p[off + n] = 0;
    r->text.len += n + 1;
    r->off[i] = off;
    r->flen[i] = n;
}

void rv_record_pad(rv_record *r, size_t n)
{
    /* Each new field is an empty, NUL-terminated string at the end of text. */
    while (r->n < n) {
        rv_buf_reserve(&r->text, 1);
        r->text.p[r->text.len] = 0;
        push_field(r, r->text.len, 0);
        r->text.len++;
    }
}

/* ------------------------------------------------------------ detection */

static void field_counts(const unsigned char *t, size_t n, unsigned char delim, int drop_last,
                         size_t **counts, size_t *ncounts, size_t *dirty)
{
    size_t i, fields = 1, cap = 0;
    int in_q = 0, at_start = 1, just_closed = 0, content = 0, rec_dirty = 0;
    unsigned char c;
    *counts = NULL;
    *ncounts = 0;
    *dirty = 0;
#define PUSH_COUNT()                                                              \
    do {                                                                          \
        if (*ncounts == cap) {                                                    \
            cap = cap ? cap * 2 : 256;                                            \
            *counts = (size_t *)rv_realloc(*counts, cap * sizeof **counts);       \
        }                                                                         \
        (*counts)[(*ncounts)++] = fields;                                         \
        *dirty += (size_t)rec_dirty;                                              \
    } while (0)
    for (i = 0; i < n; i++) {
        c = t[i];
        if (in_q) {
            if (c == DQ) {
                if (i + 1 < n && t[i + 1] == DQ)
                    i++;
                else {
                    in_q = 0;
                    just_closed = 1;
                }
            }
            continue;
        }
        if (just_closed && c != delim && c != 0x0A && c != 0x0D)
            rec_dirty = 1;
        just_closed = 0;
        if (c == DQ && at_start) {
            in_q = 1;
            at_start = 0;
            content = 1;
        } else if (c == DQ) {
            rec_dirty = 1;
            content = 1;
        } else if (c == 0x0D) {
            /* ignore */
        } else if (c == 0x0A) {
            if (content)
                PUSH_COUNT();
            fields = 1;
            at_start = 1;
            content = 0;
            rec_dirty = 0;
        } else if (c == delim) {
            fields++;
            at_start = 1;
            content = 1;
        } else {
            at_start = 0;
            content = 1;
        }
    }
    if (content && !drop_last)
        PUSH_COUNT();
#undef PUSH_COUNT
}

static double prior(unsigned char d)
{
    if (d == ',' || d == 0x09 || d == ';' || d == '|')
        return 1.0;
    if (d == ':')
        return 0.9;
    if (d == ' ')
        return 0.8;
    return 0.85;
}

static int cmp_size(const void *a, const void *b)
{
    size_t x = *(const size_t *)a, y = *(const size_t *)b;
    return x < y ? -1 : x > y;
}

rv_dscore rv_score_delimiter(const unsigned char *text, size_t n, unsigned char delim,
                             int truncated, size_t expected_fields)
{
    rv_dscore s;
    size_t *counts, ncounts, dirty, i, run, best = 0, bestf = 0;
    double bonus, clean;

    s.delim = delim;
    s.score = 0;
    s.fields = 0;
    s.consistency = 0;
    field_counts(text, n, delim, truncated, &counts, &ncounts, &dirty);
    s.records = ncounts;
    if (!ncounts) {
        free(counts);
        return s;
    }
    {
        /* Mode of the field counts, ties to the larger count. */
        size_t *sorted = (size_t *)rv_malloc(ncounts * sizeof *sorted);
        memcpy(sorted, counts, ncounts * sizeof *sorted);
        qsort(sorted, ncounts, sizeof *sorted, cmp_size);
        for (i = 0; i < ncounts; i += run) {
            run = 1;
            while (i + run < ncounts && sorted[i + run] == sorted[i])
                run++;
            if (run >= best) {
                best = run;
                bestf = sorted[i];
            }
        }
        free(sorted);
    }
    free(counts);
    s.fields = bestf;
    if (bestf < 2)
        return s;
    s.consistency = (double)best / (double)ncounts;
    bonus = 1.0 + 0.05 * log((double)(bestf < 20 ? bestf : 20));
    clean = 1.0 - 0.5 * ((double)dirty / (double)ncounts);
    s.score = s.consistency * s.consistency * bonus * prior(delim) * clean;
    /* The schema says how many fields a row has: strong evidence. */
    if (expected_fields > 1 && bestf == expected_fields)
        s.score *= 2.0;
    return s;
}

int rv_csv_init(rv_csv *c, rv_dec *dec, int *err)
{
    long r;
    c->dec = dec;
    c->cap = SAMPLE + 64;
    c->buf = (unsigned char *)rv_malloc(c->cap);
    c->pos = c->len = 0;
    c->eof = 0;
    c->err = 0;
    c->delim = ',';
    c->trim = 1;
    c->line = 1;
    c->stop_delim = -1;
    c->ext = NULL;
    c->ext_free = NULL;
    while (c->len < SAMPLE) {
        r = rv_dec_read(dec, c->buf + c->len, c->cap - c->len, err);
        if (r < 0) {
            c->err = 1;
            return -1;
        }
        if (r == 0) {
            c->eof = 1;
            break;
        }
        c->len += (size_t)r;
    }
    return 0;
}

rv_dscore rv_csv_detect(rv_csv *c, const char *candidates, size_t expected_fields)
{
    rv_dscore best, s;
    size_t i;
    best.delim = 0;
    best.score = 0;
    best.fields = 0;
    best.consistency = 0;
    best.records = 0;
    for (i = 0; candidates[i]; i++) {
        s = rv_score_delimiter(c->buf, c->len, (unsigned char)candidates[i], !c->eof, expected_fields);
        if (best.delim == 0 || s.score > best.score)
            best = s; /* ties go to the earlier candidate */
    }
    return best;
}

void rv_csv_free(rv_csv *c)
{
    free(c->buf);
    c->buf = NULL;
    if (c->ext && c->ext_free)
        c->ext_free(c->ext);
    c->ext = NULL;
}

/* ------------------------------------------------------------ reading */

/* Next decoded byte: >= 0, -1 at end, -2 on error. */
static int nextc(rv_csv *c, int *err)
{
    long r;
    if (c->pos == c->len) {
        if (c->eof)
            return -1;
        c->pos = c->len = 0;
        r = rv_dec_read(c->dec, c->buf, c->cap, err);
        if (r < 0) {
            c->err = 1;
            return -2;
        }
        if (r == 0) {
            c->eof = 1;
            return -1;
        }
        c->len = (size_t)r;
    }
    return c->buf[c->pos++];
}

static int peekc(rv_csv *c, int *err)
{
    int ch = nextc(c, err);
    if (ch >= 0)
        c->pos--;
    return ch;
}

/* Clean the field text[start..len): controls to spaces, then trim. */
static void finish_field(rv_csv *c, rv_record *r, size_t start)
{
    unsigned char *p = (unsigned char *)r->text.p + start;
    size_t n = r->text.len - start, i, j, a, b;
    /* skip the part that needs no change (usually all of it) */
    for (i = 0; i < n; i++) {
        unsigned char ch = p[i];
        if (ch < 0x20 || ch == 0x7F || ch == 0xC2)
            break;
    }
    for (j = i; i < n; i++) {
        unsigned char ch = p[i];
        if (ch < 0x20 || ch == 0x7F) {
            p[j++] = ' ';
        } else if (ch == 0xC2 && i + 1 < n && p[i + 1] >= 0x80 && p[i + 1] <= 0x9F) {
            p[j++] = ' '; /* C1 control */
            i++;
        } else {
            p[j++] = ch;
        }
    }
    n = j;
    a = 0;
    b = n;
    if (c->trim) {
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
        if (a)
            memmove(p, p + a, b - a);
    }
    r->text.len = start + (b - a);
    RV_BUF_PUTC(&r->text, 0);
    push_field(r, start, b - a);
}

int rv_csv_next(rv_csv *c, rv_record *r, int *err)
{
    int ch, in_q = 0, at_start = 1, started = 0, only_space = 1;
    size_t start = 0;

    r->n = 0;
    r->text.len = 0;
    r->unterminated = 0;
    r->line = c->line;
    for (;;) {
        /* Fast path: copy a run of bytes that need no attention (not a
         * delimiter, quote or line end) in one go. Whatever ends the run is
         * handled one byte at a time below. */
        if (c->pos < c->len) {
            const unsigned char *b = c->buf + c->pos, *e = c->buf + c->len, *q = b, *t;
            if (in_q) {
                while (q < e && *q != DQ && *q != 0x0A && *q != 0x0D)
                    q++;
            } else {
                const unsigned char *stop = c->stop;
                if (c->stop_delim != c->delim) {
                    memset(c->stop, 0, sizeof c->stop);
                    c->stop[c->delim] = c->stop[DQ] = c->stop[0x0A] = c->stop[0x0D] = 1;
                    c->stop_delim = c->delim;
                }
                while (q < e && !stop[*q])
                    q++;
            }
            if (q > b) {
                if (!in_q) {
                    if (!started)
                        r->line = c->line;
                    for (t = b; t < q; t++) {
                        if (*t != ' ') {
                            only_space = 0;
                            at_start = 0;
                            break;
                        }
                    }
                    started = 1;
                }
                rv_buf_put(&r->text, (const char *)b, (size_t)(q - b));
                c->pos += (size_t)(q - b);
                continue;
            }
        }
        ch = nextc(c, err);
        if (ch == -2)
            return -1;
        if (ch == -1) {
            if (in_q)
                r->unterminated = 1;
            if (started) {
                finish_field(c, r, start);
                return 1;
            }
            return 0;
        }
        if (in_q) {
            if (ch == DQ) {
                int pk = peekc(c, err);
                if (pk == -2)
                    return -1;
                if (pk == DQ) {
                    nextc(c, err);
                    rv_buf_putc(&r->text, DQ);
                } else {
                    in_q = 0;
                }
            } else if (ch == 0x0D || ch == 0x0A) {
                if (ch == 0x0D) {
                    int pk = peekc(c, err);
                    if (pk == -2)
                        return -1;
                    if (pk == 0x0A)
                        nextc(c, err);
                }
                rv_buf_putc(&r->text, ' ');
                c->line++;
            } else {
                rv_buf_putc(&r->text, ch);
            }
            continue;
        }
        if (!started)
            r->line = c->line;
        if (ch == DQ && at_start && only_space) {
            r->text.len = start; /* drop spaces before the opening quote */
            in_q = 1;
            at_start = 0;
            only_space = 0;
            started = 1;
        } else if (ch == 0x0D || ch == 0x0A) {
            if (ch == 0x0D) {
                int pk = peekc(c, err);
                if (pk == -2)
                    return -1;
                if (pk == 0x0A)
                    nextc(c, err);
            }
            c->line++;
            if (started) {
                finish_field(c, r, start);
                return 1;
            }
            r->text.len = 0;
            at_start = 1;
            only_space = 1;
        } else if (ch == c->delim) {
            finish_field(c, r, start);
            start = r->text.len;
            at_start = 1;
            only_space = 1;
            started = 1;
        } else {
            rv_buf_putc(&r->text, ch);
            if (ch != ' ')
                only_space = 0;
            if (ch != ' ')
                at_start = 0;
            started = 1;
        }
    }
}
