/*
 * Encoding detection and streaming decoding to UTF-8. Data module.
 *
 * Follows roster-normalize (src/encoding.rs):
 *   1. encoding named in the config: use it;
 *   2. byte-order mark: UTF-8, UTF-16LE, UTF-16BE;
 *   3. no BOM, NULs in nearly every other byte: UTF-16LE/BE;
 *   4. not valid UTF-8 and looks like EBCDIC: CCSID 37;
 *   5. valid UTF-8 throughout: pass through;
 *   6. mostly UTF-8 with a few stray bytes: those bytes read as Windows-1252;
 *   7. otherwise Windows-1252. (roster-normalize guesses among all legacy
 *      encodings with chardetng; this program assumes Windows-1252, which is
 *      what US roster files in a legacy encoding almost always are. Name the
 *      encoding in the config for anything else.)
 */
#include <stdlib.h>
#include <string.h>
#include "rv.h"
#ifdef __ILEC400__
#pragma convert(819)
#endif

#define HEAD 4096
#define HIGH_BITS (~0UL / 0xFF * 0x80) /* 0x8080...80 in an unsigned long */

static void set_name(rv_plan *p, const char *s)
{
    size_t n = strlen(s);
    if (n >= sizeof p->name)
        n = sizeof p->name - 1;
    memcpy(p->name, s, n);
    p->name[n] = 0;
}

static long read_full(rv_src *src, unsigned char *buf, size_t n, int *err)
{
    size_t got = 0;
    long r;
    while (got < n) {
        r = src->read(src->ctx, buf + got, n - got, err);
        if (r < 0)
            return -1;
        if (r == 0)
            break;
        got += (size_t)r;
    }
    return (long)got;
}

static int utf16_guess(const unsigned char *s, size_t len)
{
    size_t n = len & ~(size_t)1, i, pairs, even = 0, odd = 0;
    if (n < 8)
        return -1;
    pairs = n / 2;
    for (i = 0; i < n; i += 2) {
        even += s[i] == 0;
        odd += s[i + 1] == 0;
    }
    if (odd * 10 >= pairs * 7 && even * 10 <= pairs)
        return RV_ENC_UTF16LE;
    if (even * 10 >= pairs * 7 && odd * 10 <= pairs)
        return RV_ENC_UTF16BE;
    return -1;
}

static int looks_ebcdic(const unsigned char *s, size_t n)
{
    size_t i, ebc = 0, asc = 0, sp40 = 0, sp20 = 0, nle = 0, nla = 0;
    unsigned char b;
    if (n < 16)
        return 0;
    for (i = 0; i < n; i++) {
        b = s[i];
        if ((b >= 0x81 && b <= 0x89) || (b >= 0x91 && b <= 0x99) || (b >= 0xA2 && b <= 0xA9) ||
            (b >= 0xC1 && b <= 0xC9) || (b >= 0xD1 && b <= 0xD9) || (b >= 0xE2 && b <= 0xE9) ||
            (b >= 0xF0 && b <= 0xF9))
            ebc++;
        else if (RV_ISALNUM(b))
            asc++;
        else if (b == 0x40)
            sp40++;
        else if (b == 0x20)
            sp20++;
        else if (b == 0x15 || b == 0x25)
            nle++;
        else if (b == 0x0A)
            nla++;
    }
    return ebc >= 8 && ebc * 10 >= (ebc + asc) * 6 && sp40 >= sp20 && nle >= nla;
}

/* Valid UTF-8, ignoring a sequence cut off at the end. */
static int head_is_utf8(const unsigned char *s, size_t n)
{
    size_t i = 0;
    int k;
    while (i < n) {
        k = rv_utf8_valid_len(s + i, n - i);
        if (k < 0)
            return 0;
        if (k == 0)
            return 1;
        i += (size_t)k;
    }
    return 1;
}

