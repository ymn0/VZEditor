/*
 * encoding.c - character-set detection and conversion (Win32).
 * See encoding.h.
 */
#include "encoding.h"

#include <windows.h>
#include <stdlib.h>
#include <string.h>

#define CP_SJIS  932
#define CP_EUCJP 51932
#define CP_JIS   50221

/* Returns 1 if the whole buffer is well-formed UTF-8. An ASCII-only
 * file also passes, which is what we want: it is then read as UTF-8 and
 * saved back byte-identically either way. */
static int is_valid_utf8(const unsigned char *d, size_t len)
{
    size_t i = 0;
    while (i < len) {
        unsigned char c = d[i];
        size_t n;
        if (c < 0x80) { i++; continue; }
        else if ((c & 0xE0) == 0xC0) n = 2;
        else if ((c & 0xF0) == 0xE0) n = 3;
        else if ((c & 0xF8) == 0xF0) n = 4;
        else return 0;
        if (i + n > len) return 0;
        for (size_t k = 1; k < n; k++)
            if ((d[i + k] & 0xC0) != 0x80) return 0;
        /* Reject overlong forms and out-of-range codepoints. */
        if (n == 2 && (c & 0x1E) == 0) return 0;
        if (n == 3 && c == 0xE0 && (d[i + 1] & 0xE0) == 0x80) return 0;
        if (n == 4 && c == 0xF0 && (d[i + 1] & 0xF0) == 0x80) return 0;
        if (n == 4 && (c > 0xF4 || (c == 0xF4 && d[i + 1] > 0x8F))) return 0;
        i += n;
    }
    return 1;
}

/* ISO-2022-JP announces itself: the text is ASCII apart from escape
 * sequences that switch character set. */
static int looks_like_jis(const unsigned char *d, size_t len)
{
    int found = 0;
    for (size_t i = 0; i + 2 < len; i++) {
        if (d[i] != 0x1B) continue;
        if (d[i + 1] == '$' && (d[i + 2] == '@' || d[i + 2] == 'B')) found = 1;
        else if (d[i + 1] == '(' && (d[i + 2] == 'B' || d[i + 2] == 'J' ||
                                     d[i + 2] == 'I')) found = 1;
        else if (d[i + 1] == '$' && d[i + 2] == '(') found = 1;
        if (found) break;
    }
    if (!found) return 0;
    /* A high byte would mean it is not plain 7-bit JIS after all. */
    for (size_t i = 0; i < len; i++) if (d[i] & 0x80) return 0;
    return 1;
}

/* Shift-JIS and EUC-JP overlap, so neither can be recognised outright.
 * Parse the file as each and score it: a sequence that cannot occur in
 * one of them rules it out, and otherwise the encoding that explains
 * more of the double-byte runs wins. Returns -1 when impossible. */
static long score_sjis(const unsigned char *d, size_t len)
{
    long score = 0;
    for (size_t i = 0; i < len; i++) {
        unsigned c = d[i];
        if (c < 0x80) continue;
        if (c >= 0xA1 && c <= 0xDF) { score += 1; continue; }  /* half kana */
        if ((c >= 0x81 && c <= 0x9F) || (c >= 0xE0 && c <= 0xFC)) {
            if (i + 1 >= len) return -1;
            unsigned t = d[i + 1];
            if (t < 0x40 || t == 0x7F || t > 0xFC) return -1;
            score += 2;
            i++;
            continue;
        }
        return -1;
    }
    return score;
}

static long score_eucjp(const unsigned char *d, size_t len)
{
    long score = 0;
    for (size_t i = 0; i < len; i++) {
        unsigned c = d[i];
        if (c < 0x80) continue;
        if (c == 0x8E) {                       /* half-width kana */
            if (i + 1 >= len) return -1;
            if (d[i + 1] < 0xA1 || d[i + 1] > 0xDF) return -1;
            score += 2;
            i++;
            continue;
        }
        if (c == 0x8F) {                       /* JIS X 0212 */
            if (i + 2 >= len) return -1;
            if (d[i + 1] < 0xA1 || d[i + 1] > 0xFE) return -1;
            if (d[i + 2] < 0xA1 || d[i + 2] > 0xFE) return -1;
            score += 3;
            i += 2;
            continue;
        }
        if (c >= 0xA1 && c <= 0xFE) {
            if (i + 1 >= len) return -1;
            if (d[i + 1] < 0xA1 || d[i + 1] > 0xFE) return -1;
            score += 2;
            i++;
            continue;
        }
        return -1;
    }
    return score;
}

