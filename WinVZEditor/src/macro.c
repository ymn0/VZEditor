/*
 * macro.c - the VZ macro interpreter (Manual 11.2) and keyboard macros
 * (Manual 8.2).
 *
 * The interpreter walks macro source directly, the way the original
 * walks its macro buffer, rather than compiling first: keywords are
 * recognised one at a time, and control flow works by moving the read
 * position. Blocks carry a loop counter taken from the internal
 * register, exactly as the manual describes for "{" and "}".
 */
#include "macro.h"
#include "macrovm.h"
#include "command.h"
#include "prompt.h"
#include "screen.h"

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Runs a basic command by VZ number, setting r to 0 or -1. */
int mvm_command(MacroVM *vm, int cmdnum, int has_arg, short arg)
{
    Command cmd = mvm_cmd_from_number(cmdnum);
    if (cmd == CMD_NONE) {
        editor_set_status(vm->ed, "Macro: command #%d is not available", cmdnum);
        vm->r = -1;
        return 0;
    }

    /* Command functions that take an argument (Manual 11.6). */
    int a = 0;
    if (has_arg) {
        a = arg;
        if (cmd == CMD_TEXT_SWITCH) a = arg + 1;      /* &#T(n): text n */
        else if (cmd == CMD_GOTO_LINE) a = arg;       /* &#J(n): line n */
        else if (cmd == CMD_SPLIT_MODE) {
            Editor *ed = vm->ed;
            ed->split = (arg == 0) ? SPLIT_NONE : (arg < 4) ? SPLIT_H : SPLIT_V;
            vm->r = 0;
            return 1;
        }
    } else if (cmd == CMD_PAGE_UP || cmd == CMD_PAGE_DOWN ||
               cmd == CMD_SCREEN_BOTTOM) {
        int cols, rows;
        screen_get_size(&cols, &rows);
        (void)cols;
        a = (rows > 3) ? rows - 2 : 1;
    }

    command_exec(vm->ed, cmd, a);
    vm->r = 0;
    return 1;
}

/* ---------------- keyboard macros (Manual 8.2) ---------------- */

static void rec_append(Editor *ed, const char *s, size_t n)
{
    if (ed->rec_len + n + 1 > ed->rec_cap) {
        size_t ncap = ed->rec_cap ? ed->rec_cap * 2 : 256;
        while (ncap < ed->rec_len + n + 1) ncap *= 2;
        char *p = (char *)realloc(ed->rec_buf, ncap);
        if (!p) return;
        ed->rec_buf = p;
        ed->rec_cap = ncap;
    }
    if (!ed->rec_buf) return;
    memcpy(ed->rec_buf + ed->rec_len, s, n);
    ed->rec_len += n;
    ed->rec_buf[ed->rec_len] = 0;
}

static int rec_in_string(Editor *ed)
{
    int inside = 0;
    for (size_t i = 0; i < ed->rec_len; i++)
        if (ed->rec_buf[i] == '"') inside = !inside;
    return inside;
}

static void rec_close_string(Editor *ed)
{
    if (rec_in_string(ed)) rec_append(ed, "\"", 1);
}

void macro_toggle_record(Editor *ed)
{
    if (ed->recording) {
        ed->recording = 0;
        ed->rec_len = 0;
        if (ed->rec_buf) ed->rec_buf[0] = 0;
        editor_set_status(ed, "Keyboard macro recording cancelled");
        return;
    }
    ed->recording = 1;
    ed->rec_len = 0;
    if (ed->rec_buf) ed->rec_buf[0] = 0;
    editor_set_status(ed, "m  recording - press an unused key (e.g. Ctrl+\\) to store");
}

/* Records a keystroke as macro source: printable characters accumulate
 * into a "..." literal, commands become their #letter or #number. */
void macro_record_key(Editor *ed, const KeyInput *k, Command cmd, int arg)
{
    if (!ed->recording) return;

    if (cmd == CMD_NONE) {
        if (k->ch >= 0x20 && k->ch != 0x7F) {
            if (!rec_in_string(ed)) {
                if (ed->rec_len) rec_append(ed, " ", 1);
                rec_append(ed, "\"", 1);
            }
            if (k->ch == '"') rec_append(ed, "\\", 1);
            char enc[4];
            int n = utf8_encode(k->ch, enc);
            rec_append(ed, enc, (size_t)n);
        }
        return;
    }

    rec_close_string(ed);

    /* Prefer the VZ number, so the recording reads like a DEF file. */
    int num = mvm_number_from_cmd(cmd);
    if (num < 0) return;

    char buf[32];
    int n = snprintf(buf, sizeof(buf), " #%d", num);
    (void)arg;
    if (n > 0) rec_append(ed, buf, (size_t)n);
}

