/*
 * filer.c - the file manager. See filer.h and Manual chapter 5.
 */
#include "filer.h"
#include "screen.h"
#include "input.h"
#include "prompt.h"
#include "command.h"

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static Filer g_filer;

/* Selection carried over for the &Fg / &Fn macro functions. */
#define POOL_MAX 4096
static char g_pool[POOL_MAX][FILER_MAX_PATH];
static unsigned long g_pool_attr[POOL_MAX];
static int g_pool_count;

/* ---------------- path helpers ---------------- */

static void path_ensure_sep(char *p, size_t cap)
{
    size_t n = strlen(p);
    if (n == 0) return;
    if (p[n - 1] == '\\' || p[n - 1] == '/') return;
    if (n + 2 < cap) { p[n] = '\\'; p[n + 1] = 0; }
}

static void path_join(char *out, size_t cap, const char *dir, const char *name)
{
    snprintf(out, cap, "%s", dir);
    path_ensure_sep(out, cap);
    size_t n = strlen(out);
    snprintf(out + n, cap - n, "%s", name);
}

/* Moves `path` to its parent directory. Returns 0 if already at a root. */
static int path_up(char *path)
{
    size_t n = strlen(path);
    while (n > 0 && (path[n - 1] == '\\' || path[n - 1] == '/')) n--;
    if (n == 0) return 0;
    size_t cut = n;
    while (cut > 0 && path[cut - 1] != '\\' && path[cut - 1] != '/') cut--;
    if (cut <= 2) {                 /* "C:\" - already the root */
        if (n <= 2) return 0;
        path[cut] = 0;
        return 1;
    }
    path[cut] = 0;
    return 1;
}

/* True if `name` matches a DOS-style wildcard mask. Several masks may be
 * given separated by spaces or semicolons, as VZ's Path window allows. */
static int wild_one(const char *name, const char *pat)
{
    const char *n = name, *p = pat;
    const char *star_p = NULL, *star_n = NULL;
    while (*n) {
        char pc = *p, nc = *n;
        if (pc >= 'a' && pc <= 'z') pc = (char)(pc - 'a' + 'A');
        if (nc >= 'a' && nc <= 'z') nc = (char)(nc - 'a' + 'A');
        if (*p == '?' || (*p && pc == nc)) { p++; n++; continue; }
        if (*p == '*') { star_p = p++; star_n = n; continue; }
        if (star_p) { p = star_p + 1; n = ++star_n; continue; }
        return 0;
    }
    while (*p == '*') p++;
    return *p == 0;
}

static int wild_match(const char *name, const char *mask)
{
    char one[FILER_MAX_MASK];
    const char *s = mask;
    if (!*s) return 1;
    while (*s) {
        while (*s == ' ' || *s == ';') s++;
        if (!*s) break;
        size_t n = 0;
        while (*s && *s != ' ' && *s != ';' && n < sizeof(one) - 1) one[n++] = *s++;
        one[n] = 0;
        if (wild_one(name, one)) return 1;
    }
    return 0;
}

/* ---------------- directory reading ---------------- */

static int cmp_entries(const void *a, const void *b)
{
    const FileEntry *x = (const FileEntry *)a, *y = (const FileEntry *)b;

    /* Directories always come first (Manual 5.2). */
    if (x->is_dir != y->is_dir) return y->is_dir - x->is_dir;
    /* ".." above everything else. */
    int xdd = strcmp(x->name, "..") == 0, ydd = strcmp(y->name, "..") == 0;
    if (xdd != ydd) return ydd - xdd;

    int s = g_filer.sort;
    if (s & FSORT_EXT) {
        const char *xe = strrchr(x->name, '.'), *ye = strrchr(y->name, '.');
        int c = _stricmp(xe ? xe : "", ye ? ye : "");
        if (c) return c;
    }
    if (s & FSORT_NEW) {
        if (x->mtime != y->mtime) return (x->mtime < y->mtime) ? 1 : -1;
    }
    if (s & FSORT_OLD) {
        if (x->mtime != y->mtime) return (x->mtime > y->mtime) ? 1 : -1;
    }
    if (s & FSORT_LARGE) {
        if (x->size != y->size) return (x->size < y->size) ? 1 : -1;
    }
    if (s & FSORT_SMALL) {
        if (x->size != y->size) return (x->size > y->size) ? 1 : -1;
    }
    return _stricmp(x->name, y->name);
}

static void pane_free(FilerPane *p)
{
    free(p->files);
    p->files = NULL;
    p->count = p->cap = 0;
}

static void pane_add(FilerPane *p, const FileEntry *e)
{
    if (p->count >= p->cap) {
        size_t ncap = p->cap ? p->cap * 2 : 64;
        FileEntry *nf = (FileEntry *)realloc(p->files, ncap * sizeof(FileEntry));
        if (!nf) return;
        p->files = nf;
        p->cap = ncap;
    }
    p->files[p->count++] = *e;
}

/* Text vs binary, decided the way VZ decides it: by extension. */
static int ext_is_text(const char *name)
{
    static const char *const text_ext[] = {
        ".txt", ".doc", ".def", ".asm", ".inc", ".c", ".h", ".cpp", ".md",
        ".bat", ".ini", ".log", ".json", ".xml", ".html", ".css", ".js", ".py"
    };
    const char *e = strrchr(name, '.');
    if (!e) return 0;
    for (size_t i = 0; i < sizeof(text_ext) / sizeof(text_ext[0]); i++)
        if (_stricmp(e, text_ext[i]) == 0) return 1;
    return 0;
}

