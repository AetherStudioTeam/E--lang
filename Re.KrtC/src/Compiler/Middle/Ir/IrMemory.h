#ifndef KRT_IR_MEMORY_H
#define KRT_IR_MEMORY_H

#include "../../../Core/Utils/KrtCommon.h"
#include "../../../Core/Memory/Size.h"
#include <time.h>

#define KRT_DEFAULT_POOL_SIZE (4 * 1024)

typedef struct KrtIRMemoryPool {
    char* buffer;
    size_t size;
    size_t used;
    struct KrtIRMemoryPool* next;
} KrtIRMemoryPool;

typedef struct KrtIRMemoryArena {
    KrtIRMemoryPool* pools;
    KrtIRMemoryPool* current_pool;
    size_t pool_size;
    size_t total_allocated;
    size_t pool_count;
} KrtIRMemoryArena;

/** @brief Create an arena with pool_size-byte pools (0 selects KRT_DEFAULT_POOL_SIZE). @return The arena, or NULL on allocation failure. */
KrtIRMemoryArena* KrtIrArenaCreate(size_t pool_size);
/** @brief Release an arena and all pools it owns; every arena-allocated pointer becomes invalid. */
void KrtIrArenaDestroy(KrtIRMemoryArena* arena);
/** @brief Allocate size bytes aligned to KrtMaxAlign. @return An uninitialized block, or NULL for zero size, overflow, or allocation failure. */
void* KrtIrArenaAlloc(KrtIRMemoryArena* arena, size_t size);
/** @brief Copy str into arena-owned memory. @return The copy, or NULL on invalid arguments or allocation failure. */
char* KrtIrArenaStrdup(KrtIRMemoryArena* arena, const char* str);
/** @brief Reset all pool offsets so arena memory can be reused; existing pointers become invalid. */
void KrtIrArenaReset(KrtIRMemoryArena* arena);
/** @brief Write total allocated bytes and pool count into non-NULL outputs. */
void KrtIrArenaGetStats(KrtIRMemoryArena* arena, size_t* total_allocated, size_t* pool_count);

typedef struct KrtIRInst KrtIRInst;
typedef struct KrtIRBasicBlock KrtIRBasicBlock;
typedef struct KrtIRFunction KrtIRFunction;
typedef struct KrtIRType KrtIRType;
typedef struct KrtIRVarVersion KrtIRVarVersion;
typedef struct KrtIRPhi KrtIRPhi;

typedef enum {
    KRT_POOL_INST,
    KRT_POOL_BLOCK,
    KRT_POOL_VALUE,
    KRT_POOL_VAR_VERSION,
    KRT_POOL_PHI,
    KRT_POOL_COUNT
} KrtPoolObjectType;

typedef struct KrtIRObjectPool KrtIRObjectPool;

typedef struct KrtPoolNode {
    struct KrtPoolNode* next;
    /* Pool that owns this node; used to reject cross-pool frees. */
    KrtIRObjectPool* owner;
    /* Nonzero while the node's data is handed to a caller. */
    int in_use;
    _Alignas(KrtMaxAlign) char data[];
} KrtPoolNode;

struct KrtIRObjectPool {
    const char* name;
    size_t object_size;
    size_t block_size;

    KrtPoolNode* free_list;
    KrtPoolNode* blocks;

    int alloc_count;
    int free_count;
    int hit_count;
    int miss_count;
};

typedef struct {
    KrtIRObjectPool pools[KRT_POOL_COUNT];
    KrtIRMemoryArena* arena;
} KrtIRPoolManager;

