/*
 * encoding.h - character-set detection and conversion.
 *
 * The original VZ was a Shift-JIS editor: every text file it shipped
 * with, and every file its users wrote, is CP932. This port keeps the
 * buffer in UTF-8 internally and converts on the way in and out, so
 * those files open and save unchanged while the rest of the editor only
 * has to deal with one encoding.
 */
#ifndef VZWIN_ENCODING_H
#define VZWIN_ENCODING_H

#include <stddef.h>
#include "editor.h"

/* Guesses the encoding of a file image: a BOM decides it outright,
 * otherwise well-formed UTF-8 is taken as UTF-8 and anything else as
 * Shift-JIS. */
Encoding encoding_detect(const unsigned char *data, size_t len);

/* Number of BOM bytes at the start of `data` for `enc` (0 when none). */
size_t encoding_bom_size(const unsigned char *data, size_t len, Encoding enc);

/* Converts a file image to a malloc'd, NUL-terminated UTF-8 buffer.
 * Returns NULL on failure. Any BOM must already be skipped by the
 * caller using encoding_bom_size(). */
char *encoding_to_utf8(const unsigned char *data, size_t len, Encoding enc,
                       size_t *out_len);

/* Converts UTF-8 text to a malloc'd file image in `enc`, including the
 * BOM where the encoding calls for one. Returns NULL on failure. */
unsigned char *encoding_from_utf8(const char *utf8, size_t len, Encoding enc,
                                  size_t *out_len);

const char *encoding_name(Encoding enc);
int encoding_from_name(const char *name, Encoding *out);

#endif /* VZWIN_ENCODING_H */
