/*
 * test_core.c - self-tests for the parts of the editor that do not
 * touch Win32: the text buffer, UTF-8 handling, the regular-expression
 * engine, rectangular blocks and replace.
 *
 * These run natively wherever a C compiler is available, which is how
 * the logic gets exercised for real when no Windows machine is at hand:
 *
 *     cc -std=c11 -Wall -Wextra -I../src test_core.c \
 *        ../src/editor.c ../src/regex.c ../src/strutil.c -o test_core
 *     ./test_core
 *
 * Or through CMake: -DVZWIN_BUILD_TESTS=ON, then ctest.
 */
#include "editor.h"
#include "regex.h"
#include "macrovm.h"
#include "fileinfo.h"
#include "encoding.h"

#ifdef _WIN32
#include <sys/utime.h>
#else
#include <utime.h>
#endif

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>

static int g_fail;
static int g_checks;

static void ok(int cond, const char *what)
{
    g_checks++;
    if (!cond) {
        printf("  FAIL: %s\n", what);
        g_fail++;
    }
}

static void ok_str(const char *got, const char *want, const char *what)
{
    g_checks++;
    if (strcmp(got, want) != 0) {
        printf("  FAIL: %s\n        got  \"%s\"\n        want \"%s\"\n",
               what, got, want);
        g_fail++;
    }
}

static void ok_int(long got, long want, const char *what)
{
    g_checks++;
    if (got != want) {
        printf("  FAIL: %s (got %ld, want %ld)\n", what, got, want);
        g_fail++;
    }
}

/* Renders the active buffer as one '\n'-joined string. */
static void dump(Editor *ed, char *out, size_t outsz)
{
    TextBuffer *t = editor_active(ed);
    size_t o = 0;
    out[0] = 0;
    for (size_t i = 0; i < t->buf.count; i++) {
        Line *l = &t->buf.lines[i];
        if (i && o + 1 < outsz) out[o++] = '\n';
        size_t n = l->len;
        if (o + n >= outsz) n = outsz - o - 1;
        memcpy(out + o, l->text, n);
        o += n;
    }
    out[o] = 0;
}

static void load_lines(Editor *ed, const char *const *lines, int n)
{
    TextBuffer *t = editor_active(ed);
    larr_free(&t->buf);
    larr_init(&t->buf);
    for (int i = 0; i < n; i++)
        larr_insert(&t->buf, t->buf.count, lines[i], strlen(lines[i]));
    if (t->buf.count == 0) larr_insert(&t->buf, 0, NULL, 0);
    t->cur_line = t->cur_col = t->top_line = t->left_col = t->want_col = 0;
    t->block_mode = BLOCK_NONE;
}

/* ---------------- regex ---------------- */

static int re_find(const char *pat, const char *subject, int icase,
                   size_t *ms, size_t *me)
{
    Regex *re = regex_compile(pat, strlen(pat), icase);
    if (!re) return -1;
    RegexMatch m;
    int r = regex_search(re, subject, strlen(subject), 0, &m);
    if (r) { *ms = m.start[0]; *me = m.end[0]; }
    regex_free(re);
    return r;
}

static void test_regex(void)
{
    printf("regex\n");
    size_t s, e;

    ok(re_find("abc", "xxabcyy", 0, &s, &e) == 1 && s == 2 && e == 5, "literal");
    ok(re_find("a.c", "xxabcyy", 0, &s, &e) == 1 && s == 2 && e == 5, "dot");
    ok(re_find("ab*c", "xxac", 0, &s, &e) == 1 && s == 2 && e == 4, "star, zero times");
    ok(re_find("ab*c", "xxabbbc", 0, &s, &e) == 1 && s == 2 && e == 7, "star, many");
    ok(re_find("ab+c", "xxac", 0, &s, &e) == 0, "plus needs one");
    ok(re_find("ab+c", "xxabbc", 0, &s, &e) == 1 && e == 6, "plus");
    ok(re_find("ab?c", "xxac", 0, &s, &e) == 1 && e == 4, "question, absent");
    ok(re_find("ab?c", "xxabc", 0, &s, &e) == 1 && e == 5, "question, present");

    ok(re_find("[0-9]+", "abc123def", 0, &s, &e) == 1 && s == 3 && e == 6, "class range");
    ok(re_find("[^0-9]+", "123abc", 0, &s, &e) == 1 && s == 3 && e == 6, "negated class");
    ok(re_find("\\d+", "ab42", 0, &s, &e) == 1 && s == 2 && e == 4, "\\d");
    ok(re_find("\\s", "ab cd", 0, &s, &e) == 1 && s == 2, "\\s");

    ok(re_find("^abc", "abcdef", 0, &s, &e) == 1 && s == 0, "caret matches at start");
    ok(re_find("^bc", "abcdef", 0, &s, &e) == 0, "caret does not match mid-line");
    ok(re_find("def$", "abcdef", 0, &s, &e) == 1 && e == 6, "dollar");
    ok(re_find("abc$", "abcdef", 0, &s, &e) == 0, "dollar must be at the end");

    ok(re_find("cat|dog", "a dog here", 0, &s, &e) == 1 && s == 2 && e == 5, "alternation");
    ok(re_find("(ab)+", "xababy", 0, &s, &e) == 1 && s == 1 && e == 5, "group with +");

    ok(re_find("ABC", "xxabc", 1, &s, &e) == 1, "ignore case");
    ok(re_find("ABC", "xxabc", 0, &s, &e) == 0, "case sensitive by default");

    /* A quantified expression that can match nothing must terminate. */
    ok(re_find("(a*)*b", "aaab", 0, &s, &e) == 1 && e == 4, "nullable star terminates");
    ok(re_find("x*", "abc", 0, &s, &e) == 1 && s == 0 && e == 0, "empty match at start");

    /* Japanese text, matched by codepoint. */
    ok(re_find("日本", "これは日本語です", 0, &s, &e) == 1 && s == 9 && e == 15,
       "multibyte literal");
    ok(re_find("[あ-ん]+", "abcあいうdef", 0, &s, &e) == 1 && e - s == 9,
       "multibyte class range");

    const char *bad1 = "(unclosed";
    const char *bad2 = "[unclosed";
    ok(regex_compile(bad1, strlen(bad1), 0) == NULL, "unbalanced paren rejected");
    ok(regex_compile(bad2, strlen(bad2), 0) == NULL, "unbalanced bracket rejected");

    /* Tagged replacement. */
    const char *pat = "(\\w+)=(\\w+)";
    const char *tmpl = "\\2:\\1";
    Regex *re = regex_compile(pat, strlen(pat), 0);
    ok(re != NULL, "compile tagged pattern");
    if (re) {
        const char *subj = "key=value";
        RegexMatch m;
        ok(regex_search(re, subj, strlen(subj), 0, &m) == 1, "tagged match");
        char out[64];
        size_t n = regex_expand(tmpl, strlen(tmpl), subj, &m, out, sizeof(out) - 1);
        out[n] = 0;
        ok_str(out, "value:key", "tag expansion");
        regex_free(re);
    }
}

