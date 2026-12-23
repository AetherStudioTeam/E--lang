#include "IrSsa.h"
#include <limits.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#define KRT_SSA_HASH_BUCKETS 256
#define KRT_SSA_DOM_INITIAL -1

static unsigned int hash_string(const char* str) {
    unsigned int hash = 5381;
    int c;
    while ((c = *str++)) {
        hash = ((hash << 5) + hash) + c;
    }
    return hash;
}

KrtIRVarTable* KrtIrVarTableCreate(KrtIRMemoryArena* arena, int bucket_count) {
    if (!arena || bucket_count <= 0) {
        return NULL;
    }
    if ((size_t)bucket_count > ((size_t)-1) / sizeof(KrtIRVarVersion*)) {
        return NULL;
    }

    KrtIRVarTable* table = (KrtIRVarTable*)KrtIrArenaAlloc(arena, sizeof(KrtIRVarTable));
    if (!table) {
        return NULL;
    }

    table->buckets = (KrtIRVarVersion**)KrtIrArenaAlloc(arena, bucket_count * sizeof(KrtIRVarVersion*));
    if (!table->buckets) {
        return NULL;
    }

    memset(table->buckets, 0, bucket_count * sizeof(KrtIRVarVersion*));
    table->bucket_count = bucket_count;
    table->var_count = 0;

    return table;
}

void KrtIrVarTableDestroy(KrtIRVarTable* table) {
    (void)table;
}

static KrtIRVarVersion* var_table_find(KrtIRVarTable* table, const char* name) {
    if (!table || !name || !table->buckets || table->bucket_count <= 0) {
        return NULL;
    }

    unsigned int hash = hash_string(name);
    int index = hash % table->bucket_count;

    KrtIRVarVersion* var = table->buckets[index];
    while (var) {
        if (strcmp(var->name, name) == 0) {
            return var;
        }
        var = var->next;
    }

    return NULL;
}

static void var_table_add(KrtIRVarTable* table, KrtIRVarVersion* var) {
    if (!table || !var || !var->name || !table->buckets || table->bucket_count <= 0) {
        return;
    }

    unsigned int hash = hash_string(var->name);
    int index = hash % table->bucket_count;

    var->next = table->buckets[index];
    table->buckets[index] = var;
    table->var_count++;
}

KrtIRVarVersion* KrtIrVarGetVersion(KrtIRVarTable* table, const char* name) {
    return var_table_find(table, name);
}

KrtIRVarVersion* KrtIrVarNewVersion(KrtIRSSABuilder* ssa_builder, const char* name, KrtIRType* type,
                                    KrtIRBasicBlock* block, KrtIRInst* def) {
    if (!ssa_builder || !name) {
        return NULL;
    }

    KrtIRVarVersion* existing = var_table_find(ssa_builder->var_table, name);
    int new_version = existing ? (existing->version + 1) : 0;

    KrtIRVarVersion* var = (KrtIRVarVersion*)KrtIrArenaAlloc(ssa_builder->arena, sizeof(KrtIRVarVersion));
    if (!var) {
        return NULL;
    }

    memset(var, 0, sizeof(KrtIRVarVersion));
    var->name = KrtIrArenaStrdup(ssa_builder->arena, name);
    if (!var->name) {
        return NULL;
    }
    var->version = new_version;
    var->type = type;
    var->block = block;
    var->def = def;

    var_table_add(ssa_builder->var_table, var);

    return var;
}

KrtIRVarVersion* KrtIrVarFindVersion(KrtIRVarTable* table, const char* name, KrtIRBasicBlock* block) {
    (void)block;
    return var_table_find(table, name);
}

char* KrtIrVarVersionedName(KrtIRMemoryArena* arena, const char* name, int version) {
    if (!arena || !name) {
        return NULL;
    }

    char version_buffer[32];
    int version_length = snprintf(version_buffer, sizeof(version_buffer), "%d", version);
    if (version_length < 0 || (size_t)version_length >= sizeof(version_buffer)) {
        return NULL;
    }
    size_t name_length = strlen(name);
    if (name_length > ((size_t)-1) - (size_t)version_length - 2) {
        return NULL;
    }
    size_t total_length = name_length + 1 + (size_t)version_length + 1;
    char* buffer = (char*)KrtIrArenaAlloc(arena, total_length);
    if (!buffer) {
        return NULL;
    }
    int written = snprintf(buffer, total_length, "%s_%d", name, version);
    if (written < 0 || (size_t)written >= total_length) {
        return NULL;
    }
    return buffer;
}

KrtIRPhi* KrtIrPhiCreate(KrtIRMemoryArena* arena, const char* var_name, KrtIRType* type, int pred_count,
                         KrtIRBasicBlock* parent) {
    if (!arena || !var_name || pred_count < 0) {
        return NULL;
    }
    if ((size_t)pred_count > ((size_t)-1) / sizeof(KrtIRValue)) {
        return NULL;
    }

    KrtIRPhi* phi = (KrtIRPhi*)KrtIrArenaAlloc(arena, sizeof(KrtIRPhi));
    if (!phi) {
        return NULL;
    }

    memset(phi, 0, sizeof(KrtIRPhi));
    phi->var_name = KrtIrArenaStrdup(arena, var_name);
    if (!phi->var_name) {
        return NULL;
    }
    phi->type = type;
    phi->pred_count = pred_count;
    phi->parent_block = parent;

    if (pred_count > 0) {
        phi->blocks = (KrtIRBasicBlock**)KrtIrArenaAlloc(arena, (size_t)pred_count * sizeof(KrtIRBasicBlock*));
        phi->values = (KrtIRValue*)KrtIrArenaAlloc(arena, (size_t)pred_count * sizeof(KrtIRValue));
        if (!phi->blocks || !phi->values) {
            phi->blocks = NULL;
            phi->values = NULL;
            return NULL;
        }
        memset(phi->blocks, 0, (size_t)pred_count * sizeof(KrtIRBasicBlock*));
        memset(phi->values, 0, (size_t)pred_count * sizeof(KrtIRValue));
    } else {
        phi->blocks = NULL;
        phi->values = NULL;
    }

    return phi;
}

void KrtIrPhiAddOperand(KrtIRPhi* phi, KrtIRBasicBlock* block, KrtIRValue value, int index) {
    if (!phi || !phi->blocks || !phi->values || index < 0 || index >= phi->pred_count) {
        return;
    }

    phi->blocks[index] = block;
    phi->values[index] = value;
}

KrtIRPhi* KrtIrPhiFind(KrtIRBasicBlock* block, const char* var_name) {
    if (!block || !var_name) {
        return NULL;
    }

    KrtIRBlockPhiList* phi_list = block->phi_list;
    if (!phi_list) {
        return NULL;
    }

    KrtIRPhi* phi = phi_list->head;
    while (phi) {
        if (phi->var_name && strcmp(phi->var_name, var_name) == 0) {
            return phi;
        }
        phi = phi->next;
    }
    return NULL;
}

void KrtIrBlockAddPhi(KrtIRBasicBlock* block, KrtIRPhi* phi) {
    if (!block || !phi) {
        return;
    }

    KrtIRBlockPhiList* phi_list = block->phi_list;
    if (!phi_list) {
        phi_list = (KrtIRBlockPhiList*)KRT_CALLOC(1, sizeof(KrtIRBlockPhiList));
        if (!phi_list) {
            return;
        }
        block->phi_list = phi_list;
    }

    if (!phi_list->head) {
        phi_list->head = phi;
        phi_list->tail = phi;
    } else {
        phi_list->tail->next = phi;
        phi_list->tail = phi;
    }
}

