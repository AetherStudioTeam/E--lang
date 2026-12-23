#include "IrOptimizer.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <limits.h>

#define KRT_MAX_OPTIMIZATION_PASSES 10

typedef struct {
    KrtIRValue* values;
    int count;
    int capacity;
} ValueTable;

typedef struct {
    int temp_id;
    KrtIRValue constant_value;
    bool is_constant;
} ConstantEntry;

typedef struct {
    ConstantEntry* entries;
    int count;
    int capacity;
} ConstantTable;

static double get_time_seconds(void) {
    return (double)clock() / CLOCKS_PER_SEC;
}

IROptimizer* ir_optimizer_create(void) {
    IROptimizer* optimizer = (IROptimizer*)KRT_CALLOC(1, sizeof(IROptimizer));
    return optimizer;
}

void ir_optimizer_destroy(IROptimizer* optimizer) {
    if (!optimizer) {
        return;
    }
    KRT_FREE(optimizer);
}

static bool is_constant_value(KrtIRValue* value) {
    return value && value->type == KRT_IR_VALUE_IMM;
}

static bool values_equal(KrtIRValue* a, KrtIRValue* b) {
    if (a->type != b->type || a->value_type != b->value_type) {
        return false;
    }
    switch (a->type) {
    case KRT_IR_VALUE_IMM:
        return a->data.imm == b->data.imm;
    case KRT_IR_VALUE_INTEGER:
        return a->data.integer == b->data.integer;
    case KRT_IR_VALUE_VAR:
        return a->data.name && b->data.name && strcmp(a->data.name, b->data.name) == 0;
    case KRT_IR_VALUE_TEMP:
    case KRT_IR_VALUE_ARG:
        return a->data.index == b->data.index;
    default:
        return false;
    }
}

static bool is_pure_operation(KrtIROpcode opcode) {
    switch (opcode) {
    case KRT_IR_ADD:
    case KRT_IR_SUB:
    case KRT_IR_MUL:
    case KRT_IR_DIV:
    case KRT_IR_MOD:
    case KRT_IR_AND:
    case KRT_IR_OR:
    case KRT_IR_XOR:
    case KRT_IR_LSHIFT:
    case KRT_IR_RSHIFT:
    case KRT_IR_LT:
    case KRT_IR_GT:
    case KRT_IR_EQ:
    case KRT_IR_LE:
    case KRT_IR_GE:
    case KRT_IR_NE:
    case KRT_IR_IMM:
        return true;
    default:
        return false;
    }
}

static bool is_side_effect_free(KrtIROpcode opcode) {
    switch (opcode) {
    case KRT_IR_LOAD:
    case KRT_IR_STORE:
    case KRT_IR_ALLOC:
    case KRT_IR_CALL_INDIRECT:
    case KRT_IR_STACKALLOC:
    case KRT_IR_CALL:
    case KRT_IR_SYSCALL:
    case KRT_IR_STOREPTR:
    case KRT_IR_ARRAY_STORE:
    case KRT_IR_RETURN:
    case KRT_IR_BRANCH:
    case KRT_IR_JUMP:
        return false;
    default:
        return true;
    }
}

static bool is_integer_opcode(KrtIROpcode op) {
    switch (op) {
    case KRT_IR_ADD:
    case KRT_IR_SUB:
    case KRT_IR_MUL:
    case KRT_IR_DIV:
    case KRT_IR_MOD:
    case KRT_IR_AND:
    case KRT_IR_OR:
    case KRT_IR_XOR:
    case KRT_IR_LSHIFT:
    case KRT_IR_RSHIFT:
    case KRT_IR_LT:
    case KRT_IR_GT:
    case KRT_IR_EQ:
    case KRT_IR_LE:
    case KRT_IR_GE:
    case KRT_IR_NE:
        return true;
    default:
        return false;
    }
}

static bool is_float_opcode(KrtIROpcode op) {
    return op >= KRT_IR_FADD && op <= KRT_IR_FGE;
}