static int parse_forced(const char *name, rv_plan *p)
{
    char l[40];
    size_t n = 0, i = 0;
    long num = 0;
    int digits = 1;
    while (name[i] == ' ')
        i++;
    for (; name[i] && n < sizeof l - 1; i++) {
        unsigned char c = (unsigned char)name[i];
        if (c == ' ' || c == '-' || c == '_')
            continue;
        l[n++] = (char)RV_TOLOWER(c);
    }
    l[n] = 0;
    /* Strip ccsid / ibm / cp prefixes from numeric names. */
    i = 0;
    if (strncmp(l, "ccsid", 5) == 0)
        i = 5;
    else if (strncmp(l, "ibm", 3) == 0)
        i = 3;
    else if (strncmp(l, "cp", 2) == 0)
        i = 2;
    if (!l[i])
        digits = 0;
    {
        size_t j;
        for (j = i; l[j]; j++) {
            if (!RV_ISDIGIT((unsigned char)l[j])) {
                digits = 0;
                break;
            }
            num = num * 10 + (l[j] - 0x30);
            if (num > 100000)
                digits = 0;
        }
    }
    p->table = NULL;
    if (digits) {
        switch (num) {
        case 37: p->kind = RV_ENC_EBCDIC; p->table = rv_cp037; set_name(p, "EBCDIC CCSID 37"); return 0;
        case 1140: p->kind = RV_ENC_EBCDIC; p->table = rv_cp1140; set_name(p, "EBCDIC CCSID 1140"); return 0;
        case 500: p->kind = RV_ENC_EBCDIC; p->table = rv_cp500; set_name(p, "EBCDIC CCSID 500"); return 0;
        case 273: p->kind = RV_ENC_EBCDIC; p->table = rv_cp273; set_name(p, "EBCDIC CCSID 273"); return 0;
        case 1208: p->kind = RV_ENC_UTF8; set_name(p, "UTF-8"); return 0;
        case 1200: case 13488: case 1201: p->kind = RV_ENC_UTF16BE; set_name(p, "UTF-16BE"); return 0;
        case 819: case 367: case 1252: p->kind = RV_ENC_CP1252; set_name(p, "Windows-1252"); return 0;
        default: return -2;
        }
    }
    if (!strcmp(l, "utf8")) { p->kind = RV_ENC_UTF8; set_name(p, "UTF-8"); return 0; }
    if (!strcmp(l, "utf16le")) { p->kind = RV_ENC_UTF16LE; set_name(p, "UTF-16LE"); return 0; }
    if (!strcmp(l, "utf16be") || !strcmp(l, "utf16")) { p->kind = RV_ENC_UTF16BE; set_name(p, "UTF-16BE"); return 0; }
    if (!strcmp(l, "windows1252") || !strcmp(l, "iso88591") || !strcmp(l, "latin1") ||
        !strcmp(l, "ascii") || !strcmp(l, "usascii")) {
        p->kind = RV_ENC_CP1252; set_name(p, "Windows-1252"); return 0;
    }
    if (!strcmp(l, "ebcdic")) { p->kind = RV_ENC_EBCDIC; p->table = rv_cp037; set_name(p, "EBCDIC CCSID 37"); return 0; }
    return -2;
}

int rv_analyze(rv_src *src, const char *forced, rv_plan *plan, int *err)
{
    static const unsigned char bom8[3] = {0xEF, 0xBB, 0xBF};
    unsigned char *buf;
    size_t carry = 0, total = 0, i;
    long multibyte = 0, r;
    int first = 1, eof = 0, k;

    memset(plan, 0, sizeof *plan);
    if (forced && forced[0] && !rv_ieq(forced, strlen(forced), "auto"))
        return parse_forced(forced, plan);

    plan->kind = RV_ENC_UTF8;
    set_name(plan, "UTF-8");
    buf = (unsigned char *)rv_malloc(RV_DEC_IN + 8);
    while (!eof) {
        r = read_full(src, buf + carry, RV_DEC_IN, err);
        if (r < 0) {
            free(buf);
            return -1;
        }
        eof = (size_t)r < RV_DEC_IN;
        total += (size_t)r;
        if (first) {
            size_t n = (size_t)r, h = n < HEAD ? n : HEAD;
            first = 0;
            if (n >= 2 && buf[0] == 0xFF && buf[1] == 0xFE) {
                plan->kind = RV_ENC_UTF16LE;
                set_name(plan, "UTF-16LE (byte-order mark)");
                break;
            }
            if (n >= 2 && buf[0] == 0xFE && buf[1] == 0xFF) {
                plan->kind = RV_ENC_UTF16BE;
                set_name(plan, "UTF-16BE (byte-order mark)");
                break;
            }
            if (!(n >= 3 && !memcmp(buf, bom8, 3))) {
                k = utf16_guess(buf, h);
                if (k >= 0) {
                    plan->kind = k;
                    set_name(plan, k == RV_ENC_UTF16LE ? "UTF-16LE (no byte-order mark)"
                                                       : "UTF-16BE (no byte-order mark)");
                    break;
                }
                if (!head_is_utf8(buf, h) && looks_ebcdic(buf, h)) {
                    plan->kind = RV_ENC_EBCDIC;
                    plan->table = rv_cp037;
                    set_name(plan, "EBCDIC, read as CCSID 37");
                    break;
                }
            }
        }
        /* Validate UTF-8 over buf[0 .. carry + r). */
        {
            size_t n = carry + (size_t)r;
            i = 0;
            while (i < n) {
                if (buf[i] < 0x80) {
                    /* ASCII: skip a word at a time while no byte has the
                     * high bit set */
                    unsigned long w;
                    i++;
                    while (i + sizeof w <= n) {
                        memcpy(&w, buf + i, sizeof w);
                        if (w & HIGH_BITS)
                            break;
                        i += sizeof w;
                    }
                    continue;
                }
                k = rv_utf8_valid_len(buf + i, n - i);
                if (k > 0) {
                    multibyte++;
                    i += (size_t)k;
                } else if (k == 0 && !eof) {
                    break; /* incomplete: keep for the next chunk */
                } else {
                    plan->invalid_bytes++;
                    i++;
                }
            }
            carry = n - i;
            if (carry)
                memmove(buf, buf + i, carry);
        }
    }
    free(buf);
    if (plan->kind == RV_ENC_UTF8 && total && plan->invalid_bytes) {
        if (multibyte * 10 >= plan->invalid_bytes && multibyte >= 3) {
            plan->kind = RV_ENC_MIXED;
            set_name(plan, "UTF-8 with stray Windows-1252 bytes");
        } else {
            plan->kind = RV_ENC_CP1252;
            set_name(plan, "Windows-1252 (not valid UTF-8)");
        }
    }
    return 0;
}

