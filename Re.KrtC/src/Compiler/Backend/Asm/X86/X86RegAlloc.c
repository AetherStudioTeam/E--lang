#include "../../BackendAllocation.h"
#include "X86RegAlloc.h"
#include <string.h>

static const int g_caller_saved_count = 1;

static const int g_callee_saved_count = 5;

const char* g_allocable_regs[X86_NUM_ALLOCABLE_REGS] = {"r10", "rbx", "r12", "r13", "r14", "r15"};

static int find_max_temp_index(KrtIRFunction* func) {
    int max_temp = 0;
    KrtIRBasicBlock* block = func->entry_block;
    while (block) {
        KrtIRInst* inst = block->first_inst;
        while (inst) {
            for (int i = 0; i < inst->operand_count; i++) {
                if (inst->operands[i].type == KRT_IR_VALUE_TEMP) {
                    int idx = inst->operands[i].data.index;
                    if (idx > max_temp) {
                        max_temp = idx;
                    }
                }
            }
            if (inst->result.type == KRT_IR_VALUE_TEMP) {
                int idx = inst->result.data.index;
                if (idx > max_temp) {
                    max_temp = idx;
                }
            }
            inst = inst->next;
        }
        block = block->next;
    }
    return max_temp + 1;
}

static void liveness_init_set(LiveSet* set) {
    memset(set->bits, 0, sizeof(set->bits));
}

int liveness_is_live(LiveSet* set, int temp_idx) {
    if (temp_idx < 0 || temp_idx >= X86_LIVESET_BITS) {
        return 0;
    }
    int byte_idx = temp_idx / 8;
    int bit_idx = temp_idx % 8;
    return (set->bits[byte_idx] >> bit_idx) & 1;
}

void liveness_add(LiveSet* set, int temp_idx) {
    if (temp_idx < 0 || temp_idx >= X86_LIVESET_BITS) {
        return;
    }
    int byte_idx = temp_idx / 8;
    int bit_idx = temp_idx % 8;
    set->bits[byte_idx] |= (1 << bit_idx);
}

void liveness_remove(LiveSet* set, int temp_idx) {
    if (temp_idx < 0 || temp_idx >= X86_LIVESET_BITS) {
        return;
    }
    int byte_idx = temp_idx / 8;
    int bit_idx = temp_idx % 8;
    set->bits[byte_idx] &= ~(1 << bit_idx);
}

void liveness_union(LiveSet* result, LiveSet* a, LiveSet* b) {
    for (int i = 0; i < X86_LIVESET_BYTES; i++) {
        result->bits[i] = a->bits[i] | b->bits[i];
    }
}

static void liveness_copy(LiveSet* dst, LiveSet* src) {
    memcpy(dst->bits, src->bits, sizeof(dst->bits));
}

static int liveness_equal(LiveSet* a, LiveSet* b) {
    return memcmp(a->bits, b->bits, sizeof(a->bits)) == 0;
}

LivenessAnalysis* liveness_analysis_create(KrtIRFunction* func) {
    if (!func) {
        return NULL;
    }
    LivenessAnalysis* analysis = backend_allocate_zeroed(1, sizeof(LivenessAnalysis));

    int block_count = 0;
    KrtIRBasicBlock* block = func->entry_block;
    while (block) {
        block_count++;
        block = block->next;
    }
    analysis->block_count = block_count;
    analysis->block_info = backend_allocate_zeroed(block_count, sizeof(BlockLiveInfo));

    int inst_count = 0;
    block = func->entry_block;
    while (block) {
        KrtIRInst* inst = block->first_inst;
        while (inst) {
            inst_count++;
            inst = inst->next;
        }
        block = block->next;
    }
    analysis->inst_count = inst_count;
    analysis->inst_live = backend_allocate_zeroed(inst_count, sizeof(LiveSet));

    return analysis;
}

