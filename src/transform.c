/*
 * Built-in field transforms. Data module.
 *
 * A config item's "transform" is one step or a list of steps applied in
 * order. A step is a name ("trim") or an object with a "name" and options
 * ({"name": "date", "format": "YYYY-MM-DD"}). See docs/CONFIG.md.
 *
 * A step fails (the value cannot be transformed, e.g. "13/45/2020" for date);
 * the field is then treated like a failed regex and its ifFail applies.
 */
#include <stdlib.h>
#include <string.h>
#include "rv.h"
#ifdef __ILEC400__
#pragma convert(819)
#endif

enum {
    T_TRIM, T_UPPER, T_LOWER, T_COLLAPSE, T_DIGITS, T_REMOVE, T_REPLACE, T_PAD, T_TRUNCATE,
    T_DEFAULT, T_CONSTANT, T_MAP, T_DATE, T_PHONE, T_ZIP, T_REQUIRED
};

typedef struct {
    int kind;
    char *s1;   /* remove: chars; replace: replacement; pad: char; default/constant: value; date/phone: format */
    size_t s1len;
    long n;     /* pad/truncate length; date pivot (-1 = current year) */
    int flag;   /* pad: right side; map: case-sensitive; zip: no plus4; date: day-first */
    rv_re *re;
    char **from, **to;
    size_t *fromlen, *tolen, nmap;
    int has_default, keep_unmapped;
    char *def;
    size_t deflen;
} step;

struct rv_xf {
    step *steps;
    size_t n;
    rv_buf *work; /* 3 buffers reused by every call: two for the steps, one
                     for phone and zip. A transform belongs to one run. */
};

static void set_err(char *err, size_t errsz, const char *a, const char *b)
{
    rv_buf m;
    size_t n;
    rv_buf_init(&m);
    rv_buf_puts(&m, a);
    if (b)
        rv_buf_puts(&m, b);
    n = m.len < errsz - 1 ? m.len : errsz - 1;
    memcpy(err, m.p, n);
    err[n] = 0;
    rv_buf_free(&m);
}

static const struct {
    const char *name;
    int kind;
} NAMES[] = {
    {"trim", T_TRIM}, {"upper", T_UPPER}, {"uppercase", T_UPPER}, {"toUpperCase", T_UPPER},
    {"lower", T_LOWER}, {"lowercase", T_LOWER}, {"toLowerCase", T_LOWER},
    {"collapseSpaces", T_COLLAPSE}, {"digits", T_DIGITS}, {"digitsOnly", T_DIGITS},
    {"remove", T_REMOVE}, {"removeChars", T_REMOVE}, {"replace", T_REPLACE},
    {"pad", T_PAD}, {"padLeft", T_PAD}, {"truncate", T_TRUNCATE}, {"default", T_DEFAULT},
    {"defaultIfEmpty", T_DEFAULT}, {"constant", T_CONSTANT}, {"map", T_MAP}, {"date", T_DATE},
    {"phone", T_PHONE}, {"zip", T_ZIP}, {"required", T_REQUIRED}, {NULL, 0}
};

static const char *str_opt(const rv_json *o, const char *key, size_t *len)
{
    const rv_json *v = rv_json_get(o, key);
    if (!v || v->type != RV_J_STR)
        return NULL;
    *len = v->slen;
    return v->s;
}

static int bool_opt(const rv_json *o, const char *key, int def)
{
    const rv_json *v = rv_json_get(o, key);
    if (!v || v->type != RV_J_BOOL)
        return def;
    return v->b;
}

