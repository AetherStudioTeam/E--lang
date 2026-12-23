#ifndef KRT_COMPILER_DRIVER_H
#define KRT_COMPILER_DRIVER_H

#include "../../Core/Utils/KrtCommon.h"
#include <stdio.h>
#include "../Frontend/Parser/Ast.h"
#include "../Middle/Ir/Ir.h"

#define KRT_DEBUG_IR(fmt, ...) KRT_DEBUG_LOG("IR", fmt, ##__VA_ARGS__)

typedef enum {
    KRT_TARGET_X86_ASM,
    KRT_TARGET_WASM,
    KRT_TARGET_IR_TEXT,
    KRT_TARGET_KRO_OBJ,
    KRT_TARGET_ARM64_OBJ,
    KRT_TARGET_EXE_PLATFORM
} KrtTargetPlatform;

typedef struct {
    FILE* output_file;
    KrtTargetPlatform target;
    int optimization_level;
    /** Print the generated IR to stderr before code generation. */
    bool show_ir;
    /** True when the compiled IR contains functions or data that must participate in linking. */
    bool has_object_code;
    char* output_filename;
} KrtCompiler;

/** @brief Create a compiler context for output_filename and target; returns NULL on invalid arguments or failure. */
KrtCompiler* KrtCompilerCreate(const char* output_filename, KrtTargetPlatform target);
/** @brief Destroy a compiler context and close its output file. */
void KrtCompilerDestroy(KrtCompiler* compiler);

/** Compile ast using the borrowed analyzer; return false if generation or output fails. */
bool KrtCompilerCompile(KrtCompiler* compiler, ASTNode* ast, void* semantic_analyzer);

#endif
