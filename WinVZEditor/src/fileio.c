/*
 * fileio.c - loads and saves plain UTF-8 text files.
 *
 * VZ Editor's original file format handling (SRC/FILER.ASM, SRC/OPEN.ASM)
 * dealt with Shift-JIS bytes, DOS FCBs and EMS/XMS-backed large-file
 * paging. This port targets modern Windows text workflows instead: it
 * reads/writes UTF-8, accepts both LF and CRLF line endings on load, and
 * always writes CRLF on save (the conventional Windows text-file line
 * ending). See WinVZEditor/README.md for the full list of differences.
 */
#include "editor.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int editor_load_file(Editor *ed, const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return -1;

    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0) { fclose(f); return -1; }

    char *data = (char *)malloc((size_t)sz + 1);
    if (!data) { fclose(f); return -1; }
    size_t rd = fread(data, 1, (size_t)sz, f);
    fclose(f);

    size_t start = 0;
    if (rd >= 3 && (unsigned char)data[0] == 0xEF &&
        (unsigned char)data[1] == 0xBB && (unsigned char)data[2] == 0xBF) {
        start = 3; /* skip UTF-8 BOM */
    }

    larr_free(&ed->buf);
    larr_init(&ed->buf);

    size_t line_start = start;
    for (size_t i = start; i <= rd; i++) {
        if (i == rd || data[i] == '\n') {
            size_t end = i;
            if (end > line_start && data[end - 1] == '\r') end--;
            larr_insert(&ed->buf, ed->buf.count, data + line_start, end - line_start);
            line_start = i + 1;
        }
    }
    if (ed->buf.count == 0) larr_insert(&ed->buf, 0, NULL, 0);

    free(data);

    size_t n = strlen(path);
    if (n >= sizeof(ed->filename)) n = sizeof(ed->filename) - 1;
    memcpy(ed->filename, path, n);
    ed->filename[n] = 0;
    ed->has_filename = 1;
    ed->modified = 0;
    ed->cur_line = ed->cur_col = ed->top_line = ed->left_col = ed->want_col = 0;
    return 0;
}

int editor_save_file(Editor *ed, const char *path)
{
    FILE *f = fopen(path, "wb");
    if (!f) return -1;

    for (size_t i = 0; i < ed->buf.count; i++) {
        Line *l = &ed->buf.lines[i];
        if (l->len) fwrite(l->text, 1, l->len, f);
        fwrite("\r\n", 1, 2, f);
    }
    fclose(f);

    size_t n = strlen(path);
    if (n >= sizeof(ed->filename)) n = sizeof(ed->filename) - 1;
    memcpy(ed->filename, path, n);
    ed->filename[n] = 0;
    ed->has_filename = 1;
    ed->modified = 0;
    return 0;
}
