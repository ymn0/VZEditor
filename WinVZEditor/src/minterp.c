/*
 * minterp.c - the VZ macro interpreter (Manual 11.2) and macro storage.
 *
 * The interpreter walks macro source directly, the way the original
 * walks its macro buffer, rather than compiling first: keywords are
 * recognised one at a time, and control flow works by moving the read
 * position. Blocks carry a loop counter taken from the internal
 * register, exactly as the manual describes for "{" and "}".
 *
 * Nothing here touches Win32. The two things that do - running a basic
 * command (mvm_command) and the system functions (mvm_sysfunc) - are
 * called through the header, so the control flow can be exercised on
 * its own.
 */
#include "macrovm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* strdup is not in C11, and the MSVC name differs, so keep a local one. */
static char *dup_str(const char *s)
{
    size_t n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

/* ---------------- macro storage ---------------- */

void mvm_set_macro(MacroVM *vm, int num, const char *keyspec, const char *body)
{
    if (num < 0 || num >= MVM_MACRO_MAX) return;
    free(vm->macros[num].body);
    vm->macros[num].body = dup_str(body ? body : "");
    vm->macros[num].used = 1;
    vm->macros[num].num = num;
    snprintf(vm->macros[num].keyspec, sizeof(vm->macros[num].keyspec), "%s",
             keyspec ? keyspec : "");
}

/* Reads a DEF-style macro section: each definition starts with its
 * number at the beginning of a line, optionally followed by a key
 * specification, then the macro body (Manual 8.2). */
int mvm_load_file(MacroVM *vm, const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return -1; }
    rewind(f);
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return -1; }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[rd] = 0;

    int loaded = 0;
    size_t i = 0;
    while (i < rd) {
        /* Find a line that starts with a number. */
        size_t line_start = i;
        while (i < rd && buf[i] != '\n') i++;
        size_t line_end = i;
        if (i < rd) i++;

        size_t p = line_start;
        while (p < line_end && (buf[p] == ' ' || buf[p] == '\t')) p++;
        if (p >= line_end || buf[p] < '0' || buf[p] > '9') continue;

        int num = 0;
        while (p < line_end && buf[p] >= '0' && buf[p] <= '9')
            num = num * 10 + (buf[p++] - '0');
        while (p < line_end && (buf[p] == ' ' || buf[p] == '\t')) p++;

        /* An optional key specification, e.g. ^\ */
        char keyspec[16] = "";
        if (p < line_end && (buf[p] == '^' || buf[p] == '+')) {
            size_t k = 0;
            while (p < line_end && buf[p] != ' ' && buf[p] != '\t' &&
                   k < sizeof(keyspec) - 1)
                keyspec[k++] = buf[p++];
            keyspec[k] = 0;
            while (p < line_end && (buf[p] == ' ' || buf[p] == '\t')) p++;
        }

        size_t blen = (line_end > p) ? line_end - p : 0;
        while (blen > 0 && (buf[p + blen - 1] == '\r')) blen--;

        char *body = (char *)malloc(blen + 1);
        if (body) {
            memcpy(body, buf + p, blen);
            body[blen] = 0;
            mvm_set_macro(vm, num, keyspec, body);
            free(body);
            loaded++;
        }
    }
    free(buf);
    editor_set_status(vm->ed, "Loaded %d macro(s) from %s", loaded, path);
    return 0;
}

int mvm_call_macro(MacroVM *vm, int num)
{
    if (num < 0 || num >= MVM_MACRO_MAX || !vm->macros[num].used) {
        editor_set_status(vm->ed, "Macro #%d is not defined", num);
        vm->r = -1;
        return 0;
    }
    if (vm->nest >= MVM_NEST_MAX) {
        editor_set_status(vm->ed, "Macro: nested more than %d levels", MVM_NEST_MAX);
        vm->abort = 1;
        return 0;
    }
    return mvm_run_num(vm, vm->macros[num].body, num);
}

/* ---------------- the interpreter ---------------- */

typedef struct {
    MacroVM *vm;
    const char *s;
    size_t len, pos;
    int cur_macro;
} Run;

