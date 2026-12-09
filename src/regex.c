/*
 * A small regular-expression engine with JavaScript syntax and semantics
 * (RegExp.prototype.test: the pattern may match anywhere in the field unless
 * it is anchored with ^ and $). Data module.
 *
 * Why not regcomp()? POSIX regex has no \d, \w, \s, lazy quantifiers or
 * lookahead, which config patterns written for JavaScript use, and on IBM i
 * the ILE C regcomp interprets patterns in the job's EBCDIC CCSID while the
 * data here is UTF-8. This engine behaves the same on every platform.
 *
 * Supported: literals (UTF-8), .  [...] [^...] with ranges, \d \D \w \W \s \S
 * \b \B \t \n \r \f \v \0 \xHH \uHHHH \u{H...} \cX, identity escapes,
 * ^ $ | ( ) (?: ) (?<name> ) (?= ) (?! ), * + ? {n} {n,} {n,m} and their lazy
 * forms (*? etc.), flags i (ASCII case folding), m, s; a leading (?i).
 * Not supported (compile error): backreferences, lookbehind.
 *
 * Matching is backtracking with memoisation of (instruction, position)
 * states, so it runs in time proportional to pattern size x field length and
 * cannot blow up exponentially. Lookaheads are evaluated separately and
 * cached per position.
 *
 * Known difference from JavaScript, for match POSITIONS only: in JavaScript an
 * optional iteration (X?, X{n,m} beyond n) that matches the empty string is
 * rejected and X's next alternative is tried, e.g. /(?:(?=a)|ab)?/ on "ab"
 * matches "ab" in JavaScript and "" here. Whether a pattern matches at all is
 * the same either way (skipping the iteration reaches the same state), and
 * validation only asks that; only the "replace" transform sees positions.
 */
#include <stdlib.h>
#include <string.h>
#include "rv.h"
#ifdef __ILEC400__
#pragma convert(819)
#endif

#define MAX_PROG 50000
#define MAX_REPEAT 1000
#define MAX_STEPS 20000000UL
#define MAX_MEMO_BYTES (16UL * 1024 * 1024)

enum { N_EMPTY, N_LIT, N_ANY, N_CLASS, N_CAT, N_ALT, N_REP, N_BOL, N_EOL, N_WB, N_NWB, N_LOOK };
enum { I_CHAR, I_CHARI, I_ANY, I_CLASS, I_SPLIT, I_JMP, I_BOL, I_EOL, I_WB, I_NWB, I_LOOK, I_MATCH };

typedef struct node {
    int type;
    unsigned long cp;
    int cls;
    struct node *a, *b;
    int min, max, greedy, neg;
} node;

typedef struct {
    unsigned long *lo, *hi;
    size_t n, cap;
    int neg;
    unsigned char ascii[16]; /* membership of code points 0-127, filled after parsing */
} cclass;

typedef struct {
    int op;
    unsigned long arg; /* code point, class index, neg flag, look index */
    int x, y;
} inst;

typedef struct {
    int pc;
    size_t pos;
} frame;

/* Working memory reused by every search with this regex, so that a search
 * does not allocate. Grown as needed; freed with the regex. A compiled regex
 * belongs to one run (one config), so it is never used by two threads. */
typedef struct {
    unsigned char *memo;
    size_t memocap;
    frame *stack;
    size_t stackcap;
    signed char *lookcache;
    size_t lookcap;
} workspace;

struct rv_re {
    inst *prog;
    int plen, pcap;
    cclass *cls;
    int ncls, clscap;
    int nlooks;
    int flags;
    int anchored;
    workspace *ws;
};

typedef struct {
    const unsigned char *p, *end;
    int flags;
    char *err;
    size_t errsz;
    int failed;
    rv_re *re;
    node **nodes;
    size_t nn, ncap;
    int depth;
} parser;

static void perr(parser *ps, const char *msg)
{
    size_t n;
    if (ps->failed)
        return;
    ps->failed = 1;
    n = strlen(msg);
    if (n >= ps->errsz)
        n = ps->errsz - 1;
    memcpy(ps->err, msg, n);
    ps->err[n] = 0;
}

static node *mk(parser *ps, int type)
{
    node *n = (node *)rv_calloc(1, sizeof *n);
    if (ps->nn == ps->ncap) {
        ps->ncap = ps->ncap ? ps->ncap * 2 : 64;
        ps->nodes = (node **)rv_realloc(ps->nodes, ps->ncap * sizeof *ps->nodes);
    }
    ps->nodes[ps->nn++] = n;
    n->type = type;
    return n;
}

/* ------------------------------------------------------------ classes */

static int new_class(rv_re *re)
{
    cclass *c;
    if (re->ncls == re->clscap) {
        re->clscap = re->clscap ? re->clscap * 2 : 8;
        re->cls = (cclass *)rv_realloc(re->cls, (size_t)re->clscap * sizeof *re->cls);
    }
    c = &re->cls[re->ncls];
    c->lo = c->hi = NULL;
    c->n = c->cap = 0;
    c->neg = 0;
    memset(c->ascii, 0, sizeof c->ascii);
    return re->ncls++;
}

