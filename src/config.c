/*
 * Config file loading. Data module. Format: docs/CONFIG.md.
 *
 * {
 *   "options": { ... },                       (optional)
 *   "columns": [
 *     { "sequence": 1, "name": "Member ID", "regex": "^[A-Z0-9]{6,12}$", "ifFail": "dropRow" },
 *     { "sequence": 6, "name": "DOB", "regex": ["^\\d{4}-\\d{2}-\\d{2}$"], "ifFail": "clearColumn",
 *       "transform": {"name": "date"} }
 *   ]
 * }
 * A bare array of items is accepted as well.
 */
#include <stdlib.h>
#include <string.h>
#include "rv.h"
#ifdef __ILEC400__
#pragma convert(819)
#endif

#define MAX_CONFIG (16UL * 1024 * 1024)
#define MAX_COLUMNS 2000

static void msg(char *err, size_t errsz, rv_buf *m)
{
    size_t n = m->len < errsz - 1 ? m->len : errsz - 1;
    memcpy(err, m->p, n);
    err[n] = 0;
    rv_buf_free(m);
}

/* "column N (name): text" */
static void item_err(char *err, size_t errsz, long seq, const char *name, const char *a, const char *b)
{
    rv_buf m;
    rv_buf_init(&m);
    rv_buf_puts(&m, "config: ");
    if (seq > 0) {
        rv_buf_puts(&m, "column ");
        rv_buf_putl(&m, seq);
        if (name) {
            rv_buf_puts(&m, " (");
            rv_buf_puts(&m, name);
            rv_buf_putc(&m, ')');
        }
        rv_buf_puts(&m, ": ");
    }
    rv_buf_puts(&m, a);
    if (b)
        rv_buf_puts(&m, b);
    msg(err, errsz, &m);
}

static const rv_json *get_any(const rv_json *o, const char *const *keys)
{
    const rv_json *v;
    for (; *keys; keys++)
        if ((v = rv_json_get(o, *keys)) != NULL)
            return v;
    return NULL;
}

static void free_item(rv_item *it)
{
    size_t i;
    if (!it)
        return;
    free(it->name);
    for (i = 0; i < it->nre; i++)
        rv_re_free(it->res[i]);
    free(it->res);
    rv_xf_free(it->xf);
    free(it);
}

void rv_config_free(rv_config *cfg)
{
    size_t i;
    if (cfg->cols)
        for (i = 0; i < cfg->ncols; i++)
            free_item(cfg->cols[i]);
    free(cfg->cols);
    free(cfg->dedupe_cols);
    memset(cfg, 0, sizeof *cfg);
}