/* ---------------- UTF-8 and widths ---------------- */

static void test_utf8(void)
{
    printf("utf8\n");
    Line l;
    line_init(&l);
    const char *s = "aあbい";   /* 1 + 2 + 1 + 2 = 6 display columns */
    line_set(&l, s, strlen(s));

    ok_int((long)line_display_width(&l), 6, "display width of mixed text");
    ok_int((long)utf8_byte_to_col(&l, 0), 0, "byte 0 is column 0");
    ok_int((long)utf8_byte_to_col(&l, 1), 1, "after 'a'");
    ok_int((long)utf8_byte_to_col(&l, 4), 3, "after wide char");
    ok_int((long)utf8_col_to_byte(&l, 3), 4, "column 3 back to byte 4");

    /* A column landing inside a wide character rounds down to its start. */
    ok_int((long)utf8_col_to_byte(&l, 2), 1, "mid-wide column rounds down");

    /* Round-trip every character boundary. */
    for (size_t p = 0; p <= l.len; p = utf8_next(l.text, l.len, p)) {
        size_t col = utf8_byte_to_col(&l, p);
        ok_int((long)utf8_col_to_byte(&l, col), (long)p, "col/byte round trip");
        if (p == l.len) break;
    }

    ok_int(codepoint_display_width('a'), 1, "ascii is one column");
    ok_int(codepoint_display_width(0x3042), 2, "hiragana is two columns");

    /* Tabs advance to the next tab stop, so their width depends on the
     * column they start at. The renderer and the column arithmetic have
     * to agree on this or the cursor drifts on any line with a tab. */
    strutil_set_tab_width(8);
    ok_int(display_width_at('\t', 0), 8, "tab at column 0 spans a full stop");
    ok_int(display_width_at('\t', 1), 7, "tab at column 1 reaches column 8");
    ok_int(display_width_at('\t', 7), 1, "tab at column 7 is one cell");
    ok_int(display_width_at('\t', 8), 8, "tab at a stop spans the next one");

    Line tl;
    line_init(&tl);
    const char *ts = "a\tb";
    line_set(&tl, ts, strlen(ts));
    ok_int((long)line_display_width(&tl), 9, "\"a<TAB>b\" is 9 columns wide");
    ok_int((long)utf8_byte_to_col(&tl, 1), 1, "column before the tab");
    ok_int((long)utf8_byte_to_col(&tl, 2), 8, "the tab lands on column 8");
    ok_int((long)utf8_col_to_byte(&tl, 8), 2, "column 8 is the byte after the tab");
    /* Any column inside the tab resolves back to the tab itself. */
    ok_int((long)utf8_col_to_byte(&tl, 4), 1, "a column inside the tab finds it");

    strutil_set_tab_width(4);
    ok_int((long)line_display_width(&tl), 5, "with ht=4 the same line is 5 wide");
    strutil_set_tab_width(8);
    line_free(&tl);

    /* Combining marks and variation selectors belong to the character
     * before them: zero width, and one unit for the cursor. */
    Line cl;
    line_init(&cl);
    const char *ka = "\xe3\x81\x8b\xe3\x82\x99";      /* か + NFD U+3099 */
    line_set(&cl, ka, strlen(ka));
    ok_int((long)line_display_width(&cl), 2, "base plus voiced mark is 2 columns");
    ok_int((long)grapheme_next(cl.text, cl.len, 0), 6, "the pair is one cluster");
    ok_int((long)grapheme_prev(cl.text, cl.len, 6), 0, "and steps back as one");
    line_free(&cl);

    line_init(&cl);
    const char *ivs = "\xe8\x91\x9b\xf3\xa0\x84\x80"; /* 葛 + IVS U+E0100 */
    line_set(&cl, ivs, strlen(ivs));
    ok_int((long)line_display_width(&cl), 2, "base plus IVS selector is 2 columns");
    ok_int((long)grapheme_next(cl.text, cl.len, 0), 7, "selector joins its base");
    line_free(&cl);

    ok(cp_is_combining(0x3099), "U+3099 is a combining mark");
    ok(cp_is_variation_selector(0xFE00), "U+FE00 is a variation selector");
    ok(cp_is_variation_selector(0xE0100), "U+E0100 is a variation selector");

    /* Control characters are shown as ^X, so two columns, not hidden. */
    ok_int(display_width_at(0x01, 0), 2, "a control character takes two columns");

    /* Ambiguous width is a property of the terminal, so it is a setting. */
    ok_int(display_width_at(0x2500, 0), 1, "box drawing is narrow by default");
    strutil_set_ambiguous_wide(1);
    ok_int(display_width_at(0x2500, 0), 2, "and wide when the terminal says so");
    ok_int(display_width_at('a', 0), 1, "ascii is unaffected by that setting");
    strutil_set_ambiguous_wide(0);

    ok_int(cp_to_halfwidth(0xFF21), 'A', "fullwidth A to halfwidth");
    ok_int(cp_to_fullwidth('A'), 0xFF21, "halfwidth A to fullwidth");
    ok_int(cp_to_halfwidth(0x3000), ' ', "ideographic space to space");
    ok_int(cp_to_halfwidth(0x3042), 0x3042, "hiragana is left alone");

    line_free(&l);
}

/* ---------------- buffer editing ---------------- */

