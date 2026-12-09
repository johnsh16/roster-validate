/*
 * Runs the CLOB entry point (src/ile_clob.sqlc, translated by
 * tests/sqlc_mock.py) against in-memory LOBs, as Db2 would call it.
 *
 *   clob-driver CONFIG OUTPUT INPUT ERRORS
 *
 * INPUT is loaded into a LOB and passed by locator; the error LOB that comes
 * back is written to ERRORS. Prints the OUT parameters, one per line:
 * return code, message, rows read, written, dropped, duplicates, errors.
 *
 * Failure injection (environment):
 *   MOCK_FAIL_LENGTH=1   LENGTH() fails
 *   MOCK_FAIL_SUBSTR=N   the Nth SUBSTR fails
 *   MOCK_FAIL_CONCAT=N   the Nth CONCAT fails
 *   MOCK_STATS=1         print SUBSTR and CONCAT counts to stderr
 *
 *   MOCK_CCSID=1252      the input LOB is Windows-1252: SUBSTR converts each
 *                        piece to UTF-8, as Db2 does for a host variable
 *                        declared CCSID 1208 (positions count source bytes)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

long SQLCODE;

#define MAX_LOBS 4096
static struct { char *p; unsigned long n; int live; } lobs[MAX_LOBS];
static unsigned long nlobs = 1;  /* locator 0 is never valid */
static long n_substr, n_concat, fail_substr, fail_concat, fail_length;
static long next_pos = 1;
static long ccsid;

/* Windows-1252 0x80-0x9F; the rest is Latin-1. 0 = undefined (U+FFFD). */
static const unsigned short cp1252_hi[32] = {
    0x20AC, 0, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0, 0x017D, 0,
    0, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0, 0x017E, 0x0178
};

static unsigned long to_utf8(const unsigned char *p, unsigned long n, char *out, unsigned long cap)
{
    unsigned long i, k = 0;
    unsigned c;
    for (i = 0; i < n; i++) {
        c = p[i];
        if (c >= 0x80 && c < 0xA0)
            c = cp1252_hi[c - 0x80] ? cp1252_hi[c - 0x80] : 0xFFFD;
        if (k + 3 > cap) {
            fprintf(stderr, "mock: converted piece does not fit the %lu-byte host variable\n", cap);
            exit(99);
        }
        if (c < 0x80) {
            out[k++] = (char)c;
        } else if (c < 0x800) {
            out[k++] = (char)(0xC0 | (c >> 6));
            out[k++] = (char)(0x80 | (c & 0x3F));
        } else {
            out[k++] = (char)(0xE0 | (c >> 12));
            out[k++] = (char)(0x80 | ((c >> 6) & 0x3F));
            out[k++] = (char)(0x80 | (c & 0x3F));
        }
    }
    return k;
}

static unsigned long new_lob(char *p, unsigned long n)
{
    if (nlobs == MAX_LOBS) {
        fprintf(stderr, "mock: too many LOBs\n");
        exit(99);
    }
    lobs[nlobs].p = p;
    lobs[nlobs].n = n;
    lobs[nlobs].live = 1;
    return nlobs++;
}

static void check(unsigned long loc)
{
    if (loc == 0 || loc >= nlobs || !lobs[loc].live) {
        fprintf(stderr, "mock: invalid locator %lu\n", loc);
        exit(99);
    }
}

long mock_length(unsigned long loc)
{
    check(loc);
    SQLCODE = fail_length ? -423 : 0;
    return (long)lobs[loc].n;
}

