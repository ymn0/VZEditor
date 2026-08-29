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
#include "macrovm.h"

#include <windows.h>
#include <stdio.h>
#include <string.h>

static void open_one(Editor *ed, const char *path, int readonly, int first)
{
    int slot = first ? ed->active : editor_alloc_text(ed);
    if (slot < 0) return;
    ed->active = slot;
    if (editor_load_file(ed, path) != 0) {
        TextBuffer *t = editor_active(ed);
        snprintf(t->filename, sizeof(t->filename), "%s", path);
        t->has_filename = 1;
        editor_set_status(ed, "New file: %s", path);
    }
    editor_active(ed)->readonly = readonly;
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

    int readonly = 0;
    int opened = 0;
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
        open_one(&ed, a, readonly, opened == 0);
        opened++;
    }

    if (opened == 0) {
        editor_set_status(&ed, "F1 or ESC for the file menu, ESC Q to quit");
    } else {
        /* Leave the first file in front, as VZ does. */
        ed.active = 0;
        if (opened > 1) ed.other = 1;
        TextBuffer *t = editor_active(&ed);
        editor_set_status(&ed, "%d file(s) open  [%s]", opened,
                          encoding_name(t->encoding));
    }

    screen_init();
    g_redraw_editor = &ed;
    input_set_redraw_hook(redraw_editor);

    while (!ed.quit) {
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