static void test_editing(void)
{
    printf("editing\n");
    Editor ed;
    editor_init(&ed);
    char buf[512];

    const char *src[] = { "hello world", "second line" };
    load_lines(&ed, src, 2);

    /* Insert. */
    editor_move_line_end(&ed);
    editor_insert_codepoint(&ed, '!');
    dump(&ed, buf, sizeof(buf));
    ok_str(buf, "hello world!\nsecond line", "insert at end of line");

    /* Split and join. */
    editor_move_line_start(&ed);
    editor_insert_newline(&ed, 0);
    dump(&ed, buf, sizeof(buf));
    ok_str(buf, "\nhello world!\nsecond line", "split at line start");
    editor_backspace(&ed);
    dump(&ed, buf, sizeof(buf));
    ok_str(buf, "hello world!\nsecond line", "backspace joins lines back");

    /* Word deletion. */
    load_lines(&ed, src, 2);
    editor_move_line_end(&ed);
    editor_delete_word_backward(&ed);
    dump(&ed, buf, sizeof(buf));
    ok_str(buf, "hello \nsecond line", "delete word backward");

    /* Ctrl+U restores deleted characters. Deleting a word backwards
     * pushes its characters last-to-first, so popping them types the
     * word back in its original order. */
    editor_undo_char(&ed);
    editor_undo_char(&ed);
    dump(&ed, buf, sizeof(buf));
    ok_str(buf, "hello wo\nsecond line", "undo retypes the word in order");

    /* Line cut and uncut. */
    load_lines(&ed, src, 2);
    editor_cut(&ed);
    dump(&ed, buf, sizeof(buf));
    ok_str(buf, "second line", "cut the cursor line");
    editor_uncut(&ed);
    dump(&ed, buf, sizeof(buf));
    ok_str(buf, "hello world\nsecond line", "uncut restores it");

    /* A cluster moves and deletes as one unit. */
    const char *cluster[] = { "\xe3\x81\x8b\xe3\x82\x99X" };  /* か゛X */
    load_lines(&ed, cluster, 1);
    editor_move_right(&ed);
    ok_int((long)editor_active(&ed)->cur_col, 6, "right steps over the whole cluster");
    editor_move_left(&ed);
    ok_int((long)editor_active(&ed)->cur_col, 0, "left steps back over it");
    editor_move_line_end(&ed);
    editor_backspace(&ed);
    dump(&ed, buf, sizeof(buf));
    ok_str(buf, "\xe3\x81\x8b\xe3\x82\x99", "backspace removed only the X");
    editor_backspace(&ed);
    dump(&ed, buf, sizeof(buf));
    ok_str(buf, "", "backspace took the mark with its base");

    /* Multibyte editing. */
    const char *jp[] = { "日本語テキスト" };
    load_lines(&ed, jp, 1);
    editor_move_right(&ed);
    ok_int((long)editor_active(&ed)->cur_col, 3, "right moves a whole character");
    editor_delete_forward(&ed);
    dump(&ed, buf, sizeof(buf));
    ok_str(buf, "日語テキスト", "delete a multibyte character");

    editor_free(&ed);
}

/* ---------------- rectangular blocks ---------------- */

static void test_rect_block(void)
{
    printf("rectangular block\n");
    Editor ed;
    editor_init(&ed);
    char buf[512];

    const char *src[] = { "abcdefgh", "ijklmnop", "qrstuvwx" };

    /* Mark a rectangle from (line 0, col 2) to (line 2, col 5): the
     * three characters in columns 2, 3 and 4 of every line. */
    load_lines(&ed, src, 3);
    TextBuffer *t = editor_active(&ed);
    t->cur_col = 2;
    editor_toggle_block(&ed, BLOCK_RECT);
    t->cur_line = 2;
    t->cur_col = 5;
    editor_cut(&ed);
    dump(&ed, buf, sizeof(buf));
    ok_str(buf, "abfgh\nijnop\nqrvwx", "rectangular cut removes the columns");

    /* Put it back at column 0, one register line per buffer line. */
    t = editor_active(&ed);
    t->cur_line = 0;
    t->cur_col = 0;
    editor_uncut(&ed);
    dump(&ed, buf, sizeof(buf));
    ok_str(buf, "cdeabfgh\nklmijnop\nstuqrvwx", "rectangular insert at the cursor");

    /* Columns 0..3 of three ragged lines; the middle one is shorter
     * than the rectangle, so it contributes only what it has. */
    const char *ragged[] = { "long line here", "ab", "another long one" };
    load_lines(&ed, ragged, 3);
    t = editor_active(&ed);
    t->cur_col = 0;
    editor_toggle_block(&ed, BLOCK_RECT);
    t->cur_line = 2;
    t->cur_col = 4;
    editor_copy_to_register(&ed);
    dump(&ed, buf, sizeof(buf));
    ok_str(buf, "long line here\nab\nanother long one", "copy leaves the text alone");

    /* Paste it starting one line down. The last register line lands
     * past the end of the buffer, so a line is created and padded out
     * to the target column with blanks (Manual 4.6). */
    t = editor_active(&ed);
    t->cur_line = 1;
    t->cur_col = 2;   /* "ab" is exactly 2 columns wide */
    editor_paste_register(&ed);
    dump(&ed, buf, sizeof(buf));
    ok_str(buf,
           "long line here\nablong\nanabother long one\n  anot",
           "short and missing lines are padded to the target column");

    editor_free(&ed);
}

/* ---------------- line and character blocks ---------------- */

static void test_blocks(void)
{
    printf("line and character blocks\n");
    Editor ed;
    editor_init(&ed);
    char buf[512];
    const char *src[] = { "one", "two", "three", "four" };

    /* A block whose cursor stays on the anchor column is a line block. */
    load_lines(&ed, src, 4);
    TextBuffer *t = editor_active(&ed);
    editor_toggle_block(&ed, BLOCK_LINE);
    t->cur_line = 2;
    editor_cut(&ed);
    dump(&ed, buf, sizeof(buf));
    ok_str(buf, "four", "line block cuts whole lines");

    /* Moving off the anchor column makes it a character block. */
    load_lines(&ed, src, 4);
    t = editor_active(&ed);
    t->cur_col = 1;
    editor_toggle_block(&ed, BLOCK_LINE);
    t->cur_line = 1;
    t->cur_col = 2;
    editor_cut(&ed);
    dump(&ed, buf, sizeof(buf));
    ok_str(buf, "oo\nthree\nfour", "character block spans the two lines");

    editor_free(&ed);
}

/* ---------------- search and replace ---------------- */