/** @brief Initialize manager pools backed by arena (not owned by the manager). */
void KrtIrPoolManagerInit(KrtIRPoolManager* manager, KrtIRMemoryArena* arena);
/** @brief Drop pool free-list references; arena memory is released by the arena owner. */
void KrtIrPoolManagerDestroy(KrtIRPoolManager* manager);
/** @brief Allocate a zeroed object of type from the pool. @return The object, or NULL on invalid arguments or allocation failure. */
void* KrtIrPoolAlloc(KrtIRPoolManager* manager, KrtPoolObjectType type);
/** @brief Allocate a zeroed KrtIRInst from the instruction pool. @return The object, or NULL on allocation failure. */
KrtIRInst* KrtIrPoolAllocInst(KrtIRPoolManager* manager);
/** @brief Allocate a zeroed KrtIRBasicBlock from the block pool. @return The object, or NULL on allocation failure. */
KrtIRBasicBlock* KrtIrPoolAllocBlock(KrtIRPoolManager* manager);
/** @brief Allocate a zeroed KrtIRVarVersion from the version pool. @return The object, or NULL on allocation failure. */
KrtIRVarVersion* KrtIrPoolAllocVarVersion(KrtIRPoolManager* manager);
/** @brief Allocate a zeroed KrtIRPhi from the PHI pool. @return The object, or NULL on allocation failure. */
KrtIRPhi* KrtIrPoolAllocPhi(KrtIRPoolManager* manager);
/** @brief Return obj to the free list of pool type. @note obj must belong to type; cross-pool or duplicate frees are reported and ignored. */
void KrtIrPoolFree(KrtIRPoolManager* manager, KrtPoolObjectType type, void* obj);
/** @brief Return inst to the instruction pool; invalid or duplicate frees are ignored. */
void KrtIrPoolFreeInst(KrtIRPoolManager* manager, KrtIRInst* inst);
/** @brief Return block to the block pool; invalid or duplicate frees are ignored. */
void KrtIrPoolFreeBlock(KrtIRPoolManager* manager, KrtIRBasicBlock* block);
/** @brief Return var to the version pool; invalid or duplicate frees are ignored. */
void KrtIrPoolFreeVarVersion(KrtIRPoolManager* manager, KrtIRVarVersion* var);
/** @brief Return phi to the PHI pool; invalid or duplicate frees are ignored. */
void KrtIrPoolFreePhi(KrtIRPoolManager* manager, KrtIRPhi* phi);
/** @brief Discard the free list for type without releasing arena memory. */
void KrtIrPoolClear(KrtIRPoolManager* manager, KrtPoolObjectType type);
/** @brief Discard all pool free lists without releasing arena memory. */
void KrtIrPoolClearAll(KrtIRPoolManager* manager);
/** @brief Return the percentage of allocated objects currently on the free list, or 0 when unavailable. */
int KrtIrPoolFragmentationRate(KrtIRPoolManager* manager, KrtPoolObjectType type);
/** @brief Print pool allocation, hit-rate, and fragmentation statistics to stdout. */
void KrtIrPoolPrintStats(KrtIRPoolManager* manager);
/** @brief Return the percentage of allocations served from the free list, or 0 when unavailable. */
int KrtIrPoolGetHitRate(KrtIRPoolManager* manager, KrtPoolObjectType type);

typedef enum { KRT_LAZY_OP_ALLOC, KRT_LAZY_OP_COPY, KRT_LAZY_OP_INIT, KRT_LAZY_OP_COUNT } KrtLazyOpType;

typedef struct KrtLazyOp {
    KrtLazyOpType type;
    void* target;
    void* source;
    size_t size;
    int processed;
    struct KrtLazyOp* next;
} KrtLazyOp;

typedef struct {
    KrtLazyOp* pending;
    KrtLazyOp* free_list;
    int pending_count;
    int processed_count;

    int batch_size;
    int enable_coalesce;
} KrtLazyAllocManager;

/** @brief Initialize manager with default batch size 32 and coalescing enabled. */
void KrtIrLazyInit(KrtLazyAllocManager* manager);
/** @brief Flush pending operations and release all manager-owned nodes. */
void KrtIrLazyDestroy(KrtLazyAllocManager* manager);
/** @brief Queue zero-initialized allocation of size bytes into *target. @return Whether the operation was queued. */
bool KrtIrLazyRecordAlloc(KrtLazyAllocManager* manager, void** target, size_t size);
/** @brief Queue allocation (when needed) and copy of size bytes from source into *target. @return Whether the operation was queued. */
bool KrtIrLazyRecordCopy(KrtLazyAllocManager* manager, void** target, void* source, size_t size);
/** @brief Queue zero-initialization of size bytes at target. @return Whether the operation was queued. */
bool KrtIrLazyRecordInit(KrtLazyAllocManager* manager, void* target, size_t size);
/** @brief Execute all pending operations, keeping failed operations pending. @return Whether every pending operation succeeded. */
bool KrtIrLazyFlush(KrtLazyAllocManager* manager);
/** @brief Execute up to max_ops pending operations, keeping failed operations pending. @return Whether every attempted operation succeeded. */
bool KrtIrLazyFlushBatch(KrtLazyAllocManager* manager, int max_ops);
/** @brief Return whether any unprocessed operation is pending. */
bool KrtIrLazyHasPending(KrtLazyAllocManager* manager);
/** @brief Return the number of pending operations, or 0 when manager is NULL. */
int KrtIrLazyPendingCount(KrtLazyAllocManager* manager);
/** @brief Print lazy allocation statistics to stdout. */
void KrtIrLazyPrintStats(KrtLazyAllocManager* manager);

typedef enum {
    KRT_PROFILE_LEXER,
    KRT_PROFILE_PARSER,
    KRT_PROFILE_SEMANTIC,
    KRT_PROFILE_IR_GEN,
    KRT_PROFILE_IR_OPT,
    KRT_PROFILE_CODEGEN,
    KRT_PROFILE_LINKING,
    KRT_PROFILE_TOTAL,
    KRT_PROFILE_PHASE_COUNT
} KrtProfilePhase;