KrtIRBlockPhiList* KrtIrBlockGetPhiList(KrtIRBasicBlock* block) {
    if (!block) {
        return NULL;
    }
    return block->phi_list;
}

KrtIRSSABuilder* KrtIrSsaBuilderCreate(KrtIRBuilder* builder) {
    if (!builder) {
        return NULL;
    }

    KrtIRSSABuilder* ssa = (KrtIRSSABuilder*)KRT_CALLOC(1, sizeof(KrtIRSSABuilder));
    if (!ssa) {
        return NULL;
    }

    ssa->builder = builder;
    ssa->arena = builder->arena;
    ssa->var_table = KrtIrVarTableCreate(ssa->arena, KRT_SSA_HASH_BUCKETS);
    if (!ssa->var_table) {
        KRT_FREE(ssa);
        return NULL;
    }

    return ssa;
}

void KrtIrSsaBuilderDestroy(KrtIRSSABuilder* ssa_builder) {
    if (!ssa_builder) {
        return;
    }

    if (ssa_builder->var_table) {
        KrtIrVarTableDestroy(ssa_builder->var_table);
    }

    KRT_FREE(ssa_builder);
}

typedef struct {
    char** names;
    int count;
    int capacity;
} VarNameList;

static void add_var_name(VarNameList* list, const char* name) {
    if (!list || !name) {
        return;
    }

    for (int i = 0; i < list->count; i++) {
        if (list->names[i] && strcmp(list->names[i], name) == 0) {
            return;
        }
    }

    if (list->count >= list->capacity) {
        if (list->capacity > INT_MAX / 2) {
            return;
        }
        int new_capacity = list->capacity > 0 ? list->capacity * 2 : 16;
        if ((size_t)new_capacity > ((size_t)-1) / sizeof(char*)) {
            return;
        }
        char** new_names = (char**)KRT_REALLOC(list->names, (size_t)new_capacity * sizeof(char*));
        if (!new_names) {
            return;
        }
        list->names = new_names;
        list->capacity = new_capacity;
    }

    char* copy = KRT_STRDUP(name);
    if (!copy) {
        return;
    }
    list->names[list->count++] = copy;
}

char** KrtIrSsaCollectVars(KrtIRMemoryArena* arena, KrtIRFunction* func, int* count) {
    (void)arena;
    if (!func || !count) {
        return NULL;
    }

    VarNameList list = {0};

    KrtIRBasicBlock* block = func->entry_block;
    while (block) {
        for (int i = 0; i < block->inst_count; i++) {
            KrtIRInst* inst = block->insts[i];
            if (!inst) {
                continue;
            }

            if ((inst->opcode == KRT_IR_STORE || inst->opcode == KRT_IR_COPY) && inst->operand_count > 0) {
                if (inst->opcode == KRT_IR_COPY && inst->result.type == KRT_IR_VALUE_VAR && inst->result.data.name) {
                    add_var_name(&list, inst->result.data.name);
                } else if (inst->opcode == KRT_IR_STORE) {
                    KrtIRValue* val = &inst->operands[0];
                    if (val->type == KRT_IR_VALUE_VAR && val->data.name) {
                        add_var_name(&list, val->data.name);
                    }
                }
            }

            if (inst->opcode == KRT_IR_LOAD && inst->operand_count > 0) {
                KrtIRValue* val = &inst->operands[0];
                if (val->type == KRT_IR_VALUE_VAR && val->data.name) {
                    add_var_name(&list, val->data.name);
                }
            }

            for (int j = 0; j < inst->operand_count; j++) {
                if (inst->operands[j].type == KRT_IR_VALUE_VAR && inst->operands[j].data.name) {
                    add_var_name(&list, inst->operands[j].data.name);
                }
            }
        }
        block = block->next;
    }

    *count = list.count;
    return list.names;
}

static int count_blocks(KrtIRFunction* func) {
    int count = 0;
    KrtIRBasicBlock* block = func->entry_block;
    while (block) {
        count++;
        block = block->next;
    }
    return count;
}

static int find_max_block_id(KrtIRFunction* func) {
    int max_id = -1;
    KrtIRBasicBlock* block = func ? func->entry_block : NULL;
    while (block) {
        if (block->id > max_id) {
            max_id = block->id;
        }
        block = block->next;
    }
    return max_id;
}

static int allocate_block_index_map(KrtIRMemoryArena* arena, KrtIRFunction* func, int** map_out) {
    if (!arena || !func || !map_out) {
        return 0;
    }
    *map_out = NULL;
    int max_id = find_max_block_id(func);
    if (max_id < 0 || max_id == INT_MAX) {
        return 0;
    }
    int capacity = max_id + 1;
    if ((size_t)capacity > ((size_t)-1) / sizeof(int)) {
        return 0;
    }
    int* map = (int*)KrtIrArenaAlloc(arena, (size_t)capacity * sizeof(int));
    if (!map) {
        return 0;
    }
    memset(map, -1, (size_t)capacity * sizeof(int));
    *map_out = map;
    return capacity;
}

static int lookup_block_index(const int* block_to_index, int map_capacity, const KrtIRBasicBlock* block) {
    if (!block_to_index || !block || block->id < 0 || block->id >= map_capacity) {
        return -1;
    }
    return block_to_index[block->id];
}

static int collect_blocks(KrtIRFunction* func, KrtIRBasicBlock** blocks, int block_capacity, int* block_to_index,
                          int map_capacity, int* count) {
    int idx = 0;
    KrtIRBasicBlock* block = func ? func->entry_block : NULL;
    while (block && idx < block_capacity) {
        blocks[idx] = block;
        if (block_to_index && block->id >= 0 && block->id < map_capacity) {
            block_to_index[block->id] = idx;
        }
        idx++;
        block = block->next;
    }
    if (count) {
        *count = idx;
    }
    return idx;
}

static int find_block_position(KrtIRBasicBlock** blocks, int block_count, const KrtIRBasicBlock* block) {
    if (!blocks || !block) {
        return -1;
    }
    for (int i = 0; i < block_count; i++) {
        if (blocks[i] == block) {
            return i;
        }
    }
    return -1;
}

typedef struct {
    int block;
    int next_succ;
} PostorderFrame;

