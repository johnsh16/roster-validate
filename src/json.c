/*
 * Minimal JSON parser for the config file. Data module.
 * Lenient where hand-edited files need it: // and slash-star comments and
 * trailing commas are allowed.
 */
#include <stdlib.h>
#include <string.h>
#include "rv.h"
#ifdef __ILEC400__
#pragma convert(819)
#endif

typedef struct {
    const unsigned char *p, *end;
    long line;
    char *err;
    size_t errsz;
    int failed;
    int depth;
} jp;

static void jerr(jp *j, const char *msg)
{
    rv_buf b;
    size_t n;
    if (j->failed)
        return;
    j->failed = 1;
    rv_buf_init(&b);
    rv_buf_puts(&b, msg);
    rv_buf_puts(&b, " (line ");
    rv_buf_putl(&b, j->line);
    rv_buf_putc(&b, ')');
    n = b.len < j->errsz - 1 ? b.len : j->errsz - 1;
    memcpy(j->err, b.p, n);
    j->err[n] = 0;
    rv_buf_free(&b);
}

static void skip_ws(jp *j)
{
    while (j->p < j->end) {
        unsigned char c = *j->p;
        if (c == '\n') {
            j->line++;
            j->p++;
        } else if (c == ' ' || c == '\t' || c == '\r') {
            j->p++;
        } else if (c == '/' && j->p + 1 < j->end && j->p[1] == '/') {
            while (j->p < j->end && *j->p != '\n')
                j->p++;
        } else if (c == '/' && j->p + 1 < j->end && j->p[1] == '*') {
            j->p += 2;
            while (j->p + 1 < j->end && !(j->p[0] == '*' && j->p[1] == '/')) {
                if (*j->p == '\n')
                    j->line++;
                j->p++;
            }
            if (j->p + 1 >= j->end) {
                jerr(j, "unterminated comment");
                j->p = j->end;
                return;
            }
            j->p += 2;
        } else {
            break;
        }
    }
}

static rv_json *jnew(jp *j, int type)
{
    rv_json *v = (rv_json *)rv_calloc(1, sizeof *v);
    v->type = type;
    v->line = j->line;
    return v;
}

void rv_json_free(rv_json *v)
{
    size_t i;
    if (!v)
        return;
    for (i = 0; i < v->n; i++) {
        rv_json_free(v->items[i]);
        if (v->keys)
            free(v->keys[i]);
    }
    free(v->items);
    free(v->keys);
    free(v->keylens);
    free(v->s);
    free(v);
}

static int hex4(const unsigned char *p, unsigned long *v)
{
    int i, h;
    *v = 0;
    for (i = 0; i < 4; i++) {
        unsigned char c = p[i];
        if (RV_ISDIGIT(c))
            h = c - 0x30;
        else if (c >= 'a' && c <= 'f')
            h = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F')
            h = c - 'A' + 10;
        else
            return -1;
        *v = *v * 16 + (unsigned long)h;
    }
    return 0;
}

static int parse_string(jp *j, char **out, size_t *outlen)
{
    rv_buf b;
    unsigned long cp, lo;
    j->p++; /* opening quote */
    rv_buf_init(&b);
    while (j->p < j->end && *j->p != '"') {
        unsigned char c = *j->p;
        if (c == '\n') {
            jerr(j, "line break inside a string (write \\n)");
            rv_buf_free(&b);
            return -1;
        }
        if (c != '\\') {
            rv_buf_putc(&b, c);
            j->p++;
            continue;
        }
        j->p++;
        if (j->p >= j->end)
            break;
        c = *j->p++;
        switch (c) {
        case '"': rv_buf_putc(&b, '"'); break;
        case '\\': rv_buf_putc(&b, '\\'); break;
        case '/': rv_buf_putc(&b, '/'); break;
        case 'b': rv_buf_putc(&b, 0x08); break;
        case 'f': rv_buf_putc(&b, 0x0C); break;
        case 'n': rv_buf_putc(&b, 0x0A); break;
        case 'r': rv_buf_putc(&b, 0x0D); break;
        case 't': rv_buf_putc(&b, 0x09); break;
        case 'u':
            if (j->end - j->p < 4 || hex4(j->p, &cp) != 0) {
                jerr(j, "bad \\u escape in string");
                rv_buf_free(&b);
                return -1;
            }
            j->p += 4;
            if (cp >= 0xD800 && cp <= 0xDBFF && j->end - j->p >= 6 && j->p[0] == '\\' &&
                j->p[1] == 'u' && hex4(j->p + 2, &lo) == 0 && lo >= 0xDC00 && lo <= 0xDFFF) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                j->p += 6;
            }
            rv_buf_put_cp(&b, cp);
            break;
        default:
            /* A common mistake in hand-written configs: "\d" instead of "\\d".
             * JSON forbids it; say so clearly. */
            jerr(j, "invalid escape in string: inside JSON strings a regex backslash must be doubled, e.g. \"\\\\d\"");
            rv_buf_free(&b);
            return -1;
        }
    }
    if (j->p >= j->end) {
        jerr(j, "unterminated string");
        rv_buf_free(&b);
        return -1;
    }
    j->p++;
    rv_buf_cstr(&b);
    *out = b.p;
    *outlen = b.len;
    return 0;
}

static rv_json *parse_value(jp *j);

