/*
 * The message returned to the caller, in the job's character set. Native
 * module: on IBM i the detail text (UTF-8) is converted with iconv to the
 * job CCSID, and strerror() text is already in the job CCSID.
 */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include "rv.h"
#ifdef __ILEC400__
#include <iconv.h>
#include <qtqiconv.h>
#endif

#ifdef __ILEC400__
/* UTF-8 -> job CCSID. Falls back to CCSID 37 for ASCII, '?' otherwise. */
static void to_job(const char *in, char *out, size_t outsz)
{
    QtqCode_T from, to;
    iconv_t cd;
    char *ip = (char *)in, *op = out;
    size_t il = strlen(in), ol = outsz - 1;
    size_t i, j;

    memset(&from, 0, sizeof from);
    memset(&to, 0, sizeof to);
    from.CCSID = 1208;
    to.CCSID = 0; /* the job's CCSID */
    cd = QtqIconvOpen(&to, &from);
    if (cd.return_value != -1) {
        size_t rc = iconv(cd, &ip, &il, &op, &ol);
        iconv_close(cd);
        if (rc != (size_t)-1 || il == 0) {
            *op = 0;
            return;
        }
    }
    /* Fallback: ASCII through the CCSID 37 table, reversed. */
    for (i = 0, j = 0; in[i] && j < outsz - 1; i++) {
        unsigned char c = (unsigned char)in[i];
        int k, found = -1;
        if (c >= 0x80) {
            while ((unsigned char)in[i + 1] >= 0x80 && ((unsigned char)in[i + 1] & 0xC0) == 0x80)
                i++;
            out[j++] = 0x6F; /* '?' in CCSID 37 */
            continue;
        }
        for (k = 0; k < 256; k++)
            if (rv_cp037[k] == c) {
                found = k;
                break;
            }
        out[j++] = (char)(found >= 0 ? found : 0x6F);
    }
    out[j] = 0;
}
#endif

void rv_message(const rv_result *res, char *out, size_t outsz)
{
    size_t n;
    if (!outsz)
        return;
#ifdef __ILEC400__
    to_job(res->detail, out, outsz);
#else
    n = strlen(res->detail);
    if (n >= outsz)
        n = outsz - 1;
    memcpy(out, res->detail, n);
    out[n] = 0;
#endif
    if (res->sys_errno) {
        const char *e = strerror(res->sys_errno);
        n = strlen(out);
        if (e && n + 3 < outsz) {
            strcpy(out + n, ": ");
            strncat(out, e, outsz - n - 3);
        }
    }
}