int KrtIrComputePostorder(KrtIRFunction* func, int* order, int max_blocks) {
    if (!func || !order || max_blocks <= 0 || !func->entry_block) {
        return 0;
    }

    int block_count = count_blocks(func);
    if (block_count <= 0) {
        return 0;
    }

    KrtIRBasicBlock** blocks = (KrtIRBasicBlock**)KRT_CALLOC((size_t)block_count, sizeof(KrtIRBasicBlock*));
    int* visited = (int*)KRT_CALLOC((size_t)block_count, sizeof(int));
    PostorderFrame* stack = (PostorderFrame*)KRT_CALLOC((size_t)block_count, sizeof(PostorderFrame));
    int* result = (int*)KRT_CALLOC((size_t)block_count, sizeof(int));
    if (!blocks || !visited || !stack || !result) {
        KRT_FREE(blocks);
        KRT_FREE(visited);
        KRT_FREE(stack);
        KRT_FREE(result);
        return 0;
    }

    int filled = 0;
    KrtIRBasicBlock* block = func->entry_block;
    while (block && filled < block_count) {
        blocks[filled++] = block;
        block = block->next;
    }
    block_count = filled;

    int entry_idx = find_block_position(blocks, block_count, func->entry_block);
    if (entry_idx < 0) {
        KRT_FREE(blocks);
        KRT_FREE(visited);
        KRT_FREE(stack);
        KRT_FREE(result);
        return 0;
    }

    int stack_top = 0;
    int result_top = 0;
    visited[entry_idx] = 1;
    stack[stack_top].block = entry_idx;
    stack[stack_top].next_succ = 0;
    stack_top++;

    while (stack_top > 0) {
        PostorderFrame* frame = &stack[stack_top - 1];
        KrtIRBasicBlock* blk = blocks[frame->block];
        if (blk && frame->next_succ < blk->succ_count) {
            KrtIRBasicBlock* succ = blk->succs[frame->next_succ++];
            int succ_idx = find_block_position(blocks, block_count, succ);
            if (succ_idx >= 0 && !visited[succ_idx]) {
                visited[succ_idx] = 1;
                if (stack_top < block_count) {
                    stack[stack_top].block = succ_idx;
                    stack[stack_top].next_succ = 0;
                    stack_top++;
                }
            }
        } else {
            result[result_top++] = frame->block;
            stack_top--;
        }
    }

    int written = 0;
    for (int i = 0; i < result_top && i < max_blocks; i++) {
        order[i] = result[i];
        written++;
    }

    KRT_FREE(blocks);
    KRT_FREE(visited);
    KRT_FREE(stack);
    KRT_FREE(result);

    return written;
}

KrtIRDominanceInfo* KrtIrComputeDominance(KrtIRFunction* func, KrtIRMemoryArena* arena) {
    if (!func || !arena) {
        return NULL;
    }

    int max_blocks = count_blocks(func);
    if (max_blocks <= 0) {
        return NULL;
    }
    if ((size_t)max_blocks > ((size_t)-1) / sizeof(int) / (size_t)max_blocks) {
        return NULL;
    }

    KrtIRDominanceInfo* info = (KrtIRDominanceInfo*)KrtIrArenaAlloc(arena, sizeof(KrtIRDominanceInfo));
    if (!info) {
        return NULL;
    }
    memset(info, 0, sizeof(KrtIRDominanceInfo));

    info->block_count = max_blocks;
    info->dom = (int*)KrtIrArenaAlloc(arena, (size_t)max_blocks * (size_t)max_blocks * sizeof(int));
    info->idom = (int*)KrtIrArenaAlloc(arena, (size_t)max_blocks * sizeof(int));
    info->df = (int**)KrtIrArenaAlloc(arena, (size_t)max_blocks * sizeof(int*));
    info->df_count = (int*)KrtIrArenaAlloc(arena, (size_t)max_blocks * sizeof(int));
    info->postorder = (int*)KrtIrArenaAlloc(arena, (size_t)max_blocks * sizeof(int));
    int* block_map = NULL;
    int map_capacity = allocate_block_index_map(arena, func, &block_map);

    if (!info->dom || !info->idom || !info->df || !info->df_count || !info->postorder || !block_map ||
        map_capacity <= 0) {
        return NULL;
    }
    info->block_to_index = block_map;
    info->block_to_index_capacity = map_capacity;

    memset(info->idom, -1, (size_t)max_blocks * sizeof(int));
    memset(info->df_count, 0, (size_t)max_blocks * sizeof(int));

    KrtIRBasicBlock** blocks = (KrtIRBasicBlock**)KrtIrArenaAlloc(arena, (size_t)max_blocks * sizeof(KrtIRBasicBlock*));
    if (!blocks) {
        return NULL;
    }
    collect_blocks(func, blocks, max_blocks, info->block_to_index, info->block_to_index_capacity, &info->block_count);
    int n = info->block_count;
    if (n <= 0) {
        return info;
    }

    for (int i = 0; i < n; i++) {
        info->df[i] = (int*)KrtIrArenaAlloc(arena, (size_t)n * sizeof(int));
        if (!info->df[i]) {
            return NULL;
        }
        memset(info->df[i], -1, (size_t)n * sizeof(int));
    }

    info->postorder_count = KrtIrComputePostorder(func, info->postorder, n);

    bool* reachable = (bool*)KRT_CALLOC((size_t)n, sizeof(bool));
    int* candidate = (int*)KRT_CALLOC((size_t)n, sizeof(int));
    if (!reachable || !candidate) {
        KRT_FREE(reachable);
        KRT_FREE(candidate);
        return NULL;
    }
    for (int i = 0; i < info->postorder_count; i++) {
        int idx = info->postorder[i];
        if (idx >= 0 && idx < n) {
            reachable[idx] = true;
        }
    }

    int entry_idx = lookup_block_index(info->block_to_index, info->block_to_index_capacity, func->entry_block);
    if (entry_idx < 0 || entry_idx >= n) {
        entry_idx = find_block_position(blocks, n, func->entry_block);
    }

    for (int i = 0; i < n; i++) {
        int* row = &info->dom[i * n];
        if (i == entry_idx) {
            for (int j = 0; j < n; j++) {
                row[j] = (j == i) ? 1 : 0;
            }
        } else {
            for (int j = 0; j < n; j++) {
                row[j] = 1;
            }
        }
    }

    if (entry_idx >= 0) {
        bool changed = true;
        int iterations = 0;
        int max_iterations = n * 2 + 4;
        while (changed && iterations < max_iterations) {
            changed = false;
            iterations++;
            for (int i = info->postorder_count - 1; i >= 0; i--) {
                int b = info->postorder[i];
                if (b < 0 || b >= n || b == entry_idx) {
                    continue;
                }
                KrtIRBasicBlock* block = blocks[b];
                if (!block) {
                    continue;
                }
                for (int j = 0; j < n; j++) {
                    candidate[j] = 1;
                }
                int valid_preds = 0;
                for (int p = 0; p < block->pred_count; p++) {
                    int pred_idx =
                        lookup_block_index(info->block_to_index, info->block_to_index_capacity, block->preds[p]);
                    if (pred_idx < 0 || pred_idx >= n) {
                        continue;
                    }
                    valid_preds++;
                    int* pred_row = &info->dom[pred_idx * n];
                    for (int j = 0; j < n; j++) {
                        candidate[j] &= pred_row[j];
                    }
                }
                if (valid_preds == 0) {
                    for (int j = 0; j < n; j++) {
                        candidate[j] = 0;
                    }
                }
                candidate[b] = 1;
                int* row = &info->dom[b * n];
                bool row_changed = false;
                for (int j = 0; j < n; j++) {
                    if (row[j] != candidate[j]) {
                        row_changed = true;
                        break;
                    }
                }
                if (row_changed) {
                    memcpy(row, candidate, (size_t)n * sizeof(int));
                    changed = true;
                }
            }
        }
    }

    for (int i = 0; i < n; i++) {
        if (!reachable[i]) {
            int* row = &info->dom[i * n];
            for (int j = 0; j < n; j++) {
                row[j] = 0;
            }
            row[i] = 1;
        }
    }

    for (int i = 0; i < n; i++) {
        if (i == entry_idx || !reachable[i]) {
            info->idom[i] = -1;
            continue;
        }
        int idom = -1;
        int* row_i = &info->dom[i * n];
        for (int d = 0; d < n; d++) {
            if (d == i || !row_i[d]) {
                continue;
            }
            if (idom < 0) {
                idom = d;
                continue;
            }
            if (info->dom[d * n + idom]) {
                idom = d;
            }
        }
        info->idom[i] = idom;
    }

    for (int x = 0; x < n; x++) {
        if (!reachable[x]) {
            continue;
        }
        for (int y = 0; y < n; y++) {
            if (!reachable[y]) {
                continue;
            }
            KrtIRBasicBlock* y_block = blocks[y];
            if (!y_block || y_block->pred_count < 2) {
                continue;
            }
            for (int p = 0; p < y_block->pred_count; p++) {
                int pred_idx =
                    lookup_block_index(info->block_to_index, info->block_to_index_capacity, y_block->preds[p]);
                if (pred_idx < 0 || pred_idx >= n) {
                    continue;
                }
                if (info->dom[pred_idx * n + x] && x != y && !info->dom[y * n + x]) {
                    bool found = false;
                    for (int d = 0; d < info->df_count[x]; d++) {
                        if (info->df[x][d] == y) {
                            found = true;
                            break;
                        }
                    }
                    if (!found && info->df_count[x] < n) {
                        info->df[x][info->df_count[x]++] = y;
                    }
                }
            }
        }
    }

    KRT_FREE(reachable);
    KRT_FREE(candidate);
    return info;
}

