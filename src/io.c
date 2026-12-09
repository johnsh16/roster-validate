/*
 * File access. Native module: paths are in the job's character set, so this
 * file has no #pragma convert. Data passes through as raw bytes.
 *
 * On IBM i:
 *  - files are opened without O_TEXTDATA, so the IFS does no conversion;
 *  - new files are created with O_CCSID 1208, so they are tagged UTF-8;
 *  - the temporary file replaces the target with Qp0lRenameUnlink, which
 *    (unlike rename() in ILE C) replaces an existing file atomically.
 */
#if !defined(__ILEC400__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/stat.h>
#ifdef __ILEC400__
#include <Qp0lstdi.h>
#endif
#include "rv.h"

#ifndef O_BINARY
#define O_BINARY 0
#endif

#define OUT_BUF 65536

struct rv_in {
    int fd;
};

struct rv_out {
    rv_sink *sink;  /* not NULL: bytes go to the sink, there is no file */
    int fd;
    char *tmp;
    char *final;
    char buf[OUT_BUF];
    size_t used;
    int err;
};

int rv_path_empty(const char *p)
{
    if (!p)
        return 1;
    while (*p == ' ')
        p++;
    return *p == 0;
}

int rv_path_none(const char *p)
{
    static const char kw[] = "*NONE"; /* job CCSID: this is a native module */
    size_t i;
    if (!p)
        return 0;
    while (*p == ' ')
        p++;
    for (i = 0; kw[i]; i++)
        if (toupper((unsigned char)p[i]) != (unsigned char)kw[i])
            return 0;
    p += i;
    while (*p == ' ')
        p++;
    return *p == 0;
}

int rv_in_open(const char *path, rv_in **in, int *err)
{
    struct stat st;
    int fd;
    *in = NULL;
    do {
        fd = open(path, O_RDONLY | O_BINARY);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        *err = errno;
        return -1;
    }
    if (fstat(fd, &st) != 0) {
        *err = errno;
        close(fd);
        return -1;
    }
    if (S_ISDIR(st.st_mode)) {
        *err = EISDIR;
        close(fd);
        return -1;
    }
    *in = (rv_in *)rv_malloc(sizeof **in);
    (*in)->fd = fd;
    return 0;
}

long rv_in_read(rv_in *in, unsigned char *buf, size_t n, int *err)
{
    long r;
    do {
        r = (long)read(in->fd, buf, n);
    } while (r < 0 && errno == EINTR);
    if (r < 0)
        *err = errno;
    return r;
}

int rv_in_rewind(rv_in *in, int *err)
{
    if (lseek(in->fd, 0, SEEK_SET) == (off_t)-1) {
        *err = errno;
        return -1;
    }
    return 0;
}

void rv_in_close(rv_in *in)
{
    if (in) {
        close(in->fd);
        free(in);
    }
}

int rv_read_file(const char *path, size_t max, char **data, size_t *len, int *err)
{
    rv_in *in;
    rv_buf b;
    unsigned char chunk[8192];
    long r;
    *data = NULL;
    *len = 0;
    if (rv_in_open(path, &in, err) != 0)
        return -1;
    rv_buf_init(&b);
    for (;;) {
        r = rv_in_read(in, chunk, sizeof chunk, err);
        if (r < 0) {
            rv_buf_free(&b);
            rv_in_close(in);
            return -1;
        }
        if (r == 0)
            break;
        if (b.len + (size_t)r > max) {
            rv_buf_free(&b);
            rv_in_close(in);
            *err = EFBIG;
            return -1;
        }
        rv_buf_put(&b, (const char *)chunk, (size_t)r);
    }
    rv_in_close(in);
    rv_buf_cstr(&b);
    *data = b.p;
    *len = b.len;
    return 0;
}

int rv_same_file(const char *a, const char *b)
{
    struct stat sa, sb;
    if (rv_path_empty(a) || rv_path_empty(b))
        return 0;
    if (strcmp(a, b) == 0)
        return 1;
    if (stat(a, &sa) != 0 || stat(b, &sb) != 0)
        return 0;
    return sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino;
}