static int compile_step(const rv_json *spec, step *st, char *err, size_t errsz)
{
    const rv_json *nm = spec, *o = NULL, *v;
    const char *s;
    size_t len, i;
    long n;
    char rerr[200];

    memset(st, 0, sizeof *st);
    if (spec->type == RV_J_OBJ) {
        o = spec;
        nm = rv_json_get(spec, "name");
        if (!nm)
            nm = rv_json_get(spec, "fn");
        if (!nm)
            nm = rv_json_get(spec, "type");
    }
    if (!nm || nm->type != RV_J_STR) {
        set_err(err, errsz, "a transform step needs a name, e.g. \"trim\" or {\"name\": \"date\"}", NULL);
        return -1;
    }
    for (i = 0; NAMES[i].name; i++)
        if (rv_ieq(nm->s, nm->slen, NAMES[i].name))
            break;
    if (!NAMES[i].name) {
        set_err(err, errsz, "unknown transform: ", nm->s);
        return -1;
    }
    st->kind = NAMES[i].kind;
    st->n = -1;
    switch (st->kind) {
    case T_REMOVE:
        s = str_opt(o, "chars", &len);
        if (!s) {
            set_err(err, errsz, "transform remove needs \"chars\"", NULL);
            return -1;
        }
        st->s1 = rv_memdup(s, len);
        st->s1len = len;
        break;
    case T_REPLACE:
        s = str_opt(o, "pattern", &len);
        if (!s) {
            set_err(err, errsz, "transform replace needs \"pattern\"", NULL);
            return -1;
        }
        st->re = rv_re_compile_literal(s, len, rerr, sizeof rerr);
        if (!st->re) {
            set_err(err, errsz, "transform replace: bad pattern: ", rerr);
            return -1;
        }
        s = str_opt(o, "with", &len);
        if (!s)
            s = str_opt(o, "replacement", &len);
        if (!s) {
            s = "";
            len = 0;
        }
        st->s1 = rv_memdup(s, len);
        st->s1len = len;
        break;
    case T_PAD:
    case T_TRUNCATE:
        if (rv_json_long(rv_json_get(o, "length"), &n) != 0 || n < 1 || n > 10000) {
            set_err(err, errsz, st->kind == T_PAD ? "transform pad needs \"length\" (1-10000)"
                                                  : "transform truncate needs \"length\" (1-10000)", NULL);
            return -1;
        }
        st->n = n;
        if (st->kind == T_PAD) {
            s = str_opt(o, "char", &len);
            if (!s || !len) {
                s = "0";
                len = 1;
            }
            st->s1 = rv_memdup(s, len);
            st->s1len = len;
            s = str_opt(o, "side", &len);
            st->flag = s && rv_ieq(s, len, "right");
        }
        break;
    case T_DEFAULT:
    case T_CONSTANT:
        v = rv_json_get(o, "value");
        if (!v || (v->type != RV_J_STR && v->type != RV_J_NUM)) {
            set_err(err, errsz, "transform default/constant needs a \"value\"", NULL);
            return -1;
        }
        st->s1 = rv_memdup(v->s, v->slen);
        st->s1len = v->slen;
        break;
    case T_MAP:
        v = rv_json_get(o, "values");
        if (!v || v->type != RV_J_OBJ) {
            set_err(err, errsz, "transform map needs \"values\": {\"from\": \"to\", ...}", NULL);
            return -1;
        }
        st->nmap = v->n;
        st->from = (char **)rv_calloc(v->n, sizeof(char *));
        st->to = (char **)rv_calloc(v->n, sizeof(char *));
        st->fromlen = (size_t *)rv_calloc(v->n, sizeof(size_t));
        st->tolen = (size_t *)rv_calloc(v->n, sizeof(size_t));
        for (i = 0; i < v->n; i++) {
            if (v->items[i]->type != RV_J_STR && v->items[i]->type != RV_J_NUM) {
                set_err(err, errsz, "transform map: every value must be a string", NULL);
                return -1;
            }
            st->from[i] = rv_memdup(v->keys[i], v->keylens[i]);
            st->fromlen[i] = v->keylens[i];
            st->to[i] = rv_memdup(v->items[i]->s, v->items[i]->slen);
            st->tolen[i] = v->items[i]->slen;
        }
        st->flag = bool_opt(o, "caseSensitive", 0);
        st->keep_unmapped = bool_opt(o, "keepUnmapped", 0);
        v = rv_json_get(o, "default");
        if (v && (v->type == RV_J_STR || v->type == RV_J_NUM)) {
            st->has_default = 1;
            st->def = rv_memdup(v->s, v->slen);
            st->deflen = v->slen;
        }
        break;
    case T_DATE:
        s = str_opt(o, "format", &len);
        if (!s) {
            s = "YYYY-MM-DD";
            len = 10;
        }
        st->s1 = rv_memdup(s, len);
        st->s1len = len;
        s = str_opt(o, "order", &len);
        if (s && rv_ieq(s, len, "DMY"))
            st->flag = 1;
        else if (s && !rv_ieq(s, len, "MDY")) {
            set_err(err, errsz, "transform date: \"order\" must be \"MDY\" or \"DMY\"", NULL);
            return -1;
        }
        if (rv_json_get(o, "pivot")) {
            if (rv_json_long(rv_json_get(o, "pivot"), &n) != 0 || n < 0 || n > 99) {
                set_err(err, errsz, "transform date: \"pivot\" must be 0-99", NULL);
                return -1;
            }
            st->n = n;
        }
        break;
    case T_PHONE:
        s = str_opt(o, "format", &len);
        if (s) {
            size_t hashes = 0;
            for (i = 0; i < len; i++)
                hashes += s[i] == '#';
            if (hashes != 10) {
                set_err(err, errsz, "transform phone: \"format\" needs exactly 10 # signs, e.g. \"(###) ###-####\"", NULL);
                return -1;
            }
            st->s1 = rv_memdup(s, len);
            st->s1len = len;
        }
        break;
    case T_ZIP:
        st->flag = !bool_opt(o, "plus4", 1);
        break;
    default:
        break;
    }
    return 0;
}

