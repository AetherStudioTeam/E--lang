#ifndef KRT_IR_PARAM_TABLE_H
#define KRT_IR_PARAM_TABLE_H

#include "IrMemory.h"
#include "../../Frontend/Parser/Ast.h"

typedef struct KrtIRParamNode {
    char* name;
    KrtTokenType type;
    int index;
    struct KrtIRParamNode* next;
} KrtIRParamNode;

typedef struct KrtIRParamTable {
    KrtIRParamNode** buckets;
    int bucket_count;
    int param_count;
    KrtIRMemoryArena* arena;
} KrtIRParamTable;

/**
 * @brief Create an arena-owned parameter table with a power-of-two bucket count >= initial_bucket_count.
 * @param arena Arena that owns the table, its buckets, and its nodes.
 * @param initial_bucket_count Positive requested bucket count; rounded up to a power of two.
 * @return The table, or NULL on invalid arguments or allocation failure.
 */
KrtIRParamTable* KrtIrParamTableCreate(KrtIRMemoryArena* arena, int initial_bucket_count);

/**
 * @brief Reset a table's pointers and counts; the table and its nodes remain arena-owned.
 * @param table Table to reset; NULL is ignored.
 * @note The table's arena releases the backing memory. The table can no longer be queried or added to.
 */
void KrtIrParamTableDestroy(KrtIRParamTable* table);

/**
 * @brief Add a parameter entry to the table.
 * @param table Table to modify.
 * @param name Parameter name; copied into the table's arena.
 * @param type Parameter token type.
 * @param index Parameter position.
 * @return false for invalid arguments, an existing name, or allocation failure.
 */
bool KrtIrParamTableAdd(KrtIRParamTable* table, const char* name, KrtTokenType type, int index);

/**
 * @brief Find a parameter node by name.
 * @param table Table to search.
 * @param name Parameter name to look up.
 * @return The arena-owned node (borrowed; do not free), or NULL when absent.
 */
KrtIRParamNode* KrtIrParamTableFind(KrtIRParamTable* table, const char* name);

/** @brief Return the number of parameters in table, or 0 when table is NULL. */
int KrtIrParamTableCount(KrtIRParamTable* table);

/**
 * @brief Invoke callback for each parameter node in bucket order.
 * @param table Table to iterate; NULL is ignored.
 * @param callback Non-NULL visitor receiving each borrowed node.
 * @param userdata Opaque pointer passed through to callback.
 */
void KrtIrParamTableForeach(KrtIRParamTable* table, void (*callback)(KrtIRParamNode* node, void* userdata),
                            void* userdata);

/**
 * @brief Return a heap-allocated copy of the named parameter node.
 * @param func Function to query; falls back to func->params when no param_table is attached.
 * @param name Parameter name to look up.
 * @return A caller-owned copy, or NULL when absent or on allocation failure.
 * @note Release the returned node with KRT_FREE; node->name is borrowed and must not be freed separately.
 */
KrtIRParamNode* KrtIrFunctionFindParam(KrtIRFunction* func, const char* name);

/**
 * @brief Return the index of the named parameter without taking ownership of any node.
 * @param func Function to query.
 * @param name Parameter name to look up.
 * @return The parameter index, or -1 when absent or invalid.
 */
int KrtIrFunctionGetParamIndex(KrtIRFunction* func, const char* name);

#endif
