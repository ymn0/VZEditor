/*
 * mvar.c - macro variables (Manual 11.3 and 11.7).
 *
 * Three namespaces share one syntax:
 *   - general purpose: a..y (not r, s) and the doubled aa..yy (not rr,
 *     ss), plus ax bx cx dx si di and the flags fa fb fc fd fi fj fx fy
 *   - option variables: the startup options
 *   - system variables: the editor's own state, listed in 11.7
 *
 * Doubled letters never collide with a system variable name, which is
 * why VZ can keep both in one two-letter namespace.
 *
 * System variables that describe things this port does not have (EMS
 * pages, the FEP, EZKEY, segment registers) read back as fixed values;
 * the ones that describe editor state are live, and the writable ones
 * marked "*" in the manual really do change the editor.
 */
#include "macrovm.h"

#include <string.h>
#include <stdlib.h>

/* ---------------- helpers ---------------- */

static TextBuffer *T(MacroVM *vm) { return editor_active(vm->ed); }

static Line *cur_line(MacroVM *vm)
{
    TextBuffer *t = T(vm);
    if (t->cur_line >= t->buf.count) return NULL;
    return &t->buf.lines[t->cur_line];
}

/* Character type at the cursor, as Manual 11.7 defines `ct`. */
static short char_type(MacroVM *vm)
{
    Line *l = cur_line(vm);
    TextBuffer *t = T(vm);
    if (!l) return 0;
    if (t->cur_col >= l->len) {
        /* End of line: a newline, unless this is the last line (EOF). */
        return (t->cur_line + 1 >= t->buf.count) ? 0 : 1;
    }
    int cp;
    utf8_decode(l->text, l->len, t->cur_col, &cp);
    if (cp <= 0x20 || cp == 0x3000) return 2;
    if (cp >= 0x3040 && cp <= 0x309F) return 4;          /* hiragana */
    if (cp < 0x80) {
        int alnum = (cp >= '0' && cp <= '9') || (cp >= 'A' && cp <= 'Z') ||
                    (cp >= 'a' && cp <= 'z');
        return alnum ? 6 : 3;
    }
    if ((cp >= 0xFF01 && cp <= 0xFF5E) || (cp >= 0x3000 && cp <= 0x303F)) return 3;
    return 5;
}

static short cursor_char(MacroVM *vm)
{
    Line *l = cur_line(vm);
    TextBuffer *t = T(vm);
    if (!l || t->cur_col >= l->len) return 0;
    int cp;
    utf8_decode(l->text, l->len, t->cur_col, &cp);
    return (short)cp;
}

/* Copies a C string into the data area at a fixed offset and returns it. */
static short put_at(MacroVM *vm, unsigned off, const char *s)
{
    size_t n = strlen(s);
    if (off + n + 1 >= MVM_DATA_SIZE) n = MVM_DATA_SIZE - off - 2;
    memcpy(&vm->data[off], s, n);
    vm->data[off + n] = 0;
    return (short)off;
}

/* ---------------- the named-variable table ---------------- */

typedef short (*VarGet)(MacroVM *vm);
typedef void  (*VarSet)(MacroVM *vm, short v);

/* --- getters --- */

static short g_cm(MacroVM *vm) { return (short)vm->ed->last_cmd; }
static void  s_cm(MacroVM *vm, short v) { vm->ed->last_cmd = v; }

static short g_mb(MacroVM *vm)
{
    /* 0 none, 1 line, 2 char, 4 rectangular */
    TextBuffer *t = T(vm);
    size_t l0, l1, c0, c1;
    BlockMode m;
    if (!text_block_range(t, &l0, &l1, &c0, &c1, &m)) return 0;
    return (short)(m == BLOCK_RECT ? 4 : (m == BLOCK_CHAR ? 2 : 1));
}
static void s_mb(MacroVM *vm, short v)
{
    TextBuffer *t = T(vm);
    if (v == 0) { t->block_mode = BLOCK_NONE; return; }
    t->block_mode = (v == 4) ? BLOCK_RECT : BLOCK_LINE;
    t->block_anchor_line = t->cur_line;
    t->block_anchor_col = (v == 4)
        ? utf8_byte_to_col(&t->buf.lines[t->cur_line], t->cur_col)
        : t->cur_col;
}

