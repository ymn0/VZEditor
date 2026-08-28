/*
 * editor.c - text buffer, cursor movement, editing commands and the
 * VZ-style cut & paste / undo model for the native Windows port.
 *
 * This reimplements the *behavior* documented for VZ Editor's screen
 * editor (Manual/CHAP02.md - "2.3 カーソルの移動とスクロール" through
 * "2.8 検索と置換") on top of a plain UTF-8 line array; it does not
 * translate the original 8086 assembly (SRC/TEXT.ASM, SRC/LEDIT.ASM,
 * SRC/CORE.ASM, ...), which manipulates raw Shift-JIS bytes and
 * segment-relative pointers that have no meaningful equivalent in a
 * 32/64-bit process.
 */
#include "editor.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- Line ---------------- */

void line_init(Line *l)
{
    l->text = NULL;
    l->len = 0;
    l->cap = 0;
}

void line_free(Line *l)
{
    free(l->text);
    l->text = NULL;
    l->len = l->cap = 0;
}

static void line_reserve(Line *l, size_t need)
{
    if (need <= l->cap) return;
    size_t newcap = l->cap ? l->cap * 2 : 16;
    while (newcap < need) newcap *= 2;
    l->text = (char *)realloc(l->text, newcap);
    l->cap = newcap;
}

void line_set(Line *l, const char *s, size_t len)
{
    line_reserve(l, len);
    memcpy(l->text, s, len);
    l->len = len;
}

void line_insert_bytes(Line *l, size_t at, const char *s, size_t n)
{
    if (at > l->len) at = l->len;
    line_reserve(l, l->len + n);
    memmove(l->text + at + n, l->text + at, l->len - at);
    memcpy(l->text + at, s, n);
    l->len += n;
}

void line_delete_bytes(Line *l, size_t at, size_t n)
{
    if (at > l->len) at = l->len;
    if (at + n > l->len) n = l->len - at;
    memmove(l->text + at, l->text + at + n, l->len - at - n);
    l->len -= n;
}

/* ---------------- LineArray ---------------- */

void larr_init(LineArray *a)
{
    a->lines = NULL;
    a->count = 0;
    a->cap = 0;
}

void larr_free(LineArray *a)
{
    for (size_t i = 0; i < a->count; i++) line_free(&a->lines[i]);
    free(a->lines);
    a->lines = NULL;
    a->count = a->cap = 0;
}

static void larr_reserve(LineArray *a, size_t need)
{
    if (need <= a->cap) return;
    size_t newcap = a->cap ? a->cap * 2 : 32;
    while (newcap < need) newcap *= 2;
    a->lines = (Line *)realloc(a->lines, newcap * sizeof(Line));
    a->cap = newcap;
}

void larr_insert(LineArray *a, size_t at, const char *s, size_t len)
{
    if (at > a->count) at = a->count;
    larr_reserve(a, a->count + 1);
    memmove(&a->lines[at + 1], &a->lines[at], (a->count - at) * sizeof(Line));
    line_init(&a->lines[at]);
    if (len) line_set(&a->lines[at], s, len);
    a->count++;
}

void larr_remove(LineArray *a, size_t at)
{
    if (at >= a->count) return;
    line_free(&a->lines[at]);
    memmove(&a->lines[at], &a->lines[at + 1], (a->count - at - 1) * sizeof(Line));
    a->count--;
}

/* ---------------- Editor lifecycle ---------------- */

void editor_init(Editor *ed)
{
    memset(ed, 0, sizeof(*ed));
    larr_init(&ed->buf);
    larr_insert(&ed->buf, 0, NULL, 0);
    ed->insert_mode = 1;
    ed->kill_stack_top = -1;
}

static void register_free(Register *r)
{
    free(r->text);
    r->text = NULL;
    r->len = 0;
}

void editor_free(Editor *ed)
{
    larr_free(&ed->buf);
    for (int i = 0; i <= ed->kill_stack_top; i++) register_free(&ed->kill_stack[i]);
    register_free(&ed->named_reg);
}

