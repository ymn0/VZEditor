/*
 * macro.c - keyboard macros and the small macro language. See macro.h.
 */
#include "macro.h"
#include "command.h"
#include "prompt.h"

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Nesting and iteration limits, so a runaway macro cannot wedge the
 * editor the way an unbounded loop otherwise would. */
#define MACRO_MAX_DEPTH 16
#define MACRO_MAX_ITERS 100000

/* ---------------- command names ---------------- */

static const struct { const char *name; Command cmd; } cmd_names[] = {
    { "left",           CMD_LEFT },
    { "right",          CMD_RIGHT },
    { "up",             CMD_UP },
    { "down",           CMD_DOWN },
    { "wordleft",       CMD_WORD_LEFT },
    { "wordright",      CMD_WORD_RIGHT },
    { "linestart",      CMD_LINE_START },
    { "lineend",        CMD_LINE_END },
    { "filetop",        CMD_FILE_TOP },
    { "fileend",        CMD_FILE_END },
    { "pageup",         CMD_PAGE_UP },
    { "pagedown",       CMD_PAGE_DOWN },
    { "rollup",         CMD_ROLL_UP },
    { "rolldown",       CMD_ROLL_DOWN },
    { "goto",           CMD_GOTO_LINE },
    { "lastpos",        CMD_LAST_POS },
    { "bracket",        CMD_MATCH_BRACKET },
    { "ret",            CMD_RETURN },
    { "insline",        CMD_INSERT_LINE },
    { "tab",            CMD_TAB },
    { "insmode",        CMD_INSERT_MODE },
    { "bs",             CMD_BACKSPACE },
    { "del",            CMD_DELETE },
    { "delwordleft",    CMD_DEL_WORD_LEFT },
    { "delwordright",   CMD_DEL_WORD_RIGHT },
    { "deltostart",     CMD_DEL_TO_LINE_START },
    { "deltoend",       CMD_DEL_TO_LINE_END },
    { "undochar",       CMD_UNDO_CHAR },
    { "case",           CMD_CASE_CONVERT },
    { "zenhan",         CMD_ZENHAN },
    { "trim",           CMD_TRIM_TRAILING },
    { "dupline",        CMD_DUP_LINE },
    { "block",          CMD_BLOCK },
    { "rectblock",      CMD_BLOCK_RECT },
    { "cut",            CMD_CUT },
    { "uncut",          CMD_UNCUT },
    { "copy",           CMD_COPY },
    { "paste",          CMD_PASTE },
    { "clearstack",     CMD_CLEAR_STACK },
    { "blockjump",      CMD_BLOCK_JUMP },
    { "searchset",      CMD_SEARCH_SET },
    { "search",         CMD_SEARCH_FWD },
    { "searchback",     CMD_SEARCH_BACK },
    { "grabword",       CMD_GRAB_WORD },
    { "replace",        CMD_REPLACE },
    { "replaceagain",   CMD_REPLACE_AGAIN },
    { "paging",         CMD_PAGING_MODE },
    { "titleset",       CMD_TITLE_SET },
    { "windowswitch",   CMD_WINDOW_SWITCH },
    { "textswitch",     CMD_TEXT_SWITCH },
    { "splitmode",      CMD_SPLIT_MODE },
    { "splitpos",       CMD_SPLIT_POS },
    { "readonly",       CMD_READONLY_TOGGLE },
    { "open",           CMD_FILE_OPEN },
    { "readopen",       CMD_FILE_READ },
    { "new",            CMD_FILE_NEW },
    { "close",          CMD_FILE_CLOSE },
    { "load",           CMD_FILE_LOAD },
    { "save",           CMD_FILE_SAVE },
    { "append",         CMD_FILE_APPEND },
    { "insertfile",     CMD_FILE_INSERT },
    { "rename",         CMD_FILE_RENAME },
    { "duplicate",      CMD_FILE_DUP },
    { "revert",         CMD_FILE_REVERT },
    { "closeall",       CMD_FILE_CLOSEALL },
    { "menu",           CMD_FILE_MENU },
    { "encoding",       CMD_SET_ENCODING },
    { "exec",           CMD_FILE_EXEC },
    { "quit",           CMD_FILE_QUIT },
    { "markset",        CMD_MARK_SET },
    { "markjump",       CMD_MARK_JUMP },
    { "repeat",         CMD_REPEAT },
};

static Command name_to_cmd(const char *name, size_t len)
{
    for (size_t i = 0; i < sizeof(cmd_names) / sizeof(cmd_names[0]); i++) {
        if (strlen(cmd_names[i].name) == len &&
            strncmp(cmd_names[i].name, name, len) == 0)
            return cmd_names[i].cmd;
    }
    return CMD_NONE;
}