void mock_substr(unsigned long loc, long pos, long want, unsigned long *len, char *data,
                 unsigned long cap)
{
    check(loc);
    if (++n_substr == fail_substr) {
        SQLCODE = -423;
        return;
    }
    /* the program must read the LOB once from the start, in order, or
       start again from 1 after a rewind */
    if (pos != next_pos && pos != 1) {
        fprintf(stderr, "mock: SUBSTR at %ld, expected %ld\n", pos, next_pos);
        exit(99);
    }
    if (pos < 1 || want < 1 || want > 1048576L || (unsigned long)(pos - 1) + (unsigned long)want > lobs[loc].n) {
        fprintf(stderr, "mock: SUBSTR(%ld, %ld) outside 1..%lu\n", pos, want, lobs[loc].n);
        exit(99);
    }
    if (ccsid == 1252) {
        *len = to_utf8((const unsigned char *)lobs[loc].p + pos - 1, (unsigned long)want, data, cap);
    } else {
        if ((unsigned long)want > cap) {
            fprintf(stderr, "mock: piece does not fit the %lu-byte host variable\n", cap);
            exit(99);
        }
        memcpy(data, lobs[loc].p + pos - 1, (size_t)want);
        *len = (unsigned long)want;
    }
    next_pos = pos + want;
    SQLCODE = 0;
}

void mock_empty(unsigned long *loc)
{
    *loc = new_lob(NULL, 0);
    SQLCODE = 0;
}

void mock_concat(unsigned long *loc, const char *data, unsigned long n)
{
    char *p;
    check(*loc);
    if (++n_concat == fail_concat) {
        SQLCODE = -904;
        return;
    }
    p = malloc(lobs[*loc].n + n + 1);
    if (!p) {
        SQLCODE = -904;
        return;
    }
    if (lobs[*loc].n)
        memcpy(p, lobs[*loc].p, lobs[*loc].n);
    memcpy(p + lobs[*loc].n, data, n);
    *loc = new_lob(p, lobs[*loc].n + n);
    SQLCODE = 0;
}

int clob_main(int argc, char *argv[]);

static long env(const char *k)
{
    const char *v = getenv(k);
    return v ? atol(v) : 0;
}

int main(int argc, char **argv)
{
    FILE *f;
    char *buf;
    long n;
    unsigned long in_loc, err_loc = 0;
    int ints[6];
    char msg[1025];
    char *a[12];
    int i;

    if (argc != 5) {
        fprintf(stderr, "usage: clob-driver CONFIG OUTPUT INPUT ERRORS\n");
        return 2;
    }
    fail_substr = env("MOCK_FAIL_SUBSTR");
    fail_concat = env("MOCK_FAIL_CONCAT");
    fail_length = env("MOCK_FAIL_LENGTH");
    ccsid = env("MOCK_CCSID");

    f = fopen(argv[3], "rb");
    if (!f || fseek(f, 0, SEEK_END) != 0 || (n = ftell(f)) < 0) {
        perror(argv[3]);
        return 2;
    }
    rewind(f);
    buf = malloc((size_t)n + 1);
    if (!buf || fread(buf, 1, (size_t)n, f) != (size_t)n) {
        perror(argv[3]);
        return 2;
    }
    fclose(f);
    in_loc = new_lob(buf, (unsigned long)n);

    memset(ints, 0x55, sizeof ints);
    a[0] = "RSTVALCLOB";
    a[1] = (char *)&in_loc;
    a[2] = argv[1];
    a[3] = argv[2];
    a[4] = (char *)&err_loc;
    a[5] = (char *)&ints[0];
    a[6] = msg;
    for (i = 7; i <= 11; i++)
        a[i] = (char *)&ints[i - 6];
    if (clob_main(12, a) != 0)
        return 3;

    check(err_loc);
    f = fopen(argv[4], "wb");
    if (!f || (lobs[err_loc].n && fwrite(lobs[err_loc].p, 1, lobs[err_loc].n, f) != lobs[err_loc].n) || fclose(f) != 0) {
        perror(argv[4]);
        return 2;
    }
    printf("%d\n%s\n", ints[0], msg);
    for (i = 1; i <= 5; i++)
        printf("%d\n", ints[i]);
    if (env("MOCK_STATS"))
        fprintf(stderr, "substr %ld concat %ld\n", n_substr, n_concat);
    return 0;
}