static void skip_space(Run *R)
{
    while (R->pos < R->len) {
        char c = R->s[R->pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') { R->pos++; continue; }
        if (c == ';') {
            while (R->pos < R->len && R->s[R->pos] != '\n') R->pos++;
            continue;
        }
        break;
    }
}

/* Scans forward past one keyword or one balanced { } block, without
 * executing it - what "?" needs in order to skip. */
static void skip_one(Run *R)
{
    skip_space(R);
    if (R->pos >= R->len) return;
    char c = R->s[R->pos];

    if (c == '{') {
        int depth = 0;
        int in_str = 0;
        while (R->pos < R->len) {
            char d = R->s[R->pos];
            if (in_str) {
                if (d == '"') in_str = 0;
                R->pos++;
                continue;
            }
            if (d == '"') { in_str = 1; R->pos++; continue; }
            if (d == '{') depth++;
            else if (d == '}') { depth--; R->pos++; if (depth == 0) return; continue; }
            R->pos++;
        }
        return;
    }
    if (c == '"' || c == '\'') {
        char q = c;
        R->pos++;
        while (R->pos < R->len && R->s[R->pos] != q) R->pos++;
        if (R->pos < R->len) R->pos++;
        return;
    }
    if (c == '(') {
        int depth = 0;
        while (R->pos < R->len) {
            char d = R->s[R->pos];
            if (d == '(') depth++;
            else if (d == ')') { depth--; R->pos++; if (depth == 0) return; continue; }
            R->pos++;
        }
        return;
    }
    /* A plain keyword: take its leading symbol plus any following
     * letters, digits or parenthesised argument list. */
    R->pos++;
    while (R->pos < R->len) {
        char d = R->s[R->pos];
        if ((d >= '0' && d <= '9') || (d >= 'a' && d <= 'z') ||
            (d >= 'A' && d <= 'Z') || d == '_' || d == '>' || d == '*' ||
            d == '+' || d == '-' || d == '^' || d == '#') {
            R->pos++;
            continue;
        }
        if (d == '(') {
            int depth = 0;
            while (R->pos < R->len) {
                char e = R->s[R->pos];
                if (e == '(') depth++;
                else if (e == ')') { depth--; R->pos++; if (depth == 0) break; continue; }
                R->pos++;
            }
        }
        break;
    }
}

/* Finds ":X" for a label jump. */
static int find_label(Run *R, int label)
{
    for (size_t i = 0; i + 1 < R->len; i++) {
        if (R->s[i] == ':' && R->s[i + 1] == label) {
            R->pos = i + 2;
            return 1;
        }
    }
    return 0;
}

/* Reads an optional signed number after a keyword. */
static int read_num(Run *R, int *out)
{
    int sign = 1, v = 0, any = 0;
    if (R->pos < R->len && (R->s[R->pos] == '+' || R->s[R->pos] == '-')) {
        sign = (R->s[R->pos] == '-') ? -1 : 1;
        R->pos++;
    }
    while (R->pos < R->len && R->s[R->pos] >= '0' && R->s[R->pos] <= '9') {
        v = v * 10 + (R->s[R->pos] - '0');
        R->pos++;
        any = 1;
    }
    *out = sign * v;
    return any;
}

static int exec_block(Run *R);

/* Executes exactly one keyword or block. */
static int exec_one(Run *R)
{
    MacroVM *vm = R->vm;
    Editor *ed = vm->ed;

    skip_space(R);
    if (R->pos >= R->len) return 0;
    if (vm->abort || vm->ret) return 0;
    if (++vm->steps > MVM_LOOP_MAX) {
        editor_set_status(ed, "Macro: too many steps, stopped");
        vm->abort = 1;
        return 0;
    }

    char c = R->s[R->pos];

    /* --- literal input --- */
    if (c == '"') {
        R->pos++;
        char buf[1024];
        size_t n = 0;
        while (R->pos < R->len && R->s[R->pos] != '"') {
            if (n < sizeof(buf)) buf[n++] = R->s[R->pos];
            R->pos++;
        }
        if (R->pos < R->len) R->pos++;
        editor_insert_text(ed, buf, n);
        return 1;
    }
    if (c == '\'') {
        R->pos++;
        int cp = 0;
        if (R->pos < R->len) {
            int n = utf8_decode(R->s, R->len, R->pos, &cp);
            if (n > 0) R->pos += (size_t)n;
        }
        if (R->pos < R->len && R->s[R->pos] == '\'') R->pos++;
        editor_insert_codepoint(ed, cp);
        return 1;
    }

    /* --- #nn / #a : basic command --- */
    if (c == '#') {
        R->pos++;
        if (R->pos < R->len && R->s[R->pos] == '?') {   /* #? : redisplay */
            R->pos++;
            vm->silent = 0;
            return 1;
        }
        if (R->pos < R->len && R->s[R->pos] == ']') {   /* #] : status line */
            R->pos++;
            return 1;
        }
        int num;
        if (read_num(R, &num)) {
            mvm_command(vm, num, 0, 0);
        } else if (R->pos < R->len) {
            int n2 = mvm_cmd_letter_to_number((unsigned char)R->s[R->pos]);
            R->pos++;
            if (n2 >= 0) mvm_command(vm, n2, 0, 0);
            else vm->r = -1;
        }
        return 1;
    }

    /* --- !nn : pop-up menu --- */
    if (c == '!') {
        R->pos++;
        int num;
        read_num(R, &num);
        editor_set_status(ed, "Macro: pop-up menus need a DEF file (not supported)");
        vm->r = -1;
        return 1;
    }

    /* --- & : macro call, system function, command function --- */
    if (c == '&') {
        R->pos++;
        if (R->pos >= R->len) return 1;
        char d = R->s[R->pos];

        if (d == '#') {                     /* &#nn(...) command function */
            R->pos++;
            int num = -1;
            if (!read_num(R, &num)) {
                if (R->pos < R->len) {
                    num = mvm_cmd_letter_to_number((unsigned char)R->s[R->pos]);
                    R->pos++;
                }
            }
            short a[4];
            int na = 0;
            if (R->pos < R->len && R->s[R->pos] == '(') {
                R->pos++;
                na = mvm_args(vm, R->s, R->len, &R->pos, a, 4);
            }
            if (num >= 0) mvm_command(vm, num, na > 0, na > 0 ? a[0] : 0);
            return 1;
        }
        if (d >= '0' && d <= '9') {         /* &nn : call macro nn */
            int num;
            read_num(R, &num);
            vm->nest++;
            mvm_call_macro(vm, num);
            vm->nest--;
            if (vm->skip_nest) { vm->skip_nest = 0; vm->ret = 1; }
            return 1;
        }
        if (d == '>' || d == '*' || d == '+' || d == '-') {
            int num = R->cur_macro;
            if (d == '>') { R->pos++; num = R->cur_macro + 1; }
            else if (d == '*') { R->pos++; num = R->cur_macro; }
            else { int off; read_num(R, &off); num = R->cur_macro + off; }
            /* &+n / &-n are relative to the macro doing the calling. */
            vm->nest++;
            mvm_call_macro(vm, num);
            vm->nest--;
            if (vm->skip_nest) { vm->skip_nest = 0; vm->ret = 1; }
            return 1;
        }
        if (d >= 'A' && d <= 'Z') {         /* &Aa : extended function */
            int grp = d;
            R->pos++;
            int fn = (R->pos < R->len) ? (unsigned char)R->s[R->pos] : 0;
            if (fn) R->pos++;
            if (!mvm_sysfunc(vm, grp, fn, R->s, R->len, &R->pos))
                editor_set_status(ed, "Macro: unknown function &%c%c", grp, fn);
            return 1;
        }
        /* &a : basic system function */
        R->pos++;
        if (!mvm_sysfunc(vm, d, 0, R->s, R->len, &R->pos))
            editor_set_status(ed, "Macro: unknown function &%c", d);
        return 1;
    }

    /* --- > : jumps and multi-way branches --- */
    if (c == '>') {
        R->pos++;
        if (R->pos < R->len && R->s[R->pos] == '?') {   /* >? multi-branch */
            R->pos++;
            skip_space(R);
            if (R->pos < R->len && R->s[R->pos] == '{') {
                R->pos++;
                int want = vm->ireg;
                int idx = 0;
                for (;;) {
                    skip_space(R);
                    if (R->pos >= R->len || R->s[R->pos] == '}') break;
                    if (idx == want) exec_one(R);
                    else skip_one(R);
                    idx++;
                    if (vm->abort || vm->ret) break;
                }
                /* Consume the rest of the block. */
                while (R->pos < R->len && R->s[R->pos] != '}') skip_one(R);
                if (R->pos < R->len) R->pos++;
            }
            return 1;
        }
        if (R->pos < R->len && R->s[R->pos] == '!') {   /* >! case */
            R->pos++;
            skip_space(R);
            if (R->pos < R->len && R->s[R->pos] == '{') {
                R->pos++;
                int want = vm->ireg;
                int done = 0;
                for (;;) {
                    skip_space(R);
                    if (R->pos >= R->len || R->s[R->pos] == '}') break;
                    /* Each arm starts with its case constant. */
                    short label = mvm_eval(vm, R->s, R->len, &R->pos);
                    skip_space(R);
                    if (R->pos >= R->len || R->s[R->pos] == '}') break;
                    if (!done && label == want) { exec_one(R); done = 1; }
                    else skip_one(R);
                    if (vm->abort || vm->ret) break;
                }
                while (R->pos < R->len && R->s[R->pos] != '}') skip_one(R);
                if (R->pos < R->len) R->pos++;
            }
            return 1;
        }
        if (R->pos < R->len && R->s[R->pos] == '^') {   /* >^ : macro start */
            R->pos = 0;
            return 1;
        }
        if (R->pos < R->len && R->s[R->pos] >= 'A' && R->s[R->pos] <= 'Z') {
            int label = (unsigned char)R->s[R->pos];
            R->pos++;
            if (!find_label(R, label)) {
                editor_set_status(ed, "Macro: label :%c not found", label);
                vm->abort = 1;
            }
            return 1;
        }
        {   /* >nn / >> / >* / >+n / >-n : jump to another macro */
            int num = R->cur_macro;
            if (R->pos < R->len && R->s[R->pos] == '>') { R->pos++; num++; }
            else if (R->pos < R->len && R->s[R->pos] == '*') { R->pos++; }
            else {
                /* A leading sign makes it relative to the running macro;
                 * a bare number is absolute (Manual 11.2). */
                int relative = (R->pos < R->len &&
                                (R->s[R->pos] == '+' || R->s[R->pos] == '-'));
                int v;
                if (read_num(R, &v)) num = relative ? R->cur_macro + v : v;
            }
            vm->ret = 1;             /* a jump ends the current macro */
            mvm_call_macro(vm, num);
            return 1;
        }
    }

    /* --- : label --- */
    if (c == ':') {
        R->pos++;
        if (R->pos < R->len) R->pos++;
        return 1;
    }

    /* --- . : return, / : abort --- */
    if (c == '.') { R->pos++; vm->ret = 1; return 1; }
    if (c == '/') { R->pos++; vm->abort = 1; return 1; }

    /* --- ( expr ) : evaluate into the internal register --- */
    if (c == '(') {
        R->pos++;
        vm->ireg = mvm_eval(vm, R->s, R->len, &R->pos);
        skip_space(R);
        if (R->pos < R->len && R->s[R->pos] == ')') R->pos++;

        /* Manual 11.2: "(expr) { ... }" is a loop and
         * "(expr) ? <true> ? <false>" is a conditional. Both are just
         * the keywords that follow, so nothing more to do here. */
        return 1;
    }

    /* --- ? : conditional skip --- */
    if (c == '?') {
        R->pos++;
        if (vm->ireg == 0) skip_one(R);
        else exec_one(R);
        vm->ireg = (short)(vm->ireg ? 0 : 1);   /* logical NOT afterwards */
        return 1;
    }

    /* --- { block } : loop, count taken from the internal register --- */
    if (c == '{') {
        R->pos++;
        size_t body = R->pos;
        long count = vm->ireg;
        long iter = 0;
        for (;;) {
            R->pos = body;
            if (!exec_block(R)) break;
            if (vm->abort || vm->ret) break;
            iter++;
            /* -1 loops forever; 0 runs once (Manual 11.2). */
            if (count == -1) continue;
            if (count <= 0) break;
            if (iter >= count) break;
            if (iter > MVM_LOOP_MAX) {
                editor_set_status(ed, "Macro: loop did not finish, stopped");
                vm->abort = 1;
                break;
            }
        }
        /* Move past the block. */
        R->pos = body;
        int depth = 1;
        while (R->pos < R->len && depth > 0) {
            char d = R->s[R->pos];
            if (d == '"') {
                R->pos++;
                while (R->pos < R->len && R->s[R->pos] != '"') R->pos++;
            } else if (d == '{') depth++;
            else if (d == '}') depth--;
            R->pos++;
        }
        return 1;
    }
    if (c == '}') return 0;   /* the caller consumes it */

    /* --- an expression statement (starts with a letter) --- */
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) {
        mvm_eval(vm, R->s, R->len, &R->pos);
        skip_space(R);
        if (R->pos < R->len && R->s[R->pos] == ',') R->pos++;
        return 1;
    }

    /* Anything else: skip it so we cannot spin. */
    R->pos++;
    return 1;
}

/* Runs keywords until '}' or the end of the source. */
static int exec_block(Run *R)
{
    for (;;) {
        skip_space(R);
        if (R->pos >= R->len) return 1;
        if (R->s[R->pos] == '}') { R->pos++; return 1; }
        if (R->vm->abort || R->vm->ret) return 0;
        if (!exec_one(R)) return 0;
    }
}

int mvm_run_num(MacroVM *vm, const char *src, int macro_num)
{
    if (!src) return 0;
    Run R;
    R.vm = vm;
    R.s = src;
    R.len = strlen(src);
    R.pos = 0;
    /* Relative macro references (&> &* &+n &-n, >> >* >+n >-n) are
     * resolved against whichever macro is running. */
    R.cur_macro = macro_num;

    int saved_ret = vm->ret;
    vm->ret = 0;

    while (R.pos < R.len && !vm->abort && !vm->ret) {
        if (!exec_one(&R)) break;
    }

    vm->ret = saved_ret;
    return !vm->abort;
}

int mvm_run(MacroVM *vm, const char *src)
{
    return mvm_run_num(vm, src, 0);
}

