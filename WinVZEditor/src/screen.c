/*
 * screen.c - Win32 console rendering.
 *
 * The screen is modelled as a grid of cells, each holding the codepoint
 * that starts there (or CELL_CONT for the second half of a full-width
 * character) plus an attribute. Output goes out as runs of equal
 * attribute via WriteConsoleW, and a shadow copy of the previous frame
 * means only rows that actually changed are redrawn.
 *
 * Tracking cells rather than UTF-16 units is what keeps Japanese text
 * aligned: the console advances two columns for a full-width character,
 * so the renderer must reserve the second column rather than emit a
 * padding space after it.
 */
#include "screen.h"

#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#define CELL_CONT (-1)   /* trailing half of a full-width character */

static HANDLE g_hOut;
static WORD g_attr_normal = FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE;
static WORD g_attr_reverse;
static WORD g_attr_dim;

#define CELL_MARKS 2     /* combining marks / selectors carried per cell */

/* Current frame and the shadow of what the console already shows. Marks
 * that attach to a base character (NFD voiced marks, SVS/IVS selectors)
 * ride along in g_mk so they reach the console in the same write and the
 * terminal composes them onto the base. */
static int *g_cp, *g_shadow_cp;
static int *g_mk, *g_shadow_mk;
static WORD *g_at, *g_shadow_at;
static int g_cols, g_rows, g_alloc;
static int g_shadow_valid;

static WORD reverse_of(WORD a)
{
    return (WORD)(((a & 0x0F) << 4) | ((a & 0xF0) >> 4));
}

void screen_init(void)
{
    g_hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    SetConsoleOutputCP(CP_UTF8);

    CONSOLE_SCREEN_BUFFER_INFO info;
    if (GetConsoleScreenBufferInfo(g_hOut, &info)) g_attr_normal = info.wAttributes;
    g_attr_reverse = reverse_of(g_attr_normal);
    g_attr_dim = (WORD)((g_attr_normal & 0xF0) | FOREGROUND_INTENSITY);

    CONSOLE_CURSOR_INFO ci;
    if (GetConsoleCursorInfo(g_hOut, &ci)) {
        ci.bVisible = TRUE;
        if (ci.dwSize == 0) ci.dwSize = 20;
        SetConsoleCursorInfo(g_hOut, &ci);
    }
    g_shadow_valid = 0;
}

void screen_shutdown(void)
{
    SetConsoleTextAttribute(g_hOut, g_attr_normal);
    free(g_cp); free(g_at); free(g_shadow_cp); free(g_shadow_at);
    free(g_mk); free(g_shadow_mk);
    g_cp = g_shadow_cp = g_mk = g_shadow_mk = NULL;
    g_at = g_shadow_at = NULL;
    g_alloc = 0;
}

/* Throws away the shadow so the next draw repaints every row. Used when
 * the console geometry changed underneath us. */
void screen_invalidate(void)
{
    g_shadow_valid = 0;
}

void screen_get_size(int *cols, int *rows)
{
    CONSOLE_SCREEN_BUFFER_INFO info;
    if (GetConsoleScreenBufferInfo(g_hOut, &info)) {
        *cols = info.srWindow.Right - info.srWindow.Left + 1;
        *rows = info.srWindow.Bottom - info.srWindow.Top + 1;
        if (*cols < 8) *cols = 8;
        if (*rows < 4) *rows = 4;
    } else {
        *cols = 80;
        *rows = 25;
    }
}

/* ---------------- grid helpers ---------------- */

static int grid_prepare(void)
{
    int cols, rows;
    screen_get_size(&cols, &rows);
    int need = cols * rows;
    if (need > g_alloc) {
        int *ncp = (int *)realloc(g_cp, (size_t)need * sizeof(int));
        WORD *nat = (WORD *)realloc(g_at, (size_t)need * sizeof(WORD));
        int *scp = (int *)realloc(g_shadow_cp, (size_t)need * sizeof(int));
        WORD *sat = (WORD *)realloc(g_shadow_at, (size_t)need * sizeof(WORD));
        int *nmk = (int *)realloc(g_mk, (size_t)need * CELL_MARKS * sizeof(int));
        int *smk = (int *)realloc(g_shadow_mk,
                                  (size_t)need * CELL_MARKS * sizeof(int));
        if (!ncp || !nat || !scp || !sat || !nmk || !smk) return 0;
        g_cp = ncp; g_at = nat; g_shadow_cp = scp; g_shadow_at = sat;
        g_mk = nmk; g_shadow_mk = smk;
        g_alloc = need;
        g_shadow_valid = 0;
    }
    if (cols != g_cols || rows != g_rows) g_shadow_valid = 0;
    g_cols = cols;
    g_rows = rows;
    for (int i = 0; i < need; i++) { g_cp[i] = ' '; g_at[i] = g_attr_normal; }
    memset(g_mk, 0, (size_t)need * CELL_MARKS * sizeof(int));
    return 1;
}

