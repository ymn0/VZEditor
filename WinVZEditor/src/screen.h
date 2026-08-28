#ifndef VZWIN_SCREEN_H
#define VZWIN_SCREEN_H

#include "editor.h"

void screen_init(void);
void screen_shutdown(void);
void screen_get_size(int *cols, int *rows);
void screen_render(Editor *ed);
void screen_prompt(const char *prompt, const char *buf);

#endif /* VZWIN_SCREEN_H */
