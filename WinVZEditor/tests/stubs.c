/* Stand-ins for the two entry points the interpreter calls out through,
   so the control flow can be tested without the console layer. */
#include "macrovm.h"
int mvm_command(MacroVM *vm, int cmdnum, int has_arg, short arg)
{ (void)cmdnum; (void)has_arg; (void)arg; vm->r = 0; return 1; }
int mvm_sysfunc(MacroVM *vm, int c1, int c2, const char *s, size_t len, size_t *pos)
{ (void)vm; (void)c1; (void)c2; (void)s; (void)len; (void)pos; return 1; }