void liveness_analysis_destroy(LivenessAnalysis* analysis) {
    if (analysis) {
        KRT_FREE(analysis->block_info);
        KRT_FREE(analysis->inst_live);
        KRT_FREE(analysis);
    }
}

static int find_block_index(KrtIRBasicBlock** blocks, int block_count, KrtIRBasicBlock* target) {
    if (!blocks || !target) {
        return -1;
    }
    for (int i = 0; i < block_count; i++) {
        if (blocks[i] == target) {
            return i;
        }
    }
    return -1;
}

int liveness_analysis_run(LivenessAnalysis* analysis, KrtIRFunction* func) {
    if (!analysis || !func) {
        return 0;
    }
    int block_count = 0;
    int inst_count = 0;
    KrtIRBasicBlock* block = func->entry_block;
    while (block) {
        block_count++;
        KrtIRInst* inst = block->first_inst;
        while (inst) {
            inst_count++;
            inst = inst->next;
        }
        block = block->next;
    }
    if (block_count > analysis->block_count || inst_count > analysis->inst_count) {
        return 0;
    }

    KrtIRBasicBlock** blocks = backend_allocate_zeroed((size_t)block_count, sizeof(KrtIRBasicBlock*));
    int* block_start = backend_allocate_zeroed((size_t)block_count, sizeof(int));
    int* block_inst_count = backend_allocate_zeroed((size_t)block_count, sizeof(int));
    KrtIRInst** insts = backend_allocate_zeroed((size_t)(inst_count > 0 ? inst_count : 1), sizeof(KrtIRInst*));

    int block_idx = 0;
    int global_inst_idx = 0;
    block = func->entry_block;
    while (block) {
        blocks[block_idx] = block;
        block_start[block_idx] = global_inst_idx;
        BlockLiveInfo* info = &analysis->block_info[block_idx];
        liveness_init_set(&info->use);
        liveness_init_set(&info->def);
        liveness_init_set(&info->live_in);
        liveness_init_set(&info->live_out);
        KrtIRInst* inst = block->first_inst;
        while (inst) {
            insts[global_inst_idx++] = inst;
            for (int i = 0; i < inst->operand_count; i++) {
                if (inst->operands[i].type == KRT_IR_VALUE_TEMP) {
                    int temp_idx = inst->operands[i].data.index;
                    if (!liveness_is_live(&info->def, temp_idx)) {
                        liveness_add(&info->use, temp_idx);
                    }
                }
            }
            if (inst->result.type == KRT_IR_VALUE_TEMP) {
                liveness_add(&info->def, inst->result.data.index);
            }
            inst = inst->next;
        }
        block_inst_count[block_idx] = global_inst_idx - block_start[block_idx];
        block_idx++;
        block = block->next;
    }

    int changed = 1;
    while (changed) {
        changed = 0;
        for (int b = 0; b < block_count; b++) {
            KrtIRBasicBlock* current = blocks[b];
            BlockLiveInfo* info = &analysis->block_info[b];
            LiveSet new_out;
            liveness_init_set(&new_out);
            for (int s = 0; s < current->succ_count; s++) {
                KrtIRBasicBlock* succ = current->succs ? current->succs[s] : NULL;
                int succ_idx = find_block_index(blocks, block_count, succ);
                if (succ_idx >= 0) {
                    liveness_union(&new_out, &new_out, &analysis->block_info[succ_idx].live_in);
                }
            }
            LiveSet new_in;
            liveness_copy(&new_in, &info->use);
            for (int t = 0; t < X86_LIVESET_BITS; t++) {
                if (liveness_is_live(&new_out, t) && !liveness_is_live(&info->def, t)) {
                    liveness_add(&new_in, t);
                }
            }
            if (!liveness_equal(&info->live_out, &new_out) || !liveness_equal(&info->live_in, &new_in)) {
                liveness_copy(&info->live_out, &new_out);
                liveness_copy(&info->live_in, &new_in);
                changed = 1;
            }
        }
    }

    for (int b = 0; b < block_count; b++) {
        LiveSet live;
        liveness_copy(&live, &analysis->block_info[b].live_out);
        int start = block_start[b];
        int end = start + block_inst_count[b];
        for (int k = end - 1; k >= start; k--) {
            KrtIRInst* inst = insts[k];
            liveness_copy(&analysis->inst_live[k], &live);
            if (inst->result.type == KRT_IR_VALUE_TEMP) {
                liveness_remove(&live, inst->result.data.index);
            }
            for (int i = 0; i < inst->operand_count; i++) {
                if (inst->operands[i].type == KRT_IR_VALUE_TEMP) {
                    liveness_add(&live, inst->operands[i].data.index);
                }
            }
        }
    }

    KRT_FREE(insts);
    KRT_FREE(block_inst_count);
    KRT_FREE(block_start);
    KRT_FREE(blocks);
    return 1;
}

