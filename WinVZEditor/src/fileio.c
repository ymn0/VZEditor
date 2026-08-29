/*
 * fileio.c - loading and saving text files.
 *
 * VZ's original file handling (SRC/FILER.ASM, SRC/OPEN.ASM) dealt with
 * DOS FCBs, Shift-JIS bytes and EMS/XMS-backed paging for large files.
 * This port keeps the buffer in UTF-8 and converts through encoding.c,
 * so the Shift-JIS files the original produced load and save unchanged
 * while UTF-8 files work natively too. The line ending each file used
 * is remembered per buffer and written back out.
 */
#include "editor.h"
#include "encoding.h"
#include "fileinfo.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <io.h>
#include <sys/stat.h>

/* Windows spells the POSIX names with an underscore. */
#ifndef F_OK
#define F_OK 0
#endif
#ifndef W_OK
#define W_OK 2
#endif

static int file_exists(const char *path) { return _access(path, F_OK) == 0; }
static int file_writable(const char *path) { return _access(path, W_OK) == 0; }

/* Renames an existing file to *.bak before it is overwritten, the way
 * VZ's backup option does. Failing to make the backup is not fatal, but
 * it is reported. */
static int make_backup(Editor *ed, const char *path)
{
    if (!ed->backup || !file_exists(path)) return 1;

    char bak[PATH_MAX_LEN];
    if (snprintf(bak, sizeof(bak), "%s.bak", path) >= (int)sizeof(bak)) return 1;
    remove(bak);
    if (rename(path, bak) != 0) {
        editor_set_status(ed, "Could not write the backup %s", bak);
        return 0;
    }
    return 1;
}

/* Reads a whole file into a malloc'd buffer. */
static unsigned char *read_all(const char *path, size_t *out_len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return NULL; }
    rewind(f);

    unsigned char *data = (unsigned char *)malloc((size_t)sz + 1);
    if (!data) { fclose(f); return NULL; }
    size_t rd = fread(data, 1, (size_t)sz, f);
    fclose(f);
    data[rd] = 0;
    *out_len = rd;
    return data;
}

/* Decodes a file image into UTF-8 and reports what it was. When
 * `forced` is not NULL the encoding is taken as given instead of being
 * detected. */
static char *decode_file_as(const char *path, const Encoding *forced,
                            Encoding *enc_out, EolStyle *eol_out,
                            size_t *len_out)
{
    size_t raw_len;
    unsigned char *raw = read_all(path, &raw_len);
    if (!raw) return NULL;

    Encoding enc = forced ? *forced : encoding_detect(raw, raw_len);
    size_t bom = encoding_bom_size(raw, raw_len, enc);

    size_t u8len;
    char *u8 = encoding_to_utf8(raw + bom, raw_len - bom, enc, &u8len);
    free(raw);
    if (!u8) return NULL;

    /* A single CRLF anywhere is enough to call the file CRLF. */
    EolStyle eol = EOL_LF;
    for (size_t i = 0; i + 1 < u8len; i++) {
        if (u8[i] == '\r' && u8[i + 1] == '\n') { eol = EOL_CRLF; break; }
    }

    *enc_out = enc;
    *eol_out = eol;
    *len_out = u8len;
    return u8;
}

/* Splits UTF-8 text into `dst`, starting at line index `at`. Returns the
 * number of lines added. */
static size_t split_lines(LineArray *dst, size_t at, const char *s, size_t len)
{
    size_t added = 0;
    size_t line_start = 0;
    for (size_t i = 0; i <= len; i++) {
        if (i == len || s[i] == '\n') {
            size_t end = i;
            if (end > line_start && s[end - 1] == '\r') end--;
            /* A trailing newline ends the last line; it does not start
             * an extra empty one. */
            if (i == len && line_start == i && added > 0) break;
            larr_insert(dst, at + added, s + line_start, end - line_start);
            added++;
            line_start = i + 1;
        }
    }
    return added;
}