static void put_cell(int x, int y, int cp, WORD attr)
{
    if (x < 0 || y < 0 || x >= g_cols || y >= g_rows) return;
    int i = y * g_cols + x;
    g_cp[i] = cp;
    g_at[i] = attr;
    g_mk[i * CELL_MARKS] = 0;
    g_mk[i * CELL_MARKS + 1] = 0;
}

/* Attaches a combining mark or variation selector to the cell. */
static void put_mark(int x, int y, int cp)
{
    if (x < 0 || y < 0 || x >= g_cols || y >= g_rows) return;
    int i = (y * g_cols + x) * CELL_MARKS;
    for (int k = 0; k < CELL_MARKS; k++) {
        if (g_mk[i + k] == 0) { g_mk[i + k] = cp; return; }
    }
}

/* Writes UTF-8 text into the grid, clipped to `width` cells. Returns the
 * number of cells consumed. */
static int put_utf8(int x, int y, const char *s, size_t len, int width, WORD attr)
{
    int used = 0;
    size_t pos = 0;
    while (pos < len && used < width) {
        int cp;
        if (utf8_decode(s, len, pos, &cp) <= 0) break;
        size_t next = grapheme_next(s, len, pos);
        int w = display_width_at(cp, (size_t)used);
        if (w == 0) { pos = next; continue; }
        if (used + w > width) break; /* would straddle the edge */
        put_cell(x + used, y, cp, attr);
        if (w == 2) put_cell(x + used + 1, y, CELL_CONT, attr);
        for (size_t q = utf8_next(s, len, pos); q < next;) {
            int mcp;
            int mn = utf8_decode(s, len, q, &mcp);
            if (mn <= 0) break;
            put_mark(x + used, y, mcp);
            q += (size_t)mn;
        }
        used += w;
        pos = next;
    }
    return used;
}

static void fill_row(int x, int y, int width, int cp, WORD attr)
{
    for (int i = 0; i < width; i++) put_cell(x + i, y, cp, attr);
}

/* The box-drawing characters are East Asian Ambiguous: in a Japanese
 * font they take two cells and the frames come apart. When the user has
 * told us the terminal does that, draw the frames in ASCII instead. */
typedef struct { int h, v, tl, tr, bl, br; } FrameChars;

static FrameChars frame_chars(void)
{
    FrameChars f;
    if (strutil_ambiguous_wide()) {
        f.h = '-'; f.v = '|';
        f.tl = f.tr = f.bl = f.br = '+';
    } else {
        f.h = 0x2500; f.v = 0x2502;
        f.tl = 0x250C; f.tr = 0x2510; f.bl = 0x2514; f.br = 0x2518;
    }
    return f;
}

static int cp_to_utf16(int cp, WCHAR out[2])
{
    if (cp < 0x10000) { out[0] = (WCHAR)cp; return 1; }
    cp -= 0x10000;
    out[0] = (WCHAR)(0xD800 + (cp >> 10));
    out[1] = (WCHAR)(0xDC00 + (cp & 0x3FF));
    return 2;
}

