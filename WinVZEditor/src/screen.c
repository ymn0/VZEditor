/*
 * screen.c - Win32 console rendering.
 *
 * Renders the buffer with row-at-a-time WriteConsoleW calls against
 * explicit cursor positions (rather than a CHAR_INFO grid via
 * WriteConsoleOutput) so that full-width Japanese characters, which the
 * console font renders across two cells, don't need manual double-width
 * bookkeeping in the low-level output path - editor_ensure_visible() and
 * build_display_row() already do that accounting in display columns.
 */
#include "screen.h"

#include <windows.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

static HANDLE g_hOut;
static WORD g_default_attr = FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE;

void screen_init(void)
{
    g_hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    SetConsoleOutputCP(CP_UTF8);

    CONSOLE_SCREEN_BUFFER_INFO info;
    if (GetConsoleScreenBufferInfo(g_hOut, &info)) {
        g_default_attr = info.wAttributes;
    }

    CONSOLE_CURSOR_INFO ci;
    if (GetConsoleCursorInfo(g_hOut, &ci)) {
        ci.bVisible = TRUE;
        ci.dwSize = 20;
        SetConsoleCursorInfo(g_hOut, &ci);
    }
}

void screen_shutdown(void)
{
    SetConsoleTextAttribute(g_hOut, g_default_attr);
}

void screen_get_size(int *cols, int *rows)
{
    CONSOLE_SCREEN_BUFFER_INFO info;
    if (GetConsoleScreenBufferInfo(g_hOut, &info)) {
        *cols = info.dwSize.X;
        *rows = info.dwSize.Y;
    } else {
        *cols = 80;
        *rows = 25;
    }
}

static int cp_to_utf16(int cp, WCHAR out[2])
{
    if (cp < 0x10000) {
        out[0] = (WCHAR)cp;
        return 1;
    }
    cp -= 0x10000;
    out[0] = (WCHAR)(0xD800 + (cp >> 10));
    out[1] = (WCHAR)(0xDC00 + (cp & 0x3FF));
    return 2;
}

/* Fills `out` (capacity `cols` WCHARs, not counting the terminator) with
 * the visible slice of `l` starting at display column `left_col`,
 * blank-padded on the right. Characters that would straddle the left or
 * right edge are replaced with a blank cell rather than split. */
static void build_display_row(const Line *l, size_t left_col, int cols, WCHAR *out)
{
    int cell = 0;
    size_t pos = 0, col = 0;
    while (cell < cols) {
        if (pos >= l->len) { out[cell++] = L' '; continue; }
        int cp;
        int n = utf8_decode(l->text, l->len, pos, &cp);
        if (n <= 0) break;
        int w = codepoint_display_width(cp);
        if (w == 0) { pos += (size_t)n; continue; }
        if (col + (size_t)w <= left_col) { col += (size_t)w; pos += (size_t)n; continue; }
        if (col < left_col) { /* straddles the left edge */
            out[cell++] = L' ';
            col += (size_t)w;
            pos += (size_t)n;
            continue;
        }
        if (cell + w > cols) { out[cell++] = L' '; continue; }
        WCHAR enc[2];
        int en = cp_to_utf16(cp, enc);
        out[cell++] = enc[0];
        if (en == 2 && cell < cols) out[cell++] = enc[1];
        if (w == 2 && cell < cols) out[cell++] = L' '; /* reserve the trailing half-cell */
        col += (size_t)w;
        pos += (size_t)n;
    }
}