void macro_key_name(const KeyInput *k, char *out, size_t outsz)
{
    const char *base = NULL;
    char tmp[16];
    switch (k->vk) {
    case VK_F1: base = "F1"; break;   case VK_F2: base = "F2"; break;
    case VK_F3: base = "F3"; break;   case VK_F4: base = "F4"; break;
    case VK_F5: base = "F5"; break;   case VK_F6: base = "F6"; break;
    case VK_F7: base = "F7"; break;   case VK_F8: base = "F8"; break;
    case VK_F9: base = "F9"; break;   case VK_F10: base = "F10"; break;
    case VK_F11: base = "F11"; break; case VK_F12: base = "F12"; break;
    default:
        if (k->ch > 0x20 && k->ch < 0x7F) {
            tmp[0] = (char)k->ch;
            tmp[1] = 0;
            base = tmp;
        } else if (k->vk >= 'A' && k->vk <= 'Z') {
            tmp[0] = (char)k->vk;
            tmp[1] = 0;
            base = tmp;
        } else {
            snprintf(tmp, sizeof(tmp), "VK%02X", k->vk);
            base = tmp;
        }
        break;
    }
    snprintf(out, outsz, "%s%s%s", k->ctrl ? "^" : "", k->shift ? "+" : "", base);
}

int macro_bind_if_recording(Editor *ed, const KeyInput *k)
{
    if (!ed->recording) return 0;
    rec_close_string(ed);

    MacroVM *vm = mvm_get();
    char kn[32];
    macro_key_name(k, kn, sizeof(kn));

    /* VZ gives keyboard macros the numbers 90..99 (Manual 8.2). */
    int slot = -1;
    for (int i = 90; i < MVM_MACRO_MAX; i++) {
        if (vm->macros[i].used && strcmp(vm->macros[i].keyspec, kn) == 0) {
            slot = i;
            break;
        }
    }
    if (slot < 0)
        for (int i = 90; i < MVM_MACRO_MAX; i++)
            if (!vm->macros[i].used) { slot = i; break; }

    if (slot < 0) {
        ed->recording = 0;
        editor_set_status(ed, "All keyboard macro slots (90-99) are in use");
        return 1;
    }

    mvm_set_macro(vm, slot, kn, ed->rec_buf ? ed->rec_buf : "");
    ed->macros[slot - 90].used = 1;
    ed->macros[slot - 90].key_vk = k->vk;
    ed->macros[slot - 90].key_ctrl = k->ctrl;
    ed->macros[slot - 90].key_shift = k->shift;

    ed->recording = 0;
    ed->rec_len = 0;
    if (ed->rec_buf) ed->rec_buf[0] = 0;
    editor_set_status(ed, "OK!  macro #%d stored on %s", slot, kn);
    return 1;
}

int macro_try_play(Editor *ed, const KeyInput *k)
{
    MacroVM *vm = mvm_get();
    for (int i = 0; i < MAX_MACROS; i++) {
        if (!ed->macros[i].used) continue;
        if (ed->macros[i].key_vk != k->vk) continue;
        if (ed->macros[i].key_ctrl != k->ctrl) continue;
        if (ed->macros[i].key_shift != k->shift) continue;
        vm->abort = 0;
        vm->ret = 0;
        vm->steps = 0;
        mvm_call_macro(vm, 90 + i);
        return 1;
    }
    return 0;
}

void macro_insert_source(Editor *ed)
{
    MacroVM *vm = mvm_get();
    int n = 0;
    for (int i = 0; i < MVM_MACRO_MAX; i++) {
        if (!vm->macros[i].used) continue;
        char head[64];
        snprintf(head, sizeof(head), "%d %s ", i,
                 vm->macros[i].keyspec[0] ? vm->macros[i].keyspec : "");
        editor_insert_text(ed, head, strlen(head));
        editor_insert_text(ed, vm->macros[i].body, strlen(vm->macros[i].body));
        editor_insert_newline(ed, 0);
        n++;
    }
    editor_set_status(ed, n ? "Inserted %d macro definition(s)" : "No macros defined", n);
}

void macro_prompt_exec(Editor *ed)
{
    char src[512] = "";
    if (!prompt_line("Macro: ", src, sizeof(src), &hist_macro) || !src[0]) {
        editor_set_status(ed, "Cancelled");
        return;
    }
    MacroVM *vm = mvm_get();
    vm->abort = 0;
    vm->ret = 0;
    vm->steps = 0;
    mvm_run(vm, src);
    /* Manual 8.1: the macro window reports the result of the statement. */
    if (!vm->abort)
        editor_set_status(ed, "Result: %d  %u  $%X", vm->r,
                          (unsigned)(unsigned short)vm->r,
                          (unsigned)(unsigned short)vm->r);
}

int macro_run(Editor *ed, const char *src)
{
    MacroVM *vm = mvm_get();
    vm->abort = 0;
    vm->ret = 0;
    vm->steps = 0;
    (void)ed;
    return mvm_run(vm, src);
}
