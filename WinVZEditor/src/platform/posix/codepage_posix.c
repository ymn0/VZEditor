/*
 * codepage_posix.c - Shift-JIS, EUC-JP and ISO-2022-JP through iconv,
 * which glibc and the BSD libcs provide. UTF-8 and UTF-16 are handled
 * portably in encoding.c; only these three need the platform.
 *
 * Windows substitutes '?' for characters the target encoding has no
 * room for; //TRANSLIT plus the fallback below does the same here, so a
 * file saved on either platform comes out the same.
 */
#include "platform.h"

#include <errno.h>
#include <iconv.h>
#include <stdlib.h>
#include <string.h>

static const char *iconv_name(Encoding enc)
{
    switch (enc) {
    case ENC_EUCJP: return "EUC-JP";
    case ENC_JIS:   return "ISO-2022-JP";
    default:        return "CP932";
    }
}

/* Runs a conversion into a growing buffer. On a character the target
 * cannot represent, writes `subst` and skips the input character rather
 * than giving up on the whole file. Returns a malloc'd buffer with
 * `pad` spare NUL bytes at the end, or NULL. */
static char *convert(const char *from, const char *to,
                     const char *in, size_t inlen,
                     char subst, size_t pad, size_t *out_len)
{
    iconv_t cd = iconv_open(to, from);
    if (cd == (iconv_t)-1) return NULL;

    size_t cap = inlen * 4 + 64;
    char *out = (char *)malloc(cap + pad);
    if (!out) { iconv_close(cd); return NULL; }

    char *inp = (char *)in;
    size_t inleft = inlen;
    size_t outused = 0;

    while (inleft > 0) {
        char *outp = out + outused;
        size_t outleft = cap - outused;
        size_t r = iconv(cd, &inp, &inleft, &outp, &outleft);
        outused = (size_t)(outp - out);

        if (r != (size_t)-1) break;
        if (errno == E2BIG) {
            size_t ncap = cap * 2;
            char *p = (char *)realloc(out, ncap + pad);
            if (!p) { free(out); iconv_close(cd); return NULL; }
            out = p;
            cap = ncap;
            continue;
        }
        if (errno == EILSEQ || errno == EINVAL) {
            /* Unconvertible or truncated: stand in for it and move on,
             * skipping one whole input character. */
            if (outused + 1 > cap) {
                char *p = (char *)realloc(out, cap * 2 + pad);
                if (!p) { free(out); iconv_close(cd); return NULL; }
                out = p;
                cap *= 2;
            }
            out[outused++] = subst;

            size_t skip = 1;
            unsigned char c = (unsigned char)*inp;
            if (strcmp(from, "UTF-8") == 0) {
                if ((c & 0xE0) == 0xC0) skip = 2;
                else if ((c & 0xF0) == 0xE0) skip = 3;
                else if ((c & 0xF8) == 0xF0) skip = 4;
            } else if (c >= 0x80) {
                skip = 2;
            }
            if (skip > inleft) skip = inleft;
            inp += skip;
            inleft -= skip;
            /* The state machine may be mid-sequence after a bad byte. */
            iconv(cd, NULL, NULL, NULL, NULL);
            continue;
        }
        break;
    }

    /* Flush any shift state - ISO-2022-JP has to return to ASCII. */
    for (;;) {
        char *outp = out + outused;
        size_t outleft = cap - outused;
        size_t r = iconv(cd, NULL, NULL, &outp, &outleft);
        outused = (size_t)(outp - out);
        if (r != (size_t)-1 || errno != E2BIG) break;
        char *p = (char *)realloc(out, cap * 2 + pad);
        if (!p) break;
        out = p;
        cap *= 2;
    }

    iconv_close(cd);
    for (size_t i = 0; i < pad; i++) out[outused + i] = 0;
    *out_len = outused;
    return out;
}

char *plat_mb_to_utf8(const unsigned char *data, size_t len, Encoding enc,
                      size_t *out_len)
{
    /* One trailing NUL, so the result is a C string like the Windows
     * backend's. */
    return convert(iconv_name(enc), "UTF-8", (const char *)data, len,
                   '?', 1, out_len);
}

unsigned char *plat_utf8_to_mb(const char *utf8, size_t len, Encoding enc,
                               size_t *out_len)
{
    return (unsigned char *)convert("UTF-8", iconv_name(enc), utf8, len,
                                    '?', 0, out_len);
}