void KrtIrDominanceDestroy(KrtIRDominanceInfo* info, KrtIRMemoryArena* arena) {
    (void)info;
    (void)arena;
}

bool KrtIrSsaDominates(KrtIRDominanceInfo* dom, int b1, int b2) {
    if (!dom || b1 < 0 || b2 < 0 || b1 >= dom->block_count || b2 >= dom->block_count) {
        return false;
    }
    return dom->dom[b2 * dom->block_count + b1] != 0;
}

void KrtIrSsaInsertPhisForVar(KrtIRSSABuilder* ssa_builder, KrtIRFunction* func, const char* var_name,
                              KrtIRDominanceInfo* dom_info) {
    if (!ssa_builder || !func || !var_name || !dom_info) {
        return;
    }

    int actual_count = count_blocks(func);
    if (actual_count <= 0 || dom_info->block_count != actual_count) {
        return;
    }

    KrtIRBasicBlock** blocks =
        (KrtIRBasicBlock**)KrtIrArenaAlloc(ssa_builder->arena, (size_t)actual_count * sizeof(KrtIRBasicBlock*));
    int* block_to_index = NULL;
    int map_capacity = allocate_block_index_map(ssa_builder->arena, func, &block_to_index);
    if (!blocks || !block_to_index || map_capacity <= 0) {
        return;
    }

    int collected = collect_blocks(func, blocks, actual_count, block_to_index, map_capacity, NULL);
    if (collected <= 0) {
        return;
    }
    int n = collected;

    if ((size_t)n > (((size_t)-1) / sizeof(int) - 1) / 2) {
        return;
    }
    bool* has_phi = (bool*)KRT_CALLOC((size_t)n, sizeof(bool));
    bool* in_worklist = (bool*)KRT_CALLOC((size_t)n, sizeof(bool));
    int* queue = (int*)KRT_MALLOC(((size_t)n * 2 + 1) * sizeof(int));
    if (!has_phi || !in_worklist || !queue) {
        KRT_FREE(has_phi);
        KRT_FREE(in_worklist);
        KRT_FREE(queue);
        return;
    }

    int head = 0;
    int tail = 0;
    for (int i = 0; i < n; i++) {
        KrtIRBasicBlock* block = blocks[i];
        if (!block) {
            continue;
        }
        bool defines_var = false;
        for (int j = 0; j < block->inst_count && !defines_var; j++) {
            KrtIRInst* inst = block->insts[j];
            if (!inst) {
                continue;
            }
            if (inst->opcode == KRT_IR_STORE && inst->operand_count > 0) {
                KrtIRValue* val = &inst->operands[0];
                if (val->type == KRT_IR_VALUE_VAR && val->data.name && strcmp(val->data.name, var_name) == 0) {
                    defines_var = true;
                }
            } else if (inst->opcode == KRT_IR_ALLOC && inst->operand_count > 0) {
                KrtIRValue* val = &inst->operands[0];
                if (val->type == KRT_IR_VALUE_VAR && val->data.name && strcmp(val->data.name, var_name) == 0) {
                    defines_var = true;
                }
            } else if (inst->opcode == KRT_IR_COPY && inst->result.type == KRT_IR_VALUE_VAR && inst->result.data.name &&
                       strcmp(inst->result.data.name, var_name) == 0) {
                defines_var = true;
            }
        }
        if (defines_var && !in_worklist[i]) {
            in_worklist[i] = true;
            queue[tail++] = i;
        }
    }

    while (head < tail) {
        int b = queue[head++];
        in_worklist[b] = false;
        if (b < 0 || b >= dom_info->block_count) {
            continue;
        }
        for (int d = 0; d < dom_info->df_count[b]; d++) {
            int df_block = dom_info->df[b][d];
            if (df_block < 0 || df_block >= n || has_phi[df_block]) {
                continue;
            }
            KrtIRBasicBlock* target_block = blocks[df_block];
            if (!target_block) {
                continue;
            }
            int pred_count = target_block->pred_count;
            KrtIRPhi* phi = KrtIrPhiCreate(ssa_builder->arena, var_name, NULL, pred_count, target_block);
            if (!phi) {
                continue;
            }
            has_phi[df_block] = true;
            KrtIrBlockAddPhi(target_block, phi);
            for (int p = 0; p < pred_count; p++) {
                KrtIRValue undef_val = {0};
                undef_val.type = KRT_IR_VALUE_VOID;
                KrtIrPhiAddOperand(phi, target_block->preds[p], undef_val, p);
            }
            if (!in_worklist[df_block]) {
                in_worklist[df_block] = true;
                queue[tail++] = df_block;
            }
        }
    }

    KRT_FREE(queue);
    KRT_FREE(has_phi);
    KRT_FREE(in_worklist);
}

void KrtIrSsaInsertPhis(KrtIRSSABuilder* ssa_builder, KrtIRFunction* func) {
    if (!ssa_builder || !func) {
        return;
    }

    KrtIRDominanceInfo* dom_info = KrtIrComputeDominance(func, ssa_builder->arena);
    if (!dom_info) {
        return;
    }

    int var_count = 0;
    char** vars = KrtIrSsaCollectVars(ssa_builder->arena, func, &var_count);

    for (int i = 0; i < var_count; i++) {
        KrtIrSsaInsertPhisForVar(ssa_builder, func, vars[i], dom_info);
        KRT_FREE(vars[i]);
    }

    KRT_FREE(vars);
}

typedef struct {
    const char* name;
    char* versioned_name;
} VarBinding;

typedef struct {
    VarBinding* items;
    int count;
    int capacity;
} VarBindingStack;

typedef struct {
    int block_idx;
    int next_child;
    int binding_mark;
} RenameFrame;

static void binding_stack_destroy(VarBindingStack* stack) {
    if (!stack) {
        return;
    }
    KRT_FREE(stack->items);
    stack->items = NULL;
    stack->count = 0;
    stack->capacity = 0;
}