static short g_mi(MacroVM *vm) { return (short)(vm->ed->insert_mode ? 0 : 1); }
static void  s_mi(MacroVM *vm, short v) { vm->ed->insert_mode = (v == 0); }

/* Manual 11.7: mp is 0 = [P] paging, 1 = [C] title, 2 = [S] search. */
static short g_mp(MacroVM *vm)
{
    switch (vm->ed->paging) {
    case PAGING_PAGE:   return 0;
    case PAGING_TITLE:  return 1;
    default:            return 2;
    }
}
static void s_mp(MacroVM *vm, short v)
{
    vm->ed->paging = (v == 0) ? PAGING_PAGE : (v == 1) ? PAGING_TITLE : PAGING_SEARCH;
}

/* `r` and `s` are single-letter names, handled directly in the lookup. */
static short g_rn(MacroVM *vm) { return vm->rn; }
static void  s_rn(MacroVM *vm, short v) { vm->rn = v; }

/* s: system mode. Macros run from the edit loop, so 0. */
static short g_s(MacroVM *vm) { (void)vm; return 0; }
static short g_sm(MacroVM *vm) { (void)vm; return 0; }

static short g_ss(MacroVM *vm) { return vm->silent; }
static void  s_ss(MacroVM *vm, short v) { vm->silent = v; }
static short g_ux(MacroVM *vm) { return (short)vm->ed->no_kill_stack; }
static void  s_ux(MacroVM *vm, short v)
{
    vm->nostack = v;
    vm->ed->no_kill_stack = (v != 0);
}
static short g_mx(MacroVM *vm) { return vm->nomacro; }
static void  s_mx(MacroVM *vm, short v) { vm->nomacro = v; }

static short g_wc(MacroVM *vm) { return (short)editor_text_count(vm->ed); }
static short g_wh(MacroVM *vm) { return (short)vm->ed->split_pos; }
static void  s_wh(MacroVM *vm, short v) { vm->ed->split_pos = v; }
static short g_wv(MacroVM *vm) { return (short)vm->ed->split_pos; }
static void  s_wv(MacroVM *vm, short v) { vm->ed->split_pos = v; }

static short g_ic(MacroVM *vm) { (void)vm; return 0; }

/* --- edit text variables --- */

static short g_cd(MacroVM *vm) { return cursor_char(vm); }
static short g_ck(MacroVM *vm)
{
    short cp = cursor_char(vm);
    return (short)(codepoint_display_width(cp) == 2 ? 1 : 0);
}
static short g_cl(MacroVM *vm) { (void)vm; return 0; }
static short g_cp(MacroVM *vm) { return (short)T(vm)->cur_col; }
static short g_ct(MacroVM *vm) { return char_type(vm); }

/* ht reads and writes the tab width of the text being edited; it also
 * becomes the default the next text starts with. */
static short g_ht(MacroVM *vm)
{
    return (short)editor_active(vm->ed)->tab_width;
}
static void  s_ht(MacroVM *vm, short v)
{
    if (v <= 0) return;
    vm->ed->tab_width = v;
    editor_active(vm->ed)->tab_width = v;
    strutil_set_tab_width(v);   /* the column arithmetic uses this too */
}

static short g_id(MacroVM *vm) { return (short)(vm->ed->active + 1); }
static short g_ld(MacroVM *vm) { return (short)(T(vm)->cur_line + 1); }
static short g_ln(MacroVM *vm) { return (short)(T(vm)->cur_line + 1); }
static short g_lh(MacroVM *vm) { (void)vm; return 0; }

static short g_lx(MacroVM *vm)
{
    TextBuffer *t = T(vm);
    return (short)utf8_byte_to_col(&t->buf.lines[t->cur_line], t->cur_col);
}
static void s_lx(MacroVM *vm, short v)
{
    TextBuffer *t = T(vm);
    if (v < 0) v = 0;
    t->cur_col = utf8_col_to_byte(&t->buf.lines[t->cur_line], (size_t)v);
    t->want_col = (size_t)v;
}
static short g_ly(MacroVM *vm)
{
    TextBuffer *t = T(vm);
    return (short)(t->cur_line - t->top_line);
}