static void pane_read(FilerPane *p)
{
    pane_free(p);
    p->cursor = p->top = 0;

    char pat[FILER_MAX_PATH];
    snprintf(pat, sizeof(pat), "%s", p->path);
    path_ensure_sep(pat, sizeof(pat));
    size_t n = strlen(pat);
    snprintf(pat + n, sizeof(pat) - n, "*");

    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (strcmp(fd.cFileName, ".") == 0) continue;

            int is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            int is_dotdot = strcmp(fd.cFileName, "..") == 0;

            if (!is_dir) {
                if (!wild_match(fd.cFileName, p->mask)) continue;
                if ((g_filer.maskbits & FMASK_TEXT) && !ext_is_text(fd.cFileName))
                    continue;
                if ((g_filer.maskbits & FMASK_BINARY) && ext_is_text(fd.cFileName))
                    continue;
                if ((g_filer.maskbits & FMASK_ARCHIVE) &&
                    !(fd.dwFileAttributes & FILE_ATTRIBUTE_ARCHIVE))
                    continue;
            }
            if (!is_dotdot && !(g_filer.maskbits & FMASK_HIDDEN) &&
                (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)))
                continue;

            FileEntry e;
            memset(&e, 0, sizeof(e));
            snprintf(e.name, sizeof(e.name), "%s", fd.cFileName);
            e.attr = fd.dwFileAttributes;
            e.is_dir = is_dir;
            e.size = ((unsigned long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            e.mtime = ((unsigned long long)fd.ftLastWriteTime.dwHighDateTime << 32) |
                      fd.ftLastWriteTime.dwLowDateTime;
            pane_add(p, &e);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }

    if (p->count > 1) qsort(p->files, p->count, sizeof(FileEntry), cmp_entries);

    ULARGE_INTEGER freeb;
    char root[FILER_MAX_PATH];
    snprintf(root, sizeof(root), "%s", p->path);
    path_ensure_sep(root, sizeof(root));
    if (GetDiskFreeSpaceExA(root, &freeb, NULL, NULL)) p->free_bytes = freeb.QuadPart;
    else p->free_bytes = 0;
}

static FilerPane *active_pane(void) { return &g_filer.pane[g_filer.active]; }

/* ---------------- selection ---------------- */

static size_t pane_selected_count(FilerPane *p)
{
    size_t n = 0;
    for (size_t i = 0; i < p->count; i++) if (p->files[i].selected) n++;
    return n;
}

static unsigned long long pane_selected_size(FilerPane *p)
{
    unsigned long long n = 0;
    for (size_t i = 0; i < p->count; i++)
        if (p->files[i].selected) n += p->files[i].size;
    return n;
}

/* Copies the current selection (or the cursor entry) into the pool the
 * macro functions read. */
static void pool_capture(FilerPane *p)
{
    g_pool_count = 0;
    for (size_t i = 0; i < p->count && g_pool_count < POOL_MAX; i++) {
        if (!p->files[i].selected) continue;
        path_join(g_pool[g_pool_count], FILER_MAX_PATH, p->path, p->files[i].name);
        g_pool_attr[g_pool_count] = p->files[i].attr;
        g_pool_count++;
    }
    if (g_pool_count == 0 && p->count > 0 && p->cursor < p->count) {
        path_join(g_pool[0], FILER_MAX_PATH, p->path, p->files[p->cursor].name);
        g_pool_attr[0] = p->files[p->cursor].attr;
        g_pool_count = 1;
    }
}

const char *filer_pool_get(int index, int fullpath, unsigned long *attr_out)
{
    if (index < 0 || index >= g_pool_count) return NULL;
    if (attr_out) *attr_out = g_pool_attr[index];
    if (fullpath) return g_pool[index];
    const char *slash = strrchr(g_pool[index], '\\');
    return slash ? slash + 1 : g_pool[index];
}

int filer_pool_count(void) { return g_pool_count; }

/* ---------------- drawing ---------------- */

static const char *const menu_items[] = {
    "File", "Drive", "Mask", "Path", "Sort", "View", "Window",
    "All", "TrCD", "RetCD", "Compare", "Exec"
};
#define MENU_COUNT ((int)(sizeof(menu_items) / sizeof(menu_items[0])))

int filer_menu_index(int ch)
{
    int want = (ch >= 'a' && ch <= 'z') ? ch - 'a' + 'A' : ch;
    for (int i = 0; i < MENU_COUNT; i++) {
        int c = menu_items[i][0];
        if (c == want) return i;
    }
    return -1;
}

static void fmt_size(unsigned long long v, char *out, size_t cap)
{
    if (v < 1024ULL) snprintf(out, cap, "%lluB", v);
    else if (v < 1024ULL * 1024) snprintf(out, cap, "%.1fK", (double)v / 1024.0);
    else if (v < 1024ULL * 1024 * 1024)
        snprintf(out, cap, "%.1fM", (double)v / (1024.0 * 1024.0));
    else snprintf(out, cap, "%.1fG", (double)v / (1024.0 * 1024.0 * 1024.0));
}

