/*
 * command.c - commands that prompt the user: the file menu, search and
 * replace, the DOS command line, window operations. See command.h.
 *
 * The command set and its wording follow Manual/CHAP02.md 2.5-2.8 and
 * the command table in Manual/CHAP_A.md.
 */
#include "command.h"
#include "prompt.h"
#include "screen.h"
#include "input.h"
#include "macro.h"
#include "encoding.h"
#include "fileinfo.h"
#include "filer.h"

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- helpers ---------------- */

/* The file was read once; if something else has written it since,
 * overwriting would throw that away without anyone noticing. */
static int ok_to_overwrite(Editor *ed, const char *path)
{
    TextBuffer *t = editor_active(ed);
    if (!t->has_filename || strcmp(t->filename, path) != 0) return 1;
    if (!fileinfo_changed(t)) return 1;

    char msg[PATH_MAX_LEN + 96];
    snprintf(msg, sizeof(msg),
             "%s changed on disk since it was read. Overwrite? (Y/N) ", path);
    return prompt_confirm(msg) == 1;
}

/* Saves the active text, checking first. Returns 0 on success. */
static int save_checked(Editor *ed, const char *path)
{
    if (!ok_to_overwrite(ed, path)) return -3;
    return editor_save_file(ed, path);
}

/* Claims the advisory lock for a file about to be opened in the active
 * slot. Returns 1 to go ahead, 0 to cancel; *readonly is raised when the
 * user chooses to look without editing. */
static int claim_lock(Editor *ed, const char *path, int *readonly)
{
    char owner[192];
    int r = filelock_acquire(editor_active(ed), path, owner, sizeof(owner));
    if (r != 0) return 1;   /* claimed, or the directory takes no lock */

    char msg[PATH_MAX_LEN + 256];
    snprintf(msg, sizeof(msg),
             "%s looks open elsewhere (%s). Open read only? (Y/N/ESC) ",
             path, owner[0] ? owner : "no details");
    int a = prompt_confirm(msg);
    if (a < 0) return 0;
    if (a == 1) {
        *readonly = 1;
    } else {
        /* Editing anyway: take the lock over, so one left behind by an
         * editor that crashed does not sit there for ever. */
        filelock_take_over(editor_active(ed), path);
    }
    return 1;
}

/* Re-checks every open file against the disk. Called after anything
 * that may have run a build or a checkout under us. */
void command_check_external_changes(Editor *ed)
{
    int keep = ed->active;
    for (int i = 0; i < MAX_TEXTS; i++) {
        TextBuffer *t = &ed->texts[i];
        if (!t->in_use || !t->has_filename || !fileinfo_changed(t)) continue;

        if (t->modified) {
            /* Both versions matter; the user decides, so only say so -
             * and re-stamp, to say it once per change and not per key. */
            editor_set_status(ed, "%s changed on disk and has unsaved edits here",
                              t->filename);
            fileinfo_stamp(t);
            continue;
        }
        char msg[PATH_MAX_LEN + 64];
        snprintf(msg, sizeof(msg), "%s changed on disk. Re-read it? (Y/N) ",
                 t->filename);
        if (prompt_confirm(msg) == 1) {
            char path[PATH_MAX_LEN];
            snprintf(path, sizeof(path), "%s", t->filename);
            ed->active = i;
            if (editor_load_file(ed, path) != 0)
                editor_set_status(ed, "Cannot re-read %s", path);
            else
                editor_set_status(ed, "Re-read: %s", path);
        } else {
            fileinfo_stamp(t);   /* the user knows; stop asking */
        }
    }
    ed->active = keep;
}

/* Offers to save the active text if it has unsaved changes. Returns 0
 * when the user cancelled the whole operation. */