static void test_search_replace(void)
{
    printf("search and replace\n");
    Editor ed;
    editor_init(&ed);
    char buf[512];

    const char *src[] = { "foo bar foo", "baz foo qux", "no match here" };

    /* Forward and backward literal search. */
    load_lines(&ed, src, 3);
    editor_set_search(&ed, "foo");
    ok(editor_search_forward(&ed) == 1, "search finds the second hit on line 1");
    ok_int((long)editor_active(&ed)->cur_line, 0, "still on line 0");
    ok_int((long)editor_active(&ed)->cur_col, 8, "at the second 'foo'");
    ok(editor_search_forward(&ed) == 1, "search moves to line 1");
    ok_int((long)editor_active(&ed)->cur_line, 1, "found on line 1");
    ok(editor_search_forward(&ed) == 0, "no more hits");
    ok(editor_search_backward(&ed) == 1, "backward search finds one");

    /* Replace everything. */
    load_lines(&ed, src, 3);
    editor_set_search(&ed, "foo");
    snprintf(ed.replace, sizeof(ed.replace), "%s", "XX");
    ed.replace_len = 2;
    ok_int(editor_replace(&ed, 0, NULL, NULL), 3, "replaced three occurrences");
    dump(&ed, buf, sizeof(buf));
    ok_str(buf, "XX bar XX\nbaz XX qux\nno match here", "replace all");

    /* Replace inside a line block only. */
    load_lines(&ed, src, 3);
    TextBuffer *t = editor_active(&ed);
    editor_toggle_block(&ed, BLOCK_LINE);
    t->cur_line = 0;               /* block covers line 0 alone */
    editor_set_search(&ed, "foo");
    snprintf(ed.replace, sizeof(ed.replace), "%s", "YY");
    ed.replace_len = 2;
    ok_int(editor_replace(&ed, 2, NULL, NULL), 2, "two hits inside the block");
    dump(&ed, buf, sizeof(buf));
    ok_str(buf, "YY bar YY\nbaz foo qux\nno match here", "block-scoped replace");

    /* Regex replace with a tag reference. */
    const char *cfg[] = { "name=alice", "name=bob" };
    load_lines(&ed, cfg, 2);
    ed.search_regex = 1;
    editor_set_search(&ed, "(\\w+)=(\\w+)");
    snprintf(ed.replace, sizeof(ed.replace), "%s", "\\2 is \\1");
    ed.replace_len = (int)strlen(ed.replace);
    ok_int(editor_replace(&ed, 0, NULL, NULL), 2, "regex replaced both lines");
    dump(&ed, buf, sizeof(buf));
    ok_str(buf, "alice is name\nbob is name", "tagged regex replacement");
    ed.search_regex = 0;

    /* A replacement that can match empty must not loop forever. */
    const char *plain[] = { "abc" };
    load_lines(&ed, plain, 1);
    ed.search_regex = 1;
    editor_set_search(&ed, "x*");
    snprintf(ed.replace, sizeof(ed.replace), "%s", "-");
    ed.replace_len = 1;
    int n = editor_replace(&ed, 0, NULL, NULL);
    ok(n > 0 && n < 100, "empty-matching replace terminates");
    ed.search_regex = 0;

    editor_free(&ed);
}

/* ---------------- multi-file ---------------- */

static void test_multifile(void)
{
    printf("multi-file\n");
    Editor ed;
    editor_init(&ed);

    ok_int(editor_text_count(&ed), 1, "starts with one text");
    int a = editor_alloc_text(&ed);
    int b = editor_alloc_text(&ed);
    ok(a > 0 && b > 0 && a != b, "allocated two more slots");
    ok_int(editor_text_count(&ed), 3, "three texts open");

    ed.active = 0;
    ed.other = a;
    editor_switch_window(&ed);
    ok_int(ed.active, a, "window switch swaps front and back");
    ok_int(ed.other, 0, "the old front is now the back");

    ed.split = SPLIT_NONE;
    editor_cycle_split(&ed);
    ok_int(ed.split, SPLIT_H, "first split is horizontal");
    editor_cycle_split(&ed);
    ok_int(ed.split, SPLIT_V, "then vertical");
    editor_cycle_split(&ed);
    ok_int(ed.split, SPLIT_NONE, "then back to full screen");

    editor_close_active(&ed);
    ok_int(editor_text_count(&ed), 2, "closing drops one text");

    /* Closing the last text leaves an empty buffer, not nothing. */
    editor_close_active(&ed);
    editor_close_active(&ed);
    ok_int(editor_text_count(&ed), 1, "an empty text remains");
    ok(editor_active(&ed)->buf.count == 1, "with a single empty line");

    editor_free(&ed);
}

/* ---------------- marks and misc ---------------- */

static void test_marks_and_misc(void)
{
    printf("marks and conversions\n");
    Editor ed;
    editor_init(&ed);
    char buf[512];
    const char *src[] = { "alpha", "beta", "gamma", "delta" };

    load_lines(&ed, src, 4);
    TextBuffer *t = editor_active(&ed);
    t->cur_line = 2;
    t->cur_col = 3;
    editor_set_mark(&ed, 1);
    t->cur_line = 0;
    t->cur_col = 0;
    editor_jump_mark(&ed, 1);
    ok_int((long)editor_active(&ed)->cur_line, 2, "jumped back to the mark");
    ok_int((long)editor_active(&ed)->cur_col, 3, "and to its column");

    /* Ctrl+Q P returns to where the last jump started. */
    editor_goto_last_pos(&ed);
    ok_int((long)editor_active(&ed)->cur_line, 0, "previous position restored");

    /* Bracket matching. */
    const char *code[] = { "if (a == (b + c)) return;" };
    load_lines(&ed, code, 1);
    t = editor_active(&ed);
    t->cur_col = 3;   /* the first '(' */
    editor_match_bracket(&ed);
    ok_int((long)editor_active(&ed)->cur_col, 16, "matched the closing paren");

    /* Trailing whitespace. */
    const char *ws[] = { "text   \t " };
    load_lines(&ed, ws, 1);
    editor_trim_trailing(&ed);
    dump(&ed, buf, sizeof(buf));
    ok_str(buf, "text", "trailing spaces and tabs removed");

    /* Fullwidth / halfwidth conversion over a line. */
    const char *fw[] = { "ＡＢＣ" };
    load_lines(&ed, fw, 1);
    editor_zenhan_convert(&ed);
    dump(&ed, buf, sizeof(buf));
    ok_str(buf, "ABC", "fullwidth converted to halfwidth");

    /* Case conversion over a line block. */
    const char *mixed[] = { "Hello" };
    load_lines(&ed, mixed, 1);
    t = editor_active(&ed);
    editor_toggle_block(&ed, BLOCK_LINE);
    editor_case_convert(&ed);
    dump(&ed, buf, sizeof(buf));
    ok_str(buf, "hELLO", "case toggled across the block");

    editor_free(&ed);
}

/* ---------------- macro expression evaluator ---------------- */

static Editor g_med;
static MacroVM g_mvm;

