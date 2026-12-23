#ifndef KRT_LOGGER_H
#define KRT_LOGGER_H

#include <stdio.h>
#include <stdarg.h>
#include "Attributes.h"

int KrtPrintf(const char* format, ...) KRT_PRINTF_FORMAT(1, 2);
int KrtPrintFormat(const char* format, ...) KRT_PRINTF_FORMAT(1, 2);
int KrtFprintf(FILE* stream, const char* format, ...) KRT_PRINTF_FORMAT(2, 3);
#endif
