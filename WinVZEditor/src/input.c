/*
 * input.c - console input handling and the VZ-style key bindings.
 *
 * Bindings follow Manual/CHAP02.md ("2.3 カーソルの移動とスクロール"
 * through "2.8 検索と置換"): arrow/Home/End/PgUp/PgDn navigation,
 * BS/DEL/Shift/Ctrl variants for deletion, Ctrl+U to restore deleted
 * characters, Ctrl+B / Ctrl+Y / Ctrl+J / Ctrl+K K / Ctrl+K C for
 * block cut & paste, Ctrl+Q F / Ctrl+C / Ctrl+R / Ctrl+L for search, and
 * an ESC-prefixed file menu (S/O/N/Q/C) standing in for VZ's F1 file
 * menu. Multi-file windows, macros, the DOS command line, EMS/XMS
 * paging and the FEP integration from the original are out of scope for
 * this initial port - see WinVZEditor/README.md.
 */
#include "input.h"
#include "screen.h"

#include <windows.h>
#include <stdio.h>
#include <string.h>

typedef enum {
    MODE_NORMAL,
    MODE_ESC,     /* after ESC, waiting for a menu letter */
    MODE_CTRL_Q,  /* after Ctrl+Q, waiting for F */
    MODE_CTRL_K   /* after Ctrl+K, waiting for K or C */
} InputMode;

static InputMode g_mode = MODE_NORMAL;

static int prompt_line(const char *prompt, char *out, size_t outsz)
{
    HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
    size_t len = 0;
    out[0] = 0;
    for (;;) {
        screen_prompt(prompt, out);
        INPUT_RECORD rec;
        DWORD n;
        if (!ReadConsoleInputW(hIn, &rec, 1, &n) || n == 0) continue;
        if (rec.EventType != KEY_EVENT || !rec.Event.KeyEvent.bKeyDown) continue;
        WORD vk = rec.Event.KeyEvent.wVirtualKeyCode;
        WCHAR ch = rec.Event.KeyEvent.uChar.UnicodeChar;
        if (vk == VK_RETURN) return 1;
        if (vk == VK_ESCAPE) return 0;
        if (vk == VK_BACK) {
            if (len > 0) {
                size_t p = utf8_prev(out, len, len);
                out[p] = 0;
                len = p;
            }
            continue;
        }
        if (ch >= 0x20) {
            int cp = (int)ch;
            if (ch >= 0xD800 && ch <= 0xDBFF) {
                INPUT_RECORD rec2;
                DWORD n2;
                do {
                    if (!ReadConsoleInputW(hIn, &rec2, 1, &n2) || n2 == 0) continue;
                } while (rec2.EventType != KEY_EVENT || !rec2.Event.KeyEvent.bKeyDown);
                WCHAR lo = rec2.Event.KeyEvent.uChar.UnicodeChar;
                cp = 0x10000 + (((int)ch - 0xD800) << 10) + ((int)lo - 0xDC00);
            }
            char enc[4];
            int n2 = utf8_encode(cp, enc);
            if (len + (size_t)n2 < outsz - 1) {
                memcpy(out + len, enc, (size_t)n2);
                len += (size_t)n2;
                out[len] = 0;
            }
        }
    }
}

/* Blocking Y/N/Esc confirmation on the status line. Returns 1 for yes,
 * 0 for no, -1 for cancel. */
static int prompt_confirm(const char *message)
{
    HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
    for (;;) {
        screen_prompt(message, "");
        INPUT_RECORD rec;
        DWORD n;
        if (!ReadConsoleInputW(hIn, &rec, 1, &n) || n == 0) continue;
        if (rec.EventType != KEY_EVENT || !rec.Event.KeyEvent.bKeyDown) continue;
        WORD vk = rec.Event.KeyEvent.wVirtualKeyCode;
        WCHAR ch = rec.Event.KeyEvent.uChar.UnicodeChar;
        if (vk == VK_ESCAPE) return -1;
        if (ch == 'y' || ch == 'Y' || vk == VK_RETURN) return 1;
        if (ch == 'n' || ch == 'N' || ch == ' ') return 0;
    }
}

