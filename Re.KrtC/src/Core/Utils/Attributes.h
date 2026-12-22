#ifndef KRT_ATTRIBUTES_H
#define KRT_ATTRIBUTES_H

#ifdef __MINGW32__
#include <stdio.h>
#endif

#if defined(__MINGW_PRINTF_FORMAT) && !defined(__clang__)
#define KRT_PRINTF_FORMAT(format_index, first_argument)                                                                \
    __attribute__((format(__MINGW_PRINTF_FORMAT, format_index, first_argument)))
#elif defined(__GNUC__) || defined(__clang__)
#define KRT_PRINTF_FORMAT(format_index, first_argument) __attribute__((format(printf, format_index, first_argument)))
#else
#define KRT_PRINTF_FORMAT(format_index, first_argument)
#endif

#endif