static void fmt_entry(FilerPane *p, size_t i, int width, char *out, size_t cap)
{
    FileEntry *e = &p->files[i];
    if (g_filer.shortview || width < 34) {
        snprintf(out, cap, "%c%s%s",
                 e->selected ? '>' : ' ',
                 e->name,
                 e->is_dir ? "\\" : "");
        return;
    }

    char sz[16];
    if (e->is_dir) snprintf(sz, sizeof(sz), "<DIR>");
    else fmt_size(e->size, sz, sizeof(sz));

    FILETIME ft;
    ft.dwLowDateTime = (DWORD)(e->mtime & 0xFFFFFFFF);
    ft.dwHighDateTime = (DWORD)(e->mtime >> 32);
    SYSTEMTIME st;
    char when[24] = "";
    if (FileTimeToSystemTime(&ft, &st))
        snprintf(when, sizeof(when), "%02d-%02d-%02d %02d:%02d",
                 st.wYear % 100, st.wMonth, st.wDay, st.wHour, st.wMinute);

    char attr[5];
    attr[0] = (e->attr & FILE_ATTRIBUTE_READONLY) ? 'R' : '-';
    attr[1] = (e->attr & FILE_ATTRIBUTE_HIDDEN) ? 'H' : '-';
    attr[2] = (e->attr & FILE_ATTRIBUTE_SYSTEM) ? 'S' : '-';
    attr[3] = (e->attr & FILE_ATTRIBUTE_ARCHIVE) ? 'A' : '-';
    attr[4] = 0;

    int namew = width - 32;
    if (namew < 8) namew = 8;
    snprintf(out, cap, "%c%-*.*s %8s %14s %s",
             e->selected ? '>' : ' ',
             namew, namew, e->name, sz, when, attr);
}

static void draw_pane(FilerPane *p, int x, int y, int w, int h, int focused)
{
    char line[512];

    /* Title: the directory, reversed when it is the current directory. */
    char cur[FILER_MAX_PATH];
    GetCurrentDirectoryA(sizeof(cur), cur);
    path_ensure_sep(cur, sizeof(cur));
    char here[FILER_MAX_PATH];
    snprintf(here, sizeof(here), "%s", p->path);
    path_ensure_sep(here, sizeof(here));
    int is_cwd = (_stricmp(cur, here) == 0);

    snprintf(line, sizeof(line), "%s%s", is_cwd ? "*" : " ", p->path);
    screen_filer_text(x, y, w, line, is_cwd ? 2 : (focused ? 1 : 0));

    int rows = h - 2;
    if (rows < 1) rows = 1;
    if (p->cursor >= p->count) p->cursor = p->count ? p->count - 1 : 0;
    if (p->cursor < p->top) p->top = p->cursor;
    if (p->cursor >= p->top + (size_t)rows) p->top = p->cursor - (size_t)rows + 1;

    for (int r = 0; r < rows; r++) {
        size_t i = p->top + (size_t)r;
        if (i >= p->count) {
            screen_filer_text(x, y + 1 + r, w, "", 0);
            continue;
        }
        fmt_entry(p, i, w, line, sizeof(line));
        int style = 0;
        if (focused && i == p->cursor) style = 3;        /* cursor */
        else if (p->files[i].selected) style = 4;        /* selected */
        else if (p->files[i].is_dir) style = 5;          /* directory */
        screen_filer_text(x, y + 1 + r, w, line, style);
    }

    /* Footer: file count and free space, or the selection totals. */
    size_t sel = pane_selected_count(p);
    char sz[16];
    if (sel) {
        fmt_size(pane_selected_size(p), sz, sizeof(sz));
        snprintf(line, sizeof(line), "%zu selected  %s", sel, sz);
    } else {
        fmt_size(p->free_bytes, sz, sizeof(sz));
        snprintf(line, sizeof(line), "%zu files  %s free", p->count, sz);
    }
    screen_filer_text(x, y + h - 1, w, line, 1);
}

static void filer_draw(Editor *ed)
{
    int cols, rows;
    screen_get_size(&cols, &rows);

    screen_filer_begin();

    /* Menu bar. */
    char bar[512];
    size_t o = 0;
    bar[0] = 0;
    for (int i = 0; i < MENU_COUNT; i++)
        o += (size_t)snprintf(bar + o, sizeof(bar) - o, " %s", menu_items[i]);
    screen_filer_text(0, 0, cols, bar, 1);

    int body_y = 1;
    int body_h = rows - 2;
    if (body_h < 3) body_h = 3;

    if (g_filer.dual) {
        int w = (cols - 1) / 2;
        draw_pane(&g_filer.pane[0], 0, body_y, w, body_h, g_filer.active == 0);
        screen_filer_vrule(w, body_y, body_h);
        draw_pane(&g_filer.pane[1], w + 1, body_y, cols - w - 1, body_h,
                  g_filer.active == 1);
    } else {
        draw_pane(active_pane(), 0, body_y, cols, body_h, 1);
    }

    const char *msg = ed->status_msg[0] ? ed->status_msg
        : "Space:select  Enter:open  BS:parent  Tab:window  ESC:quit";
    screen_filer_text(0, rows - 1, cols, msg, 1);

    screen_filer_end();
}

/* ---------------- file operations ---------------- */