/* Pushes the grid to the console, one changed row at a time. */
static void grid_flush(void)
{
    WCHAR *buf = (WCHAR *)malloc((size_t)(g_cols * 2 * (CELL_MARKS + 1) + 2) *
                                 sizeof(WCHAR));
    if (!buf) return;

    for (int y = 0; y < g_rows; y++) {
        const int *cp = &g_cp[y * g_cols];
        const WORD *at = &g_at[y * g_cols];
        const int *mk = &g_mk[y * g_cols * CELL_MARKS];
        if (g_shadow_valid) {
            const int *scp = &g_shadow_cp[y * g_cols];
            const WORD *sat = &g_shadow_at[y * g_cols];
            const int *smk = &g_shadow_mk[y * g_cols * CELL_MARKS];
            if (memcmp(cp, scp, (size_t)g_cols * sizeof(int)) == 0 &&
                memcmp(at, sat, (size_t)g_cols * sizeof(WORD)) == 0 &&
                memcmp(mk, smk, (size_t)g_cols * CELL_MARKS * sizeof(int)) == 0)
                continue;
        }

        int x = 0;
        while (x < g_cols) {
            WORD attr = at[x];
            int start = x;
            size_t n = 0;
            while (x < g_cols && at[x] == attr) {
                if (cp[x] != CELL_CONT) {
                    WCHAR enc[2];
                    int en = cp_to_utf16(cp[x], enc);
                    buf[n++] = enc[0];
                    if (en == 2) buf[n++] = enc[1];
                    for (int k = 0; k < CELL_MARKS; k++) {
                        int m = mk[x * CELL_MARKS + k];
                        if (!m) break;
                        en = cp_to_utf16(m, enc);
                        buf[n++] = enc[0];
                        if (en == 2) buf[n++] = enc[1];
                    }
                }
                x++;
            }
            COORD pos = { (SHORT)start, (SHORT)y };
            SetConsoleCursorPosition(g_hOut, pos);
            SetConsoleTextAttribute(g_hOut, attr);
            DWORD written;
            if (n) WriteConsoleW(g_hOut, buf, (DWORD)n, &written, NULL);
        }
    }

    SetConsoleTextAttribute(g_hOut, g_attr_normal);
    memcpy(g_shadow_cp, g_cp, (size_t)(g_cols * g_rows) * sizeof(int));
    memcpy(g_shadow_at, g_at, (size_t)(g_cols * g_rows) * sizeof(WORD));
    memcpy(g_shadow_mk, g_mk,
           (size_t)(g_cols * g_rows) * CELL_MARKS * sizeof(int));
    g_shadow_valid = 1;
    free(buf);
}

/* ---------------- pane rendering ---------------- */

/* Is display column `col` of line `li` inside the block? */
static int in_block(TextBuffer *t, size_t li, size_t col, size_t byte_pos)
{
    size_t l0, l1, c0, c1;
    BlockMode m;
    if (!text_block_range(t, &l0, &l1, &c0, &c1, &m)) return 0;
    if (li < l0 || li > l1) return 0;

    if (m == BLOCK_RECT) return col >= c0 && col < c1;
    if (m == BLOCK_LINE) return 1;
    /* BLOCK_CHAR */
    if (l0 == l1) return byte_pos >= c0 && byte_pos < c1;
    if (li == l0) return byte_pos >= c0;
    if (li == l1) return byte_pos < c1;
    return 1;
}