static char *decode_file(const char *path, Encoding *enc_out, EolStyle *eol_out,
                        size_t *len_out)
{
    return decode_file_as(path, NULL, enc_out, eol_out, len_out);
}

/* Puts the cursor at a remembered position, clamped to the text and to
 * a character boundary - the file may have been rewritten since. */
static void place_cursor(TextBuffer *t, size_t line, size_t col)
{
    if (t->buf.count == 0) { t->cur_line = t->cur_col = 0; return; }
    if (line >= t->buf.count) line = t->buf.count - 1;
    Line *l = &t->buf.lines[line];
    if (col > l->len) col = l->len;
    /* A byte offset from last time can land inside a character. */
    col = grapheme_prev(l->text, l->len, grapheme_next(l->text, l->len, col));
    if (col > l->len) col = l->len;
    t->cur_line = line;
    t->cur_col = col;
}

static int load_file_common(Editor *ed, const char *path, const Encoding *forced)
{
    Encoding enc;
    EolStyle eol;
    size_t len;
    char *u8 = decode_file_as(path, forced, &enc, &eol, &len);
    if (!u8) return -1;

    TextBuffer *t = editor_active(ed);

    /* Re-reading the file already in this buffer (ESC U, a re-read with
     * another encoding, a reload after an outside change) keeps the
     * cursor where it is; opening a different file goes to where that
     * file was last left. */
    int same_file = t->has_filename && strcmp(t->filename, path) == 0;
    size_t keep_line = t->cur_line, keep_col = t->cur_col;
    if (!same_file && t->has_filename) {
        history_record(t->filename, t->cur_line, t->cur_col, t->tab_width);
        filelock_release(t);
    }

    larr_free(&t->buf);
    larr_init(&t->buf);
    split_lines(&t->buf, 0, u8, len);
    free(u8);
    if (t->buf.count == 0) larr_insert(&t->buf, 0, NULL, 0);

    snprintf(t->filename, sizeof(t->filename), "%s", path);
    t->has_filename = 1;
    t->modified = 0;
    t->encoding = enc;
    t->eol = eol;
    t->cur_line = t->cur_col = t->top_line = t->left_col = t->want_col = 0;
    t->block_mode = BLOCK_NONE;
    /* A file we have no write permission for opens read only, so the
     * first hint is not a failed save after an hour of editing. */
    t->readonly = !file_writable(path);
    fileinfo_stamp(t);

    size_t want_line = keep_line, want_col = keep_col;
    if (!same_file) {
        /* Come back to where this file was left, and to the tab width it
         * was being edited with. */
        want_line = want_col = 0;
        int htab = 0;
        if (history_lookup(path, &want_line, &want_col, &htab) &&
            htab >= 1 && htab <= 64)
            t->tab_width = htab;
    }
    place_cursor(t, want_line, want_col);
    text_apply_tab_width(t);
    return 0;
}

int editor_load_file(Editor *ed, const char *path)
{
    return load_file_common(ed, path, NULL);
}

/* Re-reads a file with the encoding the user picked, for when detection
 * guessed wrong. */
int editor_load_file_as(Editor *ed, const char *path, Encoding enc)
{
    return load_file_common(ed, path, &enc);
}

/* Serializes a line range into one UTF-8 string with the buffer's line
 * endings. `l1` is inclusive. */
static char *serialize(TextBuffer *t, size_t l0, size_t l1, size_t *out_len)
{
    const char *nl = (t->eol == EOL_CRLF) ? "\r\n" : "\n";
    size_t nllen = (t->eol == EOL_CRLF) ? 2 : 1;

    size_t total = 0;
    for (size_t i = l0; i <= l1 && i < t->buf.count; i++)
        total += t->buf.lines[i].len + nllen;

    char *out = (char *)malloc(total ? total : 1);
    if (!out) return NULL;
    size_t o = 0;
    for (size_t i = l0; i <= l1 && i < t->buf.count; i++) {
        Line *l = &t->buf.lines[i];
        if (l->len) { memcpy(out + o, l->text, l->len); o += l->len; }
        memcpy(out + o, nl, nllen);
        o += nllen;
    }
    *out_len = o;
    return out;
}