/* Recursively removes a directory tree. */
static int remove_tree(const char *dir)
{
    char pat[FILER_MAX_PATH];
    snprintf(pat, sizeof(pat), "%s\\*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0)
                continue;
            char sub[FILER_MAX_PATH];
            snprintf(sub, sizeof(sub), "%s\\%s", dir, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) remove_tree(sub);
            else {
                SetFileAttributesA(sub, FILE_ATTRIBUTE_NORMAL);
                DeleteFileA(sub);
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    return RemoveDirectoryA(dir) ? 0 : -1;
}

static int copy_tree(const char *src, const char *dst)
{
    if (!CreateDirectoryA(dst, NULL) && GetLastError() != ERROR_ALREADY_EXISTS)
        return -1;
    char pat[FILER_MAX_PATH];
    snprintf(pat, sizeof(pat), "%s\\*", src);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    int rc = 0;
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0)
                continue;
            char s[FILER_MAX_PATH], d[FILER_MAX_PATH];
            snprintf(s, sizeof(s), "%s\\%s", src, fd.cFileName);
            snprintf(d, sizeof(d), "%s\\%s", dst, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (copy_tree(s, d) != 0) rc = -1;
            } else if (!CopyFileA(s, d, FALSE)) {
                rc = -1;
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    return rc;
}

/* Runs `fn` over the selection, or over the cursor entry when nothing is
 * selected. Returns how many succeeded. */
typedef int (*FileOpFn)(const char *src, const char *arg);

static int for_each_target(FilerPane *p, FileOpFn fn, const char *arg, int *total)
{
    int done = 0, n = 0;
    for (size_t i = 0; i < p->count; i++) {
        if (!p->files[i].selected) continue;
        char full[FILER_MAX_PATH];
        path_join(full, sizeof(full), p->path, p->files[i].name);
        n++;
        if (fn(full, arg) == 0) done++;
    }
    if (n == 0 && p->cursor < p->count) {
        FileEntry *e = &p->files[p->cursor];
        if (strcmp(e->name, "..") != 0) {
            char full[FILER_MAX_PATH];
            path_join(full, sizeof(full), p->path, e->name);
            n = 1;
            if (fn(full, arg) == 0) done++;
        }
    }
    if (total) *total = n;
    return done;
}

static int op_delete(const char *src, const char *arg)
{
    (void)arg;
    DWORD a = GetFileAttributesA(src);
    if (a == INVALID_FILE_ATTRIBUTES) return -1;
    if (a & FILE_ATTRIBUTE_DIRECTORY) return remove_tree(src);
    SetFileAttributesA(src, FILE_ATTRIBUTE_NORMAL);
    return DeleteFileA(src) ? 0 : -1;
}

static int op_copy(const char *src, const char *dstdir)
{
    const char *base = strrchr(src, '\\');
    base = base ? base + 1 : src;
    char dst[FILER_MAX_PATH];
    path_join(dst, sizeof(dst), dstdir, base);

    DWORD a = GetFileAttributesA(src);
    if (a == INVALID_FILE_ATTRIBUTES) return -1;
    if (a & FILE_ATTRIBUTE_DIRECTORY) return copy_tree(src, dst);
    return CopyFileA(src, dst, FALSE) ? 0 : -1;
}

static int op_move(const char *src, const char *dstdir)
{
    const char *base = strrchr(src, '\\');
    base = base ? base + 1 : src;
    char dst[FILER_MAX_PATH];
    path_join(dst, sizeof(dst), dstdir, base);
    if (MoveFileA(src, dst)) return 0;
    /* Across volumes MoveFile fails; fall back to copy and delete. */
    if (op_copy(src, dstdir) == 0) return op_delete(src, NULL);
    return -1;
}

/* ---------------- menu commands ---------------- */

static void refresh_all(void)
{
    pane_read(&g_filer.pane[0]);
    if (g_filer.dual) pane_read(&g_filer.pane[1]);
}

static void cmd_drive(Editor *ed)
{
    char labels[26][8];
    const char *items[26];
    char letters[26];
    int n = 0;
    DWORD mask = GetLogicalDrives();
    for (int i = 0; i < 26 && n < 26; i++) {
        if (!(mask & (1u << i))) continue;
        char root[8];
        snprintf(root, sizeof(root), "%c:\\", 'A' + i);
        UINT t = GetDriveTypeA(root);
        /* VZ marks removable, fixed and virtual drives differently. */
        const char *fmt = (t == DRIVE_REMOVABLE || t == DRIVE_CDROM) ? "= %c ="
                        : (t == DRIVE_FIXED) ? "[ %c ]" : "( %c )";
        snprintf(labels[n], sizeof(labels[n]), fmt, 'A' + i);
        items[n] = labels[n];
        letters[n] = (char)('A' + i);
        n++;
    }
    if (n == 0) return;
    int sel = prompt_menu("Drive", items, n);
    if (sel < 0) return;
    snprintf(active_pane()->path, FILER_MAX_PATH, "%c:\\", letters[sel]);
    pane_read(active_pane());
    editor_set_status(ed, "");
}

static void cmd_mask(Editor *ed)
{
    static const char *const items[] = {
        "*.*        all files",
        "*.txt      text",
        "*.c *.h    C sources",
        "*.def      DEF files",
        "T Text     text files only",
        "B Binary   binary files only",
        "A Archive  archive attribute only",
        "H Hidden   show hidden files too",
    };
    int sel = prompt_menu("Mask", items, 8);
    if (sel < 0) return;
    FilerPane *p = active_pane();
    switch (sel) {
    case 0: snprintf(p->mask, sizeof(p->mask), "*.*"); g_filer.maskbits = 0; break;
    case 1: snprintf(p->mask, sizeof(p->mask), "*.txt"); break;
    case 2: snprintf(p->mask, sizeof(p->mask), "*.c *.h"); break;
    case 3: snprintf(p->mask, sizeof(p->mask), "*.def"); break;
    case 4: g_filer.maskbits ^= FMASK_TEXT; g_filer.maskbits &= ~FMASK_BINARY; break;
    case 5: g_filer.maskbits ^= FMASK_BINARY; g_filer.maskbits &= ~FMASK_TEXT; break;
    case 6: g_filer.maskbits ^= FMASK_ARCHIVE; break;
    case 7: g_filer.maskbits ^= FMASK_HIDDEN; break;
    default: break;
    }
    pane_read(p);
    editor_set_status(ed, "Mask: %s", p->mask);
}

static void cmd_path(Editor *ed)
{
    FilerPane *p = active_pane();
    char in[FILER_MAX_PATH];
    snprintf(in, sizeof(in), "%s", p->path);
    if (!prompt_line("Path / mask: ", in, sizeof(in), &hist_file)) return;
    if (!in[0]) return;

    /* A bare extension means a mask (".def" == "*.def"); anything with a
     * wildcard is a mask; otherwise it is a directory. */
    if (strchr(in, '*') || strchr(in, '?') ||
        (in[0] == '.' && !strchr(in, '\\') && !strchr(in, '/'))) {
        if (in[0] == '.' && !strchr(in, '*')) {
            char tmp[FILER_MAX_MASK];
            snprintf(tmp, sizeof(tmp), "*%s", in);
            snprintf(p->mask, sizeof(p->mask), "%s", tmp);
        } else {
            snprintf(p->mask, sizeof(p->mask), "%s", in);
        }
    } else {
        DWORD a = GetFileAttributesA(in);
        if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) {
            snprintf(p->path, sizeof(p->path), "%s", in);
        } else {
            editor_set_status(ed, "No such directory: %s", in);
            return;
        }
    }
    pane_read(p);
    editor_set_status(ed, "");
}

static void cmd_sort(Editor *ed)
{
    static const char *const items[] = {
        "Name", "Extension", "Newest first", "Oldest first",
        "Largest first", "Smallest first", "Directory order"
    };
    static const int bits[] = {
        FSORT_NAME, FSORT_EXT, FSORT_NEW, FSORT_OLD,
        FSORT_LARGE, FSORT_SMALL, FSORT_DIR
    };
    int sel = prompt_menu("Sort", items, 7);
    if (sel < 0) return;
    /* Manual 5.2: the sort options are mutually exclusive. */
    g_filer.sort = bits[sel];
    refresh_all();
    editor_set_status(ed, "Sorted by %s", items[sel]);
}

static void cmd_compare(Editor *ed)
{
    if (!g_filer.dual) {
        editor_set_status(ed, "Open a second window first (W)");
        return;
    }
    static const char *const items[] = {
        "Compare: exists only here, or newer here",
        "Compare: exists only here",
        "Compare: newer here",
        "Compare: same name in both",
    };
    int sel = prompt_menu("Compare", items, 4);
    if (sel < 0) return;

    FilerPane *src = active_pane();
    FilerPane *dst = &g_filer.pane[g_filer.active ^ 1];
    int marked = 0;
    for (size_t i = 0; i < src->count; i++) {
        FileEntry *e = &src->files[i];
        if (e->is_dir) continue;
        FileEntry *other = NULL;
        for (size_t k = 0; k < dst->count; k++) {
            if (!dst->files[k].is_dir && _stricmp(dst->files[k].name, e->name) == 0) {
                other = &dst->files[k];
                break;
            }
        }
        int hit = 0;
        switch (sel) {
        case 0: hit = (!other) || (e->mtime > other->mtime); break;
        case 1: hit = (other == NULL); break;
        case 2: hit = (other && e->mtime > other->mtime); break;
        case 3: hit = (other != NULL); break;
        default: break;
        }
        e->selected = hit;
        if (hit) marked++;
    }
    editor_set_status(ed, "%d file(s) selected", marked);
}

static void cmd_file_menu(Editor *ed)
{
    static const char *const items[] = {
        "Copy      to the other window",
        "Move      to the other window",
        "Delete    the selection",
        "Rename",
        "Attribute",
        "K make a directory",
        "New       empty file",
    };
    int sel = prompt_menu("File", items, 7);
    if (sel < 0) return;

    FilerPane *p = active_pane();
    FilerPane *other = &g_filer.pane[g_filer.active ^ 1];

    switch (sel) {
    case 0: case 1: {
        char dest[FILER_MAX_PATH];
        snprintf(dest, sizeof(dest), "%s", g_filer.dual ? other->path : p->path);
        if (!prompt_line(sel == 0 ? "Copy to: " : "Move to: ",
                         dest, sizeof(dest), &hist_file) || !dest[0]) return;
        int total = 0;
        int done = for_each_target(p, sel == 0 ? op_copy : op_move, dest, &total);
        refresh_all();
        editor_set_status(ed, "%d of %d file(s) %s", done, total,
                          sel == 0 ? "copied" : "moved");
        break;
    }
    case 2: {
        size_t n = pane_selected_count(p);
        if (n == 0) n = 1;
        char msg[128];
        snprintf(msg, sizeof(msg), "Delete %zu file(s). Are you sure? (Y/N) ", n);
        if (prompt_confirm(msg) != 1) { editor_set_status(ed, "Cancelled"); return; }
        int total = 0;
        int done = for_each_target(p, op_delete, NULL, &total);
        pane_read(p);
        editor_set_status(ed, "%d of %d deleted", done, total);
        break;
    }
    case 3: {
        if (p->cursor >= p->count) return;
        char name[260];
        snprintf(name, sizeof(name), "%s", p->files[p->cursor].name);
        if (!prompt_line("New name: ", name, sizeof(name), NULL) || !name[0]) return;
        char from[FILER_MAX_PATH], to[FILER_MAX_PATH];
        path_join(from, sizeof(from), p->path, p->files[p->cursor].name);
        path_join(to, sizeof(to), p->path, name);
        editor_set_status(ed, MoveFileA(from, to) ? "Renamed" : "Rename failed");
        pane_read(p);
        break;
    }
    case 4: {
        if (p->cursor >= p->count) return;
        char full[FILER_MAX_PATH];
        path_join(full, sizeof(full), p->path, p->files[p->cursor].name);
        DWORD a = GetFileAttributesA(full);
        if (a == INVALID_FILE_ATTRIBUTES) return;
        static const char *const at[] = {
            "Read only", "Hidden", "System", "Archive", "OK"
        };
        for (;;) {
            char labels[5][32];
            const char *items2[5];
            DWORD bits[4] = { FILE_ATTRIBUTE_READONLY, FILE_ATTRIBUTE_HIDDEN,
                              FILE_ATTRIBUTE_SYSTEM, FILE_ATTRIBUTE_ARCHIVE };
            for (int i = 0; i < 4; i++) {
                snprintf(labels[i], sizeof(labels[i]), "%c %s",
                         (a & bits[i]) ? '*' : ' ', at[i]);
                items2[i] = labels[i];
            }
            items2[4] = at[4];
            int s2 = prompt_menu("Attribute", items2, 5);
            if (s2 < 0) return;
            if (s2 == 4) break;
            a ^= bits[s2];
        }
        SetFileAttributesA(full, a ? a : FILE_ATTRIBUTE_NORMAL);
        pane_read(p);
        editor_set_status(ed, "Attributes changed");
        break;
    }
    case 5: {
        char name[260] = "";
        if (!prompt_line("Make directory: ", name, sizeof(name), NULL) || !name[0])
            return;
        char full[FILER_MAX_PATH];
        path_join(full, sizeof(full), p->path, name);
        CreateDirectoryA(full, NULL);
        pane_read(p);
        for (size_t i = 0; i < p->count; i++)
            if (_stricmp(p->files[i].name, name) == 0) { p->cursor = i; break; }
        editor_set_status(ed, "Directory: %s", name);
        break;
    }
    case 6: {
        char name[260] = "";
        if (!prompt_line("New file: ", name, sizeof(name), NULL) || !name[0]) return;
        char full[FILER_MAX_PATH];
        path_join(full, sizeof(full), p->path, name);
        if (GetFileAttributesA(full) == INVALID_FILE_ATTRIBUTES) {
            HANDLE h = CreateFileA(full, GENERIC_WRITE, 0, NULL, CREATE_NEW,
                                   FILE_ATTRIBUTE_NORMAL, NULL);
            if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        }
        pane_read(p);
        for (size_t i = 0; i < p->count; i++)
            if (_stricmp(p->files[i].name, name) == 0) { p->cursor = i; break; }
        editor_set_status(ed, "File: %s", name);
        break;
    }
    default: break;
    }
}

/* Builds a command line pre-filled with the selection, as VZ's Exec
 * menu does, then runs it through the shell. */
static void cmd_exec(Editor *ed, const char *prefix)
{
    FilerPane *p = active_pane();
    pool_capture(p);

    char cmd[2048];
    size_t o = (size_t)snprintf(cmd, sizeof(cmd), "%s ", prefix ? prefix : "");
    for (int i = 0; i < g_pool_count && o < sizeof(cmd) - FILER_MAX_PATH; i++) {
        const char *name = filer_pool_get(i, 1, NULL);
        o += (size_t)snprintf(cmd + o, sizeof(cmd) - o, "\"%s\" ", name);
    }
    if (!prompt_line("Command: ", cmd, sizeof(cmd), &hist_command)) return;
    if (!cmd[0]) return;

    screen_suspend();
    system(cmd);
    fputs("\n-- Press any key to return to the filer --", stdout);
    fflush(stdout);
    KeyInput k;
    input_next_key(&k);
    screen_resume();
    refresh_all();
    editor_set_status(ed, "");
}

static void cmd_exec_menu(Editor *ed)
{
    static const char *const items[] = {
        "Copy      (shell copy)",
        "Delete    (shell del)",
        "Test      (dir)",
        "eXecute   the file at the cursor",
        "Enter     a command line",
    };
    int sel = prompt_menu("Exec", items, 5);
    if (sel < 0) return;
    switch (sel) {
    case 0: cmd_exec(ed, "copy"); break;
    case 1: cmd_exec(ed, "del"); break;
    case 2: cmd_exec(ed, "dir"); break;
    case 3: {
        FilerPane *p = active_pane();
        if (p->cursor >= p->count) return;
        char full[FILER_MAX_PATH];
        path_join(full, sizeof(full), p->path, p->files[p->cursor].name);
        char cmd[FILER_MAX_PATH + 8];
        snprintf(cmd, sizeof(cmd), "\"%s\"", full);
        char edit[sizeof(cmd)];
        snprintf(edit, sizeof(edit), "%s", cmd);
        if (!prompt_line("Command: ", edit, sizeof(edit), &hist_command)) return;
        screen_suspend();
        system(edit);
        fputs("\n-- Press any key --", stdout);
        fflush(stdout);
        KeyInput k;
        input_next_key(&k);
        screen_resume();
        refresh_all();
        break;
    }
    case 4: cmd_exec(ed, ""); break;
    default: break;
    }
}

/* ---------------- entering files / directories ---------------- */

/* Opens the selection (or the cursor entry) into the editor. Returns the
 * number of files opened. */
static int open_selection(Editor *ed, FilerPane *p)
{
    pool_capture(p);
    int opened = 0;
    for (int i = 0; i < g_pool_count; i++) {
        const char *path = filer_pool_get(i, 1, NULL);
        DWORD a = GetFileAttributesA(path);
        if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) continue;

        int slot = editor_alloc_text(ed);
        if (slot < 0) {
            editor_set_status(ed, "All %d text slots are in use", MAX_TEXTS);
            break;
        }
        int prev = ed->active;
        ed->active = slot;
        if (editor_load_file(ed, path) == 0) {
            ed->other = prev;
            opened++;
        } else {
            editor_close_active(ed);
            ed->active = prev;
        }
    }
    return opened;
}

