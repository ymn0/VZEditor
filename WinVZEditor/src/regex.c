/*
 * regex.c - backtracking regular-expression engine over UTF-8.
 * See regex.h for the supported syntax.
 *
 * The pattern is parsed into a small tree; matching is a recursive
 * backtracking walk that carries an explicit continuation list, so
 * quantifiers can retry alternatives without the tree needing to know
 * what follows it. Repetition of an expression that can match nothing
 * (e.g. "(a*)*") is made safe by remembering the position the loop was
 * entered at and refusing to re-enter it at the same position.
 */
#include "regex.h"
#include "editor.h" /* utf8_decode / utf8_encode */

#include <stdlib.h>
#include <string.h>

/* Guard against pathological backtracking locking up the editor. */
#define REGEX_MAX_STEPS 2000000

typedef enum {
    N_CHAR, N_ANY, N_CLASS, N_BOL, N_EOL, N_EMPTY,
    N_CAT, N_ALT, N_STAR, N_QUEST,
    N_GSTART, N_GEND
} NodeType;

typedef struct { int lo, hi; } ClassRange;

typedef struct Node {
    NodeType t;
    int cp;                 /* N_CHAR */
    struct Node *a, *b;     /* children */
    ClassRange *ranges;     /* N_CLASS */
    int nranges;
    int negate;
    int group;              /* N_GSTART / N_GEND */
} Node;

struct Regex {
    Node *root;
    Node **pool;
    int npool, poolcap;
    int ngroups;
    int icase;
};

/* ---------------- helpers ---------------- */

static int fold(int cp, int icase)
{
    if (!icase) return cp;
    if (cp >= 'A' && cp <= 'Z') return cp - 'A' + 'a';
    if (cp >= 0xFF21 && cp <= 0xFF3A) return cp - 0xFF21 + 0xFF41; /* fullwidth */
    return cp;
}

static Node *node_new(Regex *re, NodeType t)
{
    if (re->npool >= re->poolcap) {
        int ncap = re->poolcap ? re->poolcap * 2 : 32;
        Node **np = (Node **)realloc(re->pool, (size_t)ncap * sizeof(Node *));
        if (!np) return NULL;
        re->pool = np;
        re->poolcap = ncap;
    }
    Node *n = (Node *)calloc(1, sizeof(Node));
    if (!n) return NULL;
    n->t = t;
    re->pool[re->npool++] = n;
    return n;
}

/* ---------------- parser ---------------- */

typedef struct {
    const char *p;
    size_t len, pos;
    Regex *re;
    int err;
} Parser;

static int pk_peek(Parser *P, int *cp)
{
    if (P->pos >= P->len) { *cp = -1; return 0; }
    return utf8_decode(P->p, P->len, P->pos, cp);
}

static int pk_get(Parser *P, int *cp)
{
    int n = pk_peek(P, cp);
    P->pos += (size_t)n;
    return n;
}

static Node *p_alt(Parser *P);

static void class_add(Node *n, int lo, int hi)
{
    ClassRange *r = (ClassRange *)realloc(n->ranges,
                                          (size_t)(n->nranges + 1) * sizeof(ClassRange));
    if (!r) return;
    n->ranges = r;
    n->ranges[n->nranges].lo = lo;
    n->ranges[n->nranges].hi = hi;
    n->nranges++;
}

/* Adds the ranges for one of the \d \w \s shorthands. */
static void class_add_shorthand(Node *n, int what)
{
    switch (what) {
    case 'd':
        class_add(n, '0', '9');
        break;
    case 'w':
        class_add(n, '0', '9');
        class_add(n, 'A', 'Z');
        class_add(n, 'a', 'z');
        class_add(n, '_', '_');
        class_add(n, 0x3040, 0x30FF); /* kana */
        class_add(n, 0x4E00, 0x9FFF); /* CJK ideographs */
        break;
    case 's':
        class_add(n, ' ', ' ');
        class_add(n, '\t', '\t');
        class_add(n, '\r', '\r');
        class_add(n, '\n', '\n');
        break;
    default:
        break;
    }
}

/* Parses the escape after a backslash. Returns 1 if it produced a
 * class node (*out), 0 if it produced a literal codepoint (*cp_out). */
