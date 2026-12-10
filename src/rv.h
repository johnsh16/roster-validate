/*
 * roster-validate: shared declarations.
 *
 * PORTABILITY RULES (see docs/ARCHITECTURE.md, enforced by tools/check_ile_rules.sh)
 *
 * On IBM i the program is compiled by ILE C, whose string and character
 * literals are EBCDIC. The data this program handles (input CSV, config JSON,
 * output and error CSV) is UTF-8. So the source is split in two:
 *
 *   "data" modules   start with  #pragma convert(819)  (ASCII literals), work
 *                    only on UTF-8 bytes, and never call a C library function
 *                    that interprets text: no printf family, no ctype
 *                    (isdigit, toupper...), no strtol/atoi, no strerror.
 *   "native" modules (io.c, msg.c, cli.c, ile_entry.c) use the job's own
 *                    character set: file paths, errno text, the message
 *                    returned to the SQL procedure.
 *
 * Text passed from data modules to native modules (the result detail) is
 * UTF-8 and is converted by msg.c.
 */
#ifndef RV_H
#define RV_H

#include <stddef.h>
#include <setjmp.h>

#if defined(__ILEC400__)
#define RV_ILE 1
#endif

typedef unsigned long long rv_u64;

/* ---------------------------------------------------------------- results */

/* Return codes. 0-2: the run completed and both files were written.
 * 10 and above: nothing was written and the input file is unchanged. */
#define RV_OK              0  /* every row valid, no errors logged            */
#define RV_OK_WITH_ERRORS  1  /* completed; error CSV has rows                */
#define RV_NO_DATA         2  /* completed, but no rows were written          */
#define RV_E_ARGS         10  /* missing or conflicting parameters            */
#define RV_E_CONFIG_IO    11  /* config file cannot be read                   */
#define RV_E_CONFIG       12  /* config file is invalid                       */
#define RV_E_INPUT_IO     20  /* input file cannot be opened or read          */
#define RV_E_INPUT_FORMAT 21  /* input does not look like this CSV schema     */
#define RV_E_OUTPUT_IO    30  /* output or error file cannot be written       */
#define RV_E_REPLACE      31  /* files written, but could not be put in place */
#define RV_E_MEMORY       40  /* out of memory                                */
#define RV_E_INTERNAL     99

#define RV_DETAIL_MAX 1024

typedef struct {
    int code;
    int sys_errno;               /* errno for I/O failures, else 0           */
    char detail[RV_DETAIL_MAX];  /* UTF-8 summary or error description       */

    long rows_read;              /* data records examined (header excluded)  */
    long rows_written;
    long rows_dropped;           /* invalid, wrong shape, or duplicate       */
    long duplicates;             /* of rows_dropped, how many as duplicates  */
    long fields_cleared;
    long fields_transformed;     /* transform changed the value              */
    long errors_logged;          /* data rows in the error CSV               */
    long blank_rows;             /* rows with every field empty, skipped     */
    long chars_replaced;         /* undecodable characters, became U+FFFD    */
    long regex_limit_hits;       /* regex gave up (too complex), counted fail*/
    int header_skipped;
    int errors_only;             /* output_path was *NONE: rows_written is the
                                    number a full run would write             */
    unsigned char delimiter;
    char encoding[48];           /* UTF-8 name of the input encoding         */
} rv_result;

/* Where input bytes come from: a file, or (ile_clob.sqlc) a CLOB. */
typedef struct {
    /* Read up to n bytes. Returns the count, 0 at the end, -1 with *err. */
    long (*read)(void *ctx, unsigned char *buf, size_t n, int *err);
    /* Start again from the first byte. 0, or -1 with *err. May be NULL for a
     * source that is only read once (when the encoding is not detected). */
    int (*rewind)(void *ctx, int *err);
    void *ctx;
} rv_src;

/* Where the error CSV goes instead of a file (ile_clob.sqlc: a CLOB). The
 * bytes arrive in order through write; then commit (the run succeeded, or
 * failed only in putting the cleaned file in place: code 31) or abort (any
 * other failure). If the run fails before it starts on the error CSV (bad
 * parameters or config), none of the three is called. */
typedef struct {
    int (*write)(void *ctx, const char *p, size_t n); /* 0, or an errno value */
    int (*commit)(void *ctx, int *err);               /* 0, or -1 with *err   */
    void (*abort)(void *ctx);
    void *ctx;
} rv_sink;

struct rv_csv_s;    /* csv.c, below */
struct rv_record_s;