static short g_kx(MacroVM *vm) { return (short)T(vm)->last_col; }
static void  s_kx(MacroVM *vm, short v) { T(vm)->last_col = (size_t)(v < 0 ? 0 : v); }
static short g_ky(MacroVM *vm) { return (short)T(vm)->last_line; }
static void  s_ky(MacroVM *vm, short v) { T(vm)->last_line = (size_t)(v < 0 ? 0 : v); }

static short g_mr(MacroVM *vm)
{
    TextBuffer *t = T(vm);
    if (t->readonly) return (short)(t->modified ? 254 : 255);
    return (short)(t->modified ? 1 : 0);
}
static void s_mr(MacroVM *vm, short v)
{
    TextBuffer *t = T(vm);
    if (v == 254 || v == 255) { t->readonly = 1; t->modified = (v == 254); }
    else { t->readonly = 0; t->modified = (v != 0); }
}

static short g_we(MacroVM *vm) { (void)vm; return 80; }
static short g_wn(MacroVM *vm) { return (short)(vm->ed->active + 1); }
static short g_wt(MacroVM *vm)
{
    Editor *ed = vm->ed;
    if (ed->split == SPLIT_NONE) return 0;
    return (short)(ed->split == SPLIT_H ? 2 : 4);
}
static void s_wt(MacroVM *vm, short v)
{
    Editor *ed = vm->ed;
    ed->split = (v == 0) ? SPLIT_NONE : (v < 4) ? SPLIT_H : SPLIT_V;
}
static short g_wx(MacroVM *vm) { (void)vm; return 80; }
static short g_wy(MacroVM *vm) { (void)vm; return 24; }

static short g_xb(MacroVM *vm)
{
    TextBuffer *t = T(vm);
    if (t->block_mode == BLOCK_NONE) return -1;
    return (short)t->block_anchor_col;
}

/* xc: where the cursor sits relative to the block mark. */
static short g_xc(MacroVM *vm)
{
    TextBuffer *t = T(vm);
    if (t->block_mode == BLOCK_NONE) return 0;
    if (t->cur_line != t->block_anchor_line)
        return (short)(t->cur_line < t->block_anchor_line ? -1 : 1);
    if (t->cur_col == t->block_anchor_col) return 0;
    return (short)(t->cur_col < t->block_anchor_col ? -1 : 1);
}

static short g_qn(MacroVM *vm) { (void)vm; return 0; }

/* --- pointer variables --- */

static short g_pw(MacroVM *vm) { (void)vm; return (short)MVM_OFF_WORK; }
static short g_pu(MacroVM *vm) { (void)vm; return (short)MVM_OFF_USER; }
static short g_ps(MacroVM *vm)
{
    return put_at(vm, MVM_OFF_SEARCH, vm->ed->search);
}
static short g_pt(MacroVM *vm)
{
    return put_at(vm, MVM_OFF_TITLE, vm->ed->title);
}
static short g_pf(MacroVM *vm) { (void)vm; return (short)MVM_OFF_FILE; }
static short g_px(MacroVM *vm) { (void)vm; return (short)MVM_OFF_CMDLINE; }
static short g_pa(MacroVM *vm) { (void)vm; return (short)MVM_OFF_APP; }
static short g_pr(MacroVM *vm) { (void)vm; return (short)MVM_OFF_RENAME; }
static short g_pm(MacroVM *vm) { (void)vm; return (short)MVM_OFF_MENUMSG; }
static short g_pi(MacroVM *vm) { (void)vm; return (short)MVM_OFF_DEFPATH; }
static short g_pq(MacroVM *vm) { (void)vm; return (short)MVM_OFF_TMPPATH; }
static short g_pz(MacroVM *vm) { (void)vm; return (short)MVM_OFF_COMPATH; }

static short g_pe(MacroVM *vm)
{
    TextBuffer *t = T(vm);
    return put_at(vm, MVM_OFF_EDITFILE, t->has_filename ? t->filename : "");
}

