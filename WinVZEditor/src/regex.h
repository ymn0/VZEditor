/*
 * regex.h - small backtracking regular-expression engine over UTF-8.
 *
 * The original VZ gained regular-expression search by loading the
 * VWX.COM TSR and turning on the RX switch (Manual 10.4); the syntax
 * itself was not spelled out in the manual, so this port implements a
 * conventional subset:
 *
 *     .          any character
 *     *  +  ?    greedy repetition of the preceding item
 *     [abc]      character class, ranges (a-z) and negation ([^abc])
 *     ^  $       start / end of line
 *     |          alternation
 *     ( )        grouping, and a numbered tag for the replacement string
 *     \d \w \s   digit / word / whitespace classes (\D \W \S negate)
 *     \n \t      newline / tab, \x for any other literal x
 *
 * Matching runs a codepoint at a time, so it works on Japanese text.
 * Replacement templates may reference tagged groups as \1..\9 (VZ's
 * "タグ付き正規表現"), with \0 standing for the whole match.
 */
#ifndef VZWIN_REGEX_H
#define VZWIN_REGEX_H

#include <stddef.h>

#define REGEX_MAX_GROUPS 10

typedef struct Regex Regex;

typedef struct {
    size_t start[REGEX_MAX_GROUPS];
    size_t end[REGEX_MAX_GROUPS];
    int set[REGEX_MAX_GROUPS];
    int ngroups;
} RegexMatch;

/* Compiles `pat`. Returns NULL on a syntax error. */
Regex *regex_compile(const char *pat, size_t patlen, int icase);
void regex_free(Regex *re);

/* Finds the leftmost match at or after `from` in s[0,len). Returns 1 and
 * fills `m` (group 0 is the whole match) on success. */
int regex_search(const Regex *re, const char *s, size_t len, size_t from,
                 RegexMatch *m);

/* Anchored match at exactly `at`. Returns 1 and fills `m` on success. */
int regex_match_at(const Regex *re, const char *s, size_t len, size_t at,
                   RegexMatch *m);

/* Expands a replacement template, resolving \0..\9 against `m` over the
 * subject `s`. Returns the number of bytes written (never more than
 * outcap). */
size_t regex_expand(const char *tmpl, size_t tmpllen, const char *s,
                    const RegexMatch *m, char *out, size_t outcap);

#endif /* VZWIN_REGEX_H */
