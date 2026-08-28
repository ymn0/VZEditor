/*
 * mexpr.c - the macro expression evaluator (Manual 11.3).
 *
 * The operator precedence is VZ's, not C's. The manual lists the binary
 * operators in decreasing precedence and notes that this differs from
 * ordinary arithmetic - "+" binds tighter than "-", and the shifts and
 * bitwise operators bind tighter than "*". That is reproduced exactly,
 * because macros written for VZ depend on it.
 *
 * All values are 16-bit signed, as in the original.
 */
#include "macrovm.h"

#include <stdlib.h>
#include <string.h>

/* ---------------- data area helpers ---------------- */

static unsigned short clamp_addr(unsigned a)
{
    return (unsigned short)(a % MVM_DATA_SIZE);
}

static int mem8_get(MacroVM *vm, unsigned a)
{
    return vm->data[clamp_addr(a)];
}

static void mem8_set(MacroVM *vm, unsigned a, short v)
{
    vm->data[clamp_addr(a)] = (unsigned char)(v & 0xFF);
}

static short mem16_get(MacroVM *vm, unsigned a)
{
    unsigned short lo = vm->data[clamp_addr(a)];
    unsigned short hi = vm->data[clamp_addr(a + 1)];
    return (short)(lo | (hi << 8));
}

static void mem16_set(MacroVM *vm, unsigned a, short v)
{
    vm->data[clamp_addr(a)] = (unsigned char)(v & 0xFF);
    vm->data[clamp_addr(a + 1)] = (unsigned char)((v >> 8) & 0xFF);
}

const char *mvm_str(MacroVM *vm, short ptr)
{
    unsigned a = clamp_addr((unsigned short)ptr);
    /* The area is kept NUL-terminated at the very end so this is safe. */
    vm->data[MVM_DATA_SIZE - 1] = 0;
    return (const char *)&vm->data[a];
}

short mvm_store_str(MacroVM *vm, const char *s, size_t n)
{
    if (vm->strtop + n + 1 >= MVM_DATA_SIZE) vm->strtop = MVM_OFF_STRINGS;
    unsigned short at = vm->strtop;
    for (size_t i = 0; i < n; i++) vm->data[clamp_addr(at + i)] = (unsigned char)s[i];
    vm->data[clamp_addr(at + n)] = 0;
    vm->strtop = (unsigned short)(at + n + 1);
    return (short)at;
}

/* ---------------- lvalues ---------------- */

typedef enum { LV_NONE = 0, LV_VAR, LV_MEM8, LV_MEM16 } LvKind;

typedef struct {
    LvKind kind;
    char name[3];   /* LV_VAR */
    size_t nlen;
    unsigned addr;  /* LV_MEM8 / LV_MEM16 */
} Lvalue;

static short lv_get(MacroVM *vm, const Lvalue *lv)
{
    short v = 0;
    switch (lv->kind) {
    case LV_VAR:   mvm_var_get(vm, lv->name, lv->nlen, &v); break;
    case LV_MEM8:  v = (short)mem8_get(vm, lv->addr); break;
    case LV_MEM16: v = mem16_get(vm, lv->addr); break;
    default: break;
    }
    return v;
}

static void lv_set(MacroVM *vm, const Lvalue *lv, short v)
{
    switch (lv->kind) {
    case LV_VAR:   mvm_var_set(vm, lv->name, lv->nlen, v); break;
    case LV_MEM8:  mem8_set(vm, lv->addr, v); break;
    case LV_MEM16: mem16_set(vm, lv->addr, v); break;
    default: break;
    }
}

/* ---------------- lexer helpers ---------------- */

typedef struct {
    MacroVM *vm;
    const char *s;
    size_t len, pos;
} Ex;

