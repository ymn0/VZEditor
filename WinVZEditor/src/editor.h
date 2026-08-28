/*
 * editor.h - core text buffer and editor state for the native Windows
 * port of VZ Editor.
 *
 * This is a fresh implementation inspired by VZ Editor's editing model
 * and default key bindings (see SRC/ and Manual/CHAP02.md in the
 * repository root), not a line-by-line translation of the original
 * 16-bit x86 assembly. See WinVZEditor/README.md for scope notes.
 */
#ifndef VZWIN_EDITOR_H
#define VZWIN_EDITOR_H

#include <stddef.h>

/* A single line of text, stored as UTF-8 bytes without the trailing
 * newline. */
typedef struct {
    char *text;
    size_t len;   /* bytes used */
    size_t cap;   /* bytes allocated */
} Line;

/* Growable array of Lines that makes up the whole document. */
typedef struct {
    Line *lines;
    size_t count;
    size_t cap;
} LineArray;

/* Block/line register used by the VZ-style cut & paste commands
 * (Ctrl+Y / Ctrl+J, Ctrl+K K / Ctrl+K C). */
typedef struct {
    char *text;   /* UTF-8, lines separated by '\n' */
    size_t len;
    int is_lines; /* 1 = whole-line register, 0 = char-range register */
} Register;

/* Simple ring of single deleted characters for Ctrl+U ("undo delete"). */
#define UNDO_STACK_MAX 256
typedef struct {
    int cp[UNDO_STACK_MAX]; /* Unicode code points, in deletion order */
    int count;
} CharUndoStack;

typedef enum { BLOCK_NONE = 0, BLOCK_LINE, BLOCK_CHAR } BlockMode;

typedef struct {
    LineArray buf;

    char filename[1024];
    int has_filename;
    int modified;
    int readonly;

    size_t cur_line;   /* 0-based */
    size_t cur_col;    /* 0-based, in UTF-8 bytes into the line */
    size_t top_line;   /* first visible line (vertical scroll) */
    size_t left_col;   /* first visible column, in display cells */
    size_t want_col;   /* preferred display column for vertical moves */

    int insert_mode;   /* 1 = insert, 0 = overwrite */

    BlockMode block_mode;
    size_t block_anchor_line;
    size_t block_anchor_col;

    Register kill_stack[64]; /* Ctrl+Y / Ctrl+J history, LIFO */
    int kill_stack_top;

    Register named_reg; /* Ctrl+K K / Ctrl+K C */

    CharUndoStack undo;

    char search[256];
    int search_len;

    char status_msg[256];

    int quit;
} Editor;

/* --- LineArray / Line management (editor.c) --- */
void line_init(Line *l);
void line_free(Line *l);
void line_set(Line *l, const char *s, size_t len);
void line_insert_bytes(Line *l, size_t at, const char *s, size_t n);
void line_delete_bytes(Line *l, size_t at, size_t n);

void larr_init(LineArray *a);
void larr_free(LineArray *a);
void larr_insert(LineArray *a, size_t at, const char *s, size_t len);
void larr_remove(LineArray *a, size_t at);

/* --- Editor lifecycle (editor.c) --- */
void editor_init(Editor *ed);
void editor_free(Editor *ed);
void editor_new_buffer(Editor *ed);
void editor_set_status(Editor *ed, const char *fmt, ...);

/* --- Editing primitives (editor.c) --- */
void editor_insert_codepoint(Editor *ed, int cp);
void editor_insert_newline(Editor *ed, int before_cursor);
void editor_backspace(Editor *ed);
void editor_delete_forward(Editor *ed);
void editor_delete_to_line_start(Editor *ed);
void editor_delete_to_line_end(Editor *ed);
void editor_delete_word_backward(Editor *ed);
void editor_delete_word_forward(Editor *ed);
void editor_undo_char(Editor *ed);

/* --- Cursor movement (editor.c) --- */
void editor_move_left(Editor *ed);
void editor_move_right(Editor *ed);
void editor_move_up(Editor *ed);
void editor_move_down(Editor *ed);
void editor_move_line_start(Editor *ed);
void editor_move_line_end(Editor *ed);
void editor_move_word_left(Editor *ed);
void editor_move_word_right(Editor *ed);
void editor_move_buffer_start(Editor *ed);
void editor_move_buffer_end(Editor *ed);
void editor_goto_line(Editor *ed, size_t line);
void editor_move_page_up(Editor *ed, int page_rows);
void editor_move_page_down(Editor *ed, int page_rows);
void editor_ensure_visible(Editor *ed, int text_rows, int text_cols);

/* --- Block / cut & paste (editor.c) --- */
void editor_toggle_block(Editor *ed);
void editor_cut_line(Editor *ed);      /* Ctrl+Y */
void editor_uncut(Editor *ed);         /* Ctrl+J */
void editor_copy_to_register(Editor *ed); /* Ctrl+K K */
void editor_paste_register(Editor *ed);   /* Ctrl+K C */

/* --- Search (editor.c) --- */
void editor_set_search(Editor *ed, const char *s);
int editor_search_forward(Editor *ed);   /* Ctrl+C, returns 1 if found */
int editor_search_backward(Editor *ed);  /* Ctrl+R, returns 1 if found */
void editor_grab_word_as_search(Editor *ed); /* Ctrl+L */

/* --- File I/O (fileio.c) --- */
int editor_load_file(Editor *ed, const char *path); /* 0 on success */
int editor_save_file(Editor *ed, const char *path);  /* 0 on success */

/* --- UTF-8 helpers (strutil.c) --- */
size_t utf8_prev(const char *s, size_t len, size_t pos);
size_t utf8_next(const char *s, size_t len, size_t pos);
int utf8_decode(const char *s, size_t len, size_t pos, int *cp_out);
int utf8_encode(int cp, char out[4]);
int codepoint_display_width(int cp); /* 0, 1 or 2 columns */
size_t utf8_col_to_byte(const Line *l, size_t col);
size_t utf8_byte_to_col(const Line *l, size_t byte_pos);
size_t line_display_width(const Line *l);

#endif /* VZWIN_EDITOR_H */
