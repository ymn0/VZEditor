/*
 * editor.h - core types and editing API for the native Windows port of
 * VZ Editor.
 *
 * This is a fresh implementation inspired by VZ Editor's editing model
 * and key bindings (see SRC/ and Manual/ in the repository root), not a
 * line-by-line translation of the original 16-bit x86 assembly. See
 * WinVZEditor/README.md for scope notes.
 *
 * The state is split the way the original is: TextBuffer holds
 * everything belonging to one open file (VZ's `_text` record in
 * SRC/VZ.INC), while Editor holds the editor-wide state shared by all
 * of them - the text stack, the search string, the paging mode and the
 * window layout.
 */
#ifndef VZWIN_EDITOR_H
#define VZWIN_EDITOR_H

#include <stddef.h>

#define MAX_TEXTS       10   /* VZ's default "TC" option is also 10 */
#define UNDO_STACK_MAX  256
#define KILL_STACK_MAX  64
#define MARK_COUNT      5    /* VZ: Ctrl+K 0..4 / Ctrl+Q 0..4 */
#define MAX_MACROS      10   /* VZ: keyboard macros are numbers 90..99 */
#define PATH_MAX_LEN    1024
#define SEARCH_MAX      256

/* A single line of text, stored as UTF-8 bytes without the trailing
 * newline. */
typedef struct {
    char *text;
    size_t len;   /* bytes used */
    size_t cap;   /* bytes allocated */
} Line;

/* Growable array of Lines that makes up one document. */
typedef struct {
    Line *lines;
    size_t count;
    size_t cap;
} LineArray;

typedef enum {
    BLOCK_NONE = 0,
    BLOCK_LINE,   /* whole lines */
    BLOCK_CHAR,   /* character range spanning lines */
    BLOCK_RECT    /* rectangular column range (Manual 4.6) */
} BlockMode;

typedef enum {
    ENC_UTF8 = 0,
    ENC_UTF8_BOM,
    ENC_SJIS,      /* CP932 - what the original VZ files use */
    ENC_EUCJP,     /* CP51932 - common on older Unix-side Japanese text */
    ENC_JIS,       /* CP50221 - ISO-2022-JP, as used in mail and news */
    ENC_UTF16LE,
    ENC_UTF16BE
} Encoding;

typedef enum { EOL_CRLF = 0, EOL_LF } EolStyle;

typedef enum { SPLIT_NONE = 0, SPLIT_H, SPLIT_V } SplitMode;

/* VZ's three paging modes, cycled with Shift+INS (Manual 2.8). They
 * decide what Ctrl+C / Ctrl+R do. */
typedef enum {
    PAGING_SEARCH = 0, /* "S": search forward / backward */
    PAGING_PAGE,       /* "P": page down / up */
    PAGING_TITLE       /* "C": title search */
} PagingMode;

/* Text stack entry used by the cut & paste commands (Ctrl+Y / Ctrl+J,
 * Ctrl+K K / Ctrl+K C). */
typedef struct {
    char *text;        /* UTF-8, lines separated by '\n' */
    size_t len;
    BlockMode mode;    /* how the text was captured */
    size_t rect_width; /* display columns, for BLOCK_RECT */
} Register;

/* Ring of deleted characters restored by Ctrl+U. */
typedef struct {
    int cp[UNDO_STACK_MAX]; /* Unicode code points, in deletion order */
    int count;
} CharUndoStack;

/* One open file. */
typedef struct {
    int in_use;
    LineArray buf;

    char filename[PATH_MAX_LEN];
    int has_filename;
    int modified;
    int readonly;

    size_t cur_line;   /* 0-based */
    size_t cur_col;    /* 0-based, in UTF-8 bytes into the line */
    size_t top_line;   /* first visible line (vertical scroll) */
    size_t left_col;   /* first visible column, in display cells */
    size_t want_col;   /* preferred display column for vertical moves */

    BlockMode block_mode;
    size_t block_anchor_line;
    size_t block_anchor_col;  /* byte offset; display column for RECT */

    Encoding encoding;
    EolStyle eol;
    int tab_width;     /* per file: a Makefile and a .py want different */

    int mark_set[MARK_COUNT];
    size_t mark_line[MARK_COUNT];
    size_t mark_col[MARK_COUNT];

    size_t last_line, last_col; /* previous cursor position (Ctrl+Q P) */

    /* What the file looked like on disk when it was last read or
     * written, so an outside change can be spotted (fileinfo.c). */
    long long disk_mtime;
    long long disk_size;
    int have_stamp;
    /* The advisory lock file this buffer holds; empty when none. */
    char lock_path[PATH_MAX_LEN];
} TextBuffer;