static void render_pane(Editor *ed, TextBuffer *t, int x, int y, int w, int h,
                        int focused)
{
    if (w <= 0 || h <= 0) return;
    /* Each pane measures columns with its own file's tab stops. */
    text_apply_tab_width(t);
    text_ensure_visible(t, h, w);

    for (int r = 0; r < h; r++) {
        size_t li = t->top_line + (size_t)r;
        if (li >= t->buf.count) {
            /* Past the end of the text. */
            fill_row(x, y + r, w, ' ', g_attr_normal);
            put_cell(x, y + r, '~', g_attr_dim);
            continue;
        }
        Line *l = &t->buf.lines[li];

        int cell = 0;
        size_t col = 0, pos = 0;
        while (cell < w) {
            if (pos >= l->len) {
                /* Blank padding, still highlighted for a line block. */
                WORD a = in_block(t, li, col, pos) && ed->split == SPLIT_NONE
                         ? g_attr_reverse : g_attr_normal;
                /* Only line blocks extend past the text. */
                size_t bl0, bl1, bc0, bc1;
                BlockMode bm;
                if (!(text_block_range(t, &bl0, &bl1, &bc0, &bc1, &bm) &&
                      bm == BLOCK_LINE && li >= bl0 && li <= bl1))
                    a = g_attr_normal;
                put_cell(x + cell, y + r, ' ', a);
                cell++;
                col++;
                continue;
            }
            int cp;
            if (utf8_decode(l->text, l->len, pos, &cp) <= 0) break;
            /* One grapheme cluster at a time: a base character plus any
             * combining marks or variation selectors, which must stay
             * with it both on screen and under the cursor. */
            size_t next = grapheme_next(l->text, l->len, pos);
            /* A tab spans however many cells the next tab stop is away,
             * so its width has to be measured from the column it starts
             * at - the same rule the column arithmetic uses. */
            int cw = display_width_at(cp, col);
            if (cw == 0) { pos = next; continue; }

            if (col + (size_t)cw <= t->left_col) {
                col += (size_t)cw;
                pos = next;
                continue;
            }
            WORD a = in_block(t, li, col, pos) ? g_attr_reverse : g_attr_normal;

            if (col < t->left_col) {
                /* Straddles the left edge: show the visible remainder as
                 * blanks rather than half a character. */
                int shown = (int)(col + (size_t)cw - t->left_col);
                while (shown-- > 0 && cell < w) put_cell(x + cell++, y + r, ' ', a);
                col += (size_t)cw;
                pos = next;
                continue;
            }
            if (cell + cw > w) { put_cell(x + cell, y + r, ' ', a); cell++; break; }

            if (cp == '\t') {
                for (int k = 0; k < cw; k++) put_cell(x + cell + k, y + r, ' ', a);
            } else if (cp < 0x20 || cp == 0x7F) {
                /* Stray control bytes are shown as ^X so they cannot hide
                 * in the file unnoticed. */
                put_cell(x + cell, y + r, '^', a);
                put_cell(x + cell + 1, y + r,
                         (cp == 0x7F) ? '?' : ('@' + cp), a);
            } else {
                put_cell(x + cell, y + r, cp, a);
                if (cw == 2) put_cell(x + cell + 1, y + r, CELL_CONT, a);
                /* Hand the marks to the same cell so the terminal
                 * composes them onto the base character. */
                for (size_t q = utf8_next(l->text, l->len, pos); q < next;) {
                    int mcp;
                    int mn = utf8_decode(l->text, l->len, q, &mcp);
                    if (mn <= 0) break;
                    put_mark(x + cell, y + r, mcp);
                    q += (size_t)mn;
                }
            }
            cell += cw;
            col += (size_t)cw;
            pos = next;
        }
    }
    (void)focused;
}

/* "1 *name  ENC" for a pane title / the status line. */
static void format_title(Editor *ed, TextBuffer *t, char *out, size_t outsz)
{
    int num = (int)(t - ed->texts) + 1;
    snprintf(out, outsz, "%d %s%s%s", num,
             t->readonly ? "R" : (t->modified ? "*" : " "),
             t->has_filename ? t->filename : "(no name)",
             "");
}