int rv_out_create(const char *final_path, const char *copy_mode_from, rv_out **out, int *err)
{
    rv_out *o;
    size_t n = strlen(final_path);
    int attempt, fd = -1;
    mode_t mode = S_IRUSR | S_IWUSR | S_IRGRP | S_IWGRP | S_IROTH | S_IWOTH; /* umask applies */
    struct stat st;

    *out = NULL;
    if (copy_mode_from && stat(copy_mode_from, &st) == 0)
        mode = st.st_mode & 0777;

    o = (rv_out *)rv_malloc(sizeof *o);
    o->sink = NULL;
    o->final = rv_memdup(final_path, n);
    o->tmp = (char *)rv_malloc(n + 48);
    o->used = 0;
    o->err = 0;
    for (attempt = 0; attempt < 100; attempt++) {
        sprintf(o->tmp, "%s.%ld.%d.tmp", final_path, (long)getpid(), attempt);
#ifdef __ILEC400__
        fd = open(o->tmp, O_WRONLY | O_CREAT | O_EXCL | O_TRUNC | O_CCSID, mode, 1208);
#else
        fd = open(o->tmp, O_WRONLY | O_CREAT | O_EXCL | O_TRUNC | O_BINARY, mode);
#endif
        if (fd >= 0 || errno != EEXIST)
            break;
    }
    if (fd < 0) {
        *err = errno;
        free(o->tmp);
        free(o->final);
        free(o);
        return -1;
    }
    if (copy_mode_from)
        (void)fchmod(fd, mode); /* best effort: keep the input's permissions */
    o->fd = fd;
    *out = o;
    return 0;
}

void rv_out_from_sink(rv_sink *s, rv_out **out)
{
    rv_out *o = (rv_out *)rv_malloc(sizeof *o);
    o->sink = s;
    o->fd = -1;
    o->tmp = NULL;
    o->final = NULL;
    o->used = 0;
    o->err = 0;
    *out = o;
}

static void flush_buf(rv_out *o)
{
    size_t done = 0;
    long w;
    if (o->sink) {
        if (!o->err && o->used)
            o->err = o->sink->write(o->sink->ctx, o->buf, o->used);
        o->used = 0;
        return;
    }
    while (!o->err && done < o->used) {
        w = (long)write(o->fd, o->buf + done, o->used - done);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            o->err = errno ? errno : EIO;
        } else if (w == 0) {
            o->err = EIO;
        } else {
            done += (size_t)w;
        }
    }
    o->used = 0;
}

void rv_out_write(rv_out *o, const char *p, size_t n)
{
    size_t k;
    while (n && !o->err) {
        if (o->used == OUT_BUF)
            flush_buf(o);
        k = OUT_BUF - o->used;
        if (k > n)
            k = n;
        memcpy(o->buf + o->used, p, k);
        o->used += k;
        p += k;
        n -= k;
    }
}

int rv_out_error(rv_out *o)
{
    return o->err;
}

static void out_free(rv_out *o)
{
    free(o->tmp);
    free(o->final);
    free(o);
}

int rv_out_commit(rv_out *o, int *err)
{
    int rc;
    flush_buf(o);
    if (o->sink) {
        if (o->err) {
            *err = o->err;
            o->sink->abort(o->sink->ctx);
            free(o);
            return -1;
        }
        rc = o->sink->commit(o->sink->ctx, err);
        free(o);
        return rc;
    }
    if (!o->err && fsync(o->fd) != 0 && errno != EINVAL)
        o->err = errno;
    if (close(o->fd) != 0 && !o->err)
        o->err = errno;
    if (o->err) {
        *err = o->err;
        unlink(o->tmp);
        out_free(o);
        return -1;
    }
#ifdef __ILEC400__
    rc = Qp0lRenameUnlink(o->tmp, o->final);
#else
    rc = rename(o->tmp, o->final);
#endif
    if (rc != 0) {
        *err = errno;
        unlink(o->tmp);
        out_free(o);
        return -1;
    }
    out_free(o);
    return 0;
}

void rv_out_abort(rv_out *o)
{
    if (!o)
        return;
    if (o->sink) {
        o->sink->abort(o->sink->ctx);
        free(o);
        return;
    }
    close(o->fd);
    unlink(o->tmp);
    out_free(o);
}