static int p_escape(Parser *P, int *cp_out, Node **out)
{
    int c;
    if (!pk_get(P, &c)) { P->err = 1; *cp_out = '\\'; return 0; }
    switch (c) {
    case 'n': *cp_out = '\n'; return 0;
    case 't': *cp_out = '\t'; return 0;
    case 'r': *cp_out = '\r'; return 0;
    case 'd': case 'w': case 's':
    case 'D': case 'W': case 'S': {
        Node *n = node_new(P->re, N_CLASS);
        if (!n) { P->err = 1; *cp_out = c; return 0; }
        int lower = (c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c;
        n->negate = (c >= 'A' && c <= 'Z');
        class_add_shorthand(n, lower);
        *out = n;
        return 1;
    }
    default:
        *cp_out = c;
        return 0;
    }
}

static Node *p_class(Parser *P)
{
    Node *n = node_new(P->re, N_CLASS);
    if (!n) { P->err = 1; return NULL; }
    int c;
    if (pk_peek(P, &c) && c == '^') { pk_get(P, &c); n->negate = 1; }
    int first = 1;
    for (;;) {
        if (!pk_peek(P, &c)) { P->err = 1; return n; }
        if (c == ']' && !first) { pk_get(P, &c); break; }
        first = 0;
        pk_get(P, &c);
        if (c == '\\') {
            int lit;
            Node *sub = NULL;
            if (p_escape(P, &lit, &sub)) {
                /* Merge a shorthand class into this one. A negated
                 * shorthand inside a class is treated as its positive
                 * ranges; mixing negations inside a class is ambiguous
                 * and not worth supporting here. */
                for (int i = 0; i < sub->nranges; i++)
                    class_add(n, sub->ranges[i].lo, sub->ranges[i].hi);
                continue;
            }
            c = lit;
        }
        int lo = c;
        int nx;
        if (pk_peek(P, &nx) && nx == '-') {
            size_t save = P->pos;
            pk_get(P, &nx);
            int hi;
            if (pk_peek(P, &hi) && hi != ']') {
                pk_get(P, &hi);
                if (hi == '\\') {
                    int lit;
                    Node *sub = NULL;
                    if (!p_escape(P, &lit, &sub)) hi = lit;
                }
                class_add(n, lo, hi);
                continue;
            }
            P->pos = save; /* a trailing '-' is a literal */
        }
        class_add(n, lo, lo);
    }
    return n;
}

static Node *p_atom(Parser *P)
{
    int c;
    if (!pk_peek(P, &c)) return node_new(P->re, N_EMPTY);

    if (c == '(') {
        pk_get(P, &c);
        int g = -1;
        if (P->re->ngroups + 1 < REGEX_MAX_GROUPS) g = ++P->re->ngroups;
        Node *body = p_alt(P);
        if (!pk_peek(P, &c) || c != ')') { P->err = 1; }
        else pk_get(P, &c);
        if (g < 0) return body;
        Node *gs = node_new(P->re, N_GSTART);
        Node *ge = node_new(P->re, N_GEND);
        Node *c1 = node_new(P->re, N_CAT);
        Node *c2 = node_new(P->re, N_CAT);
        if (!gs || !ge || !c1 || !c2) { P->err = 1; return body; }
        gs->group = ge->group = g;
        c1->a = body; c1->b = ge;
        c2->a = gs;   c2->b = c1;
        return c2;
    }
    if (c == '[') { pk_get(P, &c); return p_class(P); }
    if (c == '.') { pk_get(P, &c); return node_new(P->re, N_ANY); }
    if (c == '^') { pk_get(P, &c); return node_new(P->re, N_BOL); }
    if (c == '$') { pk_get(P, &c); return node_new(P->re, N_EOL); }
    if (c == '\\') {
        pk_get(P, &c);
        int lit;
        Node *sub = NULL;
        if (p_escape(P, &lit, &sub)) return sub;
        Node *n = node_new(P->re, N_CHAR);
        if (!n) { P->err = 1; return NULL; }
        n->cp = fold(lit, P->re->icase);
        return n;
    }
    pk_get(P, &c);
    Node *n = node_new(P->re, N_CHAR);
    if (!n) { P->err = 1; return NULL; }
    n->cp = fold(c, P->re->icase);
    return n;
}

static Node *p_repeat(Parser *P)
{
    Node *a = p_atom(P);
    for (;;) {
        int c;
        if (!pk_peek(P, &c)) break;
        if (c == '*') {
            pk_get(P, &c);
            Node *s = node_new(P->re, N_STAR);
            if (!s) { P->err = 1; break; }
            s->a = a;
            a = s;
        } else if (c == '+') {
            pk_get(P, &c);
            /* X+ is X followed by X* - the child node is shared, which
             * is safe because matching never mutates the tree and the
             * pool frees each node exactly once. */
            Node *s = node_new(P->re, N_STAR);
            Node *cat = node_new(P->re, N_CAT);
            if (!s || !cat) { P->err = 1; break; }
            s->a = a;
            cat->a = a;
            cat->b = s;
            a = cat;
        } else if (c == '?') {
            pk_get(P, &c);
            Node *q = node_new(P->re, N_QUEST);
            if (!q) { P->err = 1; break; }
            q->a = a;
            a = q;
        } else {
            break;
        }
    }
    return a;
}

static Node *p_cat(Parser *P)
{
    Node *left = NULL;
    for (;;) {
        int c;
        if (!pk_peek(P, &c)) break;
        if (c == '|' || c == ')') break;
        Node *r = p_repeat(P);
        if (!r) break;
        if (!left) {
            left = r;
        } else {
            Node *cat = node_new(P->re, N_CAT);
            if (!cat) { P->err = 1; break; }
            cat->a = left;
            cat->b = r;
            left = cat;
        }
        if (P->err) break;
    }
    if (!left) left = node_new(P->re, N_EMPTY);
    return left;
}

static Node *p_alt(Parser *P)
{
    Node *left = p_cat(P);
    for (;;) {
        int c;
        if (!pk_peek(P, &c) || c != '|') break;
        pk_get(P, &c);
        Node *right = p_cat(P);
        Node *alt = node_new(P->re, N_ALT);
        if (!alt) { P->err = 1; break; }
        alt->a = left;
        alt->b = right;
        left = alt;
    }
    return left;
}

Regex *regex_compile(const char *pat, size_t patlen, int icase)
{
    Regex *re = (Regex *)calloc(1, sizeof(Regex));
    if (!re) return NULL;
    re->icase = icase;

    Parser P;
    P.p = pat;
    P.len = patlen;
    P.pos = 0;
    P.re = re;
    P.err = 0;

    re->root = p_alt(&P);
    if (P.err || !re->root || P.pos != patlen) {
        regex_free(re);
        return NULL;
    }
    return re;
}

void regex_free(Regex *re)
{
    if (!re) return;
    for (int i = 0; i < re->npool; i++) {
        free(re->pool[i]->ranges);
        free(re->pool[i]);
    }
    free(re->pool);
    free(re);
}

/* ---------------- matcher ---------------- */

typedef struct Cont {
    const Node *n;
    struct Cont *next;
    size_t loop_pos;
    int is_loop;
} Cont;

typedef struct {
    const Regex *re;
    const char *s;
    size_t len;
    RegexMatch *m;
    long steps;
} MCtx;

static int m_node(MCtx *c, const Node *n, Cont *k, size_t pos, size_t *end);

static int m_cont(MCtx *c, Cont *k, size_t pos, size_t *end)
{
    if (!k) { *end = pos; return 1; }
    /* A repetition whose body matched nothing must not loop again. */
    if (k->is_loop && pos == k->loop_pos) return m_cont(c, k->next, pos, end);
    return m_node(c, k->n, k->next, pos, end);
}

static int class_match(const Node *n, int cp, int icase)
{
    int hit = 0;
    for (int i = 0; i < n->nranges; i++) {
        int lo = n->ranges[i].lo, hi = n->ranges[i].hi;
        if (cp >= lo && cp <= hi) { hit = 1; break; }
        if (icase) {
            int f = fold(cp, 1);
            int flo = fold(lo, 1), fhi = fold(hi, 1);
            if (f >= flo && f <= fhi) { hit = 1; break; }
        }
    }
    return n->negate ? !hit : hit;
}

static int m_node(MCtx *c, const Node *n, Cont *k, size_t pos, size_t *end)
{
    if (++c->steps > REGEX_MAX_STEPS) return 0;
    if (!n) return m_cont(c, k, pos, end);

    switch (n->t) {
    case N_EMPTY:
        return m_cont(c, k, pos, end);

    case N_BOL:
        if (pos != 0) return 0;
        return m_cont(c, k, pos, end);

    case N_EOL:
        if (pos != c->len) return 0;
        return m_cont(c, k, pos, end);

    case N_CHAR: {
        if (pos >= c->len) return 0;
        int cp;
        int adv = utf8_decode(c->s, c->len, pos, &cp);
        if (adv <= 0) return 0;
        if (fold(cp, c->re->icase) != n->cp) return 0;
        return m_cont(c, k, pos + (size_t)adv, end);
    }

    case N_ANY: {
        if (pos >= c->len) return 0;
        int cp;
        int adv = utf8_decode(c->s, c->len, pos, &cp);
        if (adv <= 0) return 0;
        return m_cont(c, k, pos + (size_t)adv, end);
    }

    case N_CLASS: {
        if (pos >= c->len) return 0;
        int cp;
        int adv = utf8_decode(c->s, c->len, pos, &cp);
        if (adv <= 0) return 0;
        if (!class_match(n, cp, c->re->icase)) return 0;
        return m_cont(c, k, pos + (size_t)adv, end);
    }

    case N_CAT: {
        Cont kk;
        kk.n = n->b;
        kk.next = k;
        kk.is_loop = 0;
        kk.loop_pos = 0;
        return m_node(c, n->a, &kk, pos, end);
    }

    case N_ALT:
        if (m_node(c, n->a, k, pos, end)) return 1;
        return m_node(c, n->b, k, pos, end);

    case N_STAR: {
        Cont kk;
        kk.n = n;
        kk.next = k;
        kk.is_loop = 1;
        kk.loop_pos = pos;
        if (m_node(c, n->a, &kk, pos, end)) return 1; /* greedy */
        return m_cont(c, k, pos, end);
    }

    case N_QUEST:
        if (m_node(c, n->a, k, pos, end)) return 1;
        return m_cont(c, k, pos, end);

    case N_GSTART: {
        size_t old = c->m->start[n->group];
        int oldset = c->m->set[n->group];
        c->m->start[n->group] = pos;
        if (m_cont(c, k, pos, end)) return 1;
        c->m->start[n->group] = old;
        c->m->set[n->group] = oldset;
        return 0;
    }

    case N_GEND: {
        size_t old = c->m->end[n->group];
        int oldset = c->m->set[n->group];
        c->m->end[n->group] = pos;
        c->m->set[n->group] = 1;
        if (m_cont(c, k, pos, end)) return 1;
        c->m->end[n->group] = old;
        c->m->set[n->group] = oldset;
        return 0;
    }
    }
    return 0;
}

static void match_reset(RegexMatch *m, int ngroups)
{
    memset(m, 0, sizeof(*m));
    m->ngroups = ngroups;
}

int regex_match_at(const Regex *re, const char *s, size_t len, size_t at,
                   RegexMatch *m)
{
    if (!re) return 0;
    RegexMatch local;
    if (!m) m = &local;
    match_reset(m, re->ngroups);

    MCtx c;
    c.re = re;
    c.s = s;
    c.len = len;
    c.m = m;
    c.steps = 0;

    size_t end;
    if (!m_node(&c, re->root, NULL, at, &end)) return 0;
    m->start[0] = at;
    m->end[0] = end;
    m->set[0] = 1;
    return 1;
}

int regex_search(const Regex *re, const char *s, size_t len, size_t from,
                 RegexMatch *m)
{
    if (!re) return 0;
    if (from > len) return 0;
    /* Only start at character boundaries. */
    while (from < len && ((unsigned char)s[from] & 0xC0) == 0x80) from++;

    for (size_t at = from;; ) {
        if (regex_match_at(re, s, len, at, m)) return 1;
        if (at >= len) break;
        at = utf8_next(s, len, at);
    }
    return 0;
}

size_t regex_expand(const char *tmpl, size_t tmpllen, const char *s,
                    const RegexMatch *m, char *out, size_t outcap)
{
    size_t o = 0;
    for (size_t i = 0; i < tmpllen; i++) {
        char ch = tmpl[i];
        if (ch == '\\' && i + 1 < tmpllen) {
            char nx = tmpl[i + 1];
            if (nx >= '0' && nx <= '9') {
                int g = nx - '0';
                i++;
                if (g < REGEX_MAX_GROUPS && (g == 0 || m->set[g])) {
                    size_t gs = m->start[g], ge = m->end[g];
                    if (ge >= gs) {
                        size_t n = ge - gs;
                        if (o + n > outcap) n = (outcap > o) ? outcap - o : 0;
                        memcpy(out + o, s + gs, n);
                        o += n;
                    }
                }
                continue;
            }
            if (nx == 'n' || nx == 't' || nx == '\\') {
                i++;
                if (o < outcap) out[o++] = (nx == 'n') ? '\n' : (nx == 't') ? '\t' : '\\';
                continue;
            }
        }
        if (o < outcap) out[o++] = ch;
    }
    return o;
}