static const char *cmd_to_name(Command cmd)
{
    for (size_t i = 0; i < sizeof(cmd_names) / sizeof(cmd_names[0]); i++)
        if (cmd_names[i].cmd == cmd) return cmd_names[i].name;
    return NULL;
}

/* ---------------- recording ---------------- */

static void rec_append(Editor *ed, const char *s, size_t n)
{
    if (ed->rec_len + n + 1 > ed->rec_cap) {
        size_t ncap = ed->rec_cap ? ed->rec_cap * 2 : 256;
        while (ncap < ed->rec_len + n + 1) ncap *= 2;
        char *p = (char *)realloc(ed->rec_buf, ncap);
        if (!p) return;
        ed->rec_buf = p;
        ed->rec_cap = ncap;
    }
    if (!ed->rec_buf) return;
    memcpy(ed->rec_buf + ed->rec_len, s, n);
    ed->rec_len += n;
    ed->rec_buf[ed->rec_len] = 0;
}

/* True when the recording currently ends inside a "..." literal. */
static int rec_in_string(Editor *ed)
{
    int inside = 0;
    for (size_t i = 0; i < ed->rec_len; i++)
        if (ed->rec_buf[i] == '"') inside = !inside;
    return inside;
}

static void rec_close_string(Editor *ed)
{
    if (rec_in_string(ed)) rec_append(ed, "\"", 1);
}

void macro_toggle_record(Editor *ed)
{
    if (ed->recording) {
        ed->recording = 0;
        ed->rec_len = 0;
        if (ed->rec_buf) ed->rec_buf[0] = 0;
        editor_set_status(ed, "Keyboard macro recording cancelled");
        return;
    }
    ed->recording = 1;
    ed->rec_len = 0;
    if (ed->rec_buf) ed->rec_buf[0] = 0;
    editor_set_status(ed, "m  recording - press an unused key (e.g. Ctrl+\\) to store");
}

void macro_record_key(Editor *ed, const KeyInput *k, Command cmd, int arg)
{
    if (!ed->recording) return;

    if (cmd == CMD_NONE) {
        /* A self-inserting character: accumulate into a string literal. */
        if (k->ch >= 0x20 && k->ch != 0x7F) {
            if (!rec_in_string(ed)) {
                if (ed->rec_len) rec_append(ed, " ", 1);
                rec_append(ed, "\"", 1);
            }
            char enc[4];
            int n = utf8_encode(k->ch, enc);
            /* A quote or backslash inside the literal is escaped. */
            if (k->ch == '"' || k->ch == '\\') rec_append(ed, "\\", 1);
            rec_append(ed, enc, (size_t)n);
        }
        return;
    }

    rec_close_string(ed);
    const char *name = cmd_to_name(cmd);
    if (!name) return;
    char buf[64];
    int n = (arg > 0) ? snprintf(buf, sizeof(buf), " #%s:%d", name, arg)
                      : snprintf(buf, sizeof(buf), " #%s", name);
    if (n > 0) rec_append(ed, buf, (size_t)n);
}

void macro_key_name(const KeyInput *k, char *out, size_t outsz)
{
    const char *base = NULL;
    char tmp[16];
    switch (k->vk) {
    case VK_F1: base = "F1"; break;
    case VK_F2: base = "F2"; break;
    case VK_F3: base = "F3"; break;
    case VK_F4: base = "F4"; break;
    case VK_F5: base = "F5"; break;
    case VK_F6: base = "F6"; break;
    case VK_F7: base = "F7"; break;
    case VK_F8: base = "F8"; break;
    case VK_F9: base = "F9"; break;
    case VK_F10: base = "F10"; break;
    case VK_F11: base = "F11"; break;
    case VK_F12: base = "F12"; break;
    default:
        if (k->ch > 0x20 && k->ch < 0x7F) {
            tmp[0] = (char)k->ch;
            tmp[1] = 0;
            base = tmp;
        } else if (k->vk >= 'A' && k->vk <= 'Z') {
            tmp[0] = (char)k->vk;
            tmp[1] = 0;
            base = tmp;
        } else {
            snprintf(tmp, sizeof(tmp), "VK%02X", k->vk);
            base = tmp;
        }
        break;
    }
    snprintf(out, outsz, "%s%s%s", k->ctrl ? "^" : "", k->shift ? "+" : "", base);
}