static short g_pd(MacroVM *vm)
{
    char buf[PATH_MAX_LEN];
    buf[0] = 0;
#ifdef _WIN32
    extern unsigned long __stdcall GetCurrentDirectoryA(unsigned long, char *);
    GetCurrentDirectoryA(sizeof(buf), buf);
#endif
    return put_at(vm, MVM_OFF_CURDIR, buf);
}

static short g_pc(MacroVM *vm) { return put_at(vm, MVM_OFF_COMNAME, "vzwin"); }
static short g_pn(MacroVM *vm)
{
    char buf[8] = "C:";
#ifdef _WIN32
    char cwd[PATH_MAX_LEN];
    extern unsigned long __stdcall GetCurrentDirectoryA(unsigned long, char *);
    if (GetCurrentDirectoryA(sizeof(cwd), cwd) && cwd[0]) {
        buf[0] = cwd[0];
        buf[1] = ':';
        buf[2] = 0;
    }
#endif
    return put_at(vm, MVM_OFF_DRIVE, buf);
}

static short g_sp(MacroVM *vm) { return (short)vm->sp; }
static void  s_sp(MacroVM *vm, short v) { vm->sp = (unsigned short)v; }

/* --- segments: one flat data area, so these are informational --- */
static short g_seg(MacroVM *vm) { (void)vm; return 0; }

/* --- things this port does not have --- */
static short g_zero(MacroVM *vm) { (void)vm; return 0; }
static short g_ts(MacroVM *vm) { return g_pt(vm); }

/* --- filer variables --- */
static short g_fh(MacroVM *vm) { (void)vm; return 0; }
static short g_fl(MacroVM *vm) { (void)vm; return 0; }

static const struct {
    const char *name;
    VarGet get;
    VarSet set;
} sysvars[] = {
    /* global (Manual 11.7) */
    { "cm", g_cm, s_cm },
    { "ef", g_zero, NULL },
    { "ep", g_zero, NULL },
    { "ks", g_zero, NULL },
    { "mb", g_mb, s_mb },
    { "mi", g_mi, s_mi },
    { "mp", g_mp, s_mp },
    { "rn", g_rn, s_rn },
    { "sm", g_sm, NULL },
    { "ss", g_ss, s_ss },
    { "ux", g_ux, s_ux },
    { "mx", g_mx, s_mx },
    { "ic", g_ic, NULL },
    { "wc", g_wc, NULL },
    { "wh", g_wh, s_wh },
    { "wv", g_wv, s_wv },
    { "wa", g_zero, NULL },
    { "wb", g_zero, NULL },
    { "wf", g_zero, NULL },
    { "wo", g_zero, NULL },
    { "vp", g_zero, NULL },
    { "mg", g_zero, NULL },
    { "mh", g_zero, NULL },
    { "zk", g_zero, NULL },
    { "vw", g_zero, NULL },
    { "fg", g_zero, NULL },
    { "fh", g_fh, NULL },
    { "fl", g_fl, NULL },
    /* edit text (Manual 11.7) */
    { "cd", g_cd, NULL },
    { "ck", g_ck, NULL },
    { "cl", g_cl, NULL },
    { "cp", g_cp, NULL },
    { "ct", g_ct, NULL },
    { "fe", g_zero, NULL },
    { "ht", g_ht, s_ht },
    { "id", g_id, NULL },
    { "kx", g_kx, s_kx },
    { "ky", g_ky, s_ky },
    { "ld", g_ld, NULL },
    { "lh", g_lh, NULL },
    { "ln", g_ln, NULL },
    { "lx", g_lx, s_lx },
    { "ly", g_ly, NULL },
    { "mr", g_mr, s_mr },
    { "we", g_we, NULL },
    { "wn", g_wn, NULL },
    { "wt", g_wt, s_wt },
    { "wx", g_wx, NULL },
    { "wy", g_wy, NULL },
    { "xb", g_xb, NULL },
    { "xc", g_xc, NULL },
    { "ts", g_ts, NULL },
    { "qn", g_qn, NULL },
    /* pointers */
    { "pa", g_pa, NULL },
    { "pc", g_pc, NULL },
    { "pd", g_pd, NULL },
    { "pe", g_pe, NULL },
    { "pf", g_pf, NULL },
    { "pi", g_pi, NULL },
    { "pm", g_pm, NULL },
    { "pn", g_pn, NULL },
    { "pq", g_pq, NULL },
    { "pr", g_pr, NULL },
    { "ps", g_ps, NULL },
    { "pt", g_pt, NULL },
    { "pu", g_pu, NULL },
    { "pw", g_pw, NULL },
    { "px", g_px, NULL },
    { "pz", g_pz, NULL },
    { "sp", g_sp, s_sp },
    /* segments */
    { "cz", g_seg, NULL },
    { "gz", g_seg, NULL },
    { "vz", g_seg, NULL },
    { "dz", g_seg, NULL },
    { "tz", g_seg, NULL },
    { "kz", g_seg, NULL },
    { "kp", g_seg, NULL },
};

