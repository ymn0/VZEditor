/*
 * mcmd.c - the basic command table (Manual appendix A) and the macro
 * VM's storage.
 *
 * Kept apart from the interpreter because none of it depends on the
 * platform, so the expression evaluator - which needs the command table
 * for the "#nn" command-code constant - can be built and tested on its
 * own, away from the console layer.
 */
#include "macrovm.h"

#include <string.h>

static MacroVM g_vm;

MacroVM *mvm_get(void) { return &g_vm; }

void mvm_init(MacroVM *vm, Editor *ed)
{
    memset(vm, 0, sizeof(*vm));
    vm->ed = ed;
    vm->rn = 1;
    vm->strtop = MVM_OFF_STRINGS;
    vm->sp = MVM_DATA_SIZE - 2;   /* the macro stack grows down from the end */
}

/* ---------------- command numbers (Manual appendix A) ---------------- */

static const struct { int num; Command cmd; } cmd_numbers[] = {
    {  1, CMD_REPEAT },          {  2, CMD_MACRO_RECORD },
    {  3, CMD_FILE_QUIT },       {  4, CMD_RETURN },
    {  5, CMD_UP },              {  6, CMD_DOWN },
    {  7, CMD_LEFT },            {  8, CMD_RIGHT },
    {  9, CMD_WORD_LEFT },       { 10, CMD_WORD_RIGHT },
    { 11, CMD_LINE_START },      { 12, CMD_LINE_END },
    { 13, CMD_INSERT_MODE },     { 14, CMD_BACKSPACE },
    { 15, CMD_DELETE },          { 16, CMD_DEL_WORD_LEFT },
    { 17, CMD_DEL_WORD_RIGHT },  { 18, CMD_DEL_TO_LINE_START },
    { 19, CMD_DEL_TO_LINE_END }, { 20, CMD_UNDO_CHAR },
    { 21, CMD_TAB },             { 22, CMD_CTRL_CHAR },
    { 23, CMD_CASE_CONVERT },
    { 30, CMD_PAGING_MODE },     { 31, CMD_ROLL_UP },
    { 32, CMD_ROLL_DOWN },       { 35, CMD_PAGE_UP },
    { 36, CMD_PAGE_DOWN },       { 37, CMD_ROLL_UP },
    { 38, CMD_ROLL_DOWN },       { 39, CMD_SCREEN_TOP },
    { 40, CMD_SCREEN_BOTTOM },   { 41, CMD_FILE_TOP },
    { 42, CMD_FILE_END },        { 43, CMD_MARK_JUMP },
    { 44, CMD_MARK_SET },        { 45, CMD_GOTO_LINE },
    { 46, CMD_BLOCK },           { 47, CMD_CUT },
    { 48, CMD_UNCUT },           { 49, CMD_COPY },
    { 50, CMD_PASTE },           { 51, CMD_CLEAR_STACK },
    { 52, CMD_BLOCK_JUMP },      { 53, CMD_INSERT_LINE },
    { 55, CMD_SEARCH_SET },      { 56, CMD_REPLACE },
    { 57, CMD_REPLACE_AGAIN },   { 58, CMD_MATCH_BRACKET },
    { 59, CMD_GRAB_WORD },
    { 62, CMD_WINDOW_SWITCH },   { 63, CMD_TEXT_SWITCH },
    { 64, CMD_SPLIT_MODE },      { 65, CMD_SPLIT_POS },
    { 67, CMD_READONLY_TOGGLE },
    { 70, CMD_FILE_OPEN },       { 71, CMD_FILE_READ },
    { 72, CMD_FILE_NEW },        { 73, CMD_FILE_CLOSE },
    { 74, CMD_FILE_LOAD },       { 75, CMD_FILE_SAVE },
    { 76, CMD_FILE_APPEND },     { 77, CMD_FILE_QUIT },
    { 78, CMD_FILE_EXEC },       { 82, CMD_FILE_RENAME },
    { 84, CMD_TITLE_SET },       { 88, CMD_FILER },
};

Command mvm_cmd_from_number(int num)
{
    for (size_t i = 0; i < sizeof(cmd_numbers) / sizeof(cmd_numbers[0]); i++)
        if (cmd_numbers[i].num == num) return cmd_numbers[i].cmd;
    return CMD_NONE;
}

/* The letter forms the manual documents for command functions, plus
 * mnemonics for the rest (see WinVZEditor/README.md for the table). */
static const struct { int ch; int num; } cmd_letters[] = {
    { 'r', 35 }, { 'c', 36 }, { '_', 42 }, { 'U', 43 }, { 'M', 44 },
    { 'J', 45 }, { 'T', 63 }, { 'Y', 64 },
    { 'u', 5 },  { 'd', 6 },  { 'l', 7 },  { 'R', 8 },
    { 'w', 9 },  { 'W', 10 }, { 'h', 11 }, { 'e', 12 },
    { 'i', 13 }, { 'b', 14 }, { 'x', 15 }, { 'f', 16 },
    { 'F', 17 }, { 'k', 18 }, { 'K', 19 }, { 'z', 20 },
    { 't', 21 }, { 'B', 46 }, { 'y', 47 }, { 'j', 48 },
    { 'g', 55 }, { 'a', 56 }, { 'L', 59 }, { 'o', 70 },
    { 's', 75 }, { 'q', 77 }, { 'n', 72 }, { 'C', 73 },
    { 'm', 2 },  { 'E', 78 }, { 'X', 88 },
};

int mvm_cmd_letter_to_number(int ch)
{
    for (size_t i = 0; i < sizeof(cmd_letters) / sizeof(cmd_letters[0]); i++)
        if (cmd_letters[i].ch == ch) return cmd_letters[i].num;
    return -1;
}


/* Reverse lookup, used when recording a keyboard macro so the recording
 * reads like a DEF file. Returns -1 when the command has no VZ number. */
int mvm_number_from_cmd(Command cmd)
{
    for (size_t i = 0; i < sizeof(cmd_numbers) / sizeof(cmd_numbers[0]); i++)
        if (cmd_numbers[i].cmd == cmd) return cmd_numbers[i].num;
    return -1;
}
