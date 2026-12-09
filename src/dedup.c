/*
 * Duplicate-row detection. Data module.
 *
 * Each row (or its key columns) is reduced to a 128-bit fingerprint, two
 * independent 64-bit hashes, kept in an open-addressing hash table with the
 * row number where it was first seen. 24 bytes per distinct row; with 128
 * bits the chance of two different rows colliding is negligible (about
 * 1 in 10^20 for a million rows), so rows are not stored or compared byte
 * by byte.
 */
#include <stdlib.h>
#include <string.h>
#include "rv.h"
#ifdef __ILEC400__
#pragma convert(819)
#endif

typedef struct {
    rv_u64 h1, h2;
    long row; /* 0 = empty slot */
} slot;

struct rv_dedup {
    slot *t;
    size_t cap, n;
};

rv_dedup *rv_dedup_new(void)
{
    rv_dedup *d = (rv_dedup *)rv_calloc(1, sizeof *d);
    d->cap = 1024;
    d->t = (slot *)rv_calloc(d->cap, sizeof *d->t);
    return d;
}

void rv_dedup_free(rv_dedup *d)
{
    if (d) {
        free(d->t);
        free(d);
    }
}

static rv_u64 mix(rv_u64 h)
{
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdULL;
    h ^= h >> 33;
    h *= 0xc4ceb9fe1a85ec53ULL;
    h ^= h >> 33;
    return h;
}

static void hash_bytes(rv_u64 *h1, rv_u64 *h2, const unsigned char *p, size_t n)
{
    size_t i;
    rv_u64 a = *h1, b = *h2;
    for (i = 0; i < n; i++) {
        a = (a ^ p[i]) * 0x100000001b3ULL;                      /* FNV-1a */
        b = (b + p[i] + 1) * 0x9e3779b97f4a7c15ULL;              /* multiplicative */
        b ^= b >> 29;
    }
    *h1 = a;
    *h2 = b;
}

static void hash_field(rv_u64 *h1, rv_u64 *h2, const char *p, size_t n)
{
    unsigned char len[4];
    /* length prefix so ("ab","c") and ("a","bc") differ */
    len[0] = (unsigned char)(n >> 24);
    len[1] = (unsigned char)(n >> 16);
    len[2] = (unsigned char)(n >> 8);
    len[3] = (unsigned char)n;
    hash_bytes(h1, h2, len, 4);
    hash_bytes(h1, h2, (const unsigned char *)p, n);
}

static void grow(rv_dedup *d)
{
    slot *old = d->t;
    size_t oldcap = d->cap, i, j;
    d->cap *= 2;
    d->t = (slot *)rv_calloc(d->cap, sizeof *d->t);
    for (i = 0; i < oldcap; i++) {
        if (!old[i].row)
            continue;
        j = (size_t)(old[i].h1 & (d->cap - 1));
        while (d->t[j].row)
            j = (j + 1) & (d->cap - 1);
        d->t[j] = old[i];
    }
    free(old);
}

long rv_dedup_check(rv_dedup *d, const rv_record *r, const int *cols, size_t ncols, long row)
{
    rv_u64 h1 = 0xcbf29ce484222325ULL, h2 = 0x84222325cbf29ce4ULL;
    size_t i, j, f;
    if (cols) {
        for (i = 0; i < ncols; i++) {
            f = (size_t)cols[i];
            if (f < r->n)
                hash_field(&h1, &h2, r->text.p + r->off[f], r->flen[f]);
            else
                hash_field(&h1, &h2, "", 0);
        }
    } else {
        for (i = 0; i < r->n; i++)
            hash_field(&h1, &h2, r->text.p + r->off[i], r->flen[i]);
    }
    h1 = mix(h1);
    h2 = mix(h2);
    if ((d->n + 1) * 10 > d->cap * 7)
        grow(d);
    j = (size_t)(h1 & (d->cap - 1));
    while (d->t[j].row) {
        if (d->t[j].h1 == h1 && d->t[j].h2 == h2)
            return d->t[j].row;
        j = (j + 1) & (d->cap - 1);
    }
    d->t[j].h1 = h1;
    d->t[j].h2 = h2;
    d->t[j].row = row > 0 ? row : 1;
    d->n++;
    return 0;
}
