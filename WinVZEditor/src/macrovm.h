/*
 * macrovm.h - the VZ macro language (Manual chapter 11).
 *
 * The language is implemented as documented: the keywords of 11.2, the
 * expression syntax and operator precedence of 11.3, the system
 * functions of 11.4 and 11.5, the command functions of 11.6 and the
 * system variables of 11.7.
 *
 * Two things cannot carry over from a 16-bit real-mode DOS program and
 * are handled explicitly rather than silently:
 *
 *   - Pointer variables and the `p.i` / `p..i` byte- and word-pointer
 *     operators addressed raw segments. Here they address one flat
 *     "macro data area" (VZ's macro array region, the Bu option) that
 *     the string functions and history buffers live in. Segment
 *     variables (dz, tz, kz, cz, vz) read back as fixed values and
 *     selecting a different segment has no effect.
 *   - &i() called software interrupts and ran raw machine code. There
 *     is no meaningful or safe equivalent, so it reports an error and
 *     returns -1 instead of pretending to work.
 *
 * Everything else behaves as the manual describes.
 */
#ifndef VZWIN_MACROVM_H
#define VZWIN_MACROVM_H

#include <stddef.h>
#include "editor.h"

#define MVM_DATA_SIZE   16384  /* macro data area (pointer arithmetic) */
#define MVM_MACRO_MAX   100    /* macro numbers 0..99 */
#define MVM_NEST_MAX    16     /* Manual 11.1: up to 16 levels */
#define MVM_LOOP_MAX    1000000

/* Named offsets inside the data area for the pointer variables. */
enum {
    MVM_OFF_WORK    = 0x0100,  /* pw : work / &g result, 256 bytes */
    MVM_OFF_SEARCH  = 0x0200,  /* ps : search history */
    MVM_OFF_FILE    = 0x0300,  /* pf : file name history */
    MVM_OFF_CMDLINE = 0x0400,  /* px : command line history */
    MVM_OFF_APP     = 0x0500,  /* pa : application history */
    MVM_OFF_CURDIR  = 0x0600,  /* pd : current directory */
    MVM_OFF_COMNAME = 0x0700,  /* pc : command name */
    MVM_OFF_TITLE   = 0x0780,  /* pt : title search buffer, 64 bytes */
    MVM_OFF_RENAME  = 0x07C0,  /* pr : rename work, 64 bytes */
    MVM_OFF_EDITFILE= 0x0800,  /* pe : edit file name */
    MVM_OFF_DEFPATH = 0x0900,  /* pi : DEF reference path */
    MVM_OFF_TMPPATH = 0x0A00,  /* pq : temporary path */
    MVM_OFF_DRIVE   = 0x0B00,  /* pn : current drive */
    MVM_OFF_COMPATH = 0x0B20,  /* pz : command start path */
    MVM_OFF_MENUMSG = 0x0C00,  /* pm : selected menu message */
    MVM_OFF_USER    = 0x1000,  /* pu : start of the macro array area */
    MVM_OFF_STRINGS = 0x2000   /* literals from the running macro */
};

typedef struct {
    int num;          /* macro number */
    char *body;       /* macro source */
    char keyspec[16]; /* key it is bound to, e.g. "^\\" */
    int used;
} MacroDef;

typedef struct {
    /* --- variables (Manual 11.3) --- */
    short var1[26];    /* a..y  (index by letter - 'a'); r and s are special */
    short var2[26];    /* aa..yy */
    short reg[6];      /* ax bx cx dx si di */
    short flag[8];     /* fa fb fc fd fi fj fx fy */
    short r;           /* return value */
    short rn;          /* random seed */

    short ireg;        /* internal register, set by (expr) */

    unsigned char data[MVM_DATA_SIZE];
    unsigned short strtop;  /* next free byte for string literals */
    unsigned short sp;      /* macro stack pointer, grows down */

    short silent;      /* ss */
    short nostack;     /* ux */
    short nomacro;     /* mx */

    MacroDef macros[MVM_MACRO_MAX];

    Editor *ed;
    int abort;         /* '/' or a fatal error */
    int ret;           /* '.' - leave the current macro */
    int nest;
    long steps;
    int skip_nest;     /* &q : skip one call level on return */
} MacroVM;

MacroVM *mvm_get(void);
void mvm_init(MacroVM *vm, Editor *ed);

/* --- expression evaluation (mexpr.c) --- */

/* Evaluates one expression starting at s[*pos]. Stops at ',' or at a
 * character that cannot continue the expression. Returns the value. */
short mvm_eval(MacroVM *vm, const char *s, size_t len, size_t *pos);

/* Reads a comma-separated argument list already positioned after '('.
 * Consumes the closing ')'. Returns how many arguments were read. */
int mvm_args(MacroVM *vm, const char *s, size_t len, size_t *pos,
             short *out, int maxargs);

/* Copies a NUL-terminated string out of the data area. */
const char *mvm_str(MacroVM *vm, short ptr);
/* Stores a string into the data area, returning its offset. */
short mvm_store_str(MacroVM *vm, const char *s, size_t n);

/* --- named variables (mvar.c) --- */
int  mvm_var_get(MacroVM *vm, const char *name, size_t nlen, short *out);
int  mvm_var_set(MacroVM *vm, const char *name, size_t nlen, short val);

/* --- system functions (mfunc.c) --- */
/* Called with *pos just after the function's name letters. Returns 1 if
 * the function was recognised. */
int mvm_sysfunc(MacroVM *vm, int c1, int c2, const char *s, size_t len,
                size_t *pos);

/* --- the interpreter (macro.c) --- */
int mvm_run(MacroVM *vm, const char *src);
/* Same, but records which macro number is running so that relative
 * references (&+n, >-n, &>, ...) resolve against it. */
int mvm_run_num(MacroVM *vm, const char *src, int macro_num);
int mvm_call_macro(MacroVM *vm, int num);
int mvm_command(MacroVM *vm, int cmdnum, int has_arg, short arg);
/* Maps a VZ command number (Manual appendix A) to this port's Command. */
Command mvm_cmd_from_number(int num);
int mvm_cmd_letter_to_number(int ch);
int mvm_number_from_cmd(Command cmd);

/* Loads macro definitions from a DEF-style file. Returns 0 on success. */
int mvm_load_file(MacroVM *vm, const char *path);
void mvm_set_macro(MacroVM *vm, int num, const char *keyspec, const char *body);

#endif /* VZWIN_MACROVM_H */
