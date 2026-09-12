/*
 * mfunc.c - macro system functions (Manual 11.4) and the Ver1.6
 * extended functions (Manual 11.5).
 */
#include "macrovm.h"
#include "screen.h"
#include "input.h"
#include "prompt.h"
#include "command.h"
#include "filer.h"

#include "platform.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAXARGS 8

static unsigned short addr_of(short v) { return (unsigned short)v; }

static char *dptr(MacroVM *vm, short p)
{
    return (char *)&vm->data[addr_of(p) % MVM_DATA_SIZE];
}

/* Bytes left in the data area from p, so nothing can run off the end. */
static size_t droom(short p)
{
    unsigned a = addr_of(p) % MVM_DATA_SIZE;
    return MVM_DATA_SIZE - a - 1;
}

static void dset(MacroVM *vm, short p, const char *s)
{
    size_t room = droom(p);
    size_t n = strlen(s);
    if (n > room) n = room;
    memcpy(dptr(vm, p), s, n);
    dptr(vm, p)[n] = 0;
}

/* ---------------- printf-style formatting (Manual 11.4 &m) ----------- */

/* %[-][0][n][,][l]{d|u|x|c|s} */
static void mvm_format(MacroVM *vm, const char *fmt, const short *arg, int nargs,
                       char *out, size_t outcap)
{
    size_t o = 0;
    int ai = 0;
    for (const char *p = fmt; *p && o + 1 < outcap; p++) {
        if (*p != '%') { out[o++] = *p; continue; }
        p++;
        if (*p == '%') { out[o++] = '%'; continue; }

        int left = 0, zero = 0, width = 0, comma = 0, islong = 0;
        while (*p == '-' || *p == '0') {
            if (*p == '-') left = 1;
            else zero = 1;
            p++;
        }
        while (*p >= '0' && *p <= '9') { width = width * 10 + (*p - '0'); p++; }
        if (*p == ',') { comma = 1; p++; }
        if (*p == 'l') { islong = 1; p++; }

        char item[128];
        item[0] = 0;
        short v = (ai < nargs) ? arg[ai] : 0;

        switch (*p) {
        case 'd': {
            long lv = islong ? (long)(unsigned short)v : (long)v;
            snprintf(item, sizeof(item), "%ld", lv);
            break;
        }
        case 'u':
            snprintf(item, sizeof(item), "%u", (unsigned)(unsigned short)v);
            break;
        case 'x':
            snprintf(item, sizeof(item), "%X", (unsigned)(unsigned short)v);
            break;
        case 'c': {
            char enc[4];
            int n = utf8_encode(v, enc);
            memcpy(item, enc, (size_t)n);
            item[n] = 0;
            break;
        }
        case 's':
            snprintf(item, sizeof(item), "%s", dptr(vm, v));
            break;
        default:
            item[0] = *p;
            item[1] = 0;
            ai--;   /* not a conversion, so no argument was used */
            break;
        }
        ai++;

        if (comma) {
            /* Group the digits in threes. */
            char tmp[160];
            size_t n = strlen(item), t = 0;
            int lead = (item[0] == '-') ? 1 : 0;
            if (lead && t < sizeof(tmp)) tmp[t++] = '-';
            size_t digits = n - (size_t)lead;
            for (size_t i = 0; i < digits && t + 2 < sizeof(tmp); i++) {
                if (i && (digits - i) % 3 == 0) tmp[t++] = ',';
                tmp[t++] = item[(size_t)lead + i];
            }
            tmp[t] = 0;
            /* The separators can push the number past the field; the
             * caller's width is what decides, so it is cut here. */
            snprintf(item, sizeof(item), "%.*s", (int)sizeof(item) - 1, tmp);
        }

        size_t ilen = strlen(item);
        if (!left) {
            for (size_t i = ilen; i < (size_t)width && o + 1 < outcap; i++)
                out[o++] = zero ? '0' : ' ';
        }
        for (size_t i = 0; i < ilen && o + 1 < outcap; i++) out[o++] = item[i];
        if (left) {
            for (size_t i = ilen; i < (size_t)width && o + 1 < outcap; i++)
                out[o++] = ' ';
        }
    }
    out[o] = 0;
}

/* ---------------- helpers shared by several functions ---------------- */

