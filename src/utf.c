#include "fastdedup/utf.h"

static size_t put_cp(uint32_t cp, char *out, size_t pos, size_t cap) {
    unsigned char b[4];
    size_t n;
    if (cp < 0x80) {
        b[0] = (unsigned char)cp;
        n = 1;
    } else if (cp < 0x800) {
        b[0] = (unsigned char)(0xC0 | (cp >> 6));
        b[1] = (unsigned char)(0x80 | (cp & 0x3F));
        n = 2;
    } else if (cp < 0x10000) {
        b[0] = (unsigned char)(0xE0 | (cp >> 12));
        b[1] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
        b[2] = (unsigned char)(0x80 | (cp & 0x3F));
        n = 3;
    } else {
        b[0] = (unsigned char)(0xF0 | (cp >> 18));
        b[1] = (unsigned char)(0x80 | ((cp >> 12) & 0x3F));
        b[2] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
        b[3] = (unsigned char)(0x80 | (cp & 0x3F));
        n = 4;
    }
    for (size_t i = 0; i < n; i++)
        if (pos + i < cap) out[pos + i] = (char)b[i];
    return n;
}

size_t fd_wtf8_from_utf16(const uint16_t *s, size_t n, char *out, size_t cap) {
    size_t len = 0;
    for (size_t i = 0; i < n; i++) {
        uint32_t cp = s[i];
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < n && s[i + 1] >= 0xDC00 && s[i + 1] <= 0xDFFF) {
            cp = 0x10000 + ((cp - 0xD800) << 10) + (uint32_t)(s[i + 1] - 0xDC00);
            i++;
        }
        /* Lone surrogates fall through and are encoded as 3 bytes (WTF-8). */
        len += put_cp(cp, out, len, cap);
    }
    if (len < cap) {
        out[len] = '\0';
    } else if (cap) {
        out[0] = '\0'; /* never leave a truncated, unterminated string */
    }
    return len;
}

size_t fd_wtf8_decode(const unsigned char *s, size_t n, uint32_t *cp) {
    unsigned char c = s[0];
    if (c < 0x80) {
        *cp = c;
        return 1;
    }
    size_t need;
    uint32_t v, min;
    if (c >= 0xC2 && c <= 0xDF) {
        need = 2; v = c & 0x1Fu; min = 0x80;
    } else if (c >= 0xE0 && c <= 0xEF) {
        need = 3; v = c & 0x0Fu; min = 0x800;
    } else if (c >= 0xF0 && c <= 0xF4) {
        need = 4; v = c & 0x07u; min = 0x10000;
    } else {
        *cp = 0xFFFD;
        return 1;
    }
    if (n < need) {
        *cp = 0xFFFD;
        return 1;
    }
    for (size_t i = 1; i < need; i++) {
        if ((s[i] & 0xC0) != 0x80) {
            *cp = 0xFFFD;
            return 1;
        }
        v = (v << 6) | (s[i] & 0x3Fu);
    }
    if (v < min || v > 0x10FFFF) { /* overlong or out of range */
        *cp = 0xFFFD;
        return 1;
    }
    *cp = v;
    return need;
}

size_t fd_utf16_from_wtf8(const char *s, size_t n, uint16_t *out, size_t cap) {
    const unsigned char *p = (const unsigned char *)s;
    size_t i = 0, len = 0;
    while (i < n) {
        uint32_t cp;
        i += fd_wtf8_decode(p + i, n - i, &cp);
        if (cp >= 0x10000) {
            if (len + 1 < cap) {
                out[len] = (uint16_t)(0xD800 + ((cp - 0x10000) >> 10));
                out[len + 1] = (uint16_t)(0xDC00 + ((cp - 0x10000) & 0x3FF));
            }
            len += 2;
        } else {
            if (len < cap) out[len] = (uint16_t)cp;
            len += 1;
        }
    }
    if (len < cap) {
        out[len] = 0;
    } else if (cap) {
        out[0] = 0;
    }
    return len;
}