static int confirm_save_active(Editor *ed, const char *verb)
{
    TextBuffer *t = editor_active(ed);
    if (!t->modified || t->readonly) return 1;

    char msg[PATH_MAX_LEN + 64];
    snprintf(msg, sizeof(msg), "Save \"%s\" before %s? (Y/N/ESC) ",
             t->has_filename ? t->filename : "(no name)", verb);
    int r = prompt_confirm(msg);
    if (r < 0) return 0;
    if (r == 1) {
        char path[PATH_MAX_LEN];
        snprintf(path, sizeof(path), "%s", t->filename);
        if (!t->has_filename) {
            if (!prompt_line("Save as: ", path, sizeof(path), &hist_file) || !path[0])
                return 0;
        }
        if (save_checked(ed, path) != 0) {
            editor_set_status(ed, "Save failed: %s", path);
            return 0;
        }
    }
    return 1;
}

int command_save_all_modified(Editor *ed, const char *verb)
{
    int any = 0;
    for (int i = 0; i < MAX_TEXTS; i++)
        if (ed->texts[i].in_use && ed->texts[i].modified) any = 1;
    if (!any) return 1;

    char msg[128];
    snprintf(msg, sizeof(msg), "Save modified texts before %s? (Y/N/ESC) ", verb);
    int r = prompt_confirm(msg);
    if (r < 0) return 0;
    if (r == 0) return 1;

    int save_to = ed->active;
    for (int i = 0; i < MAX_TEXTS; i++) {
        if (!ed->texts[i].in_use || !ed->texts[i].modified) continue;
        ed->active = i;
        TextBuffer *t = &ed->texts[i];
        char path[PATH_MAX_LEN];
        snprintf(path, sizeof(path), "%s", t->filename);
        if (!t->has_filename) {
            char pr[64];
            snprintf(pr, sizeof(pr), "Save as: ");
            if (!prompt_line(pr, path, sizeof(path), &hist_file) || !path[0]) continue;
        }
        if (save_checked(ed, path) != 0)
            editor_set_status(ed, "Save failed: %s", path);
    }
    ed->active = save_to;
    return 1;
}

/* Opens `path` in a fresh text slot. */
int command_open_file(Editor *ed, const char *path, int readonly)
{
    int slot = editor_alloc_text(ed);
    if (slot < 0) {
        editor_set_status(ed, "All %d text slots are in use", MAX_TEXTS);
        return 0;
    }
    int prev = ed->active;
    ed->active = slot;
    if (!claim_lock(ed, path, &readonly)) {
        editor_close_active(ed);
        ed->active = prev;
        editor_set_status(ed, "Open cancelled");
        return 0;
    }
    if (editor_load_file(ed, path) == 0) {
        editor_active(ed)->readonly = readonly;
        ed->other = prev;
        editor_set_status(ed, "Opened: %s (%s)%s", path,
                          encoding_name(editor_active(ed)->encoding),
                          readonly ? " read only" : "");
    } else {
        TextBuffer *t = editor_active(ed);
        snprintf(t->filename, sizeof(t->filename), "%s", path);
        t->has_filename = 1;
        t->readonly = readonly;
        ed->other = prev;
        editor_set_status(ed, "New file: %s", path);
    }
    return 1;
}

static void open_in_new_slot(Editor *ed, const char *path, int readonly)
{
    command_open_file(ed, path, readonly);
}

/* ---------------- file menu commands ---------------- */

static void do_save(Editor *ed)
{
    TextBuffer *t = editor_active(ed);
    char path[PATH_MAX_LEN];
    snprintf(path, sizeof(path), "%s", t->has_filename ? t->filename : "");

    /* In block mode Save writes just the block (Manual 2.5). */
    size_t l0, l1, c0, c1;
    int block = editor_block_range(ed, &l0, &l1, &c0, &c1);

    if (!prompt_line(block ? "Save block to: " : "Save to: ",
                     path, sizeof(path), &hist_file) || !path[0]) {
        editor_set_status(ed, "Save cancelled");
        return;
    }
    int rc = block ? editor_save_block(ed, path, 0) : save_checked(ed, path);
    if (rc == -3) editor_set_status(ed, "Save cancelled: %s", path);
    else editor_set_status(ed, rc == 0 ? "Saved: %s" : "Save failed: %s", path);
}

/* True when the Open window's input should hand over to the filer:
 * nothing typed, a wildcard, or an existing directory (Manual 5.1). */