static void free_step(step *st)
{
    size_t i;
    free(st->s1);
    free(st->def);
    rv_re_free(st->re);
    for (i = 0; i < st->nmap; i++) {
        free(st->from[i]);
        free(st->to[i]);
    }
    free(st->from);
    free(st->to);
    free(st->fromlen);
    free(st->tolen);
}

void rv_xf_free(rv_xf *xf)
{
    size_t i;
    if (!xf)
        return;
    for (i = 0; i < xf->n; i++)
        free_step(&xf->steps[i]);
    free(xf->steps);
    if (xf->work) {
        for (i = 0; i < 3; i++)
            rv_buf_free(&xf->work[i]);
        free(xf->work);
    }
    free(xf);
}

rv_xf *rv_xf_compile(const rv_json *spec, char *err, size_t errsz)
{
    rv_xf *xf = (rv_xf *)rv_calloc(1, sizeof *xf);
    size_t i, n = spec->type == RV_J_ARR ? spec->n : 1;
    if (!n) {
        set_err(err, errsz, "transform list is empty", NULL);
        free(xf);
        return NULL;
    }
    xf->steps = (step *)rv_calloc(n, sizeof *xf->steps);
    xf->work = (rv_buf *)rv_calloc(3, sizeof *xf->work);
    for (i = 0; i < 3; i++)
        rv_buf_init(&xf->work[i]);
    for (i = 0; i < n; i++) {
        if (compile_step(spec->type == RV_J_ARR ? spec->items[i] : spec, &xf->steps[i], err, errsz) != 0) {
            xf->n = i + 1;
            rv_xf_free(xf);
            return NULL;
        }
    }
    xf->n = n;
    return xf;
}

/* ------------------------------------------------------------ helpers */

static size_t cp_count(const char *s, size_t n)
{
    size_t i, c = 0;
    for (i = 0; i < n; i++)
        c += ((unsigned char)s[i] & 0xC0) != 0x80;
    return c;
}

static int is_ws_cp(unsigned long cp)
{
    return cp == 0x20 || (cp >= 0x09 && cp <= 0x0D) || cp == 0xA0;
}

static unsigned long case_cp(unsigned long cp, int upper)
{
    if (upper) {
        if (cp >= 0x61 && cp <= 0x7A)
            return cp - 0x20;
        if (cp >= 0xE0 && cp <= 0xFE && cp != 0xF7)
            return cp - 0x20;
    } else {
        if (cp >= 0x41 && cp <= 0x5A)
            return cp + 0x20;
        if (cp >= 0xC0 && cp <= 0xDE && cp != 0xD7)
            return cp + 0x20;
    }
    return cp;
}

static int has_cp(const char *set, size_t setlen, unsigned long cp)
{
    size_t i = 0, k;
    unsigned long c;
    while (i < setlen) {
        k = rv_utf8_decode((const unsigned char *)set + i, setlen - i, &c);
        if (c == cp)
            return 1;
        i += k;
    }
    return 0;
}

static void digits_of(const char *s, size_t n, rv_buf *out)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (RV_ISDIGIT((unsigned char)s[i]))
            RV_BUF_PUTC(out, s[i]);
}

/* ------------------------------------------------------------ dates */

static const char *MONTHS[12] = {"jan", "feb", "mar", "apr", "may", "jun",
                                 "jul", "aug", "sep", "oct", "nov", "dec"};

static int month_of(const char *w, size_t n)
{
    int m;
    if (n < 3)
        return 0;
    for (m = 0; m < 12; m++)
        if (RV_TOLOWER((unsigned char)w[0]) == MONTHS[m][0] &&
            RV_TOLOWER((unsigned char)w[1]) == MONTHS[m][1] &&
            RV_TOLOWER((unsigned char)w[2]) == MONTHS[m][2])
            return m + 1;
    return 0;
}