ConflictGraph* conflict_graph_create(void) {
    ConflictGraph* graph = backend_allocate_zeroed(1, sizeof(ConflictGraph));
    return graph;
}

void conflict_graph_destroy(ConflictGraph* graph) {
    if (!graph) {
        return;
    }

    for (int i = 0; i < graph->node_count; i++) {
        if (graph->nodes[i]) {
            KRT_FREE(graph->nodes[i]->neighbors);
            KRT_FREE(graph->nodes[i]);
        }
    }
    KRT_FREE(graph);
}

static ConflictNode* conflict_graph_get_or_create_node(ConflictGraph* graph, int temp_idx) {
    if (!graph || temp_idx < 0 || temp_idx >= X86_LIVESET_BITS) {
        return NULL;
    }

    for (int i = 0; i < graph->node_count; i++) {
        if (graph->nodes[i] && graph->nodes[i]->temp_idx == temp_idx) {
            return graph->nodes[i];
        }
    }

    if (graph->node_count >= X86_MAX_CONFLICT_NODES) {
        if (!graph->limit_warned) {
            KrtError("X86 conflict graph limit reached (%d nodes); allocation may be incomplete",
                     X86_MAX_CONFLICT_NODES);
            graph->limit_warned = 1;
        }
        return NULL;
    }

    ConflictNode* node = backend_allocate_zeroed(1, sizeof(ConflictNode));
    node->temp_idx = temp_idx;
    node->color = -1;
    node->is_spilled = 0;
    node->neighbors = backend_allocate_zeroed(8, sizeof(ConflictNode*));
    node->neighbor_capacity = 8;
    node->neighbor_count = 0;

    graph->nodes[graph->node_count++] = node;
    return node;
}

void conflict_graph_add_edge(ConflictGraph* graph, int temp_a, int temp_b) {
    if (!graph || temp_a == temp_b || temp_a < 0 || temp_a >= X86_LIVESET_BITS || temp_b < 0 ||
        temp_b >= X86_LIVESET_BITS) {
        return;
    }

    ConflictNode* node_a = conflict_graph_get_or_create_node(graph, temp_a);
    ConflictNode* node_b = conflict_graph_get_or_create_node(graph, temp_b);

    if (!node_a || !node_b) {
        return;
    }

    for (int i = 0; i < node_a->neighbor_count; i++) {
        if (node_a->neighbors[i] == node_b) {
            return;
        }
    }

    if (node_a->neighbor_count >= node_a->neighbor_capacity) {
        node_a->neighbor_capacity *= 2;
        node_a->neighbors = backend_reallocate(node_a->neighbors, node_a->neighbor_capacity * sizeof(ConflictNode*));
    }
    node_a->neighbors[node_a->neighbor_count++] = node_b;
    node_a->degree++;

    if (node_b->neighbor_count >= node_b->neighbor_capacity) {
        node_b->neighbor_capacity *= 2;
        node_b->neighbors = backend_reallocate(node_b->neighbors, node_b->neighbor_capacity * sizeof(ConflictNode*));
    }
    node_b->neighbors[node_b->neighbor_count++] = node_a;
    node_b->degree++;
}

