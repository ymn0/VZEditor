/*
 * command.h - the commands that need to talk to the user.
 *
 * editor.c implements everything that can run without asking anything;
 * this layer adds the file menu, search/replace dialogs, the DOS
 * command line and the window operations, then falls through to
 * editor_exec() for the rest. Key bindings and the macro interpreter
 * both dispatch here, so both reach the same set of commands.
 */
#ifndef VZWIN_COMMAND_H
#define VZWIN_COMMAND_H

#include "editor.h"

void command_exec(Editor *ed, Command cmd, int arg);

/* F1 / ESC: the file menu as a pop-up. */
void command_file_menu(Editor *ed);

/* Shared by ESC Q and ESC X: offers to save modified texts. Returns 0
 * if the user cancelled. */
int command_save_all_modified(Editor *ed, const char *verb);

#endif /* VZWIN_COMMAND_H */