void editor_new_buffer(Editor *ed)
{
    larr_free(&ed->buf);
    larr_init(&ed->buf);
    larr_insert(&ed->buf, 0, NULL, 0);
    ed->cur_line = ed->cur_col = ed->top_line = ed->left_col = ed->want_col = 0;
    ed->modified = 0;
    ed->readonly = 0;
    ed->has_filename = 0;
    ed->filename[0] = 0;
    ed->block_mode = BLOCK_NONE;
}

void editor_set_status(Editor *ed, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(ed->status_msg, sizeof(ed->status_msg), fmt, ap);
    va_end(ap);
}

/* ---------------- Word classification ---------------- */

static int is_word_cp(int cp)
{
    if ((cp >= '0' && cp <= '9') || (cp >= 'A' && cp <= 'Z') ||
        (cp >= 'a' && cp <= 'z') || cp == '_')
        return 1;
    if (cp >= 0x3040 && cp <= 0x30FF) return 1; /* hiragana/katakana */
    if (cp >= 0x4E00 && cp <= 0x9FFF) return 1; /* CJK ideographs */
    if (cp >= 0xFF10 && cp <= 0xFF19) return 1; /* fullwidth digits */
    if ((cp >= 0xFF21 && cp <= 0xFF3A) || (cp >= 0xFF41 && cp <= 0xFF5A)) return 1;
    return 0;
}

/* ---------------- Editing primitives ---------------- */

static Line *cur_line_ptr(Editor *ed) { return &ed->buf.lines[ed->cur_line]; }

void editor_insert_codepoint(Editor *ed, int cp)
{
    if (ed->readonly) { editor_set_status(ed, "Read only"); return; }
    char enc[4];
    int n = utf8_encode(cp, enc);
    Line *l = cur_line_ptr(ed);
    if (!ed->insert_mode && ed->cur_col < l->len) {
        size_t nb = utf8_next(l->text, l->len, ed->cur_col);
        line_delete_bytes(l, ed->cur_col, nb - ed->cur_col);
    }
    line_insert_bytes(l, ed->cur_col, enc, (size_t)n);
    ed->cur_col += (size_t)n;
    ed->want_col = utf8_byte_to_col(l, ed->cur_col);
    ed->modified = 1;
}

void editor_insert_newline(Editor *ed, int before_cursor)
{
    if (ed->readonly) { editor_set_status(ed, "Read only"); return; }
    if (before_cursor) {
        larr_insert(&ed->buf, ed->cur_line, NULL, 0);
        ed->cur_line++; /* keep the cursor on its original text */
    } else {
        Line *l = cur_line_ptr(ed);
        size_t taillen = l->len - ed->cur_col;
        larr_insert(&ed->buf, ed->cur_line + 1, l->text + ed->cur_col, taillen);
        l = cur_line_ptr(ed); /* may have been reallocated */
        line_delete_bytes(l, ed->cur_col, taillen);
        ed->cur_line++;
        ed->cur_col = 0;
    }
    ed->want_col = 0;
    ed->modified = 1;
}

static void push_undo_cp(Editor *ed, int cp)
{
    if (ed->undo.count >= UNDO_STACK_MAX) {
        memmove(&ed->undo.cp[0], &ed->undo.cp[1], (UNDO_STACK_MAX - 1) * sizeof(int));
        ed->undo.count = UNDO_STACK_MAX - 1;
    }
    ed->undo.cp[ed->undo.count++] = cp;
}

void editor_backspace(Editor *ed)
{
    if (ed->readonly) { editor_set_status(ed, "Read only"); return; }
    if (ed->cur_col > 0) {
        Line *l = cur_line_ptr(ed);
        size_t prev = utf8_prev(l->text, l->len, ed->cur_col);
        int cp;
        utf8_decode(l->text, l->len, prev, &cp);
        push_undo_cp(ed, cp);
        line_delete_bytes(l, prev, ed->cur_col - prev);
        ed->cur_col = prev;
        ed->want_col = utf8_byte_to_col(l, ed->cur_col);
        ed->modified = 1;
    } else if (ed->cur_line > 0) {
        Line *l = cur_line_ptr(ed);
        Line *prevl = &ed->buf.lines[ed->cur_line - 1];
        size_t newcol = prevl->len;
        line_insert_bytes(prevl, prevl->len, l->text, l->len);
        larr_remove(&ed->buf, ed->cur_line);
        ed->cur_line--;
        ed->cur_col = newcol;
        ed->want_col = utf8_byte_to_col(&ed->buf.lines[ed->cur_line], ed->cur_col);
        ed->modified = 1;
    }
}