int conflict_graph_are_conflicting(ConflictGraph* graph, int temp_a, int temp_b) {
    if (!graph) {
        return 0;
    }
    ConflictNode* node_a = NULL;
    for (int i = 0; i < graph->node_count; i++) {
        if (graph->nodes[i] && graph->nodes[i]->temp_idx == temp_a) {
            node_a = graph->nodes[i];
            break;
        }
    }

    if (!node_a) {
        return 0;
    }

    for (int i = 0; i < node_a->neighbor_count; i++) {
        if (node_a->neighbors[i] && node_a->neighbors[i]->temp_idx == temp_b) {
            return 1;
        }
    }
    return 0;
}

void conflict_graph_build(ConflictGraph* graph, LivenessAnalysis* liveness, KrtIRFunction* func) {
    if (!graph || !liveness || !func) {
        return;
    }

    KrtIRBasicBlock* block = func->entry_block;
    int inst_idx = 0;

    while (block) {
        KrtIRInst* inst = block->first_inst;
        while (inst) {

            LiveSet* live_after =
                liveness->inst_live && inst_idx < liveness->inst_count ? &liveness->inst_live[inst_idx] : NULL;

            if (inst->result.type == KRT_IR_VALUE_TEMP) {
                int def_temp = inst->result.data.index;

                conflict_graph_get_or_create_node(graph, def_temp);

                if (live_after) {
                    for (int i = 0; i < X86_LIVESET_BITS; i++) {
                        if (liveness_is_live(live_after, i) && i != def_temp) {
                            conflict_graph_add_edge(graph, def_temp, i);
                        }
                    }
                }
            }

            inst = inst->next;
            inst_idx++;
        }
        block = block->next;
    }
}

typedef struct {
    ConflictNode* node;
    double spill_cost;
} NodeWithSpillCost;

static int compare_by_spill_cost_asc(const void* a, const void* b) {
    NodeWithSpillCost* na = (NodeWithSpillCost*)a;
    NodeWithSpillCost* nb = (NodeWithSpillCost*)b;
    if (na->spill_cost < nb->spill_cost) {
        return -1;
    }
    if (na->spill_cost > nb->spill_cost) {
        return 1;
    }
    return 0;
}

static double calculate_spill_cost(ConflictNode* node, LivenessAnalysis* liveness) {

    double cost = 1.0;

    if (!node) {
        return cost;
    }

    cost += node->degree * 2.0;

    if (liveness && liveness->inst_count > 0) {
        int temp_idx = node->temp_idx;

        int use_count = 0;
        for (int i = 0; i < liveness->inst_count && i < X86_MAX_INSTRUCTIONS; i++) {
            if (liveness_is_live(&liveness->inst_live[i], temp_idx)) {
                use_count++;
            }
        }

        cost += use_count * 5.0;
    }

    if (node->degree >= X86_NUM_ALLOCABLE_REGS) {
        cost *= 3.0;
    }

    return cost;
}

