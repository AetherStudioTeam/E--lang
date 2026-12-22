#ifndef KRT_ARM64_CODEGEN_H
#define KRT_ARM64_CODEGEN_H

#include "../../../Middle/Ir/Ir.h"
#include "../../../../Tools/KroWriter.h"
#include <stdio.h>

#define KRT_ARM64_MAX_TEMPS 8192

/** @brief Emit an AArch64 KRO object and report generation or write failures. */
bool KrtArm64Generate(FILE* output_file, const char* output_filename, KrtIRModule* module);

#endif