void editor_delete_forward(Editor *ed)
{
    if (ed->readonly) { editor_set_status(ed, "Read only"); return; }
    Line *l = cur_line_ptr(ed);
    if (ed->cur_col < l->len) {
        int cp;
        int n = utf8_decode(l->text, l->len, ed->cur_col, &cp);
        push_undo_cp(ed, cp);
        line_delete_bytes(l, ed->cur_col, (size_t)n);
        ed->modified = 1;
    } else if (ed->cur_line + 1 < ed->buf.count) {
        Line *nextl = &ed->buf.lines[ed->cur_line + 1];
        line_insert_bytes(l, l->len, nextl->text, nextl->len);
        larr_remove(&ed->buf, ed->cur_line + 1);
        ed->modified = 1;
    }
}

void editor_delete_to_line_start(Editor *ed)
{
    if (ed->readonly) { editor_set_status(ed, "Read only"); return; }
    Line *l = cur_line_ptr(ed);
    while (ed->cur_col > 0) {
        size_t prev = utf8_prev(l->text, l->len, ed->cur_col);
        int cp;
        utf8_decode(l->text, l->len, prev, &cp);
        push_undo_cp(ed, cp);
        line_delete_bytes(l, prev, ed->cur_col - prev);
        ed->cur_col = prev;
    }
    ed->want_col = 0;
    ed->modified = 1;
}

void editor_delete_to_line_end(Editor *ed)
{
    if (ed->readonly) { editor_set_status(ed, "Read only"); return; }
    Line *l = cur_line_ptr(ed);
    while (ed->cur_col < l->len) {
        int cp;
        int n = utf8_decode(l->text, l->len, ed->cur_col, &cp);
        push_undo_cp(ed, cp);
        line_delete_bytes(l, ed->cur_col, (size_t)n);
    }
    ed->modified = 1;
}

void editor_delete_word_backward(Editor *ed)
{
    if (ed->readonly) { editor_set_status(ed, "Read only"); return; }
    Line *l = cur_line_ptr(ed);
    if (ed->cur_col == 0) { editor_backspace(ed); return; }
    size_t pos = ed->cur_col;
    size_t prev = utf8_prev(l->text, l->len, pos);
    int cp;
    utf8_decode(l->text, l->len, prev, &cp);
    int wanted = is_word_cp(cp);
    while (pos > 0) {
        prev = utf8_prev(l->text, l->len, pos);
        utf8_decode(l->text, l->len, prev, &cp);
        if (is_word_cp(cp) != wanted) break;
        pos = prev;
    }
    while (ed->cur_col > pos) {
        size_t p2 = utf8_prev(l->text, l->len, ed->cur_col);
        int c2;
        utf8_decode(l->text, l->len, p2, &c2);
        push_undo_cp(ed, c2);
        line_delete_bytes(l, p2, ed->cur_col - p2);
        ed->cur_col = p2;
    }
    ed->want_col = utf8_byte_to_col(l, ed->cur_col);
    ed->modified = 1;
}

void editor_delete_word_forward(Editor *ed)
{
    if (ed->readonly) { editor_set_status(ed, "Read only"); return; }
    Line *l = cur_line_ptr(ed);
    if (ed->cur_col >= l->len) { editor_delete_forward(ed); return; }
    size_t pos = ed->cur_col;
    int cp;
    utf8_decode(l->text, l->len, pos, &cp);
    int wanted = is_word_cp(cp);
    while (pos < l->len) {
        int c2;
        int n = utf8_decode(l->text, l->len, pos, &c2);
        if (is_word_cp(c2) != wanted) break;
        pos += (size_t)n;
    }
    while (ed->cur_col < pos) {
        int c2;
        int n = utf8_decode(l->text, l->len, ed->cur_col, &c2);
        push_undo_cp(ed, c2);
        line_delete_bytes(l, ed->cur_col, (size_t)n);
        pos -= (size_t)n;
    }
    ed->modified = 1;
}