static void add_range(cclass *c, unsigned long lo, unsigned long hi)
{
    if (c->n == c->cap) {
        c->cap = c->cap ? c->cap * 2 : 8;
        c->lo = (unsigned long *)rv_realloc(c->lo, c->cap * sizeof *c->lo);
        c->hi = (unsigned long *)rv_realloc(c->hi, c->cap * sizeof *c->hi);
    }
    c->lo[c->n] = lo;
    c->hi[c->n] = hi;
    c->n++;
}

static void add_icase(cclass *c, unsigned long lo, unsigned long hi)
{
    unsigned long a, b;
    add_range(c, lo, hi);
    /* lower-case letters within [lo,hi] -> upper, and vice versa */
    a = lo > 0x61 ? lo : 0x61;
    b = hi < 0x7A ? hi : 0x7A;
    if (a <= b)
        add_range(c, a - 0x20, b - 0x20);
    a = lo > 0x41 ? lo : 0x41;
    b = hi < 0x5A ? hi : 0x5A;
    if (a <= b)
        add_range(c, a + 0x20, b + 0x20);
}

static void add_shorthand(cclass *c, int which)
{
    switch (which) {
    case 'd':
        add_range(c, 0x30, 0x39);
        break;
    case 'w':
        add_range(c, 0x30, 0x39);
        add_range(c, 0x41, 0x5A);
        add_range(c, 0x5F, 0x5F);
        add_range(c, 0x61, 0x7A);
        break;
    case 's':
        add_range(c, 0x09, 0x0D);
        add_range(c, 0x20, 0x20);
        add_range(c, 0xA0, 0xA0);
        add_range(c, 0x1680, 0x1680);
        add_range(c, 0x2000, 0x200A);
        add_range(c, 0x2028, 0x2029);
        add_range(c, 0x202F, 0x202F);
        add_range(c, 0x205F, 0x205F);
        add_range(c, 0x3000, 0x3000);
        add_range(c, 0xFEFF, 0xFEFF);
        break;
    }
}

/* Complement of a shorthand, as ranges (for \D \W \S inside [...]). */
static void add_shorthand_neg(cclass *c, int which)
{
    cclass tmp;
    size_t i, j;
    unsigned long next = 0;
    memset(&tmp, 0, sizeof tmp);
    add_shorthand(&tmp, which);
    /* ranges in add_shorthand are sorted and disjoint */
    for (i = 0; i < tmp.n; i++) {
        if (tmp.lo[i] > next)
            add_range(c, next, tmp.lo[i] - 1);
        next = tmp.hi[i] + 1;
    }
    add_range(c, next, 0x10FFFF);
    j = 0;
    (void)j;
    free(tmp.lo);
    free(tmp.hi);
}

static int class_has(const cclass *c, unsigned long cp)
{
    size_t i;
    for (i = 0; i < c->n; i++)
        if (cp >= c->lo[i] && cp <= c->hi[i])
            return !c->neg;
    return c->neg;
}

/* ------------------------------------------------------------ parsing */

static int hexval(int c)
{
    if (RV_ISDIGIT(c))
        return c - 0x30;
    if (c >= 0x61 && c <= 0x66)
        return c - 0x61 + 10;
    if (c >= 0x41 && c <= 0x46)
        return c - 0x41 + 10;
    return -1;
}

static unsigned long next_cp(parser *ps)
{
    unsigned long cp;
    size_t k = rv_utf8_decode(ps->p, (size_t)(ps->end - ps->p), &cp);
    ps->p += k;
    return cp;
}

/* Parse an escape after the backslash. Returns 1 and *cp for a character,
 * or 0 with *shorthand set to d/D/w/W/s/S/b/B, or -1 on error. */
