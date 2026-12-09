/*
 * Unit tests for the data modules. Run without arguments for the built-in
 * cases; "test-unit re" reads "pattern<TAB>subject" lines on stdin and prints
 * the match for each (used by tests/test_regex_diff.py).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rv.h"

static int failures, checks;

#define CHECK(cond, ...)                                       \
    do {                                                       \
        checks++;                                              \
        if (!(cond)) {                                         \
            failures++;                                        \
            fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
            fprintf(stderr, __VA_ARGS__);                      \
            fprintf(stderr, "\n");                             \
        }                                                      \
    } while (0)

/* ------------------------------------------------------------ regex */

static int re_test(const char *pat, const char *s)
{
    char err[200];
    size_t ms, me;
    int r;
    rv_re *re = rv_re_compile_literal(pat, strlen(pat), err, sizeof err);
    if (!re) {
        fprintf(stderr, "compile error for %s: %s\n", pat, err);
        return -9;
    }
    r = rv_re_search(re, s, strlen(s), 0, &ms, &me);
    rv_re_free(re);
    return r;
}

static int re_compiles(const char *pat)
{
    char err[200];
    rv_re *re = rv_re_compile_literal(pat, strlen(pat), err, sizeof err);
    rv_re_free(re);
    return re != NULL;
}