static bool is_float_token(KrtTokenType type) {
    return type == TOKEN_FLOAT32 || type == TOKEN_FLOAT64;
}

static bool is_integer_constant(KrtIRValue* value) {
    if (!value) {
        return false;
    }
    if (value->type == KRT_IR_VALUE_INTEGER) {
        return true;
    }
    return value->type == KRT_IR_VALUE_IMM && !is_float_token(value->value_type);
}

static bool is_float_constant(KrtIRValue* value) {
    if (!value) {
        return false;
    }
    if (value->type == KRT_IR_VALUE_IMM_F) {
        return true;
    }
    return value->type == KRT_IR_VALUE_IMM && is_float_token(value->value_type);
}

static bool fold_float_binary(KrtIROpcode op, double left, double right, double* result) {
    switch (op) {
    case KRT_IR_FADD:
        *result = left + right;
        return true;
    case KRT_IR_FSUB:
        *result = left - right;
        return true;
    case KRT_IR_FMUL:
        *result = left * right;
        return true;
    case KRT_IR_FDIV:
        if (right == 0) {
            return false;
        }
        *result = left / right;
        return true;
    case KRT_IR_FMOD:
        if (right == 0) {
            return false;
        }
        *result = fmod(left, right);
        return true;
    case KRT_IR_FEQ:
        *result = left == right ? 1 : 0;
        return true;
    case KRT_IR_FNE:
        *result = left != right ? 1 : 0;
        return true;
    case KRT_IR_FLT:
        *result = left < right ? 1 : 0;
        return true;
    case KRT_IR_FLE:
        *result = left <= right ? 1 : 0;
        return true;
    case KRT_IR_FGT:
        *result = left > right ? 1 : 0;
        return true;
    case KRT_IR_FGE:
        *result = left >= right ? 1 : 0;
        return true;
    default:
        return false;
    }
}

bool ir_optimize_constant_folding(KrtIRModule* module, IROptimizer* stats) {
    if (!module) {
        return false;
    }

    bool changed = false;
    int fold_count = 0;

    KrtIRFunction* func = module->functions;
    while (func) {
        KrtIRBasicBlock* block = func->entry_block;
        while (block) {
            KrtIRInst* inst = block->first_inst;
            while (inst) {
                KrtIRInst* next = inst->next;

                KrtIRValue integer_result = {0};
                if (inst->operand_count == 2 && is_integer_opcode(inst->opcode) &&
                    is_integer_constant(&inst->operands[0]) && is_integer_constant(&inst->operands[1]) &&
                    KrtIrFoldInteger(inst->opcode, inst->operands[0], inst->operands[1], &integer_result)) {
                    inst->opcode = KRT_IR_IMM;
                    inst->operands[0] = integer_result;
                    inst->operand_count = 1;
                    if (inst->result.value_type == TOKEN_EOF) {
                        inst->result.value_type = integer_result.value_type;
                    }
                    changed = true;
                    fold_count++;
                } else if (inst->operand_count == 2 && is_float_opcode(inst->opcode) &&
                           is_float_constant(&inst->operands[0]) && is_float_constant(&inst->operands[1])) {
                    KrtIROpcode op = inst->opcode;
                    double left = inst->operands[0].data.imm;
                    double right = inst->operands[1].data.imm;
                    double folded_value = 0;
                    if (fold_float_binary(op, left, right, &folded_value)) {
                        if (op >= KRT_IR_FEQ && op <= KRT_IR_FGE) {
                            inst->operands[0] = KrtIrInteger(folded_value != 0 ? 1 : 0, TOKEN_BOOL);
                            inst->result.value_type = TOKEN_BOOL;
                        } else {
                            KrtIRValue folded_float = KrtIrImmF(NULL, folded_value);
                            folded_float.value_type =
                                inst->result.value_type == TOKEN_FLOAT32 ? TOKEN_FLOAT32 : TOKEN_FLOAT64;
                            inst->operands[0] = folded_float;
                            inst->result.value_type = folded_float.value_type;
                        }
                        inst->opcode = KRT_IR_IMM;
                        inst->operand_count = 1;
                        changed = true;
                        fold_count++;
                    }
                } else if (inst->operand_count == 1 && inst->opcode == KRT_IR_SUB &&
                           is_integer_constant(&inst->operands[0])) {
                    KrtIRValue zero = KrtIrInteger(0, inst->operands[0].value_type);
                    KrtIRValue negated = {0};
                    if (KrtIrFoldInteger(KRT_IR_SUB, zero, inst->operands[0], &negated)) {
                        inst->opcode = KRT_IR_IMM;
                        inst->operands[0] = negated;
                        if (inst->result.value_type == TOKEN_EOF) {
                            inst->result.value_type = negated.value_type;
                        }
                        changed = true;
                        fold_count++;
                    }
                } else if (inst->operand_count == 1 && inst->opcode == KRT_IR_SUB &&
                           is_float_constant(&inst->operands[0])) {
                    KrtIRValue negated = KrtIrImmF(NULL, -inst->operands[0].data.imm);
                    negated.value_type = inst->operands[0].value_type == TOKEN_FLOAT32 ? TOKEN_FLOAT32 : TOKEN_FLOAT64;
                    inst->opcode = KRT_IR_IMM;
                    inst->operands[0] = negated;
                    inst->result.value_type = negated.value_type;
                    changed = true;
                    fold_count++;
                }

                inst = next;
            }
            block = block->next;
        }
        func = func->next;
    }

    if (stats) {
        stats->constant_fold_count += fold_count;
        stats->optimization_count += fold_count;
    }

    return changed;
}

