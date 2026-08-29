/*
 * editor.c - text buffers, cursor movement, editing commands, the
 * VZ-style cut & paste model, search and replace.
 *
 * This reimplements the behavior documented for VZ Editor's screen
 * editor (Manual/CHAP02.md 2.3-2.8, CHAP04.md 4.6 for rectangular
 * blocks) on top of plain UTF-8 line arrays. It does not translate the
 * original 8086 assembly (SRC/TEXT.ASM, SRC/LEDIT.ASM, SRC/CORE.ASM,
 * ...), which manipulates raw Shift-JIS bytes through segment-relative
 * pointers with no meaningful 32/64-bit equivalent.
 */
#include "editor.h"
#include "regex.h"
#include "fileinfo.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- allocation failures ---------------- */

/* Growing a line or a line array is the one place where a failed
 * allocation used to be swallowed: the reserve helpers returned early
 * and the caller then memmove'd into a buffer that had not grown. Now a
 * failure leaves the buffer untouched and raises a flag the main loop
 * turns into a message, so a change is either applied in full or not at
 * all and the user is told which. */
static int g_alloc_failed;
/* Test hook: -1 = never fail, otherwise the number of successful
 * allocations left before the next one is forced to fail. */
static int g_alloc_fail_in = -1;

int editor_alloc_failed(void) { return g_alloc_failed; }
void editor_clear_alloc_failed(void) { g_alloc_failed = 0; }
void editor_test_alloc_fail_in(int n) { g_alloc_fail_in = n; }

static void *try_realloc(void *p, size_t n)
{
    if (g_alloc_fail_in >= 0) {
        if (g_alloc_fail_in == 0) { g_alloc_failed = 1; return NULL; }
        g_alloc_fail_in--;
    }
    void *q = realloc(p, n);
    if (!q) g_alloc_failed = 1;
    return q;
}

static void *try_malloc(size_t n) { return try_realloc(NULL, n); }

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

/* Returns 1 when the line can hold `need` bytes. On failure the line is
 * left exactly as it was. */
static int line_reserve(Line *l, size_t need)
{
    if (need <= l->cap) return 1;
    size_t newcap = l->cap ? l->cap * 2 : 16;
    while (newcap < need) newcap *= 2;
    char *p = (char *)try_realloc(l->text, newcap);
    if (!p) return 0;
    l->text = p;
    l->cap = newcap;
    return 1;
}

int line_set(Line *l, const char *s, size_t len)
{
    if (!line_reserve(l, len)) return 0;
    if (len) memcpy(l->text, s, len);
    l->len = len;
    return 1;
}

int line_insert_bytes(Line *l, size_t at, const char *s, size_t n)
{
    if (n == 0) return 1;
    if (at > l->len) at = l->len;
    if (!line_reserve(l, l->len + n)) return 0;
    memmove(l->text + at + n, l->text + at, l->len - at);
    memcpy(l->text + at, s, n);
    l->len += n;
    return 1;
}

void line_delete_bytes(Line *l, size_t at, size_t n)
{
    if (at > l->len) at = l->len;
    if (at + n > l->len) n = l->len - at;
    if (n == 0) return;
    memmove(l->text + at, l->text + at + n, l->len - at - n);
    l->len -= n;
}

/* Removes the characters occupying display columns [c0,c1). */
void line_delete_cols(Line *l, size_t c0, size_t c1)
{
    if (c1 <= c0) return;
    size_t b0 = utf8_col_to_byte(l, c0);
    size_t b1 = utf8_col_to_byte(l, c1);
    if (b1 > b0) line_delete_bytes(l, b0, b1 - b0);
}

/* Inserts at a display column, padding the line with spaces when it is
 * shorter than that column (Manual 4.6: pasting a rectangle past the
 * end of a line fills the gap with blanks). */