/* A keyboard macro: a body of macro-language text bound to a key. */
typedef struct {
    int used;
    int key_vk;      /* virtual key code it is bound to */
    int key_ctrl;
    int key_shift;
    char *body;      /* macro source text (see macro.c) */
} KeyMacro;

/* Every editor action has a Command id. Key bindings, the macro
 * language and "repeat last command" (Ctrl+[) all go through this, the
 * same way the original dispatches through cmdtbl in SRC/MAIN.ASM. */
typedef enum {
    CMD_NONE = 0,
    /* movement */
    CMD_LEFT, CMD_RIGHT, CMD_UP, CMD_DOWN,
    CMD_WORD_LEFT, CMD_WORD_RIGHT,
    CMD_LINE_START, CMD_LINE_END,
    CMD_SCREEN_TOP, CMD_SCREEN_BOTTOM,
    CMD_SCREEN_LEFT, CMD_SCREEN_RIGHT,
    CMD_FILE_TOP, CMD_FILE_END,
    CMD_PAGE_UP, CMD_PAGE_DOWN, CMD_ROLL_UP, CMD_ROLL_DOWN,
    CMD_GOTO_LINE, CMD_LAST_POS, CMD_MATCH_BRACKET,
    /* editing */
    CMD_RETURN, CMD_INSERT_LINE, CMD_TAB, CMD_INSERT_MODE,
    CMD_BACKSPACE, CMD_DELETE,
    CMD_DEL_WORD_LEFT, CMD_DEL_WORD_RIGHT,
    CMD_DEL_TO_LINE_START, CMD_DEL_TO_LINE_END,
    CMD_UNDO_CHAR, CMD_CASE_CONVERT, CMD_ZENHAN, CMD_CTRL_CHAR,
    /* block / cut & paste */
    CMD_BLOCK, CMD_BLOCK_RECT, CMD_CUT, CMD_UNCUT, CMD_COPY, CMD_PASTE,
    CMD_CLEAR_STACK, CMD_BLOCK_JUMP, CMD_DUP_LINE, CMD_TRIM_TRAILING,
    /* search & replace */
    CMD_SEARCH_SET, CMD_SEARCH_FWD, CMD_SEARCH_BACK, CMD_GRAB_WORD,
    CMD_REPLACE, CMD_REPLACE_AGAIN, CMD_PAGING_MODE, CMD_TITLE_SET,
    /* windows / multi-file */
    CMD_WINDOW_SWITCH, CMD_TEXT_SWITCH, CMD_SPLIT_MODE, CMD_SPLIT_POS,
    CMD_READONLY_TOGGLE,
    /* file menu */
    CMD_FILE_OPEN, CMD_FILE_READ, CMD_FILE_NEW, CMD_FILE_CLOSE,
    CMD_FILE_LOAD, CMD_FILE_SAVE, CMD_FILE_APPEND, CMD_FILE_QUIT,
    CMD_FILE_EXEC, CMD_FILE_RENAME, CMD_FILE_DUP, CMD_FILE_REVERT,
    CMD_FILE_INSERT, CMD_FILE_CLOSEALL, CMD_FILE_MENU, CMD_SET_ENCODING,
    CMD_FILER, CMD_SET_TAB, CMD_FILE_HISTORY,
    /* marks: CMD_MARK_SET/CMD_MARK_JUMP take the mark number as arg */
    CMD_MARK_SET, CMD_MARK_JUMP,
    /* macros */
    CMD_MACRO_RECORD, CMD_MACRO_INSERT, CMD_MACRO_EXEC, CMD_REPEAT,
    CMD_COUNT
} Command;