static int write_encoded(Editor *ed, const char *path, const char *u8,
                         size_t len, Encoding enc, int append)
{
    /* Refuse before touching anything: opening for write truncates, so
     * finding out afterwards would already have destroyed the file. */
    if (file_exists(path) && !file_writable(path)) {
        editor_set_status(ed, "Cannot write to %s", path);
        return -1;
    }

    size_t raw_len;
    unsigned char *raw = encoding_from_utf8(u8, len, enc, &raw_len);
    if (!raw) return -1;

    if (!append && !make_backup(ed, path)) {
        free(raw);
        return -1;
    }

    /* When appending, the BOM belongs to the existing file only. */
    size_t skip = 0;
    if (append) {
        if (enc == ENC_UTF8_BOM) skip = 3;
        else if (enc == ENC_UTF16LE || enc == ENC_UTF16BE) skip = 2;
        if (skip > raw_len) skip = raw_len;
    }

    FILE *f = fopen(path, append ? "ab" : "wb");
    if (!f) { free(raw); return -1; }
    size_t wr = fwrite(raw + skip, 1, raw_len - skip, f);
    int ok = (wr == raw_len - skip);
    if (fclose(f) != 0) ok = 0;
    free(raw);
    return ok ? 0 : -1;
}

int editor_save_file(Editor *ed, const char *path)
{
    TextBuffer *t = editor_active(ed);
    size_t len;
    char *u8 = serialize(t, 0, t->buf.count ? t->buf.count - 1 : 0, &len);
    if (!u8) return -1;
    int rc = write_encoded(ed, path, u8, len, t->encoding, 0);
    free(u8);
    if (rc != 0) return rc;

    snprintf(t->filename, sizeof(t->filename), "%s", path);
    t->has_filename = 1;
    t->modified = 0;
    /* The buffer now matches what is on disk again. */
    fileinfo_stamp(t);
    return 0;
}

/* ESC A: appends the whole text (or the block) to an existing file. */
int editor_append_file(Editor *ed, const char *path)
{
    TextBuffer *t = editor_active(ed);
    size_t l0 = 0, l1 = t->buf.count ? t->buf.count - 1 : 0;
    size_t c0, c1;
    if (editor_block_range(ed, &l0, &l1, &c0, &c1)) t->block_mode = BLOCK_NONE;

    size_t len;
    char *u8 = serialize(t, l0, l1, &len);
    if (!u8) return -1;
    int rc = write_encoded(ed, path, u8, len, t->encoding, 1);
    free(u8);
    return rc;
}

/* ESC I: reads a file in at the cursor line. */
int editor_insert_file(Editor *ed, const char *path)
{
    TextBuffer *t = editor_active(ed);
    if (t->readonly) return -2;

    Encoding enc;
    EolStyle eol;
    size_t len;
    char *u8 = decode_file(path, &enc, &eol, &len);
    if (!u8) return -1;

    size_t added = split_lines(&t->buf, t->cur_line, u8, len);
    free(u8);
    t->cur_line += added;
    if (t->cur_line >= t->buf.count) t->cur_line = t->buf.count - 1;
    t->cur_col = 0;
    t->modified = 1;
    return 0;
}

/* Saves just the block range - VZ's Save/Append in block mode. */
int editor_save_block(Editor *ed, const char *path, int append)
{
    TextBuffer *t = editor_active(ed);
    size_t l0, l1, c0, c1;
    if (!editor_block_range(ed, &l0, &l1, &c0, &c1)) return -2;
    t->block_mode = BLOCK_NONE;

    size_t len;
    char *u8 = serialize(t, l0, l1, &len);
    if (!u8) return -1;
    int rc = write_encoded(ed, path, u8, len, t->encoding, append);
    free(u8);
    return rc;
}