static int wants_filer(const char *path)
{
    if (!path[0]) return 1;
    if (strchr(path, '*') || strchr(path, '?')) return 1;
    DWORD a = GetFileAttributesA(path);
    return (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY));
}

static void do_open(Editor *ed, int readonly)
{
    char path[PATH_MAX_LEN] = "";
    if (!prompt_line(readonly ? "Read only open: " : "Open file: ",
                     path, sizeof(path), &hist_file)) {
        editor_set_status(ed, "Open cancelled");
        return;
    }
    if (wants_filer(path)) {
        filer_run(ed, path);
        if (readonly) editor_active(ed)->readonly = 1;
        command_check_external_changes(ed);
        return;
    }
    open_in_new_slot(ed, path, readonly);
}

static void do_new(Editor *ed)
{
    char path[PATH_MAX_LEN] = "";
    if (!prompt_line("New file name: ", path, sizeof(path), &hist_file) || !path[0]) {
        editor_set_status(ed, "New cancelled");
        return;
    }
    int slot = editor_alloc_text(ed);
    if (slot < 0) { editor_set_status(ed, "All text slots are in use"); return; }
    int prev = ed->active;
    ed->active = slot;
    TextBuffer *t = editor_active(ed);
    snprintf(t->filename, sizeof(t->filename), "%s", path);
    t->has_filename = 1;
    ed->other = prev;
    editor_set_status(ed, "New file: %s", path);
}

static void do_close(Editor *ed)
{
    if (!confirm_save_active(ed, "closing")) {
        editor_set_status(ed, "Close cancelled");
        return;
    }
    editor_close_active(ed);
    editor_set_status(ed, "Closed");
}

static void do_close_all(Editor *ed)
{
    if (!command_save_all_modified(ed, "closing all")) {
        editor_set_status(ed, "Cancelled");
        return;
    }
    for (int i = 0; i < MAX_TEXTS; i++) {
        if (!ed->texts[i].in_use) continue;
        ed->active = i;
        ed->texts[i].modified = 0;
        editor_close_active(ed);
    }
    ed->split = SPLIT_NONE;
    editor_set_status(ed, "All texts closed");
}

static void do_load(Editor *ed)
{
    if (!confirm_save_active(ed, "loading another file")) return;
    char path[PATH_MAX_LEN] = "";
    if (!prompt_line("Close and open: ", path, sizeof(path), &hist_file) || !path[0])
        return;
    editor_close_active(ed);
    open_in_new_slot(ed, path, 0);
}

static void do_append(Editor *ed)
{
    char path[PATH_MAX_LEN] = "";
    if (!prompt_line("Append to file: ", path, sizeof(path), &hist_file) || !path[0])
        return;
    size_t l0, l1, c0, c1;
    int block = editor_block_range(ed, &l0, &l1, &c0, &c1);
    int rc = block ? editor_save_block(ed, path, 1) : editor_append_file(ed, path);
    editor_set_status(ed, rc == 0 ? "Appended to %s" : "Append failed: %s", path);
}

static void do_insert(Editor *ed)
{
    char path[PATH_MAX_LEN] = "";
    editor_set_status(ed, "Read a file in at the cursor");
    if (!prompt_line("Insert file: ", path, sizeof(path), &hist_file) || !path[0])
        return;
    int rc = editor_insert_file(ed, path);
    if (rc == -2) editor_set_status(ed, "Read only");
    else editor_set_status(ed, rc == 0 ? "Inserted: %s" : "Cannot read: %s", path);
}

static void do_rename(Editor *ed)
{
    TextBuffer *t = editor_active(ed);
    char path[PATH_MAX_LEN];
    snprintf(path, sizeof(path), "%s", t->filename);
    if (!prompt_line("File name: ", path, sizeof(path), &hist_file) || !path[0])
        return;
    snprintf(t->filename, sizeof(t->filename), "%s", path);
    t->has_filename = 1;
    t->modified = 1; /* renaming counts as a change, as in VZ */
    /* The lock and the disk stamp belonged to the old name; the new one
     * has neither until it is written. */
    filelock_release(t);
    fileinfo_clear_stamp(t);
    editor_set_status(ed, "Renamed to %s", path);
}