typedef struct {
    TextBuffer texts[MAX_TEXTS];
    int active;   /* focused text index */
    int other;    /* text shown in the other pane when split (-1 = none) */
    SplitMode split;
    int split_pos;

    Register kill_stack[KILL_STACK_MAX]; /* Ctrl+Y / Ctrl+J history */
    int kill_stack_top;
    Register named_reg;                  /* Ctrl+K K / Ctrl+K C */
    CharUndoStack undo;

    PagingMode paging;
    char search[SEARCH_MAX];
    int search_len;
    char replace[SEARCH_MAX];
    int replace_len;
    int has_replace;
    char title[SEARCH_MAX];
    int title_len;
    int search_regex;  /* treat search[] as a regular expression */
    int search_icase;  /* ignore ASCII case */

    /* Ctrl+L grows the search string word by word on repeat. */
    int grab_active;
    size_t grab_line, grab_end;

    KeyMacro macros[MAX_MACROS];
    int recording;
    char *rec_buf;
    size_t rec_len, rec_cap;

    char status_msg[256];
    int quit;
    int insert_mode;   /* 1 = insert, 0 = overwrite */
    int tab_width;     /* the default new texts start with */
    int no_kill_stack; /* ux: do not keep deleted text (Manual 11.7) */
    int backup;        /* keep a .bak copy when overwriting (VZ's Eb) */
    int last_cmd;      /* for CMD_REPEAT (Ctrl+[) */
    int last_cmd_arg;
} Editor;

/* --- Line / LineArray (editor.c) --- */
void line_init(Line *l);
void line_free(Line *l);
/* The growing operations return 1 on success and 0 when memory ran
 * out; on failure the line or array is left exactly as it was. */
int  line_set(Line *l, const char *s, size_t len);
int  line_insert_bytes(Line *l, size_t at, const char *s, size_t n);
void line_delete_bytes(Line *l, size_t at, size_t n);
/* Column-oriented helpers used by the rectangular block commands. */
void line_delete_cols(Line *l, size_t c0, size_t c1);
int  line_insert_at_col(Line *l, size_t col, const char *s, size_t n);

void larr_init(LineArray *a);
void larr_free(LineArray *a);
int  larr_insert(LineArray *a, size_t at, const char *s, size_t len);
void larr_remove(LineArray *a, size_t at);

/* Set when an allocation failed since the flag was last cleared. The
 * main loop reports it, so a change that could not be applied is never
 * silently lost. */
int  editor_alloc_failed(void);
void editor_clear_alloc_failed(void);
/* Test hook: force the n-th following allocation to fail (-1 = off). */
void editor_test_alloc_fail_in(int n);

/* --- Lifecycle (editor.c) --- */
void editor_init(Editor *ed);
void editor_free(Editor *ed);
void editor_set_status(Editor *ed, const char *fmt, ...);
/* Returns the focused text. It also points the shared column
 * arithmetic in strutil.c at that text's tab width, so every caller
 * that reaches a buffer through here measures columns the way that file
 * wants them measured. */
TextBuffer *editor_active(Editor *ed);
TextBuffer *editor_pane_other(Editor *ed); /* NULL when not split */
/* Same, for code that holds a TextBuffer directly - the renderer needs
 * it before it draws the pane that is not focused. */
void text_apply_tab_width(const TextBuffer *t);

/* --- Multi-file management (editor.c) --- */
int  editor_alloc_text(Editor *ed);          /* -1 when all slots are used */
void editor_reset_text(TextBuffer *t);
int  editor_text_count(const Editor *ed);
void editor_close_active(Editor *ed);
void editor_switch_window(Editor *ed);       /* F2 */
void editor_switch_text(Editor *ed, int n);  /* F3; n<0 = next */
void editor_cycle_split(Editor *ed);         /* F4 */
void editor_adjust_split(Editor *ed, int delta);

/* --- Editing primitives (editor.c) --- */
void editor_insert_codepoint(Editor *ed, int cp);
void editor_insert_text(Editor *ed, const char *s, size_t len);
void editor_insert_newline(Editor *ed, int before_cursor);
void editor_backspace(Editor *ed);
void editor_delete_forward(Editor *ed);
void editor_delete_to_line_start(Editor *ed);
void editor_delete_to_line_end(Editor *ed);
void editor_delete_word_backward(Editor *ed);
void editor_delete_word_forward(Editor *ed);
void editor_undo_char(Editor *ed);
void editor_case_convert(Editor *ed);
void editor_zenhan_convert(Editor *ed);
void editor_trim_trailing(Editor *ed);
void editor_dup_line(Editor *ed);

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
void editor_roll(Editor *ed, int delta);
void editor_match_bracket(Editor *ed);
void editor_save_last_pos(TextBuffer *t);
void editor_goto_last_pos(Editor *ed);
void editor_set_mark(Editor *ed, int n);
void editor_jump_mark(Editor *ed, int n);
void text_ensure_visible(TextBuffer *t, int text_rows, int text_cols);

