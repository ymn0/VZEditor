/*
 * main.c - entry point for the native Windows VZ Editor port.
 *
 * Usage: vzwin.exe [file]
 */
#include "editor.h"
#include "screen.h"
#include "input.h"

#include <windows.h>
#include <stdio.h>

int main(int argc, char **argv)
{
    HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);

    DWORD orig_in_mode = 0, orig_out_mode = 0;
    GetConsoleMode(hIn, &orig_in_mode);
    GetConsoleMode(hOut, &orig_out_mode);

    /* Raw-ish input: no line buffering/echo, no Ctrl+C signal handling
     * (VZ uses Ctrl+C for "search forward"), but keep window/resize
     * events so the editor can react to console resizes. */
    SetConsoleMode(hIn, ENABLE_WINDOW_INPUT | ENABLE_EXTENDED_FLAGS);
    SetConsoleMode(hOut, orig_out_mode | ENABLE_PROCESSED_OUTPUT);

    Editor ed;
    editor_init(&ed);

    if (argc > 1) {
        if (editor_load_file(&ed, argv[1]) != 0) {
            editor_new_buffer(&ed);
            snprintf(ed.filename, sizeof(ed.filename), "%s", argv[1]);
            ed.has_filename = 1;
            editor_set_status(&ed, "New file: %s", argv[1]);
        }
    } else {
        editor_set_status(&ed, "ESC-O to open, ESC-S to save, ESC-Q to quit");
    }

    screen_init();

    while (!ed.quit) {
        screen_render(&ed);
        input_process(&ed);
    }

    screen_shutdown();
    editor_free(&ed);

    SetConsoleMode(hIn, orig_in_mode);
    SetConsoleMode(hOut, orig_out_mode);
    return 0;
}
