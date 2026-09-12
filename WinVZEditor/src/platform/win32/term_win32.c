/*
 * term_win32.c - the Windows console behind platform.h's term_*.
 *
 * This is the code that used to live inline in screen.c and input.c:
 * console attributes, WriteConsoleW for runs of text, and
 * ReadConsoleInputW for keys and resize events. Nothing above it knows
 * about the console any more.
 */
#include "platform.h"

#include <windows.h>
#include <stdlib.h>
#include <string.h>

static HANDLE g_hOut, g_hIn;
static WORD g_attr[VZ_ATTR_COUNT];
static WORD g_base = FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE;
static DWORD g_orig_in_mode, g_orig_out_mode;
static int g_have_orig;

static WORD reverse_of(WORD a)
{
    return (WORD)(((a & 0x0F) << 4) | ((a & 0xF0) >> 4));
}

void term_init(void)
{
    g_hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    g_hIn = GetStdHandle(STD_INPUT_HANDLE);

    if (GetConsoleMode(g_hIn, &g_orig_in_mode) &&
        GetConsoleMode(g_hOut, &g_orig_out_mode))
        g_have_orig = 1;

    /* Raw input: no line buffering or echo, and no Ctrl+C signal - VZ
     * binds Ctrl+C itself (Manual appendix #36). ENABLE_WINDOW_INPUT is
     * what delivers the resize events. */
    SetConsoleMode(g_hIn, ENABLE_WINDOW_INPUT | ENABLE_EXTENDED_FLAGS);
    SetConsoleMode(g_hOut, g_orig_out_mode | ENABLE_PROCESSED_OUTPUT);
    SetConsoleOutputCP(CP_UTF8);

    CONSOLE_SCREEN_BUFFER_INFO info;
    if (GetConsoleScreenBufferInfo(g_hOut, &info)) g_base = info.wAttributes;

    g_attr[VZ_ATTR_NORMAL]  = g_base;
    g_attr[VZ_ATTR_REVERSE] = reverse_of(g_base);
    g_attr[VZ_ATTR_DIM]     = (WORD)((g_base & 0xF0) | FOREGROUND_INTENSITY);
    g_attr[VZ_ATTR_SELECTED] =
        (WORD)((g_base & 0xF0) | FOREGROUND_GREEN | FOREGROUND_INTENSITY);
    g_attr[VZ_ATTR_DIRECTORY] =
        (WORD)((g_base & 0xF0) | FOREGROUND_BLUE | FOREGROUND_GREEN |
               FOREGROUND_INTENSITY);

    CONSOLE_CURSOR_INFO ci;
    if (GetConsoleCursorInfo(g_hOut, &ci)) {
        ci.bVisible = TRUE;
        if (ci.dwSize == 0) ci.dwSize = 20;
        SetConsoleCursorInfo(g_hOut, &ci);
    }
}

void term_shutdown(void)
{
    SetConsoleTextAttribute(g_hOut, g_base);
    if (g_have_orig) {
        SetConsoleMode(g_hIn, g_orig_in_mode);
        SetConsoleMode(g_hOut, g_orig_out_mode);
    }
}

void term_get_size(int *cols, int *rows)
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

void term_draw_run(int x, int y, int attr, const char *utf8, size_t len)
{
    if (attr < 0 || attr >= VZ_ATTR_COUNT) attr = VZ_ATTR_NORMAL;

    int wneed = MultiByteToWideChar(CP_UTF8, 0, utf8, (int)len, NULL, 0);
    if (wneed <= 0) return;
    WCHAR *w = (WCHAR *)malloc((size_t)wneed * sizeof(WCHAR));
    if (!w) return;
    MultiByteToWideChar(CP_UTF8, 0, utf8, (int)len, w, wneed);

    COORD pos = { (SHORT)x, (SHORT)y };
    SetConsoleCursorPosition(g_hOut, pos);
    SetConsoleTextAttribute(g_hOut, g_attr[attr]);
    DWORD written;
    WriteConsoleW(g_hOut, w, (DWORD)wneed, &written, NULL);
    free(w);
}

void term_set_cursor(int x, int y)
{
    COORD pos = { (SHORT)x, (SHORT)y };
    SetConsoleCursorPosition(g_hOut, pos);
}

void term_flush(void)
{
    /* The console writes straight through; nothing is buffered here. */
    SetConsoleTextAttribute(g_hOut, g_base);
}

/* ---------------- suspend / resume ---------------- */

static DWORD g_saved_in_mode;
static int g_have_saved_mode;