static int parse_item(const rv_json *o, size_t index, rv_item **out, char *err, size_t errsz)
{
    static const char *const SEQ[] = {"sequence", "seq", "sequenceNumber", "sequence_number", "index", "position", NULL};
    static const char *const RE[] = {"regex", "regexes", "regexp", "pattern", "patterns", NULL};
    static const char *const FAIL[] = {"ifFail", "if_fail", "onFail", NULL};
    static const char *const XF[] = {"transform", "transforms", NULL};
    const rv_json *v, *re;
    rv_item *it;
    long seq;
    size_t i;
    char rerr[200];

    *out = NULL;
    if (o->type != RV_J_OBJ) {
        item_err(err, errsz, 0, NULL, "every column must be an object {...}", NULL);
        return -1;
    }
    v = get_any(o, SEQ);
    if (!v) {
        seq = (long)index + 1; /* position in the list */
    } else if (rv_json_long(v, &seq) != 0 || seq < 1 || seq > MAX_COLUMNS) {
        rv_buf m;
        rv_buf_init(&m);
        rv_buf_puts(&m, "config: item ");
        rv_buf_putl(&m, (long)index + 1);
        rv_buf_puts(&m, " (line ");
        rv_buf_putl(&m, v->line);
        rv_buf_puts(&m, "): sequence must be a whole number from 1 to 2000");
        msg(err, errsz, &m);
        return -1;
    }
    it = (rv_item *)rv_calloc(1, sizeof *it);
    it->seq = (int)seq;
    v = rv_json_get(o, "name");
    if (v && v->type == RV_J_STR && v->slen) {
        it->name = rv_memdup(v->s, v->slen);
    } else {
        rv_buf m;
        rv_buf_init(&m);
        rv_buf_puts(&m, "Column ");
        rv_buf_putl(&m, seq);
        it->name = rv_memdup(m.p, m.len);
        rv_buf_free(&m);
    }

    v = get_any(o, FAIL);
    if (!v || v->type != RV_J_STR) {
        item_err(err, errsz, seq, it->name, "ifFail is missing; use \"clearColumn\" or \"dropRow\"", NULL);
        free_item(it);
        return -1;
    }
    if (rv_ieq(v->s, v->slen, "clearColumn"))
        it->if_fail = RV_FAIL_CLEAR;
    else if (rv_ieq(v->s, v->slen, "dropRow"))
        it->if_fail = RV_FAIL_DROP;
    else {
        item_err(err, errsz, seq, it->name, "ifFail must be \"clearColumn\" or \"dropRow\", not ", v->s);
        free_item(it);
        return -1;
    }

    re = get_any(o, RE);
    if (re && re->type != RV_J_NULL) {
        size_t n = re->type == RV_J_ARR ? re->n : 1;
        it->res = (rv_re **)rv_calloc(n, sizeof *it->res);
        for (i = 0; i < n; i++) {
            const rv_json *r = re->type == RV_J_ARR ? re->items[i] : re;
            if (r->type != RV_J_STR) {
                item_err(err, errsz, seq, it->name, "regex must be a string or an array of strings", NULL);
                free_item(it);
                return -1;
            }
            it->res[i] = rv_re_compile_literal(r->s, r->slen, rerr, sizeof rerr);
            if (!it->res[i]) {
                rv_buf m;
                rv_buf_init(&m);
                rv_buf_puts(&m, "bad regex \"");
                rv_buf_put(&m, r->s, r->slen);
                rv_buf_puts(&m, "\": ");
                rv_buf_puts(&m, rerr);
                item_err(err, errsz, seq, it->name, rv_buf_cstr(&m), NULL);
                rv_buf_free(&m);
                free_item(it);
                return -1;
            }
            it->nre++;
        }
    }

    v = get_any(o, XF);
    if (v && v->type != RV_J_NULL && !(v->type == RV_J_STR && v->slen == 0)) {
        it->xf = rv_xf_compile(v, rerr, sizeof rerr);
        if (!it->xf) {
            item_err(err, errsz, seq, it->name, "transform: ", rerr);
            free_item(it);
            return -1;
        }
    }
    v = rv_json_get(o, "validateAfterTransform");
    it->validate_after_transform = v && v->type == RV_J_BOOL && v->b;
    *out = it;
    return 0;
}