/* ESC U: throw the edits away and re-read the file. */
static void do_revert(Editor *ed)
{
    TextBuffer *t = editor_active(ed);
    if (!t->has_filename) { editor_set_status(ed, "No file name"); return; }
    if (t->modified) {
        int r = prompt_confirm("Abandon changes and re-read? (Y/N) ");
        if (r != 1) { editor_set_status(ed, "Cancelled"); return; }
    }
    char path[PATH_MAX_LEN];
    snprintf(path, sizeof(path), "%s", t->filename);
    if (editor_load_file(ed, path) == 0) editor_set_status(ed, "Re-read: %s", path);
    else editor_set_status(ed, "Cannot read: %s", path);
}

/* ESC D: open the same file again, read-only, in a split window. */
static void do_duplicate(Editor *ed)
{
    TextBuffer *t = editor_active(ed);
    if (!t->has_filename) { editor_set_status(ed, "No file name"); return; }
    char path[PATH_MAX_LEN];
    snprintf(path, sizeof(path), "%s", t->filename);
    int prev = ed->active;
    open_in_new_slot(ed, path, 1);
    if (ed->active != prev) {
        ed->other = prev;
        ed->split = SPLIT_H;
        ed->split_pos = 0;
        editor_set_status(ed, "Duplicated (view mode)");
    }
}

static void do_quit(Editor *ed)
{
    if (!command_save_all_modified(ed, "quitting")) {
        editor_set_status(ed, "Quit cancelled");
        return;
    }
    ed->quit = 1;
}

/* ESC E: run a command through the shell. */
static void do_dos_command(Editor *ed)
{
    char cmd[512] = "";
    if (!prompt_line("Command: ", cmd, sizeof(cmd), &hist_command)) {
        editor_set_status(ed, "Cancelled");
        return;
    }

    screen_suspend();
    if (cmd[0] == 0) {
        /* Bare Return runs the shell itself, as VZ's command line does;
         * "exit" comes back here. */
        const char *sh = getenv("COMSPEC");
        system(sh && *sh ? sh : "cmd.exe");
    } else {
        system(cmd);
    }
    fputs("\n-- Press any key to return to the editor --", stdout);
    fflush(stdout);
    KeyInput k;
    input_next_key(&k);
    screen_resume();
    editor_set_status(ed, "Returned from the command line");
    /* The command may well have been a build or a checkout. */
    command_check_external_changes(ed);
}

/* ---------------- search & replace ---------------- */

static void do_search_set(Editor *ed)
{
    char s[SEARCH_MAX];
    snprintf(s, sizeof(s), "%s", ed->search);
    if (!prompt_line(ed->search_regex ? "Search (regex): " : "Search: ",
                     s, sizeof(s), &hist_search)) {
        editor_set_status(ed, "");
        return;
    }
    editor_set_search(ed, s);
    editor_set_status(ed, "Search: %s", ed->search);
}

static void do_title_set(Editor *ed)
{
    char s[SEARCH_MAX];
    snprintf(s, sizeof(s), "%s", ed->title);
    if (!prompt_line("Title search: ", s, sizeof(s), &hist_search)) return;
    size_t n = strlen(s);
    if (n >= sizeof(ed->title)) n = sizeof(ed->title) - 1;
    memcpy(ed->title, s, n);
    ed->title[n] = 0;
    ed->title_len = (int)n;
    ed->paging = PAGING_TITLE;
    editor_set_status(ed, "Title: %s", ed->title);
}

static int replace_confirm_cb(Editor *ed, void *ctx)
{
    (void)ctx;
    screen_render(ed);
    return prompt_confirm("Replace this one? (Y/N/ESC) ");
}