void rv_dec_init(rv_dec *d, rv_src *src, const rv_plan *plan)
{
    d->src = src;
    d->plan = *plan;
    d->pos = d->len = 0;
    d->eof = 0;
    d->started = 0;
    d->replaced = 0;
}

/* Make at least `need` bytes available if the input has them. */
static int fill(rv_dec *d, size_t need, int *err)
{
    long r;
    if (d->len - d->pos >= need || d->eof)
        return 0;
    if (d->pos) {
        memmove(d->in, d->in + d->pos, d->len - d->pos);
        d->len -= d->pos;
        d->pos = 0;
    }
    while (d->len < need && !d->eof) {
        r = d->src->read(d->src->ctx, d->in + d->len, RV_DEC_IN - d->len, err);
        if (r < 0)
            return -1;
        if (r == 0)
            d->eof = 1;
        d->len += (size_t)r;
    }
    return 0;
}

static size_t put_cp(unsigned char *o, unsigned long cp)
{
    if (cp >= 0xD800 && cp <= 0xDFFF)
        cp = 0xFFFD;
    if (cp < 0x80) {
        o[0] = (unsigned char)cp;
        return 1;
    }
    if (cp < 0x800) {
        o[0] = (unsigned char)(0xC0 | (cp >> 6));
        o[1] = (unsigned char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        o[0] = (unsigned char)(0xE0 | (cp >> 12));
        o[1] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
        o[2] = (unsigned char)(0x80 | (cp & 0x3F));
        return 3;
    }
    o[0] = (unsigned char)(0xF0 | (cp >> 18));
    o[1] = (unsigned char)(0x80 | ((cp >> 12) & 0x3F));
    o[2] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
    o[3] = (unsigned char)(0x80 | (cp & 0x3F));
    return 4;
}

long rv_dec_read(rv_dec *d, unsigned char *dst, size_t cap, int *err)
{
    size_t out = 0, avail;
    unsigned char *s;
    unsigned long cp, lo;
    int k;

    if (fill(d, 4, err) < 0)
        return -1;
    if (!d->started) {
        d->started = 1;
        s = d->in + d->pos;
        avail = d->len - d->pos;
        if (d->plan.kind == RV_ENC_UTF16LE && avail >= 2 && s[0] == 0xFF && s[1] == 0xFE)
            d->pos += 2;
        else if (d->plan.kind == RV_ENC_UTF16BE && avail >= 2 && s[0] == 0xFE && s[1] == 0xFF)
            d->pos += 2;
        else if ((d->plan.kind == RV_ENC_UTF8 || d->plan.kind == RV_ENC_MIXED) && avail >= 3 &&
                 s[0] == 0xEF && s[1] == 0xBB && s[2] == 0xBF)
            d->pos += 3;
    }
    while (out + 4 <= cap) {
        if (d->len - d->pos < 4 && !d->eof) {
            if (out)
                break; /* return what we have; refill next call */
            if (fill(d, 4, err) < 0)
                return -1;
        }
        avail = d->len - d->pos;
        if (!avail)
            break;
        s = d->in + d->pos;
        switch (d->plan.kind) {
        case RV_ENC_UTF8: {
            /* Already validated: copy straight through. */
            size_t n = cap - out;
            if (n > avail)
                n = avail;
            memcpy(dst + out, s, n);
            out += n;
            d->pos += n;
            break;
        }
        case RV_ENC_MIXED:
            k = rv_utf8_valid_len(s, avail);
            if (k > 0) {
                memcpy(dst + out, s, (size_t)k);
                out += (size_t)k;
                d->pos += (size_t)k;
            } else {
                out += put_cp(dst + out, rv_cp1252[s[0]]);
                d->pos++;
            }
            break;
        case RV_ENC_CP1252:
        case RV_ENC_EBCDIC: {
            /* One byte per character: decode a run here, on the same
             * conditions as the loop above, so the output is cut into the
             * same pieces as one character per pass would give. */
            const unsigned short *t = d->plan.kind == RV_ENC_CP1252 ? rv_cp1252 : d->plan.table;
            int ebcdic = d->plan.kind == RV_ENC_EBCDIC;
            do {
                cp = t[d->in[d->pos++]];
                if (ebcdic && cp == 0x85)
                    cp = 0x0A; /* EBCDIC NL (0x15) is a line end */
                if (cp < 0x80)
                    dst[out++] = (unsigned char)cp;
                else
                    out += put_cp(dst + out, cp);
            } while (out + 4 <= cap && d->pos < d->len && (d->len - d->pos >= 4 || d->eof));
            break;
        }
        default: /* UTF-16 */
            if (avail < 2) {
                d->pos += avail;
                out += put_cp(dst + out, 0xFFFD);
                d->replaced++;
                break;
            }
            cp = d->plan.kind == RV_ENC_UTF16LE ? (unsigned long)(s[0] | (s[1] << 8))
                                                : (unsigned long)((s[0] << 8) | s[1]);
            d->pos += 2;
            if (cp >= 0xD800 && cp <= 0xDBFF) {
                if (avail >= 4) {
                    lo = d->plan.kind == RV_ENC_UTF16LE ? (unsigned long)(s[2] | (s[3] << 8))
                                                        : (unsigned long)((s[2] << 8) | s[3]);
                    if (lo >= 0xDC00 && lo <= 0xDFFF) {
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        d->pos += 2;
                    } else {
                        cp = 0xFFFD;
                        d->replaced++;
                    }
                } else {
                    cp = 0xFFFD;
                    d->replaced++;
                }
            } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                cp = 0xFFFD;
                d->replaced++;
            }
            out += put_cp(dst + out, cp);
            break;
        }
    }
    return (long)out;
}

