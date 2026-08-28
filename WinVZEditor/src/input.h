#ifndef VZWIN_INPUT_H
#define VZWIN_INPUT_H

#include "editor.h"

/* Blocks for one console input event and dispatches it. May set
 * ed->quit, ed->status_msg, or mutate the buffer. */
void input_process(Editor *ed);

#endif /* VZWIN_INPUT_H */
