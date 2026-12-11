/*
 * prompt.h - the one-line input windows VZ opens for filenames, search
 * strings and confirmations, plus the pop-up menus.
 *
 * Each kind of prompt keeps its own history ring, so Up/Down recalls
 * earlier entries the way VZ's ヒストリー機能 does (Manual 2.8).
 */
#ifndef VZWIN_PROMPT_H
#define VZWIN_PROMPT_H

#include <stddef.h>
#include "editor.h"

#define PROMPT_HIST_MAX 16

typedef struct {
    char items[PROMPT_HIST_MAX][SEARCH_MAX];
    int count;
} PromptHistory;

extern PromptHistory hist_file;
extern PromptHistory hist_search;
extern PromptHistory hist_replace;
extern PromptHistory hist_command;
extern PromptHistory hist_macro;

void prompt_history_add(PromptHistory *h, const char *s);

/* Reads a line. `out` is pre-loaded with the default text. Returns 1 if
 * the user confirmed with Return, 0 if they cancelled with ESC. */
int prompt_line(const char *prompt, char *out, size_t outsz, PromptHistory *hist);

/* Y / N / ESC question. Returns 1, 0 or -1 respectively. */
int prompt_confirm(const char *message);

/* Waits for a single character, returning its codepoint, or -1 on ESC. */
int prompt_key(const char *message);

/* Vertical menu. Returns the selected index, or -1 if cancelled. Typing
 * the first letter of an entry selects it directly, as VZ's menus do. */
int prompt_menu(const char *title, const char *const *items, int count);

#endif /* VZWIN_PROMPT_H */