void screen_render(Editor *ed)
{
    if (!grid_prepare()) return;

    int text_rows = g_rows - 1;
    TextBuffer *act = editor_active(ed);
    TextBuffer *oth = editor_pane_other(ed);

    int cur_x = 0, cur_y = 0;

    if (!oth || ed->split == SPLIT_NONE) {
        render_pane(ed, act, 0, 0, g_cols, text_rows, 1);
    } else if (ed->split == SPLIT_H) {
        int div = ed->split_pos > 0 ? ed->split_pos : text_rows / 2;
        if (div < 1) div = 1;
        if (div > text_rows - 2) div = text_rows - 2;

        render_pane(ed, act, 0, 0, g_cols, div, 1);

        char title[PATH_MAX_LEN + 32];
        format_title(ed, oth, title, sizeof(title));
        fill_row(0, div, g_cols, frame_chars().h, g_attr_dim); /* rule */
        put_utf8(1, div, title, strlen(title),
                 g_cols - 2 < 0 ? 0 : g_cols - 2, g_attr_dim);

        render_pane(ed, oth, 0, div + 1, g_cols, text_rows - div - 1, 0);

    } else { /* SPLIT_V */
        int div = ed->split_pos > 0 ? ed->split_pos : g_cols / 2;
        if (div < 4) div = 4;
        if (div > g_cols - 5) div = g_cols - 5;

        render_pane(ed, act, 0, 0, div, text_rows, 1);
        for (int r = 0; r < text_rows; r++)
            put_cell(div, r, frame_chars().v, g_attr_dim);
        render_pane(ed, oth, div + 1, 0, g_cols - div - 1, text_rows, 0);

    }

    /* Drawing the other pane left strutil.c on that file's tab width;
     * everything below is about the focused one. */
    text_apply_tab_width(act);
    cur_x = (int)(utf8_byte_to_col(&act->buf.lines[act->cur_line], act->cur_col)
                  - act->left_col);
    cur_y = (int)(act->cur_line - act->top_line);
    /* ---- status line ---- */
    char left[PATH_MAX_LEN + 128];
    char title[PATH_MAX_LEN + 32];
    format_title(ed, act, title, sizeof(title));

    const char *pmode = (ed->paging == PAGING_SEARCH) ? "S" :
                        (ed->paging == PAGING_PAGE) ? "P" : "C";
    char tabs[16] = "";
    if (act->tab_width != 8) snprintf(tabs, sizeof(tabs), " T%d", act->tab_width);
    const char *blk = "";
    {
        size_t l0, l1, c0, c1;
        BlockMode bm;
        if (text_block_range(act, &l0, &l1, &c0, &c1, &bm))
            blk = (bm == BLOCK_RECT) ? "[#]" : "[B]";
    }

    snprintf(left, sizeof(left), " %s  %zu:%zu  %s %s%s%s%s%s",
             title,
             act->cur_line + 1,
             utf8_byte_to_col(&act->buf.lines[act->cur_line], act->cur_col) + 1,
             pmode,
             ed->insert_mode ? "INS" : "OVR",
             blk,
             tabs,
             ed->recording ? " m" : "",
             ed->search_regex ? " RX" : "");

    fill_row(0, g_rows - 1, g_cols, ' ', g_attr_reverse);
    int used = put_utf8(0, g_rows - 1, left, strlen(left), g_cols, g_attr_reverse);

    if (ed->status_msg[0] && used + 2 < g_cols)
        put_utf8(used + 2, g_rows - 1, ed->status_msg, strlen(ed->status_msg),
                 g_cols - used - 2, g_attr_reverse);

    grid_flush();

    if (cur_x < 0) cur_x = 0;
    if (cur_y < 0) cur_y = 0;
    if (cur_x >= g_cols) cur_x = g_cols - 1;
    if (cur_y >= text_rows) cur_y = text_rows - 1;
    COORD cpos = { (SHORT)cur_x, (SHORT)cur_y };
    SetConsoleCursorPosition(g_hOut, cpos);
}

/* ---------------- prompt & menu ---------------- */

void screen_prompt(const char *prompt, const char *buf, size_t cursor_byte)
{
    if (!grid_prepare()) return;
    /* Keep the text behind the prompt on screen by reusing the shadow. */
    if (g_shadow_valid) {
        memcpy(g_cp, g_shadow_cp, (size_t)(g_cols * g_rows) * sizeof(int));
        memcpy(g_at, g_shadow_at, (size_t)(g_cols * g_rows) * sizeof(WORD));
        memcpy(g_mk, g_shadow_mk,
               (size_t)(g_cols * g_rows) * CELL_MARKS * sizeof(int));
    }

    int y = g_rows - 1;
    fill_row(0, y, g_cols, ' ', g_attr_reverse);
    int x = put_utf8(0, y, prompt, strlen(prompt), g_cols, g_attr_reverse);
    if (x < g_cols)
        put_utf8(x, y, buf, strlen(buf), g_cols - x, g_attr_reverse);

    grid_flush();

    /* Place the cursor by measuring the text before it. */
    int cx = x;
    size_t pos = 0;
    while (pos < cursor_byte) {
        int cp;
        int n = utf8_decode(buf, strlen(buf), pos, &cp);
        if (n <= 0) break;
        cx += codepoint_display_width(cp);
        pos += (size_t)n;
    }
    if (cx >= g_cols) cx = g_cols - 1;
    COORD cpos = { (SHORT)cx, (SHORT)y };
    SetConsoleCursorPosition(g_hOut, cpos);
}