/* ---------------- lookup ---------------- */

static int reg_index(const char *n)
{
    static const char *const regs[] = { "ax", "bx", "cx", "dx", "si", "di" };
    for (int i = 0; i < 6; i++) if (strcmp(n, regs[i]) == 0) return i;
    return -1;
}

static int flag_index(const char *n)
{
    static const char *const flags[] = { "fa", "fb", "fc", "fd",
                                         "fi", "fj", "fx", "fy" };
    for (int i = 0; i < 8; i++) if (strcmp(n, flags[i]) == 0) return i;
    return -1;
}

int mvm_var_get(MacroVM *vm, const char *name, size_t nlen, short *out)
{
    if (nlen == 1) {
        int c = name[0];
        if (c == 'r') { *out = vm->r; return 1; }
        if (c == 's') { *out = g_s(vm); return 1; }
        if (c >= 'a' && c <= 'y') { *out = vm->var1[c - 'a']; return 1; }
        if (c == 'z') { *out = vm->var1[25]; return 1; }
        return 0;
    }
    if (nlen != 2) return 0;

    int i = reg_index(name);
    if (i >= 0) { *out = vm->reg[i]; return 1; }
    i = flag_index(name);
    if (i >= 0) { *out = vm->flag[i]; return 1; }

    for (size_t k = 0; k < sizeof(sysvars) / sizeof(sysvars[0]); k++) {
        if (strcmp(sysvars[k].name, name) == 0) {
            *out = sysvars[k].get ? sysvars[k].get(vm) : 0;
            return 1;
        }
    }

    /* Doubled letters are the general-purpose two-letter variables. */
    if (name[0] == name[1] && name[0] >= 'a' && name[0] <= 'y' &&
        name[0] != 'r' && name[0] != 's') {
        *out = vm->var2[name[0] - 'a'];
        return 1;
    }
    return 0;
}

int mvm_var_set(MacroVM *vm, const char *name, size_t nlen, short val)
{
    if (nlen == 1) {
        int c = name[0];
        if (c == 'r') { vm->r = val; return 1; }
        if (c == 's') return 1;  /* read only */
        if (c >= 'a' && c <= 'y') { vm->var1[c - 'a'] = val; return 1; }
        if (c == 'z') { vm->var1[25] = val; return 1; }
        return 0;
    }
    if (nlen != 2) return 0;

    int i = reg_index(name);
    if (i >= 0) { vm->reg[i] = val; return 1; }
    i = flag_index(name);
    if (i >= 0) { vm->flag[i] = (short)(val ? 1 : 0); return 1; }

    for (size_t k = 0; k < sizeof(sysvars) / sizeof(sysvars[0]); k++) {
        if (strcmp(sysvars[k].name, name) == 0) {
            if (sysvars[k].set) sysvars[k].set(vm, val);
            return 1;
        }
    }

    if (name[0] == name[1] && name[0] >= 'a' && name[0] <= 'y' &&
        name[0] != 'r' && name[0] != 's') {
        vm->var2[name[0] - 'a'] = val;
        return 1;
    }
    return 0;
}
