/*
 * input.c - console key input and the VZ key bindings.
 *
 * The bindings follow the command table in Manual/CHAP_A.md, taking the
 * "標準キー" column where it makes sense on a PC keyboard and the
 * "IBM版" column for the cursor-pad keys. Two-stroke commands (Ctrl+Q x
 * and Ctrl+K x) read their second key here and resolve to a single
 * Command, so the keyboard-macro recorder stores the command rather
 * than the keystrokes that produced it.
 */
#include "input.h"
#include "command.h"
#include "screen.h"
#include "macro.h"

#include <windows.h>
#include <string.h>

/* ---------------- injected input (macro playback) ---------------- */

#define INJECT_MAX 4096

static KeyInput g_inject[INJECT_MAX];
static int g_inject_head, g_inject_tail;

static int inject_empty(void) { return g_inject_head == g_inject_tail; }

void input_clear_injected(void)
{
    g_inject_head = g_inject_tail = 0;
}

int input_is_replaying(void)
{
    return !inject_empty();
}

void input_inject_key(const KeyInput *k)
{
    int next = (g_inject_tail + 1) % INJECT_MAX;
    if (next == g_inject_head) return; /* queue full: drop */
    g_inject[g_inject_tail] = *k;
    g_inject_tail = next;
}

void input_inject_text(const char *utf8, size_t len)
{
    for (size_t i = 0; i < len;) {
        int cp;
        int n = utf8_decode(utf8, len, i, &cp);
        if (n <= 0) break;
        KeyInput k;
        memset(&k, 0, sizeof(k));
        k.ch = cp;
        k.vk = (cp == '\n') ? VK_RETURN : 0;
        input_inject_key(&k);
        i += (size_t)n;
    }
}

/* Redraw hook, so a resize that arrives while we are blocked waiting for
 * a key repaints instead of sitting stale until the next keystroke. */
static void (*g_redraw)(void);

void input_set_redraw_hook(void (*fn)(void))
{
    g_redraw = fn;
}

int input_next_key(KeyInput *out)
{
    if (!inject_empty()) {
        *out = g_inject[g_inject_head];
        g_inject_head = (g_inject_head + 1) % INJECT_MAX;
        return 1;
    }

    HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
    for (;;) {
        INPUT_RECORD rec;
        DWORD n;
        if (!ReadConsoleInputW(hIn, &rec, 1, &n) || n == 0) return 0;
        if (rec.EventType == WINDOW_BUFFER_SIZE_EVENT) {
            /* The console was resized: repaint at the new geometry and
             * keep waiting for a key. */
            screen_invalidate();
            if (g_redraw) g_redraw();
            continue;
        }
        if (rec.EventType != KEY_EVENT || !rec.Event.KeyEvent.bKeyDown) continue;

        const KEY_EVENT_RECORD *k = &rec.Event.KeyEvent;
        WORD vk = k->wVirtualKeyCode;
        /* Modifier keys on their own are not input. */
        if (vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU ||
            vk == VK_CAPITAL || vk == VK_NUMLOCK || vk == VK_SCROLL)
            continue;

        DWORD cks = k->dwControlKeyState;
        memset(out, 0, sizeof(*out));
        out->vk = vk;
        out->ctrl = (cks & (LEFT_CTRL_PRESSED | RIGHT_CTRL_PRESSED)) ? 1 : 0;
        out->shift = (cks & SHIFT_PRESSED) ? 1 : 0;
        out->alt = (cks & (LEFT_ALT_PRESSED | RIGHT_ALT_PRESSED)) ? 1 : 0;

        WCHAR ch = k->uChar.UnicodeChar;
        if (ch >= 0xD800 && ch <= 0xDBFF) {
            /* Surrogate pair: pull the low half before reporting. */
            INPUT_RECORD r2;
            DWORD n2;
            WCHAR lo = 0;
            while (ReadConsoleInputW(hIn, &r2, 1, &n2) && n2) {
                if (r2.EventType == KEY_EVENT && r2.Event.KeyEvent.bKeyDown) {
                    lo = r2.Event.KeyEvent.uChar.UnicodeChar;
                    break;
                }
            }
            out->ch = 0x10000 + (((int)ch - 0xD800) << 10) + ((int)lo - 0xDC00);
        } else {
            out->ch = (int)ch;
        }
        return 1;
    }
}

/* ---------------- geometry helpers ---------------- */

static int page_rows(void)
{
    int cols, rows;
    screen_get_size(&cols, &rows);
    (void)cols;
    return (rows > 3) ? rows - 2 : 1;
}

static int page_cols(void)
{
    int cols, rows;
    screen_get_size(&cols, &rows);
    (void)rows;
    return cols > 1 ? cols : 1;
}

