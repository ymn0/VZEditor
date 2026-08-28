/*
 * strutil.c - minimal UTF-8 decoding and East-Asian-width helpers.
 *
 * VZ Editor's original audience worked mostly in Shift-JIS on PC-98 /
 * DOS/V hardware where every Japanese character occupied two half-width
 * columns.  The Windows console still draws full-width characters as two
 * cells, so callers need to know a codepoint's on-screen width even
 * though we now store text as UTF-8 internally.  This is a pragmatic
 * subset of the Unicode East Asian Width property, not the full table.
 */
#include "editor.h"

/* Tab stops. A tab is not a fixed-width character: it advances to the
 * next multiple of the tab column count (VZ's `ht` variable / `Ta`
 * option), so its width depends on where it starts. Everything that
 * measures a line has to walk it left to right for that reason. */
static int g_tab_width = 8;

void strutil_set_tab_width(int n)
{
    if (n > 0 && n <= 64) g_tab_width = n;
}

int strutil_tab_width(void) { return g_tab_width; }

int display_width_at(int cp, size_t col)
{
    if (cp == '\t') return g_tab_width - (int)(col % (size_t)g_tab_width);
    return codepoint_display_width(cp);
}

size_t utf8_next(const char *s, size_t len, size_t pos)
{
    if (pos >= len) return len;
    unsigned char c = (unsigned char)s[pos];
    size_t n = 1;
    if ((c & 0x80) == 0x00) n = 1;
    else if ((c & 0xE0) == 0xC0) n = 2;
    else if ((c & 0xF0) == 0xE0) n = 3;
    else if ((c & 0xF8) == 0xF0) n = 4;
    if (pos + n > len) n = len - pos;
    return pos + n;
}

size_t utf8_prev(const char *s, size_t len, size_t pos)
{
    if (pos == 0) return 0;
    size_t p = pos - 1;
    while (p > 0 && ((unsigned char)s[p] & 0xC0) == 0x80) p--;
    (void)len;
    return p;
}

int utf8_decode(const char *s, size_t len, size_t pos, int *cp_out)
{
    if (pos >= len) { *cp_out = 0; return 0; }
    unsigned char c = (unsigned char)s[pos];
    int cp;
    size_t n;
    if ((c & 0x80) == 0x00) { cp = c; n = 1; }
    else if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; n = 2; }
    else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; n = 3; }
    else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; n = 4; }
    else { *cp_out = c; return 1; }
    if (pos + n > len) { *cp_out = c; return 1; }
    for (size_t i = 1; i < n; i++) {
        unsigned char cc = (unsigned char)s[pos + i];
        if ((cc & 0xC0) != 0x80) { *cp_out = c; return 1; }
        cp = (cp << 6) | (cc & 0x3F);
    }
    *cp_out = cp;
    return (int)n;
}

int utf8_encode(int cp, char out[4])
{
    if (cp < 0) cp = 0xFFFD;
    if (cp <= 0x7F) {
        out[0] = (char)cp;
        return 1;
    } else if (cp <= 0x7FF) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    } else if (cp <= 0xFFFF) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    } else {
        out[0] = (char)(0xF0 | (cp >> 18));
        out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[3] = (char)(0x80 | (cp & 0x3F));
        return 4;
    }
}

/* Simplified East Asian Width: treats the common Japanese ranges
 * (Hiragana, Katakana, CJK Unified Ideographs, Fullwidth forms, common
 * symbol blocks) as width 2, control chars as width 0, everything else
 * as width 1. */
int codepoint_display_width(int cp)
{
    if (cp == 0) return 0;
    if (cp < 0x20) return 0;
    if (cp >= 0x1100 && cp <= 0x115F) return 2; /* Hangul Jamo */
    if (cp == 0x2329 || cp == 0x232A) return 2;
    if (cp >= 0x2E80 && cp <= 0xA4CF && cp != 0x303F) return 2; /* CJK etc */
    if (cp >= 0xAC00 && cp <= 0xD7A3) return 2; /* Hangul syllables */
    if (cp >= 0xF900 && cp <= 0xFAFF) return 2; /* CJK compat ideographs */
    if (cp >= 0xFE30 && cp <= 0xFE4F) return 2; /* CJK compat forms */
    if (cp >= 0xFF00 && cp <= 0xFF60) return 2; /* fullwidth forms */
    if (cp >= 0xFFE0 && cp <= 0xFFE6) return 2;
    if (cp >= 0x20000 && cp <= 0x3FFFD) return 2; /* CJK extensions */
    return 1;
}

size_t line_display_width(const Line *l)
{
    size_t w = 0, pos = 0;
    while (pos < l->len) {
        int cp;
        int n = utf8_decode(l->text, l->len, pos, &cp);
        if (n <= 0) break;
        w += (size_t)display_width_at(cp, w);
        pos += (size_t)n;
    }
    return w;
}

/* Converts a display column (0-based, in on-screen cells) to a byte
 * offset within the line, rounding down to the start of whichever
 * character occupies that cell. */
size_t utf8_col_to_byte(const Line *l, size_t col)
{
    size_t w = 0, pos = 0;
    while (pos < l->len) {
        int cp;
        int n = utf8_decode(l->text, l->len, pos, &cp);
        if (n <= 0) break;
        size_t cw = (size_t)display_width_at(cp, w);
        if (w + cw > col) return pos;
        w += cw;
        pos += (size_t)n;
    }
    return l->len;
}

size_t utf8_byte_to_col(const Line *l, size_t byte_pos)
{
    size_t w = 0, pos = 0;
    while (pos < byte_pos && pos < l->len) {
        int cp;
        int n = utf8_decode(l->text, l->len, pos, &cp);
        if (n <= 0) break;
        w += (size_t)display_width_at(cp, w);
        pos += (size_t)n;
    }
    return w;
}

/* Fullwidth <-> halfwidth for the ASCII range, used by the 全角／半角変換
 * command (Ctrl+K Z). Halfwidth katakana is deliberately left alone:
 * round-tripping it needs voiced-mark composition, which is more than
 * this command promises. */
int cp_to_halfwidth(int cp)
{
    if (cp == 0x3000) return ' ';                    /* ideographic space */
    if (cp >= 0xFF01 && cp <= 0xFF5E) return cp - 0xFF01 + '!';
    return cp;
}

int cp_to_fullwidth(int cp)
{
    if (cp == ' ') return 0x3000;
    if (cp >= '!' && cp <= '~') return cp - '!' + 0xFF01;
    return cp;
}