static bool constant_table_set(ConstantTable* table, int temp_id, KrtIRValue value) {
    for (int i = 0; i < table->count; i++) {
        if (table->entries[i].temp_id == temp_id) {
            table->entries[i].constant_value = value;
            table->entries[i].is_constant = true;
            return true;
        }
    }
    if (table->count >= table->capacity) {
        if (table->capacity > INT_MAX / 2) {
            return false;
        }
        int new_capacity = table->capacity > 0 ? table->capacity * 2 : 64;
        if ((size_t)new_capacity > SIZE_MAX / sizeof(ConstantEntry)) {
            return false;
        }
        ConstantEntry* grown =
            (ConstantEntry*)KRT_REALLOC(table->entries, (size_t)new_capacity * sizeof(ConstantEntry));
        if (!grown) {
            return false;
        }
        table->entries = grown;
        table->capacity = new_capacity;
    }
    table->entries[table->count].temp_id = temp_id;
    table->entries[table->count].constant_value = value;
    table->entries[table->count].is_constant = true;
    table->count++;
    return true;
}

bool ir_optimize_constant_propagation(KrtIRModule* module, IROptimizer* stats) {
    if (!module) {
        return false;
    }

    bool changed = false;
    int prop_count = 0;

    KrtIRFunction* func = module->functions;
    while (func) {
        ConstantTable constants = {0};
        constants.count = 0;
        constants.capacity = 256;
        constants.entries = (ConstantEntry*)KRT_CALLOC((size_t)constants.capacity, sizeof(ConstantEntry));
        if (!constants.entries) {
            func = func->next;
            continue;
        }

        KrtIRBasicBlock* block = func->entry_block;
        while (block) {
            KrtIRInst* inst = block->first_inst;
            while (inst) {
                if (inst->opcode == KRT_IR_IMM && inst->result.type == KRT_IR_VALUE_TEMP && inst->operand_count >= 1) {
                    constant_table_set(&constants, inst->result.data.index, inst->operands[0]);
                }

                for (int i = 0; i < inst->operand_count; i++) {
                    if (inst->operands[i].type == KRT_IR_VALUE_TEMP) {
                        for (int j = 0; j < constants.count; j++) {
                            if (constants.entries[j].temp_id == inst->operands[i].data.index &&
                                constants.entries[j].is_constant) {
                                inst->operands[i] = constants.entries[j].constant_value;
                                changed = true;
                                prop_count++;
                                break;
                            }
                        }
                    }
                }

                inst = inst->next;
            }
            block = block->next;
        }

        KRT_FREE(constants.entries);
        func = func->next;
    }

    if (stats) {
        stats->optimization_count += prop_count;
    }

    return changed;
}