static short ev(const char *expr)
{
    size_t pos = 0;
    return mvm_eval(&g_mvm, expr, strlen(expr), &pos);
}

static void ok_ev(const char *expr, long want)
{
    short got = ev(expr);
    g_checks++;
    if (got != (short)want) {
        printf("  FAIL: %s => %d (want %ld)\n", expr, got, want);
        g_fail++;
    }
}

static void test_macro_expr(void)
{
    printf("macro expressions\n");
    editor_init(&g_med);
    mvm_init(&g_mvm, &g_med);

    /* Constants (Manual 11.3). */
    ok_ev("10", 10);
    ok_ev("32767", 32767);
    ok_ev("-1", -1);
    ok_ev("$0D", 13);
    ok_ev("$8140", (short)0x8140);
    ok_ev("'A'", 'A');
    ok_ev("'\xe3\x81\x82'", 0x3042);          /* 'あ' */
    /* A command code is the command number plus 256. */
    ok_ev("#70", 70 + 256);

    /* Assignment and general variables. */
    ok_ev("a=5", 5);
    ok_ev("a", 5);
    ok_ev("b=a+3", 8);
    ok_ev("aa=100", 100);
    ok_ev("aa", 100);
    ok_ev("cc=aa", 100);

    /* Compound assignment. */
    ev("a=10");
    ok_ev("a+=5", 15);
    ok_ev("a-=3", 12);
    ok_ev("a*=2", 24);
    ok_ev("a/=4", 6);
    ok_ev("a%=4", 2);
    ev("a=12");
    ok_ev("a&=10", 8);
    ok_ev("a|=1", 9);
    ok_ev("a^=8", 1);

    /* Postfix unary operators - all postfix except "-" (Manual 11.3). */
    ev("c=7");
    ok_ev("c+", 1);        /* c+ : c = 1 */
    ok_ev("c", 1);
    ok_ev("c-", 0);        /* c- : c = 0 */
    ok_ev("c", 0);
    ev("d=5");
    ok_ev("d++", 6);
    ok_ev("d--", 5);
    ok_ev("d!", 0);        /* logical NOT, stored back */
    ok_ev("d", 0);
    ev("e=0");
    ok_ev("e~", -1);       /* bitwise NOT */
    ev("f=$1234");
    ok_ev("f!!", (short)0x3412);   /* swap the bytes */

    /* The macro stack: push and pop. */
    ev("g=42");
    ev("g[");              /* push */
    ev("g=0");
    ok_ev("g]", 42);       /* pop restores it */

    /* Binary operators. */
    ok_ev("6*7", 42);
    ok_ev("20/3", 6);
    ok_ev("20%3", 2);
    ok_ev("1<<4", 16);
    ok_ev("256>>4", 16);
    ok_ev("12&10", 8);
    ok_ev("12|3", 15);
    ok_ev("12^10", 6);
    ok_ev("3<5", 1);
    ok_ev("5<=5", 1);
    ok_ev("5>5", 0);
    ok_ev("5>=5", 1);
    ok_ev("5==5", 1);
    ok_ev("5!=5", 0);
    ok_ev("1&&0", 0);
    ok_ev("1||0", 1);
    ok_ev("1^^1", 0);
    ok_ev("1^^0", 1);

    /* VZ's precedence is its own: Manual 11.3 lists the operators in
     * decreasing precedence, which is not the usual arithmetic order.
     * The manual calls out "+" binding tighter than "-"; the bitwise
     * operators also bind tighter than "*". */
    ok_ev("10-2+3", 5);      /* 10 - (2+3), not (10-2)+3 */
    ok_ev("2*3+4", 10);      /* "*" is listed above "+", so (2*3)+4 */
    ok_ev("1|2*3", 9);       /* "|" is listed above "*", so (1|2)*3 */
    ok_ev("(10-2)+3", 11);   /* parentheses still override it */

    /* Pointer operators over the macro data area. */
    ev("p=pu");                 /* the user area */
    ev("p.0=65");               /* byte ptr write */
    ev("p.1=66");
    ok_ev("p.0", 65);
    ok_ev("p.1", 66);
    ev("q=pu+16");
    ev("q..0=$1234");           /* word ptr write */
    ok_ev("q..0", (short)0x1234);
    ok_ev("q.0", 0x34);         /* little endian, low byte first */
    ok_ev("q.1", 0x12);

    /* A string constant evaluates to its address, and reads back. */
    short sp = ev("\"hi\"");
    g_checks++;
    if (strcmp(mvm_str(&g_mvm, sp), "hi") != 0) {
        printf("  FAIL: string constant did not store\n");
        g_fail++;
    }

    /* System variables reflect editor state (Manual 11.7). */
    ok_ev("wc", 1);              /* one text open */
    ok_ev("mi", 0);              /* insert mode */
    ev("mi=1");
    ok_ev("mi", 1);              /* now overwrite */
    g_checks++;
    if (g_med.insert_mode != 0) {
        printf("  FAIL: mi=1 did not switch the editor to overwrite\n");
        g_fail++;
    }
    ev("mi=0");

    ok_ev("ln", 1);              /* line number */
    ok_ev("mb", 0);              /* no block */
    ok_ev("mr", 0);              /* not modified */

    /* Flags are 0/1. */
    ok_ev("fa=5", 5);
    ok_ev("fa", 1);

    /* An unknown name is reported rather than silently read as zero. */
    g_mvm.abort = 0;
    ev("qz");
    g_checks++;
    if (!g_mvm.abort) {
        printf("  FAIL: unknown variable was not reported\n");
        g_fail++;
    }
    g_mvm.abort = 0;

    editor_free(&g_med);
}

static void test_macro_commands(void)
{
    printf("macro command table\n");
    /* The numbers come from the manual's appendix A. */
    ok_int(mvm_cmd_from_number(4), CMD_RETURN, "#04 is Return");
    ok_int(mvm_cmd_from_number(5), CMD_UP, "#05 is cursor up");
    ok_int(mvm_cmd_from_number(47), CMD_CUT, "#47 is cut");
    ok_int(mvm_cmd_from_number(48), CMD_UNCUT, "#48 is insert");
    ok_int(mvm_cmd_from_number(70), CMD_FILE_OPEN, "#70 is Open");
    ok_int(mvm_cmd_from_number(999), CMD_NONE, "an unknown number maps to nothing");

    /* The letter forms documented for the command functions (11.6). */
    ok_int(mvm_cmd_letter_to_number('r'), 35, "&#r is page up");
    ok_int(mvm_cmd_letter_to_number('c'), 36, "&#c is page down");
    ok_int(mvm_cmd_letter_to_number('J'), 45, "&#J is goto line");
    ok_int(mvm_cmd_letter_to_number('M'), 44, "&#M is set mark");
    ok_int(mvm_cmd_letter_to_number('T'), 63, "&#T is switch text");

    ok_int(mvm_number_from_cmd(CMD_CUT), 47, "cut maps back to #47");
}