static int parse_options(const rv_json *o, rv_config *cfg, char *err, size_t errsz)
{
    const rv_json *v;
    size_t i;
    long n;

    if (!o)
        return 0;
    if (o->type != RV_J_OBJ) {
        item_err(err, errsz, 0, NULL, "\"options\" must be an object", NULL);
        return -1;
    }
    if ((v = rv_json_get(o, "header")) != NULL) {
        if (v->type == RV_J_BOOL)
            cfg->header = v->b ? RV_HDR_YES : RV_HDR_NO;
        else if (v->type == RV_J_STR && rv_ieq(v->s, v->slen, "auto"))
            cfg->header = RV_HDR_AUTO;
        else {
            item_err(err, errsz, 0, NULL, "options.header must be true, false or \"auto\"", NULL);
            return -1;
        }
    }
    if ((v = rv_json_get(o, "delimiter")) != NULL) {
        if (v->type != RV_J_STR) {
            item_err(err, errsz, 0, NULL, "options.delimiter must be a string", NULL);
            return -1;
        }
        if (rv_ieq(v->s, v->slen, "auto") || v->slen == 0)
            cfg->delimiter = 0;
        else if (rv_ieq(v->s, v->slen, "tab") || (v->slen == 2 && v->s[0] == '\\' && v->s[1] == 't'))
            cfg->delimiter = 0x09;
        else if (rv_ieq(v->s, v->slen, "comma"))
            cfg->delimiter = ',';
        else if (rv_ieq(v->s, v->slen, "pipe"))
            cfg->delimiter = '|';
        else if (rv_ieq(v->s, v->slen, "semicolon"))
            cfg->delimiter = ';';
        else if (rv_ieq(v->s, v->slen, "space"))
            cfg->delimiter = ' ';
        else if (v->slen == 1 && (unsigned char)v->s[0] < 0x80 && v->s[0] != '"' &&
                 v->s[0] != 0x0A && v->s[0] != 0x0D)
            cfg->delimiter = (unsigned char)v->s[0];
        else {
            item_err(err, errsz, 0, NULL, "options.delimiter must be one ASCII character, \"tab\" or \"auto\"", NULL);
            return -1;
        }
    }
    if ((v = rv_json_get(o, "encoding")) != NULL) {
        if (v->type == RV_J_NUM || v->type == RV_J_STR) {
            if (v->slen >= sizeof cfg->encoding) {
                item_err(err, errsz, 0, NULL, "options.encoding is too long", NULL);
                return -1;
            }
            memcpy(cfg->encoding, v->s, v->slen);
            cfg->encoding[v->slen] = 0;
        }
    }
    if ((v = rv_json_get(o, "outputHeader")) != NULL) {
        if (v->type == RV_J_BOOL)
            cfg->output_header = v->b ? RV_OUTHDR_CONFIG : RV_OUTHDR_NONE;
        else if (v->type == RV_J_STR && rv_ieq(v->s, v->slen, "none"))
            cfg->output_header = RV_OUTHDR_NONE;
        else if (v->type == RV_J_STR && rv_ieq(v->s, v->slen, "input"))
            cfg->output_header = RV_OUTHDR_INPUT;
        else if (v->type == RV_J_STR && rv_ieq(v->s, v->slen, "config"))
            cfg->output_header = RV_OUTHDR_CONFIG;
        else {
            item_err(err, errsz, 0, NULL, "options.outputHeader must be \"none\", \"input\" or \"config\"", NULL);
            return -1;
        }
    }
    if ((v = rv_json_get(o, "lineEnding")) != NULL) {
        if (v->type == RV_J_STR && rv_ieq(v->s, v->slen, "lf"))
            cfg->crlf = 0;
        else if (v->type == RV_J_STR && rv_ieq(v->s, v->slen, "crlf"))
            cfg->crlf = 1;
        else {
            item_err(err, errsz, 0, NULL, "options.lineEnding must be \"crlf\" or \"lf\"", NULL);
            return -1;
        }
    }
    if ((v = rv_json_get(o, "trimFields")) != NULL && v->type == RV_J_BOOL)
        cfg->trim = v->b;
    if ((v = rv_json_get(o, "columns")) != NULL) {
        if (rv_json_long(v, &n) != 0 || n < 1 || n > MAX_COLUMNS) {
            item_err(err, errsz, 0, NULL, "options.columns must be a number from 1 to 2000", NULL);
            return -1;
        }
        if ((size_t)n < cfg->ncols) {
            item_err(err, errsz, 0, NULL, "options.columns is smaller than the highest sequence number", NULL);
            return -1;
        }
        cfg->cols = (rv_item **)rv_realloc(cfg->cols, (size_t)n * sizeof *cfg->cols);
        for (i = cfg->ncols; i < (size_t)n; i++)
            cfg->cols[i] = NULL;
        cfg->ncols = (size_t)n;
    }
    if ((v = rv_json_get(o, "dedupe")) != NULL) {
        if (v->type == RV_J_BOOL) {
            cfg->dedupe = v->b ? RV_DEDUPE_ROW : RV_DEDUPE_NONE;
        } else if (v->type == RV_J_STR && rv_ieq(v->s, v->slen, "row")) {
            cfg->dedupe = RV_DEDUPE_ROW;
        } else if (v->type == RV_J_STR && rv_ieq(v->s, v->slen, "none")) {
            cfg->dedupe = RV_DEDUPE_NONE;
        } else if (v->type == RV_J_ARR && v->n > 0) {
            cfg->dedupe = RV_DEDUPE_KEY;
            cfg->dedupe_cols = (int *)rv_calloc(v->n, sizeof(int));
            for (i = 0; i < v->n; i++) {
                if (rv_json_long(v->items[i], &n) != 0 || n < 1) {
                    item_err(err, errsz, 0, NULL, "options.dedupe: list the sequence numbers of the key columns, e.g. [1, 6]", NULL);
                    return -1;
                }
                cfg->dedupe_cols[i] = (int)n - 1;
            }
            cfg->ndedupe_cols = v->n;
        } else {
            item_err(err, errsz, 0, NULL, "options.dedupe must be \"row\", \"none\", or a list of key sequence numbers", NULL);
            return -1;
        }
    }
    return 0;
}