static void skip_ws(Ex *E)
{
    while (E->pos < E->len) {
        char c = E->s[E->pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') { E->pos++; continue; }
        if (c == ';') { /* comment to end of line */
            while (E->pos < E->len && E->s[E->pos] != '\n') E->pos++;
            continue;
        }
        break;
    }
}

static int peek(Ex *E) { return (E->pos < E->len) ? (unsigned char)E->s[E->pos] : -1; }
static int peek2(Ex *E) { return (E->pos + 1 < E->len) ? (unsigned char)E->s[E->pos + 1] : -1; }

static int is_alpha(int c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}
static int is_digit(int c) { return c >= '0' && c <= '9'; }

static int lower(int c) { return (c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c; }

/* ---------------- operator table ---------------- */

/* Manual 11.3: listed in decreasing precedence. Each operator gets its
 * own level, so level 0 is the tightest binding. */
typedef enum {
    OP_PTRW,   /* p..i : word ptr, (int  *)p [i] */
    OP_PTRB,   /* p.i  : byte ptr, (char *)p [i] */
    OP_SHL, OP_SHR, OP_AND, OP_XOR, OP_OR,
    OP_MUL, OP_DIV, OP_MOD, OP_ADD, OP_SUB,
    OP_LT, OP_LE, OP_GT, OP_GE, OP_EQ, OP_NE,
    OP_LAND, OP_LXOR, OP_LOR,
    OP_COUNT
} BinOp;

static const struct { const char *text; BinOp op; } binops[] = {
    /* Longest match first within the same starting character. */
    { "..", OP_PTRW },
    { ".",  OP_PTRB },
    { "<<", OP_SHL },
    { ">>", OP_SHR },
    { "&&", OP_LAND },
    { "&",  OP_AND },
    { "^^", OP_LXOR },
    { "^",  OP_XOR },
    { "||", OP_LOR },
    { "|",  OP_OR },
    { "*",  OP_MUL },
    { "/",  OP_DIV },
    { "%",  OP_MOD },
    { "+",  OP_ADD },
    { "-",  OP_SUB },
    { "<=", OP_LE },
    { "<",  OP_LT },
    { ">=", OP_GE },
    { ">",  OP_GT },
    { "==", OP_EQ },
    { "!=", OP_NE },
};

/* Precedence level of each operator, in the manual's order. */
static int op_prec(BinOp op)
{
    static const BinOp order[] = {
        OP_PTRW, OP_PTRB, OP_SHL, OP_SHR, OP_AND, OP_XOR, OP_OR,
        OP_MUL, OP_DIV, OP_MOD, OP_ADD, OP_SUB,
        OP_LT, OP_LE, OP_GT, OP_GE, OP_EQ, OP_NE,
        OP_LAND, OP_LXOR, OP_LOR
    };
    for (int i = 0; i < (int)(sizeof(order) / sizeof(order[0])); i++)
        if (order[i] == op) return i;
    return 99;
}

/* Tries to read a binary operator. Returns 1 and fills *op / *adv. */
static int match_binop(Ex *E, BinOp *op, size_t *adv)
{
    if (E->pos >= E->len) return 0;
    /* An assignment must not be taken for a comparison. */
    for (size_t i = 0; i < sizeof(binops) / sizeof(binops[0]); i++) {
        size_t n = strlen(binops[i].text);
        if (E->pos + n > E->len) continue;
        if (memcmp(E->s + E->pos, binops[i].text, n) != 0) continue;
        /* "==" is an operator, but "=" alone is assignment; the table
         * has no bare "=", so nothing to do. Guard "<=" vs "<" etc. by
         * table order. Also reject "op=" forms like "+=" or "&=". */
        if (n == 1 && E->pos + 1 < E->len && E->s[E->pos + 1] == '=') {
            char c = binops[i].text[0];
            if (c == '&' || c == '^' || c == '|' || c == '*' || c == '/' ||
                c == '%' || c == '+' || c == '-')
                return 0;  /* compound assignment, not a binary operator */
        }
        *op = binops[i].op;
        *adv = n;
        return 1;
    }
    return 0;
}

/* ---------------- parsing ---------------- */

static short parse_assign(Ex *E);
static short parse_binary(Ex *E, int maxprec);

/* Reads a variable name (1 or 2 letters). Returns its length. */
static size_t read_name(Ex *E, char out[3])
{
    size_t n = 0;
    if (E->pos < E->len && is_alpha(peek(E))) {
        out[n++] = (char)lower(E->s[E->pos++]);
        if (E->pos < E->len && is_alpha(peek(E))) {
            /* Two-letter names only; a third letter is not part of it. */
            out[n++] = (char)lower(E->s[E->pos++]);
        }
    }
    out[n] = 0;
    return n;
}

/* Decides whether '+', '-' or '!' after a variable is a postfix unary
 * operator or the start of a binary operation. It is binary when an
 * operand follows immediately. */
static int postfix_follows_operand(Ex *E, size_t at)
{
    if (at >= E->len) return 0;
    int c = (unsigned char)E->s[at];
    return is_digit(c) || is_alpha(c) || c == '$' || c == '\'' || c == '"' ||
           c == '(' || c == '#' || c == '-';
}

/* Applies the postfix unary operators of Manual 11.3. */
static short apply_postfix(Ex *E, Lvalue *lv, short val)
{
    MacroVM *vm = E->vm;
    for (;;) {
        int c = peek(E), c2 = peek2(E);

        if (c == '+' && c2 == '+') {           /* a++ : a = a + 1 */
            E->pos += 2;
            val = (short)(val + 1);
            lv_set(vm, lv, val);
            continue;
        }
        if (c == '-' && c2 == '-') {           /* a-- : a = a - 1 */
            E->pos += 2;
            val = (short)(val - 1);
            lv_set(vm, lv, val);
            continue;
        }
        if (c == '!' && c2 == '!') {           /* a!! : swap the bytes */
            E->pos += 2;
            val = (short)(((unsigned short)val >> 8) | ((unsigned short)val << 8));
            lv_set(vm, lv, val);
            continue;
        }
        if (c == '~') {                        /* a~ : a = ~a */
            E->pos++;
            val = (short)~val;
            lv_set(vm, lv, val);
            continue;
        }
        if (c == '[' && c2 == '=') break;      /* [= is an assignment */
        if (c == '[') {                        /* a[ : push a */
            E->pos++;
            if (vm->sp >= 2) {
                vm->sp = (unsigned short)(vm->sp - 2);
                mem16_set(vm, vm->sp, val);
            }
            continue;
        }
        if (c == ']') {                        /* a] : pop a */
            E->pos++;
            if (vm->sp + 2 <= MVM_DATA_SIZE) {
                val = mem16_get(vm, vm->sp);
                vm->sp = (unsigned short)(vm->sp + 2);
                lv_set(vm, lv, val);
            }
            continue;
        }
        if (c == '!' && c2 != '=') {           /* a! : a = !a */
            E->pos++;
            val = (short)(val ? 0 : 1);
            lv_set(vm, lv, val);
            continue;
        }
        if ((c == '+' || c == '-') && !postfix_follows_operand(E, E->pos + 1)) {
            /* a+ : a = 1   /   a- : a = 0 */
            E->pos++;
            val = (c == '+') ? 1 : 0;
            lv_set(vm, lv, val);
            continue;
        }
        break;
    }
    return val;
}

/* Parses a primary term, filling *lv when it is assignable. */
static short parse_primary(Ex *E, Lvalue *lv)
{
    MacroVM *vm = E->vm;
    lv->kind = LV_NONE;
    skip_ws(E);
    int c = peek(E);

    if (c < 0) return 0;

    if (c == '(') {
        E->pos++;
        short v = parse_assign(E);
        skip_ws(E);
        if (peek(E) == ')') E->pos++;
        return v;
    }

    if (c == '-') {                       /* the only prefix operator */
        E->pos++;
        Lvalue dummy;
        return (short)(-parse_primary(E, &dummy));
    }

    if (c == '$') {                       /* $hex */
        E->pos++;
        long v = 0;
        int any = 0;
        while (E->pos < E->len) {
            int d = peek(E), x;
            if (is_digit(d)) x = d - '0';
            else if (d >= 'a' && d <= 'f') x = d - 'a' + 10;
            else if (d >= 'A' && d <= 'F') x = d - 'A' + 10;
            else break;
            v = v * 16 + x;
            E->pos++;
            any = 1;
        }
        (void)any;
        return (short)v;
    }

    if (is_digit(c)) {                    /* decimal */
        long v = 0;
        while (E->pos < E->len && is_digit(peek(E))) {
            v = v * 10 + (peek(E) - '0');
            E->pos++;
        }
        return (short)v;
    }

    if (c == '\'') {                      /* 'c' - half or full width */
        E->pos++;
        int cp = 0;
        if (E->pos < E->len) {
            int n = utf8_decode(E->s, E->len, E->pos, &cp);
            if (n > 0) E->pos += (size_t)n;
        }
        if (peek(E) == '\'') E->pos++;
        return (short)cp;
    }

    if (c == '"') {                       /* "string" - value is its address */
        E->pos++;
        char buf[512];
        size_t n = 0;
        while (E->pos < E->len && E->s[E->pos] != '"') {
            if (n < sizeof(buf)) buf[n++] = E->s[E->pos];
            E->pos++;
        }
        if (E->pos < E->len) E->pos++;
        return mvm_store_str(vm, buf, n);
    }

    if (c == '#') {                       /* #nn / #a : command code */
        E->pos++;
        int num = -1;
        if (is_digit(peek(E))) {
            num = 0;
            while (E->pos < E->len && is_digit(peek(E))) {
                num = num * 10 + (peek(E) - '0');
                E->pos++;
            }
        } else if (E->pos < E->len) {
            num = mvm_cmd_letter_to_number((unsigned char)E->s[E->pos]);
            E->pos++;
        }
        if (num < 0) num = 0;
        /* Manual 11.3: a command code is its number plus 256. */
        return (short)(num + 256);
    }

    if (is_alpha(c)) {                    /* a variable */
        char name[3];
        size_t nlen = read_name(E, name);
        short v = 0;
        if (!mvm_var_get(vm, name, nlen, &v)) {
            /* An unknown name is a typo; stop rather than quietly
             * evaluating to zero. */
            editor_set_status(vm->ed, "Macro: unknown variable \"%s\"", name);
            vm->abort = 1;
            return 0;
        }
        lv->kind = LV_VAR;
        memcpy(lv->name, name, 3);
        lv->nlen = nlen;
        return apply_postfix(E, lv, v);
    }

    /* Not something we can read; consume it so we cannot loop. */
    E->pos++;
    return 0;
}

static short parse_binary(Ex *E, int maxprec)
{
    Lvalue lv;
    short left = parse_primary(E, &lv);

    for (;;) {
        if (E->vm->abort) return left;
        skip_ws(E);
        BinOp op;
        size_t adv;
        if (!match_binop(E, &op, &adv)) break;
        int prec = op_prec(op);
        if (prec > maxprec) break;

        E->pos += adv;
        /* Same precedence binds left to right. */
        short right = parse_binary(E, prec - 1);

        switch (op) {
        case OP_PTRB:  /* p.i  : (char *)p [i] */
            left = (short)mem8_get(E->vm, (unsigned short)left + (unsigned short)right);
            break;
        case OP_PTRW:  /* p..i : (int  *)p [i] */
            left = mem16_get(E->vm,
                             (unsigned short)left + (unsigned short)(right * 2));
            break;
        case OP_SHL:  left = (short)((unsigned short)left << (right & 15)); break;
        case OP_SHR:  left = (short)((unsigned short)left >> (right & 15)); break;
        case OP_AND:  left = (short)(left & right); break;
        case OP_XOR:  left = (short)(left ^ right); break;
        case OP_OR:   left = (short)(left | right); break;
        case OP_MUL:  left = (short)(left * right); break;
        case OP_DIV:  left = right ? (short)(left / right) : 0; break;
        case OP_MOD:  left = right ? (short)(left % right) : 0; break;
        case OP_ADD:  left = (short)(left + right); break;
        case OP_SUB:  left = (short)(left - right); break;
        case OP_LT:   left = (short)(left < right); break;
        case OP_LE:   left = (short)(left <= right); break;
        case OP_GT:   left = (short)(left > right); break;
        case OP_GE:   left = (short)(left >= right); break;
        case OP_EQ:   left = (short)(left == right); break;
        case OP_NE:   left = (short)(left != right); break;
        case OP_LAND: left = (short)(left && right); break;
        case OP_LXOR: left = (short)(!!left ^ !!right); break;
        case OP_LOR:  left = (short)(left || right); break;
        default: break;
        }
    }
    return left;
}

/* Reads an lvalue at the current position, or returns 0 leaving the
 * position untouched. */
static int try_lvalue(Ex *E, Lvalue *lv)
{
    size_t save = E->pos;
    skip_ws(E);
    if (!is_alpha(peek(E))) { E->pos = save; return 0; }

    char name[3];
    size_t nlen = read_name(E, name);
    short probe;
    if (!mvm_var_get(E->vm, name, nlen, &probe)) { E->pos = save; return 0; }

    /* A pointer target: p.i = x  or  p..i = x */
    skip_ws(E);
    if (peek(E) == '.') {
        int wordptr = (peek2(E) == '.');
        E->pos += wordptr ? 2 : 1;
        short idx = parse_binary(E, 0);   /* index binds tightest */
        lv->kind = wordptr ? LV_MEM16 : LV_MEM8;
        lv->addr = (unsigned short)probe + (unsigned short)(wordptr ? idx * 2 : idx);
        return 1;
    }

    lv->kind = LV_VAR;
    memcpy(lv->name, name, 3);
    lv->nlen = nlen;
    return 1;
}

/* Assignment operators of Manual 11.3, lowest precedence. */
static short parse_assign(Ex *E)
{
    size_t save = E->pos;
    Lvalue lv;

    if (try_lvalue(E, &lv)) {
        skip_ws(E);
        int c = peek(E), c2 = peek2(E);
        int kind = -1;
        size_t adv = 0;

        if (c == '=' && c2 != '=') { kind = 0; adv = 1; }
        else if (c2 == '=' && (c == '&' || c == '^' || c == '|' || c == '*' ||
                               c == '/' || c == '%' || c == '+' || c == '-' ||
                               c == '[')) {
            kind = c;
            adv = 2;
        }

        if (kind >= 0) {
            E->pos += adv;
            short rhs = parse_assign(E);
            short cur = lv_get(E->vm, &lv);
            short out;
            switch (kind) {
            case 0:   out = rhs; break;
            case '&': out = (short)(cur & rhs); break;
            case '^': out = (short)(cur ^ rhs); break;
            case '|': out = (short)(cur | rhs); break;
            case '*': out = (short)(cur * rhs); break;
            case '/': out = rhs ? (short)(cur / rhs) : 0; break;
            case '%': out = rhs ? (short)(cur % rhs) : 0; break;
            case '+': out = (short)(cur + rhs); break;
            case '-': out = (short)(cur - rhs); break;
            case '[':  /* [= : push the old value, then assign */
                if (E->vm->sp >= 2) {
                    E->vm->sp = (unsigned short)(E->vm->sp - 2);
                    mem16_set(E->vm, E->vm->sp, cur);
                }
                out = rhs;
                break;
            default:  out = rhs; break;
            }
            lv_set(E->vm, &lv, out);
            return out;
        }
    }

    E->pos = save;
    return parse_binary(E, OP_COUNT);
}

/* ---------------- public entry points ---------------- */

short mvm_eval(MacroVM *vm, const char *s, size_t len, size_t *pos)
{
    Ex E;
    E.vm = vm;
    E.s = s;
    E.len = len;
    E.pos = *pos;
    short v = parse_assign(&E);
    *pos = E.pos;
    return v;
}

int mvm_args(MacroVM *vm, const char *s, size_t len, size_t *pos,
             short *out, int maxargs)
{
    Ex E;
    E.vm = vm;
    E.s = s;
    E.len = len;
    E.pos = *pos;

    int n = 0;
    skip_ws(&E);
    if (peek(&E) == ')') { E.pos++; *pos = E.pos; return 0; }

    for (;;) {
        short v = parse_assign(&E);
        if (n < maxargs) out[n] = v;
        n++;
        skip_ws(&E);
        if (peek(&E) == ',') { E.pos++; continue; }
        if (peek(&E) == ')') { E.pos++; break; }
        if (E.pos >= E.len) break;
        /* Unexpected character: skip it so we cannot spin. */
        E.pos++;
    }
    *pos = E.pos;
    return n;
}
