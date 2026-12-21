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
        return strcmp(a->data.name, b->data.name) == 0;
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

static double fold_binary_op(KrtIROpcode op, double left, double right) {
    switch (op) {
    case KRT_IR_ADD:
        return left + right;
    case KRT_IR_SUB:
        return left - right;
    case KRT_IR_MUL:
        return left * right;
    case KRT_IR_DIV:
        return right != 0 ? left / right : 0;
    case KRT_IR_MOD:
        return right != 0 ? fmod(left, right) : 0;
    case KRT_IR_AND:
        return (int64_t)left & (int64_t)right;
    case KRT_IR_OR:
        return (int64_t)left | (int64_t)right;
    case KRT_IR_XOR:
        return (int64_t)left ^ (int64_t)right;
    case KRT_IR_LSHIFT:
        return (int64_t)left << (int)right;
    case KRT_IR_RSHIFT:
        return (int64_t)left >> (int)right;
    case KRT_IR_LT:
        return left < right ? 1 : 0;
    case KRT_IR_GT:
        return left > right ? 1 : 0;
    case KRT_IR_EQ:
        return left == right ? 1 : 0;
    case KRT_IR_LE:
        return left <= right ? 1 : 0;
    case KRT_IR_GE:
        return left >= right ? 1 : 0;
    case KRT_IR_NE:
        return left != right ? 1 : 0;
    default:
        return 0;
    }
}

static bool fold_constant_unary(KrtIROpcode op, double operand, double* result) {
    switch (op) {
    case KRT_IR_SUB:
        *result = -operand;
        return true;
    default:
        return false;
    }
}