int macro_bind_if_recording(Editor *ed, const KeyInput *k)
{
    if (!ed->recording) return 0;

    rec_close_string(ed);

    int slot = -1;
    for (int i = 0; i < MAX_MACROS; i++) {
        if (ed->macros[i].used && ed->macros[i].key_vk == k->vk &&
            ed->macros[i].key_ctrl == k->ctrl &&
            ed->macros[i].key_shift == k->shift) {
            slot = i; /* re-recording over the same key */
            break;
        }
    }
    if (slot < 0)
        for (int i = 0; i < MAX_MACROS; i++)
            if (!ed->macros[i].used) { slot = i; break; }

    if (slot < 0) {
        ed->recording = 0;
        editor_set_status(ed, "All %d macro slots are in use", MAX_MACROS);
        return 1;
    }

    free(ed->macros[slot].body);
    ed->macros[slot].body = ed->rec_buf ? _strdup(ed->rec_buf) : _strdup("");
    ed->macros[slot].used = 1;
    ed->macros[slot].key_vk = k->vk;
    ed->macros[slot].key_ctrl = k->ctrl;
    ed->macros[slot].key_shift = k->shift;

    ed->recording = 0;
    ed->rec_len = 0;
    if (ed->rec_buf) ed->rec_buf[0] = 0;

    char kn[32];
    macro_key_name(k, kn, sizeof(kn));
    editor_set_status(ed, "OK!  macro stored on %s", kn);
    return 1;
}

int macro_try_play(Editor *ed, const KeyInput *k)
{
    for (int i = 0; i < MAX_MACROS; i++) {
        if (ed->macros[i].used && ed->macros[i].key_vk == k->vk &&
            ed->macros[i].key_ctrl == k->ctrl &&
            ed->macros[i].key_shift == k->shift) {
            macro_run(ed, ed->macros[i].body);
            return 1;
        }
    }
    return 0;
}

/* ---------------- interpreter ---------------- */

/* Runs one command and reports whether it achieved anything, so that an
 * unbounded { ... } loop has something to stop on. */
static int exec_and_test(Editor *ed, Command cmd, int arg)
{
    TextBuffer *t = editor_active(ed);
    size_t line = t->cur_line, col = t->cur_col;

    switch (cmd) {
    case CMD_SEARCH_FWD:
        return (ed->paging == PAGING_TITLE) ? editor_title_search(ed, 0)
                                            : editor_search_forward(ed);
    case CMD_SEARCH_BACK:
        return (ed->paging == PAGING_TITLE) ? editor_title_search(ed, 1)
                                            : editor_search_backward(ed);
    default:
        break;
    }

    command_exec(ed, cmd, arg);

    /* Pure movement that could not move means we hit an edge; that ends
     * a loop rather than spinning on the spot. */
    switch (cmd) {
    case CMD_LEFT: case CMD_RIGHT: case CMD_UP: case CMD_DOWN:
    case CMD_WORD_LEFT: case CMD_WORD_RIGHT:
    case CMD_PAGE_UP: case CMD_PAGE_DOWN: {
        TextBuffer *nt = editor_active(ed);
        return !(nt->cur_line == line && nt->cur_col == col);
    }
    default:
        return 1;
    }
}

typedef struct {
    const char *s;
    size_t len, pos;
    Editor *ed;
    int stop;
    int depth;
    long iters;
} MacroRun;

static int run_block(MacroRun *R);