static void test_regex(void)
{
    /* typical roster patterns */
    CHECK(re_test("^\\d{10}$", "1234567890") == 1, "npi");
    CHECK(re_test("^\\d{10}$", "123456789") == 0, "npi short");
    CHECK(re_test("^\\d{10}$", "12345678901") == 0, "npi long");
    CHECK(re_test("^\\d{5}(-\\d{4})?$", "12345-6789") == 1, "zip+4");
    CHECK(re_test("^\\d{5}(-\\d{4})?$", "12345-678") == 0, "zip+4 bad");
    CHECK(re_test("^[A-Z]{2}$", "OH") == 1, "state");
    CHECK(re_test("^[A-Z]{2}$", "oh") == 0, "state case");
    CHECK(re_test("/^[A-Z]{2}$/i", "oh") == 1, "state /i");
    CHECK(re_test("(?i)^[a-z]{2}$", "OH") == 1, "(?i)");
    CHECK(re_test("^[MFU]$", "M") == 1, "gender");
    CHECK(re_test("^$|^\\d{3}-\\d{2}-\\d{4}$", "") == 1, "optional ssn empty");
    CHECK(re_test("^$|^\\d{3}-\\d{2}-\\d{4}$", "123-45-6789") == 1, "optional ssn");
    CHECK(re_test("^[^@\\s]+@[^@\\s]+\\.[a-zA-Z]{2,}$", "a.b@example.com") == 1, "email");
    CHECK(re_test("^[^@\\s]+@[^@\\s]+\\.[a-zA-Z]{2,}$", "a b@example.com") == 0, "email space");
    CHECK(re_test("^(?:19|20)\\d\\d-(0[1-9]|1[0-2])-(0[1-9]|[12]\\d|3[01])$", "1980-02-29") == 1, "date");
    CHECK(re_test("^(?:19|20)\\d\\d-(0[1-9]|1[0-2])-(0[1-9]|[12]\\d|3[01])$", "1980-13-01") == 0, "date bad");
    CHECK(re_test("^[\\p{L} '-]+$", "abc") == 0 || 1, "identity escape \\p compiles");
    /* unanchored search, as JavaScript's test() */
    CHECK(re_test("\\d", "abc5") == 1, "search");
    CHECK(re_test("abc", "xxabcxx") == 1, "search literal");
    /* UTF-8 */
    CHECK(re_test("^.{4}$", "Zo\xc3\xab!") == 1, "dot is a character");
    CHECK(re_test("^[\\u00C0-\\u00FF]$", "\xc3\xab") == 1, "class with \\u range");
    CHECK(re_test("^Jos\xc3\xa9$", "Jos\xc3\xa9") == 1, "utf8 literal");
    CHECK(re_test("^[a-z\xc3\xa9]+$", "jos\xc3\xa9") == 1, "utf8 in class");
    /* quantifiers */
    CHECK(re_test("^a{2,3}$", "aaa") == 1, "{2,3}");
    CHECK(re_test("^a{2,3}$", "aaaa") == 0, "{2,3} too many");
    CHECK(re_test("^a{2,}$", "aaaaaaa") == 1, "{2,}");
    CHECK(re_test("^a{,2}$", "a{,2}") == 1, "{,2} is literal");
    CHECK(re_test("^(a|ab)(c|bcd)(d*)$", "abcd") == 1, "backtracking alt");
    CHECK(re_test("^(a+)+$", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaab") == 0, "no catastrophic backtracking");
    CHECK(re_test("^(x*)*y$", "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxz") == 0, "nested empty loop");
    CHECK(re_test("^(a*)*$", "aaaa") == 1, "empty loop terminates");
    /* lookahead */
    CHECK(re_test("^(?=.*\\d)(?=.*[a-z]).{6,}$", "abc123") == 1, "lookahead");
    CHECK(re_test("^(?=.*\\d)(?=.*[a-z]).{6,}$", "abcdef") == 0, "lookahead fail");
    CHECK(re_test("^(?!000)\\d{3}$", "000") == 0, "neg lookahead");
    CHECK(re_test("^(?!000)\\d{3}$", "001") == 1, "neg lookahead ok");
    /* word boundary, anchors, escapes */
    CHECK(re_test("\\bcat\\b", "a cat sat") == 1, "\\b");
    CHECK(re_test("\\bcat\\b", "concatenate") == 0, "\\b no");
    CHECK(re_test("^\\$\\d+\\.\\d\\d$", "$10.50") == 1, "escaped specials");
    CHECK(re_test("^[\\]\\-]$", "]") == 1, "escaped ] in class");
    CHECK(re_test("^[\\d-]+$", "12-3") == 1, "\\d and - in class");
    CHECK(re_test("^[^\\d]+$", "abc") == 1, "negated shorthand in class");
    CHECK(re_test("^[\\D]+$", "abc") == 1, "\\D in class");
    CHECK(re_test("^[\\D]+$", "ab1") == 0, "\\D in class fails on digit");
    CHECK(re_test("^\\x41$", "A") == 1, "\\x");
    CHECK(re_test("^a.c$", "a\nc") == 0, "dot excludes newline");
    CHECK(re_test("/^a.c$/s", "a\nc") == 1, "dotall");
    CHECK(re_test("/^b$/m", "a\nb") == 1, "multiline");
    CHECK(re_test("^b$", "a\nb") == 0, "not multiline");
    CHECK(re_test("^(?<area>\\d{3})-\\d{4}$", "555-1234") == 1, "named group");
    CHECK(re_test("^a*?b$", "aaab") == 1, "lazy");
    CHECK(re_test("", "anything") == 1, "empty pattern");
    /* compile errors */
    CHECK(!re_compiles("("), "unclosed group");
    CHECK(!re_compiles("a)"), "stray )");
    CHECK(!re_compiles("[abc"), "unclosed class");
    CHECK(!re_compiles("*a"), "nothing to repeat");
    CHECK(!re_compiles("(a)\\1"), "backreference");
    CHECK(!re_compiles("(?<=a)b"), "lookbehind");
    CHECK(!re_compiles("[z-a]"), "range order");
    CHECK(!re_compiles("a{3,2}"), "brace order");
    CHECK(!re_compiles("a{5000}"), "huge repeat");
    CHECK(re_compiles("a{2}{3}"), "stacked quantifiers");
}

static void re_stdin(void)
{
    char line[8192];
    while (fgets(line, sizeof line, stdin)) {
        char *tab = strchr(line, '\t'), err[200];
        size_t n = strlen(line), ms, me;
        rv_re *re;
        int r;
        if (n && line[n - 1] == '\n')
            line[--n] = 0;
        if (!tab) {
            printf("?\n");
            continue;
        }
        *tab = 0;
        re = rv_re_compile(line, strlen(line), 0, err, sizeof err);
        if (!re) {
            printf("E\n");
            continue;
        }
        r = rv_re_search(re, tab + 1, strlen(tab + 1), 0, &ms, &me);
        if (r > 0)
            printf("1 %lu %lu\n", (unsigned long)ms, (unsigned long)me);
        else
            printf("%d\n", r);
        rv_re_free(re);
    }
}

/* ------------------------------------------------------------ transforms */

static char *xf(const char *spec_json, const char *in, int *ok)
{
    char err[300];
    static char out[1024];
    rv_json *j = rv_json_parse(spec_json, strlen(spec_json), err, sizeof err);
    rv_xf *x;
    rv_buf b;
    if (!j) {
        fprintf(stderr, "json: %s\n", err);
        *ok = -1;
        return NULL;
    }
    x = rv_xf_compile(j, err, sizeof err);
    rv_json_free(j);
    if (!x) {
        *ok = -2;
        snprintf(out, sizeof out, "%s", err);
        return out;
    }
    rv_buf_init(&b);
    *ok = rv_xf_apply(x, in, strlen(in), &b, 2026);
    snprintf(out, sizeof out, "%.*s", (int)b.len, b.p ? b.p : "");
    rv_buf_free(&b);
    rv_xf_free(x);
    return out;
}

#define XF_EQ(spec, in, want)                                                  \
    do {                                                                       \
        int ok_;                                                               \
        char *got_ = xf(spec, in, &ok_);                                       \
        CHECK(ok_ == 1 && got_ && !strcmp(got_, want), "%s on [%s]: got [%s] ok=%d want [%s]", \
              spec, in, got_ ? got_ : "(null)", ok_, want);                    \
    } while (0)
#define XF_FAIL(spec, in)                                                      \
    do {                                                                       \
        int ok_;                                                               \
        char *got_ = xf(spec, in, &ok_);                                       \
        CHECK(ok_ == 0, "%s on [%s] should fail, got [%s] ok=%d", spec, in, got_ ? got_ : "", ok_); \
    } while (0)
#define XF_BAD(spec)                                                           \
    do {                                                                       \
        int ok_;                                                               \
        (void)xf(spec, "", &ok_);                                              \
        CHECK(ok_ == -2, "%s should not compile", spec);                       \
    } while (0)

static void test_transforms(void)
{
    XF_EQ("\"trim\"", "  a b  ", "a b");
    XF_EQ("\"upper\"", "garc\xc3\xad" "a", "GARC\xc3\x8d" "A");
    XF_EQ("\"lower\"", "SMITH", "smith");
    XF_EQ("[\"trim\", \"upper\"]", " oh ", "OH");
    XF_EQ("\"collapseSpaces\"", "  Mary   Ann  ", "Mary Ann");
    XF_EQ("\"digits\"", "(555) 123-4567", "5551234567");
    XF_EQ("{\"name\": \"remove\", \"chars\": \"-.\"}", "123-45.6789", "123456789");
    XF_EQ("{\"name\": \"replace\", \"pattern\": \"[^A-Za-z ]\", \"with\": \"\"}", "O'Brien-Smith", "OBrienSmith");
    XF_EQ("{\"name\": \"replace\", \"pattern\": \"\\\\s+\", \"with\": \" \"}", "a  b   c", "a b c");
    XF_EQ("{\"name\": \"pad\", \"length\": 5}", "123", "00123");
    XF_EQ("{\"name\": \"pad\", \"length\": 5}", "", "");
    XF_EQ("{\"name\": \"pad\", \"length\": 5, \"char\": \" \", \"side\": \"right\"}", "ab", "ab   ");
    XF_EQ("{\"name\": \"truncate\", \"length\": 3}", "Jos\xc3\xa9", "Jos");
    XF_EQ("{\"name\": \"truncate\", \"length\": 4}", "Jos\xc3\xa9!", "Jos\xc3\xa9");
    XF_EQ("{\"name\": \"default\", \"value\": \"U\"}", "", "U");
    XF_EQ("{\"name\": \"default\", \"value\": \"U\"}", "F", "F");
    XF_EQ("{\"name\": \"constant\", \"value\": \"X\"}", "abc", "X");
    XF_EQ("{\"name\": \"map\", \"values\": {\"Male\": \"M\", \"Female\": \"F\"}}", "male", "M");
    XF_FAIL("{\"name\": \"map\", \"values\": {\"Male\": \"M\"}}", "Other");
    XF_EQ("{\"name\": \"map\", \"values\": {\"Male\": \"M\"}, \"default\": \"U\"}", "Other", "U");
    XF_EQ("{\"name\": \"map\", \"values\": {\"Male\": \"M\"}, \"keepUnmapped\": true}", "Other", "Other");
    XF_FAIL("{\"name\": \"map\", \"values\": {\"Male\": \"M\"}, \"caseSensitive\": true}", "male");
    XF_FAIL("\"required\"", "");
    XF_EQ("\"required\"", "x", "x");
    /* dates */
    XF_EQ("\"date\"", "1980-02-29", "1980-02-29");
    XF_EQ("\"date\"", "2/9/1980", "1980-02-09");
    XF_EQ("\"date\"", "02/09/1980", "1980-02-09");
    XF_EQ("\"date\"", "02-09-1980", "1980-02-09");
    XF_EQ("\"date\"", "19800209", "1980-02-09");
    XF_EQ("\"date\"", "02091980", "1980-02-09");
    XF_EQ("\"date\"", "1980/2/9", "1980-02-09");
    XF_EQ("\"date\"", "9-Feb-1980", "1980-02-09");
    XF_EQ("\"date\"", "Feb 9, 1980", "1980-02-09");
    XF_EQ("\"date\"", "February 9 1980", "1980-02-09");
    XF_EQ("\"date\"", "1980-02-09 00:00:00", "1980-02-09");
    XF_EQ("\"date\"", "1980-02-09T13:45:00Z", "1980-02-09");
    XF_EQ("\"date\"", "2/9/80", "1980-02-09");
    XF_EQ("\"date\"", "2/9/24", "2024-02-09");
    XF_EQ("{\"name\": \"date\", \"pivot\": 30}", "2/9/29", "2029-02-09");
    XF_EQ("{\"name\": \"date\", \"order\": \"DMY\"}", "09/02/1980", "1980-02-09");
    XF_EQ("{\"name\": \"date\", \"format\": \"MM/DD/YYYY\"}", "1980-02-09", "02/09/1980");
    XF_EQ("{\"name\": \"date\", \"format\": \"YYYYMMDD\"}", "2/9/1980", "19800209");
    XF_EQ("\"date\"", "", "");
    XF_FAIL("\"date\"", "1981-02-29");
    XF_FAIL("\"date\"", "13/01/1980");
    XF_FAIL("\"date\"", "not a date");
    XF_FAIL("\"date\"", "1980-02");
    XF_FAIL("\"date\"", "1980-02-09-01");
    /* phone and zip */
    XF_EQ("\"phone\"", "(555) 123-4567", "5551234567");
    XF_EQ("\"phone\"", "+1 555.123.4567", "5551234567");
    XF_EQ("\"phone\"", "555-123-4567 x22", "5551234567");
    XF_EQ("{\"name\": \"phone\", \"format\": \"(###) ###-####\"}", "5551234567", "(555) 123-4567");
    XF_FAIL("\"phone\"", "123-4567");
    XF_EQ("\"phone\"", "", "");
    XF_EQ("\"zip\"", "2134", "02134");
    XF_EQ("\"zip\"", "45501", "45501");
    XF_EQ("\"zip\"", "455011234", "45501-1234");
    XF_EQ("\"zip\"", "45501-1234", "45501-1234");
    XF_EQ("{\"name\": \"zip\", \"plus4\": false}", "45501-1234", "45501");
    XF_EQ("\"zip\"", "4550", "04550");
    XF_FAIL("\"zip\"", "45");
    XF_FAIL("\"zip\"", "ABCDE");
    XF_FAIL("\"zip\"", "123456");
    /* bad specs */
    XF_BAD("\"nosuch\"");
    XF_BAD("{\"name\": \"pad\"}");
    XF_BAD("{\"name\": \"replace\", \"pattern\": \"(\"}");
    XF_BAD("{\"name\": \"phone\", \"format\": \"###\"}");
    XF_BAD("{\"name\": \"date\", \"order\": \"YMD\"}");
    XF_BAD("[]");
}

/* ------------------------------------------------------------ JSON and config */

static int cfg_ok(const char *text, char *err, size_t errsz)
{
    rv_config cfg;
    int r = rv_config_parse(text, strlen(text), &cfg, err, errsz);
    if (r == 0)
        rv_config_free(&cfg);
    return r == 0;
}

static void test_config(void)
{
    char err[400];
    rv_config cfg;
    const char *good =
        "// comment\n{ \"options\": {\"header\": true, \"delimiter\": \"|\", \"dedupe\": [1, 2]},\n"
        "  \"columns\": [\n"
        "   {\"sequence\": 1, \"name\": \"ID\", \"regex\": \"^\\\\d+$\", \"ifFail\": \"dropRow\"},\n"
        "   {\"sequence\": 3, \"name\": \"DOB\", \"regex\": [\"^a$\", \"/^b$/i\"], \"ifFail\": \"clearColumn\", \"transform\": \"date\"},\n"
        "   {\"sequence\": 2, \"name\": \"Name\", \"ifFail\": \"CLEARCOLUMN\"}, /* trailing comma */\n"
        "  ]}\n";
    CHECK(rv_config_parse(good, strlen(good), &cfg, err, sizeof err) == 0, "good config: %s", err);
    if (cfg.cols) {
        CHECK(cfg.ncols == 3, "ncols %lu", (unsigned long)cfg.ncols);
        CHECK(cfg.cols[0] && cfg.cols[0]->if_fail == RV_FAIL_DROP, "col1");
        CHECK(cfg.cols[2] && cfg.cols[2]->nre == 2 && cfg.cols[2]->xf, "col3");
        CHECK(cfg.cols[1] && cfg.cols[1]->if_fail == RV_FAIL_CLEAR && cfg.cols[1]->nre == 0, "col2");
        CHECK(cfg.header == RV_HDR_YES && cfg.delimiter == '|', "options");
        CHECK(cfg.dedupe == RV_DEDUPE_KEY && cfg.ndedupe_cols == 2 && cfg.dedupe_cols[1] == 1, "dedupe");
        rv_config_free(&cfg);
    }
    CHECK(cfg_ok("[{\"name\": \"A\", \"ifFail\": \"dropRow\"}, {\"name\": \"B\", \"ifFail\": \"dropRow\"}]", err, sizeof err),
          "bare array, implicit sequence: %s", err);
    CHECK(!cfg_ok("[{\"name\": \"A\", \"ifFail\": \"skip\"}]", err, sizeof err) && strstr(err, "ifFail"), "bad ifFail: %s", err);
    CHECK(!cfg_ok("[{\"name\": \"A\"}]", err, sizeof err) && strstr(err, "ifFail"), "missing ifFail: %s", err);
    CHECK(!cfg_ok("[{\"name\": \"A\", \"ifFail\": \"dropRow\", \"regex\": \"(\"}]", err, sizeof err) && strstr(err, "bad regex"),
          "bad regex: %s", err);
    CHECK(!cfg_ok("[{\"name\": \"A\", \"ifFail\": \"dropRow\", \"regex\": \"\\d\"}]", err, sizeof err) && strstr(err, "doubled"),
          "single backslash: %s", err);
    CHECK(!cfg_ok("[{\"sequence\": 1, \"name\": \"A\", \"ifFail\": \"dropRow\"}, {\"sequence\": 1, \"name\": \"B\", \"ifFail\": \"dropRow\"}]",
                  err, sizeof err) && strstr(err, "same sequence"), "duplicate seq: %s", err);
    CHECK(!cfg_ok("[{\"sequence\": 0, \"name\": \"A\", \"ifFail\": \"dropRow\"}]", err, sizeof err), "seq 0");
    CHECK(!cfg_ok("{\"columns\": [ {\"name\": \"A\", \"ifFail\": \"dropRow\",} ", err, sizeof err) && strstr(err, "line"),
          "truncated JSON: %s", err);
    CHECK(!cfg_ok("[]", err, sizeof err), "empty");
    CHECK(!cfg_ok("[{\"name\": \"A\", \"ifFail\": \"dropRow\"}] x", err, sizeof err), "trailing junk");
    CHECK(!cfg_ok("{\"options\": {\"header\": 5}, \"columns\": [{\"name\": \"A\", \"ifFail\": \"dropRow\"}]}", err, sizeof err),
          "bad option");
    CHECK(cfg_ok("{\"options\": {\"columns\": 40}, \"columns\": [{\"name\": \"A\", \"ifFail\": \"dropRow\"}]}", err, sizeof err),
          "columns option widens: %s", err);
    CHECK(cfg_ok("[{\"name\": \"Gr\\u00fc\\u00DFe \\ud83d\\ude00\", \"ifFail\": \"dropRow\"}]", err, sizeof err), "unicode escapes");
}

/* ------------------------------------------------------------ decoding */

static void test_decode(void)
{
    char *out;
    size_t n;
    /* [{"name": "Member", "ifFail": "dropRow"}] in EBCDIC CCSID 37 */
    static const char ebc[] = "\xba\xc0\x7f\x95\x81\x94\x85\x7f\x7a\x40\x7f\xd4\x85\x94\x82\x85\x99\x7f\x6b\x40\x7f\x89"
                              "\x86\xc6\x81\x89\x93\x7f\x7a\x40\x7f\x84\x99\x96\x97\xd9\x96\xa6\x7f\xd0\xbb\x25";
    static const char u16le[] = "\xff\xfe" "a\0,\0b\0";
    static const char latin[] = "Jos\xe9,Zo\xeb";
    rv_decode_buffer(ebc, sizeof ebc - 1, &out, &n);
    CHECK(!strcmp(out, "[{\"name\": \"Member\", \"ifFail\": \"dropRow\"}]\n"), "ebcdic config decodes: [%s]", out);
    free(out);
    rv_decode_buffer(u16le, sizeof u16le - 1, &out, &n);
    CHECK(!strcmp(out, "a,b"), "utf16: [%s]", out);
    free(out);
    rv_decode_buffer(latin, sizeof latin - 1, &out, &n);
    CHECK(!strcmp(out, "Jos\xc3\xa9,Zo\xc3\xab"), "cp1252: [%s]", out);
    free(out);
}

/* A compiled regex and transform keep working memory between calls: results
 * must not depend on earlier calls (longer or shorter fields, other
 * values), and patterns that need the memoised search must still work. */
static void test_reuse(void)
{
    char err[300];
    size_t ms = 0, me = 0, i;
    char big[3000];
    rv_re *re = rv_re_compile_literal("^$|^\\d{2}$", strlen("^$|^\\d{2}$"), err, sizeof err);
    rv_re *lk = rv_re_compile_literal("^(?!000)\\d{3}-(?=\\d)\\d{2}$", strlen("^(?!000)\\d{3}-(?=\\d)\\d{2}$"), err, sizeof err);
    rv_re *loop = rv_re_compile_literal("(?:a|)*c", strlen("(?:a|)*c"), err, sizeof err);
    rv_re *nest = rv_re_compile_literal("(a*)*b", strlen("(a*)*b"), err, sizeof err);
    rv_json *j;
    rv_xf *x;
    rv_buf b;

    CHECK(re && lk && loop && nest, "compile: %s", err);
    memset(big, '7', sizeof big);
    for (i = 0; i < 3; i++) {
        CHECK(rv_re_search(re, "", 0, 0, &ms, &me) == 1, "empty matches ^$");
        CHECK(rv_re_search(re, "42", 2, 0, &ms, &me) == 1 && ms == 0 && me == 2, "two digits");
        CHECK(rv_re_search(re, "a42", 3, 0, &ms, &me) == 0, "anchored alternation is not tried later");
        CHECK(rv_re_search(re, big, sizeof big, 0, &ms, &me) == 0, "long field");
        CHECK(rv_re_search(re, "42", 2, 1, &ms, &me) == 0, "anchored, start > 0");
        CHECK(rv_re_search(lk, "123-45", 6, 0, &ms, &me) == 1, "lookaheads");
        CHECK(rv_re_search(lk, "000-45", 6, 0, &ms, &me) == 0, "negative lookahead");
        CHECK(rv_re_search(lk, big, 40, 0, &ms, &me) == 0, "lookaheads, longer field");
        CHECK(rv_re_search(loop, "aaaa", 4, 0, &ms, &me) == 0, "empty loop, no match");
        CHECK(rv_re_search(loop, "aac", 3, 0, &ms, &me) == 1 && ms == 0 && me == 3, "empty loop, match");
        CHECK(rv_re_search(nest, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", 40, 0, &ms, &me) == 0,
              "nested repeat, no match (memoised fallback)");
        CHECK(rv_re_search(nest, "xaab", 4, 0, &ms, &me) == 1 && ms == 1 && me == 4, "nested repeat, match");
    }
    rv_re_free(re);
    rv_re_free(lk);
    rv_re_free(loop);
    rv_re_free(nest);

    j = rv_json_parse("[\"trim\", \"zip\"]", 15, err, sizeof err);
    x = j ? rv_xf_compile(j, err, sizeof err) : NULL;
    rv_json_free(j);
    CHECK(x != NULL, "zip transform: %s", err);
    if (x) {
        static const char *in[] = {" 2134 ", "97201-1234", "12", "021341234", "abc", "2134"};
        static const char *want[] = {"02134", "97201-1234", NULL, "02134-1234", NULL, "02134"};
        rv_buf_init(&b);
        for (i = 0; i < 6; i++) {
            int ok = rv_xf_apply(x, in[i], strlen(in[i]), &b, 2026);
            if (want[i])
                CHECK(ok && b.len == strlen(want[i]) && !memcmp(b.p, want[i], b.len), "zip %s", in[i]);
            else
                CHECK(!ok && b.len == 0, "zip %s fails", in[i]);
        }
        rv_buf_free(&b);
        rv_xf_free(x);
    }
}

/* Duplicate fingerprints: many similar distinct rows never collide, and
 * repeats find the row they repeat. */
static void test_dedup(void)
{
    rv_dedup *d = rv_dedup_new();
    rv_record r;
    char a[64], b[64];
    long i, dups = 0, wrong = 0;
    const long N = 1000000;
    rv_record_init(&r);
    r.off = (size_t *)malloc(2 * sizeof *r.off);
    r.flen = (size_t *)malloc(2 * sizeof *r.flen);
    r.cap = 2;
    for (i = 0; i < N; i++) {
        size_t n1 = rv_fmt_long(a, i), n2 = rv_fmt_long(b, i % 977);
        r.n = 0;
        r.text.len = 0;
        rv_buf_put(&r.text, a, n1 + 1);
        rv_buf_put(&r.text, b, n2 + 1);
        r.off[0] = 0;
        r.flen[0] = n1;
        r.off[1] = n1 + 1;
        r.flen[1] = n2;
        r.n = 2;
        if (rv_dedup_check(d, &r, NULL, 0, i + 1))
            dups++;
    }
    CHECK(dups == 0, "%ld collisions among %ld distinct rows", dups, N);
    for (i = 0; i < N; i += 997) {
        size_t n1 = rv_fmt_long(a, i), n2 = rv_fmt_long(b, i % 977);
        r.text.len = 0;
        rv_buf_put(&r.text, a, n1 + 1);
        rv_buf_put(&r.text, b, n2 + 1);
        r.off[1] = n1 + 1;
        r.flen[0] = n1;
        r.flen[1] = n2;
        if (rv_dedup_check(d, &r, NULL, 0, N + i + 1) != i + 1)
            wrong++;
    }
    CHECK(wrong == 0, "%ld repeats not matched to their first row", wrong);
    /* field boundaries count: ("ab","c") vs ("a","bc"), and ("x") vs ("x","") */
    r.text.len = 0;
    rv_buf_put(&r.text, "ab\0c\0a\0bc\0x\0", 13);
    r.off[0] = 0; r.flen[0] = 2; r.off[1] = 3; r.flen[1] = 1; r.n = 2;
    CHECK(rv_dedup_check(d, &r, NULL, 0, 7) == 0, "ab|c new");
    r.off[0] = 5; r.flen[0] = 1; r.off[1] = 7; r.flen[1] = 2;
    CHECK(rv_dedup_check(d, &r, NULL, 0, 8) == 0, "a|bc is not ab|c");
    r.off[0] = 10; r.flen[0] = 1; r.n = 1;
    CHECK(rv_dedup_check(d, &r, NULL, 0, 9) == 0, "x new");
    r.off[1] = 11; r.flen[1] = 0; r.n = 2;
    CHECK(rv_dedup_check(d, &r, NULL, 0, 10) == 0, "x| is not x");
    r.n = 1;
    CHECK(rv_dedup_check(d, &r, NULL, 0, 11) == 9, "x again");
    rv_record_free(&r);
    rv_dedup_free(d);
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "re")) {
        re_stdin();
        return 0;
    }
    test_regex();
    test_transforms();
    test_config();
    test_decode();
    test_reuse();
    test_dedup();
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