static bool binding_stack_push(VarBindingStack* stack, const char* name, char* versioned_name) {
    if (!stack || !name || !versioned_name) {
        return false;
    }
    if (stack->count >= stack->capacity) {
        if (stack->capacity > INT_MAX / 2) {
            return false;
        }
        int new_capacity = stack->capacity > 0 ? stack->capacity * 2 : 16;
        if ((size_t)new_capacity > ((size_t)-1) / sizeof(VarBinding)) {
            return false;
        }
        VarBinding* items = (VarBinding*)KRT_REALLOC(stack->items, (size_t)new_capacity * sizeof(VarBinding));
        if (!items) {
            return false;
        }
        stack->items = items;
        stack->capacity = new_capacity;
    }
    stack->items[stack->count].name = name;
    stack->items[stack->count].versioned_name = versioned_name;
    stack->count++;
    return true;
}

static const char* binding_stack_lookup(const VarBindingStack* stack, const char* name) {
    if (!stack || !name) {
        return NULL;
    }
    for (int i = stack->count - 1; i >= 0; i--) {
        if (stack->items[i].name && strcmp(stack->items[i].name, name) == 0) {
            return stack->items[i].versioned_name;
        }
    }
    return NULL;
}

static KrtIRValue lookup_var(KrtIRSSABuilder* ssa_builder, const VarBindingStack* bindings, const char* name,
                             KrtTokenType value_type) {
    (void)ssa_builder;
    const char* versioned_name = binding_stack_lookup(bindings, name);
    KrtIRValue val = {0};
    if (versioned_name) {
        val.type = KRT_IR_VALUE_VAR;
        val.value_type = value_type;
        val.data.name = (char*)versioned_name;
        return val;
    }
    val.type = KRT_IR_VALUE_IMM;
    val.value_type = value_type;
    val.data.imm = 0;
    return val;
}

static char* create_var_version(KrtIRSSABuilder* ssa_builder, const char* base_name, KrtIRBasicBlock* block,
                                KrtIRInst* def, KrtIRType* type, VarBindingStack* bindings) {
    if (!ssa_builder || !base_name || !bindings) {
        return NULL;
    }
    KrtIRVarVersion* version = KrtIrVarNewVersion(ssa_builder, base_name, type, block, def);
    if (!version) {
        return NULL;
    }
    char* versioned_name = KrtIrVarVersionedName(ssa_builder->arena, base_name, version->version);
    if (!versioned_name) {
        return NULL;
    }
    if (!binding_stack_push(bindings, base_name, versioned_name)) {
        return NULL;
    }
    return versioned_name;
}

static void rename_phi_definitions(KrtIRSSABuilder* ssa_builder, KrtIRBasicBlock* block, VarBindingStack* bindings) {
    KrtIRBlockPhiList* phi_list = KrtIrBlockGetPhiList(block);
    KrtIRPhi* phi = phi_list ? phi_list->head : NULL;
    while (phi) {
        KrtIRVarVersion* version = KrtIrVarNewVersion(ssa_builder, phi->var_name, phi->type, block, NULL);
        if (version) {
            char* versioned_name = KrtIrVarVersionedName(ssa_builder->arena, phi->var_name, version->version);
            if (versioned_name) {
                KrtIRInst* phi_inst = (KrtIRInst*)KrtIrArenaAlloc(ssa_builder->arena, sizeof(KrtIRInst));
                if (phi_inst) {
                    memset(phi_inst, 0, sizeof(KrtIRInst));
                    phi_inst->opcode = KRT_IR_NOP;
                    phi_inst->result.type = KRT_IR_VALUE_VAR;
                    phi_inst->result.data.name = versioned_name;
                    phi->inst = phi_inst;
                }
                binding_stack_push(bindings, phi->var_name, versioned_name);
            }
        }
        phi = phi->next;
    }
}

static void resolve_instruction_uses(KrtIRSSABuilder* ssa_builder, KrtIRInst* inst, VarBindingStack* bindings) {
    for (int j = 0; j < inst->operand_count; j++) {
        if ((inst->opcode == KRT_IR_STORE || inst->opcode == KRT_IR_ALLOC) && j == 0) {
            continue;
        }
        if (inst->operands[j].type == KRT_IR_VALUE_VAR && inst->operands[j].data.name) {
            KrtTokenType value_type = inst->operands[j].value_type;
            inst->operands[j] = lookup_var(ssa_builder, bindings, inst->operands[j].data.name, value_type);
        }
    }
}

static void rename_instruction_definitions(KrtIRSSABuilder* ssa_builder, KrtIRInst* inst, KrtIRBasicBlock* block,
                                           VarBindingStack* bindings) {
    if (inst->opcode == KRT_IR_ALLOC && inst->operand_count > 0) {
        KrtIRValue* target = &inst->operands[0];
        if (target->type == KRT_IR_VALUE_VAR && target->data.name) {
            char* base_name = target->data.name;
            char* versioned_name = create_var_version(ssa_builder, base_name, block, inst, NULL, bindings);
            if (versioned_name) {
                target->data.name = versioned_name;
            }
        }
    } else if (inst->opcode == KRT_IR_STORE && inst->operand_count > 0) {
        KrtIRValue* target = &inst->operands[0];
        if (target->type == KRT_IR_VALUE_VAR && target->data.name) {
            char* base_name = target->data.name;
            char* versioned_name = create_var_version(ssa_builder, base_name, block, inst, NULL, bindings);
            if (versioned_name) {
                target->data.name = versioned_name;
            }
        }
    } else if (inst->opcode == KRT_IR_COPY && inst->result.type == KRT_IR_VALUE_VAR && inst->result.data.name) {
        char* base_name = inst->result.data.name;
        char* versioned_name = create_var_version(ssa_builder, base_name, block, inst, NULL, bindings);
        if (versioned_name) {
            inst->result.data.name = versioned_name;
        }
    }
}

static void rename_block_instructions(KrtIRSSABuilder* ssa_builder, KrtIRBasicBlock* block, VarBindingStack* bindings) {
    for (int i = 0; i < block->inst_count; i++) {
        KrtIRInst* inst = block->insts[i];
        if (!inst) {
            continue;
        }
        resolve_instruction_uses(ssa_builder, inst, bindings);
        rename_instruction_definitions(ssa_builder, inst, block, bindings);
    }
}

static void fill_successor_phi_operands(KrtIRBasicBlock* block, VarBindingStack* bindings) {
    for (int s = 0; s < block->succ_count; s++) {
        KrtIRBasicBlock* succ = block->succs[s];
        if (!succ) {
            continue;
        }
        KrtIRBlockPhiList* succ_phi_list = KrtIrBlockGetPhiList(succ);
        if (!succ_phi_list) {
            continue;
        }
        KrtIRPhi* succ_phi = succ_phi_list->head;
        while (succ_phi) {
            const char* versioned_name = binding_stack_lookup(bindings, succ_phi->var_name);
            if (versioned_name && succ_phi->values) {
                for (int p = 0; p < succ->pred_count && p < succ_phi->pred_count; p++) {
                    if (succ->preds[p] == block) {
                        KrtIRValue val = {0};
                        val.type = KRT_IR_VALUE_VAR;
                        val.data.name = (char*)versioned_name;
                        succ_phi->values[p] = val;
                    }
                }
            }
            succ_phi = succ_phi->next;
        }
    }
}

