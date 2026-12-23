#ifndef KRT_ARENA_H
#define KRT_ARENA_H

#include "../Utils/KrtCommon.h"
#include "Size.h"
#include <stddef.h>
#include <stdint.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#endif

#define KRT_ARENA_DEFAULT_BLOCK_SIZE (64 * 1024)
#define KRT_ARENA_ALIGNMENT _Alignof(KrtMaxAlign)

typedef struct KrtArenaBlock {
    struct KrtArenaBlock* next;
    size_t size;
    size_t used;
    _Alignas(KrtMaxAlign) uint8_t data[];
} KrtArenaBlock;

typedef struct {
    KrtArenaBlock* blocks;
    KrtArenaBlock* current;
    size_t block_size;
    size_t total_allocated;
    size_t total_used;
    size_t allocation_count;
#ifdef _WIN32
    CRITICAL_SECTION mutex;
#else
    pthread_mutex_t mutex;
#endif
    int has_mutex;
} KrtArena;

/** Create a thread-confined arena without locking; return NULL if allocation fails. */
KrtArena* KrtArenaCreateLocal(size_t block_size);
/** Create an arena whose allocations are serialized by an internal mutex; return NULL if allocation fails. */
KrtArena* KrtArenaCreateShared(size_t block_size);
void KrtArenaDestroy(KrtArena* arena);

void* KrtArenaAlloc(KrtArena* arena, size_t size);
/**
 * Grow an arena allocation in place when it is the most recent allocation.
 * `old_size` must be the exact size originally passed for `ptr`; a mismatched
 * value makes the fast path miss and the slow path copies too much.
 */
void* KrtArenaRealloc(KrtArena* arena, void* ptr, size_t old_size, size_t new_size);

#ifdef _WIN32
#define KRT_ARENA_LOCK(arena)                                                                                          \
    do {                                                                                                               \
        if ((arena)->has_mutex)                                                                                        \
            EnterCriticalSection(&(arena)->mutex);                                                                     \
    } while (0)
#define KRT_ARENA_UNLOCK(arena)                                                                                        \
    do {                                                                                                               \
        if ((arena)->has_mutex)                                                                                        \
            LeaveCriticalSection(&(arena)->mutex);                                                                     \
    } while (0)
#else
#define KRT_ARENA_LOCK(arena)                                                                                          \
    do {                                                                                                               \
        if ((arena)->has_mutex)                                                                                        \
            pthread_mutex_lock(&(arena)->mutex);                                                                       \
    } while (0)
#define KRT_ARENA_UNLOCK(arena)                                                                                        \
    do {                                                                                                               \
        if ((arena)->has_mutex)                                                                                        \
            pthread_mutex_unlock(&(arena)->mutex);                                                                     \
    } while (0)
#endif

#endif