void editor_undo_char(Editor *ed)
{
    if (ed->undo.count == 0) { editor_set_status(ed, "Nothing to restore"); return; }
    int cp = ed->undo.cp[--ed->undo.count];
    if (cp == '\n') editor_insert_newline(ed, 0);
    else editor_insert_codepoint(ed, cp);
}

/* ---------------- Cursor movement ---------------- */

void editor_move_left(Editor *ed)
{
    if (ed->cur_col > 0) {
        Line *l = cur_line_ptr(ed);
        ed->cur_col = utf8_prev(l->text, l->len, ed->cur_col);
    } else if (ed->cur_line > 0) {
        ed->cur_line--;
        ed->cur_col = ed->buf.lines[ed->cur_line].len;
    }
    ed->want_col = utf8_byte_to_col(cur_line_ptr(ed), ed->cur_col);
}

void editor_move_right(Editor *ed)
{
    Line *l = cur_line_ptr(ed);
    if (ed->cur_col < l->len) {
        ed->cur_col = utf8_next(l->text, l->len, ed->cur_col);
    } else if (ed->cur_line + 1 < ed->buf.count) {
        ed->cur_line++;
        ed->cur_col = 0;
    }
    ed->want_col = utf8_byte_to_col(cur_line_ptr(ed), ed->cur_col);
}

static void move_to_want_col(Editor *ed)
{
    Line *l = cur_line_ptr(ed);
    ed->cur_col = utf8_col_to_byte(l, ed->want_col);
}

void editor_move_up(Editor *ed)
{
    if (ed->cur_line == 0) return;
    ed->cur_line--;
    move_to_want_col(ed);
}

void editor_move_down(Editor *ed)
{
    if (ed->cur_line + 1 >= ed->buf.count) return;
    ed->cur_line++;
    move_to_want_col(ed);
}

void editor_move_line_start(Editor *ed)
{
    ed->cur_col = 0;
    ed->want_col = 0;
}

void editor_move_line_end(Editor *ed)
{
    Line *l = cur_line_ptr(ed);
    ed->cur_col = l->len;
    ed->want_col = utf8_byte_to_col(l, ed->cur_col);
}

void editor_move_word_left(Editor *ed)
{
    editor_move_left(ed);
    Line *l = cur_line_ptr(ed);
    while (ed->cur_col > 0) {
        size_t prev = utf8_prev(l->text, l->len, ed->cur_col);
        int cp;
        utf8_decode(l->text, l->len, prev, &cp);
        if (cp == ' ' || cp == '\t') { ed->cur_col = prev; continue; }
        break;
    }
    if (ed->cur_col > 0) {
        int cp0;
        size_t p = utf8_prev(l->text, l->len, ed->cur_col);
        utf8_decode(l->text, l->len, p, &cp0);
        int wanted = is_word_cp(cp0);
        while (ed->cur_col > 0) {
            size_t prev = utf8_prev(l->text, l->len, ed->cur_col);
            int cp;
            utf8_decode(l->text, l->len, prev, &cp);
            if (is_word_cp(cp) != wanted) break;
            ed->cur_col = prev;
        }
    }
    ed->want_col = utf8_byte_to_col(l, ed->cur_col);
}

void editor_move_word_right(Editor *ed)
{
    Line *l = cur_line_ptr(ed);
    while (ed->cur_col < l->len) {
        int cp;
        int n = utf8_decode(l->text, l->len, ed->cur_col, &cp);
        if (cp == ' ' || cp == '\t') { ed->cur_col += (size_t)n; continue; }
        break;
    }
    if (ed->cur_col < l->len) {
        int cp0;
        utf8_decode(l->text, l->len, ed->cur_col, &cp0);
        int wanted = is_word_cp(cp0);
        while (ed->cur_col < l->len) {
            int cp;
            int n = utf8_decode(l->text, l->len, ed->cur_col, &cp);
            if (is_word_cp(cp) != wanted) break;
            ed->cur_col += (size_t)n;
        }
    } else if (ed->cur_line + 1 < ed->buf.count) {
        ed->cur_line++;
        ed->cur_col = 0;
        l = cur_line_ptr(ed);
    }
    ed->want_col = utf8_byte_to_col(l, ed->cur_col);
}