static bool fold_constant_binary(KrtIROpcode op, double left, double right, double* result) {
    if (op == KRT_IR_DIV && right == 0) {
        return false;
    }
    if (op == KRT_IR_MOD && right == 0) {
        return false;
    }
    *result = fold_binary_op(op, left, right);
    return true;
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
                if (inst->operand_count == 2 && is_pure_operation(inst->opcode) &&
                    (inst->operands[0].type == KRT_IR_VALUE_INTEGER ||
                     inst->operands[1].type == KRT_IR_VALUE_INTEGER) &&
                    KrtIrFoldInteger(inst->opcode, inst->operands[0], inst->operands[1], &integer_result)) {
                    inst->opcode = KRT_IR_IMM;
                    inst->operands[0] = integer_result;
                    inst->operand_count = 1;
                    changed = true;
                    fold_count++;
                } else if (inst->operand_count == 2 && is_pure_operation(inst->opcode) &&
                           is_constant_value(&inst->operands[0]) && is_constant_value(&inst->operands[1])) {

                    double left = inst->operands[0].data.imm;
                    double right = inst->operands[1].data.imm;
                    double result;

                    if (fold_constant_binary(inst->opcode, left, right, &result)) {
                        inst->opcode = KRT_IR_IMM;
                        inst->operands[0].data.imm = result;
                        inst->operand_count = 1;
                        changed = true;
                        fold_count++;
                    }
                } else if (inst->operand_count == 1 && inst->opcode == KRT_IR_SUB &&
                           is_constant_value(&inst->operands[0])) {
                    double result;
                    if (fold_constant_unary(inst->opcode, inst->operands[0].data.imm, &result)) {
                        inst->opcode = KRT_IR_IMM;
                        inst->operands[0].data.imm = result;
                        changed = true;
                        fold_count++;
                    }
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

static bool is_constant_integer_or_imm(const KrtIRValue* value) {
    return value && (value->type == KRT_IR_VALUE_IMM || value->type == KRT_IR_VALUE_INTEGER);
}

static bool can_propagate_constant_operand(KrtIROpcode opcode, int operand_index) {
    if (opcode == KRT_IR_IMM) {
        return false;
    }
    if (is_pure_operation(opcode)) {
        return true;
    }
    return (opcode == KRT_IR_COPY || opcode == KRT_IR_BRANCH) && operand_index == 0;
}

static void invalidate_constant_entry(ConstantTable* constants, int temp_id) {
    for (int i = 0; i < constants->count; i++) {
        if (constants->entries[i].temp_id == temp_id) {
            constants->entries[i].is_constant = false;
            return;
        }
    }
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
        constants.capacity = 256;
        constants.entries = (ConstantEntry*)KRT_CALLOC(constants.capacity, sizeof(ConstantEntry));
        if (!constants.entries) {
            func = func->next;
            continue;
        }

        KrtIRBasicBlock* block = func->entry_block;
        while (block) {
            constants.count = 0;
            bool block_changed = false;
            KrtIRInst* inst = block->first_inst;
            while (inst) {
                for (int i = 0; i < inst->operand_count; i++) {
                    if (!can_propagate_constant_operand(inst->opcode, i) ||
                        inst->operands[i].type != KRT_IR_VALUE_TEMP) {
                        continue;
                    }
                    for (int j = 0; j < constants.count; j++) {
                        if (constants.entries[j].temp_id == inst->operands[i].data.index &&
                            constants.entries[j].is_constant &&
                            constants.entries[j].constant_value.value_type == inst->operands[i].value_type) {
                            inst->operands[i] = constants.entries[j].constant_value;
                            changed = true;
                            block_changed = true;
                            prop_count++;
                            break;
                        }
                    }
                }

                if (inst->result.type == KRT_IR_VALUE_TEMP) {
                    int temp_id = inst->result.data.index;
                    if (inst->opcode == KRT_IR_IMM && inst->operand_count == 1 &&
                        is_constant_integer_or_imm(&inst->operands[0]) &&
                        inst->operands[0].value_type == inst->result.value_type) {
                        bool found = false;
                        for (int i = 0; i < constants.count; i++) {
                            if (constants.entries[i].temp_id == temp_id) {
                                constants.entries[i].constant_value = inst->operands[0];
                                constants.entries[i].is_constant = true;
                                found = true;
                                break;
                            }
                        }
                        if (!found && constants.count < constants.capacity) {
                            constants.entries[constants.count].temp_id = temp_id;
                            constants.entries[constants.count].constant_value = inst->operands[0];
                            constants.entries[constants.count].is_constant = true;
                            constants.count++;
                        }
                    } else {
                        invalidate_constant_entry(&constants, temp_id);
                    }
                }

                inst = inst->next;
            }
            if (block_changed) {
                KrtIrBlockInvalidateCache(block);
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
            KrtIrBlockInvalidateCache(block);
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
    KrtTokenType result_type;
    KrtIRValue left;
    KrtIRValue right;
    int temp_result;
} Expression;

static bool may_mutate_variables(KrtIROpcode opcode) {
    switch (opcode) {
    case KRT_IR_STORE:
    case KRT_IR_STOREPTR:
    case KRT_IR_ARRAY_STORE:
    case KRT_IR_CALL:
    case KRT_IR_CALL_INDIRECT:
    case KRT_IR_SYSCALL:
    case KRT_IR_ADDRESS_OF:
    case KRT_IR_ALLOC:
    case KRT_IR_STACKALLOC:
        return true;
    default:
        return false;
    }
}

static bool expr_uses_temp(const Expression* expr, int temp_id) {
    if (expr->temp_result == temp_id) {
        return true;
    }
    if (expr->left.type == KRT_IR_VALUE_TEMP && expr->left.data.index == temp_id) {
        return true;
    }
    if (expr->right.type == KRT_IR_VALUE_TEMP && expr->right.data.index == temp_id) {
        return true;
    }
    return false;
}

static int invalidate_expressions(Expression* exprs, int expr_count, KrtIRInst* inst) {
    bool kill_mem = may_mutate_variables(inst->opcode) || inst->result.type == KRT_IR_VALUE_VAR;
    bool kill_temp = inst->result.type == KRT_IR_VALUE_TEMP;
    bool kill_arg = inst->result.type == KRT_IR_VALUE_ARG;
    int temp_id = kill_temp ? inst->result.data.index : -1;
    int arg_id = kill_arg ? inst->result.data.index : -1;
    int kept = 0;
    for (int i = 0; i < expr_count; i++) {
        if (kill_temp && expr_uses_temp(&exprs[i], temp_id)) {
            continue;
        }
        if (kill_mem && (exprs[i].left.type == KRT_IR_VALUE_VAR || exprs[i].right.type == KRT_IR_VALUE_VAR ||
                         exprs[i].left.type == KRT_IR_VALUE_ARG || exprs[i].right.type == KRT_IR_VALUE_ARG)) {
            continue;
        }
        if (kill_arg && ((exprs[i].left.type == KRT_IR_VALUE_ARG && exprs[i].left.data.index == arg_id) ||
                         (exprs[i].right.type == KRT_IR_VALUE_ARG && exprs[i].right.data.index == arg_id))) {
            continue;
        }
        if (kept != i) {
            exprs[kept] = exprs[i];
        }
        kept++;
    }
    return kept;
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
            bool block_changed = false;
            KrtIRInst* inst = block->first_inst;
            while (inst) {
                bool candidate = is_pure_operation(inst->opcode) && inst->opcode != KRT_IR_IMM &&
                                 inst->operand_count == 2 && inst->result.type == KRT_IR_VALUE_TEMP;
                bool found = false;
                if (candidate) {
                    for (int i = 0; i < expr_count; i++) {
                        if (exprs[i].opcode == inst->opcode &&
                            exprs[i].result_type == inst->result.value_type &&
                            values_equal(&exprs[i].left, &inst->operands[0]) &&
                            values_equal(&exprs[i].right, &inst->operands[1])) {
                            inst->opcode = KRT_IR_COPY;
                            inst->operand_count = 1;
                            inst->operands[0].type = KRT_IR_VALUE_TEMP;
                            inst->operands[0].value_type = exprs[i].result_type;
                            inst->operands[0].data.index = exprs[i].temp_result;
                            changed = true;
                            block_changed = true;
                            found = true;
                            cse_count++;
                            break;
                        }
                    }
                }

                expr_count = invalidate_expressions(exprs, expr_count, inst);

                if (candidate && !found && expr_count < expr_capacity) {
                    exprs[expr_count].opcode = inst->opcode;
                    exprs[expr_count].result_type = inst->result.value_type;
                    exprs[expr_count].left = inst->operands[0];
                    exprs[expr_count].right = inst->operands[1];
                    exprs[expr_count].temp_result = inst->result.data.index;
                    expr_count++;
                }

                inst = inst->next;
            }
            if (block_changed) {
                KrtIrBlockInvalidateCache(block);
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
            bool block_changed = false;
            KrtIRInst* inst = block->first_inst;
            while (inst) {
                if (inst->opcode == KRT_IR_COPY && inst->operand_count == 1 &&
                    inst->result.type == KRT_IR_VALUE_TEMP &&
                    inst->operands[0].type == KRT_IR_VALUE_TEMP &&
                    inst->operands[0].value_type == inst->result.value_type) {
                    int copy_from = inst->operands[0].data.index;
                    int copy_to = inst->result.data.index;
                    if (copy_from != copy_to) {
                        KrtIRInst* use = inst->next;
                        while (use) {
                            for (int i = 0; i < use->operand_count; i++) {
                                if (use->operands[i].type == KRT_IR_VALUE_TEMP &&
                                    use->operands[i].data.index == copy_to &&
                                    use->operands[i].value_type == inst->operands[0].value_type) {
                                    use->operands[i].data.index = copy_from;
                                    changed = true;
                                    block_changed = true;
                                    copy_count++;
                                }
                            }
                            if (use->result.type == KRT_IR_VALUE_TEMP &&
                                (use->result.data.index == copy_to || use->result.data.index == copy_from)) {
                                break;
                            }
                            use = use->next;
                        }
                    }
                }
                inst = inst->next;
            }
            if (block_changed) {
                KrtIrBlockInvalidateCache(block);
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

/* A temporary already holds the value of a short-lived local assignment.
 * If another copy overwrites that same local before any observing operation,
 * its intermediate reads can use the original temporary directly. */
static bool ir_forward_local_copy(KrtIRModule* module, KrtIRInst* first) {
    KrtIRValue local = first->result;
    int bits = KrtTokenIntegerBits(local.value_type);
    if (first->opcode != KRT_IR_COPY || first->operand_count != 1 || local.type != KRT_IR_VALUE_VAR ||
        !local.data.name || (bits != 32 && bits != 64)) {
        return false;
    }
    KrtIRValue value = first->operands[0];
    if (value.type != KRT_IR_VALUE_TEMP || value.value_type != local.value_type) {
        return false;
    }
    KrtIRInst* stop = first->next;
    for (int count = 0; stop && count < 16; count++, stop = stop->next) {
        bool rebind = stop->opcode == KRT_IR_COPY && stop->operand_count == 1 &&
                      stop->result.type == KRT_IR_VALUE_VAR && stop->result.data.name &&
                      values_equal(&local, &stop->result);
        if (!rebind && (!is_pure_operation(stop->opcode) || stop->opcode == KRT_IR_DIV || stop->opcode == KRT_IR_MOD ||
                        stop->result.type != KRT_IR_VALUE_TEMP || stop->result.data.index == value.data.index)) {
            return false;
        }
        for (int j = 0; j < stop->operand_count; j++) {
            KrtIRValue operand = stop->operands[j];
            if (operand.type == KRT_IR_VALUE_VAR &&
                (!operand.data.name ||
                 (!strcmp(operand.data.name, local.data.name) && operand.value_type != local.value_type))) {
                return false;
            }
        }
        if (rebind) {
            for (int g = 0; g < module->global_count; g++) {
                if (!module->globals[g].name || !strcmp(module->globals[g].name, local.data.name)) {
                    return false;
                }
            }
            for (KrtIRInst* inst = first->next;; inst = inst->next) {
                for (int j = 0; j < inst->operand_count; j++) {
                    if (values_equal(&inst->operands[j], &local)) {
                        inst->operands[j] = value;
                    }
                }
                if (inst == stop) {
                    break;
                }
            }
            first->opcode = KRT_IR_NOP;
            return true;
        }
    }
    return false;
}

static void ir_forward_local_copies(KrtIRModule* module, IROptimizer* optimizer) {
    for (KrtIRFunction* f = module->functions; f; f = f->next) {
        bool safe = true;
        for (KrtIRBasicBlock* b = f->entry_block; b && safe; b = b->next) {
            for (KrtIRInst* i = b->first_inst; i; i = i->next) {
                if (!is_pure_operation(i->opcode) && i->opcode != KRT_IR_COPY && i->opcode != KRT_IR_CAST &&
                    i->opcode != KRT_IR_BRANCH && i->opcode != KRT_IR_JUMP && i->opcode != KRT_IR_RETURN &&
                    i->opcode != KRT_IR_NOP) {
                    safe = false;
                    break;
                }
            }
        }
        if (safe) {
            for (KrtIRBasicBlock* b = f->entry_block; b; b = b->next) {
                for (KrtIRInst* i = b->first_inst; i; i = i->next) {
                    optimizer->optimization_count += ir_forward_local_copy(module, i);
                }
            }
        }
    }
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
                            inst->opcode = KRT_IR_IMM;
                            inst->operands[0].data.imm = 0;
                            inst->operand_count = 1;
                            changed = true;
                            reduce_count++;
                        } else if (val == 1) {
                            inst->opcode = KRT_IR_COPY;
                            inst->operand_count = 1;
                            inst->operands[0] = inst->operands[0];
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
                            inst->opcode = KRT_IR_IMM;
                            inst->operands[0].data.imm = 1;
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

static void remove_predecessor(KrtIRBasicBlock* target, KrtIRBasicBlock* pred) {
    if (!target || !pred) {
        return;
    }
    for (int i = 0; i < target->pred_count; i++) {
        if (target->preds[i] == pred) {
            for (int j = i + 1; j < target->pred_count; j++) {
                target->preds[j - 1] = target->preds[j];
            }
            target->pred_count--;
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
                    is_constant_integer_or_imm(&inst->operands[0])) {
                    bool taken = inst->operands[0].type == KRT_IR_VALUE_INTEGER
                                     ? (inst->operands[0].data.integer != 0)
                                     : (inst->operands[0].data.imm != 0);
                    KrtIRBasicBlock* keep = taken ? block->succs[0] : block->succs[1];
                    KrtIRBasicBlock* drop = taken ? block->succs[1] : block->succs[0];
                    inst->opcode = KRT_IR_JUMP;
                    inst->operand_count = 0;
                    block->succs[0] = keep;
                    block->succ_count = 1;
                    if (drop && drop != keep) {
                        remove_predecessor(drop, block);
                    }
                    KrtIrBlockInvalidateCache(block);
                    changed = true;
                    cf_count++;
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

#define KRT_LICM_MAX_BLOCKS 512

static int licm_block_index(KrtIRBasicBlock** blocks, int count, KrtIRBasicBlock* needle) {
    for (int i = 0; i < count; i++) {
        if (blocks[i] == needle) {
            return i;
        }
    }
    return -1;
}

static bool licm_is_terminator(KrtIROpcode opcode) {
    return opcode == KRT_IR_BRANCH || opcode == KRT_IR_JUMP || opcode == KRT_IR_RETURN;
}

static bool licm_is_hoistable_opcode(KrtIROpcode opcode) {
    if (!is_pure_operation(opcode)) {
        return false;
    }
    return opcode != KRT_IR_IMM && opcode != KRT_IR_DIV && opcode != KRT_IR_MOD;
}

static bool licm_rebuild_block_array(KrtIRBasicBlock* block) {
    int count = 0;
    for (KrtIRInst* inst = block->first_inst; inst; inst = inst->next) {
        count++;
    }
    if (count > block->inst_capacity) {
        int capacity = block->inst_capacity > 0 ? block->inst_capacity : 32;
        while (capacity < count) {
            capacity *= 2;
        }
        KrtIRInst** resized = (KrtIRInst**)KRT_REALLOC(block->insts, (size_t)capacity * sizeof(KrtIRInst*));
        if (!resized) {
            return false;
        }
        block->insts = resized;
        block->inst_capacity = capacity;
    }
    int idx = 0;
    KrtIRInst* last = NULL;
    for (KrtIRInst* inst = block->first_inst; inst; inst = inst->next) {
        block->insts[idx++] = inst;
        last = inst;
    }
    block->inst_count = count;
    block->last_inst = last;
    KrtIrBlockInvalidateCache(block);
    return true;
}

static bool licm_dominates(const uint64_t* dom, int words, int a, int b) {
    return (dom[(size_t)b * words + (a / 64)] & ((uint64_t)1 << (a % 64))) != 0;
}

static bool licm_compute_dominators(KrtIRBasicBlock** blocks, int n, uint64_t* dom, int words) {
    memset(dom, 0, (size_t)n * words * sizeof(uint64_t));
    bool reachable[KRT_LICM_MAX_BLOCKS] = {true};
    int queue[KRT_LICM_MAX_BLOCKS] = {0};
    int queued = 1;
    for (int cursor = 0; cursor < queued; cursor++) {
        KrtIRBasicBlock* block = blocks[queue[cursor]];
        for (int i = 0; i < block->succ_count; i++) {
            int id = licm_block_index(blocks, n, block->succs[i]);
            if (id < 0) {
                return false;
            }
            if (!reachable[id]) {
                reachable[id] = true;
                queue[queued++] = id;
            }
        }
    }
    dom[0] = 1ULL;
    for (int i = 1; i < n; i++) {
        if (!reachable[i]) {
            continue;
        }
        for (int w = 0; w < words; w++) {
            dom[(size_t)i * words + w] = ~(uint64_t)0;
        }
    }
    bool changed = true;
    int iter = 0;
    while (changed && iter++ < n * 4 + 8) {
        changed = false;
        for (int i = 1; i < n; i++) {
            KrtIRBasicBlock* b = blocks[i];
            if (!reachable[i]) {
                continue;
            }
            uint64_t next_row[KRT_LICM_MAX_BLOCKS / 64];
            bool init = false;
            for (int p = 0; p < b->pred_count; p++) {
                int pi = licm_block_index(blocks, n, b->preds[p]);
                if (pi < 0) {
                    return false;
                }
                if (!reachable[pi]) {
                    continue;
                }
                if (!init) {
                    memcpy(next_row, &dom[(size_t)pi * words], (size_t)words * sizeof(uint64_t));
                    init = true;
                } else {
                    for (int w = 0; w < words; w++) {
                        next_row[w] &= dom[(size_t)pi * words + w];
                    }
                }
            }
            if (!init) {
                return false;
            }
            next_row[i / 64] |= ((uint64_t)1 << (i % 64));
            if (memcmp(&dom[(size_t)i * words], next_row, (size_t)words * sizeof(uint64_t)) != 0) {
                memcpy(&dom[(size_t)i * words], next_row, (size_t)words * sizeof(uint64_t));
                changed = true;
            }
        }
    }
    return !changed;
}

/* A scalar parameter is an immutable input only if no instruction assigns
 * it or exposes its storage. Unknown memory effects disable this extension. */
static uint64_t licm_immutable_arguments(const KrtIRFunction* function) {
    int count = function->param_count;
    if (count <= 0 || count > 64 || !function->params) {
        return 0;
    }
    uint64_t mask = 0;
    for (int i = 0; i < count; i++) {
        if (!function->params[i].is_array && KrtTokenIntegerBits(function->params[i].type)) {
            mask |= UINT64_C(1) << i;
        }
    }
    for (KrtIRBasicBlock* b = function->entry_block; b && mask; b = b->next) {
        for (KrtIRInst* i = b->first_inst; i; i = i->next) {
            if (!is_pure_operation(i->opcode) && !licm_is_terminator(i->opcode) && i->opcode != KRT_IR_NOP &&
                i->opcode != KRT_IR_COPY && i->opcode != KRT_IR_CAST) {
                return 0;
            }
            if (i->result.type == KRT_IR_VALUE_ARG) {
                int id = i->result.data.index;
                if (id < 0 || id >= count) {
                    return 0;
                }
                mask &= ~(UINT64_C(1) << id);
            }
            if (i->result.type == KRT_IR_VALUE_VAR && i->result.data.name) {
                for (int n = 0; n < count; n++) {
                    if (function->params[n].name && !strcmp(function->params[n].name, i->result.data.name)) {
                        mask &= ~(UINT64_C(1) << n);
                    }
                }
            }
        }
    }
    return mask;
}

static bool licm_operands_invariant(KrtIRInst* inst, const int* def_count, const int* def_block, int max_temp,
                                    const bool* in_loop, const uint64_t* dom, int words, int preheader_idx,
                                    uint64_t immutable_args) {
    for (int i = 0; i < inst->operand_count; i++) {
        KrtIRValue* op = &inst->operands[i];
        if (op->type == KRT_IR_VALUE_IMM || op->type == KRT_IR_VALUE_INTEGER) {
            continue;
        }
        if (op->type == KRT_IR_VALUE_ARG && op->data.index >= 0 && op->data.index < 64 &&
            (immutable_args & (UINT64_C(1) << op->data.index))) {
            continue;
        }
        if (op->type != KRT_IR_VALUE_TEMP) {
            return false;
        }
        int tid = op->data.index;
        if (tid < 0 || tid >= max_temp || def_count[tid] != 1) {
            return false;
        }
        int db = def_block[tid];
        if (db < 0 || in_loop[db] || !licm_dominates(dom, words, db, preheader_idx)) {
            return false;
        }
    }
    return true;
}

static bool licm_hoist_loop(KrtIRBasicBlock** blocks, int block_count, const bool* in_loop, int header_idx,
                            int preheader_idx, const uint64_t* dom, int words, const int* def_count, int* def_block,
                            int max_temp, uint64_t immutable_args, IROptimizer* stats) {
    KrtIRBasicBlock* preheader = blocks[preheader_idx];
    bool changed = false;
    bool moved = true;
    int rounds = 0;

    while (moved && rounds++ < KRT_MAX_OPTIMIZATION_PASSES) {
        moved = false;
        for (int bi = 0; bi < block_count; bi++) {
            if (!in_loop[bi] || bi == header_idx || bi == preheader_idx) {
                continue;
            }
            KrtIRBasicBlock* block = blocks[bi];
            bool block_changed = false;
            KrtIRInst* prev = NULL;
            KrtIRInst* inst = block->first_inst;
            while (inst) {
                KrtIRInst* next = inst->next;
                int tid = inst->result.type == KRT_IR_VALUE_TEMP ? inst->result.data.index : -1;
                bool ok = tid >= 0 && tid < max_temp && def_count[tid] == 1 && licm_is_hoistable_opcode(inst->opcode) &&
                          licm_operands_invariant(inst, def_count, def_block, max_temp, in_loop, dom, words,
                                                  preheader_idx, immutable_args);
                if (!ok) {
                    prev = inst;
                    inst = next;
                    continue;
                }
                if (prev) {
                    prev->next = next;
                } else {
                    block->first_inst = next;
                }
                if (block->last_inst == inst) {
                    block->last_inst = prev;
                }

                KrtIRInst* pre_prev = NULL;
                KrtIRInst* pre_cur = preheader->first_inst;
                while (pre_cur && !licm_is_terminator(pre_cur->opcode)) {
                    pre_prev = pre_cur;
                    pre_cur = pre_cur->next;
                }
                if (pre_prev) {
                    pre_prev->next = inst;
                } else {
                    preheader->first_inst = inst;
                }
                inst->next = pre_cur;
                def_block[tid] = preheader_idx;
                block_changed = true;
                moved = true;
                changed = true;
                if (stats) {
                    stats->loop_invariant_count++;
                    stats->optimization_count++;
                }
                inst = next;
            }
            if (block_changed) {
                licm_rebuild_block_array(block);
                licm_rebuild_block_array(preheader);
            }
        }
    }
    return changed;
}

bool ir_optimize_loop_invariant_code_motion(KrtIRModule* module, IROptimizer* stats) {
    if (!module) {
        return false;
    }

    bool changed = false;
    for (KrtIRFunction* func = module->functions; func; func = func->next) {
        int block_count = 0;
        int max_temp = 0;
        for (KrtIRBasicBlock* b = func->entry_block; b; b = b->next) {
            block_count++;
            for (KrtIRInst* inst = b->first_inst; inst; inst = inst->next) {
                if (inst->result.type == KRT_IR_VALUE_TEMP && inst->result.data.index + 1 > max_temp) {
                    max_temp = inst->result.data.index + 1;
                }
            }
        }
        if (block_count < 2 || block_count > KRT_LICM_MAX_BLOCKS || max_temp <= 0) {
            continue;
        }

        int words = (block_count + 63) / 64;
        KrtIRBasicBlock** blocks = (KrtIRBasicBlock**)KRT_MALLOC((size_t)block_count * sizeof(KrtIRBasicBlock*));
        uint64_t* dom = (uint64_t*)KRT_MALLOC((size_t)block_count * words * sizeof(uint64_t));
        bool* in_loop = (bool*)KRT_CALLOC((size_t)block_count, sizeof(bool));
        int* worklist = (int*)KRT_MALLOC((size_t)block_count * sizeof(int));
        int* def_count = (int*)KRT_CALLOC((size_t)max_temp, sizeof(int));
        int* def_block = (int*)KRT_MALLOC((size_t)max_temp * sizeof(int));
        if (!blocks || !dom || !in_loop || !worklist || !def_count || !def_block) {
            KRT_FREE(blocks);
            KRT_FREE(dom);
            KRT_FREE(in_loop);
            KRT_FREE(worklist);
            KRT_FREE(def_count);
            KRT_FREE(def_block);
            continue;
        }
        for (int t = 0; t < max_temp; t++) {
            def_block[t] = -1;
        }

        int bi = 0;
        for (KrtIRBasicBlock* b = func->entry_block; b; b = b->next) {
            blocks[bi] = b;
            for (KrtIRInst* inst = b->first_inst; inst; inst = inst->next) {
                if (inst->result.type == KRT_IR_VALUE_TEMP) {
                    int tid = inst->result.data.index;
                    if (tid >= 0 && tid < max_temp) {
                        def_count[tid]++;
                        def_block[tid] = bi;
                    }
                }
            }
            bi++;
        }

        bool valid_cfg = licm_compute_dominators(blocks, block_count, dom, words);
        uint64_t immutable_args = licm_immutable_arguments(func);

        for (int li = 0; valid_cfg && li < block_count; li++) {
            KrtIRBasicBlock* latch = blocks[li];
            for (int si = 0; si < latch->succ_count; si++) {
                int hi = licm_block_index(blocks, block_count, latch->succs[si]);
                if (hi < 0 || hi == li || !licm_dominates(dom, words, hi, li)) {
                    continue;
                }
                memset(in_loop, 0, (size_t)block_count * sizeof(bool));
                in_loop[hi] = true;
                in_loop[li] = true;
                int wtop = 0;
                worklist[wtop++] = li;
                while (wtop > 0) {
                    KrtIRBasicBlock* cur = blocks[worklist[--wtop]];
                    for (int pi = 0; pi < cur->pred_count; pi++) {
                        int idx = licm_block_index(blocks, block_count, cur->preds[pi]);
                        if (idx >= 0 && !in_loop[idx]) {
                            in_loop[idx] = true;
                            worklist[wtop++] = idx;
                        }
                    }
                }

                KrtIRBasicBlock* header = blocks[hi];
                int preheader_idx = -1;
                int outside_preds = 0;
                for (int pi = 0; pi < header->pred_count; pi++) {
                    int idx = licm_block_index(blocks, block_count, header->preds[pi]);
                    if (idx >= 0 && !in_loop[idx]) {
                        preheader_idx = idx;
                        outside_preds++;
                    }
                }
                bool single_entry = true;
                for (int i = 0; i < block_count && single_entry; i++) {
                    single_entry = !in_loop[i] || licm_dominates(dom, words, hi, i);
                }
                if (single_entry && outside_preds == 1 && preheader_idx >= 0 &&
                    blocks[preheader_idx]->succ_count == 1 && blocks[preheader_idx]->succs[0] == header) {
                    changed |= licm_hoist_loop(blocks, block_count, in_loop, hi, preheader_idx, dom, words, def_count,
                                               def_block, max_temp, immutable_args, stats);
                }
            }
        }

        KRT_FREE(blocks);
        KRT_FREE(dom);
        KRT_FREE(in_loop);
        KRT_FREE(worklist);
        KRT_FREE(def_count);
        KRT_FREE(def_block);
    }
    return changed;
}

#include "IrInline.inc"
#include "IrPureCse.inc"
#include "IrRecursiveInline.inc"

/* Collapse repeated subproblems within one straight-line recursive arm only.
 * The scalar body proof rules out mutable state, other calls, and observable
 * frames. The first evaluation remains in place even if it can trap or loop. */
static void reuse_local_recursive_calls(KrtIRModule* module, IROptimizer* stats) {
    for (KrtIRFunction* f = module->functions; f; f = f->next) {
        if (!f->has_calls || !recursive_scalar_signature(f)) {
            continue;
        }
        KrtIRBasicBlock* path[KRT_RECURSIVE_BLOCK_LIMIT];
        int calls = 0, size = 0, changes = 0;
        if (!recursive_check_block(f, f->entry_block, path, 0, &calls, &size) || calls < 2) {
            continue;
        }
        KrtPureFunction self = {f, -1, true};
        for (KrtIRBasicBlock* b = f->entry_block; b; b = b->next) {
            for (KrtIRInst* i = b->first_inst; i; i = i->next) {
                if (licm_is_terminator(i->opcode)) {
                    break;
                }
                if (recursive_self_call(f, i) && recursive_has_later_call(f, i)) {
                    changes += number_pure_block(b, &self, 1);
                    break;
                }
            }
        }
        if (changes) {
            stats->optimization_count += changes;
            stats->cse_count += changes;
            eliminate_unused_integers(f, f->next);
        }
    }
}

bool ir_optimize_function_inlining(KrtIRModule* module, IROptimizer* stats) {
    bool changed = inline_small_functions(module, stats);
    changed |= eliminate_pure_expressions(module, stats);
    changed |= inline_recursive_functions(module, stats);
    changed |= eliminate_pure_expressions(module, stats);
    changed |= eliminate_unused_integers(module->functions, NULL);
    changed |= ir_optimize_dead_code_elimination(module, stats);
    return changed;
}

bool ir_optimize_escape_analysis(KrtIRModule* module, IROptimizer* stats) {
    (void)module;
    (void)stats;
    return false;
}

void ir_optimize_module(IROptimizer* optimizer, KrtIRModule* module, OptimizationFlags flags) {
    if (!optimizer || !module) {
        return;
    }

    double start_time = get_time_seconds();
    if (flags & OPT_FUNCTION_INLINING) {
        ir_optimize_function_inlining(module, optimizer);
    }
    if ((flags & OPT_COMMON_SUBEXPRESSION_ELIMINATION) && !(flags & OPT_FUNCTION_INLINING)) {
        reuse_local_recursive_calls(module, optimizer);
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
            if (pass == 1 && (flags & OPT_DEAD_CODE_ELIMINATION)) {
                ir_forward_local_copies(module, optimizer);
            }
            changed |= ir_optimize_common_subexpression_elimination(module, optimizer);
        }

        if (flags & OPT_LOOP_INVARIANT_CODE_MOTION) {
            changed |= ir_optimize_loop_invariant_code_motion(module, optimizer);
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
    printf("  Control flow optimization: %d\n", optimizer->control_flow_count);
}

int ir_optimizer_get_constant_fold_count(IROptimizer* optimizer) {
    return optimizer ? optimizer->constant_fold_count : 0;
}

int ir_optimizer_get_strength_reduce_count(IROptimizer* optimizer) {
    return optimizer ? optimizer->strength_reduce_count : 0;
}
