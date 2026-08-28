/*
 * filer.h - the file manager (Manual chapter 5).
 *
 * VZ's filer is the part that made it a "DOS environment tool" rather
 * than only an editor: it lists a directory (optionally two side by
 * side), lets you select files and act on them, and opens the selection
 * into the editor.
 *
 * The commands follow Manual 5.1-5.3. Where the original shelled out to
 * MS-DOS utilities that no longer exist (ZCOPY, LHA, FD), this port
 * either does the work itself (copy, move, delete, mkdir) or hands the
 * command line to the shell.
 */
#ifndef VZWIN_FILER_H
#define VZWIN_FILER_H

#include <stddef.h>
#include "editor.h"

#define FILER_MAX_PATH  PATH_MAX_LEN
#define FILER_MAX_MASK  128

typedef struct {
    char name[260];
    unsigned long attr;
    unsigned long long size;
    unsigned long long mtime;   /* FILETIME as a 64-bit value */
    int is_dir;
    int selected;
} FileEntry;

typedef struct {
    char path[FILER_MAX_PATH];  /* directory, always ending in a separator */
    char mask[FILER_MAX_MASK];
    FileEntry *files;
    size_t count, cap;
    size_t cursor, top;
    unsigned long long free_bytes;
} FilerPane;

/* Sort options, matching VZ's FS option (Manual 5.2). */
enum {
    FSORT_NAME = 1, FSORT_EXT = 2, FSORT_NEW = 4, FSORT_OLD = 8,
    FSORT_LARGE = 16, FSORT_SMALL = 32, FSORT_DIR = 64
};

/* Mask menu attribute filters. */
enum {
    FMASK_TEXT = 1, FMASK_BINARY = 2, FMASK_ARCHIVE = 4, FMASK_HIDDEN = 8
};

typedef struct {
    FilerPane pane[2];
    int active;        /* 0 or 1 */
    int dual;          /* Window: show two directories */
    int shortview;     /* View: short (names only) or long */
    int sort;
    int maskbits;
    char retdir[FILER_MAX_PATH];  /* RetCD / TrCD toggle */
    int inited;
} Filer;

/* Opens the filer. Files chosen there are loaded into the editor.
 * Returns 1 if at least one file was opened, 0 if cancelled. */
int filer_run(Editor *ed, const char *start_path);

/* The selection from the last filer session, for the &Fg / &Fn macro
 * functions (Manual 11.5). filer_pool_get() returns NULL when the index
 * is past the end. */
const char *filer_pool_get(int index, int fullpath, unsigned long *attr_out);
int filer_pool_count(void);

/* Searches the menu bar for a command letter, as &Fm does. Returns the
 * menu index or -1. */
int filer_menu_index(int ch);

#endif /* VZWIN_FILER_H */
