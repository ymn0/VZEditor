/*
 * term_posix.c - the terminal on Linux and other POSIX systems.
 *
 * Where the Windows backend talks to the console API, this one puts the
 * terminal in raw mode with termios and writes ANSI escape sequences.
 * The cell grid above it is the same, so what reaches the terminal is
 * the same runs of text at the same positions.
 *
 * Two things a terminal makes harder than the Windows console:
 *
 *   - Keys arrive as byte sequences, not as key events with modifier
 *     flags, so decode_escape() below turns them back into VZK_* codes.
 *     Some combinations simply do not exist over a terminal (see the
 *     note on Ctrl+[ in the README).
 *   - A resize arrives as SIGWINCH rather than as an input event, so the
 *     handler sets a flag that the blocking read checks.
 */
#include "platform.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <termios.h>
#include <unistd.h>

static struct termios g_saved;
static int g_have_saved;
static volatile sig_atomic_t g_resized;

/* Output is gathered here and written in one go, so a frame does not
 * arrive in pieces and flicker. */
static char *g_out;
static size_t g_out_len, g_out_cap;

static int g_cur_attr = -1;

static void out_reserve(size_t n)
{
    if (g_out_len + n <= g_out_cap) return;
    size_t cap = g_out_cap ? g_out_cap * 2 : 8192;
    while (cap < g_out_len + n) cap *= 2;
    char *p = (char *)realloc(g_out, cap);
    if (!p) return;
    g_out = p;
    g_out_cap = cap;
}

static void out_write(const char *s, size_t n)
{
    out_reserve(n);
    if (g_out_len + n > g_out_cap) return;
    memcpy(g_out + g_out_len, s, n);
    g_out_len += n;
}

static void out_str(const char *s) { out_write(s, strlen(s)); }

static void on_winch(int sig)
{
    (void)sig;
    g_resized = 1;
}

/* The SGR sequence for each attribute. The palette is deliberately
 * plain: the editor's own colours should not fight the user's theme. */
static const char *sgr_of(int attr)
{
    switch (attr) {
    case VZ_ATTR_REVERSE:   return "\033[0;7m";
    case VZ_ATTR_DIM:       return "\033[0;2m";
    case VZ_ATTR_SELECTED:  return "\033[0;1;32m";
    case VZ_ATTR_DIRECTORY: return "\033[0;1;36m";
    default:                return "\033[0m";
    }
}

void term_init(void)
{
    if (tcgetattr(STDIN_FILENO, &g_saved) == 0) g_have_saved = 1;

    struct termios raw = g_saved;
    /* Raw enough that the editor sees every key: no canonical mode, no
     * echo, and no signal characters - VZ binds Ctrl+C itself
     * (Manual appendix #36). */
    raw.c_iflag &= (tcflag_t)~(IXON | ICRNL | INLCR | IGNCR | BRKINT | ISTRIP);
    raw.c_lflag &= (tcflag_t)~(ICANON | ECHO | ISIG | IEXTEN);
    raw.c_oflag &= (tcflag_t)~(OPOST);
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw);

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_winch;
    sigaction(SIGWINCH, &sa, NULL);

    /* Alternate screen, so the shell's scrollback survives the session. */
    out_str("\033[?1049h\033[2J");
    term_flush();
    g_cur_attr = -1;
}

void term_shutdown(void)
{
    out_str("\033[0m\033[?25h\033[?1049l");
    term_flush();
    if (g_have_saved) tcsetattr(STDIN_FILENO, TCSAFLUSH, &g_saved);
    free(g_out);
    g_out = NULL;
    g_out_len = g_out_cap = 0;
}

void term_get_size(int *cols, int *rows)
{
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col && ws.ws_row) {
        *cols = ws.ws_col;
        *rows = ws.ws_row;
    } else {
        const char *c = getenv("COLUMNS"), *r = getenv("LINES");
        *cols = c ? atoi(c) : 80;
        *rows = r ? atoi(r) : 25;
    }
    if (*cols < 8) *cols = 8;
    if (*rows < 4) *rows = 4;
}

void term_draw_run(int x, int y, int attr, const char *utf8, size_t len)
{
    if (attr < 0 || attr >= VZ_ATTR_COUNT) attr = VZ_ATTR_NORMAL;

    char pos[32];
    snprintf(pos, sizeof(pos), "\033[%d;%dH", y + 1, x + 1);
    out_str(pos);
    if (attr != g_cur_attr) {
        out_str(sgr_of(attr));
        g_cur_attr = attr;
    }
    out_write(utf8, len);
}

void term_set_cursor(int x, int y)
{
    char pos[32];
    snprintf(pos, sizeof(pos), "\033[0m\033[%d;%dH", y + 1, x + 1);
    out_str(pos);
    g_cur_attr = VZ_ATTR_NORMAL;
}

