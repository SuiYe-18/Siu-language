/* Siu UTF-8 infrastructure (docs/07 sec 5)
 * Convention: all lengths/indices are by Unicode code point; the byte length and code point count are both cached internally.
 */
#ifndef SIU_UTF8_H
#define SIU_UTF8_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

/* Validate the whole UTF-8 run. Returns 0 if valid; otherwise returns the offset of the first invalid byte (0-based).
 * The leading BOM (EF BB BF) is allowed and skipped by the caller; this function does not treat the BOM specially. */
size_t utf8_validate(const unsigned char *buf, size_t len);

/* Count the number of code points (input must be already-valid UTF-8) */
size_t utf8_count_cp(const char *s, size_t len_bytes);

/* Decode the code point at at; on success return true and write *cp and *next (byte offset of the next code point).
 * at out of bounds or illegal byte returns false. */
bool utf8_decode_at(const char *s, size_t len, size_t at, uint32_t *cp, size_t *next);

/* Encode a code point as UTF-8; returns a malloc'd NUL-terminated buffer, *out_len is the byte count (may be NULL) */
char *utf8_encode_cp(uint32_t cp, size_t *out_len);

/* Byte offset of the cp_index-th code point; returns len_bytes when cp_index equals the total code point count.
 * Out of bounds returns (size_t)-1. */
size_t utf8_byte_of_cp(const char *s, size_t len_bytes, size_t cp_index);

/* Append a code point to the buffer (append, no allocation); returns the number of bytes written; illegal code point returns 0 */
size_t utf8_write_cp(char *dst, uint32_t cp);

#endif /* SIU_UTF8_H */