void screen_menu(const char *title, const char *const *items, int count, int sel)
{
    if (!grid_prepare()) return;
    if (g_shadow_valid) {
        memcpy(g_cp, g_shadow_cp, (size_t)(g_cols * g_rows) * sizeof(int));
        memcpy(g_at, g_shadow_at, (size_t)(g_cols * g_rows) * sizeof(WORD));
        memcpy(g_mk, g_shadow_mk,
               (size_t)(g_cols * g_rows) * CELL_MARKS * sizeof(int));
    }

    int inner = (int)strlen(title);
    for (int i = 0; i < count; i++) {
        int w = (int)strlen(items[i]);
        if (w > inner) inner = w;
    }
    inner += 2;
    if (inner > g_cols - 4) inner = g_cols - 4;

    int boxw = inner + 2;
    int boxh = count + 2;
    int x0 = (g_cols - boxw) / 2;
    int y0 = (g_rows - 1 - boxh) / 2;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;

    /* Frame. */
    FrameChars fc = frame_chars();
    put_cell(x0, y0, fc.tl, g_attr_normal);
    put_cell(x0 + boxw - 1, y0, fc.tr, g_attr_normal);
    put_cell(x0, y0 + boxh - 1, fc.bl, g_attr_normal);
    put_cell(x0 + boxw - 1, y0 + boxh - 1, fc.br, g_attr_normal);
    for (int i = 1; i < boxw - 1; i++) {
        put_cell(x0 + i, y0, fc.h, g_attr_normal);
        put_cell(x0 + i, y0 + boxh - 1, fc.h, g_attr_normal);
    }
    for (int i = 1; i < boxh - 1; i++) {
        put_cell(x0, y0 + i, fc.v, g_attr_normal);
        put_cell(x0 + boxw - 1, y0 + i, fc.v, g_attr_normal);
    }
    put_utf8(x0 + 2, y0, title, strlen(title), inner - 2, g_attr_normal);

    for (int i = 0; i < count; i++) {
        WORD a = (i == sel) ? g_attr_reverse : g_attr_normal;
        fill_row(x0 + 1, y0 + 1 + i, inner, ' ', a);
        put_utf8(x0 + 2, y0 + 1 + i, items[i], strlen(items[i]), inner - 2, a);
    }

    grid_flush();
    COORD cpos = { (SHORT)(x0 + 1), (SHORT)(y0 + 1 + sel) };
    SetConsoleCursorPosition(g_hOut, cpos);
}

/* ---------------- filer drawing ---------------- */

void screen_filer_begin(void)
{
    grid_prepare();
}

static WORD filer_attr(int style)
{
    switch (style) {
    case 1: return g_attr_reverse;
    case 2: return g_attr_reverse;
    case 3: return g_attr_reverse;
    case 4: return (WORD)((g_attr_normal & 0xF0) | FOREGROUND_GREEN | FOREGROUND_INTENSITY);
    case 5: return (WORD)((g_attr_normal & 0xF0) | FOREGROUND_BLUE | FOREGROUND_GREEN |
                          FOREGROUND_INTENSITY);
    default: return g_attr_normal;
    }
}

void screen_filer_text(int x, int y, int w, const char *utf8, int style)
{
    WORD a = filer_attr(style);
    fill_row(x, y, w, ' ', a);
    if (utf8 && *utf8) put_utf8(x, y, utf8, strlen(utf8), w, a);
}

void screen_filer_vrule(int x, int y, int h)
{
    for (int i = 0; i < h; i++) put_cell(x, y + i, frame_chars().v, g_attr_dim);
}

void screen_filer_end(void)
{
    grid_flush();
    /* Park the cursor out of the way; the filer draws its own. */
    COORD pos = { 0, (SHORT)(g_rows - 1) };
    SetConsoleCursorPosition(g_hOut, pos);
}

/* ---------------- suspend / resume ---------------- */

static DWORD g_saved_in_mode;
static int g_have_saved_mode;

void screen_suspend(void)
{
    HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
    if (GetConsoleMode(hIn, &g_saved_in_mode)) g_have_saved_mode = 1;
    SetConsoleMode(hIn, ENABLE_PROCESSED_INPUT | ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT);
    SetConsoleTextAttribute(g_hOut, g_attr_normal);

    COORD home = { 0, 0 };
    DWORD n;
    CONSOLE_SCREEN_BUFFER_INFO info;
    if (GetConsoleScreenBufferInfo(g_hOut, &info)) {
        DWORD cells = (DWORD)info.dwSize.X * (DWORD)info.dwSize.Y;
        FillConsoleOutputCharacterW(g_hOut, L' ', cells, home, &n);
        FillConsoleOutputAttribute(g_hOut, g_attr_normal, cells, home, &n);
    }
    SetConsoleCursorPosition(g_hOut, home);
}

void screen_resume(void)
{
    HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
    if (g_have_saved_mode) SetConsoleMode(hIn, g_saved_in_mode);
    else SetConsoleMode(hIn, ENABLE_WINDOW_INPUT | ENABLE_EXTENDED_FLAGS);
    SetConsoleOutputCP(CP_UTF8);
    g_shadow_valid = 0; /* force a full repaint */
}