static void rename_block_iterative(KrtIRSSABuilder* ssa_builder, KrtIRBasicBlock* entry_block,
                                   KrtIRDominanceInfo* dom_info, KrtIRBasicBlock** blocks, int actual_count) {
    if (!ssa_builder || !entry_block || !dom_info || !blocks || actual_count <= 0) {
        return;
    }

    int entry_idx = find_block_position(blocks, actual_count, entry_block);
    if (entry_idx < 0) {
        return;
    }

    int* first_child = (int*)KRT_MALLOC((size_t)actual_count * sizeof(int));
    int* next_sibling = (int*)KRT_MALLOC((size_t)actual_count * sizeof(int));
    RenameFrame* stack = (RenameFrame*)KRT_MALLOC((size_t)actual_count * sizeof(RenameFrame));
    if (!first_child || !next_sibling || !stack) {
        KRT_FREE(first_child);
        KRT_FREE(next_sibling);
        KRT_FREE(stack);
        return;
    }
    for (int i = 0; i < actual_count; i++) {
        first_child[i] = -1;
        next_sibling[i] = -1;
    }
    for (int i = actual_count - 1; i >= 0; i--) {
        int parent = dom_info->idom[i];
        if (parent < 0 || parent >= actual_count || parent == i || i == entry_idx) {
            continue;
        }
        next_sibling[i] = first_child[parent];
        first_child[parent] = i;
    }

    VarBindingStack bindings = {0};
    int stack_top = 0;

    rename_phi_definitions(ssa_builder, entry_block, &bindings);
    rename_block_instructions(ssa_builder, entry_block, &bindings);
    fill_successor_phi_operands(entry_block, &bindings);
    stack[stack_top].block_idx = entry_idx;
    stack[stack_top].next_child = first_child[entry_idx];
    stack[stack_top].binding_mark = 0;
    stack_top++;

    while (stack_top > 0) {
        RenameFrame* frame = &stack[stack_top - 1];
        if (frame->next_child >= 0) {
            int child_idx = frame->next_child;
            frame->next_child = next_sibling[child_idx];
            KrtIRBasicBlock* child = blocks[child_idx];
            if (!child) {
                continue;
            }
            int mark = bindings.count;
            rename_phi_definitions(ssa_builder, child, &bindings);
            rename_block_instructions(ssa_builder, child, &bindings);
            fill_successor_phi_operands(child, &bindings);
            if (stack_top < actual_count) {
                stack[stack_top].block_idx = child_idx;
                stack[stack_top].next_child = first_child[child_idx];
                stack[stack_top].binding_mark = mark;
                stack_top++;
            }
        } else {
            bindings.count = frame->binding_mark;
            stack_top--;
        }
    }

    binding_stack_destroy(&bindings);
    KRT_FREE(first_child);
    KRT_FREE(next_sibling);
    KRT_FREE(stack);
}

void KrtIrSsaConstruct(KrtIRSSABuilder* ssa_builder, KrtIRFunction* func) {
    if (!ssa_builder || !func) {
        return;
    }

    KrtIrSsaInsertPhis(ssa_builder, func);

    KrtIRDominanceInfo* dom_info = KrtIrComputeDominance(func, ssa_builder->arena);
    if (!dom_info) {
        return;
    }

    int max_blocks = count_blocks(func);
    if (max_blocks <= 0) {
        return;
    }
    KrtIRBasicBlock** blocks =
        (KrtIRBasicBlock**)KrtIrArenaAlloc(ssa_builder->arena, (size_t)max_blocks * sizeof(KrtIRBasicBlock*));
    int* block_to_index = NULL;
    int map_capacity = allocate_block_index_map(ssa_builder->arena, func, &block_to_index);
    if (!blocks || !block_to_index || map_capacity <= 0) {
        return;
    }

    int actual_count = collect_blocks(func, blocks, max_blocks, block_to_index, map_capacity, NULL);
    rename_block_iterative(ssa_builder, func->entry_block, dom_info, blocks, actual_count);
}

static int ssa_version_suffix_base_length(const char* name) {
    if (!name) {
        return -1;
    }
    const char* underscore = strrchr(name, '_');
    if (!underscore || underscore == name) {
        return -1;
    }
    const char* p = underscore + 1;
    if (*p == '\0') {
        return -1;
    }
    while (*p) {
        if (*p < '0' || *p > '9') {
            return -1;
        }
        p++;
    }
    return (int)(underscore - name);
}

void KrtIrSsaReplaceVarUses(KrtIRFunction* func, KrtIRMemoryArena* arena) {
    if (!func || !arena) {
        return;
    }

    KrtIRBasicBlock* block = func->entry_block;
    while (block) {
        for (int i = 0; i < block->inst_count; i++) {
            KrtIRInst* inst = block->insts[i];
            if (!inst) {
                continue;
            }

            for (int j = 0; j < inst->operand_count; j++) {
                if (inst->operands[j].type == KRT_IR_VALUE_VAR && inst->operands[j].data.name) {
                    const char* name = inst->operands[j].data.name;
                    int base_len = ssa_version_suffix_base_length(name);
                    if (base_len > 0) {
                        char* base_name = (char*)KrtIrArenaAlloc(arena, (size_t)base_len + 1);
                        if (base_name) {
                            memcpy(base_name, name, (size_t)base_len);
                            base_name[base_len] = '\0';
                            inst->operands[j].data.name = base_name;
                        }
                    }
                }
            }

            if (inst->result.type == KRT_IR_VALUE_VAR && inst->result.data.name) {
                const char* name = inst->result.data.name;
                int base_len = ssa_version_suffix_base_length(name);
                if (base_len > 0) {
                    char* base_name = (char*)KrtIrArenaAlloc(arena, (size_t)base_len + 1);
                    if (base_name) {
                        memcpy(base_name, name, (size_t)base_len);
                        base_name[base_len] = '\0';
                        inst->result.data.name = base_name;
                    }
                }
            }
        }
        block = block->next;
    }
}

void KrtIrSsaRemoveStoreInsts(KrtIRFunction* func) {
    if (!func) {
        return;
    }

    KrtIRBasicBlock* block = func->entry_block;
    while (block) {
        int keep_count = 0;
        for (KrtIRInst* inst = block->first_inst; inst; inst = inst->next) {
            if (inst->opcode != KRT_IR_STORE) {
                keep_count++;
            }
        }
        if (keep_count > block->inst_capacity) {
            if ((size_t)keep_count > ((size_t)-1) / sizeof(KrtIRInst*)) {
                block = block->next;
                continue;
            }
            KrtIRInst** grown = (KrtIRInst**)KRT_REALLOC(block->insts, (size_t)keep_count * sizeof(KrtIRInst*));
            if (!grown) {
                block = block->next;
                continue;
            }
            block->insts = grown;
            block->inst_capacity = keep_count;
        }

        int write_idx = 0;
        KrtIRInst* prev = NULL;
        KrtIRInst* inst = block->first_inst;
        block->first_inst = NULL;
        block->last_inst = NULL;
        while (inst) {
            KrtIRInst* next = inst->next;
            if (inst->opcode == KRT_IR_STORE) {
                KRT_FREE(inst->operands);
                KRT_FREE(inst);
            } else {
                inst->next = NULL;
                if (prev) {
                    prev->next = inst;
                } else {
                    block->first_inst = inst;
                }
                prev = inst;
                block->last_inst = inst;
                block->insts[write_idx++] = inst;
            }
            inst = next;
        }
        for (int i = write_idx; i < block->inst_count; i++) {
            block->insts[i] = NULL;
        }
        block->inst_count = write_idx;
        block = block->next;
    }
}

