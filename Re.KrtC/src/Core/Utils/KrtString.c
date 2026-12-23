#include "Attributes.h"
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include "KrtString.h"
#include "KrtCommon.h"

char* KrtStrcpySafe(char* dest, size_t dest_size, const char* src) {
    if (!dest || dest_size == 0) {
        return NULL;
    }
    if (!src) {
        dest[0] = '\0';
        return dest;
    }

    size_t i;
    for (i = 0; i < dest_size - 1 && src[i] != '\0'; i++) {
        dest[i] = src[i];
    }
    dest[i] = '\0';

    if (src[i] != '\0') {
        KRT_WARNING("String truncation in strcpy_safe");
    }

    return dest;
}

char* KrtStrcatSafe(char* dest, size_t dest_size, const char* src) {
    if (!dest || dest_size == 0) {
        return NULL;
    }
    if (!src) {
        return dest;
    }

    size_t dest_len = strlen(dest);
    if (dest_len >= dest_size - 1) {
        if (src[0] != '\0') {
            KRT_WARNING("String truncation in strcat_safe");
        }
        return dest;
    }

    size_t i;
    for (i = 0; i < dest_size - dest_len - 1 && src[i] != '\0'; i++) {
        dest[dest_len + i] = src[i];
    }
    dest[dest_len + i] = '\0';

    if (src[i] != '\0') {
        KRT_WARNING("String truncation in strcat_safe");
    }

    return dest;
}

KRT_PRINTF_FORMAT(3, 4) int KrtSprintfSafe(char* buffer, size_t buffer_size, const char* format, ...) {
    va_list args;
    va_start(args, format);

    int result = vsnprintf(buffer, buffer_size, format, args);

    va_end(args);

    if (result < 0 || (size_t)result >= buffer_size) {
        KRT_WARNING("String truncation in sprintf_safe");
    }

    return result;
}

size_t KrtStrlcpy(char* dest, const char* src, size_t dest_size) {
    if (!src) {
        if (dest && dest_size > 0) {
            dest[0] = '\0';
        }
        return 0;
    }

    size_t src_len = strlen(src);
    if (!dest || dest_size == 0) {
        return src_len;
    }

    size_t copy_len = (src_len < dest_size - 1) ? src_len : dest_size - 1;

    memcpy(dest, src, copy_len);
    dest[copy_len] = '\0';

    return src_len;
}

size_t KrtStrlcat(char* dest, const char* src, size_t dest_size) {
    if (!dest) {
        return 0;
    }

    size_t dest_len = strlen(dest);
    if (!src) {
        return dest_len;
    }

    size_t src_len = strlen(src);
    if (dest_size == 0 || dest_len >= dest_size - 1) {
        return dest_len + src_len;
    }

    size_t remaining = dest_size - dest_len - 1;
    size_t copy_len = (src_len < remaining) ? src_len : remaining;

    memcpy(dest + dest_len, src, copy_len);
    dest[dest_len + copy_len] = '\0';

    return dest_len + src_len;
}

size_t KrtCalculateConcatenatedSize(const char* base, const char** parts, int part_count) {
    if (!base || part_count < 0 || (part_count > 0 && !parts)) {
        return 0;
    }

    size_t total_size = strlen(base);
    if (total_size == SIZE_MAX) {
        return 0;
    }
    total_size++;

    for (int i = 0; i < part_count; i++) {
        if (parts[i]) {
            size_t part_len = strlen(parts[i]);
            if (part_len > SIZE_MAX - total_size) {
                return 0;
            }
            total_size += part_len;
        }
    }

    return total_size;
}