bool ir_optimize_dead_code_elimination(KrtIRModule* module, IROptimizer* stats) {
    if (!module) {
        return false;
    }

    bool changed = false;
    int elim_count = 0;

    KrtIRFunction* func = module->functions;
    while (func) {
        KrtIRBasicBlock* block = func->entry_block;
        while (block) {
            KrtIRInst* inst = block->first_inst;
            KrtIRInst* prev = NULL;
            int live_count = 0;

            while (inst) {
                KrtIRInst* next = inst->next;
                bool can_remove = false;

                if (is_side_effect_free(inst->opcode) && inst->result.type == KRT_IR_VALUE_VOID) {
                    can_remove = true;
                }

                if (inst->opcode == KRT_IR_NOP) {
                    can_remove = true;
                }

                if (can_remove) {
                    if (prev) {
                        prev->next = next;
                    } else {
                        block->first_inst = next;
                    }
                    if (block->last_inst == inst) {
                        block->last_inst = prev;
                    }
                    KRT_FREE(inst->operands);
                    KRT_FREE(inst);
                    inst = next;
                    changed = true;
                    elim_count++;
                } else {
                    block->insts[live_count++] = inst;
                    prev = inst;
                    inst = next;
                }
            }
            block->inst_count = live_count;
            block = block->next;
        }
        func = func->next;
    }

    if (stats) {
        stats->dead_code_count += elim_count;
        stats->optimization_count += elim_count;
    }

    return changed;
}

typedef struct {
    KrtIROpcode opcode;
    KrtIRValue left;
    KrtIRValue right;
    int temp_result;
    KrtTokenType result_value_type;
} Expression;

static void cse_remove_expression(Expression* exprs, int* count, int index) {
    if (!exprs || !count || index < 0 || index >= *count) {
        return;
    }
    for (int i = index; i + 1 < *count; i++) {
        exprs[i] = exprs[i + 1];
    }
    (*count)--;
}

static void cse_invalidate_var(Expression* exprs, int* count, const char* name) {
    if (!exprs || !count) {
        return;
    }
    int i = 0;
    while (i < *count) {
        bool invalid = false;
        if (name) {
            if (exprs[i].left.type == KRT_IR_VALUE_VAR && exprs[i].left.data.name &&
                strcmp(exprs[i].left.data.name, name) == 0) {
                invalid = true;
            }
            if (exprs[i].right.type == KRT_IR_VALUE_VAR && exprs[i].right.data.name &&
                strcmp(exprs[i].right.data.name, name) == 0) {
                invalid = true;
            }
        }
        if (invalid) {
            cse_remove_expression(exprs, count, i);
        } else {
            i++;
        }
    }
}

static void cse_invalidate_var_operands(Expression* exprs, int* count) {
    if (!exprs || !count) {
        return;
    }
    int i = 0;
    while (i < *count) {
        if (exprs[i].left.type == KRT_IR_VALUE_VAR || exprs[i].right.type == KRT_IR_VALUE_VAR) {
            cse_remove_expression(exprs, count, i);
        } else {
            i++;
        }
    }
}

static void cse_invalidate_temp(Expression* exprs, int* count, int temp_index) {
    if (!exprs || !count) {
        return;
    }
    int i = 0;
    while (i < *count) {
        bool invalid = exprs[i].temp_result == temp_index;
        if (!invalid && exprs[i].left.type == KRT_IR_VALUE_TEMP && exprs[i].left.data.index == temp_index) {
            invalid = true;
        }
        if (!invalid && exprs[i].right.type == KRT_IR_VALUE_TEMP && exprs[i].right.data.index == temp_index) {
            invalid = true;
        }
        if (invalid) {
            cse_remove_expression(exprs, count, i);
        } else {
            i++;
        }
    }
}