void editor_move_buffer_start(Editor *ed)
{
    ed->cur_line = 0;
    ed->cur_col = 0;
    ed->want_col = 0;
}

void editor_move_buffer_end(Editor *ed)
{
    ed->cur_line = ed->buf.count - 1;
    ed->cur_col = ed->buf.lines[ed->cur_line].len;
    ed->want_col = utf8_byte_to_col(&ed->buf.lines[ed->cur_line], ed->cur_col);
}

void editor_goto_line(Editor *ed, size_t line)
{
    if (ed->buf.count == 0) return;
    if (line >= ed->buf.count) line = ed->buf.count - 1;
    ed->cur_line = line;
    move_to_want_col(ed);
}

void editor_move_page_up(Editor *ed, int page_rows)
{
    if (page_rows < 1) page_rows = 1;
    if ((size_t)page_rows >= ed->cur_line) ed->cur_line = 0;
    else ed->cur_line -= (size_t)page_rows;
    if ((size_t)page_rows >= ed->top_line) ed->top_line = 0;
    else ed->top_line -= (size_t)page_rows;
    move_to_want_col(ed);
}

void editor_move_page_down(Editor *ed, int page_rows)
{
    if (page_rows < 1) page_rows = 1;
    ed->cur_line += (size_t)page_rows;
    if (ed->cur_line >= ed->buf.count) ed->cur_line = ed->buf.count - 1;
    ed->top_line += (size_t)page_rows;
    if (ed->top_line >= ed->buf.count) ed->top_line = ed->buf.count ? ed->buf.count - 1 : 0;
    move_to_want_col(ed);
}

void editor_ensure_visible(Editor *ed, int text_rows, int text_cols)
{
    if (text_rows < 1) text_rows = 1;
    if (text_cols < 1) text_cols = 1;
    if (ed->cur_line < ed->top_line) ed->top_line = ed->cur_line;
    if (ed->cur_line >= ed->top_line + (size_t)text_rows)
        ed->top_line = ed->cur_line - (size_t)text_rows + 1;
    size_t cursor_col = utf8_byte_to_col(cur_line_ptr(ed), ed->cur_col);
    if (cursor_col < ed->left_col) ed->left_col = cursor_col;
    if (cursor_col >= ed->left_col + (size_t)text_cols)
        ed->left_col = cursor_col - (size_t)text_cols + 1;
}

/* ---------------- Block / cut & paste ---------------- */

void editor_toggle_block(Editor *ed)
{
    if (ed->block_mode == BLOCK_NONE) {
        ed->block_mode = BLOCK_LINE;
        ed->block_anchor_line = ed->cur_line;
        ed->block_anchor_col = ed->cur_col;
        editor_set_status(ed, "Block mark set");
    } else {
        ed->block_mode = BLOCK_NONE;
    }
}

static void kill_push_take(Editor *ed, char *text, size_t len, int is_lines)
{
    if (ed->kill_stack_top + 1 >= 64) {
        register_free(&ed->kill_stack[0]);
        memmove(&ed->kill_stack[0], &ed->kill_stack[1], 63 * sizeof(Register));
        ed->kill_stack_top--;
    }
    ed->kill_stack_top++;
    ed->kill_stack[ed->kill_stack_top].text = text;
    ed->kill_stack[ed->kill_stack_top].len = len;
    ed->kill_stack[ed->kill_stack_top].is_lines = is_lines;
}

/* Serializes [first,last] (inclusive, whole lines) into a malloc'd
 * '\n'-joined buffer and removes those lines from the buffer. */
