/*
 * macro.h - keyboard macros and the small macro language.
 *
 * VZ has two kinds of macro (Manual 8.1): a keyboard macro that records
 * keystrokes onto a key, and a full programmable macro language
 * (Manual chapter 11). This port implements the keyboard macro exactly
 * as documented in 8.2 - Ctrl+_ starts recording, an unused key such as
 * Ctrl+\ ends it and becomes the key that replays it - and stores what
 * it recorded as text in a small macro language, so recorded macros can
 * be read, edited and re-run.
 *
 * Macro source syntax:
 *
 *     "text"        insert the literal text
 *     #name         run the command called `name`
 *     #name:N       run it with the numeric argument N
 *     { ... }N      repeat the block N times
 *     { ... }       repeat until a command in the block fails
 *                   (a search that finds nothing ends the loop)
 *     #stop         leave the macro
 *     ;             comment to end of line
 *
 * The full VZ macro language - variables, operators and the system
 * variable set - is not implemented; see WinVZEditor/README.md.
 */
#ifndef VZWIN_MACRO_H
#define VZWIN_MACRO_H

#include "editor.h"
#include "input.h"

/* Ctrl+_ : start recording, or cancel the recording in progress. */
void macro_toggle_record(Editor *ed);

/* Appends one keystroke to the recording. `cmd` is the command the key
 * resolved to (CMD_NONE for a self-inserting character). */
void macro_record_key(Editor *ed, const KeyInput *k, Command cmd, int arg);

/* While recording, an unused key ends the recording and binds the macro
 * to it. Returns 1 if the key was consumed that way. */
int macro_bind_if_recording(Editor *ed, const KeyInput *k);

/* Runs the macro bound to this key, if any. Returns 1 if one ran. */
int macro_try_play(Editor *ed, const KeyInput *k);

/* Ctrl+K _ : insert the source of every recorded macro at the cursor. */
void macro_insert_source(Editor *ed);

/* ESC @ : type a macro statement and run it. */
void macro_prompt_exec(Editor *ed);

/* Interprets macro source. Returns 1 if it ran to completion. */
int macro_run(Editor *ed, const char *src);

/* Renders a key as it appears in macro source, e.g. "^\". */
void macro_key_name(const KeyInput *k, char *out, size_t outsz);

#endif /* VZWIN_MACRO_H */
