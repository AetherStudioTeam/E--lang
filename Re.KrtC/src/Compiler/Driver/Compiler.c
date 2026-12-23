#include "Compiler.h"
#include "../Middle/Ir/IrSsa.h"
#include "../Middle/Ir/IrOptimizer.h"
#include "../Backend/Asm/X86/X86Codegen.h"
#include "../Backend/Kro/X86/KroCodegen.h"
#include "../Backend/Kro/Arm64/Arm64Codegen.h"

static bool is_kro_target(KrtTargetPlatform target) {
    return target == KRT_TARGET_KRO_OBJ || target == KRT_TARGET_EXE_PLATFORM || target == KRT_TARGET_ARM64_OBJ;
}

KrtCompiler* KrtCompilerCreate(const char* output_filename, KrtTargetPlatform target) {
    if (!output_filename || output_filename[0] == '\0') {
        KrtError("Output file path is empty");
        return NULL;
    }
    if (target == KRT_TARGET_WASM) {
        KrtError("WebAssembly backend is not implemented");
        return NULL;
    }

    KrtCompiler* compiler = (KrtCompiler*)KRT_CALLOC(1, sizeof(KrtCompiler));
    if (!compiler) {
        KrtError("Failed to allocate compiler context");
        return NULL;
    }

    compiler->output_filename = KRT_STRDUP(output_filename);
    if (!compiler->output_filename) {
        KRT_FREE(compiler);
        return NULL;
    }
    /* The KRO writer opens the path only after generation succeeds. */
    if (!is_kro_target(target)) {
        compiler->output_file = fopen(output_filename, "w");
        if (!compiler->output_file) {
            KrtError("Failed to open output file: %s", output_filename);
            KrtCompilerDestroy(compiler);
            return NULL;
        }
    }

    compiler->target = target;
    compiler->optimization_level = 2;
    compiler->has_object_code = false;

    return compiler;
}

void KrtCompilerDestroy(KrtCompiler* compiler) {
    if (!compiler) {
        return;
    }

    if (compiler->output_file) {
        fclose(compiler->output_file);
        compiler->output_file = NULL;
    }
    KRT_FREE(compiler->output_filename);
    KRT_FREE(compiler);
}

static bool extended_integer_type(KrtTokenType type) {
    int bits = KrtTokenIntegerBits(type);
    return bits && bits != 8 && bits != 16 && bits != 32 && bits != 64;
}

static bool module_has_extended_integers(KrtIRModule* module) {
    for (int i = 0; i < module->global_count; i++) {
        if (extended_integer_type(module->globals[i].type)) {
            return true;
        }
    }
    for (KrtIRFunction* func = module->functions; func; func = func->next) {
        if (extended_integer_type(func->return_type)) {
            return true;
        }
        for (int i = 0; i < func->param_count; i++) {
            if (extended_integer_type(func->params[i].type)) {
                return true;
            }
        }
        for (KrtIRBasicBlock* block = func->entry_block; block; block = block->next) {
            for (KrtIRInst* inst = block->first_inst; inst; inst = inst->next) {
                if (extended_integer_type(inst->result.value_type)) {
                    return true;
                }
                for (int i = 0; i < inst->operand_count; i++) {
                    if (extended_integer_type(inst->operands[i].value_type)) {
                        return true;
                    }
                }
            }
        }
    }
    return false;
}

static bool module_has_native_pointers(KrtIRModule* module) {
    for (KrtIRFunction* fn = module->functions; fn; fn = fn->next) {
        for (KrtIRBasicBlock* block = fn->entry_block; block; block = block->next) {
            for (KrtIRInst* inst = block->first_inst; inst; inst = inst->next) {
                if (inst->opcode == KRT_IR_ADDRESS_OF || inst->opcode == KRT_IR_STACKALLOC ||
                    inst->opcode == KRT_IR_CALL_INDIRECT || inst->opcode == KRT_IR_LOADPTR ||
                    inst->opcode == KRT_IR_STOREPTR || inst->opcode == KRT_IR_ARRAY_STORE) {
                    return true;
                }
            }
        }
    }
    return false;
}