void screen_render(Editor *ed)
{
    int cols, rows;
    screen_get_size(&cols, &rows);
    if (rows < 2) rows = 2;
    int text_rows = rows - 1;

    editor_ensure_visible(ed, text_rows, cols);

    WCHAR *row = (WCHAR *)malloc((size_t)(cols + 1) * sizeof(WCHAR));
    DWORD written;

    for (int r = 0; r < text_rows; r++) {
        size_t li = ed->top_line + (size_t)r;
        COORD pos = { 0, (SHORT)r };
        SetConsoleCursorPosition(g_hOut, pos);
        if (li < ed->buf.count) {
            build_display_row(&ed->buf.lines[li], ed->left_col, cols, row);
        } else {
            for (int c = 0; c < cols; c++) row[c] = L'~';
            if (cols > 0) row[0] = L'~';
        }
        WriteConsoleW(g_hOut, row, (DWORD)cols, &written, NULL);
    }

    /* Status line, reverse video. */
    char status[512];
    const char *name = ed->has_filename ? ed->filename : "[No Name]";
    snprintf(status, sizeof(status), " %s%s  %zu:%zu  %s%s  %s",
             ed->modified ? "*" : "",
             name,
             ed->cur_line + 1, utf8_byte_to_col(&ed->buf.lines[ed->cur_line], ed->cur_col) + 1,
             ed->insert_mode ? "INS" : "OVR",
             ed->readonly ? " RO" : "",
             ed->status_msg);
    WCHAR wstatus[512];
    int wlen = MultiByteToWideChar(CP_UTF8, 0, status, -1, wstatus, 512);
    if (wlen <= 0) wlen = 1;
    wlen--; /* drop NUL */

    for (int c = 0; c < cols; c++) row[c] = (c < wlen) ? wstatus[c] : L' ';
    COORD spos = { 0, (SHORT)(rows - 1) };
    SetConsoleCursorPosition(g_hOut, spos);
    /* Simple, reliable reverse video: swap the low/high attribute
     * nibbles so the status line stands out regardless of the console's
     * default color scheme. */
    WORD rev = (WORD)(((g_default_attr & 0x0F) << 4) | ((g_default_attr & 0xF0) >> 4));
    SetConsoleTextAttribute(g_hOut, rev);
    WriteConsoleW(g_hOut, row, (DWORD)cols, &written, NULL);
    SetConsoleTextAttribute(g_hOut, g_default_attr);

    free(row);

    /* Position the real cursor. */
    size_t cur_disp_col = utf8_byte_to_col(&ed->buf.lines[ed->cur_line], ed->cur_col);
    int screen_row = (int)(ed->cur_line - ed->top_line);
    int screen_col = (int)(cur_disp_col - ed->left_col);
    if (screen_row < 0) screen_row = 0;
    if (screen_row >= text_rows) screen_row = text_rows - 1;
    if (screen_col < 0) screen_col = 0;
    if (screen_col >= cols) screen_col = cols - 1;
    COORD cpos = { (SHORT)screen_col, (SHORT)screen_row };
    SetConsoleCursorPosition(g_hOut, cpos);
}

/* Draws a one-line "prompt + editable text" bar on the status row, used
 * by input.c for filename/search-string entry and Y/N confirmations. */
void screen_prompt(const char *prompt, const char *buf)
{
    int cols, rows;
    screen_get_size(&cols, &rows);

    char line[1024];
    snprintf(line, sizeof(line), "%s%s", prompt, buf);
    WCHAR wline[1024];
    int wlen = MultiByteToWideChar(CP_UTF8, 0, line, -1, wline, 1024);
    if (wlen <= 0) wlen = 1;
    wlen--; /* drop NUL */

    WCHAR *row = (WCHAR *)malloc((size_t)(cols + 1) * sizeof(WCHAR));
    for (int c = 0; c < cols; c++) row[c] = (c < wlen) ? wline[c] : L' ';

    COORD pos = { 0, (SHORT)(rows - 1) };
    SetConsoleCursorPosition(g_hOut, pos);
    DWORD written;
    WriteConsoleW(g_hOut, row, (DWORD)cols, &written, NULL);

    int curcol = wlen;
    if (curcol >= cols) curcol = cols - 1;
    if (curcol < 0) curcol = 0;
    COORD cpos = { (SHORT)curcol, (SHORT)(rows - 1) };
    SetConsoleCursorPosition(g_hOut, cpos);

    free(row);
}