/* Reads the number at the cursor, in the given base. */
static short read_number_at_cursor(MacroVM *vm, int base)
{
    TextBuffer *t = editor_active(vm->ed);
    Line *l = &t->buf.lines[t->cur_line];
    size_t p = t->cur_col;
    long v = 0;
    int any = 0;
    while (p < l->len) {
        int c = (unsigned char)l->text[p], d;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (base == 16 && c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else if (base == 16 && c >= 'A' && c <= 'F') d = c - 'A' + 10;
        else break;
        v = v * base + d;
        p++;
        any = 1;
    }
    return any ? (short)v : (short)-1;
}

/* Finds a character in a string, counting characters not bytes. */
static short str_find_char(const char *hay, int needle)
{
    size_t len = strlen(hay);
    size_t pos = 0;
    short idx = 0;
    while (pos < len) {
        int cp;
        int n = utf8_decode(hay, len, pos, &cp);
        if (n <= 0) break;
        if (cp == needle) return idx;
        pos += (size_t)n;
        idx++;
    }
    return -1;
}

/* The &Fg / &Fn pair walks the filer's selection. */
static int g_pool_cursor;

/* ---------------- basic system functions (&a .. &z) ---------------- */

static int basic_func(MacroVM *vm, int c, const char *s, size_t len, size_t *pos)
{
    Editor *ed = vm->ed;
    short a[MAXARGS];
    int na = 0;

    /* Read the argument list when there is one. */
    if (*pos < len && s[*pos] == '(') {
        (*pos)++;
        na = mvm_args(vm, s, len, pos, a, MAXARGS);
    }

    switch (c) {
    case 'a': {  /* Ask (Y/N) */
        char msg[256];
        snprintf(msg, sizeof(msg), "%s ? (Y/N) ", na ? dptr(vm, a[0]) : "");
        vm->r = (short)prompt_confirm(msg);
        return 1;
    }
    case 'b':    /* Beep */
        vz_beep(na ? (int)(a[0] * 1000 / 60) : 100);
        return 1;
    case 'c': {  /* Char input */
        KeyInput k;
        vm->r = input_next_key(&k) ? (short)k.ch : 0;
        return 1;
    }
    case 'd':    /* Display */
        vm->silent = 0;
        screen_render(ed);
        return 1;
    case 'e':    /* Extern: run the string as macro code */
        if (na) mvm_run(vm, dptr(vm, a[0]));
        return 1;
    case 'f':    /* Find char in string */
        vm->r = (na >= 2) ? str_find_char(dptr(vm, a[1]), a[0]) : -1;
        return 1;
    case 'g': {  /* Get string into pw */
        char title[128];
        snprintf(title, sizeof(title), "%s: ", na ? dptr(vm, a[0]) : "");
        char buf[256];
        /* &g(ttl[,wd][,str]) - the third argument seeds the input. */
        snprintf(buf, sizeof(buf), "%s", (na >= 3) ? dptr(vm, a[2]) : "");
        if (!prompt_line(title, buf, sizeof(buf), &hist_macro)) {
            vm->r = -1;
            return 1;
        }
        dset(vm, (short)MVM_OFF_WORK, buf);
        if (!buf[0]) { vm->r = -2; return 1; }
        char *end = NULL;
        long v = strtol(buf, &end, 10);
        vm->r = (end && *end == 0) ? (short)v : 0;
        return 1;
    }
    case 'h':    /* Hexa at the cursor */
        vm->r = read_number_at_cursor(vm, 16);
        return 1;
    case 'i':    /* Interrupt / machine code - see macrovm.h */
        editor_set_status(ed, "Macro: &i (interrupt) is not available in this port");
        vm->r = -1;
        return 1;
    case 'j':    /* Japanese FEP control - no FEP here */
        return 1;
    case 'k':    /* Keyin, without waiting */
        vm->r = 0;
        return 1;
    case 'l': {  /* Line in */
        char buf[256] = "";
        prompt_line("", buf, sizeof(buf), NULL);
        dset(vm, (short)MVM_OFF_WORK, buf);
        return 1;
    }
    case 'm': {  /* Message */
        char out[512];
        mvm_format(vm, na ? dptr(vm, a[0]) : "", a + 1, na - 1, out, sizeof(out));
        editor_set_status(ed, "%s", out);
        return 1;
    }
    case '?': {  /* printf to the cursor */
        char out[512];
        mvm_format(vm, na ? dptr(vm, a[0]) : "", a + 1, na - 1, out, sizeof(out));
        editor_insert_text(ed, out, strlen(out));
        return 1;
    }
    case 'n':    /* Numeric at the cursor */
        vm->r = read_number_at_cursor(vm, 10);
        return 1;
    case 'o': {  /* Output a character or command as input */
        if (na) {
            if (a[0] >= 256) mvm_command(vm, a[0] - 256, 0, 0);
            else {
                char enc[4];
                int n = utf8_encode(a[0], enc);
                input_inject_text(enc, (size_t)n);
            }
        }
        return 1;
    }
    case 'p': {  /* Pause: character or command code */
        KeyInput k;
        if (!input_next_key(&k)) { vm->r = 0; return 1; }
        int arg = 0;
        Command cmd = input_lookup_command(&k, &arg);
        if (cmd != CMD_NONE) vm->r = (short)(256 + (int)cmd);
        else vm->r = (short)k.ch;
        return 1;
    }
    case 'q':    /* Quit one nest level */
        vm->skip_nest = 1;
        return 1;
    case 'r':    /* Random */
        vm->rn = (short)(vm->rn * 25173 + 13849);
        vm->r = (short)(vm->rn & 0x7FFF);
        return 1;
    case 's':    /* Silent */
        vm->silent = 1;
        return 1;
    case 't':    /* Trace - no interactive tracer in this port */
        editor_set_status(ed, "Macro: &t (trace) is not available in this port");
        return 1;
    case 'u':    /* Upper */
        vm->r = (na && a[0] >= 'a' && a[0] <= 'z') ? (short)(a[0] - 'a' + 'A')
                                                   : (na ? a[0] : 0);
        return 1;
    case 'v':    /* Video: cursor on/off */
        return 1;
    case 'w':    /* Wait */
        if (na) vz_sleep_ms((int)(a[0] * 1000 / 60));
        return 1;
    case 'x': {  /* locate X */
        if (na) {
            TextBuffer *t = editor_active(ed);
            t->cur_col = utf8_col_to_byte(&t->buf.lines[t->cur_line],
                                          (size_t)(a[0] < 0 ? 0 : a[0]));
            t->want_col = (size_t)(a[0] < 0 ? 0 : a[0]);
        }
        return 1;
    }
    case 'y': {  /* locate Y */
        if (na) {
            TextBuffer *t = editor_active(ed);
            editor_goto_line(ed, t->top_line + (size_t)(a[0] < 0 ? 0 : a[0]));
        }
        return 1;
    }
    case 'z':    /* Load a macro file */
        vm->r = (short)(na ? mvm_load_file(vm, dptr(vm, a[0])) : -1);
        return 1;
    case '^':    /* Reset options */
        vm->silent = vm->nostack = vm->nomacro = 0;
        vm->ed->no_kill_stack = 0;
        return 1;
    default:
        break;
    }
    return 0;
}

/* ---------------- extended functions (&Aa) ---------------- */

/* Long integers live in the data area as four bytes, little endian. */
static long lget(MacroVM *vm, short p)
{
    unsigned char *d = (unsigned char *)dptr(vm, p);
    return (long)((unsigned long)d[0] | ((unsigned long)d[1] << 8) |
                  ((unsigned long)d[2] << 16) | ((unsigned long)d[3] << 24));
}

static void lput(MacroVM *vm, short p, long v)
{
    unsigned char *d = (unsigned char *)dptr(vm, p);
    if (droom(p) < 4) return;
    d[0] = (unsigned char)(v & 0xFF);
    d[1] = (unsigned char)((v >> 8) & 0xFF);
    d[2] = (unsigned char)((v >> 16) & 0xFF);
    d[3] = (unsigned char)((v >> 24) & 0xFF);
}

static int ext_func(MacroVM *vm, int grp, int fn, const char *s, size_t len,
                    size_t *pos)
{
    short a[MAXARGS];
    int na = 0;
    if (*pos < len && s[*pos] == '(') {
        (*pos)++;
        na = mvm_args(vm, s, len, pos, a, MAXARGS);
    }

    if (grp == 'S') {   /* string functions */
        switch (fn) {
        case 'm':  /* Memcpy(q,p,n) */
            if (na >= 3) {
                size_t n = (size_t)(unsigned short)a[2];
                if (n > droom(a[0])) n = droom(a[0]);
                if (n > droom(a[1])) n = droom(a[1]);
                memmove(dptr(vm, a[0]), dptr(vm, a[1]), n);
            }
            return 1;
        case 'c': { /* strCpy(q,p[,n]) */
            if (na >= 2) {
                const char *src = dptr(vm, a[1]);
                size_t n = strlen(src);
                if (na >= 3 && (size_t)(unsigned short)a[2] < n)
                    n = (size_t)(unsigned short)a[2];
                if (n > droom(a[0])) n = droom(a[0]);
                memmove(dptr(vm, a[0]), src, n);
                dptr(vm, a[0])[n] = 0;
                vm->r = (short)(a[0] + (short)n);
            }
            return 1;
        }
        case 'a': { /* strcat(q,p[,n]) */
            if (na >= 2) {
                char *dst = dptr(vm, a[0]);
                size_t have = strlen(dst);
                const char *src = dptr(vm, a[1]);
                size_t n = strlen(src);
                if (na >= 3 && (size_t)(unsigned short)a[2] < n)
                    n = (size_t)(unsigned short)a[2];
                size_t room = droom(a[0]);
                if (have + n > room) n = (room > have) ? room - have : 0;
                memmove(dst + have, src, n);
                dst[have + n] = 0;
                vm->r = (short)(a[0] + (short)(have + n));
            }
            return 1;
        }
        case 'x':  /* strcmp */
            vm->r = (na >= 2 && strcmp(dptr(vm, a[0]), dptr(vm, a[1])) == 0) ? 0 : 1;
            return 1;
        case 'i':  /* strIcmp */
            vm->r = (na >= 2 && vz_stricmp(dptr(vm, a[0]), dptr(vm, a[1])) == 0) ? 0 : 1;
            return 1;
        case 'f': { /* strchr */
            if (na >= 2) {
                short idx = str_find_char(dptr(vm, a[0]), a[1]);
                if (idx < 0) vm->r = 0;
                else {
                    /* Return a pointer, so convert the character index
                     * back to a byte offset. */
                    const char *p = dptr(vm, a[0]);
                    size_t bpos = 0;
                    for (short i = 0; i < idx; i++)
                        bpos = utf8_next(p, strlen(p), bpos);
                    vm->r = (short)(a[0] + (short)bpos);
                }
            } else vm->r = 0;
            return 1;
        }
        case 'o': { /* strstr, ignoring case */
            if (na >= 2) {
                const char *hay = dptr(vm, a[0]);
                const char *needle = dptr(vm, a[1]);
                size_t nl = strlen(needle);
                vm->r = 0;
                if (nl == 0) vm->r = a[0];
                else for (size_t i = 0; hay[i]; i++) {
                    if (vz_strnicmp(hay + i, needle, nl) == 0) {
                        vm->r = (short)(a[0] + (short)i);
                        break;
                    }
                }
            }
            return 1;
        }
        case 'u': { /* strUpr */
            if (na) for (char *p = dptr(vm, a[0]); *p; p++)
                if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 'a' + 'A');
            return 1;
        }
        case 'l': { /* strLwr */
            if (na) for (char *p = dptr(vm, a[0]); *p; p++)
                if (*p >= 'A' && *p <= 'Z') *p = (char)(*p - 'A' + 'a');
            return 1;
        }
        case 'n':  /* strlen */
            vm->r = na ? (short)strlen(dptr(vm, a[0])) : 0;
            return 1;
        case 'w': { /* Wordlen: up to a space or tab */
            if (na) {
                const char *p = dptr(vm, a[0]);
                size_t n = 0;
                while (p[n] && p[n] != ' ' && p[n] != '\t') n++;
                vm->r = (short)n;
            }
            return 1;
        }
        case 's': { /* skipSpace */
            if (na) {
                const char *p = dptr(vm, a[0]);
                size_t n = 0;
                while (p[n] == ' ' || p[n] == '\t') n++;
                vm->r = (short)(a[0] + (short)n);
            }
            return 1;
        }
        case 'h':  /* Histcpy */
            if (na >= 2) dset(vm, a[0], dptr(vm, a[1]));
            return 1;
        case 'e': { /* getEnv */
            if (na >= 2) {
                const char *v = getenv(dptr(vm, a[1]));
                if (!v) { vm->r = 0; return 1; }
                dset(vm, a[0], v);
                vm->r = (short)(a[0] + (short)strlen(v));
            }
            return 1;
        }
        case 'y': { /* parsepath */
            if (na) {
                const char *p = dptr(vm, a[0]);
                size_t n = strlen(p);
                short res = 0;
                const char *slash = NULL, *dot = NULL;
                for (size_t i = 0; i < n; i++) {
                    if (p[i] == '\\' || p[i] == '/') { slash = p + i; dot = NULL; }
                    else if (p[i] == '.') dot = p + i;
                    else if (p[i] == '*' || p[i] == '?') res |= 1;
                }
                if (dot) res |= 2;
                const char *base = slash ? slash + 1 : p;
                if (*base) res |= 4;
                if (slash) res |= 8;
                if (n >= 2 && p[1] == ':') res |= 16;
                if (p[0] == '\\' || p[0] == '/' || (n >= 3 && p[1] == ':' &&
                    (p[2] == '\\' || p[2] == '/'))) res |= 32;
                vm->reg[1] = (short)(a[0] + (short)(base - p));   /* bx */
                vm->reg[2] = (short)(dot ? a[0] + (short)(dot - p) : 0); /* cx */
                vm->reg[4] = (short)(a[0] + (short)n);            /* si */
                vm->r = res;
            }
            return 1;
        }
        case 'p': { /* sprintf */
            if (na >= 2) {
                char out[512];
                mvm_format(vm, dptr(vm, a[1]), a + 2, na - 2, out, sizeof(out));
                dset(vm, a[0], out);
            }
            return 1;
        }
        default: break;
        }
        return 0;
    }

    if (grp == 'F') {   /* filer functions */
        switch (fn) {
        case 'l':  /* fiLer */
            g_pool_cursor = 0;
            vm->r = (short)(filer_run(vm->ed, na ? dptr(vm, a[0]) : NULL) ? 0 : -1);
            return 1;
        case 'm':  /* filer Menu search */
            vm->r = (short)(na ? filer_menu_index(a[0]) : -1);
            return 1;
        case 'g': { /* Get pool */
            unsigned long attr = 0;
            const char *name = filer_pool_get(g_pool_cursor, (na >= 2 && a[1]), &attr);
            if (!name) { vm->r = 0; return 1; }
            if (na) dset(vm, a[0], name);
            vm->r = (short)attr;
            return 1;
        }
        case 'n':  /* next pool */
            g_pool_cursor++;
            vm->r = (short)(g_pool_cursor < filer_pool_count() ? 1 : 0);
            return 1;
        default: break;
        }
        return 0;
    }

    if (grp == 'L') {   /* long arithmetic on two pointers */
        if (na < 2) return 1;
        long x = lget(vm, a[0]), y = lget(vm, a[1]);
        switch (fn) {
        case 'e': lput(vm, a[0], y); return 1;
        case 'a': lput(vm, a[0], x + y); return 1;
        case 's': lput(vm, a[0], x - y); return 1;
        case 'c': vm->r = (short)((x < y) ? -1 : (x > y) ? 1 : 0); return 1;
        default: break;
        }
        return 0;
    }

    if (grp == 'I') {   /* long arithmetic with an int */
        if (na < 2) return 1;
        long x = lget(vm, a[0]);
        switch (fn) {
        case 'a': lput(vm, a[0], x + a[1]); return 1;
        case 's': lput(vm, a[0], x - a[1]); return 1;
        case 'm': lput(vm, a[0], x * a[1]); return 1;
        case 'd': lput(vm, a[0], a[1] ? x / a[1] : 0); return 1;
        default: break;
        }
        return 0;
    }

    if (grp == 'C') {   /* &Cr : wait for edit mode - already there */
        return 1;
    }

    if (grp == 'Z') {   /* module management */
        switch (fn) {
        case 'd':  /* delete a module */
            if (na && a[0] >= 0 && a[0] < MVM_MACRO_MAX) {
                free(vm->macros[a[0]].body);
                vm->macros[a[0]].body = NULL;
                vm->macros[a[0]].used = 0;
            }
            return 1;
        case 's':  /* search for a module */
            vm->r = 0;
            if (na && a[0] >= 0 && a[0] < MVM_MACRO_MAX)
                vm->r = (short)(vm->macros[a[0]].used ? 1 : 0);
            return 1;
        default: break;
        }
        return 0;
    }

    return 0;
}

int mvm_sysfunc(MacroVM *vm, int c1, int c2, const char *s, size_t len,
                size_t *pos)
{
    if (c2) return ext_func(vm, c1, c2, s, len, pos);
    return basic_func(vm, c1, s, len, pos);
}