static void do_replace(Editor *ed, int reuse)
{
    TextBuffer *t = editor_active(ed);
    size_t l0, l1, c0, c1;
    int have_block = editor_block_range(ed, &l0, &l1, &c0, &c1);

    if (!reuse) {
        char s[SEARCH_MAX];
        snprintf(s, sizeof(s), "%s", ed->search);
        if (!prompt_line(ed->search_regex ? "Search (regex): " : "Search: ",
                         s, sizeof(s), &hist_search) || !s[0]) {
            editor_set_status(ed, "Cancelled");
            return;
        }
        editor_set_search(ed, s);

        char r[SEARCH_MAX];
        snprintf(r, sizeof(r), "%s", ed->replace);
        if (!prompt_line("Replace with: ", r, sizeof(r), &hist_replace)) {
            editor_set_status(ed, "Cancelled");
            return;
        }
        size_t n = strlen(r);
        if (n >= sizeof(ed->replace)) n = sizeof(ed->replace) - 1;
        memcpy(ed->replace, r, n);
        ed->replace[n] = 0;
        ed->replace_len = (int)n;
        ed->has_replace = 1;
    } else if (!ed->has_replace) {
        editor_set_status(ed, "No previous replacement");
        return;
    }

    /* With a block active VZ replaces inside it and does not ask for a
     * range (Manual 2.8). */
    int scope = 2;
    if (!have_block) {
        static const char *const items[] = {
            "All text", "From the cursor on"
        };
        int sel = prompt_menu("Replace range", items, 2);
        if (sel < 0) { editor_set_status(ed, "Cancelled"); return; }
        scope = (sel == 0) ? 0 : 1;
    }

    int r = prompt_confirm("Replace all at once? (Y/N/ESC) ");
    if (r < 0) { editor_set_status(ed, "Cancelled"); return; }

    (void)t;
    editor_replace(ed, scope, r == 1 ? NULL : replace_confirm_cb, NULL);
}

/* ---------------- misc interactive commands ---------------- */

static void do_goto_line(Editor *ed)
{
    char s[32] = "";
    if (!prompt_line("Line number: ", s, sizeof(s), NULL) || !s[0]) return;
    long n = strtol(s, NULL, 10);
    if (n < 1) n = 1;
    editor_goto_line(ed, (size_t)(n - 1));
}

static void do_set_encoding(Editor *ed)
{
    static const char *const items[] = {
        "UTF-8", "UTF-8 with BOM", "Shift-JIS (CP932)", "EUC-JP",
        "ISO-2022-JP", "UTF-16LE", "UTF-16BE"
    };
    static const Encoding encs[] = {
        ENC_UTF8, ENC_UTF8_BOM, ENC_SJIS, ENC_EUCJP, ENC_JIS,
        ENC_UTF16LE, ENC_UTF16BE
    };
    int n = (int)(sizeof(encs) / sizeof(encs[0]));
    int sel = prompt_menu("Encoding", items, n);
    if (sel < 0) return;

    TextBuffer *t = editor_active(ed);

    /* Detection cannot always be right - Shift-JIS and EUC-JP overlap -
     * so the same menu can re-read the file, which is the way out when
     * the guess was wrong. */
    int reread = prompt_confirm("Re-read the file with it? "
                                "(Y=re-read / N=use when saving) ");
    if (reread < 0) { editor_set_status(ed, "Cancelled"); return; }

    if (reread == 1) {
        if (!t->has_filename) {
            editor_set_status(ed, "No file to re-read");
            return;
        }
        if (t->modified &&
            prompt_confirm("Abandon changes and re-read? (Y/N) ") != 1) {
            editor_set_status(ed, "Cancelled");
            return;
        }
        char path[PATH_MAX_LEN];
        snprintf(path, sizeof(path), "%s", t->filename);
        if (editor_load_file_as(ed, path, encs[sel]) == 0)
            editor_set_status(ed, "Re-read as %s", encoding_name(encs[sel]));
        else
            editor_set_status(ed, "Cannot read: %s", path);
        return;
    }

    t->encoding = encs[sel];
    t->modified = 1;
    editor_set_status(ed, "Saving as %s", encoding_name(t->encoding));
}

/* ESC H: the files edited recently, newest first. Picking one opens it
 * where it was left. */