static int days_in(int y, int m)
{
    static const int d[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0))
        return 29;
    return d[m - 1];
}

typedef struct {
    int isnum;
    long val;
    size_t len;
    const char *p;
} tok;

static long numval(const char *p, size_t n)
{
    long v = 0;
    size_t i;
    for (i = 0; i < n && i < 9; i++)
        v = v * 10 + (p[i] - 0x30);
    return v;
}

static int parse_date(const char *s, size_t n, int dmy, int pivot, int *Y, int *M, int *D)
{
    tok t[4];
    size_t nt = 0, i = 0, j, cut = n;
    int y, m, d;

    /* Drop a time of day: from the space or T before the first ':'. */
    for (j = 0; j < n; j++)
        if (s[j] == ':')
            break;
    if (j < n) {
        while (j > 0 && s[j - 1] != ' ' && s[j - 1] != 'T')
            j--;
        if (j == 0)
            return 0;
        cut = j - 1;
    }
    while (i < cut) {
        unsigned char c = (unsigned char)s[i];
        if (RV_ISDIGIT(c) || RV_ISALPHA(c)) {
            j = i;
            if (RV_ISDIGIT(c))
                while (j < cut && RV_ISDIGIT((unsigned char)s[j]))
                    j++;
            else
                while (j < cut && RV_ISALPHA((unsigned char)s[j]))
                    j++;
            if (nt == 4)
                return 0;
            t[nt].isnum = RV_ISDIGIT(c);
            t[nt].p = s + i;
            t[nt].len = j - i;
            t[nt].val = t[nt].isnum ? numval(s + i, j - i) : 0;
            nt++;
            i = j;
        } else if (c == ' ' || c == '/' || c == '-' || c == '.' || c == ',') {
            i++;
        } else {
            return 0;
        }
    }
    if (nt == 1 && t[0].isnum && t[0].len == 8) {
        long v = t[0].val;
        y = (int)(v / 10000);
        m = (int)(v / 100 % 100);
        d = (int)(v % 100);
        if (!(y >= 1800 && y <= 2199 && m >= 1 && m <= 12 && d >= 1 && d <= days_in(y, m))) {
            /* MMDDYYYY or DDMMYYYY */
            y = (int)(v % 10000);
            m = (int)(v / 1000000);
            d = (int)(v / 10000 % 100);
            if (dmy) {
                int x = m;
                m = d;
                d = x;
            }
        }
    } else if (nt == 3) {
        if (t[0].isnum && t[0].len == 4 && t[1].isnum && t[2].isnum) {
            y = (int)t[0].val; m = (int)t[1].val; d = (int)t[2].val;
        } else if (t[0].isnum && t[0].len == 4 && !t[1].isnum && t[2].isnum) {
            y = (int)t[0].val; m = month_of(t[1].p, t[1].len); d = (int)t[2].val;
        } else if (t[0].isnum && t[1].isnum && t[2].isnum && t[0].len <= 2 && t[1].len <= 2 &&
                   (t[2].len == 4 || t[2].len == 2)) {
            if (dmy) {
                d = (int)t[0].val; m = (int)t[1].val;
            } else {
                m = (int)t[0].val; d = (int)t[1].val;
            }
            y = (int)t[2].val;
            if (t[2].len == 2)
                y += y <= pivot ? 2000 : 1900;
        } else if (t[0].isnum && !t[1].isnum && t[2].isnum && t[0].len <= 2) {
            d = (int)t[0].val; m = month_of(t[1].p, t[1].len); y = (int)t[2].val;
            if (t[2].len == 2)
                y += y <= pivot ? 2000 : 1900;
            else if (t[2].len != 4)
                return 0;
        } else if (!t[0].isnum && t[1].isnum && t[2].isnum && t[1].len <= 2) {
            m = month_of(t[0].p, t[0].len); d = (int)t[1].val; y = (int)t[2].val;
            if (t[2].len == 2)
                y += y <= pivot ? 2000 : 1900;
            else if (t[2].len != 4)
                return 0;
        } else {
            return 0;
        }
    } else {
        return 0;
    }
    if (y < 1000 || y > 9999 || m < 1 || m > 12 || d < 1 || d > days_in(y, m))
        return 0;
    *Y = y;
    *M = m;
    *D = d;
    return 1;
}

