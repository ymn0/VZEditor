/*
 * input.h - console key input and the VZ key bindings.
 *
 * Every read in the editor goes through input_next_key(), which drains
 * an injection queue before touching the console. That is what lets a
 * replaying keyboard macro drive prompts and menus as well as the main
 * edit loop.
 */
#ifndef VZWIN_INPUT_H
#define VZWIN_INPUT_H

#include <stddef.h>
#include "editor.h"

typedef struct {
    int vk;     /* Win32 virtual key code */
    int ch;     /* Unicode codepoint, 0 when the key produces none */
    int ctrl;
    int shift;
    int alt;
} KeyInput;

/* Called when the console is resized while input is blocked, so the
 * screen can be repainted before the next key arrives. */
void input_set_redraw_hook(void (*fn)(void));

/* Blocks until a key is available. Returns 1 on success. */
int input_next_key(KeyInput *out);

/* Reads one key and acts on it. */
void input_process(Editor *ed);

/* Queues synthetic input for macro playback. */
void input_inject_key(const KeyInput *k);
void input_inject_text(const char *utf8, size_t len);
void input_clear_injected(void);
int  input_is_replaying(void);

/* Maps a key to a Command, or CMD_NONE. Exposed so the keyboard-macro
 * recorder can tell a bound macro key from an ordinary one. */
Command input_lookup_command(const KeyInput *k, int *arg_out);

#endif /* VZWIN_INPUT_H */
