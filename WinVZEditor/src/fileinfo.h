/*
 * fileinfo.h - what the editor knows about a file besides its text:
 * whether it changed on disk behind our back, whether another editor
 * has it open, and where the cursor was the last time it was edited.
 *
 * The original VZ ran alone on a single-tasking DOS, so none of this
 * arose. On Windows the same file is routinely touched by a build, a
 * git checkout or a second editor while it sits in a buffer, which is
 * how edits get lost.
 *
 * This is plain C on stdio and stat, so the self-tests exercise it.
 */
#ifndef VZWIN_FILEINFO_H
#define VZWIN_FILEINFO_H

#include <stddef.h>
#include "editor.h"

/* --- change detection --- */

/* Records the size and modification time the file has right now. Called
 * after every successful read and write, so the buffer knows which
 * version of the file it corresponds to. */
void fileinfo_stamp(TextBuffer *t);
/* Forgets the stamp - for a buffer with no file behind it any more. */
void fileinfo_clear_stamp(TextBuffer *t);
/* 1 when the file on disk no longer matches the stamp: someone else
 * wrote it, or it was deleted. 0 when it matches, or when there is
 * nothing to compare against. */
int  fileinfo_changed(const TextBuffer *t);

/* --- advisory lock --- */

/* Tries to claim `path` for this buffer. Returns:
 *    1  claimed
 *    0  someone else holds it; `owner` (may be NULL) gets their note
 *   -1  no lock could be made (read-only directory, and so on), which
 *       is not an error - editing goes ahead unlocked.
 * The lock is a sibling file, ".<name>.vzlock", holding the process id
 * and the path. It is advisory: it stops a second vzwin from silently
 * editing the same file, nothing more. */
int  filelock_acquire(TextBuffer *t, const char *path,
                      char *owner, size_t ownersz);
/* Takes a lock over: removes whatever is there and claims it. For when
 * the user decides to edit anyway - usually a lock an editor that
 * crashed left behind, which would otherwise sit there for ever. */
int  filelock_take_over(TextBuffer *t, const char *path);
/* Drops the lock this buffer holds, if any. Safe to call always. */
void filelock_release(TextBuffer *t);

/* --- file history --- */

#define HISTORY_MAX 64

/* Reads the history file (once; later calls are cheap). */
void history_load(void);
/* Writes it back. Called when the editor exits. */
void history_save(void);
/* Overrides where the history lives - used by the self-tests. Pass NULL
 * to go back to the per-user default. */
void history_set_path(const char *path);

/* Remembers a file at a cursor position. The newest entry comes first;
 * re-recording a path moves it to the front instead of duplicating. */
void history_record(const char *path, size_t line, size_t col, int tab_width);
/* Looks a path up. Returns 1 and fills whichever outputs are non-NULL. */
int  history_lookup(const char *path, size_t *line, size_t *col,
                    int *tab_width);

int  history_count(void);
const char *history_path_at(int i);   /* NULL when i is out of range */

#endif /* VZWIN_FILEINFO_H */