static void do_file_history(Editor *ed)
{
    int n = history_count();
    if (n <= 0) { editor_set_status(ed, "No file history yet"); return; }
    if (n > 16) n = 16;   /* what fits in a menu */

    char labels[16][PATH_MAX_LEN];
    const char *items[16];
    for (int i = 0; i < n; i++) {
        const char *p = history_path_at(i);
        size_t line = 0;
        history_lookup(p, &line, NULL, NULL);
        snprintf(labels[i], sizeof(labels[i]), "%s:%zu", p, line + 1);
        items[i] = labels[i];
    }
    int sel = prompt_menu("Recent files", items, n);
    if (sel < 0) return;

    char path[PATH_MAX_LEN];
    snprintf(path, sizeof(path), "%s", history_path_at(sel));
    command_open_file(ed, path, 0);
}

/* Ctrl+K H: tab stops for this file. VZ has one "ht" option; a modern
 * tree mixes a Makefile that needs 8 with sources that want 4, so the
 * width belongs to the text and not to the editor. */
static void do_set_tab(Editor *ed)
{
    TextBuffer *t = editor_active(ed);
    char s[16];
    snprintf(s, sizeof(s), "%d", t->tab_width);
    if (!prompt_line("Tab width for this file: ", s, sizeof(s), NULL) || !s[0])
        return;
    long n = strtol(s, NULL, 10);
    if (n < 1 || n > 64) {
        editor_set_status(ed, "Tab width must be between 1 and 64");
        return;
    }
    t->tab_width = (int)n;
    text_apply_tab_width(t);
    editor_set_status(ed, "Tab width %d for %s", t->tab_width,
                      t->has_filename ? t->filename : "this text");
}

/* Shift+F4: move the split divider with the arrow keys. */
static void do_split_pos(Editor *ed)
{
    if (ed->split == SPLIT_NONE) {
        editor_set_status(ed, "The window is not split");
        return;
    }
    editor_set_status(ed, "Move the divider with the arrow keys, then Return");
    for (;;) {
        screen_render(ed);
        KeyInput k;
        if (!input_next_key(&k)) continue;
        if (k.vk == VK_RETURN || k.vk == VK_ESCAPE) break;
        if (ed->split == SPLIT_H) {
            if (k.vk == VK_UP) editor_adjust_split(ed, -1);
            else if (k.vk == VK_DOWN) editor_adjust_split(ed, 1);
        } else {
            if (k.vk == VK_LEFT) editor_adjust_split(ed, -1);
            else if (k.vk == VK_RIGHT) editor_adjust_split(ed, 1);
        }
    }
    editor_set_status(ed, "");
}

/* F3 with more than two texts open: pick one from a list. */
static void do_text_switch(Editor *ed, int arg)
{
    if (arg > 0) { editor_switch_text(ed, arg - 1); return; }
    if (editor_text_count(ed) <= 2) { editor_switch_text(ed, -1); return; }

    char labels[MAX_TEXTS][PATH_MAX_LEN + 8];
    const char *items[MAX_TEXTS];
    int idx[MAX_TEXTS];
    int n = 0;
    for (int i = 0; i < MAX_TEXTS; i++) {
        if (!ed->texts[i].in_use) continue;
        snprintf(labels[n], sizeof(labels[n]), "%d %s%s", i + 1,
                 ed->texts[i].modified ? "*" : " ",
                 ed->texts[i].has_filename ? ed->texts[i].filename : "(no name)");
        items[n] = labels[n];
        idx[n] = i;
        n++;
    }
    int sel = prompt_menu("Edit text", items, n);
    if (sel >= 0) editor_switch_text(ed, idx[sel]);
}

/* ---------------- file menu ---------------- */