int line_insert_at_col(Line *l, size_t col, const char *s, size_t n)
{
    size_t w = line_display_width(l);
    if (w < col) {
        size_t pad = col - w;
        /* Reserve the padding and the payload up front, so a failure
         * does not leave the line half padded. */
        if (!line_reserve(l, l->len + pad + n)) return 0;
        for (size_t i = 0; i < pad; i++) line_insert_bytes(l, l->len, " ", 1);
    }
    size_t at = utf8_col_to_byte(l, col);
    return line_insert_bytes(l, at, s, n);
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

static int larr_reserve(LineArray *a, size_t need)
{
    if (need <= a->cap) return 1;
    size_t newcap = a->cap ? a->cap * 2 : 32;
    while (newcap < need) newcap *= 2;
    Line *p = (Line *)try_realloc(a->lines, newcap * sizeof(Line));
    if (!p) return 0;
    a->lines = p;
    a->cap = newcap;
    return 1;
}

int larr_insert(LineArray *a, size_t at, const char *s, size_t len)
{
    if (at > a->count) at = a->count;
    if (!larr_reserve(a, a->count + 1)) return 0;

    /* The line body is allocated before the array is disturbed, so a
     * failure here leaves the array with the same lines it had. */
    Line nl;
    line_init(&nl);
    if (len && !line_set(&nl, s, len)) { line_free(&nl); return 0; }

    memmove(&a->lines[at + 1], &a->lines[at], (a->count - at) * sizeof(Line));
    a->lines[at] = nl;
    a->count++;
    return 1;
}

void larr_remove(LineArray *a, size_t at)
{
    if (at >= a->count) return;
    line_free(&a->lines[at]);
    memmove(&a->lines[at], &a->lines[at + 1], (a->count - at - 1) * sizeof(Line));
    a->count--;
}

/* ---------------- Lifecycle ---------------- */

void editor_reset_text(TextBuffer *t)
{
    /* Whatever this slot held is gone, so its lock goes with it and its
     * cursor position is remembered for next time. */
    if (t->has_filename)
        history_record(t->filename, t->cur_line, t->cur_col, t->tab_width);
    filelock_release(t);
    larr_free(&t->buf);
    memset(t, 0, sizeof(*t));
    larr_init(&t->buf);
    larr_insert(&t->buf, 0, NULL, 0);
    t->in_use = 1;
    t->encoding = ENC_UTF8;
    t->eol = EOL_CRLF;
    t->tab_width = 8;
}

void editor_init(Editor *ed)
{
    memset(ed, 0, sizeof(*ed));
    for (int i = 0; i < MAX_TEXTS; i++) larr_init(&ed->texts[i].buf);
    editor_reset_text(&ed->texts[0]);
    ed->active = 0;
    ed->other = -1;
    ed->split = SPLIT_NONE;
    ed->split_pos = 0;
    ed->kill_stack_top = -1;
    ed->insert_mode = 1;
    ed->tab_width = 8;
    ed->backup = 1;   /* VZ keeps backups by default (EDT_BACKUP) */
    strutil_set_tab_width(ed->tab_width);
    ed->paging = PAGING_PAGE;
}

static void register_free(Register *r)
{
    free(r->text);
    r->text = NULL;
    r->len = 0;
    r->mode = BLOCK_NONE;
    r->rect_width = 0;
}

void editor_free(Editor *ed)
{
    for (int i = 0; i < MAX_TEXTS; i++) {
        TextBuffer *t = &ed->texts[i];
        if (t->in_use && t->has_filename)
            history_record(t->filename, t->cur_line, t->cur_col, t->tab_width);
        filelock_release(t);
    }
    history_save();
    for (int i = 0; i < MAX_TEXTS; i++) larr_free(&ed->texts[i].buf);
    for (int i = 0; i <= ed->kill_stack_top; i++) register_free(&ed->kill_stack[i]);
    register_free(&ed->named_reg);
    for (int i = 0; i < MAX_MACROS; i++) free(ed->macros[i].body);
    free(ed->rec_buf);
}

void editor_set_status(Editor *ed, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(ed->status_msg, sizeof(ed->status_msg), fmt, ap);
    va_end(ap);
}

void text_apply_tab_width(const TextBuffer *t)
{
    strutil_set_tab_width(t->tab_width > 0 ? t->tab_width : 8);
}

TextBuffer *editor_active(Editor *ed)
{
    TextBuffer *t = &ed->texts[ed->active];
    /* Column arithmetic lives in strutil.c and has one tab width. Every
     * path into a buffer comes through here, so pointing it at this
     * text is enough to give each file its own tab stops. */
    text_apply_tab_width(t);
    return t;
}

TextBuffer *editor_pane_other(Editor *ed)
{
    if (ed->split == SPLIT_NONE) return NULL;
    if (ed->other < 0 || ed->other >= MAX_TEXTS) return NULL;
    if (!ed->texts[ed->other].in_use) return NULL;
    return &ed->texts[ed->other];
}

int editor_text_count(const Editor *ed)
{
    int n = 0;
    for (int i = 0; i < MAX_TEXTS; i++) if (ed->texts[i].in_use) n++;
    return n;
}

int editor_alloc_text(Editor *ed)
{
    for (int i = 0; i < MAX_TEXTS; i++) {
        if (!ed->texts[i].in_use) {
            editor_reset_text(&ed->texts[i]);
            /* A new text starts at the editor-wide default. */
            ed->texts[i].tab_width = ed->tab_width > 0 ? ed->tab_width : 8;
            return i;
        }
    }
    return -1;
}

void editor_close_active(Editor *ed)
{
    TextBuffer *t = editor_active(ed);
    if (t->has_filename)
        history_record(t->filename, t->cur_line, t->cur_col, t->tab_width);
    filelock_release(t);
    larr_free(&t->buf);
    memset(t, 0, sizeof(*t));
    larr_init(&t->buf);

    /* Fall back to any other open text; if none is left, start empty. */
    int next = -1;
    for (int i = 0; i < MAX_TEXTS; i++) {
        if (ed->texts[i].in_use) { next = i; break; }
    }
    if (next < 0) {
        editor_reset_text(&ed->texts[0]);
        ed->texts[0].tab_width = ed->tab_width > 0 ? ed->tab_width : 8;
        ed->active = 0;
        ed->other = -1;
        ed->split = SPLIT_NONE;
        return;
    }
    ed->active = next;
    if (ed->other == ed->active || ed->other < 0 ||
        !ed->texts[ed->other].in_use) {
        ed->other = -1;
        for (int i = 0; i < MAX_TEXTS; i++) {
            if (ed->texts[i].in_use && i != ed->active) { ed->other = i; break; }
        }
    }
    if (ed->other < 0) ed->split = SPLIT_NONE;
}

/* F2: swap the front and back windows. */
void editor_switch_window(Editor *ed)
{
    if (ed->other < 0 || !ed->texts[ed->other].in_use) {
        /* Not split: fall back to cycling through the open texts. */
        editor_switch_text(ed, -1);
        return;
    }
    int tmp = ed->active;
    ed->active = ed->other;
    ed->other = tmp;
}

/* F3: switch the edited text; n < 0 selects the next one. */
void editor_switch_text(Editor *ed, int n)
{
    if (n >= 0) {
        if (n < MAX_TEXTS && ed->texts[n].in_use) {
            ed->other = ed->active;
            ed->active = n;
        }
        return;
    }
    for (int step = 1; step <= MAX_TEXTS; step++) {
        int i = (ed->active + step) % MAX_TEXTS;
        if (ed->texts[i].in_use) {
            ed->other = ed->active;
            ed->active = i;
            return;
        }
    }
}

/* F4: full screen -> horizontal split -> vertical split -> full. */
void editor_cycle_split(Editor *ed)
{
    if (ed->split == SPLIT_NONE) {
        if (editor_text_count(ed) < 2) {
            editor_set_status(ed, "Only one text is open");
            return;
        }
        if (ed->other < 0 || !ed->texts[ed->other].in_use ||
            ed->other == ed->active) {
            ed->other = -1;
            for (int i = 0; i < MAX_TEXTS; i++) {
                if (ed->texts[i].in_use && i != ed->active) { ed->other = i; break; }
            }
        }
        if (ed->other < 0) return;
        ed->split = SPLIT_H;
        ed->split_pos = 0; /* 0 = let the renderer pick the middle */
    } else if (ed->split == SPLIT_H) {
        ed->split = SPLIT_V;
        ed->split_pos = 0;
    } else {
        ed->split = SPLIT_NONE;
    }
}

void editor_adjust_split(Editor *ed, int delta)
{
    if (ed->split == SPLIT_NONE) return;
    ed->split_pos += delta;
    if (ed->split_pos < 2) ed->split_pos = 2;
}

/* ---------------- Character classes ---------------- */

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

static Line *cur_line_ptr(Editor *ed)
{
    TextBuffer *t = editor_active(ed);
    if (t->cur_line >= t->buf.count) t->cur_line = t->buf.count ? t->buf.count - 1 : 0;
    return &t->buf.lines[t->cur_line];
}

static int check_writable(Editor *ed)
{
    TextBuffer *t = editor_active(ed);
    if (t->readonly) {
        editor_set_status(ed, "Read only");
        return 0;
    }
    return 1;
}

void editor_insert_codepoint(Editor *ed, int cp)
{
    if (!check_writable(ed)) return;
    TextBuffer *t = editor_active(ed);
    char enc[4];
    int n = utf8_encode(cp, enc);
    Line *l = cur_line_ptr(ed);
    /* Insert first and only then drop what is overwritten: if the
     * allocation fails, nothing has been removed yet. */
    if (!line_insert_bytes(l, t->cur_col, enc, (size_t)n)) return;
    if (!ed->insert_mode) {
        /* Overwriting replaces a whole cluster, so typing over a
         * character does not leave its combining marks behind. */
        size_t at = t->cur_col + (size_t)n;
        if (at < l->len) {
            size_t nb = grapheme_next(l->text, l->len, at);
            line_delete_bytes(l, at, nb - at);
        }
    }
    t->cur_col += (size_t)n;
    t->want_col = utf8_byte_to_col(l, t->cur_col);
    t->modified = 1;
}

void editor_insert_text(Editor *ed, const char *s, size_t len)
{
    for (size_t i = 0; i < len;) {
        if (s[i] == '\n') {
            editor_insert_newline(ed, 0);
            i++;
            continue;
        }
        int cp;
        int n = utf8_decode(s, len, i, &cp);
        if (n <= 0) break;
        editor_insert_codepoint(ed, cp);
        if (editor_alloc_failed()) break;
        i += (size_t)n;
    }
}

void editor_insert_newline(Editor *ed, int before_cursor)
{
    if (!check_writable(ed)) return;
    TextBuffer *t = editor_active(ed);
    if (before_cursor) {
        if (!larr_insert(&t->buf, t->cur_line, NULL, 0)) return;
        t->cur_line++; /* keep the cursor on its original text */
    } else {
        Line *l = cur_line_ptr(ed);
        size_t taillen = l->len - t->cur_col;
        /* The tail is copied to the new line before it is cut from this
         * one, so a failed allocation loses nothing. */
        if (!larr_insert(&t->buf, t->cur_line + 1, l->text + t->cur_col, taillen))
            return;
        l = &t->buf.lines[t->cur_line]; /* may have been reallocated */
        line_delete_bytes(l, t->cur_col, taillen);
        t->cur_line++;
        t->cur_col = 0;
    }
    t->want_col = 0;
    t->modified = 1;
}

static void push_undo_cp(Editor *ed, int cp)
{
    /* ux (Manual 11.7): deletions are not kept for restoring. */
    if (ed->no_kill_stack) return;
    if (ed->undo.count >= UNDO_STACK_MAX) {
        memmove(&ed->undo.cp[0], &ed->undo.cp[1], (UNDO_STACK_MAX - 1) * sizeof(int));
        ed->undo.count = UNDO_STACK_MAX - 1;
    }
    ed->undo.cp[ed->undo.count++] = cp;
}

void editor_backspace(Editor *ed)
{
    if (!check_writable(ed)) return;
    TextBuffer *t = editor_active(ed);
    if (t->cur_col > 0) {
        Line *l = cur_line_ptr(ed);
        /* A base character and the marks hanging off it are one unit;
         * deleting half of a cluster would leave a stray mark. */
        size_t prev = grapheme_prev(l->text, l->len, t->cur_col);
        for (size_t q = prev; q < t->cur_col;) {
            int cp;
            int n = utf8_decode(l->text, l->len, q, &cp);
            if (n <= 0) break;
            push_undo_cp(ed, cp);
            q += (size_t)n;
        }
        line_delete_bytes(l, prev, t->cur_col - prev);
        t->cur_col = prev;
        t->want_col = utf8_byte_to_col(l, t->cur_col);
        t->modified = 1;
    } else if (t->cur_line > 0) {
        Line *l = cur_line_ptr(ed);
        Line *prevl = &t->buf.lines[t->cur_line - 1];
        size_t newcol = prevl->len;
        line_insert_bytes(prevl, prevl->len, l->text, l->len);
        larr_remove(&t->buf, t->cur_line);
        t->cur_line--;
        t->cur_col = newcol;
        t->want_col = utf8_byte_to_col(&t->buf.lines[t->cur_line], t->cur_col);
        t->modified = 1;
    }
}

void editor_delete_forward(Editor *ed)
{
    if (!check_writable(ed)) return;
    TextBuffer *t = editor_active(ed);
    Line *l = cur_line_ptr(ed);
    if (t->cur_col < l->len) {
        size_t end = grapheme_next(l->text, l->len, t->cur_col);
        for (size_t q = t->cur_col; q < end;) {
            int cp;
            int n = utf8_decode(l->text, l->len, q, &cp);
            if (n <= 0) break;
            push_undo_cp(ed, cp);
            q += (size_t)n;
        }
        line_delete_bytes(l, t->cur_col, end - t->cur_col);
        t->modified = 1;
    } else if (t->cur_line + 1 < t->buf.count) {
        Line *nextl = &t->buf.lines[t->cur_line + 1];
        line_insert_bytes(l, l->len, nextl->text, nextl->len);
        larr_remove(&t->buf, t->cur_line + 1);
        t->modified = 1;
    }
}

void editor_delete_to_line_start(Editor *ed)
{
    if (!check_writable(ed)) return;
    TextBuffer *t = editor_active(ed);
    Line *l = cur_line_ptr(ed);
    while (t->cur_col > 0) {
        size_t prev = grapheme_prev(l->text, l->len, t->cur_col);
        for (size_t q = prev; q < t->cur_col;) {
            int cp;
            int n = utf8_decode(l->text, l->len, q, &cp);
            if (n <= 0) break;
            push_undo_cp(ed, cp);
            q += (size_t)n;
        }
        line_delete_bytes(l, prev, t->cur_col - prev);
        t->cur_col = prev;
    }
    t->want_col = 0;
    t->modified = 1;
}

void editor_delete_to_line_end(Editor *ed)
{
    if (!check_writable(ed)) return;
    TextBuffer *t = editor_active(ed);
    Line *l = cur_line_ptr(ed);
    while (t->cur_col < l->len) {
        int cp;
        int n = utf8_decode(l->text, l->len, t->cur_col, &cp);
        push_undo_cp(ed, cp);
        line_delete_bytes(l, t->cur_col, (size_t)n);
    }
    t->modified = 1;
}

void editor_delete_word_backward(Editor *ed)
{
    if (!check_writable(ed)) return;
    TextBuffer *t = editor_active(ed);
    Line *l = cur_line_ptr(ed);
    if (t->cur_col == 0) { editor_backspace(ed); return; }
    size_t pos = t->cur_col;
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
    while (t->cur_col > pos) {
        size_t p2 = utf8_prev(l->text, l->len, t->cur_col);
        int c2;
        utf8_decode(l->text, l->len, p2, &c2);
        push_undo_cp(ed, c2);
        line_delete_bytes(l, p2, t->cur_col - p2);
        t->cur_col = p2;
    }
    t->want_col = utf8_byte_to_col(l, t->cur_col);
    t->modified = 1;
}

void editor_delete_word_forward(Editor *ed)
{
    if (!check_writable(ed)) return;
    TextBuffer *t = editor_active(ed);
    Line *l = cur_line_ptr(ed);
    if (t->cur_col >= l->len) { editor_delete_forward(ed); return; }
    size_t pos = t->cur_col;
    int cp;
    utf8_decode(l->text, l->len, pos, &cp);
    int wanted = is_word_cp(cp);
    while (pos < l->len) {
        int c2;
        int n = utf8_decode(l->text, l->len, pos, &c2);
        if (is_word_cp(c2) != wanted) break;
        pos += (size_t)n;
    }
    while (t->cur_col < pos) {
        int c2;
        int n = utf8_decode(l->text, l->len, t->cur_col, &c2);
        push_undo_cp(ed, c2);
        line_delete_bytes(l, t->cur_col, (size_t)n);
        pos -= (size_t)n;
    }
    t->modified = 1;
}

void editor_undo_char(Editor *ed)
{
    if (ed->undo.count == 0) { editor_set_status(ed, "Nothing to restore"); return; }
    int cp = ed->undo.cp[--ed->undo.count];
    if (cp == '\n') editor_insert_newline(ed, 0);
    else editor_insert_codepoint(ed, cp);
}

/* Ctrl+Q U: toggles the case of the block, or of the character under
 * the cursor when no block is active. */
void editor_case_convert(Editor *ed)
{
    if (!check_writable(ed)) return;
    TextBuffer *t = editor_active(ed);
    size_t l0, l1, c0, c1;
    if (!editor_block_range(ed, &l0, &l1, &c0, &c1)) {
        l0 = l1 = t->cur_line;
        c0 = t->cur_col;
        c1 = utf8_next(t->buf.lines[t->cur_line].text,
                       t->buf.lines[t->cur_line].len, t->cur_col);
    }
    for (size_t li = l0; li <= l1 && li < t->buf.count; li++) {
        Line *l = &t->buf.lines[li];
        size_t from = (li == l0) ? c0 : 0;
        size_t to = (li == l1) ? c1 : l->len;
        if (from > l->len) from = l->len;
        if (to > l->len) to = l->len;
        for (size_t p = from; p < to;) {
            int cp;
            int n = utf8_decode(l->text, l->len, p, &cp);
            if (n <= 0) break;
            int out = cp;
            if (cp >= 'a' && cp <= 'z') out = cp - 'a' + 'A';
            else if (cp >= 'A' && cp <= 'Z') out = cp - 'A' + 'a';
            if (out != cp) {
                char enc[4];
                int en = utf8_encode(out, enc);
                if (en == n) memcpy(l->text + p, enc, (size_t)n);
            }
            p += (size_t)n;
        }
    }
    t->block_mode = BLOCK_NONE;
    t->modified = 1;
}

/* Ctrl+K Z: fullwidth <-> halfwidth for ASCII-range characters. */
void editor_zenhan_convert(Editor *ed)
{
    if (!check_writable(ed)) return;
    TextBuffer *t = editor_active(ed);
    size_t l0, l1, c0, c1;
    if (!editor_block_range(ed, &l0, &l1, &c0, &c1)) {
        l0 = l1 = t->cur_line;
        c0 = 0;
        c1 = t->buf.lines[t->cur_line].len;
    }
    /* Decide the direction from the first convertible character. */
    int to_half = -1;
    for (size_t li = l0; li <= l1 && li < t->buf.count && to_half < 0; li++) {
        Line *l = &t->buf.lines[li];
        size_t from = (li == l0) ? c0 : 0;
        size_t to = (li == l1) ? c1 : l->len;
        if (to > l->len) to = l->len;
        for (size_t p = from; p < to;) {
            int cp;
            int n = utf8_decode(l->text, l->len, p, &cp);
            if (n <= 0) break;
            if (cp_to_halfwidth(cp) != cp) { to_half = 1; break; }
            if (cp_to_fullwidth(cp) != cp) { to_half = 0; break; }
            p += (size_t)n;
        }
    }
    if (to_half < 0) { editor_set_status(ed, "Nothing to convert"); return; }

    for (size_t li = l0; li <= l1 && li < t->buf.count; li++) {
        Line *l = &t->buf.lines[li];
        size_t from = (li == l0) ? c0 : 0;
        size_t to = (li == l1) ? c1 : l->len;
        if (from > l->len) from = l->len;
        if (to > l->len) to = l->len;
        for (size_t p = from; p < to;) {
            int cp;
            int n = utf8_decode(l->text, l->len, p, &cp);
            if (n <= 0) break;
            int out = to_half ? cp_to_halfwidth(cp) : cp_to_fullwidth(cp);
            if (out != cp) {
                char enc[4];
                int en = utf8_encode(out, enc);
                line_delete_bytes(l, p, (size_t)n);
                line_insert_bytes(l, p, enc, (size_t)en);
                if (to >= (size_t)n) to = to - (size_t)n + (size_t)en;
                p += (size_t)en;
            } else {
                p += (size_t)n;
            }
        }
    }
    t->block_mode = BLOCK_NONE;
    t->modified = 1;
    editor_set_status(ed, to_half ? "Converted to halfwidth" : "Converted to fullwidth");
}

/* ESC ]: strips trailing spaces and tabs, over the block if one is
 * active (Manual 4.6 recommends this after a rectangular cut). */
void editor_trim_trailing(Editor *ed)
{
    if (!check_writable(ed)) return;
    TextBuffer *t = editor_active(ed);
    size_t l0, l1, c0, c1;
    if (!editor_block_range(ed, &l0, &l1, &c0, &c1)) l0 = l1 = t->cur_line;
    size_t n = 0;
    for (size_t li = l0; li <= l1 && li < t->buf.count; li++) {
        Line *l = &t->buf.lines[li];
        while (l->len > 0 && (l->text[l->len - 1] == ' ' || l->text[l->len - 1] == '\t')) {
            l->len--;
            n++;
        }
    }
    if (t->cur_col > t->buf.lines[t->cur_line].len)
        t->cur_col = t->buf.lines[t->cur_line].len;
    t->block_mode = BLOCK_NONE;
    if (n) t->modified = 1;
    editor_set_status(ed, "Trimmed %zu character(s)", n);
}

/* Ctrl+K D: duplicates the current line below the cursor. */
void editor_dup_line(Editor *ed)
{
    if (!check_writable(ed)) return;
    TextBuffer *t = editor_active(ed);
    Line *l = &t->buf.lines[t->cur_line];
    larr_insert(&t->buf, t->cur_line + 1, l->text, l->len);
    t->cur_line++;
    t->modified = 1;
}

/* ---------------- Cursor movement ---------------- */

void editor_save_last_pos(TextBuffer *t)
{
    t->last_line = t->cur_line;
    t->last_col = t->cur_col;
}

void editor_move_left(Editor *ed)
{
    TextBuffer *t = editor_active(ed);
    if (t->cur_col > 0) {
        Line *l = cur_line_ptr(ed);
        t->cur_col = grapheme_prev(l->text, l->len, t->cur_col);
    } else if (t->cur_line > 0) {
        t->cur_line--;
        t->cur_col = t->buf.lines[t->cur_line].len;
    }
    t->want_col = utf8_byte_to_col(cur_line_ptr(ed), t->cur_col);
}

void editor_move_right(Editor *ed)
{
    TextBuffer *t = editor_active(ed);
    Line *l = cur_line_ptr(ed);
    if (t->cur_col < l->len) {
        t->cur_col = grapheme_next(l->text, l->len, t->cur_col);
    } else if (t->cur_line + 1 < t->buf.count) {
        t->cur_line++;
        t->cur_col = 0;
    }
    t->want_col = utf8_byte_to_col(cur_line_ptr(ed), t->cur_col);
}

static void move_to_want_col(Editor *ed)
{
    TextBuffer *t = editor_active(ed);
    Line *l = cur_line_ptr(ed);
    t->cur_col = utf8_col_to_byte(l, t->want_col);
}

void editor_move_up(Editor *ed)
{
    TextBuffer *t = editor_active(ed);
    if (t->cur_line == 0) return;
    t->cur_line--;
    move_to_want_col(ed);
}

void editor_move_down(Editor *ed)
{
    TextBuffer *t = editor_active(ed);
    if (t->cur_line + 1 >= t->buf.count) return;
    t->cur_line++;
    move_to_want_col(ed);
}

void editor_move_line_start(Editor *ed)
{
    TextBuffer *t = editor_active(ed);
    t->cur_col = 0;
    t->want_col = 0;
}

void editor_move_line_end(Editor *ed)
{
    TextBuffer *t = editor_active(ed);
    Line *l = cur_line_ptr(ed);
    t->cur_col = l->len;
    t->want_col = utf8_byte_to_col(l, t->cur_col);
}

void editor_move_word_left(Editor *ed)
{
    TextBuffer *t = editor_active(ed);
    editor_move_left(ed);
    Line *l = cur_line_ptr(ed);
    while (t->cur_col > 0) {
        size_t prev = utf8_prev(l->text, l->len, t->cur_col);
        int cp;
        utf8_decode(l->text, l->len, prev, &cp);
        if (cp == ' ' || cp == '\t') { t->cur_col = prev; continue; }
        break;
    }
    if (t->cur_col > 0) {
        int cp0;
        size_t p = utf8_prev(l->text, l->len, t->cur_col);
        utf8_decode(l->text, l->len, p, &cp0);
        int wanted = is_word_cp(cp0);
        while (t->cur_col > 0) {
            size_t prev = utf8_prev(l->text, l->len, t->cur_col);
            int cp;
            utf8_decode(l->text, l->len, prev, &cp);
            if (is_word_cp(cp) != wanted) break;
            t->cur_col = prev;
        }
    }
    t->want_col = utf8_byte_to_col(l, t->cur_col);
}

void editor_move_word_right(Editor *ed)
{
    TextBuffer *t = editor_active(ed);
    Line *l = cur_line_ptr(ed);
    while (t->cur_col < l->len) {
        int cp;
        int n = utf8_decode(l->text, l->len, t->cur_col, &cp);
        if (cp == ' ' || cp == '\t') { t->cur_col += (size_t)n; continue; }
        break;
    }
    if (t->cur_col < l->len) {
        int cp0;
        utf8_decode(l->text, l->len, t->cur_col, &cp0);
        int wanted = is_word_cp(cp0);
        while (t->cur_col < l->len) {
            int cp;
            int n = utf8_decode(l->text, l->len, t->cur_col, &cp);
            if (is_word_cp(cp) != wanted) break;
            t->cur_col += (size_t)n;
        }
    } else if (t->cur_line + 1 < t->buf.count) {
        t->cur_line++;
        t->cur_col = 0;
        l = cur_line_ptr(ed);
    }
    t->want_col = utf8_byte_to_col(l, t->cur_col);
}

void editor_move_buffer_start(Editor *ed)
{
    TextBuffer *t = editor_active(ed);
    editor_save_last_pos(t);
    t->cur_line = 0;
    t->cur_col = 0;
    t->want_col = 0;
}

void editor_move_buffer_end(Editor *ed)
{
    TextBuffer *t = editor_active(ed);
    editor_save_last_pos(t);
    t->cur_line = t->buf.count - 1;
    t->cur_col = t->buf.lines[t->cur_line].len;
    t->want_col = utf8_byte_to_col(&t->buf.lines[t->cur_line], t->cur_col);
}

void editor_goto_line(Editor *ed, size_t line)
{
    TextBuffer *t = editor_active(ed);
    if (t->buf.count == 0) return;
    editor_save_last_pos(t);
    if (line >= t->buf.count) line = t->buf.count - 1;
    t->cur_line = line;
    move_to_want_col(ed);
}

void editor_move_page_up(Editor *ed, int page_rows)
{
    TextBuffer *t = editor_active(ed);
    if (page_rows < 1) page_rows = 1;
    if ((size_t)page_rows >= t->cur_line) t->cur_line = 0;
    else t->cur_line -= (size_t)page_rows;
    if ((size_t)page_rows >= t->top_line) t->top_line = 0;
    else t->top_line -= (size_t)page_rows;
    move_to_want_col(ed);
}

void editor_move_page_down(Editor *ed, int page_rows)
{
    TextBuffer *t = editor_active(ed);
    if (page_rows < 1) page_rows = 1;
    t->cur_line += (size_t)page_rows;
    if (t->cur_line >= t->buf.count) t->cur_line = t->buf.count - 1;
    t->top_line += (size_t)page_rows;
    if (t->top_line >= t->buf.count) t->top_line = t->buf.count ? t->buf.count - 1 : 0;
    move_to_want_col(ed);
}

/* Shift+PgUp / Shift+PgDn: scroll without moving the cursor off screen. */
void editor_roll(Editor *ed, int delta)
{
    TextBuffer *t = editor_active(ed);
    if (delta < 0) {
        size_t d = (size_t)(-delta);
        t->top_line = (d >= t->top_line) ? 0 : t->top_line - d;
    } else {
        t->top_line += (size_t)delta;
        if (t->top_line >= t->buf.count)
            t->top_line = t->buf.count ? t->buf.count - 1 : 0;
    }
    if (t->cur_line < t->top_line) {
        t->cur_line = t->top_line;
        move_to_want_col(ed);
    }
}

/* Ctrl+Q [: jumps to the bracket matching the one under the cursor. */
void editor_match_bracket(Editor *ed)
{
    static const char *opens = "([{<";
    static const char *closes = ")]}>";
    TextBuffer *t = editor_active(ed);
    Line *l = cur_line_ptr(ed);
    if (t->cur_col >= l->len) { editor_set_status(ed, "No bracket here"); return; }

    int cp;
    utf8_decode(l->text, l->len, t->cur_col, &cp);
    const char *po = strchr(opens, cp);
    const char *pc = strchr(closes, cp);
    if (!po && !pc) { editor_set_status(ed, "No bracket here"); return; }

    int dir = po ? 1 : -1;
    int open_cp = po ? cp : opens[pc - closes];
    int close_cp = po ? closes[po - opens] : cp;
    int depth = 0;
    size_t li = t->cur_line, ci = t->cur_col;

    for (;;) {
        Line *cl = &t->buf.lines[li];
        int c2;
        if (ci < cl->len) {
            utf8_decode(cl->text, cl->len, ci, &c2);
            if (c2 == open_cp) depth += 1;
            else if (c2 == close_cp) depth -= 1;
            if (depth == 0) {
                editor_save_last_pos(t);
                t->cur_line = li;
                t->cur_col = ci;
                t->want_col = utf8_byte_to_col(cl, ci);
                return;
            }
        }
        if (dir > 0) {
            if (ci < cl->len) ci = utf8_next(cl->text, cl->len, ci);
            else if (li + 1 < t->buf.count) { li++; ci = 0; }
            else break;
        } else {
            if (ci > 0) ci = utf8_prev(cl->text, cl->len, ci);
            else if (li > 0) { li--; ci = t->buf.lines[li].len; }
            else break;
        }
    }
    editor_set_status(ed, "No matching bracket");
}

void editor_goto_last_pos(Editor *ed)
{
    TextBuffer *t = editor_active(ed);
    size_t ll = t->last_line, lc = t->last_col;
    editor_save_last_pos(t);
    if (ll >= t->buf.count) ll = t->buf.count - 1;
    t->cur_line = ll;
    Line *l = &t->buf.lines[ll];
    t->cur_col = (lc > l->len) ? l->len : lc;
    t->want_col = utf8_byte_to_col(l, t->cur_col);
}

void editor_set_mark(Editor *ed, int n)
{
    if (n < 0 || n >= MARK_COUNT) return;
    TextBuffer *t = editor_active(ed);
    t->mark_set[n] = 1;
    t->mark_line[n] = t->cur_line;
    t->mark_col[n] = t->cur_col;
    editor_set_status(ed, "Mark %d set", n);
}

void editor_jump_mark(Editor *ed, int n)
{
    if (n < 0 || n >= MARK_COUNT) return;
    TextBuffer *t = editor_active(ed);
    if (!t->mark_set[n]) { editor_set_status(ed, "Mark %d is not set", n); return; }
    editor_save_last_pos(t);
    size_t ml = t->mark_line[n];
    if (ml >= t->buf.count) ml = t->buf.count - 1;
    t->cur_line = ml;
    Line *l = &t->buf.lines[ml];
    t->cur_col = (t->mark_col[n] > l->len) ? l->len : t->mark_col[n];
    t->want_col = utf8_byte_to_col(l, t->cur_col);
}

void text_ensure_visible(TextBuffer *t, int text_rows, int text_cols)
{
    if (text_rows < 1) text_rows = 1;
    if (text_cols < 1) text_cols = 1;
    if (t->cur_line >= t->buf.count) t->cur_line = t->buf.count ? t->buf.count - 1 : 0;
    if (t->cur_line < t->top_line) t->top_line = t->cur_line;
    if (t->cur_line >= t->top_line + (size_t)text_rows)
        t->top_line = t->cur_line - (size_t)text_rows + 1;
    size_t cursor_col = utf8_byte_to_col(&t->buf.lines[t->cur_line], t->cur_col);
    if (cursor_col < t->left_col) t->left_col = cursor_col;
    if (cursor_col >= t->left_col + (size_t)text_cols)
        t->left_col = cursor_col - (size_t)text_cols + 1;
}

/* ---------------- Block / cut & paste ---------------- */

void editor_toggle_block(Editor *ed, BlockMode mode)
{
    TextBuffer *t = editor_active(ed);
    if (t->block_mode != BLOCK_NONE) {
        t->block_mode = BLOCK_NONE;
        editor_set_status(ed, "Block cleared");
        return;
    }
    t->block_mode = mode;
    t->block_anchor_line = t->cur_line;
    t->block_anchor_col = (mode == BLOCK_RECT)
        ? utf8_byte_to_col(&t->buf.lines[t->cur_line], t->cur_col)
        : t->cur_col;
    editor_set_status(ed, mode == BLOCK_RECT ? "Rectangular block" : "Block mark set");
}

/* A block that was started as a line block becomes a character block as
 * soon as the cursor moves off the anchor column (Manual 2.7). */
static BlockMode block_effective_mode(TextBuffer *t)
{
    if (t->block_mode == BLOCK_NONE) return BLOCK_NONE;
    if (t->block_mode == BLOCK_RECT) return BLOCK_RECT;
    if (t->cur_col == t->block_anchor_col) return BLOCK_LINE;
    return BLOCK_CHAR;
}

int editor_block_range(Editor *ed, size_t *l0, size_t *l1,
                       size_t *c0, size_t *c1)
{
    BlockMode m;
    return text_block_range(editor_active(ed), l0, l1, c0, c1, &m);
}

int text_block_range(TextBuffer *t, size_t *l0, size_t *l1,
                     size_t *c0, size_t *c1, BlockMode *mode_out)
{
    BlockMode m = block_effective_mode(t);
    if (mode_out) *mode_out = m;
    if (m == BLOCK_NONE) return 0;

    size_t al = t->block_anchor_line, ac = t->block_anchor_col;
    size_t cl = t->cur_line, cc = t->cur_col;
    if (m == BLOCK_RECT) cc = utf8_byte_to_col(&t->buf.lines[cl], cc);

    if (al < cl || (al == cl && ac <= cc)) {
        *l0 = al; *l1 = cl; *c0 = ac; *c1 = cc;
    } else {
        *l0 = cl; *l1 = al; *c0 = cc; *c1 = ac;
    }
    if (m == BLOCK_RECT) {
        size_t lo = (*c0 < *c1) ? *c0 : *c1;
        size_t hi = (*c0 < *c1) ? *c1 : *c0;
        *c0 = lo; *c1 = hi;
    } else if (m == BLOCK_LINE) {
        *c0 = 0;
        *c1 = (*l1 < t->buf.count) ? t->buf.lines[*l1].len : 0;
    }
    if (*l1 >= t->buf.count) *l1 = t->buf.count ? t->buf.count - 1 : 0;
    return 1;
}

static void kill_push_take(Editor *ed, char *text, size_t len,
                           BlockMode mode, size_t rect_width)
{
    /* ux (Manual 11.7): cut text is discarded instead of stacked. */
    if (ed->no_kill_stack) {
        free(text);
        return;
    }
    if (ed->kill_stack_top + 1 >= KILL_STACK_MAX) {
        register_free(&ed->kill_stack[0]);
        memmove(&ed->kill_stack[0], &ed->kill_stack[1],
                (KILL_STACK_MAX - 1) * sizeof(Register));
        ed->kill_stack_top--;
    }
    ed->kill_stack_top++;
    ed->kill_stack[ed->kill_stack_top].text = text;
    ed->kill_stack[ed->kill_stack_top].len = len;
    ed->kill_stack[ed->kill_stack_top].mode = mode;
    ed->kill_stack[ed->kill_stack_top].rect_width = rect_width;
}

/* Serializes the current block (or the cursor line when no block is
 * active) into a malloc'd '\n'-joined buffer. When `remove` is set the
 * text is also deleted from the buffer. */
static char *capture_block(Editor *ed, int remove, size_t *out_len,
                           BlockMode *out_mode, size_t *out_rectw)
{
    TextBuffer *t = editor_active(ed);
    size_t l0, l1, c0, c1;
    BlockMode m = block_effective_mode(t);
    if (m == BLOCK_NONE) {
        l0 = l1 = t->cur_line;
        c0 = 0;
        c1 = t->buf.lines[l1].len;
        m = BLOCK_LINE;
    } else {
        editor_block_range(ed, &l0, &l1, &c0, &c1);
    }
    *out_mode = m;
    *out_rectw = (m == BLOCK_RECT) ? (c1 - c0) : 0;

    /* Measure. */
    size_t total = 0;
    for (size_t li = l0; li <= l1 && li < t->buf.count; li++) {
        Line *l = &t->buf.lines[li];
        if (m == BLOCK_RECT) {
            size_t b0 = utf8_col_to_byte(l, c0), b1 = utf8_col_to_byte(l, c1);
            total += (b1 > b0 ? b1 - b0 : 0) + 1;
        } else if (m == BLOCK_CHAR) {
            size_t from = (li == l0) ? c0 : 0;
            size_t to = (li == l1) ? c1 : l->len;
            if (from > l->len) from = l->len;
            if (to > l->len) to = l->len;
            total += (to > from ? to - from : 0) + 1;
        } else {
            total += l->len + 1;
        }
    }
    char *out = (char *)try_malloc(total ? total : 1);
    if (!out) { *out_len = 0; return NULL; }

    size_t o = 0;
    for (size_t li = l0; li <= l1 && li < t->buf.count; li++) {
        Line *l = &t->buf.lines[li];
        size_t from, to;
        if (m == BLOCK_RECT) {
            from = utf8_col_to_byte(l, c0);
            to = utf8_col_to_byte(l, c1);
        } else if (m == BLOCK_CHAR) {
            from = (li == l0) ? c0 : 0;
            to = (li == l1) ? c1 : l->len;
        } else {
            from = 0;
            to = l->len;
        }
        if (from > l->len) from = l->len;
        if (to > l->len) to = l->len;
        if (to > from) {
            memcpy(out + o, l->text + from, to - from);
            o += to - from;
        }
        out[o++] = '\n';
    }
    *out_len = o;

    if (remove) {
        if (m == BLOCK_RECT) {
            for (size_t li = l0; li <= l1 && li < t->buf.count; li++)
                line_delete_cols(&t->buf.lines[li], c0, c1);
            t->cur_line = l0;
            t->cur_col = utf8_col_to_byte(&t->buf.lines[l0], c0);
        } else if (m == BLOCK_CHAR) {
            if (l0 == l1) {
                line_delete_bytes(&t->buf.lines[l0], c0, c1 - c0);
            } else {
                Line *first = &t->buf.lines[l0];
                Line *last = &t->buf.lines[l1];
                size_t tail_from = (c1 > last->len) ? last->len : c1;
                line_delete_bytes(first, c0, first->len - c0);
                line_insert_bytes(first, first->len, last->text + tail_from,
                                  last->len - tail_from);
                for (size_t k = l0 + 1; k <= l1 && t->buf.count > l0 + 1; k++)
                    larr_remove(&t->buf, l0 + 1);
            }
            t->cur_line = l0;
            t->cur_col = c0;
        } else {
            size_t n = l1 - l0 + 1;
            for (size_t i = 0; i < n; i++) larr_remove(&t->buf, l0);
            if (t->buf.count == 0) larr_insert(&t->buf, 0, NULL, 0);
            t->cur_line = (l0 < t->buf.count) ? l0 : t->buf.count - 1;
            t->cur_col = 0;
        }
        t->modified = 1;
    }
    t->block_mode = BLOCK_NONE;
    return out;
}

/* Inserts a captured register at the cursor. */
static void insert_register(Editor *ed, const Register *r)
{
    if (!r->text || r->len == 0) return;
    TextBuffer *t = editor_active(ed);

    if (r->mode == BLOCK_RECT) {
        size_t col = utf8_byte_to_col(&t->buf.lines[t->cur_line], t->cur_col);
        size_t pos = 0, li = t->cur_line;
        while (pos < r->len) {
            size_t nl = pos;
            while (nl < r->len && r->text[nl] != '\n') nl++;
            while (li >= t->buf.count) larr_insert(&t->buf, t->buf.count, NULL, 0);
            line_insert_at_col(&t->buf.lines[li], col, r->text + pos, nl - pos);
            li++;
            pos = nl + 1;
        }
    } else if (r->mode == BLOCK_CHAR) {
        /* The trailing '\n' of the last fragment is an artifact of the
         * capture format, not part of the text. */
        size_t len = r->len;
        if (len && r->text[len - 1] == '\n') len--;
        editor_insert_text(ed, r->text, len);
    } else {
        size_t pos = 0, at = t->cur_line;
        while (pos < r->len) {
            size_t nl = pos;
            while (nl < r->len && r->text[nl] != '\n') nl++;
            larr_insert(&t->buf, at, r->text + pos, nl - pos);
            at++;
            pos = nl + 1;
        }
        t->cur_line = (at < t->buf.count) ? at : t->buf.count - 1;
        t->cur_col = 0;
    }
    t->modified = 1;
}

void editor_cut(Editor *ed)
{
    if (!check_writable(ed)) return;
    size_t len, rectw;
    BlockMode mode;
    char *data = capture_block(ed, 1, &len, &mode, &rectw);
    if (!data) return;
    kill_push_take(ed, data, len, mode, rectw);
    TextBuffer *t = editor_active(ed);
    t->want_col = utf8_byte_to_col(&t->buf.lines[t->cur_line], t->cur_col);
}

void editor_uncut(Editor *ed)
{
    if (!check_writable(ed)) return;
    if (ed->kill_stack_top < 0) { editor_set_status(ed, "Nothing to restore"); return; }
    Register *r = &ed->kill_stack[ed->kill_stack_top];
    insert_register(ed, r);
    register_free(r);
    ed->kill_stack_top--;
}

void editor_copy_to_register(Editor *ed)
{
    size_t len, rectw;
    BlockMode mode;
    char *data = capture_block(ed, 0, &len, &mode, &rectw);
    if (!data) return;
    register_free(&ed->named_reg);
    ed->named_reg.text = data;
    ed->named_reg.len = len;
    ed->named_reg.mode = mode;
    ed->named_reg.rect_width = rectw;
    editor_set_status(ed, "Copied to the block register");
}

void editor_paste_register(Editor *ed)
{
    if (!check_writable(ed)) return;
    if (!ed->named_reg.text) { editor_set_status(ed, "Nothing copied"); return; }
    insert_register(ed, &ed->named_reg);
}

void editor_clear_stack(Editor *ed)
{
    for (int i = 0; i <= ed->kill_stack_top; i++) register_free(&ed->kill_stack[i]);
    ed->kill_stack_top = -1;
    editor_set_status(ed, "Text stack cleared");
}

/* Ctrl+Q B: jump between the two ends of the block. */
void editor_block_jump(Editor *ed)
{
    TextBuffer *t = editor_active(ed);
    if (t->block_mode == BLOCK_NONE) { editor_set_status(ed, "No block"); return; }
    size_t al = t->block_anchor_line, ac = t->block_anchor_col;
    size_t cl = t->cur_line, cc = t->cur_col;
    if (t->block_mode == BLOCK_RECT) {
        t->block_anchor_col = utf8_byte_to_col(&t->buf.lines[cl], cc);
        t->cur_col = utf8_col_to_byte(&t->buf.lines[al], ac);
    } else {
        t->block_anchor_col = cc;
        t->cur_col = ac;
    }
    t->block_anchor_line = cl;
    t->cur_line = al;
    if (t->cur_line >= t->buf.count) t->cur_line = t->buf.count - 1;
    Line *l = &t->buf.lines[t->cur_line];
    if (t->cur_col > l->len) t->cur_col = l->len;
    t->want_col = utf8_byte_to_col(l, t->cur_col);
}

/* ---------------- Search ---------------- */

void editor_set_search(Editor *ed, const char *s)
{
    size_t n = strlen(s);
    if (n >= sizeof(ed->search)) n = sizeof(ed->search) - 1;
    memcpy(ed->search, s, n);
    ed->search[n] = 0;
    ed->search_len = (int)n;
    ed->grab_active = 0;
    ed->paging = PAGING_SEARCH; /* setting a string switches to search mode */
}

/* Finds `needle` in the line, honoring the regex and ignore-case flags.
 * `re` may be NULL for a literal search. */
static int line_find(const Editor *ed, const Regex *re, const Line *l,
                     size_t from, size_t *ms, size_t *me)
{
    if (re) {
        RegexMatch m;
        if (!regex_search(re, l->text, l->len, from, &m)) return 0;
        *ms = m.start[0];
        *me = m.end[0];
        return 1;
    }
    size_t nlen = (size_t)ed->search_len;
    if (nlen == 0 || from > l->len || from + nlen > l->len) return 0;
    for (size_t i = from; i + nlen <= l->len; i++) {
        int ok = 1;
        for (size_t j = 0; j < nlen; j++) {
            char a = l->text[i + j], b = ed->search[j];
            if (ed->search_icase) {
                if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
                if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
            }
            if (a != b) { ok = 0; break; }
        }
        if (ok) { *ms = i; *me = i + nlen; return 1; }
    }
    return 0;
}

static Regex *make_regex(const Editor *ed)
{
    if (!ed->search_regex) return NULL;
    return regex_compile(ed->search, (size_t)ed->search_len, ed->search_icase);
}

int editor_search_forward(Editor *ed)
{
    TextBuffer *t = editor_active(ed);
    if (ed->search_len == 0) { editor_set_status(ed, "No search string"); return 0; }
    Regex *re = make_regex(ed);
    if (ed->search_regex && !re) {
        editor_set_status(ed, "Bad regular expression: %s", ed->search);
        return 0;
    }
    size_t start_col = t->cur_col + 1;
    for (size_t li = t->cur_line; li < t->buf.count; li++) {
        Line *l = &t->buf.lines[li];
        size_t from = (li == t->cur_line) ? start_col : 0;
        size_t ms, me;
        if (from <= l->len && line_find(ed, re, l, from, &ms, &me)) {
            editor_save_last_pos(t);
            t->cur_line = li;
            t->cur_col = ms;
            t->want_col = utf8_byte_to_col(l, ms);
            regex_free(re);
            editor_set_status(ed, "Found: %s", ed->search);
            return 1;
        }
    }
    regex_free(re);
    editor_set_status(ed, "String not found");
    return 0;
}

int editor_search_backward(Editor *ed)
{
    TextBuffer *t = editor_active(ed);
    if (ed->search_len == 0) { editor_set_status(ed, "No search string"); return 0; }
    Regex *re = make_regex(ed);
    if (ed->search_regex && !re) {
        editor_set_status(ed, "Bad regular expression: %s", ed->search);
        return 0;
    }
    for (size_t li = t->cur_line + 1; li-- > 0;) {
        Line *l = &t->buf.lines[li];
        size_t limit = (li == t->cur_line) ? t->cur_col : l->len + 1;
        size_t best = 0;
        int found = 0;
        size_t from = 0, ms, me;
        while (line_find(ed, re, l, from, &ms, &me)) {
            if (ms >= limit) break;
            best = ms;
            found = 1;
            from = (me > ms) ? me : ms + 1;
            if (from > l->len) break;
        }
        if (found) {
            editor_save_last_pos(t);
            t->cur_line = li;
            t->cur_col = best;
            t->want_col = utf8_byte_to_col(l, best);
            regex_free(re);
            editor_set_status(ed, "Found: %s", ed->search);
            return 1;
        }
        if (li == 0) break;
    }
    regex_free(re);
    editor_set_status(ed, "String not found");
    return 0;
}

/* Ctrl+L: takes the word at the cursor as the search string. Repeating
 * the command appends the following word (Manual 2.8). */
void editor_grab_word_as_search(Editor *ed)
{
    TextBuffer *t = editor_active(ed);
    size_t l0, l1, c0, c1;

    /* With a block active, the block text becomes the search string. */
    if (editor_block_range(ed, &l0, &l1, &c0, &c1) && l0 == l1) {
        Line *l = &t->buf.lines[l0];
        size_t n = (c1 > c0) ? c1 - c0 : 0;
        if (n >= sizeof(ed->search)) n = sizeof(ed->search) - 1;
        memcpy(ed->search, l->text + c0, n);
        ed->search[n] = 0;
        ed->search_len = (int)n;
        t->block_mode = BLOCK_NONE;
        ed->grab_active = 0;
        ed->paging = PAGING_SEARCH;
        editor_set_status(ed, "Search: %s", ed->search);
        return;
    }

    Line *l = cur_line_ptr(ed);
    size_t start, end;
    if (ed->grab_active && ed->grab_line == t->cur_line) {
        /* Extend the previous grab with the next word. */
        start = t->cur_col;
        end = ed->grab_end;
        while (end < l->len) {
            int cp;
            int n = utf8_decode(l->text, l->len, end, &cp);
            if (is_word_cp(cp)) break;
            end += (size_t)n;
        }
        while (end < l->len) {
            int cp;
            int n = utf8_decode(l->text, l->len, end, &cp);
            if (!is_word_cp(cp)) break;
            end += (size_t)n;
        }
    } else {
        start = t->cur_col;
        if (start >= l->len && start > 0) start = utf8_prev(l->text, l->len, start);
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
        t->cur_col = start;
    }

    if (end > start) {
        size_t n = end - start;
        if (n >= sizeof(ed->search)) n = sizeof(ed->search) - 1;
        memcpy(ed->search, l->text + start, n);
        ed->search[n] = 0;
        ed->search_len = (int)n;
        ed->grab_active = 1;
        ed->grab_line = t->cur_line;
        ed->grab_end = end;
        ed->paging = PAGING_SEARCH;
        editor_set_status(ed, "Search: %s", ed->search);
    } else {
        editor_set_status(ed, "No word at the cursor");
    }
}

void editor_cycle_paging(Editor *ed)
{
    ed->paging = (PagingMode)((ed->paging + 1) % 3);
    editor_set_status(ed, "Paging mode: %s",
                      ed->paging == PAGING_SEARCH ? "S (search)" :
                      ed->paging == PAGING_PAGE ? "P (paging)" : "C (title search)");
}

/* Title search: moves to the next/previous line that starts with the
 * title string (Manual 4.1). */
int editor_title_search(Editor *ed, int back)
{
    TextBuffer *t = editor_active(ed);
    if (ed->title_len == 0) { editor_set_status(ed, "No title string"); return 0; }
    size_t n = (size_t)ed->title_len;

    if (back) {
        for (size_t li = t->cur_line; li-- > 0;) {
            Line *l = &t->buf.lines[li];
            if (l->len >= n && memcmp(l->text, ed->title, n) == 0) {
                editor_save_last_pos(t);
                t->cur_line = li;
                t->cur_col = 0;
                t->want_col = 0;
                return 1;
            }
        }
    } else {
        for (size_t li = t->cur_line + 1; li < t->buf.count; li++) {
            Line *l = &t->buf.lines[li];
            if (l->len >= n && memcmp(l->text, ed->title, n) == 0) {
                editor_save_last_pos(t);
                t->cur_line = li;
                t->cur_col = 0;
                t->want_col = 0;
                return 1;
            }
        }
    }
    editor_set_status(ed, "Title not found");
    return 0;
}

/* ---------------- Replace ---------------- */

int editor_replace(Editor *ed, int scope, ReplaceConfirmFn confirm_cb, void *ctx)
{
    TextBuffer *t = editor_active(ed);
    if (ed->search_len == 0) { editor_set_status(ed, "No search string"); return 0; }
    if (t->readonly) { editor_set_status(ed, "Read only"); return 0; }

    Regex *re = make_regex(ed);
    if (ed->search_regex && !re) {
        editor_set_status(ed, "Bad regular expression: %s", ed->search);
        return 0;
    }

    size_t first = 0, last = t->buf.count ? t->buf.count - 1 : 0;
    size_t bc0 = 0, bc1 = 0;
    BlockMode bm = BLOCK_NONE;
    if (scope == 2) {
        size_t l0, l1, c0, c1;
        if (!editor_block_range(ed, &l0, &l1, &c0, &c1)) {
            regex_free(re);
            editor_set_status(ed, "No block");
            return 0;
        }
        bm = block_effective_mode(t);
        first = l0; last = l1; bc0 = c0; bc1 = c1;
    } else if (scope == 1) {
        first = t->cur_line;
    }

    int count = 0;
    int aborted = 0;
    for (size_t li = first; li <= last && li < t->buf.count && !aborted; li++) {
        Line *l = &t->buf.lines[li];
        size_t from = 0;
        if (scope == 1 && li == t->cur_line) from = t->cur_col;
        if (scope == 2) {
            if (bm == BLOCK_CHAR && li == first) from = bc0;
            else if (bm == BLOCK_RECT) from = utf8_col_to_byte(l, bc0);
        }
        for (;;) {
            size_t ms, me;
            if (!line_find(ed, re, l, from, &ms, &me)) break;

            /* Respect the right-hand bound of a character/rect block. */
            if (scope == 2) {
                size_t limit = l->len;
                if (bm == BLOCK_CHAR && li == last) limit = bc1;
                else if (bm == BLOCK_RECT) limit = utf8_col_to_byte(l, bc1);
                if (me > limit) break;
            }

            char rep[SEARCH_MAX * 4];
            size_t replen;
            if (ed->search_regex) {
                RegexMatch m;
                if (!regex_match_at(re, l->text, l->len, ms, &m)) break;
                replen = regex_expand(ed->replace, (size_t)ed->replace_len,
                                      l->text, &m, rep, sizeof(rep));
            } else {
                replen = (size_t)ed->replace_len;
                if (replen > sizeof(rep)) replen = sizeof(rep);
                memcpy(rep, ed->replace, replen);
            }

            if (confirm_cb) {
                /* Show the hit before asking. */
                t->cur_line = li;
                t->cur_col = ms;
                t->want_col = utf8_byte_to_col(l, ms);
                int answer = confirm_cb(ed, ctx);
                l = &t->buf.lines[li]; /* the callback may redraw only */
                if (answer < 0) { aborted = 1; break; }
                if (answer == 0) {
                    from = (me > ms) ? me : ms + 1;
                    if (from > l->len) break;
                    continue;
                }
            }

            size_t old_len = l->len;
            line_delete_bytes(l, ms, me - ms);
            line_insert_bytes(l, ms, rep, replen);
            count++;
            t->modified = 1;
            from = ms + replen;
            if (me == ms) {
                /* A pattern that matched nothing has to be stepped past,
                 * or the insertion would keep growing the line and the
                 * scan would never reach its end. */
                if (ms >= old_len) break;
                from = utf8_next(l->text, l->len, from);
            }
            if (from > l->len) break;
        }
    }

    regex_free(re);
    t->block_mode = BLOCK_NONE;
    if (count > 0) {
        t->cur_line = (first < t->buf.count) ? first : t->buf.count - 1;
        if (t->cur_col > t->buf.lines[t->cur_line].len)
            t->cur_col = t->buf.lines[t->cur_line].len;
    }
    editor_set_status(ed, "Replaced %d occurrence(s)%s", count,
                      aborted ? " (aborted)" : "");
    return count;
}

/* ---------------- Non-interactive command dispatch ---------------- */

int editor_exec(Editor *ed, Command cmd, int arg)
{
    switch (cmd) {
    case CMD_LEFT:            editor_move_left(ed); return 1;
    case CMD_RIGHT:           editor_move_right(ed); return 1;
    case CMD_UP:              editor_move_up(ed); return 1;
    case CMD_DOWN:            editor_move_down(ed); return 1;
    case CMD_WORD_LEFT:       editor_move_word_left(ed); return 1;
    case CMD_WORD_RIGHT:      editor_move_word_right(ed); return 1;
    case CMD_LINE_START:      editor_move_line_start(ed); return 1;
    case CMD_LINE_END:        editor_move_line_end(ed); return 1;
    case CMD_FILE_TOP:        editor_move_buffer_start(ed); return 1;
    case CMD_FILE_END:        editor_move_buffer_end(ed); return 1;
    case CMD_PAGE_UP:         editor_move_page_up(ed, arg); return 1;
    case CMD_PAGE_DOWN:       editor_move_page_down(ed, arg); return 1;
    case CMD_ROLL_UP:         editor_roll(ed, -(arg ? arg : 1)); return 1;
    case CMD_ROLL_DOWN:       editor_roll(ed, arg ? arg : 1); return 1;
    case CMD_GOTO_LINE:       editor_goto_line(ed, (size_t)(arg > 0 ? arg - 1 : 0)); return 1;
    /* `arg` is the pane height / width, which only the renderer knows. */
    case CMD_SCREEN_TOP:      editor_goto_line(ed, editor_active(ed)->top_line); return 1;
    case CMD_SCREEN_BOTTOM: {
        TextBuffer *t = editor_active(ed);
        editor_goto_line(ed, t->top_line + (size_t)(arg > 0 ? arg - 1 : 0));
        return 1;
    }
    case CMD_SCREEN_LEFT: {
        TextBuffer *t = editor_active(ed);
        t->cur_col = utf8_col_to_byte(&t->buf.lines[t->cur_line], t->left_col);
        t->want_col = t->left_col;
        return 1;
    }
    case CMD_SCREEN_RIGHT: {
        TextBuffer *t = editor_active(ed);
        size_t col = t->left_col + (size_t)(arg > 0 ? arg - 1 : 0);
        t->cur_col = utf8_col_to_byte(&t->buf.lines[t->cur_line], col);
        t->want_col = utf8_byte_to_col(&t->buf.lines[t->cur_line], t->cur_col);
        return 1;
    }
    case CMD_LAST_POS:        editor_goto_last_pos(ed); return 1;
    case CMD_MATCH_BRACKET:   editor_match_bracket(ed); return 1;

    case CMD_RETURN:          editor_insert_newline(ed, 0); return 1;
    case CMD_INSERT_LINE:     editor_insert_newline(ed, 1); return 1;
    case CMD_TAB:             editor_insert_codepoint(ed, '\t'); return 1;
    case CMD_INSERT_MODE:     ed->insert_mode = !ed->insert_mode; return 1;
    case CMD_BACKSPACE:       editor_backspace(ed); return 1;
    case CMD_DELETE:          editor_delete_forward(ed); return 1;
    case CMD_DEL_WORD_LEFT:   editor_delete_word_backward(ed); return 1;
    case CMD_DEL_WORD_RIGHT:  editor_delete_word_forward(ed); return 1;
    case CMD_DEL_TO_LINE_START: editor_delete_to_line_start(ed); return 1;
    case CMD_DEL_TO_LINE_END: editor_delete_to_line_end(ed); return 1;
    case CMD_UNDO_CHAR:       editor_undo_char(ed); return 1;
    case CMD_CASE_CONVERT:    editor_case_convert(ed); return 1;
    case CMD_ZENHAN:          editor_zenhan_convert(ed); return 1;
    case CMD_TRIM_TRAILING:   editor_trim_trailing(ed); return 1;
    case CMD_DUP_LINE:        editor_dup_line(ed); return 1;

    case CMD_BLOCK:           editor_toggle_block(ed, BLOCK_LINE); return 1;
    case CMD_BLOCK_RECT:      editor_toggle_block(ed, BLOCK_RECT); return 1;
    case CMD_CUT:             editor_cut(ed); return 1;
    case CMD_UNCUT:           editor_uncut(ed); return 1;
    case CMD_COPY:            editor_copy_to_register(ed); return 1;
    case CMD_PASTE:           editor_paste_register(ed); return 1;
    case CMD_CLEAR_STACK:     editor_clear_stack(ed); return 1;
    case CMD_BLOCK_JUMP:      editor_block_jump(ed); return 1;

    /* Ctrl+C / Ctrl+R do whatever the paging mode says (Manual 2.8):
     * search, plain paging, or title search. `arg` carries the page
     * height for the paging case. */
    case CMD_SEARCH_FWD:
        if (ed->paging == PAGING_PAGE) editor_move_page_down(ed, arg);
        else if (ed->paging == PAGING_TITLE) editor_title_search(ed, 0);
        else editor_search_forward(ed);
        return 1;
    case CMD_SEARCH_BACK:
        if (ed->paging == PAGING_PAGE) editor_move_page_up(ed, arg);
        else if (ed->paging == PAGING_TITLE) editor_title_search(ed, 1);
        else editor_search_backward(ed);
        return 1;
    case CMD_GRAB_WORD:       editor_grab_word_as_search(ed); return 1;
    case CMD_PAGING_MODE:     editor_cycle_paging(ed); return 1;

    case CMD_MARK_SET:        editor_set_mark(ed, arg); return 1;
    case CMD_MARK_JUMP:       editor_jump_mark(ed, arg); return 1;

    case CMD_WINDOW_SWITCH:   editor_switch_window(ed); return 1;
    case CMD_TEXT_SWITCH:     editor_switch_text(ed, arg > 0 ? arg - 1 : -1); return 1;
    case CMD_SPLIT_MODE:      editor_cycle_split(ed); return 1;
    case CMD_READONLY_TOGGLE: {
        TextBuffer *t = editor_active(ed);
        t->readonly = !t->readonly;
        editor_set_status(ed, t->readonly ? "Read only" : "Read/write");
        return 1;
    }
    default:
        return 0;
    }
}