typedef struct {
    const char *input_path;   /* native encoding (job CCSID on IBM i)           */
    const char *config_path;
    const char *output_path;  /* NULL or "" = replace the input file;
                                 "*NONE" = errors only: write no cleaned file   */
    const char *error_path;
    /* Optional, instead of the paths: */
    rv_src *input_src;        /* read the input from here (input_path unused);
                                 the output cannot then replace the input      */
    int input_is_utf8;        /* with input_src: the bytes are UTF-8 already
                                 (a CLOB with CCSID 1208): no detection pass   */
    rv_sink *error_sink;      /* write the error CSV here (error_path unused)   */
    /* The record reader: NULL = rv_csv_next (csv.c); roster-clean passes
     * rv_csv_next_libcsv. Declared with the rv_csv type it takes below. */
    int (*read_record)(struct rv_csv_s *c, struct rv_record_s *r, int *err);
} rv_paths;

/* Run the whole validation. Always fills res; returns res->code. */
int rv_run(const rv_paths *paths, rv_result *res);

/* The result's message in the job's character set (msg.c, native): the
 * UTF-8 detail converted, plus the system's text for sys_errno. */
void rv_message(const rv_result *res, char *out, size_t outsz);

/* ---------------------------------------------------------------- memory */

/* Allocation failure longjmps to *rv_oom_jmp (set by rv_run). */
extern jmp_buf *rv_oom_jmp;
void *rv_malloc(size_t n);
void *rv_calloc(size_t n, size_t size);
void *rv_realloc(void *p, size_t n);
char *rv_memdup(const char *p, size_t n); /* NUL-terminated copy */

typedef struct {
    char *p;
    size_t len, cap;
} rv_buf;

void rv_buf_init(rv_buf *b);
void rv_buf_free(rv_buf *b);
void rv_buf_reserve(rv_buf *b, size_t extra);
void rv_buf_put(rv_buf *b, const char *s, size_t n);
void rv_buf_putc(rv_buf *b, int c);
void rv_buf_puts(rv_buf *b, const char *s);
void rv_buf_putl(rv_buf *b, long v);
void rv_buf_put_cp(rv_buf *b, unsigned long cp); /* append as UTF-8 */
const char *rv_buf_cstr(rv_buf *b);              /* NUL-terminated view */
/* rv_buf_putc without a function call when there is room (b is evaluated
 * more than once: pass a plain pointer). */
#define RV_BUF_PUTC(b, c) \
    ((b)->len + 2 <= (b)->cap ? (void)((b)->p[(b)->len++] = (char)(c)) : rv_buf_putc((b), (c)))

/* ---------------------------------------------------------------- text helpers (ASCII, locale-free) */

#define RV_ISDIGIT(c) ((c) >= 0x30 && (c) <= 0x39)
#define RV_ISUPPER(c) ((c) >= 0x41 && (c) <= 0x5A)
#define RV_ISLOWER(c) ((c) >= 0x61 && (c) <= 0x7A)
#define RV_ISALPHA(c) (RV_ISUPPER(c) || RV_ISLOWER(c))
#define RV_ISALNUM(c) (RV_ISALPHA(c) || RV_ISDIGIT(c))
#define RV_TOLOWER(c) (RV_ISUPPER(c) ? (c) + 0x20 : (c))
#define RV_TOUPPER(c) (RV_ISLOWER(c) ? (c) - 0x20 : (c))
#define RV_ISSPACE(c) ((c) == 0x20 || ((c) >= 0x09 && (c) <= 0x0D))

/* Case-insensitive ASCII compare of a byte string with a NUL-terminated one. */
int rv_ieq(const char *s, size_t n, const char *lit);
/* Decode one UTF-8 code point at s (n bytes left). Returns its length (>= 1);
 * an invalid byte decodes as itself with length 1. */
size_t rv_utf8_decode(const unsigned char *s, size_t n, unsigned long *cp);
/* Length of the valid UTF-8 sequence at s: 1-4, 0 if incomplete (more bytes
 * needed), -1 if invalid. */
int rv_utf8_valid_len(const unsigned char *s, size_t n);
/* Append a long as decimal to a char array, returns new length. */
size_t rv_fmt_long(char *dst, long v);

/* ---------------------------------------------------------------- files (io.c, native) */

typedef struct rv_in rv_in;
typedef struct rv_out rv_out;

int  rv_in_open(const char *path, rv_in **in, int *err);
long rv_in_read(rv_in *in, unsigned char *buf, size_t n, int *err); /* -1 err, 0 EOF */
int  rv_in_rewind(rv_in *in, int *err);
void rv_in_close(rv_in *in);
/* Read a whole (small) file. Returns 0, or -1 with *err (EFBIG if > max). */
int  rv_read_file(const char *path, size_t max, char **data, size_t *len, int *err);