void KrtIrSsaLowerPhis(KrtIRFunction* func, KrtIRMemoryArena* arena) {
    if (!func || !arena) {
        return;
    }

    if (func->name && strcmp(func->name, "main") == 0 && func->entry_block) {
        KrtIRBasicBlock* b = func->entry_block;
        int count = 0;
        KrtIRInst* inst = b->first_inst;
        while (inst) {
            fprintf(stderr, "[LowerPhis] Before: main block inst[%d] opcode=%d\n", count++, inst->opcode);
            inst = inst->next;
        }
    }

    KrtIRBasicBlock* block = func->entry_block;
    while (block) {
        KrtIRBlockPhiList* phi_list = KrtIrBlockGetPhiList(block);
        if (phi_list) {
            KrtIRPhi* phi = phi_list->head;
            while (phi) {
                if (!phi->inst || !phi->blocks || !phi->values) {
                    phi = phi->next;
                    continue;
                }

                for (int i = 0; i < phi->pred_count; i++) {
                    KrtIRBasicBlock* pred = phi->blocks[i];
                    if (!pred) {
                        continue;
                    }

                    KrtIRValue* val = &phi->values[i];
                    if (val->type == KRT_IR_VALUE_VOID) {
                        continue;
                    }

                    if (pred->inst_count >= pred->inst_capacity) {
                        if (pred->inst_capacity > INT_MAX / 2) {
                            return;
                        }
                        int new_capacity = pred->inst_capacity > 0 ? pred->inst_capacity * 2 : 8;
                        if ((size_t)new_capacity > ((size_t)-1) / sizeof(KrtIRInst*)) {
                            return;
                        }
                        KrtIRInst** new_insts =
                            (KrtIRInst**)KRT_REALLOC(pred->insts, (size_t)new_capacity * sizeof(KrtIRInst*));
                        if (!new_insts) {
                            return;
                        }
                        pred->insts = new_insts;
                        pred->inst_capacity = new_capacity;
                    }

                    KrtIRInst* move_inst = (KrtIRInst*)KrtIrArenaAlloc(arena, sizeof(KrtIRInst));
                    if (!move_inst) {
                        continue;
                    }

                    memset(move_inst, 0, sizeof(KrtIRInst));
                    move_inst->opcode = KRT_IR_COPY;
                    move_inst->operand_count = 1;
                    move_inst->operand_capacity = 4;
                    move_inst->operands = (KrtIRValue*)KrtIrArenaAlloc(arena, 4 * sizeof(KrtIRValue));
                    if (!move_inst->operands) {
                        continue;
                    }

                    move_inst->operands[0] = *val;
                    move_inst->result = phi->inst->result;

                    int insert_at = pred->inst_count;
                    KrtIRInst* terminator = NULL;
                    if (pred->inst_count > 0) {
                        KrtIRInst* last = pred->insts[pred->inst_count - 1];
                        if (last && (last->opcode == KRT_IR_JUMP || last->opcode == KRT_IR_BRANCH ||
                                     last->opcode == KRT_IR_RETURN)) {
                            insert_at = pred->inst_count - 1;
                            terminator = last;
                        }
                    }

                    for (int j = pred->inst_count; j > insert_at; j--) {
                        pred->insts[j] = pred->insts[j - 1];
                    }
                    pred->insts[insert_at] = move_inst;
                    pred->inst_count++;

                    if (terminator) {
                        KrtIRInst* prev = NULL;
                        KrtIRInst* current = pred->first_inst;
                        while (current && current != terminator) {
                            prev = current;
                            current = current->next;
                        }
                        move_inst->next = terminator;
                        if (prev) {
                            prev->next = move_inst;
                        } else {
                            pred->first_inst = move_inst;
                        }
                    } else {
                        move_inst->next = NULL;
                        if (pred->last_inst) {
                            pred->last_inst->next = move_inst;
                        } else {
                            pred->first_inst = move_inst;
                        }
                        pred->last_inst = move_inst;
                    }
                }
                phi->inst = NULL;
                phi = phi->next;
            }
            phi_list->head = NULL;
            phi_list->tail = NULL;
        }
        block = block->next;
    }
}

bool KrtIrSsaHasNoStore(KrtIRFunction* func) {
    if (!func) {
        return false;
    }

    KrtIRBasicBlock* block = func->entry_block;
    while (block) {
        for (int i = 0; i < block->inst_count; i++) {
            KrtIRInst* inst = block->insts[i];
            if (!inst) {
                continue;
            }

            if (inst->opcode == KRT_IR_STORE) {
                return false;
            }
        }
        block = block->next;
    }

    return true;
}

static void ssa_eliminate_dead_code(KrtIRFunction* func) {
    KrtIRBasicBlock* block = func->entry_block;
    while (block) {
        int old_count = block->inst_count;
        int new_count = 0;
        KrtIRInst* prev = NULL;
        block->first_inst = NULL;
        block->last_inst = NULL;
        for (int i = 0; i < old_count; i++) {
            KrtIRInst* inst = block->insts[i];
            block->insts[i] = NULL;
            if (!inst) {
                continue;
            }

            int is_used = 0;
            if (inst->result.type == KRT_IR_VALUE_TEMP) {
                int temp_idx = inst->result.data.index;

                KrtIRBasicBlock* check_block = func->entry_block;
                while (check_block && !is_used) {
                    for (int j = 0; j < check_block->inst_count && !is_used; j++) {
                        KrtIRInst* check_inst = check_block->insts[j];
                        if (!check_inst) {
                            continue;
                        }

                        for (int k = 0; k < check_inst->operand_count && !is_used; k++) {
                            if (check_inst->operands[k].type == KRT_IR_VALUE_TEMP &&
                                check_inst->operands[k].data.index == temp_idx) {
                                is_used = 1;
                            }
                        }
                    }
                    check_block = check_block->next;
                }
            } else {
                is_used = 1;
            }

            if (is_used || inst->opcode == KRT_IR_RETURN || inst->opcode == KRT_IR_CALL ||
                inst->opcode == KRT_IR_CALL_INDIRECT || inst->opcode == KRT_IR_SYSCALL ||
                inst->opcode == KRT_IR_BRANCH || inst->opcode == KRT_IR_JUMP || inst->opcode == KRT_IR_STORE ||
                inst->opcode == KRT_IR_STOREPTR || inst->opcode == KRT_IR_ALLOC || inst->opcode == KRT_IR_LOAD ||
                inst->opcode == KRT_IR_DIV || inst->opcode == KRT_IR_MOD || inst->opcode == KRT_IR_STACKALLOC) {
                inst->next = NULL;
                if (prev) {
                    prev->next = inst;
                } else {
                    block->first_inst = inst;
                }
                prev = inst;
                block->last_inst = inst;
                block->insts[new_count++] = inst;
            } else {
                KRT_FREE(inst->operands);
                KRT_FREE(inst);
            }
        }
        block->inst_count = new_count;
        block = block->next;
    }
}

