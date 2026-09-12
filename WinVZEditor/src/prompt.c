/*
 * prompt.c - one-line input windows, confirmations and pop-up menus.
 * See prompt.h.
 *
 * All reads go through input_next_key() rather than the console
 * directly, so a replaying keyboard macro can answer prompts too.
 */
#include "prompt.h"
#include "screen.h"
#include "input.h"

#include <stdio.h>
#include <string.h>

PromptHistory hist_file;
PromptHistory hist_search;
PromptHistory hist_replace;
PromptHistory hist_command;
PromptHistory hist_macro;

void prompt_history_add(PromptHistory *h, const char *s)
{
    if (!h || !s || !*s) return;
    /* Move an existing identical entry to the front instead of
     * duplicating it. */
    for (int i = 0; i < h->count; i++) {
        if (strcmp(h->items[i], s) == 0) {
            for (int k = i; k > 0; k--)
                memcpy(h->items[k], h->items[k - 1], SEARCH_MAX);
            snprintf(h->items[0], SEARCH_MAX, "%s", s);
            return;
        }
    }
    if (h->count < PROMPT_HIST_MAX) h->count++;
    for (int k = h->count - 1; k > 0; k--)
        memcpy(h->items[k], h->items[k - 1], SEARCH_MAX);
    snprintf(h->items[0], SEARCH_MAX, "%s", s);
}

int prompt_line(const char *prompt, char *out, size_t outsz, PromptHistory *hist)
{
    size_t len = strlen(out);
    size_t cur = len;
    int hist_idx = -1;

    for (;;) {
        screen_prompt(prompt, out, cur);

        KeyInput k;
        /* Input ended: treat it as a cancel rather than spinning. */
        if (!input_next_key(&k)) return 0;

        if (k.vk == VZK_RETURN) {
            if (hist) prompt_history_add(hist, out);
            return 1;
        }
        if (k.vk == VZK_ESCAPE) return 0;

        if (k.vk == VZK_BACK) {
            if (cur > 0) {
                size_t p = utf8_prev(out, len, cur);
                memmove(out + p, out + cur, len - cur + 1);
                len -= cur - p;
                cur = p;
            }
            continue;
        }
        if (k.vk == VZK_DELETE) {
            if (cur < len) {
                size_t n = utf8_next(out, len, cur);
                memmove(out + cur, out + n, len - n + 1);
                len -= n - cur;
            }
            continue;
        }
        if (k.vk == VZK_LEFT)  { if (cur > 0) cur = utf8_prev(out, len, cur); continue; }
        if (k.vk == VZK_RIGHT) { if (cur < len) cur = utf8_next(out, len, cur); continue; }
        if (k.vk == VZK_HOME)  { cur = 0; continue; }
        if (k.vk == VZK_END)   { cur = len; continue; }

        if (k.vk == VZK_UP || k.vk == VZK_DOWN) {
            if (!hist || hist->count == 0) continue;
            if (k.vk == VZK_UP) {
                if (hist_idx + 1 < hist->count) hist_idx++;
            } else {
                if (hist_idx > 0) hist_idx--;
                else { hist_idx = -1; out[0] = 0; len = cur = 0; continue; }
            }
            snprintf(out, outsz, "%s", hist->items[hist_idx]);
            len = strlen(out);
            cur = len;
            continue;
        }

        if (k.ch >= 0x20 && k.ch != 0x7F) {
            char enc[4];
            int n = utf8_encode(k.ch, enc);
            if (len + (size_t)n + 1 < outsz) {
                memmove(out + cur + n, out + cur, len - cur + 1);
                memcpy(out + cur, enc, (size_t)n);
                len += (size_t)n;
                cur += (size_t)n;
            }
        }
    }
}

int prompt_confirm(const char *message)
{
    for (;;) {
        screen_prompt(message, "", 0);
        KeyInput k;
        if (!input_next_key(&k)) return -1;
        if (k.vk == VZK_ESCAPE) return -1;
        if (k.ch == 'y' || k.ch == 'Y' || k.vk == VZK_RETURN) return 1;
        if (k.ch == 'n' || k.ch == 'N' || k.ch == ' ') return 0;
    }
}

int prompt_key(const char *message)
{
    for (;;) {
        screen_prompt(message, "", 0);
        KeyInput k;
        if (!input_next_key(&k)) return -1;
        if (k.vk == VZK_ESCAPE) return -1;
        if (k.ch != 0) return k.ch;
    }
}

int prompt_menu(const char *title, const char *const *items, int count)
{
    int sel = 0;
    for (;;) {
        screen_menu(title, items, count, sel);
        KeyInput k;
        if (!input_next_key(&k)) return -1;

        if (k.vk == VZK_ESCAPE) return -1;
        if (k.vk == VZK_RETURN) return sel;
        if (k.vk == VZK_UP)   { sel = (sel > 0) ? sel - 1 : count - 1; continue; }
        if (k.vk == VZK_DOWN) { sel = (sel + 1) % count; continue; }

        /* First letter selects, the way VZ's menus work. */
        if (k.ch > 0x20 && k.ch < 0x7F) {
            int want = (k.ch >= 'a' && k.ch <= 'z') ? k.ch - 'a' + 'A' : k.ch;
            for (int i = 0; i < count; i++) {
                const char *s = items[i];
                while (*s == ' ') s++;
                int c = (*s >= 'a' && *s <= 'z') ? *s - 'a' + 'A' : *s;
                if (c == want) return i;
            }
        }
    }
}