/* Relative macro references resolve against the running macro. */
static void test_macro_relative(void)
{
    printf("macro relative references\n");
    editor_init(&g_med);
    mvm_init(&g_mvm, &g_med);

    /* Macro 20 appends "A" then calls the next macro (&>), which is 21;
     * 21 appends "B" and calls 20-1 == 19 relatively, which appends "C". */
    mvm_set_macro(&g_mvm, 19, "", "\"C\"");
    mvm_set_macro(&g_mvm, 20, "", "\"A\" &>");
    mvm_set_macro(&g_mvm, 21, "", "\"B\" &-2");

    g_mvm.abort = 0;
    g_mvm.ret = 0;
    g_mvm.steps = 0;
    mvm_call_macro(&g_mvm, 20);

    char buf[256];
    dump(&g_med, buf, sizeof(buf));
    ok_str(buf, "ABC", "&> and &-n resolve against the running macro");

    /* ux: with it set, deletions are neither stacked nor restorable. */
    const char *src[] = { "one", "two" };
    load_lines(&g_med, src, 2);
    ev("ux=1");
    g_checks++;
    if (!g_med.no_kill_stack) {
        printf("  FAIL: ux=1 did not reach the editor\n");
        g_fail++;
    }
    editor_cut(&g_med);                 /* cuts "one" */
    dump(&g_med, buf, sizeof(buf));
    ok_str(buf, "two", "cut still removes the line");
    editor_uncut(&g_med);               /* nothing was stacked */
    dump(&g_med, buf, sizeof(buf));
    ok_str(buf, "two", "ux kept the cut text off the stack");

    /* With ux clear the cut/uncut round trip restores the text. */
    ev("ux=0");
    load_lines(&g_med, src, 2);
    editor_cut(&g_med);                 /* cuts "one" */
    dump(&g_med, buf, sizeof(buf));
    ok_str(buf, "two", "cut removed the line");
    editor_uncut(&g_med);
    dump(&g_med, buf, sizeof(buf));
    ok_str(buf, "one\ntwo", "with ux clear the text stack works again");

    /* ht drives the shared tab width. */
    ev("ht=4");
    ok_int(strutil_tab_width(), 4, "ht sets the tab column count");
    ev("ht=8");

    editor_free(&g_med);
}

/* ---------------- allocation failures ---------------- */

/* A failed allocation used to be swallowed by the reserve helpers, and
 * the caller then wrote past the buffer. These check the two things
 * that matter now: the buffer is left exactly as it was, and the
 * failure is visible. */
static void test_alloc_failure(void)
{
    printf("allocation failures\n");
    Editor ed;
    editor_init(&ed);
    char buf[512];

    /* Exactly 16 bytes, so the line's capacity is full and the next
     * insertion has to grow it. */
    const char *src[] = { "0123456789abcdef", "second" };
    load_lines(&ed, src, 2);
    editor_clear_alloc_failed();

    /* Typing a character. */
    TextBuffer *t = editor_active(&ed);
    t->cur_col = 3;
    editor_test_alloc_fail_in(0);
    editor_insert_codepoint(&ed, 'X');
    editor_test_alloc_fail_in(-1);
    dump(&ed, buf, sizeof(buf));
    ok_str(buf, "0123456789abcdef\nsecond", "a failed insert changes nothing");
    ok_int((long)editor_active(&ed)->cur_col, 3, "the cursor did not move");
    ok_int(editor_active(&ed)->modified, 0, "the text is not marked modified");
    ok_int(editor_alloc_failed(), 1, "the failure is reported");
    editor_clear_alloc_failed();

    /* The same insertion succeeds once allocation works again. */
    editor_insert_codepoint(&ed, 'X');
    dump(&ed, buf, sizeof(buf));
    ok_str(buf, "012X3456789abcdef\nsecond", "the retry goes through");
    ok_int(editor_alloc_failed(), 0, "no failure was flagged");

    /* Overwrite mode must not delete the character it cannot replace. */
    load_lines(&ed, src, 2);
    ed.insert_mode = 0;
    editor_active(&ed)->cur_col = 3;
    editor_test_alloc_fail_in(0);
    editor_insert_codepoint(&ed, 'X');
    editor_test_alloc_fail_in(-1);
    dump(&ed, buf, sizeof(buf));
    ok_str(buf, "0123456789abcdef\nsecond",
           "a failed overwrite keeps the old character");
    ok_int(editor_alloc_failed(), 1, "the failed overwrite is reported");
    editor_clear_alloc_failed();
    ed.insert_mode = 1;

    /* Splitting a line copies the tail before cutting it. */
    load_lines(&ed, src, 2);
    editor_active(&ed)->cur_col = 4;
    editor_test_alloc_fail_in(0);
    editor_insert_newline(&ed, 0);
    editor_test_alloc_fail_in(-1);
    dump(&ed, buf, sizeof(buf));
    ok_str(buf, "0123456789abcdef\nsecond",
           "a failed line split keeps the tail");
    ok_int((long)editor_active(&ed)->cur_line, 0, "the cursor stayed on the line");
    ok_int(editor_alloc_failed(), 1, "the failed split is reported");
    editor_clear_alloc_failed();

    editor_free(&ed);

    /* larr_insert reports failure in either of its two allocations and
     * leaves no half-built line behind. */
    LineArray a;
    larr_init(&a);
    editor_test_alloc_fail_in(0);          /* the array itself */
    ok_int(larr_insert(&a, 0, "abc", 3), 0, "larr_insert reports the failure");
    editor_test_alloc_fail_in(-1);
    ok_int((long)a.count, 0, "no line was added");
    editor_clear_alloc_failed();

    editor_test_alloc_fail_in(1);          /* the line body */
    ok_int(larr_insert(&a, 0, "abc", 3), 0, "a failed line body is reported");
    editor_test_alloc_fail_in(-1);
    ok_int((long)a.count, 0, "the array is untouched");
    editor_clear_alloc_failed();

    ok_int(larr_insert(&a, 0, "abc", 3), 1, "insertion works again");
    ok_int((long)a.count, 1, "the line is there");
    larr_free(&a);
}