/* ---------------- single-key bindings ---------------- */

Command input_lookup_command(const KeyInput *k, int *arg_out)
{
    int arg = 0;
    Command cmd = CMD_NONE;

    switch (k->vk) {
    /* Alt+Left/Right stand in for VZ's GRPH+←/→ (appendix: 画面の左端／
     * 右端), which no PC keyboard has. */
    case VK_LEFT:
        if (k->alt) { cmd = CMD_SCREEN_LEFT; arg = page_cols(); }
        else cmd = k->shift ? CMD_WORD_LEFT : (k->ctrl ? CMD_LINE_START : CMD_LEFT);
        break;
    case VK_RIGHT:
        if (k->alt) { cmd = CMD_SCREEN_RIGHT; arg = page_cols(); }
        else cmd = k->shift ? CMD_WORD_RIGHT : (k->ctrl ? CMD_LINE_END : CMD_RIGHT);
        break;
    case VK_UP:
        if (k->ctrl) { cmd = CMD_SCREEN_TOP; }
        else if (k->shift) { cmd = CMD_ROLL_UP; arg = 1; }
        else cmd = CMD_UP;
        break;
    case VK_DOWN:
        if (k->ctrl) { cmd = CMD_SCREEN_BOTTOM; arg = page_rows(); }
        else if (k->shift) { cmd = CMD_ROLL_DOWN; arg = 1; }
        else cmd = CMD_DOWN;
        break;
    case VK_HOME:
        cmd = k->ctrl ? CMD_FILE_TOP : CMD_LINE_START;
        break;
    case VK_END:
        cmd = k->ctrl ? CMD_FILE_END : CMD_LINE_END;
        break;
    case VK_PRIOR: /* PgUp */
        if (k->ctrl) cmd = CMD_FILE_TOP;
        else if (k->shift) { cmd = CMD_ROLL_UP; arg = 1; }
        else { cmd = CMD_PAGE_UP; arg = page_rows(); }
        break;
    case VK_NEXT: /* PgDn */
        if (k->ctrl) cmd = CMD_FILE_END;
        else if (k->shift) { cmd = CMD_ROLL_DOWN; arg = 1; }
        else { cmd = CMD_PAGE_DOWN; arg = page_rows(); }
        break;
    case VK_INSERT:
        cmd = k->shift ? CMD_PAGING_MODE : (k->ctrl ? CMD_UNDO_CHAR : CMD_INSERT_MODE);
        break;
    case VK_DELETE:
        if (k->ctrl) cmd = CMD_DEL_TO_LINE_END;
        else if (k->shift) cmd = CMD_DEL_WORD_RIGHT;
        else cmd = CMD_DELETE;
        break;
    case VK_BACK:
        if (k->ctrl) cmd = CMD_DEL_TO_LINE_START;
        else if (k->shift) cmd = CMD_DEL_WORD_LEFT;
        else cmd = CMD_BACKSPACE;
        break;
    case VK_RETURN:
        cmd = k->shift ? CMD_INSERT_LINE : CMD_RETURN;
        break;
    case VK_TAB:
        cmd = CMD_TAB;
        break;

    /* Function keys, per the appendix table. */
    case VK_F1:  cmd = CMD_FILE_MENU; break;
    case VK_F2:  cmd = CMD_WINDOW_SWITCH; break;
    case VK_F3:  cmd = CMD_TEXT_SWITCH; break;
    case VK_F4:  cmd = k->shift ? CMD_SPLIT_POS : CMD_SPLIT_MODE; break;
    case VK_F5:  cmd = CMD_GRAB_WORD; break;
    case VK_F6:  cmd = CMD_SEARCH_SET; break;
    case VK_F7:  cmd = CMD_REPLACE; break;
    case VK_F8:  cmd = k->shift ? CMD_COPY : CMD_CUT; break;
    case VK_F9:  cmd = k->shift ? CMD_PASTE : CMD_UNCUT; break;
    case VK_F10: cmd = CMD_BLOCK; break;
    case VK_F11: cmd = CMD_PAGING_MODE; break;
    case VK_F12: cmd = k->shift ? CMD_MACRO_EXEC : CMD_BLOCK; break;

    default:
        break;
    }
    if (cmd != CMD_NONE) { *arg_out = arg; return cmd; }

    if (!k->ctrl) { *arg_out = 0; return CMD_NONE; }

    /* Ctrl + letter, the WordStar-style set VZ inherited. */
    switch (k->vk) {
    case 'A': cmd = CMD_WORD_LEFT; break;
    case 'B': cmd = CMD_BLOCK; break;
    case 'C': cmd = CMD_SEARCH_FWD; arg = page_rows(); break;
    case 'D': cmd = CMD_RIGHT; break;
    case 'E': cmd = CMD_UP; break;
    case 'F': cmd = CMD_WORD_RIGHT; break;
    case 'G': cmd = CMD_DELETE; break;
    case 'H': cmd = CMD_BACKSPACE; break;
    case 'I': cmd = CMD_TAB; break;
    case 'J': cmd = CMD_UNCUT; break;
    case 'L': cmd = CMD_GRAB_WORD; break;
    case 'M': cmd = CMD_RETURN; break;
    case 'N': cmd = CMD_INSERT_LINE; break;
    case 'P': cmd = CMD_CTRL_CHAR; break;
    case 'R': cmd = CMD_SEARCH_BACK; arg = page_rows(); break;
    case 'S': cmd = CMD_LEFT; break;
    case 'T': cmd = CMD_DEL_WORD_RIGHT; break;
    case 'U': cmd = CMD_UNDO_CHAR; break;
    case 'V': cmd = CMD_INSERT_MODE; break;
    case 'W': cmd = CMD_ROLL_UP; arg = 1; break;
    case 'X': cmd = CMD_DOWN; break;
    case 'Y': cmd = CMD_CUT; break;
    case 'Z': cmd = CMD_ROLL_DOWN; arg = 1; break;
    case VK_OEM_4: cmd = CMD_REPEAT; break;       /* Ctrl+[ */
    case VK_OEM_6: cmd = CMD_TRIM_TRAILING; break;/* Ctrl+] */
    case '2':      cmd = CMD_PAGING_MODE; break;  /* Ctrl+@ on IBM layouts */
    default: break;
    }

    *arg_out = arg;
    return cmd;
}