static int parse_escape(parser *ps, int in_class, unsigned long *cp, int *shorthand)
{
    int c, h, i;
    unsigned long v;
    *shorthand = 0;
    if (ps->p >= ps->end) {
        perr(ps, "pattern ends with a backslash");
        return -1;
    }
    c = *ps->p;
    switch (c) {
    case 'd': case 'D': case 'w': case 'W': case 's': case 'S':
        ps->p++;
        *shorthand = c;
        return 0;
    case 'b':
        ps->p++;
        if (in_class) {
            *cp = 0x08;
            return 1;
        }
        *shorthand = 'b';
        return 0;
    case 'B':
        ps->p++;
        if (in_class) {
            *cp = 'B';
            return 1;
        }
        *shorthand = 'B';
        return 0;
    case 't': ps->p++; *cp = 0x09; return 1;
    case 'n': ps->p++; *cp = 0x0A; return 1;
    case 'v': ps->p++; *cp = 0x0B; return 1;
    case 'f': ps->p++; *cp = 0x0C; return 1;
    case 'r': ps->p++; *cp = 0x0D; return 1;
    case '0':
        ps->p++;
        *cp = 0;
        return 1;
    case 'c':
        if (ps->p + 1 < ps->end && RV_ISALPHA(ps->p[1])) {
            *cp = (unsigned long)(ps->p[1] % 32);
            ps->p += 2;
            return 1;
        }
        ps->p++;
        *cp = 'c';
        return 1;
    case 'x':
        if (ps->p + 2 < ps->end + 0 && hexval(ps->p[1]) >= 0 && hexval(ps->p[2]) >= 0) {
            *cp = (unsigned long)(hexval(ps->p[1]) * 16 + hexval(ps->p[2]));
            ps->p += 3;
            return 1;
        }
        ps->p++;
        *cp = 'x';
        return 1;
    case 'u':
        if (ps->p + 1 < ps->end && ps->p[1] == '{') {
            const unsigned char *q = ps->p + 2;
            v = 0;
            i = 0;
            while (q < ps->end && (h = hexval(*q)) >= 0 && i < 7) {
                v = v * 16 + (unsigned long)h;
                q++;
                i++;
            }
            if (i > 0 && q < ps->end && *q == '}' && v <= 0x10FFFF) {
                *cp = v;
                ps->p = q + 1;
                return 1;
            }
        }
        if (ps->p + 4 < ps->end + 0 || ps->p + 4 == ps->end - 0) {
            v = 0;
            for (i = 1; i <= 4 && ps->p + i < ps->end; i++) {
                h = hexval(ps->p[i]);
                if (h < 0)
                    break;
                v = v * 16 + (unsigned long)h;
            }
            if (i == 5) {
                ps->p += 5;
                *cp = v;
                return 1;
            }
        }
        ps->p++;
        *cp = 'u';
        return 1;
    default:
        if (c >= '1' && c <= '9') {
            perr(ps, "backreferences (\\1 etc.) are not supported");
            return -1;
        }
        if (c == 'k' && !in_class && ps->p + 1 < ps->end && ps->p[1] == '<') {
            perr(ps, "named backreferences (\\k<name>) are not supported");
            return -1;
        }
        *cp = next_cp(ps);
        return 1;
    }
}

static node *parse_alt(parser *ps);

static node *parse_class(parser *ps)
{
    int idx = new_class(ps->re);
    cclass *c;
    unsigned long lo, hi;
    int sh, r, neg = 0, first = 1;

    if (ps->p < ps->end && *ps->p == '^') {
        neg = 1;
        ps->p++;
    }
    for (;;) {
        c = &ps->re->cls[idx];
        if (ps->p >= ps->end) {
            perr(ps, "missing ] at the end of a [...] class");
            return NULL;
        }
        if (*ps->p == ']') {
            ps->p++;
            break;
        }
        (void)first;
        first = 0;
        if (*ps->p == '\\') {
            ps->p++;
            r = parse_escape(ps, 1, &lo, &sh);
            if (r < 0)
                return NULL;
            if (r == 0) {
                if (sh == 'd' || sh == 'w' || sh == 's')
                    add_shorthand(c, sh);
                else
                    add_shorthand_neg(c, sh + 0x20);
                continue;
            }
        } else {
            lo = next_cp(ps);
        }
        hi = lo;
        if (ps->p + 1 < ps->end && *ps->p == '-' && ps->p[1] != ']') {
            ps->p++;
            if (*ps->p == '\\') {
                ps->p++;
                r = parse_escape(ps, 1, &hi, &sh);
                if (r < 0)
                    return NULL;
                if (r == 0) {
                    /* [a-\d]: the dash is literal */
                    add_range(c, lo, lo);
                    add_range(c, '-', '-');
                    if (sh == 'd' || sh == 'w' || sh == 's')
                        add_shorthand(c, sh);
                    else
                        add_shorthand_neg(c, sh + 0x20);
                    continue;
                }
            } else {
                hi = next_cp(ps);
            }
            if (hi < lo) {
                perr(ps, "range out of order in [...] class");
                return NULL;
            }
        }
        if (ps->flags & RV_RE_ICASE)
            add_icase(c, lo, hi);
        else
            add_range(c, lo, hi);
    }
    ps->re->cls[idx].neg = neg;
    {
        node *n = mk(ps, N_CLASS);
        n->cls = idx;
        return n;
    }
}

static node *shorthand_node(parser *ps, int sh)
{
    node *n;
    int idx;
    if (sh == 'b')
        return mk(ps, N_WB);
    if (sh == 'B')
        return mk(ps, N_NWB);
    idx = new_class(ps->re);
    if (sh == 'd' || sh == 'w' || sh == 's') {
        add_shorthand(&ps->re->cls[idx], sh);
    } else {
        add_shorthand(&ps->re->cls[idx], sh + 0x20);
        ps->re->cls[idx].neg = 1;
    }
    n = mk(ps, N_CLASS);
    n->cls = idx;
    return n;
}

