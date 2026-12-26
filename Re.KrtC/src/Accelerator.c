#include "Accelerator.h"
#include <stddef.h>
#include "Core/Utils/KrtCommon.h"

/* ASCII only: bytes outside the range are never letters, and '_' is included
 * so callers can use this as the identifier-start test. */
bool accelerator_is_alpha(char c) {
    unsigned char u = (unsigned char)c;
    return (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') || c == '_';
}

bool accelerator_is_digit(char c) {
    return c >= '0' && c <= '9';
}

bool accelerator_is_octal_digit(char c) {
    return c >= '0' && c <= '7';
}

bool accelerator_is_hex_digit(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

int accelerator_hex_to_int(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    /* -1 cannot be produced by any hex digit, so callers can use it as the
     * "not a digit" signal. */
    return -1;
}

int encode_utf8(char* buffer, int codepoint, int max_length) {
    if (!buffer || max_length <= 0) {
        return 0;
    }
    /* Reject surrogates and anything past U+10FFFF: encoding them would emit
     * invalid UTF-8 rather than a usable character. */
    if (codepoint < 0 || codepoint > 0x10FFFF || (codepoint >= 0xD800 && codepoint <= 0xDFFF)) {
        return 0;
    }
    if (codepoint < 0x80) {
        if (max_length < 1) {
            return 0;
        }
        buffer[0] = (char)codepoint;
        return 1;
    } else if (codepoint < 0x800) {
        if (max_length < 2) {
            return 0;
        }
        buffer[0] = (char)(0xC0 | (codepoint >> 6));
        buffer[1] = (char)(0x80 | (codepoint & 0x3F));
        return 2;
    } else if (codepoint < 0x10000) {
        if (max_length < 3) {
            return 0;
        }
        buffer[0] = (char)(0xE0 | (codepoint >> 12));
        buffer[1] = (char)(0x80 | ((codepoint >> 6) & 0x3F));
        buffer[2] = (char)(0x80 | (codepoint & 0x3F));
        return 3;
    } else {
        if (max_length < 4) {
            return 0;
        }
        buffer[0] = (char)(0xF0 | (codepoint >> 18));
        buffer[1] = (char)(0x80 | ((codepoint >> 12) & 0x3F));
        buffer[2] = (char)(0x80 | ((codepoint >> 6) & 0x3F));
        buffer[3] = (char)(0x80 | (codepoint & 0x3F));
        return 4;
    }
}

uint32_t accelerator_hash_string(const char* str) {
    if (!str) {
        return 0;
    }

    uint32_t hash = 5381;
    unsigned char c;
    while ((c = (unsigned char)*str++) != 0) {
        hash = ((hash << 5) + hash) + c;
    }
    return hash;
}