static rv_json *parse_container(jp *j, int obj)
{
    rv_json *v = jnew(j, obj ? RV_J_OBJ : RV_J_ARR), *item;
    size_t cap = 0;
    unsigned char close = obj ? '}' : ']';
    char *key = NULL;
    size_t keylen = 0;

    if (++j->depth > 64) {
        jerr(j, "nested too deeply");
        rv_json_free(v);
        return NULL;
    }
    j->p++;
    for (;;) {
        skip_ws(j);
        if (j->failed)
            break;
        if (j->p < j->end && *j->p == close) {
            j->p++;
            j->depth--;
            return v;
        }
        if (obj) {
            if (j->p >= j->end || *j->p != '"') {
                jerr(j, "expected a \"name\" in object");
                break;
            }
            if (parse_string(j, &key, &keylen) != 0)
                break;
            skip_ws(j);
            if (j->p >= j->end || *j->p != ':') {
                jerr(j, "expected : after name");
                free(key);
                break;
            }
            j->p++;
        }
        item = parse_value(j);
        if (!item) {
            free(key);
            break;
        }
        if (v->n == cap) {
            cap = cap ? cap * 2 : 8;
            v->items = (rv_json **)rv_realloc(v->items, cap * sizeof *v->items);
            if (obj) {
                v->keys = (char **)rv_realloc(v->keys, cap * sizeof *v->keys);
                v->keylens = (size_t *)rv_realloc(v->keylens, cap * sizeof *v->keylens);
            }
        }
        v->items[v->n] = item;
        if (obj) {
            v->keys[v->n] = key;
            v->keylens[v->n] = keylen;
            key = NULL;
        }
        v->n++;
        skip_ws(j);
        if (j->p < j->end && *j->p == ',') {
            j->p++;
            continue;
        }
        if (j->p < j->end && *j->p == close)
            continue;
        jerr(j, obj ? "expected , or } in object" : "expected , or ] in array");
        break;
    }
    rv_json_free(v);
    return NULL;
}

static rv_json *parse_value(jp *j)
{
    rv_json *v;
    const unsigned char *start;
    skip_ws(j);
    if (j->failed)
        return NULL;
    if (j->p >= j->end) {
        jerr(j, "unexpected end of file");
        return NULL;
    }
    switch (*j->p) {
    case '{':
        return parse_container(j, 1);
    case '[':
        return parse_container(j, 0);
    case '"':
        v = jnew(j, RV_J_STR);
        if (parse_string(j, &v->s, &v->slen) != 0) {
            rv_json_free(v);
            return NULL;
        }
        return v;
    case 't':
        if (j->end - j->p >= 4 && !memcmp(j->p, "true", 4)) {
            j->p += 4;
            v = jnew(j, RV_J_BOOL);
            v->b = 1;
            return v;
        }
        break;
    case 'f':
        if (j->end - j->p >= 5 && !memcmp(j->p, "false", 5)) {
            j->p += 5;
            return jnew(j, RV_J_BOOL);
        }
        break;
    case 'n':
        if (j->end - j->p >= 4 && !memcmp(j->p, "null", 4)) {
            j->p += 4;
            return jnew(j, RV_J_NULL);
        }
        break;
    default:
        if (*j->p == '-' || RV_ISDIGIT(*j->p)) {
            start = j->p;
            j->p++;
            while (j->p < j->end && (RV_ISDIGIT(*j->p) || *j->p == '.' || *j->p == 'e' ||
                                     *j->p == 'E' || *j->p == '+' || *j->p == '-'))
                j->p++;
            v = jnew(j, RV_J_NUM);
            v->s = rv_memdup((const char *)start, (size_t)(j->p - start));
            v->slen = (size_t)(j->p - start);
            return v;
        }
    }
    jerr(j, "unexpected character");
    return NULL;
}

rv_json *rv_json_parse(const char *text, size_t len, char *err, size_t errsz)
{
    jp j;
    rv_json *v;
    j.p = (const unsigned char *)text;
    j.end = j.p + len;
    j.line = 1;
    j.err = err;
    j.errsz = errsz;
    j.failed = 0;
    j.depth = 0;
    v = parse_value(&j);
    if (v) {
        skip_ws(&j);
        if (!j.failed && j.p < j.end)
            jerr(&j, "unexpected text after the end of the JSON");
        if (j.failed) {
            rv_json_free(v);
            v = NULL;
        }
    }
    return v;
}

const rv_json *rv_json_get(const rv_json *obj, const char *key)
{
    size_t i;
    if (!obj || obj->type != RV_J_OBJ)
        return NULL;
    for (i = 0; i < obj->n; i++)
        if (rv_ieq(obj->keys[i], obj->keylens[i], key))
            return obj->items[i];
    return NULL;
}

int rv_json_long(const rv_json *j, long *v)
{
    size_t i = 0;
    long r = 0;
    int neg = 0;
    const char *s;
    if (!j)
        return -1;
    if (j->type == RV_J_STR || j->type == RV_J_NUM) {
        s = j->s;
        if (!j->slen)
            return -1;
        if (s[0] == '-') {
            neg = 1;
            i = 1;
        }
        if (i >= j->slen)
            return -1;
        for (; i < j->slen; i++) {
            if (!RV_ISDIGIT((unsigned char)s[i]) || r > 100000000L)
                return -1;
            r = r * 10 + (s[i] - 0x30);
        }
        *v = neg ? -r : r;
        return 0;
    }
    return -1;
}