/* ---- whole-buffer decoding (config file) ---- */

typedef struct {
    const unsigned char *p;
    size_t n, pos;
} mem_src;

static long mem_read(void *ctx, unsigned char *buf, size_t n, int *err)
{
    mem_src *m = (mem_src *)ctx;
    size_t k = m->n - m->pos;
    (void)err;
    if (k > n)
        k = n;
    memcpy(buf, m->p + m->pos, k);
    m->pos += k;
    return (long)k;
}

int rv_decode_buffer(const char *data, size_t len, char **out, size_t *outlen)
{
    mem_src m;
    rv_src src;
    rv_plan plan;
    rv_dec *d;
    rv_buf b;
    unsigned char tmp[4096];
    long r;
    int err = 0;

    m.p = (const unsigned char *)data;
    m.n = len;
    m.pos = 0;
    src.read = mem_read;
    src.rewind = NULL;
    src.ctx = &m;
    if (rv_analyze(&src, NULL, &plan, &err) != 0)
        return -1;
    m.pos = 0;
    d = (rv_dec *)rv_malloc(sizeof *d);
    rv_dec_init(d, &src, &plan);
    rv_buf_init(&b);
    while ((r = rv_dec_read(d, tmp, sizeof tmp, &err)) > 0)
        rv_buf_put(&b, (const char *)tmp, (size_t)r);
    free(d);
    rv_buf_cstr(&b);
    *out = b.p;
    *outlen = b.len;
    return 0;
}