void term_flush(void)
{
    size_t off = 0;
    while (off < g_out_len) {
        ssize_t w = write(STDOUT_FILENO, g_out + off, g_out_len - off);
        if (w <= 0) {
            if (errno == EINTR) continue;
            break;
        }
        off += (size_t)w;
    }
    g_out_len = 0;
}

void term_suspend(void)
{
    out_str("\033[0m\033[?1049l\033[?25h");
    term_flush();
    if (g_have_saved) tcsetattr(STDIN_FILENO, TCSAFLUSH, &g_saved);
}

void term_resume(void)
{
    struct termios raw;
    if (tcgetattr(STDIN_FILENO, &raw) == 0) {
        raw.c_iflag &= (tcflag_t)~(IXON | ICRNL | INLCR | IGNCR | BRKINT | ISTRIP);
        raw.c_lflag &= (tcflag_t)~(ICANON | ECHO | ISIG | IEXTEN);
        raw.c_oflag &= (tcflag_t)~(OPOST);
        raw.c_cc[VMIN] = 1;
        raw.c_cc[VTIME] = 0;
        tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw);
    }
    out_str("\033[?1049h\033[2J");
    term_flush();
    g_cur_attr = -1;
}

/* ---------------- keys ---------------- */

/* Bytes read while looking ahead that turned out not to belong to an
 * escape sequence. VZ's own commands are ESC followed by a letter, so
 * the letter has to survive the look-ahead that decides whether this is
 * a cursor key. */
static int g_pending[8];
static int g_pending_n;

static void push_back(int c)
{
    if (g_pending_n < (int)(sizeof(g_pending) / sizeof(g_pending[0])))
        g_pending[g_pending_n++] = c;
}

/* Reads one byte. Returns -1 at end of input, -2 when a resize
 * interrupted the wait. `wait_ms` < 0 blocks. */
static int read_byte(int wait_ms)
{
    if (g_pending_n > 0) {
        int c = g_pending[0];
        for (int i = 1; i < g_pending_n; i++) g_pending[i - 1] = g_pending[i];
        g_pending_n--;
        return c;
    }
    if (wait_ms >= 0) {
        struct timeval tv;
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(STDIN_FILENO, &fds);
        tv.tv_sec = wait_ms / 1000;
        tv.tv_usec = (wait_ms % 1000) * 1000;
        int r = select(STDIN_FILENO + 1, &fds, NULL, NULL, &tv);
        if (r <= 0) return -1;
    }
    unsigned char c;
    for (;;) {
        ssize_t n = read(STDIN_FILENO, &c, 1);
        if (n == 1) return (int)c;
        if (n == 0) return -1;
        if (errno == EINTR) {
            if (g_resized) return -2;
            continue;
        }
        return -1;
    }
}

/* xterm reports modifiers as a parameter: 1 = none, 2 = shift,
 * 3 = alt, 5 = ctrl, and the combinations added together minus one. */
static void apply_mods(KeyInput *k, int mod)
{
    if (mod <= 1) return;
    mod -= 1;
    k->shift = (mod & 1) ? 1 : 0;
    k->alt   = (mod & 2) ? 1 : 0;
    k->ctrl  = (mod & 4) ? 1 : 0;
}

