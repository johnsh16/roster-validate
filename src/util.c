/* Memory, growable buffers and UTF-8 helpers. Data module (ASCII literals). */
#include <stdlib.h>
#include <string.h>
#include "rv.h"
#ifdef __ILEC400__
#pragma convert(819)
#endif

jmp_buf *rv_oom_jmp = NULL;

static void oom(void)
{
    if (rv_oom_jmp)
        longjmp(*rv_oom_jmp, 1);
    abort();
}

void *rv_malloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p)
        oom();
    return p;
}

void *rv_calloc(size_t n, size_t size)
{
    void *p;
    if (size && n > ((size_t)-1) / size)
        oom();
    p = calloc(n ? n : 1, size ? size : 1);
    if (!p)
        oom();
    return p;
}

void *rv_realloc(void *p, size_t n)
{
    void *q = realloc(p, n ? n : 1);
    if (!q)
        oom();
    return q;
}

char *rv_memdup(const char *p, size_t n)
{
    char *q = (char *)rv_malloc(n + 1);
    if (n)
        memcpy(q, p, n);
    q[n] = 0;
    return q;
}

void rv_buf_init(rv_buf *b)
{
    b->p = NULL;
    b->len = 0;
    b->cap = 0;
}

void rv_buf_free(rv_buf *b)
{
    free(b->p);
    rv_buf_init(b);
}

void rv_buf_reserve(rv_buf *b, size_t extra)
{
    size_t need = b->len + extra + 1; /* room for a NUL */
    size_t cap;
    if (need < b->len) /* overflow */
        oom();
    if (need <= b->cap)
        return;
    cap = b->cap ? b->cap : 64;
    while (cap < need) {
        if (cap > ((size_t)-1) / 2)
            oom();
        cap *= 2;
    }
    b->p = (char *)rv_realloc(b->p, cap);
    b->cap = cap;
}

void rv_buf_put(rv_buf *b, const char *s, size_t n)
{
    if (b->len >= b->cap || n >= b->cap - b->len) /* need len + n + 1 <= cap */
        rv_buf_reserve(b, n);
    if (n)
        memcpy(b->p + b->len, s, n);
    b->len += n;
}

void rv_buf_putc(rv_buf *b, int c)
{
    if (b->len + 2 > b->cap)
        rv_buf_reserve(b, 1);
    b->p[b->len++] = (char)c;
}

void rv_buf_puts(rv_buf *b, const char *s)
{
    rv_buf_put(b, s, strlen(s));
}

void rv_buf_putl(rv_buf *b, long v)
{
    char tmp[32];
    size_t n = rv_fmt_long(tmp, v);
    rv_buf_put(b, tmp, n);
}

void rv_buf_put_cp(rv_buf *b, unsigned long cp)
{
    char t[4];
    if (cp >= 0xD800 && cp <= 0xDFFF)
        cp = 0xFFFD;
    if (cp < 0x80) {
        RV_BUF_PUTC(b, (int)cp);
    } else if (cp < 0x800) {
        t[0] = (char)(0xC0 | (cp >> 6));
        t[1] = (char)(0x80 | (cp & 0x3F));
        rv_buf_put(b, t, 2);
    } else if (cp < 0x10000) {
        t[0] = (char)(0xE0 | (cp >> 12));
        t[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        t[2] = (char)(0x80 | (cp & 0x3F));
        rv_buf_put(b, t, 3);
    } else if (cp < 0x110000) {
        t[0] = (char)(0xF0 | (cp >> 18));
        t[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        t[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        t[3] = (char)(0x80 | (cp & 0x3F));
        rv_buf_put(b, t, 4);
    } else {
        rv_buf_put_cp(b, 0xFFFD);
    }
}

const char *rv_buf_cstr(rv_buf *b)
{
    rv_buf_reserve(b, 0);
    b->p[b->len] = 0;
    return b->p;
}

int rv_ieq(const char *s, size_t n, const char *lit)
{
    size_t i;
    for (i = 0; i < n; i++) {
        unsigned char a = (unsigned char)s[i], c = (unsigned char)lit[i];
        if (!c || RV_TOLOWER(a) != RV_TOLOWER(c))
            return 0;
    }
    return lit[n] == 0;
}

int rv_utf8_valid_len(const unsigned char *s, size_t n)
{
    unsigned char c;
    if (!n)
        return 0;
    c = s[0];
    if (c < 0x80)
        return 1;
    if (c < 0xC2)
        return -1;
    if (c < 0xE0) {
        if (n < 2)
            return 0;
        return (s[1] & 0xC0) == 0x80 ? 2 : -1;
    }
    if (c < 0xF0) {
        if (n < 2)
            return 0;
        if ((s[1] & 0xC0) != 0x80 || (c == 0xE0 && s[1] < 0xA0) || (c == 0xED && s[1] > 0x9F))
            return -1;
        if (n < 3)
            return 0;
        return (s[2] & 0xC0) == 0x80 ? 3 : -1;
    }
    if (c < 0xF5) {
        if (n < 2)
            return 0;
        if ((s[1] & 0xC0) != 0x80 || (c == 0xF0 && s[1] < 0x90) || (c == 0xF4 && s[1] > 0x8F))
            return -1;
        if (n < 3)
            return 0;
        if ((s[2] & 0xC0) != 0x80)
            return -1;
        if (n < 4)
            return 0;
        return (s[3] & 0xC0) == 0x80 ? 4 : -1;
    }
    return -1;
}

size_t rv_utf8_decode(const unsigned char *s, size_t n, unsigned long *cp)
{
    int k = rv_utf8_valid_len(s, n);
    if (k <= 1) {
        *cp = n ? s[0] : 0;
        return 1;
    }
    if (k == 2)
        *cp = ((unsigned long)(s[0] & 0x1F) << 6) | (s[1] & 0x3F);
    else if (k == 3)
        *cp = ((unsigned long)(s[0] & 0x0F) << 12) | ((unsigned long)(s[1] & 0x3F) << 6) | (s[2] & 0x3F);
    else
        *cp = ((unsigned long)(s[0] & 0x07) << 18) | ((unsigned long)(s[1] & 0x3F) << 12) |
              ((unsigned long)(s[2] & 0x3F) << 6) | (s[3] & 0x3F);
    return (size_t)k;
}

size_t rv_fmt_long(char *dst, long v)
{
    char tmp[32];
    size_t n = 0, i;
    unsigned long u;
    int neg = v < 0;
    u = neg ? (unsigned long)(-(v + 1)) + 1 : (unsigned long)v;
    do {
        tmp[n++] = (char)(0x30 + (u % 10));
        u /= 10;
    } while (u);
    i = 0;
    if (neg)
        dst[i++] = '-';
    while (n)
        dst[i++] = tmp[--n];
    dst[i] = 0;
    return i;
}