static void ssa_copy_propagation(KrtIRFunction* func) {
    KrtIRBasicBlock* block = func->entry_block;
    while (block) {
        for (int i = 0; i < block->inst_count; i++) {
            KrtIRInst* inst = block->insts[i];
            if (!inst) {
                continue;
            }

            if (inst->opcode == KRT_IR_COPY && inst->operand_count == 1 &&
                inst->operands[0].type == KRT_IR_VALUE_TEMP && inst->result.type == KRT_IR_VALUE_TEMP) {

                int src_temp = inst->operands[0].data.index;
                int dst_temp = inst->result.data.index;

                for (int j = i + 1; j < block->inst_count; j++) {
                    KrtIRInst* later_inst = block->insts[j];
                    if (!later_inst) {
                        continue;
                    }

                    int redefined = 0;
                    if (later_inst->result.type == KRT_IR_VALUE_TEMP &&
                        (later_inst->result.data.index == src_temp || later_inst->result.data.index == dst_temp)) {
                        redefined = 1;
                    }

                    if (redefined) {
                        break;
                    }

                    for (int k = 0; k < later_inst->operand_count; k++) {
                        if (later_inst->operands[k].type == KRT_IR_VALUE_TEMP &&
                            later_inst->operands[k].data.index == src_temp) {
                            later_inst->operands[k].data.index = dst_temp;
                        }
                    }
                }
            }
        }
        block = block->next;
    }
}

static void ssa_constant_propagation(KrtIRFunction* func) {
    KrtIRBasicBlock* block = func->entry_block;
    while (block) {
        for (int i = 0; i < block->inst_count; i++) {
            KrtIRInst* inst = block->insts[i];
            if (!inst) {
                continue;
            }

            if (inst->opcode == KRT_IR_COPY && inst->operand_count == 1 && inst->operands[0].type == KRT_IR_VALUE_IMM &&
                inst->result.type == KRT_IR_VALUE_TEMP) {

                double const_val = inst->operands[0].data.imm;
                int dst_temp = inst->result.data.index;

                for (int j = i + 1; j < block->inst_count; j++) {
                    KrtIRInst* later_inst = block->insts[j];
                    if (!later_inst) {
                        continue;
                    }

                    if (later_inst->result.type == KRT_IR_VALUE_TEMP && later_inst->result.data.index == dst_temp) {
                        break;
                    }

                    for (int k = 0; k < later_inst->operand_count; k++) {
                        if (later_inst->operands[k].type == KRT_IR_VALUE_TEMP &&
                            later_inst->operands[k].data.index == dst_temp) {
                            later_inst->operands[k].type = KRT_IR_VALUE_IMM;
                            later_inst->operands[k].data.imm = const_val;
                        }
                    }
                }
            }
        }
        block = block->next;
    }
}

static void ssa_merge_blocks(KrtIRFunction* func) {
    if (!func || !func->entry_block) {
        return;
    }

    KrtIRBasicBlock* block = func->entry_block;
    while (block && block->next) {
        KrtIRInst* last_inst = block->last_inst;
        if (!last_inst || last_inst->opcode != KRT_IR_JUMP || block->inst_count <= 0 ||
            block->insts[block->inst_count - 1] != last_inst || block->succ_count != 1) {
            block = block->next;
            continue;
        }

        KrtIRBasicBlock* next_block = block->succs[0];
        if (!next_block || next_block != block->next || next_block->pred_count != 1 || !next_block->preds ||
            next_block->preds[0] != block || block->phi_list || next_block->phi_list) {
            block = block->next;
            continue;
        }

        int merged_inst_count = block->inst_count - 1 + next_block->inst_count;
        if (merged_inst_count < block->inst_count || merged_inst_count < next_block->inst_count ||
            (size_t)merged_inst_count > ((size_t)-1) / sizeof(KrtIRInst*)) {
            block = block->next;
            continue;
        }
        if (merged_inst_count > block->inst_capacity) {
            KrtIRInst** grown = (KrtIRInst**)KRT_REALLOC(block->insts, (size_t)merged_inst_count * sizeof(KrtIRInst*));
            if (!grown) {
                block = block->next;
                continue;
            }
            block->insts = grown;
            block->inst_capacity = merged_inst_count;
        }
        if (next_block->succ_count > block->succ_capacity) {
            if ((size_t)next_block->succ_count > ((size_t)-1) / sizeof(KrtIRBasicBlock*)) {
                block = block->next;
                continue;
            }
            KrtIRBasicBlock** grown =
                (KrtIRBasicBlock**)KRT_REALLOC(block->succs, (size_t)next_block->succ_count * sizeof(KrtIRBasicBlock*));
            if (!grown) {
                block = block->next;
                continue;
            }
            block->succs = grown;
            block->succ_capacity = next_block->succ_count;
        }

        KRT_FREE(last_inst->operands);
        KRT_FREE(last_inst);
        block->inst_count--;
        block->insts[block->inst_count] = NULL;

        KrtIRInst* tail = block->inst_count > 0 ? block->insts[block->inst_count - 1] : NULL;
        if (tail) {
            tail->next = next_block->first_inst;
        } else {
            block->first_inst = next_block->first_inst;
        }
        block->last_inst = next_block->last_inst ? next_block->last_inst : tail;

        for (int i = 0; i < next_block->inst_count; i++) {
            block->insts[block->inst_count++] = next_block->insts[i];
        }

        int succ_count = next_block->succ_count;
        block->succ_count = succ_count;
        for (int i = 0; i < succ_count; i++) {
            KrtIRBasicBlock* succ = next_block->succs[i];
            if (succ == next_block) {
                succ = block;
            }
            block->succs[i] = succ;
            if (succ) {
                for (int j = 0; j < succ->pred_count; j++) {
                    if (succ->preds[j] == next_block) {
                        succ->preds[j] = block;
                    }
                }
            }
        }

        if (func->exit_block == next_block) {
            func->exit_block = block;
        }

        block->next = next_block->next;
        KRT_FREE(next_block->label);
        KRT_FREE(next_block->insts);
        KRT_FREE(next_block->preds);
        KRT_FREE(next_block->succs);
        KRT_FREE(next_block->phi_list);
        KRT_FREE(next_block);
        continue;
    }

    if (func->name && strcmp(func->name, "main") == 0 && func->entry_block) {
        KrtIRBasicBlock* b = func->entry_block;
        int count = 0;
        KrtIRInst* inst = b->first_inst;
        while (inst) {
            fprintf(stderr, "[LowerPhis] After: main block inst[%d] opcode=%d\n", count++, inst->opcode);
            inst = inst->next;
        }
    }
}

void KrtIrSsaOptimize(KrtIRFunction* func) {
    if (!func) {
        return;
    }

    ssa_constant_propagation(func);
    ssa_copy_propagation(func);
    ssa_eliminate_dead_code(func);

    ssa_constant_propagation(func);
    ssa_eliminate_dead_code(func);
}

void KrtIrSsaFullOptimize(KrtIRFunction* func) {
    if (!func) {
        return;
    }

    ssa_constant_propagation(func);
    ssa_copy_propagation(func);
    ssa_eliminate_dead_code(func);

    ssa_merge_blocks(func);

    ssa_constant_propagation(func);
    ssa_copy_propagation(func);
    ssa_eliminate_dead_code(func);
}
