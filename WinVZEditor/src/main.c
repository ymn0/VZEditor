/*
 * main.c - entry point for the native Windows VZ Editor port.
 *
 * Usage: vzwin.exe [-r] [-x] [-i] [+macrofile] [file ...]
 *   -r  open the files read only
 *   -x  treat search strings as regular expressions
 *   -i  ignore case when searching
 *   -a  the terminal draws East Asian Ambiguous characters double width
 *   +f  load macro definitions from file f
 *
 * VZ can hold several files at once (Manual 2.6); listing more than one
 * on the command line opens them all, with the first one in front.
 */
#include "editor.h"
#include "screen.h"
#include "input.h"
#include "encoding.h"
#include "command.h"
#include "fileinfo.h"
#include "macrovm.h"

#include <windows.h>
#include <stdio.h>
#include <string.h>

static void open_one(Editor *ed, const char *path, int readonly, int first)
{
    /* Free the empty text the editor starts with, so the first file
     * lands in slot 0 rather than behind an untitled buffer. */
    if (first) {
        TextBuffer *t = &ed->texts[ed->active];
        if (!t->has_filename && !t->modified) {
            larr_free(&t->buf);
            larr_init(&t->buf);
            t->in_use = 0;
        }
    }
    command_open_file(ed, path, readonly);
}

/* The editor the resize hook repaints. */
static Editor *g_redraw_editor;

static void redraw_editor(void)
{
    if (g_redraw_editor && !mvm_get()->silent) screen_render(g_redraw_editor);
}

int main(int argc, char **argv)
{
    HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);

    DWORD orig_in_mode = 0, orig_out_mode = 0;
    GetConsoleMode(hIn, &orig_in_mode);
    GetConsoleMode(hOut, &orig_out_mode);

    /* Raw input: no line buffering or echo, and no Ctrl+C signal - VZ
     * binds Ctrl+C itself (Manual appendix #36). */
    SetConsoleMode(hIn, ENABLE_WINDOW_INPUT | ENABLE_EXTENDED_FLAGS);
    SetConsoleMode(hOut, orig_out_mode | ENABLE_PROCESSED_OUTPUT);

    Editor ed;
    editor_init(&ed);
    mvm_init(mvm_get(), &ed);

    /* The screen has to be up before the first file is opened: opening
     * one can ask a question (a stale lock, say). */
    screen_init();
    g_redraw_editor = &ed;
    input_set_redraw_hook(redraw_editor);
    history_load();

    int readonly = 0;
    int first_file = 1;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        /* "+file" loads macro definitions, as VZ's command line does. */
        if (a[0] == '+' && a[1]) {
            mvm_load_file(mvm_get(), a + 1);
            continue;
        }
        if (a[0] == '-' && a[1]) {
            for (const char *p = a + 1; *p; p++) {
                if (*p == 'r') readonly = 1;
                else if (*p == 'x') ed.search_regex = 1;
                else if (*p == 'i') ed.search_icase = 1;
                else if (*p == 'a') strutil_set_ambiguous_wide(1);
            }
            continue;
        }
        open_one(&ed, a, readonly, first_file);
        first_file = 0;
    }

    /* Leave the first file in front, as VZ does. A file the user
     * declined to open leaves its slot empty, so pick the first one that
     * is actually there. */
    int front = -1, count = 0;
    ed.other = -1;
    for (int i = 0; i < MAX_TEXTS; i++) {
        if (!ed.texts[i].in_use) continue;
        if (front < 0) front = i;
        else if (ed.other < 0) ed.other = i;
        count++;
    }
    if (front < 0) {
        editor_reset_text(&ed.texts[0]);
        front = 0;
        count = 0;
    }
    ed.active = front;
    if (count <= 1) ed.other = -1;

    if (count == 0) {
        editor_set_status(&ed, "F1 or ESC for the file menu, ESC Q to quit");
    } else {
        TextBuffer *t = editor_active(&ed);
        editor_set_status(&ed, "%d file(s) open  [%s]", count,
                          encoding_name(t->encoding));
    }

    while (!ed.quit) {
        /* An edit that could not be applied is reported rather than
         * silently dropped. */
        if (editor_alloc_failed()) {
            editor_set_status(&ed, "Out of memory: the last change was not applied");
            editor_clear_alloc_failed();
        }
        /* ss (Manual 11.7): a macro can silence the screen while it
         * works; &d or #? turns drawing back on. */
        if (!mvm_get()->silent) screen_render(&ed);
        input_process(&ed);
    }

    screen_shutdown();
    editor_free(&ed);

    SetConsoleMode(hIn, orig_in_mode);
    SetConsoleMode(hOut, orig_out_mode);
    return 0;
}
