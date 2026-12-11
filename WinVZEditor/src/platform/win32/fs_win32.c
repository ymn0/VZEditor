/*
 * fs_win32.c - directory listing and file operations for the filer,
 * on the Win32 API. See platform.h for what each call promises.
 */
#include "platform.h"

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct FsDir {
    HANDLE h;
    WIN32_FIND_DATAA fd;
    int pending;      /* FindFirstFile already produced an entry */
};

/* FILETIME counts 100ns ticks from 1601; the editor wants Unix seconds. */
static long long filetime_to_unix(const FILETIME *ft)
{
    unsigned long long t = ((unsigned long long)ft->dwHighDateTime << 32) |
                           ft->dwLowDateTime;
    return (long long)(t / 10000000ULL) - 11644473600LL;
}

static unsigned attr_from_win(DWORD a)
{
    unsigned r = 0;
    if (a & FILE_ATTRIBUTE_DIRECTORY) r |= VZ_FA_DIR;
    if (a & FILE_ATTRIBUTE_READONLY)  r |= VZ_FA_READONLY;
    if (a & FILE_ATTRIBUTE_HIDDEN)    r |= VZ_FA_HIDDEN;
    if (a & FILE_ATTRIBUTE_SYSTEM)    r |= VZ_FA_SYSTEM;
    if (a & FILE_ATTRIBUTE_ARCHIVE)   r |= VZ_FA_ARCHIVE;
    return r;
}

static DWORD attr_to_win(unsigned a)
{
    DWORD r = 0;
    if (a & VZ_FA_READONLY) r |= FILE_ATTRIBUTE_READONLY;
    if (a & VZ_FA_HIDDEN)   r |= FILE_ATTRIBUTE_HIDDEN;
    if (a & VZ_FA_SYSTEM)   r |= FILE_ATTRIBUTE_SYSTEM;
    if (a & VZ_FA_ARCHIVE)  r |= FILE_ATTRIBUTE_ARCHIVE;
    return r ? r : FILE_ATTRIBUTE_NORMAL;
}

FsDir *fs_open(const char *dir)
{
    char pat[PATH_MAX_LEN];
    size_t n = strlen(dir);
    if (n && (dir[n - 1] == '\\' || dir[n - 1] == '/'))
        snprintf(pat, sizeof(pat), "%s*", dir);
    else
        snprintf(pat, sizeof(pat), "%s\\*", dir);

    FsDir *d = (FsDir *)calloc(1, sizeof(*d));
    if (!d) return NULL;
    d->h = FindFirstFileA(pat, &d->fd);
    if (d->h == INVALID_HANDLE_VALUE) { free(d); return NULL; }
    d->pending = 1;
    return d;
}

int fs_next(FsDir *d, FsEntry *out)
{
    if (!d) return 0;
    if (!d->pending && !FindNextFileA(d->h, &d->fd)) return 0;
    d->pending = 0;

    snprintf(out->name, sizeof(out->name), "%s", d->fd.cFileName);
    out->attr = attr_from_win(d->fd.dwFileAttributes);
    out->size = (long long)(((unsigned long long)d->fd.nFileSizeHigh << 32) |
                            d->fd.nFileSizeLow);
    out->mtime = filetime_to_unix(&d->fd.ftLastWriteTime);
    return 1;
}

void fs_close(FsDir *d)
{
    if (!d) return;
    if (d->h != INVALID_HANDLE_VALUE) FindClose(d->h);
    free(d);
}

unsigned fs_attr(const char *path)
{
    DWORD a = GetFileAttributesA(path);
    if (a == INVALID_FILE_ATTRIBUTES) return VZ_FA_INVALID;
    return attr_from_win(a);
}

int fs_set_attr(const char *path, unsigned attr)
{
    return SetFileAttributesA(path, attr_to_win(attr)) ? 0 : -1;
}

int fs_mkdir(const char *path)
{
    if (CreateDirectoryA(path, NULL)) return 0;
    return (GetLastError() == ERROR_ALREADY_EXISTS) ? 0 : -1;
}

int fs_rmdir(const char *path)
{
    return RemoveDirectoryA(path) ? 0 : -1;
}

int fs_unlink(const char *path)
{
    SetFileAttributesA(path, FILE_ATTRIBUTE_NORMAL);
    return DeleteFileA(path) ? 0 : -1;
}

int fs_rename(const char *from, const char *to)
{
    return MoveFileA(from, to) ? 0 : -1;
}

int fs_copy(const char *from, const char *to)
{
    return CopyFileA(from, to, FALSE) ? 0 : -1;
}

int fs_create_empty(const char *path)
{
    HANDLE h = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_NEW,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return -1;
    CloseHandle(h);
    return 0;
}

int fs_getcwd(char *out, size_t n)
{
    return GetCurrentDirectoryA((DWORD)n, out) ? 1 : 0;
}

int fs_chdir(const char *path)
{
    return SetCurrentDirectoryA(path) ? 0 : -1;
}

long long fs_free_space(const char *path)
{
    char root[PATH_MAX_LEN];
    snprintf(root, sizeof(root), "%s", path);
    size_t n = strlen(root);
    if (n && root[n - 1] != '\\' && root[n - 1] != '/' && n + 2 < sizeof(root)) {
        root[n] = '\\';
        root[n + 1] = 0;
    }
    ULARGE_INTEGER freeb;
    if (!GetDiskFreeSpaceExA(root, &freeb, NULL, NULL)) return 0;
    return (long long)freeb.QuadPart;
}

int fs_volumes(FsVolume *out, int max)
{
    DWORD mask = GetLogicalDrives();
    int n = 0;
    for (int i = 0; i < 26 && n < max; i++) {
        if (!(mask & (1u << i))) continue;
        snprintf(out[n].path, sizeof(out[n].path), "%c:\\", 'A' + i);
        UINT t = GetDriveTypeA(out[n].path);
        /* VZ marks removable, fixed and virtual drives differently. */
        const char *fmt = (t == DRIVE_REMOVABLE || t == DRIVE_CDROM) ? "= %c ="
                        : (t == DRIVE_FIXED) ? "[ %c ]" : "( %c )";
        snprintf(out[n].label, sizeof(out[n].label), fmt, 'A' + i);
        n++;
    }
    return n;
}

void fs_root_of(const char *path, char *out, size_t n)
{
    if (path[0] && path[1] == ':') snprintf(out, n, "%c:\\", path[0]);
    else snprintf(out, n, "\\");
}

char fs_sep(void) { return '\\'; }
int  fs_case_insensitive(void) { return 1; }
