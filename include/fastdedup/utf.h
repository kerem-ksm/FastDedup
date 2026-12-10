/* utf.h - lossless UTF-16 <-> WTF-8 conversion.
 *
 * NTFS names are arbitrary sequences of 16-bit units and may contain
 * unpaired surrogates, which strict UTF-8 cannot represent. WTF-8 encodes
 * such a lone surrogate as its generalized 3-byte form (ED A0..BF xx), so
 * every Windows name survives a UTF-16 -> WTF-8 -> UTF-16 round trip.
 * Valid UTF-16 produces ordinary, valid UTF-8.
 * Portable code (no Windows headers) so it is unit-tested on every platform.
 */
#ifndef FASTDEDUP_UTF_H
#define FASTDEDUP_UTF_H

#include <stddef.h>
#include <stdint.h>

/* Encode n UTF-16 units. Returns the number of bytes required (no NUL).
 * Writes them (plus a NUL) only if cap > that number. */
size_t fd_wtf8_from_utf16(const uint16_t *s, size_t n, char *out, size_t cap);

/* Decode n bytes of WTF-8. Returns the number of UTF-16 units required (no
 * terminator); writes them (plus a 0 unit) only if cap > that number.
 * Malformed bytes decode to U+FFFD, one per offending byte. */
size_t fd_utf16_from_wtf8(const char *s, size_t n, uint16_t *out, size_t cap);

/* Decode one code point (surrogates allowed, as WTF-8 does) starting at s.
 * Returns bytes consumed (1..4); *cp = 0xFFFD and 1 on malformed input. */
size_t fd_wtf8_decode(const unsigned char *s, size_t n, uint32_t *cp);

#endif /* FASTDEDUP_UTF_H */