bool ir_optimize_common_subexpression_elimination(KrtIRModule* module, IROptimizer* stats) {
    if (!module) {
        return false;
    }

    bool changed = false;
    int cse_count = 0;

    KrtIRFunction* func = module->functions;
    while (func) {
        int expr_capacity = 256;
        Expression* exprs = (Expression*)KRT_CALLOC(expr_capacity, sizeof(Expression));
        if (!exprs) {
            func = func->next;
            continue;
        }

        KrtIRBasicBlock* block = func->entry_block;
        while (block) {
            int expr_count = 0;
            KrtIRInst* inst = block->first_inst;
            while (inst) {
                if (inst->result.type == KRT_IR_VALUE_TEMP) {
                    cse_invalidate_temp(exprs, &expr_count, inst->result.data.index);
                }

                if (inst->opcode == KRT_IR_COPY && inst->result.type == KRT_IR_VALUE_VAR && inst->result.data.name) {
                    cse_invalidate_var(exprs, &expr_count, inst->result.data.name);
                } else if (inst->opcode == KRT_IR_STORE && inst->operand_count > 0) {
                    if (inst->operands[0].type == KRT_IR_VALUE_VAR && inst->operands[0].data.name) {
                        cse_invalidate_var(exprs, &expr_count, inst->operands[0].data.name);
                    } else {
                        cse_invalidate_var_operands(exprs, &expr_count);
                    }
                } else if (inst->opcode == KRT_IR_ALLOC && inst->operand_count > 0 &&
                           inst->operands[0].type == KRT_IR_VALUE_VAR && inst->operands[0].data.name) {
                    cse_invalidate_var(exprs, &expr_count, inst->operands[0].data.name);
                } else if (inst->opcode == KRT_IR_STOREPTR || inst->opcode == KRT_IR_ARRAY_STORE ||
                           inst->opcode == KRT_IR_CALL || inst->opcode == KRT_IR_CALL_INDIRECT ||
                           inst->opcode == KRT_IR_SYSCALL) {
                    cse_invalidate_var_operands(exprs, &expr_count);
                }

                if (is_pure_operation(inst->opcode) && inst->operand_count >= 2) {
                    int found = -1;
                    for (int i = 0; i < expr_count; i++) {
                        if (exprs[i].opcode == inst->opcode && values_equal(&exprs[i].left, &inst->operands[0]) &&
                            values_equal(&exprs[i].right, &inst->operands[1])) {
                            found = i;
                            break;
                        }
                    }

                    if (found >= 0) {
                        KrtIRValue replacement = {0};
                        replacement.type = KRT_IR_VALUE_TEMP;
                        replacement.value_type = exprs[found].result_value_type != TOKEN_EOF
                                                     ? exprs[found].result_value_type
                                                     : inst->result.value_type;
                        replacement.data.index = exprs[found].temp_result;
                        inst->opcode = KRT_IR_COPY;
                        inst->operand_count = 1;
                        inst->operands[0] = replacement;
                        changed = true;
                        cse_count++;
                    } else if (expr_count < expr_capacity && inst->result.type == KRT_IR_VALUE_TEMP) {
                        exprs[expr_count].opcode = inst->opcode;
                        exprs[expr_count].left = inst->operands[0];
                        exprs[expr_count].right = inst->operands[1];
                        exprs[expr_count].temp_result = inst->result.data.index;
                        exprs[expr_count].result_value_type = inst->result.value_type;
                        expr_count++;
                    }
                }

                inst = inst->next;
            }
            block = block->next;
        }

        KRT_FREE(exprs);
        func = func->next;
    }

    if (stats) {
        stats->cse_count += cse_count;
        stats->optimization_count += cse_count;
    }

    return changed;
}