/* Create a temporary file beside final_path; rv_out_commit renames it over
 * final_path. copy_mode_from: path whose permissions to copy, or NULL. */
int  rv_out_create(const char *final_path, const char *copy_mode_from, rv_out **out, int *err);
void rv_out_write(rv_out *o, const char *p, size_t n); /* errors are sticky */
int  rv_out_error(rv_out *o);                          /* errno of first error, or 0 */
int  rv_out_commit(rv_out *o, int *err);               /* frees o; -1 on failure (temp removed) */
void rv_out_abort(rv_out *o);                          /* frees o, removes temp */
/* An rv_out that hands its bytes to a sink instead of a file; commit and
 * abort call the sink's. */
void rv_out_from_sink(rv_sink *s, rv_out **out);

/* 1 if both paths name the same existing file, else 0. */
int  rv_same_file(const char *a, const char *b);
int  rv_path_empty(const char *p);
/* 1 if p is *NONE (any case, blanks around it): no file. */
int  rv_path_none(const char *p);

/* ---------------------------------------------------------------- decoding (decode.c) */

enum { RV_ENC_UTF8, RV_ENC_UTF16LE, RV_ENC_UTF16BE, RV_ENC_CP1252, RV_ENC_MIXED, RV_ENC_EBCDIC };

typedef struct {
    int kind;
    const unsigned short *table; /* EBCDIC table */
    char name[48];               /* UTF-8 description */
    long invalid_bytes;
} rv_plan;

extern const unsigned short rv_cp037[256], rv_cp1140[256], rv_cp500[256],
    rv_cp273[256], rv_cp1252[256];

/* Choose how to decode. forced: encoding name or CCSID from the config, or
 * NULL/"auto". Returns 0, -1 on read error (*err), -2 for an unknown name. */
int rv_analyze(rv_src *src, const char *forced, rv_plan *plan, int *err);

#define RV_DEC_IN 65536
typedef struct {
    rv_src *src;
    rv_plan plan;
    unsigned char in[RV_DEC_IN];
    size_t pos, len;
    int eof, started;
    long replaced;
} rv_dec;

void rv_dec_init(rv_dec *d, rv_src *src, const rv_plan *plan);
/* Decode into dst as UTF-8 (cap >= 8). Returns bytes written, 0 at end,
 * -1 on read error (*err). */
long rv_dec_read(rv_dec *d, unsigned char *dst, size_t cap, int *err);

/* Decode a whole buffer (the config file) to NUL-terminated UTF-8. */
int rv_decode_buffer(const char *data, size_t len, char **out, size_t *outlen);

/* ---------------------------------------------------------------- CSV (csv.c) */

typedef struct rv_record_s {
    rv_buf text;      /* field bytes, each field NUL-terminated */
    size_t *off;      /* field start offsets into text.p        */
    size_t *flen;     /* field lengths                          */
    size_t n, cap;
    long line;        /* input line the record starts on        */
    int unterminated; /* ended inside a quoted field at EOF     */
} rv_record;

typedef struct rv_csv_s {
    rv_dec *dec;
    unsigned char *buf;
    size_t pos, len, cap;
    int eof;
    int err;
    unsigned char delim;
    int trim;
    long line;
    unsigned char stop[256]; /* bytes that end a plain run, for stop_delim */
    int stop_delim;          /* delimiter stop[] was built for, -1 = none */
    void *ext;               /* another reader's state (csv_libcsv.c), or NULL */
    void (*ext_free)(void *); /* frees ext; called by rv_csv_free            */
} rv_csv;

typedef struct {
    unsigned char delim;
    double score;
    size_t fields;
    double consistency;
    size_t records;
} rv_dscore;

void rv_record_init(rv_record *r);
void rv_record_free(rv_record *r);
void rv_record_set(rv_record *r, size_t i, const char *s, size_t n); /* replace field i */
void rv_record_pad(rv_record *r, size_t n); /* append empty fields up to n */

int  rv_csv_init(rv_csv *c, rv_dec *dec, int *err);  /* fills the detection sample */
/* Best delimiter among candidates for the sample; expected_fields > 1 favours
 * a delimiter that gives that many fields. */
rv_dscore rv_csv_detect(rv_csv *c, const char *candidates, size_t expected_fields);
rv_dscore rv_score_delimiter(const unsigned char *text, size_t n, unsigned char delim,
                             int truncated, size_t expected_fields);