Encoding encoding_detect(const unsigned char *data, size_t len)
{
    if (len >= 3 && data[0] == 0xEF && data[1] == 0xBB && data[2] == 0xBF)
        return ENC_UTF8_BOM;
    if (len >= 2 && data[0] == 0xFF && data[1] == 0xFE) return ENC_UTF16LE;
    if (len >= 2 && data[0] == 0xFE && data[1] == 0xFF) return ENC_UTF16BE;
    if (looks_like_jis(data, len)) return ENC_JIS;
    if (is_valid_utf8(data, len)) return ENC_UTF8;

    long sj = score_sjis(data, len);
    long eu = score_eucjp(data, len);
    if (sj < 0 && eu < 0) return ENC_SJIS;   /* neither fits; CP932 is the
                                              * lenient choice */
    if (eu < 0) return ENC_SJIS;
    if (sj < 0) return ENC_EUCJP;
    /* Both parse. EUC-JP uses the 0xA1-0xFE range for both bytes, which
     * Shift-JIS reads as half-width kana followed by something else, so
     * a tie goes to Shift-JIS - the encoding VZ's own files use. */
    return (eu > sj) ? ENC_EUCJP : ENC_SJIS;
}

size_t encoding_bom_size(const unsigned char *data, size_t len, Encoding enc)
{
    if (enc == ENC_UTF8_BOM && len >= 3 &&
        data[0] == 0xEF && data[1] == 0xBB && data[2] == 0xBF)
        return 3;
    if ((enc == ENC_UTF16LE || enc == ENC_UTF16BE) && len >= 2 &&
        ((data[0] == 0xFF && data[1] == 0xFE) ||
         (data[0] == 0xFE && data[1] == 0xFF)))
        return 2;
    return 0;
}

/* Converts a UTF-16 code-unit array to a malloc'd UTF-8 string. */
static char *wide_to_utf8(const WCHAR *w, int wlen, size_t *out_len)
{
    int need = WideCharToMultiByte(CP_UTF8, 0, w, wlen, NULL, 0, NULL, NULL);
    if (need < 0) return NULL;
    char *out = (char *)malloc((size_t)need + 1);
    if (!out) return NULL;
    if (need > 0)
        WideCharToMultiByte(CP_UTF8, 0, w, wlen, out, need, NULL, NULL);
    out[need] = 0;
    *out_len = (size_t)need;
    return out;
}

char *encoding_to_utf8(const unsigned char *data, size_t len, Encoding enc,
                       size_t *out_len)
{
    if (enc == ENC_UTF8 || enc == ENC_UTF8_BOM) {
        char *out = (char *)malloc(len + 1);
        if (!out) return NULL;
        if (len) memcpy(out, data, len);
        out[len] = 0;
        *out_len = len;
        return out;
    }

    if (enc == ENC_UTF16LE || enc == ENC_UTF16BE) {
        size_t units = len / 2;
        WCHAR *w = (WCHAR *)malloc((units ? units : 1) * sizeof(WCHAR));
        if (!w) return NULL;
        for (size_t i = 0; i < units; i++) {
            unsigned lo = data[i * 2], hi = data[i * 2 + 1];
            w[i] = (enc == ENC_UTF16LE) ? (WCHAR)(lo | (hi << 8))
                                        : (WCHAR)(hi | (lo << 8));
        }
        char *out = wide_to_utf8(w, (int)units, out_len);
        free(w);
        return out;
    }

    /* Shift-JIS, EUC-JP or ISO-2022-JP, by code page. */
    UINT cp = (enc == ENC_EUCJP) ? CP_EUCJP : (enc == ENC_JIS) ? CP_JIS : CP_SJIS;
    int wlen = MultiByteToWideChar(cp, 0, (const char *)data, (int)len, NULL, 0);
    if (wlen < 0) return NULL;
    WCHAR *w = (WCHAR *)malloc((size_t)(wlen ? wlen : 1) * sizeof(WCHAR));
    if (!w) return NULL;
    if (wlen > 0)
        MultiByteToWideChar(cp, 0, (const char *)data, (int)len, w, wlen);
    char *out = wide_to_utf8(w, wlen, out_len);
    free(w);
    return out;
}