static node *parse_atom(parser *ps)
{
    int c = *ps->p, sh, r;
    unsigned long cp;
    node *n;

    switch (c) {
    case '(':
        ps->p++;
        if (++ps->depth > 200) {
            perr(ps, "groups nested too deeply");
            return NULL;
        }
        if (ps->p < ps->end && *ps->p == '?') {
            if (ps->p + 1 < ps->end && ps->p[1] == ':') {
                ps->p += 2;
                n = parse_alt(ps);
            } else if (ps->p + 1 < ps->end && (ps->p[1] == '=' || ps->p[1] == '!')) {
                int neg = ps->p[1] == '!';
                ps->p += 2;
                n = mk(ps, N_LOOK);
                n->neg = neg;
                n->a = parse_alt(ps);
                ps->re->nlooks++;
            } else if (ps->p + 2 < ps->end && ps->p[1] == '<' && (ps->p[2] == '=' || ps->p[2] == '!')) {
                perr(ps, "lookbehind (?<= or (?<! is not supported");
                return NULL;
            } else if (ps->p + 1 < ps->end && ps->p[1] == '<') {
                ps->p += 2;
                while (ps->p < ps->end && *ps->p != '>')
                    ps->p++;
                if (ps->p >= ps->end) {
                    perr(ps, "unterminated group name (?<name>");
                    return NULL;
                }
                ps->p++;
                n = parse_alt(ps);
            } else {
                perr(ps, "unsupported group syntax after (?");
                return NULL;
            }
        } else {
            n = parse_alt(ps);
        }
        if (ps->failed)
            return NULL;
        if (ps->p >= ps->end || *ps->p != ')') {
            perr(ps, "missing )");
            return NULL;
        }
        ps->p++;
        ps->depth--;
        return n;
    case '[':
        ps->p++;
        return parse_class(ps);
    case '.':
        ps->p++;
        return mk(ps, N_ANY);
    case '^':
        ps->p++;
        return mk(ps, N_BOL);
    case '$':
        ps->p++;
        return mk(ps, N_EOL);
    case '\\':
        ps->p++;
        r = parse_escape(ps, 0, &cp, &sh);
        if (r < 0)
            return NULL;
        if (r == 0)
            return shorthand_node(ps, sh);
        n = mk(ps, N_LIT);
        n->cp = cp;
        return n;
    case '*': case '+': case '?':
        perr(ps, "nothing to repeat before *, + or ?");
        return NULL;
    case ')':
        perr(ps, "unmatched )");
        return NULL;
    default:
        n = mk(ps, N_LIT);
        n->cp = next_cp(ps);
        return n;
    }
}

/* Parse {n}, {n,}, {n,m} at ps->p. Returns 1 with min/max (-1 = no limit),
 * 0 if this { is not a quantifier (then it is a literal). */
static int parse_braces(parser *ps, int *min, int *max)
{
    const unsigned char *q = ps->p + 1;
    long a = 0, b = -1;
    int digits = 0;
    while (q < ps->end && RV_ISDIGIT(*q)) {
        if (a < 100000)
            a = a * 10 + (*q - 0x30);
        q++;
        digits++;
    }
    if (!digits)
        return 0;
    if (q < ps->end && *q == '}') {
        b = a;
    } else if (q < ps->end && *q == ',') {
        q++;
        if (q < ps->end && RV_ISDIGIT(*q)) {
            b = 0;
            while (q < ps->end && RV_ISDIGIT(*q)) {
                if (b < 100000)
                    b = b * 10 + (*q - 0x30);
                q++;
            }
        }
        if (q >= ps->end || *q != '}')
            return 0;
    } else {
        return 0;
    }
    ps->p = q + 1;
    *min = (int)a;
    *max = (int)b;
    return 1;
}

static node *parse_repeat(parser *ps)
{
    node *atom = parse_atom(ps), *r;
    int min, max;
    if (!atom)
        return NULL;
    while (ps->p < ps->end) {
        int c = *ps->p;
        if (c == '*') {
            min = 0; max = -1; ps->p++;
        } else if (c == '+') {
            min = 1; max = -1; ps->p++;
        } else if (c == '?') {
            min = 0; max = 1; ps->p++;
        } else if (c == '{' && parse_braces(ps, &min, &max)) {
            if (max >= 0 && max < min) {
                perr(ps, "numbers out of order in {n,m}");
                return NULL;
            }
            if (min > MAX_REPEAT || max > MAX_REPEAT) {
                perr(ps, "repeat count above 1000");
                return NULL;
            }
        } else {
            break;
        }
        r = mk(ps, N_REP);
        r->a = atom;
        r->min = min;
        r->max = max;
        r->greedy = 1;
        if (ps->p < ps->end && *ps->p == '?') {
            r->greedy = 0;
            ps->p++;
        }
        atom = r;
    }
    return atom;
}

static node *parse_cat(parser *ps)
{
    node *left = NULL, *right, *c;
    while (ps->p < ps->end && *ps->p != '|' && *ps->p != ')') {
        right = parse_repeat(ps);
        if (!right)
            return NULL;
        if (!left) {
            left = right;
        } else {
            c = mk(ps, N_CAT);
            c->a = left;
            c->b = right;
            left = c;
        }
    }
    return left ? left : mk(ps, N_EMPTY);
}

static node *parse_alt(parser *ps)
{
    node *left = parse_cat(ps), *right, *a;
    if (!left)
        return NULL;
    while (ps->p < ps->end && *ps->p == '|') {
        ps->p++;
        right = parse_cat(ps);
        if (!right)
            return NULL;
        a = mk(ps, N_ALT);
        a->a = left;
        a->b = right;
        left = a;
    }
    return left;
}