/* Decodes what follows an ESC. Returns 1 when *k was filled. */
static int decode_escape(KeyInput *k)
{
    int c = read_byte(25);       /* nothing within 25ms means a bare ESC */
    if (c < 0) {
        k->vk = VZK_ESCAPE;
        return 1;
    }

    if (c == 'O') {
        /* SS3: the function keys on some terminals. */
        int d = read_byte(25);
        switch (d) {
        case 'P': k->vk = VZK_F1; return 1;
        case 'Q': k->vk = VZK_F2; return 1;
        case 'R': k->vk = VZK_F3; return 1;
        case 'S': k->vk = VZK_F4; return 1;
        case 'H': k->vk = VZK_HOME; return 1;
        case 'F': k->vk = VZK_END; return 1;
        default: break;
        }
        /* Not a sequence we know. Give both bytes back so they are read
         * as ordinary keys - "ESC O" is VZ's Open command. */
        if (d >= 0) push_back(d);
        push_back('O');
        k->vk = VZK_ESCAPE;
        return 1;
    }

    if (c != '[') {
        /* ESC followed by something else. That is how VZ's ESC-prefixed
         * commands are typed, and the editor reads the second key
         * itself, so report the ESC and hand the byte back. */
        push_back(c);
        k->vk = VZK_ESCAPE;
        return 1;
    }

    /* CSI: "\033[" params [;mod] final */
    int params[4] = { 0, 0, 0, 0 };
    int np = 0;
    int final = 0;
    for (;;) {
        int d = read_byte(50);
        if (d < 0) { push_back('['); k->vk = VZK_ESCAPE; return 1; }
        if (d >= '0' && d <= '9') {
            if (np < 4) params[np] = params[np] * 10 + (d - '0');
            continue;
        }
        if (d == ';') { if (np < 3) np++; continue; }
        final = d;
        break;
    }
    int mod = (np >= 1) ? params[1] : 0;

    switch (final) {
    case 'A': k->vk = VZK_UP; apply_mods(k, mod); return 1;
    case 'B': k->vk = VZK_DOWN; apply_mods(k, mod); return 1;
    case 'C': k->vk = VZK_RIGHT; apply_mods(k, mod); return 1;
    case 'D': k->vk = VZK_LEFT; apply_mods(k, mod); return 1;
    case 'H': k->vk = VZK_HOME; apply_mods(k, mod); return 1;
    case 'F': k->vk = VZK_END; apply_mods(k, mod); return 1;
    case 'Z': k->vk = VZK_TAB; k->shift = 1; return 1;   /* back-tab */
    case '~':
        switch (params[0]) {
        case 1: case 7:  k->vk = VZK_HOME; break;
        case 2:  k->vk = VZK_INSERT; break;
        case 3:  k->vk = VZK_DELETE; break;
        case 4: case 8:  k->vk = VZK_END; break;
        case 5:  k->vk = VZK_PRIOR; break;
        case 6:  k->vk = VZK_NEXT; break;
        case 11: k->vk = VZK_F1; break;
        case 12: k->vk = VZK_F2; break;
        case 13: k->vk = VZK_F3; break;
        case 14: k->vk = VZK_F4; break;
        case 15: k->vk = VZK_F5; break;
        case 17: k->vk = VZK_F6; break;
        case 18: k->vk = VZK_F7; break;
        case 19: k->vk = VZK_F8; break;
        case 20: k->vk = VZK_F9; break;
        case 21: k->vk = VZK_F10; break;
        case 23: k->vk = VZK_F11; break;
        case 24: k->vk = VZK_F12; break;
        default: k->vk = VZK_NONE; return 1;
        }
        apply_mods(k, mod);
        return 1;
    default:
        k->vk = VZK_NONE;
        return 1;
    }
}

/* How many bytes a UTF-8 sequence starting with `c` has. */
static int utf8_len_of(unsigned char c)
{
    if (c < 0x80) return 1;
    if ((c & 0xE0) == 0xC0) return 2;
    if ((c & 0xF0) == 0xE0) return 3;
    if ((c & 0xF8) == 0xF0) return 4;
    return 1;
}

int term_read_key(KeyInput *out)
{
    if (g_resized) { g_resized = 0; return -1; }

    int c = read_byte(-1);
    if (c == -2) { g_resized = 0; return -1; }
    if (c < 0) return 0;

    memset(out, 0, sizeof(*out));

    if (c == 0x1B) return decode_escape(out) ? 1 : 0;

    if (c == 0x0D || c == 0x0A) { out->vk = VZK_RETURN; return 1; }
    if (c == 0x09) { out->vk = VZK_TAB; return 1; }
    if (c == 0x7F || c == 0x08) { out->vk = VZK_BACK; return 1; }

    if (c >= 0x01 && c <= 0x1A) {
        /* Ctrl + letter. Return, Tab and Backspace were taken above,
         * which is also how VZ binds those three. */
        out->vk = 'A' + c - 1;
        out->ctrl = 1;
        return 1;
    }
    if (c == 0x1D) { out->vk = VZK_OEM_6; out->ctrl = 1; return 1; }  /* Ctrl+] */
    if (c == 0x1F) { out->vk = VZK_OEM_MINUS; out->ctrl = 1; return 1; } /* Ctrl+_ */
    if (c == 0x1C || c == 0x1E) { out->vk = VZK_NONE; return 1; }

    /* A printable character, possibly multi-byte. */
    int n = utf8_len_of((unsigned char)c);
    unsigned char buf[4];
    buf[0] = (unsigned char)c;
    for (int i = 1; i < n; i++) {
        int d = read_byte(50);
        if (d < 0) { n = i; break; }
        buf[i] = (unsigned char)d;
    }

    int cp = buf[0];
    if (n == 2) cp = ((buf[0] & 0x1F) << 6) | (buf[1] & 0x3F);
    else if (n == 3) cp = ((buf[0] & 0x0F) << 12) | ((buf[1] & 0x3F) << 6) |
                          (buf[2] & 0x3F);
    else if (n == 4) cp = ((buf[0] & 0x07) << 18) | ((buf[1] & 0x3F) << 12) |
                          ((buf[2] & 0x3F) << 6) | (buf[3] & 0x3F);

    out->ch = cp;
    if (cp >= 'a' && cp <= 'z') out->vk = cp - 'a' + 'A';
    else if (cp < 0x80) out->vk = cp;
    return 1;
}
