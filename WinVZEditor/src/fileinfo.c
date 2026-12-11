/*
 * fileinfo.c - disk stamps, advisory locks and the file history.
 * See fileinfo.h for what each part is for.
 */
#include "fileinfo.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <io.h>
#include <process.h>
#define vz_open   _open
#define vz_close  _close
#define vz_getpid _getpid
#ifndef O_BINARY
#define O_BINARY _O_BINARY
#endif
#else
#include <unistd.h>
#define vz_open   open
#define vz_close  close
#define vz_getpid getpid
#ifndef O_BINARY
#define O_BINARY 0
#endif
#endif

/* ---------------- change detection ---------------- */

void fileinfo_stamp(TextBuffer *t)
{
    struct stat st;
    if (!t->has_filename || stat(t->filename, &st) != 0) {
        t->have_stamp = 0;
        return;
    }
    t->disk_mtime = (long long)st.st_mtime;
    t->disk_size = (long long)st.st_size;
    t->have_stamp = 1;
}

void fileinfo_clear_stamp(TextBuffer *t)
{
    t->have_stamp = 0;
    t->disk_mtime = 0;
    t->disk_size = 0;
}

int fileinfo_changed(const TextBuffer *t)
{
    if (!t->have_stamp || !t->has_filename) return 0;
    struct stat st;
    if (stat(t->filename, &st) != 0) return 1;   /* gone counts as changed */
    return (long long)st.st_mtime != t->disk_mtime ||
           (long long)st.st_size != t->disk_size;
}

/* ---------------- advisory lock ---------------- */

/* ".<name>.vzlock" next to the file, so the lock travels with it on a
 * network share the way a second editor would see it. */
static int lock_path_for(const char *path, char *out, size_t outsz)
{
    const char *base = path;
    for (const char *p = path; *p; p++)
        if (*p == '/' || *p == '\\') base = p + 1;
    if (!*base) return 0;

    size_t dirlen = (size_t)(base - path);
    int n = snprintf(out, outsz, "%.*s.%s.vzlock", (int)dirlen, path, base);
    return n > 0 && (size_t)n < outsz;
}

int filelock_acquire(TextBuffer *t, const char *path, char *owner, size_t ownersz)
{
    filelock_release(t);
    if (owner && ownersz) owner[0] = 0;

    char lp[PATH_MAX_LEN];
    if (!lock_path_for(path, lp, sizeof(lp))) return -1;

    int fd = vz_open(lp, O_WRONLY | O_CREAT | O_EXCL | O_BINARY, 0644);
    if (fd < 0) {
        /* Either someone holds it or the directory will not take one.
         * Reading it back tells the two apart. */
        FILE *f = fopen(lp, "rb");
        if (!f) return -1;
        if (owner && ownersz) {
            size_t rd = fread(owner, 1, ownersz - 1, f);
            owner[rd] = 0;
            for (size_t i = 0; i < rd; i++)
                if (owner[i] == '\n' || owner[i] == '\r') { owner[i] = 0; break; }
        }
        fclose(f);
        return 0;
    }

    /* The exclusive create above is what claims the lock; the note in
     * it is only so the next editor can say who is holding it. */
    vz_close(fd);
    FILE *f = fopen(lp, "wb");
    if (f) {
        fprintf(f, "vzwin pid %ld\n%s\n", (long)vz_getpid(), path);
        fclose(f);
    }

    snprintf(t->lock_path, sizeof(t->lock_path), "%s", lp);
    return 1;
}

int filelock_take_over(TextBuffer *t, const char *path)
{
    char lp[PATH_MAX_LEN];
    if (!lock_path_for(path, lp, sizeof(lp))) return -1;
    remove(lp);
    return filelock_acquire(t, path, NULL, 0);
}

void filelock_release(TextBuffer *t)
{
    if (!t->lock_path[0]) return;
    remove(t->lock_path);
    t->lock_path[0] = 0;
}

/* ---------------- file history ---------------- */

typedef struct {
    char path[PATH_MAX_LEN];
    size_t line, col;
    int tab_width;
} HistEntry;

static HistEntry g_hist[HISTORY_MAX];
static int g_hist_count;
static int g_hist_loaded;
static char g_hist_path[PATH_MAX_LEN];

/* %APPDATA%\vzwin_history, or $HOME/.vzwin_history. A plain file rather
 * than a directory, so there is nothing to create first. */