/* ---------------- per-file tab width ---------------- */

/* The column arithmetic has one tab width, so what matters is that it
 * always follows the text being looked at. */
static void test_tab_width(void)
{
    printf("per-file tab width\n");
    Editor ed;
    editor_init(&ed);

    const char *src[] = { "\tx" };
    load_lines(&ed, src, 1);
    TextBuffer *a = editor_active(&ed);
    a->tab_width = 8;
    a = editor_active(&ed);
    ok_int((long)utf8_byte_to_col(&a->buf.lines[0], 1), 8,
           "a tab reaches the 8-column stop");
    ok_int((long)line_display_width(&a->buf.lines[0]), 9, "and the line is 9 wide");

    a->tab_width = 4;
    a = editor_active(&ed);
    ok_int((long)utf8_byte_to_col(&a->buf.lines[0], 1), 4,
           "the same line measures 4 with a 4-column tab");
    ok_int((long)utf8_col_to_byte(&a->buf.lines[0], 4), 1,
           "the reverse mapping follows too");

    /* A second text keeps its own width, and switching to it switches
     * the arithmetic. */
    int slot = editor_alloc_text(&ed);
    ok(slot > 0, "a second text opened");
    editor_switch_text(&ed, slot);
    TextBuffer *b = editor_active(&ed);
    ok_int(b->tab_width, 8, "a new text starts at the editor default");
    load_lines(&ed, src, 1);
    b = editor_active(&ed);
    ok_int((long)utf8_byte_to_col(&b->buf.lines[0], 1), 8,
           "the second text still measures tabs as 8");

    editor_switch_text(&ed, 0);
    a = editor_active(&ed);
    ok_int(a->tab_width, 4, "the first text kept its own width");
    ok_int((long)utf8_byte_to_col(&a->buf.lines[0], 1), 4,
           "and switching back switches the arithmetic back");

    /* Drawing the other pane borrows the width and must not keep it. */
    text_apply_tab_width(b);
    ok_int(strutil_tab_width(), 8, "the other pane's width applies while drawing");
    (void)editor_active(&ed);
    ok_int(strutil_tab_width(), 4, "and the focused text takes it back");

    editor_free(&ed);
}

/* ---------------- file state: stamps, locks, history ---------------- */

static void write_file(const char *path, const char *text)
{
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fputs(text, f);
    fclose(f);
}

static void test_fileinfo(void)
{
    printf("file state\n");

    const char *dir = getenv("VZ_TEST_DIR");
    if (!dir) dir = ".";
    char data[512], hist[512], lock[512];
    snprintf(data, sizeof(data), "%s/vz_fileinfo_test.txt", dir);
    snprintf(hist, sizeof(hist), "%s/vz_history_test", dir);
    snprintf(lock, sizeof(lock), "%s/.vz_fileinfo_test.txt.vzlock", dir);
    remove(data);
    remove(hist);
    remove(lock);

    /* --- disk stamps --- */
    write_file(data, "one\ntwo\n");

    TextBuffer t;
    memset(&t, 0, sizeof(t));
    snprintf(t.filename, sizeof(t.filename), "%s", data);
    t.has_filename = 1;

    ok_int(fileinfo_changed(&t), 0, "without a stamp nothing looks changed");
    fileinfo_stamp(&t);
    ok_int(t.have_stamp, 1, "the file was stamped");
    ok_int(fileinfo_changed(&t), 0, "an untouched file matches its stamp");

    /* A rewrite of a different length is caught whatever the clock did. */
    write_file(data, "one\ntwo\nthree\n");
    ok_int(fileinfo_changed(&t), 1, "an outside rewrite is spotted");
    fileinfo_stamp(&t);
    ok_int(fileinfo_changed(&t), 0, "re-stamping settles it again");

    /* A rewrite of the same length is caught by the timestamp. (Within
     * one clock tick neither half can see it - that is why the check is
     * a warning before overwriting and not a guarantee.) */
    write_file(data, "ONE\nTWO\nTHREE\n");
    struct utimbuf ub;
    ub.actime = ub.modtime = (time_t)(t.disk_mtime - 3600);
    ok_int(utime(data, &ub), 0, "the timestamp was moved back");
    ok_int(fileinfo_changed(&t), 1, "a same-size rewrite is spotted too");

    remove(data);
    ok_int(fileinfo_changed(&t), 1, "a deleted file counts as changed");
    write_file(data, "one\ntwo\n");

    /* --- advisory lock --- */
    TextBuffer a, b;
    memset(&a, 0, sizeof(a));
    memset(&b, 0, sizeof(b));
    char owner[128];

    ok_int(filelock_acquire(&a, data, owner, sizeof(owner)), 1, "the lock is taken");
    ok(a.lock_path[0] != 0, "the holder remembers its lock file");
    ok_int(filelock_acquire(&b, data, owner, sizeof(owner)), 0,
           "a second buffer is refused");
    ok(strstr(owner, "vzwin") != NULL, "and is told who holds it");
    ok_int(b.lock_path[0], 0, "the loser holds no lock");

    filelock_release(&a);
    ok_int(a.lock_path[0], 0, "releasing clears it");
    ok_int(filelock_acquire(&b, data, owner, sizeof(owner)), 1,
           "the lock can then be taken");
    filelock_release(&b);
    filelock_release(&b);   /* releasing twice must be harmless */

    /* A lock left behind by an editor that crashed can be taken over. */
    ok_int(filelock_acquire(&a, data, owner, sizeof(owner)), 1, "a lock is held");
    a.lock_path[0] = 0;     /* as if that process had gone away */
    ok_int(filelock_acquire(&b, data, owner, sizeof(owner)), 0,
           "the stale lock still blocks");
    ok_int(filelock_take_over(&b, data), 1, "it can be taken over");
    ok(b.lock_path[0] != 0, "and is then held here");
    filelock_release(&b);

    /* --- history --- */
    history_set_path(hist);
    ok_int(history_count(), 0, "the history starts empty");

    history_record("/tmp/alpha.c", 10, 3, 4);
    history_record("/tmp/beta.c", 20, 0, 8);
    ok_int(history_count(), 2, "two files recorded");
    ok_str(history_path_at(0), "/tmp/beta.c", "the newest comes first");

    size_t line = 0, col = 0;
    int tabw = 0;
    ok_int(history_lookup("/tmp/alpha.c", &line, &col, &tabw), 1, "a lookup hits");
    ok_int((long)line, 10, "the line came back");
    ok_int((long)col, 3, "the column came back");
    ok_int(tabw, 4, "so did the tab width");
    ok_int(history_lookup("/tmp/gamma.c", NULL, NULL, NULL), 0,
           "an unknown file misses");

    /* Re-recording moves the entry rather than duplicating it. */
    history_record("/tmp/alpha.c", 99, 1, 2);
    ok_int(history_count(), 2, "no duplicate was added");
    ok_str(history_path_at(0), "/tmp/alpha.c", "it moved to the front");
    history_lookup("/tmp/alpha.c", &line, NULL, NULL);
    ok_int((long)line, 99, "with the new position");

    /* It survives a round trip through the file. */
    history_save();
    history_set_path(hist);
    ok_int(history_count(), 2, "the saved history reloads");
    ok_str(history_path_at(0), "/tmp/alpha.c", "in the same order");
    line = col = 0; tabw = 0;
    history_lookup("/tmp/beta.c", &line, &col, &tabw);
    ok_int((long)line, 20, "with the positions intact");
    ok_int(tabw, 8, "and the tab width");

    history_set_path(NULL);
    remove(data);
    remove(hist);
    remove(lock);
}