void command_file_menu(Editor *ed)
{
    static const char *const items[] = {
        "Filer     browse and open files",
        "Open      a file in a new window",
        "History   a recently edited file",
        "Read only open",
        "New       file",
        "Close     this file",
        "Load      close, then open",
        "Save      this file",
        "Append    to an existing file",
        "Insert    a file at the cursor",
        "Pathname  rename this file",
        "Duplicate in a split window",
        "Undo      re-read from disk",
        "Exec      a shell command",
        "eXit      close all files",
        "Quit      the editor",
    };
    static const Command cmds[] = {
        CMD_FILER,
        CMD_FILE_OPEN, CMD_FILE_HISTORY, CMD_FILE_READ, CMD_FILE_NEW, CMD_FILE_CLOSE,
        CMD_FILE_LOAD, CMD_FILE_SAVE, CMD_FILE_APPEND, CMD_FILE_INSERT,
        CMD_FILE_RENAME, CMD_FILE_DUP, CMD_FILE_REVERT, CMD_FILE_EXEC,
        CMD_FILE_CLOSEALL, CMD_FILE_QUIT,
    };
    int n = (int)(sizeof(cmds) / sizeof(cmds[0]));
    int sel = prompt_menu("File menu", items, n);
    if (sel >= 0) command_exec(ed, cmds[sel], 0);
}

/* ---------------- dispatch ---------------- */

void command_exec(Editor *ed, Command cmd, int arg)
{
    /* Remember what to repeat for Ctrl+[ (Manual appendix #01). */
    if (cmd != CMD_REPEAT && cmd != CMD_NONE) {
        ed->last_cmd = (int)cmd;
        ed->last_cmd_arg = arg;
    }

    switch (cmd) {
    case CMD_FILE_SAVE:     do_save(ed); return;
    case CMD_FILE_OPEN:     do_open(ed, 0); return;
    case CMD_FILE_READ:     do_open(ed, 1); return;
    case CMD_FILE_NEW:      do_new(ed); return;
    case CMD_FILE_CLOSE:    do_close(ed); return;
    case CMD_FILE_CLOSEALL: do_close_all(ed); return;
    case CMD_FILE_LOAD:     do_load(ed); return;
    case CMD_FILE_APPEND:   do_append(ed); return;
    case CMD_FILE_INSERT:   do_insert(ed); return;
    case CMD_FILE_RENAME:   do_rename(ed); return;
    case CMD_FILE_REVERT:   do_revert(ed); return;
    case CMD_FILE_DUP:      do_duplicate(ed); return;
    case CMD_FILE_QUIT:     do_quit(ed); return;
    case CMD_FILE_EXEC:     do_dos_command(ed); return;
    case CMD_FILE_MENU:     command_file_menu(ed); return;
    case CMD_SET_ENCODING:  do_set_encoding(ed); return;
    case CMD_SET_TAB:       do_set_tab(ed); return;
    case CMD_FILE_HISTORY:  do_file_history(ed); return;
    case CMD_FILER:
        filer_run(ed, NULL);
        command_check_external_changes(ed);
        return;

    case CMD_SEARCH_SET:    do_search_set(ed); return;
    case CMD_TITLE_SET:     do_title_set(ed); return;
    case CMD_REPLACE:       do_replace(ed, 0); return;
    case CMD_REPLACE_AGAIN: do_replace(ed, 1); return;
    case CMD_GOTO_LINE:     do_goto_line(ed); return;

    case CMD_SPLIT_POS:     do_split_pos(ed); return;
    case CMD_TEXT_SWITCH:   do_text_switch(ed, arg); return;

    case CMD_MACRO_RECORD:  macro_toggle_record(ed); return;
    case CMD_MACRO_INSERT:  macro_insert_source(ed); return;
    case CMD_MACRO_EXEC:    macro_prompt_exec(ed); return;

    case CMD_CTRL_CHAR: {
        int cp = prompt_key("Control character: ");
        if (cp >= 0) editor_insert_codepoint(ed, cp);
        return;
    }

    case CMD_REPEAT:
        if (ed->last_cmd != CMD_NONE)
            command_exec(ed, (Command)ed->last_cmd, ed->last_cmd_arg);
        return;

    default:
        break;
    }

    /* Everything else needs no interaction. */
    if (!editor_exec(ed, cmd, arg))
        editor_set_status(ed, "Command not available");
}