/* ------------------------------------------------------------ code generation */

typedef struct {
    rv_re *re;
    node **looks; /* pending lookahead bodies */
    int *lookpc;  /* LOOK instruction index for each */
    int nlooks, lookcap;
    int failed;
} gen;

static int emit(gen *g, int op, unsigned long arg, int x, int y)
{
    rv_re *re = g->re;
    if (re->plen >= MAX_PROG) {
        g->failed = 1;
        return 0;
    }
    if (re->plen == re->pcap) {
        re->pcap = re->pcap ? re->pcap * 2 : 64;
        re->prog = (inst *)rv_realloc(re->prog, (size_t)re->pcap * sizeof *re->prog);
    }
    re->prog[re->plen].op = op;
    re->prog[re->plen].arg = arg;
    re->prog[re->plen].x = x;
    re->prog[re->plen].y = y;
    return re->plen++;
}

static void gen_node(gen *g, node *n)
{
    rv_re *re = g->re;
    int i, s, j, *ends;
    if (g->failed)
        return;
    switch (n->type) {
    case N_EMPTY:
        break;
    case N_LIT:
        if ((re->flags & RV_RE_ICASE) && n->cp < 0x80 && RV_ISALPHA((int)n->cp))
            emit(g, I_CHARI, (unsigned long)RV_TOLOWER((int)n->cp), 0, 0);
        else
            emit(g, I_CHAR, n->cp, 0, 0);
        break;
    case N_ANY:
        emit(g, I_ANY, 0, 0, 0);
        break;
    case N_CLASS:
        emit(g, I_CLASS, (unsigned long)n->cls, 0, 0);
        break;
    case N_BOL:
        emit(g, I_BOL, 0, 0, 0);
        break;
    case N_EOL:
        emit(g, I_EOL, 0, 0, 0);
        break;
    case N_WB:
        emit(g, I_WB, 0, 0, 0);
        break;
    case N_NWB:
        emit(g, I_NWB, 0, 0, 0);
        break;
    case N_CAT:
        gen_node(g, n->a);
        gen_node(g, n->b);
        break;
    case N_ALT:
        s = emit(g, I_SPLIT, 0, 0, 0);
        re->prog[s].x = re->plen;
        gen_node(g, n->a);
        j = emit(g, I_JMP, 0, 0, 0);
        if (g->failed)
            return;
        re->prog[s].y = re->plen;
        gen_node(g, n->b);
        if (g->failed)
            return;
        re->prog[j].x = re->plen;
        break;
    case N_LOOK:
        s = emit(g, I_LOOK, (unsigned long)n->neg, 0, 0);
        if (g->failed)
            return;
        if (g->nlooks == g->lookcap) {
            g->lookcap = g->lookcap ? g->lookcap * 2 : 4;
            g->looks = (node **)rv_realloc(g->looks, (size_t)g->lookcap * sizeof *g->looks);
            g->lookpc = (int *)rv_realloc(g->lookpc, (size_t)g->lookcap * sizeof *g->lookpc);
        }
        g->looks[g->nlooks] = n->a;
        g->lookpc[g->nlooks] = s;
        re->prog[s].y = g->nlooks; /* cache slot */
        g->nlooks++;
        break;
    case N_REP:
        for (i = 0; i < n->min; i++)
            gen_node(g, n->a);
        if (n->max < 0) {
            int loop = emit(g, I_SPLIT, 0, 0, 0);
            if (g->failed)
                return;
            gen_node(g, n->a);
            emit(g, I_JMP, (unsigned long)0, loop, 0);
            if (g->failed)
                return;
            if (n->greedy) {
                re->prog[loop].x = loop + 1;
                re->prog[loop].y = re->plen;
            } else {
                re->prog[loop].x = re->plen;
                re->prog[loop].y = loop + 1;
            }
        } else if (n->max > n->min) {
            int k = n->max - n->min;
            ends = (int *)rv_malloc((size_t)k * sizeof *ends);
            for (i = 0; i < k; i++) {
                ends[i] = emit(g, I_SPLIT, 0, 0, 0);
                gen_node(g, n->a);
                if (g->failed) {
                    free(ends);
                    return;
                }
            }
            for (i = 0; i < k; i++) {
                if (n->greedy) {
                    re->prog[ends[i]].x = ends[i] + 1;
                    re->prog[ends[i]].y = re->plen;
                } else {
                    re->prog[ends[i]].x = re->plen;
                    re->prog[ends[i]].y = ends[i] + 1;
                }
            }
            free(ends);
        }
        break;
    }
}

void rv_re_free(rv_re *re)
{
    int i;
    if (!re)
        return;
    for (i = 0; i < re->ncls; i++) {
        free(re->cls[i].lo);
        free(re->cls[i].hi);
    }
    free(re->cls);
    free(re->prog);
    if (re->ws) {
        free(re->ws->memo);
        free(re->ws->stack);
        free(re->ws->lookcache);
        free(re->ws);
    }
    free(re);
}