static void skip_spaces(MacroRun *R)
{
    while (R->pos < R->len) {
        char c = R->s[R->pos];
        if (c == ';') {
            while (R->pos < R->len && R->s[R->pos] != '\n') R->pos++;
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') { R->pos++; continue; }
        break;
    }
}

/* Scans past a balanced block that starts just after '{'. */
static size_t find_block_end(const char *s, size_t len, size_t start)
{
    int depth = 1;
    int in_str = 0;
    for (size_t i = start; i < len; i++) {
        char c = s[i];
        if (in_str) {
            if (c == '\\' && i + 1 < len) { i++; continue; }
            if (c == '"') in_str = 0;
            continue;
        }
        if (c == '"') { in_str = 1; continue; }
        if (c == '{') depth++;
        else if (c == '}') { depth--; if (depth == 0) return i; }
    }
    return len;
}

/* Executes statements until the end of the source or an unmatched '}'.
 * Returns 0 if the macro asked to stop or a loop condition failed. */
static int run_block(MacroRun *R)
{
    for (;;) {
        skip_spaces(R);
        if (R->pos >= R->len) return 1;
        if (R->stop) return 0;

        char c = R->s[R->pos];

        if (c == '}') return 1; /* the caller consumes it */

        if (c == '"') {
            R->pos++;
            char buf[1024];
            size_t n = 0;
            while (R->pos < R->len && R->s[R->pos] != '"') {
                char ch = R->s[R->pos];
                if (ch == '\\' && R->pos + 1 < R->len) {
                    R->pos++;
                    ch = R->s[R->pos];
                    if (ch == 'n') ch = '\n';
                    else if (ch == 't') ch = '\t';
                }
                if (n < sizeof(buf)) buf[n++] = ch;
                R->pos++;
            }
            if (R->pos < R->len) R->pos++; /* closing quote */
            editor_insert_text(R->ed, buf, n);
            continue;
        }

        if (c == '#') {
            R->pos++;
            size_t start = R->pos;
            while (R->pos < R->len) {
                char ch = R->s[R->pos];
                if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z')) R->pos++;
                else break;
            }
            size_t nlen = R->pos - start;
            int arg = 0;
            if (R->pos < R->len && R->s[R->pos] == ':') {
                R->pos++;
                while (R->pos < R->len && R->s[R->pos] >= '0' && R->s[R->pos] <= '9') {
                    arg = arg * 10 + (R->s[R->pos] - '0');
                    R->pos++;
                }
            }
            if (nlen == 4 && strncmp(R->s + start, "stop", 4) == 0) {
                R->stop = 1;
                return 0;
            }
            Command cmd = name_to_cmd(R->s + start, nlen);
            if (cmd == CMD_NONE) {
                char nm[64];
                size_t cn = nlen < sizeof(nm) - 1 ? nlen : sizeof(nm) - 1;
                memcpy(nm, R->s + start, cn);
                nm[cn] = 0;
                editor_set_status(R->ed, "Unknown macro command: #%s", nm);
                R->stop = 1;
                return 0;
            }
            if (++R->iters > MACRO_MAX_ITERS) {
                editor_set_status(R->ed, "Macro stopped: too many steps");
                R->stop = 1;
                return 0;
            }
            if (!exec_and_test(R->ed, cmd, arg)) return 0;
            continue;
        }

        if (c == '{') {
            if (R->depth >= MACRO_MAX_DEPTH) {
                editor_set_status(R->ed, "Macro stopped: nested too deeply");
                R->stop = 1;
                return 0;
            }
            size_t body_start = R->pos + 1;
            size_t body_end = find_block_end(R->s, R->len, body_start);
            R->pos = (body_end < R->len) ? body_end + 1 : R->len;

            /* An optional count follows the closing brace. */
            long count = 0;
            while (R->pos < R->len && R->s[R->pos] >= '0' && R->s[R->pos] <= '9') {
                count = count * 10 + (R->s[R->pos] - '0');
                R->pos++;
            }

            for (long iter = 0; count == 0 || iter < count; iter++) {
                if (++R->iters > MACRO_MAX_ITERS) {
                    editor_set_status(R->ed, "Macro stopped: too many steps");
                    R->stop = 1;
                    return 0;
                }
                MacroRun sub = *R;
                sub.pos = body_start;
                sub.len = body_end;
                sub.depth = R->depth + 1;
                int ok = run_block(&sub);
                R->iters = sub.iters;
                R->stop = sub.stop;
                if (R->stop) return 0;
                if (!ok) break; /* the loop condition failed */
            }
            continue;
        }

        /* Anything else is a stray character; skip it. */
        R->pos++;
    }
}

int macro_run(Editor *ed, const char *src)
{
    if (!src) return 0;
    MacroRun R;
    R.s = src;
    R.len = strlen(src);
    R.pos = 0;
    R.ed = ed;
    R.stop = 0;
    R.depth = 0;
    R.iters = 0;
    run_block(&R);
    return !R.stop;
}

/* ---------------- macro source in the text ---------------- */

void macro_insert_source(Editor *ed)
{
    int n = 0;
    for (int i = 0; i < MAX_MACROS; i++) {
        if (!ed->macros[i].used) continue;
        KeyInput k;
        memset(&k, 0, sizeof(k));
        k.vk = ed->macros[i].key_vk;
        k.ctrl = ed->macros[i].key_ctrl;
        k.shift = ed->macros[i].key_shift;
        if (k.vk >= 'A' && k.vk <= 'Z') k.ch = k.vk;

        char kn[32];
        macro_key_name(&k, kn, sizeof(kn));

        char head[128];
        /* VZ numbers keyboard macros 90..99 (Manual 8.2). */
        snprintf(head, sizeof(head), "%d %s ", 90 + i, kn);
        editor_insert_text(ed, head, strlen(head));
        editor_insert_text(ed, ed->macros[i].body, strlen(ed->macros[i].body));
        editor_insert_newline(ed, 0);
        n++;
    }
    editor_set_status(ed, n ? "Inserted %d macro definition(s)" : "No macros recorded", n);
}

void macro_prompt_exec(Editor *ed)
{
    char src[512] = "";
    if (!prompt_line("Macro: ", src, sizeof(src), &hist_macro) || !src[0]) {
        editor_set_status(ed, "Cancelled");
        return;
    }
    macro_run(ed, src);
}
