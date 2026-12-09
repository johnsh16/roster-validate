/*
 * Duplicate-row detection. Data module.
 *
 * Each row (or its key columns) is reduced to a 128-bit fingerprint, kept in
 * an open-addressing hash table with the row number where it was first seen:
 * 24 bytes per distinct row. The fingerprint is MurmurHash3 x64-128 (Austin
 * Appleby, public domain) of the fields, each preceded by its length so that
 * ("ab","c") and ("a","bc") differ. It passes the SMHasher quality tests, so
 * for a million distinct rows the chance that any two share a fingerprint is
 * about 1 in 10^26; rows are therefore not stored or compared byte by byte.
 *
 * Blocks are read in the machine's byte order, as the reference code does:
 * on little-endian machines the values are the reference values; on IBM i
 * (big-endian) the bytes within each 8-byte word are taken in the other
 * order, a fixed permutation of the input that does not change the hash's
 * quality. Fingerprints are never stored, so they need not agree across
 * machines.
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
    rv_buf key; /* the length-prefixed fields of the row being checked */
};

rv_dedup *rv_dedup_new(void)
{
    rv_dedup *d = (rv_dedup *)rv_calloc(1, sizeof *d);
    rv_buf_init(&d->key);
    d->cap = 1024;
    d->t = (slot *)rv_calloc(d->cap, sizeof *d->t);
    return d;
}

void rv_dedup_free(rv_dedup *d)
{
    if (d) {
        free(d->t);
        rv_buf_free(&d->key);
        free(d);
    }
}

/* ------------------------------------------------------------ MurmurHash3 x64-128 */

#define ROTL64(x, r) (((x) << (r)) | ((x) >> (64 - (r))))
#define M_C1 0x87c37b91114253d5ULL
#define M_C2 0x4cf5ad432745937fULL


static rv_u64 fmix64(rv_u64 k)
{
    k ^= k >> 33;
    k *= 0xff51afd7ed558ccdULL;
    k ^= k >> 33;
    k *= 0xc4ceb9fe1a85ec53ULL;
    k ^= k >> 33;
    return k;
}

static void murmur3_128(const unsigned char *p, size_t len, rv_u64 *out1, rv_u64 *out2)
{
    rv_u64 h1 = 0, h2 = 0, k1, k2;
    size_t i, nblocks = len / 16;
    const unsigned char *tail = p + nblocks * 16;

    for (i = 0; i < nblocks; i++) {
        memcpy(&k1, p + i * 16, 8); /* native byte order: see the top of the file */
        memcpy(&k2, p + i * 16 + 8, 8);
        k1 *= M_C1;
        k1 = ROTL64(k1, 31);
        k1 *= M_C2;
        h1 ^= k1;
        h1 = ROTL64(h1, 27);
        h1 += h2;
        h1 = h1 * 5 + 0x52dce729;
        k2 *= M_C2;
        k2 = ROTL64(k2, 33);
        k2 *= M_C1;
        h2 ^= k2;
        h2 = ROTL64(h2, 31);
        h2 += h1;
        h2 = h2 * 5 + 0x38495ab5;
    }
    k1 = k2 = 0;
    switch (len & 15) {
    case 15: k2 ^= (rv_u64)tail[14] << 48; /* fall through */
    case 14: k2 ^= (rv_u64)tail[13] << 40; /* fall through */
    case 13: k2 ^= (rv_u64)tail[12] << 32; /* fall through */
    case 12: k2 ^= (rv_u64)tail[11] << 24; /* fall through */
    case 11: k2 ^= (rv_u64)tail[10] << 16; /* fall through */
    case 10: k2 ^= (rv_u64)tail[9] << 8;   /* fall through */
    case 9:
        k2 ^= (rv_u64)tail[8];
        k2 *= M_C2;
        k2 = ROTL64(k2, 33);
        k2 *= M_C1;
        h2 ^= k2;
        /* fall through */
    case 8: k1 ^= (rv_u64)tail[7] << 56; /* fall through */
    case 7: k1 ^= (rv_u64)tail[6] << 48; /* fall through */
    case 6: k1 ^= (rv_u64)tail[5] << 40; /* fall through */
    case 5: k1 ^= (rv_u64)tail[4] << 32; /* fall through */
    case 4: k1 ^= (rv_u64)tail[3] << 24; /* fall through */
    case 3: k1 ^= (rv_u64)tail[2] << 16; /* fall through */
    case 2: k1 ^= (rv_u64)tail[1] << 8;  /* fall through */
    case 1:
        k1 ^= (rv_u64)tail[0];
        k1 *= M_C1;
        k1 = ROTL64(k1, 31);
        k1 *= M_C2;
        h1 ^= k1;
        break;
    default:
        break;
    }
    h1 ^= (rv_u64)len;
    h2 ^= (rv_u64)len;
    h1 += h2;
    h2 += h1;
    h1 = fmix64(h1);
    h2 = fmix64(h2);
    h1 += h2;
    h2 += h1;
    *out1 = h1;
    *out2 = h2;
}

/* ------------------------------------------------------------ table */

/* Append a field, preceded by its length, to the key. The caller has
 * reserved room for it. */
static void add_field(rv_buf *k, const char *p, size_t n)
{
    unsigned char *o = (unsigned char *)k->p + k->len;
    size_t i;
    o[0] = (unsigned char)(n >> 24);
    o[1] = (unsigned char)(n >> 16);
    o[2] = (unsigned char)(n >> 8);
    o[3] = (unsigned char)n;
    if (n <= 16) {
        for (i = 0; i < n; i++) /* most fields: cheaper than a memcpy call */
            o[4 + i] = (unsigned char)p[i];
    } else {
        memcpy(o + 4, p, n);
    }
    k->len += 4 + n;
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
    rv_u64 h1, h2;
    size_t i, j, f, need = 0;
    d->key.len = 0;
    /* reserve room for every field and its length first */
    if (cols) {
        for (i = 0; i < ncols; i++)
            need += 4 + ((size_t)cols[i] < r->n ? r->flen[cols[i]] : 0);
    } else {
        for (i = 0; i < r->n; i++)
            need += 4 + r->flen[i];
    }
    rv_buf_reserve(&d->key, need);
    if (cols) {
        for (i = 0; i < ncols; i++) {
            f = (size_t)cols[i];
            if (f < r->n)
                add_field(&d->key, r->text.p + r->off[f], r->flen[f]);
            else
                add_field(&d->key, "", 0);
        }
    } else {
        for (i = 0; i < r->n; i++)
            add_field(&d->key, r->text.p + r->off[i], r->flen[i]);
    }
    murmur3_128((const unsigned char *)(d->key.p ? d->key.p : ""), d->key.len, &h1, &h2);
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