/* ---------------- main loop ---------------- */

static void filer_init_once(const char *start)
{
    if (!g_filer.inited) {
        for (int i = 0; i < 2; i++) {
            snprintf(g_filer.pane[i].mask, FILER_MAX_MASK, "*.*");
            GetCurrentDirectoryA(FILER_MAX_PATH, g_filer.pane[i].path);
        }
        GetCurrentDirectoryA(FILER_MAX_PATH, g_filer.retdir);
        g_filer.sort = FSORT_NAME;
        g_filer.inited = 1;
    }
    if (start && *start) {
        DWORD a = GetFileAttributesA(start);
        if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY))
            snprintf(active_pane()->path, FILER_MAX_PATH, "%s", start);
    }
}

int filer_run(Editor *ed, const char *start_path)
{
    filer_init_once(start_path);
    refresh_all();

    int opened = 0;
    char saved_status[sizeof(ed->status_msg)];
    snprintf(saved_status, sizeof(saved_status), "%s", ed->status_msg);
    editor_set_status(ed, "");

    for (;;) {
        filer_draw(ed);

        KeyInput k;
        if (!input_next_key(&k)) continue;
        FilerPane *p = active_pane();

        /* --- movement and selection --- */
        if (k.vk == VK_ESCAPE) break;

        if (k.vk == VK_UP) {
            if (k.shift && p->cursor < p->count) {
                if (p->cursor > 0) p->cursor--;
                if (p->cursor < p->count) p->files[p->cursor].selected ^= 1;
            } else if (p->cursor > 0) p->cursor--;
            continue;
        }
        if (k.vk == VK_DOWN) {
            if (k.shift && p->cursor < p->count) {
                p->files[p->cursor].selected ^= 1;
                if (p->cursor + 1 < p->count) p->cursor++;
            } else if (p->cursor + 1 < p->count) p->cursor++;
            continue;
        }
        if (k.vk == VK_LEFT || k.vk == VK_RIGHT) {
            if (g_filer.dual) g_filer.active ^= 1;
            continue;
        }
        if (k.vk == VK_TAB) {
            if (g_filer.dual) g_filer.active ^= 1;
            continue;
        }
        if (k.vk == VK_PRIOR) {
            int rows = 10;
            int cols2, rows2;
            screen_get_size(&cols2, &rows2);
            rows = rows2 - 4;
            if (rows < 1) rows = 1;
            p->cursor = ((size_t)rows >= p->cursor) ? 0 : p->cursor - (size_t)rows;
            continue;
        }
        if (k.vk == VK_NEXT) {
            int cols2, rows2;
            screen_get_size(&cols2, &rows2);
            int rows = rows2 - 4;
            if (rows < 1) rows = 1;
            p->cursor += (size_t)rows;
            if (p->cursor >= p->count) p->cursor = p->count ? p->count - 1 : 0;
            continue;
        }
        if (k.vk == VK_HOME) { p->cursor = 0; continue; }
        if (k.vk == VK_END)  { p->cursor = p->count ? p->count - 1 : 0; continue; }
        if (k.vk == VK_INSERT) {
            for (size_t i = 0; i < p->count; i++)
                if (!p->files[i].is_dir) p->files[i].selected ^= 1;
            continue;
        }
        if (k.vk == VK_DELETE) {
            for (size_t i = 0; i < p->count; i++) p->files[i].selected = 0;
            continue;
        }
        if (k.ch == ' ') {
            if (p->cursor < p->count && !p->files[p->cursor].is_dir) {
                p->files[p->cursor].selected ^= 1;
                if (p->cursor + 1 < p->count) p->cursor++;
            }
            continue;
        }
        if (k.vk == VK_BACK) {
            if (path_up(p->path)) pane_read(p);
            continue;
        }
        if (k.ch == '\\' || k.ch == '/') {
            /* Root of the current drive. */
            if (p->path[1] == ':') {
                char root[8];
                snprintf(root, sizeof(root), "%c:\\", p->path[0]);
                snprintf(p->path, FILER_MAX_PATH, "%s", root);
                pane_read(p);
            }
            continue;
        }

        if (k.vk == VK_RETURN) {
            if (p->cursor < p->count && p->files[p->cursor].is_dir &&
                pane_selected_count(p) == 0) {
                FileEntry *e = &p->files[p->cursor];
                if (strcmp(e->name, "..") == 0) {
                    path_up(p->path);
                } else {
                    char sub[FILER_MAX_PATH];
                    path_join(sub, sizeof(sub), p->path, e->name);
                    snprintf(p->path, FILER_MAX_PATH, "%s", sub);
                }
                pane_read(p);
                continue;
            }
            opened = open_selection(ed, p);
            if (opened > 0) break;
            editor_set_status(ed, "Nothing to open");
            continue;
        }

        /* --- menu commands, by first letter --- */
        int c = k.ch;
        if (c >= 'a' && c <= 'z') c = c - 'a' + 'A';
        switch (c) {
        case 'F': cmd_file_menu(ed); break;
        case 'D': case 'L': case ':': cmd_drive(ed); break;
        case 'M': cmd_mask(ed); break;
        case 'P': cmd_path(ed); break;
        case 'S': cmd_sort(ed); break;
        case 'V':
            g_filer.shortview = !g_filer.shortview;
            break;
        case 'W':
            g_filer.dual = !g_filer.dual;
            if (g_filer.dual) {
                snprintf(g_filer.pane[1].path, FILER_MAX_PATH, "%s",
                         g_filer.pane[0].path);
                pane_read(&g_filer.pane[1]);
            } else {
                g_filer.active = 0;
            }
            break;
        case 'A':
            for (size_t i = 0; i < p->count; i++)
                if (!p->files[i].is_dir) p->files[i].selected ^= 1;
            break;
        case 'T': {
            /* TrCD: make the displayed directory current, toggling back
             * on a second press. */
            char cur[FILER_MAX_PATH];
            GetCurrentDirectoryA(sizeof(cur), cur);
            if (_stricmp(cur, p->path) == 0) {
                SetCurrentDirectoryA(g_filer.retdir);
            } else {
                snprintf(g_filer.retdir, sizeof(g_filer.retdir), "%s", cur);
                SetCurrentDirectoryA(p->path);
            }
            editor_set_status(ed, "Current directory changed");
            break;
        }
        case 'R': {
            /* RetCD: go to the current directory and back. */
            char cur[FILER_MAX_PATH];
            GetCurrentDirectoryA(sizeof(cur), cur);
            if (_stricmp(cur, p->path) == 0) {
                snprintf(p->path, FILER_MAX_PATH, "%s", g_filer.retdir);
            } else {
                snprintf(g_filer.retdir, sizeof(g_filer.retdir), "%s", p->path);
                snprintf(p->path, FILER_MAX_PATH, "%s", cur);
            }
            pane_read(p);
            break;
        }
        case 'C': cmd_compare(ed); break;
        case 'E': cmd_exec_menu(ed); break;
        case 'K': {
            char name[260] = "";
            if (prompt_line("Make directory: ", name, sizeof(name), NULL) && name[0]) {
                char full[FILER_MAX_PATH];
                path_join(full, sizeof(full), p->path, name);
                CreateDirectoryA(full, NULL);
                pane_read(p);
            }
            break;
        }
        case 'N': {
            char name[260] = "";
            if (prompt_line("New file: ", name, sizeof(name), NULL) && name[0]) {
                char full[FILER_MAX_PATH];
                path_join(full, sizeof(full), p->path, name);
                if (GetFileAttributesA(full) == INVALID_FILE_ATTRIBUTES) {
                    HANDLE h = CreateFileA(full, GENERIC_WRITE, 0, NULL, CREATE_NEW,
                                           FILE_ATTRIBUTE_NORMAL, NULL);
                    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
                }
                pane_read(p);
                for (size_t i = 0; i < p->count; i++)
                    if (_stricmp(p->files[i].name, name) == 0) { p->cursor = i; break; }
            }
            break;
        }
        case 'X': cmd_exec(ed, ""); break;
        case 'H': cmd_exec(ed, ""); break;
        case '*':
            snprintf(p->mask, sizeof(p->mask), "*.*");
            g_filer.maskbits = 0;
            pane_read(p);
            break;
        default:
            if (c >= '0' && c <= '9') {
                /* A digit switches drive directly, as VZ's Drive menu does. */
                int idx = c - '0';
                char root[8];
                snprintf(root, sizeof(root), "%c:\\", 'A' + idx);
                if (GetDriveTypeA(root) > DRIVE_NO_ROOT_DIR) {
                    snprintf(p->path, FILER_MAX_PATH, "%s", root);
                    pane_read(p);
                }
            }
            break;
        }
    }

    /* Remember the selection for the macro functions before leaving. */
    pool_capture(active_pane());

    if (opened == 0) editor_set_status(ed, "%s", saved_status);
    else editor_set_status(ed, "%d file(s) opened", opened);
    return opened > 0;
}