bool ir_optimize_copy_propagation(KrtIRModule* module, IROptimizer* stats) {
    if (!module) {
        return false;
    }

    bool changed = false;
    int copy_count = 0;

    KrtIRFunction* func = module->functions;
    while (func) {
        KrtIRBasicBlock* block = func->entry_block;
        while (block) {
            KrtIRInst* inst = block->first_inst;
            while (inst) {
                if (inst->opcode == KRT_IR_COPY && inst->operand_count == 1 && inst->result.type == KRT_IR_VALUE_TEMP) {
                    int copy_to = inst->result.data.index;
                    KrtIRValue source = inst->operands[0];
                    bool source_is_temp = source.type == KRT_IR_VALUE_TEMP;
                    bool source_is_value = source.type == KRT_IR_VALUE_IMM || source.type == KRT_IR_VALUE_IMM_F ||
                                           source.type == KRT_IR_VALUE_INTEGER || source.type == KRT_IR_VALUE_ARG;

                    if ((source_is_temp || source_is_value) && !(source_is_temp && source.data.index == copy_to)) {
                        KrtIRInst* use = inst->next;
                        while (use) {
                            if (use->result.type == KRT_IR_VALUE_TEMP) {
                                if (use->result.data.index == copy_to) {
                                    break;
                                }
                                if (source_is_temp && use->result.data.index == source.data.index) {
                                    break;
                                }
                            }
                            for (int i = 0; i < use->operand_count; i++) {
                                if (use->operands[i].type == KRT_IR_VALUE_TEMP &&
                                    use->operands[i].data.index == copy_to) {
                                    if (source_is_temp) {
                                        use->operands[i].data.index = source.data.index;
                                        if (inst->result.value_type != TOKEN_EOF) {
                                            use->operands[i].value_type = inst->result.value_type;
                                        }
                                    } else {
                                        KrtIRValue replacement = source;
                                        if (replacement.value_type == TOKEN_EOF) {
                                            replacement.value_type = inst->result.value_type != TOKEN_EOF
                                                                         ? inst->result.value_type
                                                                         : use->operands[i].value_type;
                                        }
                                        use->operands[i] = replacement;
                                    }
                                    changed = true;
                                    copy_count++;
                                }
                            }
                            use = use->next;
                        }
                    }
                }
                inst = inst->next;
            }
            block = block->next;
        }
        func = func->next;
    }

    if (stats) {
        stats->optimization_count += copy_count;
    }

    return changed;
}