static bool module_fits_kro_limits(KrtIRModule* module, int temp_limit) {
    /* The open-addressing table below lives on the stack; keep its size bounded. */
    _Static_assert(KRT_KRO_MAX_LOCAL_VARS > 0 && KRT_KRO_MAX_LOCAL_VARS <= 4096,
                   "KRO local limit must be positive and small enough for the stack table");
    if (KRT_KRO_MAX_LOCAL_VARS <= 0 || temp_limit <= 0) {
        return false;
    }

    for (KrtIRFunction* fn = module->functions; fn; fn = fn->next) {
        if (fn->param_count > KRT_KRO_MAX_ARGS) {
            KrtError("KRO function %s exceeds the %d parameter limit", fn->name, KRT_KRO_MAX_ARGS);
            return false;
        }
        int locals = 0, max_temp_index = -1;
        const char* names[KRT_KRO_MAX_LOCAL_VARS * 2] = {0};
        for (KrtIRBasicBlock* block = fn->entry_block; block; block = block->next) {
            for (KrtIRInst* inst = block->first_inst; inst; inst = inst->next) {
                for (int i = 0; i <= inst->operand_count; i++) {
                    KrtIRValue* value = i == inst->operand_count ? &inst->result : &inst->operands[i];
                    if (value->type == KRT_IR_VALUE_TEMP && value->data.index > max_temp_index) {
                        max_temp_index = value->data.index;
                    }
                    if (value->type != KRT_IR_VALUE_VAR || !value->data.name ||
                        KrtIrModuleFindGlobal(module, value->data.name)) {
                        continue;
                    }
                    unsigned hash = 2166136261u;
                    for (const unsigned char* p = (const unsigned char*)value->data.name; *p; p++) {
                        hash = (hash ^ *p) * 16777619u;
                    }
                    unsigned slot = hash % (KRT_KRO_MAX_LOCAL_VARS * 2);
                    while (names[slot] && strcmp(names[slot], value->data.name)) {
                        slot = (slot + 1) % (KRT_KRO_MAX_LOCAL_VARS * 2);
                    }
                    if (!names[slot]) {
                        names[slot] = value->data.name;
                        locals++;
                    }
                    if (locals > KRT_KRO_MAX_LOCAL_VARS) {
                        goto storage_limit;
                    }
                }
            }
        }
        if (max_temp_index >= temp_limit) {
        storage_limit:
            KrtError("KRO function %s exceeds the %d local or %d temporary storage limit", fn->name,
                     KRT_KRO_MAX_LOCAL_VARS, temp_limit);
            return false;
        }
    }
    return true;
}

bool KrtCompilerCompile(KrtCompiler* compiler, ASTNode* ast, void* semantic_analyzer) {
    if (!compiler || !ast) {
        return false;
    }
    compiler->has_object_code = false;

    KrtIRBuilder* ir_builder = KrtIrBuilderCreate();
    if (!ir_builder) {
        KrtError("Failed to create IR builder");
        return false;
    }

    if (!KrtIrGenerateFromAst(ir_builder, ast, semantic_analyzer)) {
        KrtError("AST 到 IR 生成失败");
        KrtIrBuilderDestroy(ir_builder);
        return false;
    }
    if (compiler->target == KRT_TARGET_X86_ASM && module_has_native_pointers(ir_builder->module)) {
        KrtError("unsafe pointers require the KRO/native executable backend");
        KrtIrBuilderDestroy(ir_builder);
        return false;
    }
    if (compiler->target == KRT_TARGET_X86_ASM && module_has_extended_integers(ir_builder->module)) {
        KrtError("extended integer widths require the KRO/native executable backend");
        KrtIrBuilderDestroy(ir_builder);
        return false;
    }

    ir_builder->module->optimization_level = compiler->optimization_level;
    IROptimizer* optimizer = ir_optimizer_create();
    if (!optimizer) {
        KrtError("Failed to create IR optimizer");
        KrtIrBuilderDestroy(ir_builder);
        return false;
    }
    OptimizationFlags opt_flags = OPT_CONSTANT_FOLDING | OPT_DEAD_CODE_ELIMINATION | OPT_STRENGTH_REDUCTION;
    if (compiler->optimization_level == 0) {
        opt_flags = 0;
    }
    if (compiler->optimization_level >= 3) {
        opt_flags |= OPT_FUNCTION_INLINING;
    }
    ir_optimize_module(optimizer, ir_builder->module, opt_flags);
    ir_optimizer_destroy(optimizer);

    /* SSA 优化在流水线层统一执行一次，后端不再改写共享 IR。 */
    if (compiler->target == KRT_TARGET_X86_ASM) {
        for (KrtIRFunction* fn = ir_builder->module->functions; fn; fn = fn->next) {
            KrtIrSsaOptimize(fn);
        }
    }

    int temp_limit = compiler->target == KRT_TARGET_ARM64_OBJ ? KRT_ARM64_MAX_TEMPS : KRT_KRO_MAX_TEMP_STORAGE;
    if (is_kro_target(compiler->target) && !module_fits_kro_limits(ir_builder->module, temp_limit)) {
        KrtIrBuilderDestroy(ir_builder);
        return false;
    }
    if (compiler->show_ir) {
        KrtIrPrint(ir_builder->module, stderr);
    }
    compiler->has_object_code = ir_builder->module->functions != NULL || ir_builder->module->global_count > 0 ||
                                ir_builder->module->string_const_count > 0;
    bool ok = true;
    switch (compiler->target) {
    case KRT_TARGET_IR_TEXT:
        KrtIrPrint(ir_builder->module, compiler->output_file);
        break;
    case KRT_TARGET_X86_ASM:
        ok = KrtX86Generate(compiler->output_file, ir_builder->module);
        break;
    case KRT_TARGET_KRO_OBJ:
    case KRT_TARGET_EXE_PLATFORM: {
        ok = KrtKrtGenerate(compiler->output_file, compiler->output_filename, ir_builder->module);
        break;
    }
    case KRT_TARGET_ARM64_OBJ: {
        ok = KrtArm64Generate(compiler->output_file, compiler->output_filename, ir_builder->module);
        break;
    }
    default:
        KrtError("unsupported target type %d", (int)compiler->target);
        KrtIrBuilderDestroy(ir_builder);
        return false;
    }

    if (compiler->output_file && (ferror(compiler->output_file) || fflush(compiler->output_file) != 0)) {
        ok = false;
    }
    if (!ok) {
        KrtError("Failed to generate output: %s", compiler->output_filename);
        compiler->has_object_code = false;
    }
    KrtIrBuilderDestroy(ir_builder);
    return ok;
}
