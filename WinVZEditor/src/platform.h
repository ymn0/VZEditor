/*
 * platform.h - everything the editor needs from the operating system.
 *
 * The editor proper is portable C. What is not portable sits behind the
 * four groups below, each with one implementation per platform under
 * src/platform/<name>/:
 *
 *   term_*    the terminal: size, drawing runs of cells, the cursor,
 *             reading keys, handing the terminal over to a child
 *   plat_mb_* the Japanese legacy code pages (Shift-JIS, EUC-JP,
 *             ISO-2022-JP), which the platform already knows how to
 *             convert; UTF-8 and UTF-16 are handled portably
 *   fs_*      directory listing, file attributes and the file
 *             operations the filer performs
 *   vz_*      the small odds and ends: file access checks, sleeping,
 *             the name of the shell
 *
 * Adding a platform means writing those four files and nothing else.
 */
#ifndef VZWIN_PLATFORM_H
#define VZWIN_PLATFORM_H

#include <stddef.h>
#include "vzkey.h"
#include "editor.h"     /* Encoding */

/* ---------------- terminal ---------------- */

/* Attributes are named rather than expressed as colour bits, because
 * the Windows console takes a bit pattern and a POSIX terminal takes an
 * SGR sequence. Each backend maps these five onto what it has. */
enum {
    VZ_ATTR_NORMAL = 0,
    VZ_ATTR_REVERSE,     /* status line, selected menu entry, cursor row */
    VZ_ATTR_DIM,         /* window frames and the divider */
    VZ_ATTR_SELECTED,    /* filer: a marked file */
    VZ_ATTR_DIRECTORY,   /* filer: a subdirectory */
    VZ_ATTR_COUNT
};

void term_init(void);
void term_shutdown(void);
/* Visible size in cells. Never returns less than 8 x 4. */
void term_get_size(int *cols, int *rows);

/* Draws one run of already-composed UTF-8 at (x,y) in one attribute.
 * The caller guarantees the run fits on the row. */
void term_draw_run(int x, int y, int attr, const char *utf8, size_t len);
void term_set_cursor(int x, int y);
/* Called after the last run of a frame, for backends that buffer. */
void term_flush(void);

/* Hands the terminal to a child process and takes it back. */
void term_suspend(void);
void term_resume(void);

/* Blocks for the next key.
 *    1  a key is in *out
 *    0  input ended
 *   -1  the terminal was resized; nothing is in *out and the caller
 *       should repaint and ask again  */
int term_read_key(KeyInput *out);

/* ---------------- legacy code pages ---------------- */

/* Converts to and from the Japanese legacy encodings. `enc` is one of
 * ENC_SJIS, ENC_EUCJP or ENC_JIS. Both return malloc'd buffers, or NULL
 * when the platform cannot convert. The UTF-8 result is
 * NUL-terminated; the legacy result is not. */
char *plat_mb_to_utf8(const unsigned char *data, size_t len, Encoding enc,
                      size_t *out_len);
unsigned char *plat_utf8_to_mb(const char *utf8, size_t len, Encoding enc,
                               size_t *out_len);

/* ---------------- file system ---------------- */

#define VZ_FA_INVALID   0xFFFFFFFFu
#define VZ_FA_DIR       0x01u
#define VZ_FA_READONLY  0x02u
#define VZ_FA_HIDDEN    0x04u
#define VZ_FA_SYSTEM    0x08u
#define VZ_FA_ARCHIVE   0x10u

#define VZ_NAME_MAX 260

typedef struct {
    char name[VZ_NAME_MAX];
    unsigned attr;
    long long size;
    long long mtime;     /* seconds since the Unix epoch */
} FsEntry;

typedef struct FsDir FsDir;

/* Lists a directory. The entries come back unfiltered, "." and ".."
 * included; the filer applies its own mask and sort. */
FsDir *fs_open(const char *dir);
int    fs_next(FsDir *d, FsEntry *out);   /* 1 = entry, 0 = end */
void   fs_close(FsDir *d);

unsigned fs_attr(const char *path);          /* VZ_FA_INVALID when absent */
int  fs_set_attr(const char *path, unsigned attr);
int  fs_mkdir(const char *path);
int  fs_rmdir(const char *path);
int  fs_unlink(const char *path);            /* clears read-only first */
int  fs_rename(const char *from, const char *to);
int  fs_copy(const char *from, const char *to);   /* one file */
int  fs_create_empty(const char *path);
int  fs_getcwd(char *out, size_t n);
int  fs_chdir(const char *path);
/* Bytes free on the volume `path` sits on; 0 when it cannot be told. */
long long fs_free_space(const char *path);

/* The places the filer's Drive menu jumps to: the drive letters on
 * Windows, and the root, the home directory and the usual mount points
 * on a POSIX system. Returns how many entries were written. */
typedef struct {
    char path[64];    /* where to go: "C:\\" or "/home/you" */
    char label[32];   /* what the menu shows: "[ C ]" or "~ home" */
} FsVolume;

int  fs_volumes(FsVolume *out, int max);
/* The topmost directory `path` belongs to: "C:\" or "/". */
void fs_root_of(const char *path, char *out, size_t n);
/* The separator this platform puts in paths. */
char fs_sep(void);
/* Whether names are compared case-insensitively here. */
int  fs_case_insensitive(void);

/* ---------------- odds and ends ---------------- */

int  vz_file_exists(const char *path);
int  vz_file_writable(const char *path);
void vz_sleep_ms(int ms);
/* The terminal bell / console beep behind the &b macro function. */
void vz_beep(int ms);
/* The interactive shell to run for a bare ESC E. */
const char *vz_shell(void);

/* Case-insensitive compare. Portable, but it belongs with the rest of
 * what used to be spelled with an underscore on Windows. */
int  vz_stricmp(const char *a, const char *b);
int  vz_strnicmp(const char *a, const char *b, size_t n);

#endif /* VZWIN_PLATFORM_H */