static char *cut_line_range(Editor *ed, size_t first, size_t last, size_t *out_len)
{
    if (last >= ed->buf.count) last = ed->buf.count - 1;
    size_t total = 0;
    for (size_t i = first; i <= last; i++) total += ed->buf.lines[i].len + 1;
    char *out = (char *)malloc(total ? total : 1);
    size_t off = 0;
    for (size_t i = first; i <= last; i++) {
        Line *l = &ed->buf.lines[i];
        memcpy(out + off, l->text, l->len);
        off += l->len;
        out[off++] = '\n';
    }
    *out_len = off;
    size_t n = last - first + 1;
    for (size_t i = 0; i < n; i++) larr_remove(&ed->buf, first);
    if (ed->buf.count == 0) larr_insert(&ed->buf, 0, NULL, 0);
    if (ed->cur_line >= ed->buf.count) ed->cur_line = ed->buf.count - 1;
    ed->cur_col = 0;
    return out;
}

void editor_cut_line(Editor *ed)
{
    if (ed->readonly) { editor_set_status(ed, "Read only"); return; }
    size_t len;
    size_t first = ed->cur_line, last = ed->cur_line;
    if (ed->block_mode != BLOCK_NONE) {
        first = ed->cur_line < ed->block_anchor_line ? ed->cur_line : ed->block_anchor_line;
        last = ed->cur_line > ed->block_anchor_line ? ed->cur_line : ed->block_anchor_line;
        ed->block_mode = BLOCK_NONE;
    }
    char *data = cut_line_range(ed, first, last, &len);
    ed->cur_line = first < ed->buf.count ? first : ed->buf.count - 1;
    kill_push_take(ed, data, len, 1);
    ed->modified = 1;
    ed->want_col = 0;
}

void editor_uncut(Editor *ed)
{
    if (ed->readonly) { editor_set_status(ed, "Read only"); return; }
    if (ed->kill_stack_top < 0) { editor_set_status(ed, "Nothing to restore"); return; }
    Register *r = &ed->kill_stack[ed->kill_stack_top];
    size_t pos = 0, at = ed->cur_line;
    while (pos < r->len) {
        size_t nl = pos;
        while (nl < r->len && r->text[nl] != '\n') nl++;
        larr_insert(&ed->buf, at, r->text + pos, nl - pos);
        at++;
        pos = nl + 1;
    }
    register_free(r);
    ed->kill_stack_top--;
    ed->cur_line = at < ed->buf.count ? at : ed->buf.count - 1;
    ed->cur_col = 0;
    ed->modified = 1;
}

void editor_copy_to_register(Editor *ed)
{
    size_t first = ed->cur_line, last = ed->cur_line;
    if (ed->block_mode != BLOCK_NONE) {
        first = ed->cur_line < ed->block_anchor_line ? ed->cur_line : ed->block_anchor_line;
        last = ed->cur_line > ed->block_anchor_line ? ed->cur_line : ed->block_anchor_line;
        ed->block_mode = BLOCK_NONE;
    }
    if (last >= ed->buf.count) last = ed->buf.count - 1;
    size_t total = 0;
    for (size_t i = first; i <= last; i++) total += ed->buf.lines[i].len + 1;
    char *out = (char *)malloc(total ? total : 1);
    size_t off = 0;
    for (size_t i = first; i <= last; i++) {
        Line *l = &ed->buf.lines[i];
        memcpy(out + off, l->text, l->len);
        off += l->len;
        out[off++] = '\n';
    }
    register_free(&ed->named_reg);
    ed->named_reg.text = out;
    ed->named_reg.len = off;
    ed->named_reg.is_lines = 1;
    editor_set_status(ed, "Copied %zu line(s)", last - first + 1);
}

void editor_paste_register(Editor *ed)
{
    if (ed->readonly) { editor_set_status(ed, "Read only"); return; }
    if (!ed->named_reg.text) { editor_set_status(ed, "Nothing copied"); return; }
    size_t pos = 0, at = ed->cur_line;
    while (pos < ed->named_reg.len) {
        size_t nl = pos;
        while (nl < ed->named_reg.len && ed->named_reg.text[nl] != '\n') nl++;
        larr_insert(&ed->buf, at, ed->named_reg.text + pos, nl - pos);
        at++;
        pos = nl + 1;
    }
    ed->cur_line = at < ed->buf.count ? at : ed->buf.count - 1;
    ed->cur_col = 0;
    ed->modified = 1;
}

