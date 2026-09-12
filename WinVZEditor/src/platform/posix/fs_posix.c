/*
 * fs_posix.c - directory listing and file operations for the filer, on
 * POSIX. See platform.h for what each call promises.
 *
 * The DOS attribute bits have no exact counterpart here, so they are
 * mapped to what does exist: a leading dot is "hidden", write
 * permission stands in for the read-only bit, and everything that is
 * not a directory carries the archive bit so the filer's Archive filter
 * still means "ordinary files".
 */
#include "platform.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

struct FsDir {
    DIR *d;
    char path[PATH_MAX_LEN];
};

static unsigned attr_of(const char *full, const char *name)
{
    struct stat st;
    unsigned a = 0;
    if (name[0] == '.' && strcmp(name, ".") != 0 && strcmp(name, "..") != 0)
        a |= VZ_FA_HIDDEN;
    if (stat(full, &st) != 0) return a;
    if (S_ISDIR(st.st_mode)) a |= VZ_FA_DIR;
    else a |= VZ_FA_ARCHIVE;
    if (access(full, W_OK) != 0) a |= VZ_FA_READONLY;
    if (!S_ISDIR(st.st_mode) && !S_ISREG(st.st_mode)) a |= VZ_FA_SYSTEM;
    return a;
}

static void join(char *out, size_t cap, const char *dir, const char *name)
{
    size_t n = strlen(dir);
    if (n && (dir[n - 1] == '/' || dir[n - 1] == '\\'))
        snprintf(out, cap, "%s%s", dir, name);
    else
        snprintf(out, cap, "%s/%s", dir, name);
}

FsDir *fs_open(const char *dir)
{
    FsDir *d = (FsDir *)calloc(1, sizeof(*d));
    if (!d) return NULL;
    d->d = opendir(dir && *dir ? dir : ".");
    if (!d->d) { free(d); return NULL; }
    snprintf(d->path, sizeof(d->path), "%s", dir && *dir ? dir : ".");
    return d;
}

int fs_next(FsDir *d, FsEntry *out)
{
    if (!d) return 0;
    struct dirent *e = readdir(d->d);
    if (!e) return 0;

    snprintf(out->name, sizeof(out->name), "%s", e->d_name);

    char full[PATH_MAX_LEN];
    join(full, sizeof(full), d->path, e->d_name);

    struct stat st;
    if (stat(full, &st) == 0) {
        out->size = (long long)st.st_size;
        out->mtime = (long long)st.st_mtime;
    } else {
        out->size = 0;
        out->mtime = 0;
    }
    out->attr = attr_of(full, e->d_name);
    return 1;
}

void fs_close(FsDir *d)
{
    if (!d) return;
    closedir(d->d);
    free(d);
}

unsigned fs_attr(const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0) return VZ_FA_INVALID;

    const char *base = path;
    for (const char *p = path; *p; p++) if (*p == '/') base = p + 1;
    return attr_of(path, base);
}

int fs_set_attr(const char *path, unsigned attr)
{
    /* Only the read-only bit maps onto anything here: it turns the write
     * permissions off and on. The others are ignored rather than
     * pretended to work. */
    struct stat st;
    if (stat(path, &st) != 0) return -1;
    mode_t m = st.st_mode & 07777;
    if (attr & VZ_FA_READONLY) m &= (mode_t)~0222;
    else m |= (mode_t)((st.st_mode & 0444) >> 1) & 0222;
    return chmod(path, m) == 0 ? 0 : -1;
}

int fs_mkdir(const char *path)
{
    if (mkdir(path, 0777) == 0) return 0;
    return (errno == EEXIST) ? 0 : -1;
}

int fs_rmdir(const char *path) { return rmdir(path) == 0 ? 0 : -1; }

int fs_unlink(const char *path)
{
    if (unlink(path) == 0) return 0;
    /* A file with no write permission can still be removed when its
     * directory allows it, so a failure here is a real one - but try
     * once more after clearing the read-only bit, as Windows does. */
    fs_set_attr(path, 0);
    return unlink(path) == 0 ? 0 : -1;
}

int fs_rename(const char *from, const char *to)
{
    return rename(from, to) == 0 ? 0 : -1;
}

int fs_copy(const char *from, const char *to)
{
    FILE *in = fopen(from, "rb");
    if (!in) return -1;
    FILE *out = fopen(to, "wb");
    if (!out) { fclose(in); return -1; }

    char buf[65536];
    int rc = 0;
    for (;;) {
        size_t n = fread(buf, 1, sizeof(buf), in);
        if (n == 0) { if (ferror(in)) rc = -1; break; }
        if (fwrite(buf, 1, n, out) != n) { rc = -1; break; }
    }
    if (fclose(out) != 0) rc = -1;
    fclose(in);

    if (rc == 0) {
        struct stat st;
        if (stat(from, &st) == 0) chmod(to, st.st_mode & 07777);
    } else {
        remove(to);
    }
    return rc;
}

int fs_create_empty(const char *path)
{
    if (access(path, F_OK) == 0) return -1;
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    fclose(f);
    return 0;
}

int fs_getcwd(char *out, size_t n) { return getcwd(out, n) ? 1 : 0; }
int fs_chdir(const char *path) { return chdir(path) == 0 ? 0 : -1; }

long long fs_free_space(const char *path)
{
    struct statvfs vfs;
    if (statvfs(path && *path ? path : ".", &vfs) != 0) return 0;
    return (long long)vfs.f_bavail * (long long)vfs.f_frsize;
}

int fs_volumes(FsVolume *out, int max)
{
    /* There are no drive letters, so the Drive menu offers the places
     * one actually jumps to on a Unix system. */
    static const char *const fixed[][2] = {
        { "/",      "/    root" },
        { "/mnt",   "/mnt" },
        { "/media", "/media" },
        { "/tmp",   "/tmp" },
    };
    int n = 0;

    const char *home = getenv("HOME");
    if (home && *home && n < max) {
        snprintf(out[n].path, sizeof(out[n].path), "%s", home);
        snprintf(out[n].label, sizeof(out[n].label), "~    home");
        n++;
    }
    for (size_t i = 0; i < sizeof(fixed) / sizeof(fixed[0]) && n < max; i++) {
        if (fs_attr(fixed[i][0]) == VZ_FA_INVALID) continue;
        snprintf(out[n].path, sizeof(out[n].path), "%s", fixed[i][0]);
        snprintf(out[n].label, sizeof(out[n].label), "%s", fixed[i][1]);
        n++;
    }
    return n;
}

void fs_root_of(const char *path, char *out, size_t n)
{
    (void)path;
    snprintf(out, n, "/");
}

char fs_sep(void) { return '/'; }
int  fs_case_insensitive(void) { return 0; }