static void do_save(Editor *ed)
{
    char path[1024];
    if (ed->has_filename) {
        strncpy(path, ed->filename, sizeof(path) - 1);
        path[sizeof(path) - 1] = 0;
    } else {
        if (!prompt_line("Save as: ", path, sizeof(path)) || path[0] == 0) {
            editor_set_status(ed, "Save cancelled");
            return;
        }
    }
    if (editor_save_file(ed, path) == 0)
        editor_set_status(ed, "Saved: %s", path);
    else
        editor_set_status(ed, "Save failed: %s", path);
}

/* Returns 1 if it is safe to proceed (buffer clean, or the user chose
 * to save/discard); 0 if the operation should be aborted. */
static int confirm_discard(Editor *ed, const char *verb)
{
    if (!ed->modified) return 1;
    char msg[256];
    snprintf(msg, sizeof(msg), "Save changes before %s? (Y/N/Esc) ", verb);
    int r = prompt_confirm(msg);
    if (r < 0) return 0;
    if (r == 1) do_save(ed);
    return 1;
}

static void do_open(Editor *ed)
{
    if (!confirm_discard(ed, "opening another file")) {
        editor_set_status(ed, "Open cancelled");
        return;
    }
    char path[1024];
    if (!prompt_line("Open file: ", path, sizeof(path)) || path[0] == 0) {
        editor_set_status(ed, "Open cancelled");
        return;
    }
    if (editor_load_file(ed, path) == 0) {
        editor_set_status(ed, "Opened: %s", path);
    } else {
        editor_new_buffer(ed);
        strncpy(ed->filename, path, sizeof(ed->filename) - 1);
        ed->filename[sizeof(ed->filename) - 1] = 0;
        ed->has_filename = 1;
        editor_set_status(ed, "New file: %s", path);
    }
}

static void do_new(Editor *ed)
{
    if (!confirm_discard(ed, "starting a new file")) {
        editor_set_status(ed, "New cancelled");
        return;
    }
    char path[1024];
    if (!prompt_line("New file name: ", path, sizeof(path)) || path[0] == 0) {
        editor_set_status(ed, "New cancelled");
        return;
    }
    editor_new_buffer(ed);
    strncpy(ed->filename, path, sizeof(ed->filename) - 1);
    ed->filename[sizeof(ed->filename) - 1] = 0;
    ed->has_filename = 1;
    editor_set_status(ed, "New file: %s", path);
}

static void do_quit(Editor *ed)
{
    if (!confirm_discard(ed, "quitting")) {
        editor_set_status(ed, "Quit cancelled");
        return;
    }
    ed->quit = 1;
}

static void do_search_prompt(Editor *ed)
{
    char s[256];
    strncpy(s, ed->search, sizeof(s) - 1);
    s[sizeof(s) - 1] = 0;
    if (prompt_line("Search: ", s, sizeof(s))) {
        editor_set_search(ed, s);
    } else {
        editor_set_status(ed, "");
    }
}