RegAllocResult* regalloc_allocate_with_capacity(ConflictGraph* graph, int capacity, LivenessAnalysis* liveness) {
    if (!graph) {
        return NULL;
    }
    if (capacity < 0) {
        capacity = 0;
    }
    RegAllocResult* result = backend_allocate_zeroed(1, sizeof(RegAllocResult));
    result->temp_to_reg = (int*)backend_allocate(capacity * sizeof(int));
    result->temp_to_stack = (int*)backend_allocate(capacity * sizeof(int));
    result->capacity = capacity;

    for (int i = 0; i < capacity; i++) {
        result->temp_to_reg[i] = -1;
        result->temp_to_stack[i] = -1;
    }

    if (graph->node_count == 0) {
        return result;
    }

    NodeWithSpillCost* nodes = backend_allocate_zeroed(graph->node_count, sizeof(NodeWithSpillCost));
    for (int i = 0; i < graph->node_count; i++) {
        nodes[i].node = graph->nodes[i];
        nodes[i].spill_cost = calculate_spill_cost(graph->nodes[i], liveness);
    }

    qsort(nodes, graph->node_count, sizeof(NodeWithSpillCost), compare_by_spill_cost_asc);

    int used_colors[X86_NUM_ALLOCABLE_REGS] = {0};

    int* uncolored_indices = (int*)backend_allocate(graph->node_count * sizeof(int));
    int uncolored_count = 0;

    for (int pass = 0; pass < 2; pass++) {
        int start_idx = (pass == 0) ? graph->node_count - 1 : 0;
        int end_idx = (pass == 0) ? -1 : graph->node_count;
        int step = (pass == 0) ? -1 : 1;

        for (int i = start_idx; i != end_idx; i += step) {
            ConflictNode* node = nodes[i].node;
            if (node->color >= 0) {
                continue;
            }

            int temp_idx = node->temp_idx;
            memset(used_colors, 0, sizeof(used_colors));

            for (int j = 0; j < node->neighbor_count; j++) {
                ConflictNode* neighbor = node->neighbors[j];
                if (neighbor->color >= 0 && neighbor->color < X86_NUM_ALLOCABLE_REGS) {
                    used_colors[neighbor->color] = 1;
                }
            }

            int assigned = 0;

            for (int c = 0; c < g_caller_saved_count; c++) {
                if (!used_colors[c]) {
                    node->color = c;
                    if (temp_idx >= 0 && temp_idx < result->capacity) {
                        result->temp_to_reg[temp_idx] = c;
                    }
                    assigned = 1;

                    break;
                }
            }

            if (!assigned) {
                for (int c = 0; c < g_callee_saved_count; c++) {
                    int reg_idx = g_caller_saved_count + c;
                    if (!used_colors[reg_idx]) {
                        node->color = reg_idx;
                        if (temp_idx >= 0 && temp_idx < result->capacity) {
                            result->temp_to_reg[temp_idx] = reg_idx;
                        }
                        assigned = 1;

                        break;
                    }
                }
            }

            if (!assigned && pass == 0) {
                uncolored_indices[uncolored_count++] = i;
            }
        }
    }

    if (uncolored_count > 0) {
        NodeWithSpillCost* uncolored = backend_allocate_zeroed(uncolored_count, sizeof(NodeWithSpillCost));
        for (int i = 0; i < uncolored_count; i++) {
            uncolored[i] = nodes[uncolored_indices[i]];
        }
        qsort(uncolored, uncolored_count, sizeof(NodeWithSpillCost), compare_by_spill_cost_asc);

        for (int u = 0; u < uncolored_count; u++) {
            ConflictNode* node = uncolored[u].node;
            int temp_idx = node->temp_idx;

            memset(used_colors, 0, sizeof(used_colors));
            for (int j = 0; j < node->neighbor_count; j++) {
                ConflictNode* neighbor = node->neighbors[j];
                if (neighbor->color >= 0 && neighbor->color < X86_NUM_ALLOCABLE_REGS) {
                    used_colors[neighbor->color] = 1;
                }
            }

            int assigned = 0;
            for (int c = 0; c < g_caller_saved_count; c++) {
                if (!used_colors[c]) {
                    node->color = c;
                    if (temp_idx >= 0 && temp_idx < result->capacity) {
                        result->temp_to_reg[temp_idx] = c;
                    }
                    assigned = 1;
                    break;
                }
            }

            if (!assigned) {
                for (int c = 0; c < g_callee_saved_count; c++) {
                    int reg_idx = g_caller_saved_count + c;
                    if (!used_colors[reg_idx]) {
                        node->color = reg_idx;
                        if (temp_idx >= 0 && temp_idx < result->capacity) {
                            result->temp_to_reg[temp_idx] = reg_idx;
                        }
                        assigned = 1;
                        break;
                    }
                }
            }

            if (!assigned) {
                node->is_spilled = 1;
                result->num_spilled++;
            }
        }

        KRT_FREE(uncolored);
        KRT_FREE(uncolored_indices);
    } else {
        KRT_FREE(uncolored_indices);
    }

    int stack_offset = 0;
    for (int i = 0; i < graph->node_count; i++) {
        ConflictNode* node = graph->nodes[i];
        if (node->is_spilled) {
            stack_offset += 8;
            node->stack_offset = stack_offset;
            if (node->temp_idx >= 0 && node->temp_idx < result->capacity) {
                result->temp_to_stack[node->temp_idx] = stack_offset;
            }
        }
    }
    result->stack_space_needed = stack_offset;

    KRT_FREE(nodes);
    return result;
}