/* --- Block / cut & paste (editor.c) --- */
void editor_toggle_block(Editor *ed, BlockMode mode);
void editor_cut(Editor *ed);            /* Ctrl+Y */
void editor_uncut(Editor *ed);          /* Ctrl+J */
void editor_copy_to_register(Editor *ed);  /* Ctrl+K K */
void editor_paste_register(Editor *ed);    /* Ctrl+K C */
void editor_clear_stack(Editor *ed);       /* Ctrl+K Y */
void editor_block_jump(Editor *ed);        /* Ctrl+Q B */
/* Resolves the current block into an inclusive line range and, for
 * BLOCK_CHAR/BLOCK_RECT, the byte/column bounds. Returns 0 if no block
 * is active. */
int  editor_block_range(Editor *ed, size_t *l0, size_t *l1,
                        size_t *c0, size_t *c1);
/* Same, for any buffer - the renderer needs it for the inactive pane.
 * `mode_out` receives the effective mode (a line block becomes a
 * character block once the cursor leaves the anchor column). */
int  text_block_range(TextBuffer *t, size_t *l0, size_t *l1,
                      size_t *c0, size_t *c1, BlockMode *mode_out);

/* --- Search & replace (editor.c) --- */
void editor_set_search(Editor *ed, const char *s);
int  editor_search_forward(Editor *ed);
int  editor_search_backward(Editor *ed);
void editor_grab_word_as_search(Editor *ed);   /* Ctrl+L */
void editor_cycle_paging(Editor *ed);          /* Shift+INS */
int  editor_title_search(Editor *ed, int back);
/* Replaces occurrences of ed->search with ed->replace. `scope`: 0 =
 * whole text, 1 = from the cursor on, 2 = inside the block. When
 * `confirm_cb` is non-NULL it is called for each hit; returning 1
 * replaces, 0 skips, -1 aborts. Returns the number replaced. */
typedef int (*ReplaceConfirmFn)(Editor *ed, void *ctx);
int editor_replace(Editor *ed, int scope, ReplaceConfirmFn confirm_cb, void *ctx);

/* --- Command dispatch (editor.c) --- */
/* Executes the commands that need no user interaction. Returns 1 when
 * handled; command.c layers the prompt-driven commands on top. */
int editor_exec(Editor *ed, Command cmd, int arg);

/* --- File I/O (fileio.c) --- */
int editor_load_file(Editor *ed, const char *path);   /* into active text */
int editor_load_file_as(Editor *ed, const char *path, Encoding enc);
int editor_save_file(Editor *ed, const char *path);
int editor_append_file(Editor *ed, const char *path); /* ESC A */
int editor_insert_file(Editor *ed, const char *path); /* ESC I */
int editor_save_block(Editor *ed, const char *path, int append);

/* --- UTF-8 helpers (strutil.c) --- */
size_t utf8_prev(const char *s, size_t len, size_t pos);
size_t utf8_next(const char *s, size_t len, size_t pos);
int utf8_decode(const char *s, size_t len, size_t pos, int *cp_out);
int utf8_encode(int cp, char out[4]);
int codepoint_display_width(int cp); /* 0, 1 or 2 columns */
/* Width of a character starting at display column `col`. A tab advances
 * to the next tab stop, so its width depends on where it starts. */
int display_width_at(int cp, size_t col);
void strutil_set_tab_width(int n);
int strutil_tab_width(void);
void strutil_set_ambiguous_wide(int on);
int strutil_ambiguous_wide(void);
int cp_is_ambiguous(int cp);
/* Marks that attach to the character before them and take no width:
 * combining diacriticals, the NFD voiced marks, and the SVS/IVS
 * variation selectors. */
int cp_is_combining(int cp);
int cp_is_variation_selector(int cp);
/* Grapheme cluster boundaries - a base character plus its marks. The
 * cursor and the delete commands move by these, not by codepoint. */
size_t grapheme_next(const char *s, size_t len, size_t pos);
size_t grapheme_prev(const char *s, size_t len, size_t pos);
size_t utf8_col_to_byte(const Line *l, size_t col);
size_t utf8_byte_to_col(const Line *l, size_t byte_pos);
size_t line_display_width(const Line *l);
int cp_to_halfwidth(int cp); /* fullwidth -> halfwidth, else unchanged */
int cp_to_fullwidth(int cp); /* halfwidth -> fullwidth, else unchanged */

#endif /* VZWIN_EDITOR_H */