/* 1 = record read, 0 = end of input, -1 = read error (*err). */
int  rv_csv_next(rv_csv *c, rv_record *r, int *err);
void rv_csv_free(rv_csv *c);

/* The same contract as rv_csv_next, with the records parsed by libcsv
 * (third_party/libcsv) instead (csv_libcsv.c). Used by roster-clean. */
int  rv_csv_next_libcsv(rv_csv *c, rv_record *r, int *err);

/* ---------------------------------------------------------------- regex (regex.c) */

typedef struct rv_re rv_re;
#define RV_RE_ICASE     1
#define RV_RE_MULTILINE 2
#define RV_RE_DOTALL    4

/* Compile a JavaScript-style pattern. NULL on error, message (UTF-8) in err. */
rv_re *rv_re_compile(const char *pat, size_t len, int flags, char *err, size_t errsz);
/* Search s[start..n). 1 = match (*ms, *me), 0 = none, -1 = gave up (too complex). */
int rv_re_search(const rv_re *re, const char *s, size_t n, size_t start, size_t *ms, size_t *me);
void rv_re_free(rv_re *re);
/* Compile "/pattern/flags" or a bare pattern. */
rv_re *rv_re_compile_literal(const char *s, size_t len, char *err, size_t errsz);

/* ---------------------------------------------------------------- JSON (json.c) */

enum { RV_J_NULL, RV_J_BOOL, RV_J_NUM, RV_J_STR, RV_J_ARR, RV_J_OBJ };

typedef struct rv_json {
    int type;
    char *s;           /* string value, or number text */
    size_t slen;
    int b;
    long line;
    struct rv_json **items;
    char **keys;
    size_t *keylens;
    size_t n;
} rv_json;

/* Parse NUL-terminated UTF-8. Comments and trailing commas are allowed.
 * NULL on error with a message in err. */
rv_json *rv_json_parse(const char *text, size_t len, char *err, size_t errsz);
void rv_json_free(rv_json *j);
const rv_json *rv_json_get(const rv_json *obj, const char *key); /* case-insensitive */
int rv_json_long(const rv_json *j, long *v);                    /* 0 ok, -1 not an integer */

/* ---------------------------------------------------------------- transforms (transform.c) */

typedef struct rv_xf rv_xf;
rv_xf *rv_xf_compile(const rv_json *spec, char *err, size_t errsz);
/* Apply to s[0..n). Result in out. 1 = ok, 0 = value cannot be transformed. */
int rv_xf_apply(const rv_xf *xf, const char *s, size_t n, rv_buf *out, int current_year);
void rv_xf_free(rv_xf *xf);

/* ---------------------------------------------------------------- config (config.c) */

#define RV_FAIL_CLEAR 1
#define RV_FAIL_DROP  2
#define RV_HDR_AUTO 0
#define RV_HDR_YES  1
#define RV_HDR_NO   2
#define RV_OUTHDR_NONE   0
#define RV_OUTHDR_INPUT  1
#define RV_OUTHDR_CONFIG 2
#define RV_DEDUPE_NONE 0
#define RV_DEDUPE_ROW  1
#define RV_DEDUPE_KEY  2

typedef struct {
    int seq;
    char *name;
    rv_re **res;
    size_t nre;
    int if_fail;
    rv_xf *xf;
    int validate_after_transform;
} rv_item;

typedef struct {
    rv_item **cols;      /* index seq-1; NULL where no item has that seq */
    size_t ncols;        /* fields expected per row                       */
    size_t nitems;
    int header;
    unsigned char delimiter; /* 0 = detect */
    char encoding[32];       /* "" = detect */
    int output_header;
    int crlf;
    int trim;
    int dedupe;
    int *dedupe_cols;        /* 0-based */
    size_t ndedupe_cols;
} rv_config;

/* Returns 0, or an RV_E_* code with res->detail set. */
int rv_config_load(const char *path, rv_config *cfg, rv_result *res);
int rv_config_parse(const char *text, size_t len, rv_config *cfg, char *err, size_t errsz);
void rv_config_free(rv_config *cfg);

/* ---------------------------------------------------------------- duplicates (dedup.c) */

typedef struct rv_dedup rv_dedup;
rv_dedup *rv_dedup_new(void);
/* Returns 0 if new (and remembers it), else the row number first seen. */
long rv_dedup_check(rv_dedup *d, const rv_record *r, const int *cols, size_t ncols, long row);
void rv_dedup_free(rv_dedup *d);

#endif