/* 1 if every match of n must start where n starts with ^ (BOL). Without the
 * m flag, ^ matches only at position 0, so such a pattern is tried only
 * there. Conservative: 0 when unsure. */
static int starts_with_bol(const node *n)
{
    switch (n->type) {
    case N_BOL:
        return 1;
    case N_CAT:
        return starts_with_bol(n->a) || (n->a->type == N_EMPTY && starts_with_bol(n->b));
    case N_ALT:
        return starts_with_bol(n->a) && starts_with_bol(n->b);
    case N_REP:
        return n->min >= 1 && starts_with_bol(n->a);
    default:
        return 0;
    }
}

static void set_err(char *err, size_t errsz, const char *msg)
{
    size_t n = strlen(msg);
    if (!errsz)
        return;
    if (n >= errsz)
        n = errsz - 1;
    memcpy(err, msg, n);
    err[n] = 0;
}

rv_re *rv_re_compile(const char *pat, size_t len, int flags, char *err, size_t errsz)
{
    parser ps;
    gen g;
    rv_re *re;
    node *root;
    size_t i;
    int li;

    re = (rv_re *)rv_calloc(1, sizeof *re);
    if (len >= 4 && !memcmp(pat, "(?i)", 4)) {
        flags |= RV_RE_ICASE;
        pat += 4;
        len -= 4;
    }
    re->flags = flags;
    memset(&ps, 0, sizeof ps);
    ps.p = (const unsigned char *)pat;
    ps.end = ps.p + len;
    ps.flags = flags;
    ps.err = err;
    ps.errsz = errsz;
    ps.re = re;
    root = parse_alt(&ps);
    if (!ps.failed && ps.p < ps.end)
        perr(&ps, "unmatched )");
    if (ps.failed || !root) {
        if (!ps.failed)
            set_err(err, errsz, "invalid pattern");
        for (i = 0; i < ps.nn; i++)
            free(ps.nodes[i]);
        free(ps.nodes);
        rv_re_free(re);
        return NULL;
    }
    memset(&g, 0, sizeof g);
    g.re = re;
    gen_node(&g, root);
    emit(&g, I_MATCH, 0, 0, 0);
    /* Lookahead bodies go after the main program, each ending in MATCH. */
    for (li = 0; li < g.nlooks && !g.failed; li++) {
        re->prog[g.lookpc[li]].x = re->plen;
        gen_node(&g, g.looks[li]);
        emit(&g, I_MATCH, 0, 0, 0);
    }
    re->nlooks = g.nlooks;
    re->anchored = !(flags & RV_RE_MULTILINE) &&
                   ((re->plen > 0 && re->prog[0].op == I_BOL) || starts_with_bol(root));
    for (li = 0; li < re->ncls; li++) {
        unsigned long ch;
        for (ch = 0; ch < 0x80; ch++)
            if (class_has(&re->cls[li], ch))
                re->cls[li].ascii[ch >> 3] |= (unsigned char)(1 << (ch & 7));
    }
    re->ws = (workspace *)rv_calloc(1, sizeof *re->ws);
    free(g.looks);
    free(g.lookpc);
    for (i = 0; i < ps.nn; i++)
        free(ps.nodes[i]);
    free(ps.nodes);
    if (g.failed) {
        set_err(err, errsz, "pattern too large (too many repeats)");
        rv_re_free(re);
        return NULL;
    }
    return re;
}

rv_re *rv_re_compile_literal(const char *s, size_t len, char *err, size_t errsz)
{
    /* "/pattern/flags" (JavaScript literal form) */
    if (len >= 2 && s[0] == '/') {
        size_t end = len;
        int flags = 0, ok = 1;
        while (end > 1 && s[end - 1] != '/')
            end--;
        if (end > 1) {
            size_t i;
            for (i = end; i < len; i++) {
                char f = s[i];
                if (f == 'i')
                    flags |= RV_RE_ICASE;
                else if (f == 'm')
                    flags |= RV_RE_MULTILINE;
                else if (f == 's')
                    flags |= RV_RE_DOTALL;
                else if (f != 'g' && f != 'u' && f != 'y' && f != 'd')
                    ok = 0;
            }
            if (ok)
                return rv_re_compile(s + 1, end - 2, flags, err, errsz);
        }
    }
    return rv_re_compile(s, len, 0, err, errsz);
}

/* ------------------------------------------------------------ matching */

typedef struct {
    const rv_re *re;
    const unsigned char *s;
    size_t n;
    unsigned long steps, limit; /* give up when steps exceed limit */
    signed char *lookcache; /* nlooks x (n+1): 0 unknown, 1 true, -1 false */
    int gave_up;
} matcher;

static int is_word(int c)
{
    return RV_ISALNUM(c) || c == '_';
}

static int is_lineterm(unsigned long cp)
{
    return cp == 0x0A || cp == 0x0D || cp == 0x2028 || cp == 0x2029;
}

static int run(matcher *m, int pc0, size_t pos0, unsigned char *memo, size_t *endpos,
               frame **stackp, size_t *capp);