int rv_config_parse(const char *text, size_t len, rv_config *cfg, char *err, size_t errsz)
{
    char jerr[300];
    rv_json *root;
    const rv_json *items, *opts = NULL;
    rv_item *it;
    size_t i, maxseq = 0;

    memset(cfg, 0, sizeof *cfg);
    cfg->header = RV_HDR_AUTO;
    cfg->output_header = RV_OUTHDR_NONE;
    cfg->crlf = 1;
    cfg->trim = 1;
    cfg->dedupe = RV_DEDUPE_ROW;

    root = rv_json_parse(text, len, jerr, sizeof jerr);
    if (!root) {
        item_err(err, errsz, 0, NULL, "not valid JSON: ", jerr);
        return -1;
    }
    if (root->type == RV_J_ARR) {
        items = root;
    } else if (root->type == RV_J_OBJ) {
        items = rv_json_get(root, "columns");
        if (!items)
            items = rv_json_get(root, "items");
        if (!items)
            items = rv_json_get(root, "fields");
        opts = rv_json_get(root, "options");
    } else {
        items = NULL;
    }
    if (!items || items->type != RV_J_ARR || items->n == 0) {
        item_err(err, errsz, 0, NULL, "expected a list of columns: [ {...}, ... ] or {\"columns\": [ ... ]}", NULL);
        rv_json_free(root);
        return -1;
    }
    for (i = 0; i < items->n; i++) {
        long s;
        const rv_json *sv = rv_json_get(items->items[i], "sequence");
        if (!sv)
            sv = rv_json_get(items->items[i], "seq");
        s = (long)i + 1;
        if (sv)
            (void)rv_json_long(sv, &s);
        if (s > 0 && s <= MAX_COLUMNS && (size_t)s > maxseq)
            maxseq = (size_t)s;
    }
    if (maxseq < items->n)
        maxseq = items->n;
    cfg->cols = (rv_item **)rv_calloc(maxseq > MAX_COLUMNS ? MAX_COLUMNS : maxseq, sizeof *cfg->cols);
    cfg->ncols = maxseq > MAX_COLUMNS ? MAX_COLUMNS : maxseq;
    for (i = 0; i < items->n; i++) {
        if (parse_item(items->items[i], i, &it, err, errsz) != 0) {
            rv_json_free(root);
            rv_config_free(cfg);
            return -1;
        }
        if ((size_t)it->seq > cfg->ncols || cfg->cols[it->seq - 1]) {
            item_err(err, errsz, it->seq, it->name, "another column has the same sequence number", NULL);
            free_item(it);
            rv_json_free(root);
            rv_config_free(cfg);
            return -1;
        }
        cfg->cols[it->seq - 1] = it;
        cfg->nitems++;
    }
    /* The row width is the highest sequence number. */
    while (cfg->ncols > 0 && !cfg->cols[cfg->ncols - 1])
        cfg->ncols--;
    if (parse_options(opts, cfg, err, errsz) != 0) {
        rv_json_free(root);
        rv_config_free(cfg);
        return -1;
    }
    if (cfg->dedupe == RV_DEDUPE_KEY) {
        for (i = 0; i < cfg->ndedupe_cols; i++) {
            if ((size_t)cfg->dedupe_cols[i] >= cfg->ncols) {
                item_err(err, errsz, 0, NULL, "options.dedupe names a column beyond the last sequence number", NULL);
                rv_json_free(root);
                rv_config_free(cfg);
                return -1;
            }
        }
    }
    rv_json_free(root);
    return 0;
}

int rv_config_load(const char *path, rv_config *cfg, rv_result *res)
{
    char *raw, *text;
    size_t rawlen, len;
    char err[RV_DETAIL_MAX];

    if (rv_read_file(path, MAX_CONFIG, &raw, &rawlen, &res->sys_errno) != 0) {
        memcpy(res->detail, "cannot read the config file", 28);
        return RV_E_CONFIG_IO;
    }
    /* The config may have been saved in EBCDIC or UTF-16; decode to UTF-8. */
    if (rv_decode_buffer(raw, rawlen, &text, &len) != 0) {
        free(raw);
        memcpy(res->detail, "cannot read the config file", 28);
        return RV_E_CONFIG_IO;
    }
    free(raw);
    if (rv_config_parse(text, len, cfg, err, sizeof err) != 0) {
        free(text);
        memcpy(res->detail, err, strlen(err) + 1);
        return RV_E_CONFIG;
    }
    free(text);
    return 0;
}
