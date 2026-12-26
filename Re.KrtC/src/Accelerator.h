#ifndef KRT_ACCELERATOR_H
#define KRT_ACCELERATOR_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* ASCII only; '_' counts as a letter so it can be used for identifier starts. */
bool accelerator_is_alpha(char c);
bool accelerator_is_digit(char c);
bool accelerator_is_octal_digit(char c);
bool accelerator_is_hex_digit(char c);
/* Returns -1 when c is not a hex digit. */
int accelerator_hex_to_int(char c);
/* Writes the UTF-8 form of codepoint into buffer, which must hold at least
 * max_length bytes.  Returns the number of bytes written, or 0 when the buffer
 * is NULL, max_length is non-positive, or codepoint is negative, a surrogate,
 * or above U+10FFFF. */
int encode_utf8(char* buffer, int codepoint, int max_length);

/* djb2 over the bytes of str; NULL hashes as 0. */
uint32_t accelerator_hash_string(const char* str);

#endif
