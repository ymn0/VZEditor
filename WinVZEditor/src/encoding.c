/*
 * encoding.c - character-set detection and conversion (Win32).
 * See encoding.h.
 */
#include "encoding.h"

#include "platform.h"
#include <stdlib.h>
#include <string.h>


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
 * Parse the file as each: a sequence that cannot occur in one of them
 * rules it out. When both parse, what separates them is the shape of
 * the Shift-JIS reading - see encoding_detect below.
 *
 * Returns 0 when the buffer is not Shift-JIS at all; otherwise 1, with
 * the counts of half-width katakana and of double-byte characters. */
static int score_sjis(const unsigned char *d, size_t len,
                      long *half_kana, long *dbl)
{
    long kana = 0, two = 0;
    for (size_t i = 0; i < len; i++) {
        unsigned c = d[i];
        if (c < 0x80) continue;
        if (c >= 0xA1 && c <= 0xDF) { kana++; continue; }  /* half kana */
        if ((c >= 0x81 && c <= 0x9F) || (c >= 0xE0 && c <= 0xFC)) {
            if (i + 1 >= len) return 0;
            unsigned t = d[i + 1];
            if (t < 0x40 || t == 0x7F || t > 0xFC) return 0;
            two++;
            i++;
            continue;
        }
        return 0;
    }
    *half_kana = kana;
    *dbl = two;
    return 1;
}

/* 0 when the buffer is not EUC-JP; otherwise 1. */
static int score_eucjp(const unsigned char *d, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        unsigned c = d[i];
        if (c < 0x80) continue;
        if (c == 0x8E) {                       /* half-width kana */
            if (i + 1 >= len) return 0;
            if (d[i + 1] < 0xA1 || d[i + 1] > 0xDF) return 0;
            i++;
            continue;
        }
        if (c == 0x8F) {                       /* JIS X 0212 */
            if (i + 2 >= len) return 0;
            if (d[i + 1] < 0xA1 || d[i + 1] > 0xFE) return 0;
            if (d[i + 2] < 0xA1 || d[i + 2] > 0xFE) return 0;
            i += 2;
            continue;
        }
        if (c >= 0xA1 && c <= 0xFE) {
            if (i + 1 >= len) return 0;
            if (d[i + 1] < 0xA1 || d[i + 1] > 0xFE) return 0;
            i++;
            continue;
        }
        return 0;
    }
    return 1;
}

Encoding encoding_detect(const unsigned char *data, size_t len)
{
    if (len >= 3 && data[0] == 0xEF && data[1] == 0xBB && data[2] == 0xBF)
        return ENC_UTF8_BOM;
    if (len >= 2 && data[0] == 0xFF && data[1] == 0xFE) return ENC_UTF16LE;
    if (len >= 2 && data[0] == 0xFE && data[1] == 0xFF) return ENC_UTF16BE;
    if (looks_like_jis(data, len)) return ENC_JIS;
    if (is_valid_utf8(data, len)) return ENC_UTF8;

    long sj_kana = 0, sj_dbl = 0;
    int sj = score_sjis(data, len, &sj_kana, &sj_dbl);
    int eu = score_eucjp(data, len);

    if (!eu) return ENC_SJIS;    /* not EUC; CP932 is the lenient choice */
    if (!sj) return ENC_EUCJP;

    /* Both parse, which is common: EUC-JP puts both bytes in 0xA1-0xFE,
     * and Shift-JIS reads most of that range as half-width katakana. So
     * a Shift-JIS reading made mostly of half-width katakana is the
     * tell-tale of an EUC-JP file being read wrongly - real Japanese
     * text is overwhelmingly double-byte.
     *
     * A file that genuinely is nothing but half-width katakana is the
     * one case this gets wrong, and it cannot be told apart at the byte
     * level: those bytes are valid EUC-JP too. Ctrl+K E re-reads with a
     * chosen encoding, which is the way out. */
    if (sj_kana > sj_dbl) return ENC_EUCJP;
    return ENC_SJIS;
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

/* UTF-16 <-> UTF-8 is plain arithmetic, so it is done here rather than
 * asked of the platform. Only the Japanese legacy code pages go through
 * plat_mb_*. */
static char *utf16_to_utf8(const unsigned char *data, size_t len, int big,
                           size_t *out_len)
{
    size_t units = len / 2;
    /* Worst case is 3 bytes per unit; a surrogate pair is 2 units and 4
     * bytes, so this covers it. */
    char *out = (char *)malloc(units * 3 + 1);
    if (!out) return NULL;

    size_t o = 0;
    for (size_t i = 0; i < units; i++) {
        unsigned a = data[i * 2], b = data[i * 2 + 1];
        int u = big ? (int)((a << 8) | b) : (int)(a | (b << 8));
        if (u >= 0xD800 && u <= 0xDBFF && i + 1 < units) {
            unsigned c = data[i * 2 + 2], d = data[i * 2 + 3];
            int lo = big ? (int)((c << 8) | d) : (int)(c | (d << 8));
            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00);
                i++;
            }
        }
        o += (size_t)utf8_encode(u, out + o);
    }
    out[o] = 0;
    *out_len = o;
    return out;
}

static unsigned char *utf8_to_utf16(const char *utf8, size_t len, int big,
                                    size_t *out_len)
{
    /* One codepoint per byte at most, two UTF-16 units each, plus the
     * BOM. */
    unsigned char *out = (unsigned char *)malloc(2 + len * 4 + 2);
    if (!out) return NULL;

    size_t o = 0;
    if (big) { out[o++] = 0xFE; out[o++] = 0xFF; }
    else     { out[o++] = 0xFF; out[o++] = 0xFE; }

    for (size_t i = 0; i < len;) {
        int cp;
        int n = utf8_decode(utf8, len, i, &cp);
        if (n <= 0) break;
        i += (size_t)n;

        int units[2];
        int nu = 1;
        if (cp < 0x10000) {
            units[0] = cp;
        } else {
            cp -= 0x10000;
            units[0] = 0xD800 + (cp >> 10);
            units[1] = 0xDC00 + (cp & 0x3FF);
            nu = 2;
        }
        for (int k = 0; k < nu; k++) {
            if (big) {
                out[o++] = (unsigned char)(units[k] >> 8);
                out[o++] = (unsigned char)(units[k] & 0xFF);
            } else {
                out[o++] = (unsigned char)(units[k] & 0xFF);
                out[o++] = (unsigned char)(units[k] >> 8);
            }
        }
    }
    *out_len = o;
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

    if (enc == ENC_UTF16LE || enc == ENC_UTF16BE)
        return utf16_to_utf8(data, len, enc == ENC_UTF16BE, out_len);

    /* Shift-JIS, EUC-JP or ISO-2022-JP. */
    return plat_mb_to_utf8(data, len, enc, out_len);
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

    if (enc == ENC_UTF16LE || enc == ENC_UTF16BE)
        return utf8_to_utf16(utf8, len, enc == ENC_UTF16BE, out_len);

    /* Characters the target encoding cannot represent become '?'. */
    return plat_utf8_to_mb(utf8, len, enc, out_len);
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
        if (vz_stricmp(name, tbl[i].n) == 0) { *out = tbl[i].e; return 1; }
    }
    return 0;
}