static void handle_normal_key(Editor *ed, const KEY_EVENT_RECORD *k)
{
    WORD vk = k->wVirtualKeyCode;
    WCHAR ch = k->uChar.UnicodeChar;
    DWORD cks = k->dwControlKeyState;
    int ctrl = (cks & (LEFT_CTRL_PRESSED | RIGHT_CTRL_PRESSED)) != 0;
    int shift = (cks & SHIFT_PRESSED) != 0;

    switch (vk) {
    case VK_ESCAPE:
        g_mode = MODE_ESC;
        editor_set_status(ed, "ESC- S)ave O)pen N)ew Q)uit C)lose");
        return;
    case VK_LEFT:
        if (shift) editor_move_word_left(ed);
        else if (ctrl) editor_move_line_start(ed);
        else editor_move_left(ed);
        return;
    case VK_RIGHT:
        if (shift) editor_move_word_right(ed);
        else if (ctrl) editor_move_line_end(ed);
        else editor_move_right(ed);
        return;
    case VK_UP:
        if (ctrl) editor_goto_line(ed, ed->top_line);
        else editor_move_up(ed);
        return;
    case VK_DOWN: {
        if (ctrl) {
            int cols, rows;
            screen_get_size(&cols, &rows);
            (void)cols;
            size_t bottom = ed->top_line + (size_t)(rows > 1 ? rows - 2 : 0);
            editor_goto_line(ed, bottom);
        } else {
            editor_move_down(ed);
        }
        return;
    }
    case VK_HOME:
        if (ctrl) editor_move_buffer_start(ed);
        else editor_move_line_start(ed);
        return;
    case VK_END:
        if (ctrl) editor_move_buffer_end(ed);
        else editor_move_line_end(ed);
        return;
    case VK_PRIOR: {
        int cols, rows;
        screen_get_size(&cols, &rows);
        (void)cols;
        editor_move_page_up(ed, rows > 2 ? rows - 2 : 1);
        return;
    }
    case VK_NEXT: {
        int cols, rows;
        screen_get_size(&cols, &rows);
        (void)cols;
        editor_move_page_down(ed, rows > 2 ? rows - 2 : 1);
        return;
    }
    case VK_INSERT:
        ed->insert_mode = !ed->insert_mode;
        return;
    case VK_RETURN:
        editor_insert_newline(ed, shift);
        return;
    case VK_BACK:
        if (ctrl) editor_delete_to_line_start(ed);
        else if (shift) editor_delete_word_backward(ed);
        else editor_backspace(ed);
        return;
    case VK_DELETE:
        if (ctrl) editor_delete_to_line_end(ed);
        else if (shift) editor_delete_word_forward(ed);
        else editor_delete_forward(ed);
        return;
    case VK_TAB:
        editor_insert_codepoint(ed, '\t');
        return;
    default:
        break;
    }

    if (ctrl && ch != 0 && ch < 0x20) {
        switch (ch) {
        case 2:  /* Ctrl+B */
            editor_toggle_block(ed);
            return;
        case 3:  /* Ctrl+C */
            editor_search_forward(ed);
            return;
        case 10: /* Ctrl+J */
            editor_uncut(ed);
            return;
        case 11: /* Ctrl+K */
            g_mode = MODE_CTRL_K;
            editor_set_status(ed, "Ctrl+K- K)opy C)opy-paste");
            return;
        case 12: /* Ctrl+L */
            editor_grab_word_as_search(ed);
            return;
        case 17: /* Ctrl+Q */
            g_mode = MODE_CTRL_Q;
            editor_set_status(ed, "Ctrl+Q- F)ind");
            return;
        case 18: /* Ctrl+R */
            editor_search_backward(ed);
            return;
        case 21: /* Ctrl+U */
            editor_undo_char(ed);
            return;
        case 25: /* Ctrl+Y */
            editor_cut_line(ed);
            return;
        default:
            return;
        }
    }

    if (ch >= 0x20 && ch != 0x7F) {
        editor_insert_codepoint(ed, (int)ch);
    }
}

static void handle_esc_key(Editor *ed, const KEY_EVENT_RECORD *k)
{
    g_mode = MODE_NORMAL;
    WCHAR ch = k->uChar.UnicodeChar;
    switch (ch) {
    case 'S': case 's': do_save(ed); return;
    case 'O': case 'o': do_open(ed); return;
    case 'N': case 'n': do_new(ed); return;
    case 'Q': case 'q': case 'C': case 'c': do_quit(ed); return;
    default:
        editor_set_status(ed, "");
        return;
    }
}

static void handle_ctrlq_key(Editor *ed, const KEY_EVENT_RECORD *k)
{
    g_mode = MODE_NORMAL;
    WCHAR ch = k->uChar.UnicodeChar;
    if (ch == 'F' || ch == 'f') do_search_prompt(ed);
    else editor_set_status(ed, "");
}

static void handle_ctrlk_key(Editor *ed, const KEY_EVENT_RECORD *k)
{
    g_mode = MODE_NORMAL;
    WCHAR ch = k->uChar.UnicodeChar;
    if (ch == 'K' || ch == 'k') editor_copy_to_register(ed);
    else if (ch == 'C' || ch == 'c') editor_paste_register(ed);
    else editor_set_status(ed, "");
}

void input_process(Editor *ed)
{
    HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
    INPUT_RECORD rec;
    DWORD n;
    if (!ReadConsoleInputW(hIn, &rec, 1, &n) || n == 0) return;
    if (rec.EventType != KEY_EVENT || !rec.Event.KeyEvent.bKeyDown) return;

    const KEY_EVENT_RECORD *k = &rec.Event.KeyEvent;
    switch (g_mode) {
    case MODE_ESC: handle_esc_key(ed, k); return;
    case MODE_CTRL_Q: handle_ctrlq_key(ed, k); return;
    case MODE_CTRL_K: handle_ctrlk_key(ed, k); return;
    case MODE_NORMAL: default: handle_normal_key(ed, k); return;
    }
}