/* Memo bitmap for (instruction, position) states, or NULL if it would be
 * too big (then only the step limit bounds the work). Overflow-safe for a
 * 32-bit size_t, as on IBM i. */
static unsigned char *new_memo(const rv_re *re, size_t n)
{
    size_t plen = (size_t)re->plen;
    if (n + 1 > (MAX_MEMO_BYTES * 8) / (plen ? plen : 1))
        return NULL;
    return (unsigned char *)rv_calloc(plen * (n + 1) / 8 + 1, 1);
}

static int look(matcher *m, int li, int pc, size_t pos)
{
    signed char *slot = &m->lookcache[(size_t)li * (m->n + 1) + pos];
    unsigned char *memo;
    size_t end;
    int r;
    frame *stack = NULL;
    size_t cap = 0;
    if (*slot)
        return *slot > 0;
    /* nested inside run(): uses its own memory, not the workspace */
    memo = new_memo(m->re, m->n);
    r = run(m, pc, pos, memo, &end, &stack, &cap);
    free(memo);
    free(stack);
    if (r < 0)
        return -1;
    *slot = (signed char)(r ? 1 : -1);
    return r;
}

/* stack/cap: the backtracking stack, allocated here if *stackp is NULL and
 * kept by the caller (written back at once when it moves, so that an
 * out-of-memory longjmp leaves no dangling pointer). */
static int run(matcher *m, int pc0, size_t pos0, unsigned char *memo, size_t *endpos,
               frame **stackp, size_t *capp)
{
    const rv_re *re = m->re;
    const unsigned char *s = m->s;
    size_t n = m->n, pos, nstack = 0, cap = *capp, bit;
    frame *stack = *stackp;
    const inst *in;
    const cclass *cc;
    unsigned long cp;
    size_t k;
    int pc, r;
    unsigned long steps = m->steps, limit = m->limit; /* in registers; m->steps is
                                                         updated around look() and on return */

    if (!stack) {
        cap = 64;
        stack = (frame *)rv_malloc(cap * sizeof *stack);
        *stackp = stack;
        *capp = cap;
    }

    stack[nstack].pc = pc0;
    stack[nstack].pos = pos0;
    nstack++;
    while (nstack) {
        nstack--;
        pc = stack[nstack].pc;
        pos = stack[nstack].pos;
        for (;;) {
            if (++steps > limit) {
                m->steps = steps;
                m->gave_up = 1;
                return -1;
            }
            if (memo) {
                bit = (size_t)pc * (n + 1) + pos;
                if (memo[bit >> 3] & (1 << (bit & 7)))
                    break;
                memo[bit >> 3] |= (unsigned char)(1 << (bit & 7));
            }
            in = &re->prog[pc];
            switch (in->op) {
            case I_CHAR:
                if (pos >= n)
                    goto fail;
                if (in->arg < 0x80) {
                    if (s[pos] != in->arg)
                        goto fail;
                    pos++;
                } else {
                    k = rv_utf8_decode(s + pos, n - pos, &cp);
                    if (cp != in->arg)
                        goto fail;
                    pos += k;
                }
                pc++;
                continue;
            case I_CHARI:
                if (pos >= n || (unsigned long)RV_TOLOWER(s[pos]) != in->arg)
                    goto fail;
                pos++;
                pc++;
                continue;
            case I_ANY:
                if (pos >= n)
                    goto fail;
                if (s[pos] < 0x80) {
                    if (!(re->flags & RV_RE_DOTALL) && (s[pos] == 0x0A || s[pos] == 0x0D))
                        goto fail;
                    pos++;
                    pc++;
                    continue;
                }
                k = rv_utf8_decode(s + pos, n - pos, &cp);
                if (!(re->flags & RV_RE_DOTALL) && is_lineterm(cp))
                    goto fail;
                pos += k;
                pc++;
                continue;
            case I_CLASS:
                if (pos >= n)
                    goto fail;
                cc = &re->cls[in->arg];
                if (s[pos] < 0x80) {
                    if (!(cc->ascii[s[pos] >> 3] & (1 << (s[pos] & 7))))
                        goto fail;
                    pos++;
                    pc++;
                    continue;
                }
                k = rv_utf8_decode(s + pos, n - pos, &cp);
                if (!class_has(cc, cp))
                    goto fail;
                pos += k;
                pc++;
                continue;
            case I_SPLIT:
                if (nstack == cap) {
                    cap *= 2;
                    stack = (frame *)rv_realloc(stack, cap * sizeof *stack);
                    *stackp = stack;
                    *capp = cap;
                }
                stack[nstack].pc = in->y;
                stack[nstack].pos = pos;
                nstack++;
                pc = in->x;
                continue;
            case I_JMP:
                pc = in->x;
                continue;
            case I_BOL:
                if (pos == 0 || ((re->flags & RV_RE_MULTILINE) && (s[pos - 1] == 0x0A || s[pos - 1] == 0x0D))) {
                    pc++;
                    continue;
                }
                goto fail;
            case I_EOL:
                if (pos == n || ((re->flags & RV_RE_MULTILINE) && (s[pos] == 0x0A || s[pos] == 0x0D))) {
                    pc++;
                    continue;
                }
                goto fail;
            case I_WB:
            case I_NWB: {
                int a = pos > 0 && is_word(s[pos - 1]);
                int b = pos < n && is_word(s[pos]);
                if ((a != b) == (in->op == I_WB)) {
                    pc++;
                    continue;
                }
                goto fail;
            }
            case I_LOOK:
                m->steps = steps;
                r = look(m, in->y, in->x, pos);
                steps = m->steps;
                if (r < 0)
                    return -1;
                if (r != (int)in->arg) { /* arg 0: positive wants 1; arg 1: negative wants 0 */
                    pc++;
                    continue;
                }
                goto fail;
            case I_MATCH:
                m->steps = steps;
                *endpos = pos;
                return 1;
            }
        fail:
            break;
        }
    }
    m->steps = steps;
    return 0;
}