void term_suspend(void)
{
    if (GetConsoleMode(g_hIn, &g_saved_in_mode)) g_have_saved_mode = 1;
    SetConsoleMode(g_hIn,
                   ENABLE_PROCESSED_INPUT | ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT);
    SetConsoleTextAttribute(g_hOut, g_base);

    COORD home = { 0, 0 };
    DWORD n;
    CONSOLE_SCREEN_BUFFER_INFO info;
    if (GetConsoleScreenBufferInfo(g_hOut, &info)) {
        DWORD cells = (DWORD)info.dwSize.X * (DWORD)info.dwSize.Y;
        FillConsoleOutputCharacterW(g_hOut, L' ', cells, home, &n);
        FillConsoleOutputAttribute(g_hOut, g_base, cells, home, &n);
    }
    SetConsoleCursorPosition(g_hOut, home);
}

void term_resume(void)
{
    if (g_have_saved_mode) SetConsoleMode(g_hIn, g_saved_in_mode);
    else SetConsoleMode(g_hIn, ENABLE_WINDOW_INPUT | ENABLE_EXTENDED_FLAGS);
    SetConsoleOutputCP(CP_UTF8);
}

/* ---------------- keys ---------------- */

/* Win32 virtual key -> VZK_*. Letters and digits already agree. */
static int vk_to_vzk(WORD vk)
{
    switch (vk) {
    case VK_BACK:   return VZK_BACK;
    case VK_TAB:    return VZK_TAB;
    case VK_RETURN: return VZK_RETURN;
    case VK_ESCAPE: return VZK_ESCAPE;
    case VK_PRIOR:  return VZK_PRIOR;
    case VK_NEXT:   return VZK_NEXT;
    case VK_END:    return VZK_END;
    case VK_HOME:   return VZK_HOME;
    case VK_LEFT:   return VZK_LEFT;
    case VK_UP:     return VZK_UP;
    case VK_RIGHT:  return VZK_RIGHT;
    case VK_DOWN:   return VZK_DOWN;
    case VK_INSERT: return VZK_INSERT;
    case VK_DELETE: return VZK_DELETE;
    case VK_F1:  return VZK_F1;   case VK_F2:  return VZK_F2;
    case VK_F3:  return VZK_F3;   case VK_F4:  return VZK_F4;
    case VK_F5:  return VZK_F5;   case VK_F6:  return VZK_F6;
    case VK_F7:  return VZK_F7;   case VK_F8:  return VZK_F8;
    case VK_F9:  return VZK_F9;   case VK_F10: return VZK_F10;
    case VK_F11: return VZK_F11;  case VK_F12: return VZK_F12;
    case VK_OEM_4:     return VZK_OEM_4;
    case VK_OEM_6:     return VZK_OEM_6;
    case VK_OEM_MINUS: return VZK_OEM_MINUS;
    default: break;
    }
    /* 'A'..'Z' and '0'..'9' pass through as themselves. */
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) return (int)vk;
    return VZK_NONE;
}

int term_read_key(KeyInput *out)
{
    for (;;) {
        INPUT_RECORD rec;
        DWORD n;
        if (!ReadConsoleInputW(g_hIn, &rec, 1, &n) || n == 0) return 0;
        if (rec.EventType == WINDOW_BUFFER_SIZE_EVENT) return -1;
        if (rec.EventType != KEY_EVENT || !rec.Event.KeyEvent.bKeyDown) continue;

        const KEY_EVENT_RECORD *k = &rec.Event.KeyEvent;
        WORD vk = k->wVirtualKeyCode;
        /* Modifier keys on their own are not input. */
        if (vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU ||
            vk == VK_CAPITAL || vk == VK_NUMLOCK || vk == VK_SCROLL)
            continue;

        DWORD cks = k->dwControlKeyState;
        memset(out, 0, sizeof(*out));
        out->vk = vk_to_vzk(vk);
        out->ctrl = (cks & (LEFT_CTRL_PRESSED | RIGHT_CTRL_PRESSED)) ? 1 : 0;
        out->shift = (cks & SHIFT_PRESSED) ? 1 : 0;
        out->alt = (cks & (LEFT_ALT_PRESSED | RIGHT_ALT_PRESSED)) ? 1 : 0;

        WCHAR ch = k->uChar.UnicodeChar;
        if (ch >= 0xD800 && ch <= 0xDBFF) {
            /* Surrogate pair: pull the low half before reporting. */
            INPUT_RECORD r2;
            DWORD n2;
            WCHAR lo = 0;
            while (ReadConsoleInputW(g_hIn, &r2, 1, &n2) && n2) {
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