void regalloc_result_destroy(RegAllocResult* result) {
    if (!result) {
        return;
    }
    KRT_FREE(result->temp_to_reg);
    KRT_FREE(result->temp_to_stack);
    KRT_FREE(result);
}

const char* regalloc_get_reg_name(RegAllocResult* result, int temp_idx) {
    if (!result) {
        return NULL;
    }

    if (temp_idx < 0 || temp_idx >= result->capacity) {
        return NULL;
    }

    int reg_idx = result->temp_to_reg[temp_idx];
    if (reg_idx < 0 || reg_idx >= X86_NUM_ALLOCABLE_REGS) {
        return NULL;
    }

    return g_allocable_regs[reg_idx];
}

int regalloc_get_stack_offset(RegAllocResult* result, int temp_idx) {
    if (!result) {
        return -1;
    }

    if (temp_idx < 0 || temp_idx >= result->capacity) {
        return -1;
    }
    return result->temp_to_stack[temp_idx];
}

RegAllocResult* x86_allocate_registers(KrtIRFunction* func) {
    if (!func) {
        return NULL;
    }

    LivenessAnalysis* liveness = liveness_analysis_create(func);
    if (!liveness) {
        return NULL;
    }

    /* The liveness sets and the per-instruction live arrays have fixed upper
     * bounds; reject functions beyond them instead of silently dropping
     * interference edges (which produced wrong register assignments). */
    if (liveness->inst_count > X86_MAX_INSTRUCTIONS) {
        KrtError("X86 register allocator supports at most %d instructions (function has %d)", X86_MAX_INSTRUCTIONS,
                 liveness->inst_count);
        liveness_analysis_destroy(liveness);
        return NULL;
    }
    if (find_max_temp_index(func) > X86_LIVESET_BITS) {
        KrtError("X86 register allocator supports at most %d temporaries (function needs %d)", X86_LIVESET_BITS,
                 find_max_temp_index(func));
        liveness_analysis_destroy(liveness);
        return NULL;
    }

    if (!liveness_analysis_run(liveness, func)) {
        KrtError("X86 register allocator liveness analysis failed for function '%s'",
                 func->name ? func->name : "<anonymous>");
        liveness_analysis_destroy(liveness);
        return NULL;
    }

    ConflictGraph* graph = conflict_graph_create();
    conflict_graph_build(graph, liveness, func);

    int max_temp = find_max_temp_index(func);
    int capacity = max_temp > X86_TEMP_INITIAL_CAPACITY ? max_temp : X86_TEMP_INITIAL_CAPACITY;
    RegAllocResult* result = regalloc_allocate_with_capacity(graph, capacity, liveness);

    conflict_graph_destroy(graph);
    liveness_analysis_destroy(liveness);

    return result;
}

void x86_regalloc_destroy(RegAllocResult* result) {
    regalloc_result_destroy(result);
}