/* ---------------- two-stroke prefixes ---------------- */

/* Ctrl+Q x */
static Command lookup_ctrl_q(const KeyInput *k, int *arg_out)
{
    *arg_out = 0;
    int c = k->ch;
    if (c >= 'a' && c <= 'z') c = c - 'a' + 'A';
    if (c == 0 && k->vk >= 'A' && k->vk <= 'Z') c = k->vk;

    switch (c) {
    case 'F': return CMD_SEARCH_SET;
    case 'A': return CMD_REPLACE;
    case 'O': return CMD_REPLACE_AGAIN;
    case 'S': return CMD_LINE_START;
    case 'D': return CMD_LINE_END;
    case 'H': return CMD_DEL_WORD_LEFT;
    case 'T': return CMD_DEL_TO_LINE_START;
    case 'Y': return CMD_DEL_TO_LINE_END;
    case 'U': return CMD_CASE_CONVERT;
    case 'B': return CMD_BLOCK_JUMP;
    case 'J': return CMD_GOTO_LINE;
    case 'M': *arg_out = 0; return CMD_MARK_SET;
    case 'P': return CMD_LAST_POS;
    case 'V': return CMD_READONLY_TOGGLE;
    case 'R': return CMD_FILE_TOP;
    case 'C': return CMD_FILE_END;
    case 'E': return CMD_SCREEN_TOP;
    case 'X': *arg_out = page_rows(); return CMD_SCREEN_BOTTOM;
    case 'W': *arg_out = 1; return CMD_ROLL_UP;
    case 'Z': *arg_out = 1; return CMD_ROLL_DOWN;
    case '[': return CMD_MATCH_BRACKET;
    default: break;
    }
    if (c >= '0' && c <= '4') { *arg_out = c - '0'; return CMD_MARK_JUMP; }
    return CMD_NONE;
}

/* Ctrl+K x */
static Command lookup_ctrl_k(const KeyInput *k, int *arg_out)
{
    *arg_out = 0;
    int c = k->ch;
    if (c >= 'a' && c <= 'z') c = c - 'a' + 'A';
    if (c == 0 && k->vk >= 'A' && k->vk <= 'Z') c = k->vk;

    switch (c) {
    case 'K': return CMD_COPY;
    case 'C': return CMD_PASTE;
    case 'Y': return CMD_CLEAR_STACK;
    case 'B': return CMD_BLOCK_RECT;
    case 'D': return CMD_DUP_LINE;
    case 'R': return CMD_READONLY_TOGGLE;
    case 'Z': return CMD_ZENHAN;
    case 'T': return CMD_TITLE_SET;
    case 'F': return CMD_SPLIT_POS;
    case 'E': return CMD_SET_ENCODING;
    case 'H': return CMD_SET_TAB;   /* VZ's "ht" option, per file */
    case '_': return CMD_MACRO_INSERT;
    default: break;
    }
    if (c >= '0' && c <= '4') { *arg_out = c - '0'; return CMD_MARK_SET; }
    /* Ctrl+K Ctrl+_ / Ctrl+K on the underscore key. */
    if (k->vk == VK_OEM_MINUS) return CMD_MACRO_INSERT;
    return CMD_NONE;
}