/* Capacity to grow a workspace buffer of capacity cap to hold need bytes. */
static size_t grow_cap(size_t cap, size_t need)
{
    size_t c = cap ? cap : 256;
    while (c < need)
        c = c > ((size_t)-1) / 2 ? need : c * 2;
    return c;
}

/* Make *p (capacity *cap) hold at least need zero bytes. The old block is
 * freed and the fields cleared before allocating, so an out-of-memory
 * longjmp leaves nothing dangling for rv_re_free. */
#define WS_ZERO(p, cap, need, type)                     \
    do {                                                \
        if ((need) > (cap)) {                           \
            size_t c_ = grow_cap((cap), (need));        \
            free(p);                                    \
            (p) = NULL;                                 \
            (cap) = 0;                                  \
            (p) = (type)rv_malloc(c_);                  \
            (cap) = c_;                                 \
        }                                               \
        memset((p), 0, (need));                         \
    } while (0)

/* Try start positions from start on; as the loop in rv_re_search. */
static int search_from(matcher *m, workspace *ws, size_t start, unsigned char *memo, size_t *ms, size_t *me)
{
    size_t pos, end;
    int r = 0;
    for (pos = start; pos <= m->n; pos++) {
        if (pos < m->n && pos > start && (m->s[pos] & 0xC0) == 0x80)
            continue; /* start only on character boundaries */
        if (m->re->anchored && pos > 0)
            break;
        r = run(m, 0, pos, memo, &end, &ws->stack, &ws->stackcap);
        if (r != 0) {
            if (r > 0) {
                *ms = pos;
                *me = end;
            }
            break;
        }
    }
    return r;
}

/*
 * A search first runs without the memo bitmap, with a small step budget.
 * Most validation patterns on most fields finish in a few steps per
 * character, and then the memo (clearing it, and checking and setting a bit
 * at every step) is pure overhead.
 *
 * The result is the same as the memoised search. Both explore states in the
 * same depth-first order; the memo only cuts off a state seen before. Such a
 * state either failed already (exploring it again fails again: every test
 * depends only on the position, and lookaheads are cached per position), or
 * is still being explored (an empty iteration led back to it). In the second
 * case the run without memo repeats the same path forever, finding nothing
 * new, until the budget runs out. So if the run without memo ends within the
 * budget, it found what the memoised search finds; otherwise the search is
 * done again from scratch, with the memo, the lookahead cache cleared and the
 * full step limit, exactly as before.
 */
int rv_re_search(const rv_re *re, const char *str, size_t n, size_t start, size_t *ms, size_t *me)
{
    matcher m;
    workspace *ws = re->ws;
    unsigned char *memo = NULL;
    size_t plen = (size_t)re->plen, looksz = 0;
    unsigned long budget;
    int r;

    if (re->anchored && start > 0)
        return 0; /* ^ matches only at position 0 */
    m.re = re;
    m.s = (const unsigned char *)str;
    m.n = n;
    m.steps = 0;
    m.gave_up = 0;
    m.lookcache = NULL;
    if (re->nlooks) {
        if (n + 1 > ((size_t)-1) / (size_t)re->nlooks)
            return -1; /* cannot happen for a field held in memory */
        looksz = (size_t)re->nlooks * (n + 1);
        WS_ZERO(ws->lookcache, ws->lookcap, looksz, signed char *);
        m.lookcache = ws->lookcache;
    }

    /* without the memo */
    budget = 64 + 4 * (unsigned long)plen + 16 * (unsigned long)(n < 100000 ? n : 100000);
    if (budget < MAX_STEPS) {
        m.limit = budget;
        r = search_from(&m, ws, start, NULL, ms, me);
        if (!m.gave_up)
            return r;
        m.steps = 0;
        m.gave_up = 0;
        if (looksz)
            memset(m.lookcache, 0, looksz);
    }

    /* with the memo bitmap for (instruction, position) states, or none if it
     * would be too big (then only the step limit bounds the work) */
    m.limit = MAX_STEPS;
    if (n + 1 <= (MAX_MEMO_BYTES * 8) / (plen ? plen : 1)) {
        WS_ZERO(ws->memo, ws->memocap, plen * (n + 1) / 8 + 1, unsigned char *);
        memo = ws->memo;
    }
    return search_from(&m, ws, start, memo, ms, me);
}