typedef struct {
    double times[KRT_PROFILE_PHASE_COUNT];
    int counts[KRT_PROFILE_PHASE_COUNT];
    clock_t start_times[KRT_PROFILE_PHASE_COUNT];
    int active[KRT_PROFILE_PHASE_COUNT];
} KrtIRProfiler;

typedef struct {
    size_t total_allocated;
    size_t total_freed;
    size_t current_used;
    size_t peak_used;
    size_t allocation_count;
    size_t free_count;
} KrtIRMemoryStats;

typedef struct {
    int inst_count;
    int block_count;
    int function_count;
    int var_count;

    int opt_passes;
    int opt_applied;

    int arena_allocs;
    int malloc_allocs;
    size_t arena_bytes;
} KrtIRPerformanceCounters;

extern KrtIRProfiler g_ir_profiler;
extern KrtIRMemoryStats g_ir_memory_stats;
extern KrtIRPerformanceCounters g_ir_counters;

/** @brief Reset the global IR profiler state. */
void KrtIrProfilerInit(void);
/** @brief Reset the global IR profiler state (alias of KrtIrProfilerInit). */
void KrtIrProfilerReset(void);
/** @brief Print recorded phase timings and call counts to stdout. */
void KrtIrProfilerPrint(void);
/** @brief Start timing phase; ignored when phase is invalid or already active. */
void KrtIrProfileBegin(KrtProfilePhase phase);
/** @brief Stop timing phase and accumulate elapsed milliseconds. */
void KrtIrProfileEnd(KrtProfilePhase phase);
/** @brief Record an allocation of size bytes in global IR memory statistics (saturating on overflow). */
void KrtIrMemoryTrackAlloc(size_t size);
/** @brief Record a free of size bytes, clamping current usage at zero. */
void KrtIrMemoryTrackFree(size_t size);
/** @brief Print global IR memory statistics to stdout. */
void KrtIrMemoryPrint(void);
/** @brief Reset global IR performance counters. */
void KrtIrCountersReset(void);
/** @brief Print global IR performance counters to stdout. */
void KrtIrCountersPrint(void);

#ifdef ENABLE_IR_PROFILING
#define KRT_IR_PROFILE_BEGIN(phase) KrtIrProfileBegin(phase)
#define KRT_IR_PROFILE_END(phase) KrtIrProfileEnd(phase)
#define KRT_IR_TRACK_ALLOC(size) KrtIrMemoryTrackAlloc(size)
#define KRT_IR_TRACK_FREE(size) KrtIrMemoryTrackFree(size)
#define KRT_IR_PROFILE_SCOPE_BEGIN(phase) KrtIrProfileBegin(phase)
#define KRT_IR_PROFILE_SCOPE_END(phase) KrtIrProfileEnd(phase)
#else
#define KRT_IR_PROFILE_BEGIN(phase) ((void)0)
#define KRT_IR_PROFILE_END(phase) ((void)0)
#define KRT_IR_TRACK_ALLOC(size) ((void)0)
#define KRT_IR_TRACK_FREE(size) ((void)0)
#define KRT_IR_PROFILE_SCOPE_BEGIN(phase) ((void)(phase))
#define KRT_IR_PROFILE_SCOPE_END(phase) ((void)(phase))
#endif

#define KRT_IR_PROFILE_SCOPE_CAT_(a, b) a##b
#define KRT_IR_PROFILE_SCOPE_CAT(a, b) KRT_IR_PROFILE_SCOPE_CAT_(a, b)
#define KRT_IR_PROFILE_SCOPE_PHASE KRT_IR_PROFILE_SCOPE_CAT(krt_ir_profile_phase_, __LINE__)
#define KRT_IR_PROFILE_SCOPE_DONE KRT_IR_PROFILE_SCOPE_CAT(krt_ir_profile_done_, __LINE__)

#define KRT_IR_PROFILE_SCOPE(phase)                                                                                    \
    for (KrtProfilePhase KRT_IR_PROFILE_SCOPE_PHASE = (phase); KRT_IR_PROFILE_SCOPE_PHASE != (KrtProfilePhase) - 1;    \
         KRT_IR_PROFILE_SCOPE_END(KRT_IR_PROFILE_SCOPE_PHASE), KRT_IR_PROFILE_SCOPE_PHASE = (KrtProfilePhase) - 1)     \
        for (int KRT_IR_PROFILE_SCOPE_DONE = (KRT_IR_PROFILE_SCOPE_BEGIN(KRT_IR_PROFILE_SCOPE_PHASE), 0);              \
             KRT_IR_PROFILE_SCOPE_DONE == 0; KRT_IR_PROFILE_SCOPE_DONE = 1)

#endif