bool ir_optimize_strength_reduction(KrtIRModule* module, IROptimizer* stats) {
    if (!module) {
        return false;
    }

    bool changed = false;
    int reduce_count = 0;

    KrtIRFunction* func = module->functions;
    while (func) {
        KrtIRBasicBlock* block = func->entry_block;
        while (block) {
            KrtIRInst* inst = block->first_inst;
            while (inst) {
                if (inst->opcode == KRT_IR_MUL && inst->operand_count == 2) {
                    if (is_constant_value(&inst->operands[1])) {
                        double val = inst->operands[1].data.imm;
                        if (val == 0) {
                            KrtIRValue zero = {0};
                            zero.type = KRT_IR_VALUE_IMM;
                            zero.value_type = inst->result.value_type;
                            zero.data.imm = 0;
                            inst->opcode = KRT_IR_IMM;
                            inst->operands[0] = zero;
                            inst->operand_count = 1;
                            changed = true;
                            reduce_count++;
                        } else if (val == 1) {
                            inst->opcode = KRT_IR_COPY;
                            inst->operand_count = 1;
                            changed = true;
                            reduce_count++;
                        } else if (val == 2) {
                            inst->opcode = KRT_IR_ADD;
                            inst->operands[1] = inst->operands[0];
                            changed = true;
                            reduce_count++;
                        }
                    }
                } else if (inst->opcode == KRT_IR_DIV && inst->operand_count == 2) {
                    if (is_constant_value(&inst->operands[1]) && inst->operands[1].data.imm == 1) {
                        inst->opcode = KRT_IR_COPY;
                        inst->operand_count = 1;
                        changed = true;
                        reduce_count++;
                    }
                } else if (inst->opcode == KRT_IR_POW && inst->operand_count == 2) {
                    if (is_constant_value(&inst->operands[1])) {
                        double exp = inst->operands[1].data.imm;
                        if (exp == 0) {
                            KrtIRValue one = {0};
                            one.type = KRT_IR_VALUE_IMM;
                            one.value_type = inst->result.value_type;
                            one.data.imm = 1;
                            inst->opcode = KRT_IR_IMM;
                            inst->operands[0] = one;
                            inst->operand_count = 1;
                            changed = true;
                            reduce_count++;
                        } else if (exp == 1) {
                            inst->opcode = KRT_IR_COPY;
                            inst->operand_count = 1;
                            changed = true;
                            reduce_count++;
                        } else if (exp == 2) {
                            inst->opcode = KRT_IR_MUL;
                            inst->operands[1] = inst->operands[0];
                            changed = true;
                            reduce_count++;
                        }
                    }
                }

                inst = inst->next;
            }
            block = block->next;
        }
        func = func->next;
    }

    if (stats) {
        stats->strength_reduce_count += reduce_count;
        stats->optimization_count += reduce_count;
    }

    return changed;
}

static bool ir_branch_condition_value(const KrtIRValue* value, bool* taken) {
    if (value->type == KRT_IR_VALUE_IMM || value->type == KRT_IR_VALUE_IMM_F) {
        *taken = value->data.imm != 0.0;
        return true;
    }
    if (value->type == KRT_IR_VALUE_INTEGER) {
        *taken = value->data.integer != 0;
        return true;
    }
    return false;
}

static void ir_block_remove_pred(KrtIRBasicBlock* block, KrtIRBasicBlock* pred) {
    if (!block || !pred || !block->preds) {
        return;
    }
    for (int i = 0; i < block->pred_count; i++) {
        if (block->preds[i] == pred) {
            for (int j = i + 1; j < block->pred_count; j++) {
                block->preds[j - 1] = block->preds[j];
            }
            block->pred_count--;
            return;
        }
    }
}

bool ir_optimize_control_flow(KrtIRModule* module, IROptimizer* stats) {
    if (!module) {
        return false;
    }

    bool changed = false;
    int cf_count = 0;

    KrtIRFunction* func = module->functions;
    while (func) {
        KrtIRBasicBlock* block = func->entry_block;
        while (block) {
            KrtIRInst* inst = block->first_inst;
            while (inst) {
                if (inst->opcode == KRT_IR_BRANCH && inst->operand_count >= 1 && block->succ_count == 2 &&
                    block->succs && block->succs[0] && block->succs[1]) {
                    bool taken = false;
                    if (ir_branch_condition_value(&inst->operands[0], &taken)) {
                        KrtIRBasicBlock* target = taken ? block->succs[0] : block->succs[1];
                        KrtIRBasicBlock* discarded = taken ? block->succs[1] : block->succs[0];
                        ir_block_remove_pred(discarded, block);
                        block->succs[0] = target;
                        block->succ_count = 1;
                        inst->opcode = KRT_IR_JUMP;
                        inst->operand_count = 0;
                        changed = true;
                        cf_count++;
                    }
                }
                inst = inst->next;
            }
            block = block->next;
        }
        func = func->next;
    }

    if (stats) {
        stats->control_flow_count += cf_count;
        stats->optimization_count += cf_count;
    }

    return changed;
}

#include "IrInline.inc"
#include "IrPureCse.inc"
#include "IrRecursiveInline.inc"