static const char *history_file(void)
{
    if (g_hist_path[0]) return g_hist_path;

    const char *dir = getenv("APPDATA");
    const char *name = "vzwin_history";
    if (!dir || !*dir) { dir = getenv("USERPROFILE"); }
    if (!dir || !*dir) { dir = getenv("HOME"); name = ".vzwin_history"; }
    if (!dir || !*dir) return NULL;

    if (snprintf(g_hist_path, sizeof(g_hist_path), "%s/%s", dir, name)
            >= (int)sizeof(g_hist_path)) {
        g_hist_path[0] = 0;
        return NULL;
    }
    return g_hist_path;
}

void history_set_path(const char *path)
{
    g_hist_count = 0;
    g_hist_loaded = 0;
    if (path) snprintf(g_hist_path, sizeof(g_hist_path), "%s", path);
    else g_hist_path[0] = 0;
}

void history_load(void)
{
    if (g_hist_loaded) return;
    g_hist_loaded = 1;

    const char *hf = history_file();
    if (!hf) return;
    FILE *f = fopen(hf, "r");
    if (!f) return;

    char line[PATH_MAX_LEN + 64];
    while (g_hist_count < HISTORY_MAX && fgets(line, sizeof(line), f)) {
        /* "<line>\t<col>\t<tab>\t<path>" */
        char *p = line;
        char *e;
        unsigned long ln = strtoul(p, &e, 10);
        if (e == p || *e != '\t') continue;
        p = e + 1;
        unsigned long co = strtoul(p, &e, 10);
        if (e == p || *e != '\t') continue;
        p = e + 1;
        long tw = strtol(p, &e, 10);
        if (e == p || *e != '\t') continue;
        p = e + 1;

        size_t n = strlen(p);
        while (n && (p[n - 1] == '\n' || p[n - 1] == '\r')) p[--n] = 0;
        if (!n || n >= PATH_MAX_LEN) continue;

        HistEntry *h = &g_hist[g_hist_count++];
        memcpy(h->path, p, n + 1);
        h->line = (size_t)ln;
        h->col = (size_t)co;
        h->tab_width = (tw >= 1 && tw <= 64) ? (int)tw : 8;
    }
    fclose(f);
}

void history_save(void)
{
    const char *hf = history_file();
    if (!hf) return;
    FILE *f = fopen(hf, "w");
    if (!f) return;
    for (int i = 0; i < g_hist_count; i++) {
        fprintf(f, "%zu\t%zu\t%d\t%s\n", g_hist[i].line, g_hist[i].col,
                g_hist[i].tab_width, g_hist[i].path);
    }
    fclose(f);
}

/* Windows paths differ only by case and by the slash used. */
static int same_path(const char *a, const char *b)
{
#ifdef _WIN32
    for (;; a++, b++) {
        char x = *a, y = *b;
        if (x == '/') x = '\\';
        if (y == '/') y = '\\';
        if (x >= 'A' && x <= 'Z') x = (char)(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = (char)(y - 'A' + 'a');
        if (x != y) return 0;
        if (!x) return 1;
    }
#else
    return strcmp(a, b) == 0;
#endif
}

void history_record(const char *path, size_t line, size_t col, int tab_width)
{
    if (!path || !*path) return;
    history_load();

    int at = -1;
    for (int i = 0; i < g_hist_count; i++)
        if (same_path(g_hist[i].path, path)) { at = i; break; }

    if (at < 0) {
        if (g_hist_count < HISTORY_MAX) g_hist_count++;
        at = g_hist_count - 1;   /* the oldest entry falls off the end */
    }
    /* Move it to the front. */
    for (int i = at; i > 0; i--) g_hist[i] = g_hist[i - 1];

    HistEntry *h = &g_hist[0];
    snprintf(h->path, sizeof(h->path), "%s", path);
    h->line = line;
    h->col = col;
    h->tab_width = (tab_width >= 1 && tab_width <= 64) ? tab_width : 8;
}

int history_lookup(const char *path, size_t *line, size_t *col, int *tab_width)
{
    if (!path || !*path) return 0;
    history_load();
    for (int i = 0; i < g_hist_count; i++) {
        if (!same_path(g_hist[i].path, path)) continue;
        if (line) *line = g_hist[i].line;
        if (col) *col = g_hist[i].col;
        if (tab_width) *tab_width = g_hist[i].tab_width;
        return 1;
    }
    return 0;
}

int history_count(void)
{
    history_load();
    return g_hist_count;
}

const char *history_path_at(int i)
{
    history_load();
    if (i < 0 || i >= g_hist_count) return NULL;
    return g_hist[i].path;
}