/* ---------------- encodings ---------------- */

/* Detection is pure byte logic and runs anywhere; the conversion goes
 * through the platform backend (Windows code pages, or iconv), so this
 * exercises that too. */
static void test_encoding(void)
{
    printf("encodings\n");

    /* "\u65e5\u672c\u8a9e" in each encoding, written as bytes so the test does not
     * depend on the encoding of this source file. */
    static const unsigned char sjis[]  = { 0x93,0xfa, 0x96,0x7b, 0x8c,0xea };
    static const unsigned char eucjp[] = { 0xc6,0xfc, 0xcb,0xdc, 0xb8,0xec };
    static const unsigned char utf8[]  = { 0xe6,0x97,0xa5, 0xe6,0x9c,0xac,
                                           0xe8,0xaa,0x9e };
    static const unsigned char utf8bom[] = { 0xef,0xbb,0xbf, 'a' };
    static const unsigned char u16le[] = { 0xff,0xfe, 'a',0 };
    static const unsigned char u16be[] = { 0xfe,0xff, 0,'a' };
    /* ISO-2022-JP: ESC $ B ... ESC ( B */
    static const unsigned char jis[] = { 0x1b,'$','B', 0x46,0x7c, 0x1b,'(','B' };

    ok_int(encoding_detect(utf8bom, sizeof(utf8bom)), ENC_UTF8_BOM, "UTF-8 BOM");
    ok_int(encoding_detect(u16le, sizeof(u16le)), ENC_UTF16LE, "UTF-16LE BOM");
    ok_int(encoding_detect(u16be, sizeof(u16be)), ENC_UTF16BE, "UTF-16BE BOM");
    ok_int(encoding_detect(jis, sizeof(jis)), ENC_JIS, "ISO-2022-JP escapes");
    ok_int(encoding_detect(utf8, sizeof(utf8)), ENC_UTF8, "valid UTF-8");
    ok_int(encoding_detect((const unsigned char *)"plain ascii", 11), ENC_UTF8,
           "ASCII reads as UTF-8");

    /* The two that overlap. Both byte strings parse as either encoding,
     * so this is the case the half-width-katakana rule decides. */
    ok_int(encoding_detect(sjis, sizeof(sjis)), ENC_SJIS, "Shift-JIS");
    ok_int(encoding_detect(eucjp, sizeof(eucjp)), ENC_EUCJP, "EUC-JP");

    /* Round trips through the platform converter. */
    struct { const unsigned char *raw; size_t len; Encoding enc; const char *what; }
    cases[] = {
        { sjis,  sizeof(sjis),  ENC_SJIS,  "Shift-JIS" },
        { eucjp, sizeof(eucjp), ENC_EUCJP, "EUC-JP" },
        { jis,   sizeof(jis),   ENC_JIS,   "ISO-2022-JP" },
        { utf8,  sizeof(utf8),  ENC_UTF8,  "UTF-8" },
        { u16le, sizeof(u16le), ENC_UTF16LE, "UTF-16LE" },
        { u16be, sizeof(u16be), ENC_UTF16BE, "UTF-16BE" },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        size_t bom = encoding_bom_size(cases[i].raw, cases[i].len, cases[i].enc);
        size_t u8len = 0;
        char *u8 = encoding_to_utf8(cases[i].raw + bom, cases[i].len - bom,
                                    cases[i].enc, &u8len);
        char what[64];
        snprintf(what, sizeof(what), "%s decodes", cases[i].what);
        ok(u8 != NULL, what);
        if (!u8) continue;

        size_t backlen = 0;
        unsigned char *back = encoding_from_utf8(u8, u8len, cases[i].enc, &backlen);
        snprintf(what, sizeof(what), "%s comes back byte for byte", cases[i].what);
        ok(back != NULL && backlen == cases[i].len &&
           memcmp(back, cases[i].raw, backlen) == 0, what);
        free(back);
        free(u8);
    }

    /* The three Japanese encodings must all decode to the same text. */
    size_t la = 0, lb = 0;
    char *a = encoding_to_utf8(sjis, sizeof(sjis), ENC_SJIS, &la);
    char *b = encoding_to_utf8(eucjp, sizeof(eucjp), ENC_EUCJP, &lb);
    ok(a && b && la == lb && memcmp(a, b, la) == 0,
       "Shift-JIS and EUC-JP decode to the same characters");
    ok(a && la == sizeof(utf8) && memcmp(a, utf8, la) == 0,
       "and that text is the expected UTF-8");
    free(a);
    free(b);

    /* Names, both ways. */
    Encoding e;
    ok(encoding_from_name("euc-jp", &e) && e == ENC_EUCJP, "name -> EUC-JP");
    ok(encoding_from_name("CP932", &e) && e == ENC_SJIS, "name -> Shift-JIS");
    ok(!encoding_from_name("klingon", &e), "an unknown name is refused");
    ok_str(encoding_name(ENC_JIS), "ISO-2022-JP", "ISO-2022-JP has a name");
}

int main(void)
{
    test_regex();
    test_utf8();
    test_editing();
    test_blocks();
    test_rect_block();
    test_search_replace();
    test_multifile();
    test_marks_and_misc();
    test_macro_expr();
    test_macro_commands();
    test_macro_relative();
    test_alloc_failure();
    test_tab_width();
    test_fileinfo();
    test_encoding();

    printf("\n%d checks, %d failure(s)\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