unsigned char *encoding_from_utf8(const char *utf8, size_t len, Encoding enc,
                                  size_t *out_len)
{
    if (enc == ENC_UTF8 || enc == ENC_UTF8_BOM) {
        size_t bom = (enc == ENC_UTF8_BOM) ? 3 : 0;
        unsigned char *out = (unsigned char *)malloc(len + bom + 1);
        if (!out) return NULL;
        if (bom) { out[0] = 0xEF; out[1] = 0xBB; out[2] = 0xBF; }
        if (len) memcpy(out + bom, utf8, len);
        *out_len = len + bom;
        return out;
    }

    int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8, (int)len, NULL, 0);
    if (wlen < 0) return NULL;
    WCHAR *w = (WCHAR *)malloc((size_t)(wlen ? wlen : 1) * sizeof(WCHAR));
    if (!w) return NULL;
    if (wlen > 0) MultiByteToWideChar(CP_UTF8, 0, utf8, (int)len, w, wlen);

    if (enc == ENC_UTF16LE || enc == ENC_UTF16BE) {
        size_t total = 2 + (size_t)wlen * 2;
        unsigned char *out = (unsigned char *)malloc(total);
        if (!out) { free(w); return NULL; }
        if (enc == ENC_UTF16LE) { out[0] = 0xFF; out[1] = 0xFE; }
        else { out[0] = 0xFE; out[1] = 0xFF; }
        for (int i = 0; i < wlen; i++) {
            unsigned v = (unsigned)w[i];
            if (enc == ENC_UTF16LE) {
                out[2 + i * 2] = (unsigned char)(v & 0xFF);
                out[2 + i * 2 + 1] = (unsigned char)(v >> 8);
            } else {
                out[2 + i * 2] = (unsigned char)(v >> 8);
                out[2 + i * 2 + 1] = (unsigned char)(v & 0xFF);
            }
        }
        free(w);
        *out_len = total;
        return out;
    }

    /* Characters the target encoding cannot represent become '?', which
     * is what the Windows conversion does by default. */
    UINT ocp = (enc == ENC_EUCJP) ? CP_EUCJP : (enc == ENC_JIS) ? CP_JIS : CP_SJIS;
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

const char *encoding_name(Encoding enc)
{
    switch (enc) {
    case ENC_UTF8:     return "UTF-8";
    case ENC_UTF8_BOM: return "UTF-8/BOM";
    case ENC_SJIS:     return "Shift-JIS";
    case ENC_EUCJP:    return "EUC-JP";
    case ENC_JIS:      return "ISO-2022-JP";
    case ENC_UTF16LE:  return "UTF-16LE";
    case ENC_UTF16BE:  return "UTF-16BE";
    }
    return "?";
}

int encoding_from_name(const char *name, Encoding *out)
{
    struct { const char *n; Encoding e; } tbl[] = {
        { "utf8",      ENC_UTF8 },
        { "utf-8",     ENC_UTF8 },
        { "utf8bom",   ENC_UTF8_BOM },
        { "utf-8/bom", ENC_UTF8_BOM },
        { "sjis",      ENC_SJIS },
        { "shift-jis", ENC_SJIS },
        { "shift_jis", ENC_SJIS },
        { "cp932",     ENC_SJIS },
        { "euc",       ENC_EUCJP },
        { "euc-jp",    ENC_EUCJP },
        { "eucjp",     ENC_EUCJP },
        { "jis",       ENC_JIS },
        { "iso-2022-jp", ENC_JIS },
        { "utf16",     ENC_UTF16LE },
        { "utf-16le",  ENC_UTF16LE },
        { "utf-16be",  ENC_UTF16BE },
    };
    for (size_t i = 0; i < sizeof(tbl) / sizeof(tbl[0]); i++) {
        if (_stricmp(name, tbl[i].n) == 0) { *out = tbl[i].e; return 1; }
    }
    return 0;
}
