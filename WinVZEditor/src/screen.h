#ifndef VZWIN_SCREEN_H
#define VZWIN_SCREEN_H

#include <stddef.h>
#include "editor.h"

void screen_init(void);
void screen_shutdown(void);
void screen_get_size(int *cols, int *rows);
void screen_invalidate(void);

/* Draws the whole editor: one or two text panes plus the status line. */
void screen_render(Editor *ed);

/* One-line input window on the status row, with the cursor at
 * `cursor_byte` within `buf`. */
void screen_prompt(const char *prompt, const char *buf, size_t cursor_byte);

/* Centered pop-up menu with `sel` highlighted. */
void screen_menu(const char *title, const char *const *items, int count, int sel);

/* Hands the console back for a child process, then takes it again. */
void screen_suspend(void);
void screen_resume(void);

/* Full-screen drawing used by the filer. Call begin, then any number of
 * text/rule calls, then end to flush.
 * style: 0 normal, 1 header/reverse, 2 current directory, 3 cursor,
 *        4 selected, 5 directory. */
void screen_filer_begin(void);
void screen_filer_text(int x, int y, int w, const char *utf8, int style);
void screen_filer_vrule(int x, int y, int h);
void screen_filer_end(void);

#endif /* VZWIN_SCREEN_H */