bool ir_optimize_function_inlining(KrtIRModule* module, IROptimizer* stats) {
    if (!module) {
        return false;
    }
    bool changed = inline_small_functions(module, stats);
    changed |= eliminate_pure_expressions(module, stats);
    changed |= inline_recursive_functions(module, stats);
    changed |= eliminate_pure_expressions(module, stats);
    changed |= eliminate_unused_integers(module);
    changed |= ir_optimize_dead_code_elimination(module, stats);
    return changed;
}

void ir_optimize_module(IROptimizer* optimizer, KrtIRModule* module, OptimizationFlags flags) {
    if (!optimizer || !module) {
        return;
    }

    double start_time = get_time_seconds();
    if (flags & OPT_FUNCTION_INLINING) {
        ir_optimize_function_inlining(module, optimizer);
    }
    int pass = 0;
    bool changed = true;

    while (changed && pass < KRT_MAX_OPTIMIZATION_PASSES) {
        changed = false;
        pass++;

        if (flags & OPT_CONSTANT_FOLDING) {
            changed |= ir_optimize_constant_folding(module, optimizer);
        }

        if (flags & OPT_CONSTANT_PROPAGATION) {
            changed |= ir_optimize_constant_propagation(module, optimizer);
        }

        if (flags & OPT_COPY_PROPAGATION) {
            changed |= ir_optimize_copy_propagation(module, optimizer);
        }

        if (flags & OPT_COMMON_SUBEXPRESSION_ELIMINATION) {
            changed |= ir_optimize_common_subexpression_elimination(module, optimizer);
        }

        if (flags & OPT_STRENGTH_REDUCTION) {
            changed |= ir_optimize_strength_reduction(module, optimizer);
        }

        if (flags & OPT_DEAD_CODE_ELIMINATION) {
            changed |= ir_optimize_dead_code_elimination(module, optimizer);
        }

        if (flags & OPT_CONTROL_FLOW_OPTIMIZATION) {
            changed |= ir_optimize_control_flow(module, optimizer);
        }
    }

    optimizer->time_spent += get_time_seconds() - start_time;
}

int ir_optimizer_get_total_optimizations(IROptimizer* optimizer) {
    return optimizer ? optimizer->optimization_count : 0;
}

double ir_optimizer_get_time_spent(IROptimizer* optimizer) {
    return optimizer ? optimizer->time_spent : 0.0;
}

void ir_optimizer_print_stats(IROptimizer* optimizer) {
    if (!optimizer) {
        return;
    }

    printf("IR Optimization Statistics:\n");
    printf("  Total optimizations: %d\n", optimizer->optimization_count);
    printf("  Time spent: %.3f seconds\n", optimizer->time_spent);
    printf("  Constant folding: %d\n", optimizer->constant_fold_count);
    printf("  Strength reduction: %d\n", optimizer->strength_reduce_count);
    printf("  Dead code elimination: %d\n", optimizer->dead_code_count);
    printf("  Common subexpression elimination: %d\n", optimizer->cse_count);
    printf("  Function inlining: %d\n", optimizer->function_inline_count);
    printf("  Control flow optimization: %d\n", optimizer->control_flow_count);
}

int ir_optimizer_get_constant_fold_count(IROptimizer* optimizer) {
    return optimizer ? optimizer->constant_fold_count : 0;
}

int ir_optimizer_get_strength_reduce_count(IROptimizer* optimizer) {
    return optimizer ? optimizer->strength_reduce_count : 0;
}

int ir_optimizer_get_dead_code_count(IROptimizer* optimizer) {
    return optimizer ? optimizer->dead_code_count : 0;
}

int ir_optimizer_get_cse_count(IROptimizer* optimizer) {
    return optimizer ? optimizer->cse_count : 0;
}

int ir_optimizer_get_function_inline_count(IROptimizer* optimizer) {
    return optimizer ? optimizer->function_inline_count : 0;
}

int ir_optimizer_get_control_flow_count(IROptimizer* optimizer) {
    return optimizer ? optimizer->control_flow_count : 0;
}