static void put_num(rv_buf *b, int v, int width)
{
    char tmp[16];
    size_t n = rv_fmt_long(tmp, v), i;
    for (i = n; i < (size_t)width; i++)
        rv_buf_putc(b, '0');
    rv_buf_put(b, tmp, n);
}

static void format_date(rv_buf *out, const char *f, size_t n, int y, int m, int d)
{
    size_t i = 0;
    while (i < n) {
        if (n - i >= 4 && !memcmp(f + i, "YYYY", 4)) {
            put_num(out, y, 4);
            i += 4;
        } else if (n - i >= 2 && !memcmp(f + i, "YY", 2)) {
            put_num(out, y % 100, 2);
            i += 2;
        } else if (n - i >= 2 && !memcmp(f + i, "MM", 2)) {
            put_num(out, m, 2);
            i += 2;
        } else if (n - i >= 2 && !memcmp(f + i, "DD", 2)) {
            put_num(out, d, 2);
            i += 2;
        } else if (f[i] == 'M') {
            put_num(out, m, 1);
            i++;
        } else if (f[i] == 'D') {
            put_num(out, d, 1);
            i++;
        } else {
            RV_BUF_PUTC(out, f[i++]);
        }
    }
}

/* ------------------------------------------------------------ apply */

static int apply_step(const step *st, const char *s, size_t n, rv_buf *out, rv_buf *tmp, int year)
{
    size_t i, k, a, b;
    unsigned long cp;

    switch (st->kind) {
    case T_TRIM:
        a = 0;
        b = n;
        while (a < b) {
            k = rv_utf8_decode((const unsigned char *)s + a, b - a, &cp);
            if (!is_ws_cp(cp))
                break;
            a += k;
        }
        while (b > a) {
            size_t q = b - 1;
            while (q > a && ((unsigned char)s[q] & 0xC0) == 0x80)
                q--;
            rv_utf8_decode((const unsigned char *)s + q, b - q, &cp);
            if (!is_ws_cp(cp))
                break;
            b = q;
        }
        rv_buf_put(out, s + a, b - a);
        return 1;
    case T_UPPER:
    case T_LOWER:
        for (i = 0; i < n; i += k) {
            k = rv_utf8_decode((const unsigned char *)s + i, n - i, &cp);
            if (k == 1 && cp >= 0x80)
                RV_BUF_PUTC(out, s[i]); /* not valid UTF-8: keep the byte */
            else
                rv_buf_put_cp(out, case_cp(cp, st->kind == T_UPPER));
        }
        return 1;
    case T_COLLAPSE: {
        int pending = 0;
        for (i = 0; i < n; i += k) {
            k = rv_utf8_decode((const unsigned char *)s + i, n - i, &cp);
            if (is_ws_cp(cp)) {
                pending = out->len > 0;
                continue;
            }
            if (pending)
                rv_buf_putc(out, ' ');
            pending = 0;
            rv_buf_put(out, s + i, k);
        }
        return 1;
    }
    case T_DIGITS:
        digits_of(s, n, out);
        return 1;
    case T_REMOVE:
        for (i = 0; i < n; i += k) {
            k = rv_utf8_decode((const unsigned char *)s + i, n - i, &cp);
            if (!has_cp(st->s1, st->s1len, cp))
                rv_buf_put(out, s + i, k);
        }
        return 1;
    case T_REPLACE: {
        size_t pos = 0, ms, me;
        int r;
        while (pos <= n) {
            r = rv_re_search(st->re, s, n, pos, &ms, &me);
            if (r < 0)
                return 0;
            if (r == 0)
                break;
            rv_buf_put(out, s + pos, ms - pos);
            rv_buf_put(out, st->s1, st->s1len);
            if (me == ms) { /* empty match: copy one character and move on */
                if (ms >= n) {
                    pos = n + 1;
                    break;
                }
                k = rv_utf8_decode((const unsigned char *)s + ms, n - ms, &cp);
                rv_buf_put(out, s + ms, k);
                pos = ms + k;
            } else {
                pos = me;
            }
        }
        if (pos <= n)
            rv_buf_put(out, s + pos, n - pos);
        return 1;
    }
    case T_PAD:
        k = cp_count(s, n);
        if (n == 0 || k >= (size_t)st->n) {
            rv_buf_put(out, s, n);
            return 1;
        }
        if (st->flag)
            rv_buf_put(out, s, n);
        for (i = k; i < (size_t)st->n; i++)
            rv_buf_put(out, st->s1, st->s1len);
        if (!st->flag)
            rv_buf_put(out, s, n);
        return 1;
    case T_TRUNCATE:
        for (i = 0, k = 0; i < n && k < (size_t)st->n; k++) {
            i++;
            while (i < n && ((unsigned char)s[i] & 0xC0) == 0x80)
                i++;
        }
        rv_buf_put(out, s, i);
        return 1;
    case T_DEFAULT:
        if (n)
            rv_buf_put(out, s, n);
        else
            rv_buf_put(out, st->s1, st->s1len);
        return 1;
    case T_CONSTANT:
        rv_buf_put(out, st->s1, st->s1len);
        return 1;
    case T_REQUIRED:
        rv_buf_put(out, s, n);
        return n > 0;
    case T_MAP:
        for (i = 0; i < st->nmap; i++) {
            if (st->fromlen[i] != n)
                continue;
            if (st->flag ? !memcmp(st->from[i], s, n) : rv_ieq(s, n, st->from[i])) {
                rv_buf_put(out, st->to[i], st->tolen[i]);
                return 1;
            }
        }
        if (st->keep_unmapped) {
            rv_buf_put(out, s, n);
            return 1;
        }
        if (st->has_default) {
            rv_buf_put(out, st->def, st->deflen);
            return 1;
        }
        return 0;
    case T_DATE: {
        int y, m, d, pivot = st->n >= 0 ? (int)st->n : year % 100;
        if (!n)
            return 1;
        if (!parse_date(s, n, st->flag, pivot, &y, &m, &d))
            return 0;
        format_date(out, st->s1, st->s1len, y, m, d);
        return 1;
    }
    case T_PHONE:
        if (!n)
            return 1;
        tmp->len = 0;
        /* stop at an extension marker: "555-123-4567 x12" */
        for (i = 0; i < n; i++)
            if (s[i] == 'x' || s[i] == 'X' || s[i] == '#')
                break;
        digits_of(s, i, tmp);
        if (tmp->len == 11 && tmp->p[0] == '1') {
            memmove(tmp->p, tmp->p + 1, 10);
            tmp->len = 10;
        }
        if (tmp->len != 10)
            return 0;
        if (st->s1) {
            for (i = 0, k = 0; i < st->s1len; i++)
                RV_BUF_PUTC(out, st->s1[i] == '#' ? tmp->p[k++] : st->s1[i]);
        } else {
            rv_buf_put(out, tmp->p, 10);
        }
        return 1;
    case T_ZIP:
        if (!n)
            return 1;
        tmp->len = 0;
        for (i = 0; i < n; i++) {
            unsigned char c = (unsigned char)s[i];
            if (!RV_ISDIGIT(c) && c != '-' && c != ' ')
                return 0;
        }
        digits_of(s, n, tmp);
        if (tmp->len == 3 || tmp->len == 4 || tmp->len == 8) {
            /* leading zeros lost in a spreadsheet: 2134 -> 02134 */
            size_t want = tmp->len == 8 ? 9 : 5;
            size_t pad = want - tmp->len;
            rv_buf_reserve(tmp, pad);
            memmove(tmp->p + pad, tmp->p, tmp->len);
            memset(tmp->p, '0', pad);
            tmp->len = want;
        }
        if (tmp->len == 5 || (tmp->len == 9 && st->flag)) {
            rv_buf_put(out, tmp->p, 5);
        } else if (tmp->len == 9) {
            rv_buf_put(out, tmp->p, 5);
            rv_buf_putc(out, '-');
            rv_buf_put(out, tmp->p + 5, 4);
        } else {
            return 0;
        }
        return 1;
    }
    return 0;
}

int rv_xf_apply(const rv_xf *xf, const char *s, size_t n, rv_buf *out, int current_year)
{
    /* Each step reads the previous step's output and writes the other work
     * buffer; the last step writes to out directly. */
    const char *cur = s;
    size_t i, curlen = n;
    rv_buf *dst;
    int ok = 1;
    out->len = 0;
    for (i = 0; i < xf->n && ok; i++) {
        dst = i + 1 == xf->n ? out : &xf->work[i & 1];
        dst->len = 0;
        ok = apply_step(&xf->steps[i], cur, curlen, dst, &xf->work[2], current_year);
        cur = dst->p ? dst->p : "";
        curlen = dst->len;
    }
    if (!ok)
        out->len = 0;
    return ok;
}
