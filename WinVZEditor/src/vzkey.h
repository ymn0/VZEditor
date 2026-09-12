/*
 * vzkey.h - platform-neutral key codes.
 *
 * The editor used to carry Win32 virtual-key codes around, which tied
 * the key tables, the prompts and the macro recorder to <windows.h>.
 * They now speak these codes instead, and each platform backend
 * translates what it reads into them (see platform.h, term_read_key).
 *
 * Printable keys report their uppercase ASCII in `vk` - 'A'..'Z',
 * '0'..'9' - the way VZ's own command table is written, so the tables in
 * input.c read the same as before. Only the keys with no character get
 * a code of their own, above the ASCII range.
 */
#ifndef VZWIN_VZKEY_H
#define VZWIN_VZKEY_H

enum {
    VZK_NONE = 0,

    VZK_BACK = 0x101,
    VZK_TAB,
    VZK_RETURN,
    VZK_ESCAPE,
    VZK_PRIOR,          /* PgUp */
    VZK_NEXT,           /* PgDn */
    VZK_END,
    VZK_HOME,
    VZK_LEFT,
    VZK_UP,
    VZK_RIGHT,
    VZK_DOWN,
    VZK_INSERT,
    VZK_DELETE,

    VZK_F1, VZK_F2,  VZK_F3,  VZK_F4,
    VZK_F5, VZK_F6,  VZK_F7,  VZK_F8,
    VZK_F9, VZK_F10, VZK_F11, VZK_F12,

    /* The punctuation keys VZ binds by position rather than character. */
    VZK_OEM_4,          /* [ { */
    VZK_OEM_6,          /* ] } */
    VZK_OEM_MINUS       /* - _ */
};

typedef struct {
    int vk;     /* one of the codes above, or an uppercase ASCII key */
    int ch;     /* Unicode codepoint, 0 when the key produces none */
    int ctrl;
    int shift;
    int alt;
} KeyInput;

#endif /* VZWIN_VZKEY_H */