/* ESC x - the file menu letters (Manual 2.5 and appendix). */
static Command lookup_esc(const KeyInput *k, int *arg_out)
{
    *arg_out = 0;
    int c = k->ch;
    if (c >= 'a' && c <= 'z') c = c - 'a' + 'A';
    if (c == 0 && k->vk >= 'A' && k->vk <= 'Z') c = k->vk;

    switch (c) {
    case 'O': return CMD_FILE_OPEN;
    case 'R': return CMD_FILE_READ;
    case 'N': return CMD_FILE_NEW;
    case 'C': return CMD_FILE_CLOSE;
    case 'L': return CMD_FILE_LOAD;
    case 'S': return CMD_FILE_SAVE;
    case 'A': return CMD_FILE_APPEND;
    case 'Q': return CMD_FILE_QUIT;
    case 'E': return CMD_FILE_EXEC;
    case 'P': return CMD_FILE_RENAME;
    case 'D': return CMD_FILE_DUP;
    case 'U': return CMD_FILE_REVERT;
    case 'I': return CMD_FILE_INSERT;
    case 'X': return CMD_FILE_CLOSEALL;
    case 'F': return CMD_FILER;
    case 'H': return CMD_FILE_HISTORY;
    case '@': return CMD_MACRO_EXEC;
    case ']': return CMD_TRIM_TRAILING;
    default: break;
    }
    if (k->vk == VK_OEM_6) return CMD_TRIM_TRAILING;
    return CMD_NONE;
}

/* ---------------- dispatch ---------------- */

static void dispatch(Editor *ed, const KeyInput *k, Command cmd, int arg)
{
    if (ed->recording) macro_record_key(ed, k, cmd, arg);
    command_exec(ed, cmd, arg);
}

/* Reads the second key of a two-stroke command and runs it. */
static void two_stroke(Editor *ed, const char *hint,
                       Command (*lookup)(const KeyInput *, int *))
{
    editor_set_status(ed, "%s", hint);
    screen_render(ed);

    KeyInput k2;
    if (!input_next_key(&k2)) return;
    if (k2.vk == VK_ESCAPE) { editor_set_status(ed, ""); return; }

    int arg = 0;
    Command cmd = lookup(&k2, &arg);
    if (cmd == CMD_NONE) { editor_set_status(ed, "Unknown key sequence"); return; }
    dispatch(ed, &k2, cmd, arg);
}

void input_process(Editor *ed)
{
    KeyInput k;
    if (!input_next_key(&k)) return;

    /* Ctrl+_ starts or cancels a keyboard-macro recording. */
    if (k.ctrl && (k.vk == VK_OEM_MINUS || k.ch == 0x1F)) {
        macro_toggle_record(ed);
        return;
    }

    /* Prefixes. */
    if (k.vk == VK_ESCAPE) {
        two_stroke(ed, "ESC- O)pen R)ead N)ew C)lose S)ave A)ppend Q)uit "
                       "E)xec P)ath D)up U)ndo I)nsert H)istory X)all @)macro",
                   lookup_esc);
        return;
    }
    if (k.ctrl && k.vk == 'Q') {
        two_stroke(ed, "Ctrl+Q- F)ind A)replace O)again J)ump M)ark P)rev "
                       "B)lock U)case S/D)line R/C)file [)bracket 0-4)mark",
                   lookup_ctrl_q);
        return;
    }
    if (k.ctrl && k.vk == 'K') {
        two_stroke(ed, "Ctrl+K- K)opy C)paste Y)clear B)rect D)up R)eadonly "
                       "Z)enhan T)itle F)split E)ncoding H)tab _)macro 0-4)mark",
                   lookup_ctrl_k);
        return;
    }

    int arg = 0;
    Command cmd = input_lookup_command(&k, &arg);
    int insertable = (k.ch >= 0x20 && k.ch != 0x7F && !k.ctrl && !k.alt);

    if (cmd == CMD_NONE && !insertable) {
        /* An unbound key ends a recording (Manual 8.2) or replays the
         * macro already stored on it. */
        if (macro_bind_if_recording(ed, &k)) return;
        if (macro_try_play(ed, &k)) return;
        return;
    }

    if (cmd != CMD_NONE) {
        dispatch(ed, &k, cmd, arg);
        return;
    }

    if (ed->recording) macro_record_key(ed, &k, CMD_NONE, 0);
    editor_insert_codepoint(ed, k.ch);
}