/* ---------------- Search ---------------- */

void editor_set_search(Editor *ed, const char *s)
{
    size_t n = strlen(s);
    if (n >= sizeof(ed->search)) n = sizeof(ed->search) - 1;
    memcpy(ed->search, s, n);
    ed->search[n] = 0;
    ed->search_len = (int)n;
    editor_set_status(ed, "Search: %s", ed->search);
}

static int line_find(const Line *l, size_t from, const char *needle, size_t nlen, size_t *at)
{
    if (nlen == 0 || from + nlen > l->len) return 0;
    for (size_t i = from; i + nlen <= l->len; i++) {
        if (memcmp(l->text + i, needle, nlen) == 0) { *at = i; return 1; }
    }
    return 0;
}

int editor_search_forward(Editor *ed)
{
    if (ed->search_len == 0) { editor_set_status(ed, "No search string"); return 0; }
    size_t start_col = ed->cur_col + 1;
    for (size_t li = ed->cur_line; li < ed->buf.count; li++) {
        Line *l = &ed->buf.lines[li];
        size_t from = (li == ed->cur_line) ? start_col : 0;
        size_t at;
        if (from <= l->len && line_find(l, from, ed->search, (size_t)ed->search_len, &at)) {
            ed->cur_line = li;
            ed->cur_col = at;
            ed->want_col = utf8_byte_to_col(l, at);
            editor_set_status(ed, "Found: %s", ed->search);
            return 1;
        }
    }
    editor_set_status(ed, "Not found: %s", ed->search);
    return 0;
}

int editor_search_backward(Editor *ed)
{
    if (ed->search_len == 0) { editor_set_status(ed, "No search string"); return 0; }
    size_t nlen = (size_t)ed->search_len;
    for (size_t li = ed->cur_line + 1; li-- > 0;) {
        Line *l = &ed->buf.lines[li];
        size_t limit = (li == ed->cur_line) ? ed->cur_col : l->len + 1;
        size_t best = 0;
        int found = 0;
        for (size_t i = 0; i + nlen <= l->len && i < limit; i++) {
            if (memcmp(l->text + i, ed->search, nlen) == 0) { best = i; found = 1; }
        }
        if (found) {
            ed->cur_line = li;
            ed->cur_col = best;
            ed->want_col = utf8_byte_to_col(l, best);
            editor_set_status(ed, "Found: %s", ed->search);
            return 1;
        }
        if (li == 0) break;
    }
    editor_set_status(ed, "Not found: %s", ed->search);
    return 0;
}

void editor_grab_word_as_search(Editor *ed)
{
    Line *l = cur_line_ptr(ed);
    size_t start = ed->cur_col, end = ed->cur_col;
    if (start < l->len) {
        int cp0;
        utf8_decode(l->text, l->len, start, &cp0);
        if (!is_word_cp(cp0) && start > 0) {
            start = utf8_prev(l->text, l->len, start);
        }
    } else if (start > 0) {
        start = utf8_prev(l->text, l->len, start);
    }
    while (start > 0) {
        size_t prev = utf8_prev(l->text, l->len, start);
        int cp;
        utf8_decode(l->text, l->len, prev, &cp);
        if (!is_word_cp(cp)) break;
        start = prev;
    }
    end = start;
    while (end < l->len) {
        int cp;
        int n = utf8_decode(l->text, l->len, end, &cp);
        if (!is_word_cp(cp)) break;
        end += (size_t)n;
    }
    if (end > start) {
        size_t n = end - start;
        if (n >= sizeof(ed->search)) n = sizeof(ed->search) - 1;
        memcpy(ed->search, l->text + start, n);
        ed->search[n] = 0;
        ed->search_len = (int)n;
        editor_set_status(ed, "Search: %s", ed->search);
    }
}
