/*
 * codepage_win32.c - Shift-JIS, EUC-JP and ISO-2022-JP through the
 * Windows code-page tables. UTF-8 and UTF-16 are handled portably in
 * encoding.c; only these three need the platform.
 */
#include "platform.h"

#include <windows.h>
#include <stdlib.h>

#define CP_SJIS  932
#define CP_EUCJP 51932
#define CP_JIS   50221

static UINT codepage_of(Encoding enc)
{
    return (enc == ENC_EUCJP) ? CP_EUCJP : (enc == ENC_JIS) ? CP_JIS : CP_SJIS;
}

char *plat_mb_to_utf8(const unsigned char *data, size_t len, Encoding enc,
                      size_t *out_len)
{
    UINT cp = codepage_of(enc);
    int wlen = MultiByteToWideChar(cp, 0, (const char *)data, (int)len, NULL, 0);
    if (wlen < 0) return NULL;
    WCHAR *w = (WCHAR *)malloc((size_t)(wlen ? wlen : 1) * sizeof(WCHAR));
    if (!w) return NULL;
    if (wlen > 0)
        MultiByteToWideChar(cp, 0, (const char *)data, (int)len, w, wlen);

    int need = WideCharToMultiByte(CP_UTF8, 0, w, wlen, NULL, 0, NULL, NULL);
    if (need < 0) { free(w); return NULL; }
    char *out = (char *)malloc((size_t)need + 1);
    if (!out) { free(w); return NULL; }
    if (need > 0)
        WideCharToMultiByte(CP_UTF8, 0, w, wlen, out, need, NULL, NULL);
    out[need] = 0;
    free(w);
    *out_len = (size_t)need;
    return out;
}

unsigned char *plat_utf8_to_mb(const char *utf8, size_t len, Encoding enc,
                               size_t *out_len)
{
    int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8, (int)len, NULL, 0);
    if (wlen < 0) return NULL;
    WCHAR *w = (WCHAR *)malloc((size_t)(wlen ? wlen : 1) * sizeof(WCHAR));
    if (!w) return NULL;
    if (wlen > 0) MultiByteToWideChar(CP_UTF8, 0, utf8, (int)len, w, wlen);

    /* Characters the target encoding cannot represent become '?', which
     * is what the Windows conversion does by default. */
    UINT ocp = codepage_of(enc);
    int need = WideCharToMultiByte(ocp, 0, w, wlen, NULL, 0, NULL, NULL);
    if (need < 0) { free(w); return NULL; }
    unsigned char *out = (unsigned char *)malloc((size_t)(need ? need : 1));
    if (!out) { free(w); return NULL; }
    if (need > 0)
        WideCharToMultiByte(ocp, 0, w, wlen, (char *)out, need, NULL, NULL);
    free(w);
    *out_len = (size_t)need;
    return out;
}
