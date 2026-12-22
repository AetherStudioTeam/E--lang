#include "Core/Memory/Arena.h"
#include "Core/Memory/Size.h"
#include "Compiler/Middle/Ir/IrSsa.h"
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void check_alignment(void* ptr) {
    assert(ptr && (uintptr_t)ptr % _Alignof(KrtMaxAlign) == 0);
    assert((uintptr_t)ptr % _Alignof(KrtUInt128) == 0);
    *(long double*)ptr = 1.25L;
    assert(*(long double*)ptr == 1.25L);
    *(unsigned __int128*)ptr = (unsigned __int128)1 << 100;
    assert(*(unsigned __int128*)ptr == (unsigned __int128)1 << 100);
}

static void check_allocations(void) {
    for (size_t size = sizeof(KrtMaxAlign); size < 256; size++) {
        void* ptr = KRT_MALLOC(size);
        check_alignment(ptr);
        assert(KrtMemoryPtrIsValid(ptr));
        assert(!KrtMemoryPtrIsValid((char*)ptr + 1));
        void* grown = KRT_REALLOC(ptr, size + 33);
        check_alignment(grown);
        KRT_FREE(grown);
    }
    assert(!KRT_MALLOC(SIZE_MAX));
    assert(!KRT_CALLOC(SIZE_MAX / 2 + 1, 2));
    assert(g_krt_memory_error_flag != 0);
    char buffer[16];
    assert(KrtBufferCheck(buffer, 8, 8, sizeof(buffer)));
    assert(!KrtBufferCheck(buffer, SIZE_MAX - 3, 8, sizeof(buffer)));
    assert(!KrtBufferCheck(buffer, 8, 9, sizeof(buffer)));
    assert(!KrtPtrGetBlock((void*)(uintptr_t)1));
    assert(!KrtMemoryGetBlockCount());
    KrtMemorySafetyCleanup();
    void* ptr = KRT_MALLOC(32);
    check_alignment(ptr);
    KRT_FREE(ptr);
}

static void check_arena(void) {
    /* Parser and semantic analysis create a local arena per lifetime. */
    size_t baseline = KrtMemoryGetBlockCount();
    for (int pass = 0; pass < 4; pass++) {
        KrtArena* arena = KrtArenaCreateLocal(256);
        assert(arena && !arena->has_mutex);
        char* text = KrtArenaAlloc(arena, sizeof("alignment"));
        assert(text);
        memcpy(text, "alignment", sizeof("alignment"));
        char* grown = KrtArenaRealloc(arena, text, sizeof("alignment"), 40);
        assert(grown == text && !strcmp(grown, "alignment"));
        assert(KrtArenaRealloc(arena, grown, 40, 10) == grown);
        assert(!KrtArenaRealloc(arena, grown, 40, SIZE_MAX));
        assert(!strcmp(grown, "alignment"));
        for (int i = 0; i < 1000; i++) {
            assert(KrtArenaAlloc(arena, (size_t)i % 17 + 1));
            void* ptr = KrtArenaAlloc(arena, sizeof(KrtMaxAlign));
            check_alignment(ptr);
        }
        assert(arena->blocks && arena->blocks->next && arena->allocation_count == 2001);
        char* moved = KrtArenaRealloc(arena, grown, 40, 512);
        assert(moved && moved != grown && !strcmp(moved, "alignment"));
        size_t used = arena->total_used;
        assert(!KrtArenaAlloc(arena, SIZE_MAX));
        assert(!KrtSizeMultiply(SIZE_MAX / 2 + 1, 2, &used));
        assert(arena->total_used == used);
        KrtArenaDestroy(arena);
        assert(KrtMemoryGetBlockCount() == baseline);
    }
}

static void check_ir_pool(void) {
    KrtIRMemoryArena* arena = KrtIrArenaCreate(256);
    assert(arena);
    void* first = NULL;
    size_t count = 0;
    for (int pass = 0; pass < 4; pass++) {
        for (int i = 0; i < 1000; i++) {
            assert(KrtIrArenaAlloc(arena, (size_t)i % 17 + 1));
            void* ptr = KrtIrArenaAlloc(arena, sizeof(KrtMaxAlign));
            check_alignment(ptr);
            if (!pass && !i) {
                first = ptr;
            }
            if (pass && !i) {
                assert(ptr == first);
            }
        }
        if (!pass) {
            count = arena->pool_count;
        }
        assert(arena->pool_count == count);
        assert(!KrtIrArenaAlloc(arena, SIZE_MAX));
        KrtIrArenaReset(arena);
        assert(arena->pool_count == count && !arena->total_allocated);
    }
    KrtIRPoolManager manager;
    KrtIrPoolManagerInit(&manager, arena);
    for (int type = 0; type < KRT_POOL_COUNT; type++) {
        void* objects[200];
        for (int i = 0; i < 200; i++) {
            objects[i] = KrtIrPoolAlloc(&manager, (KrtPoolObjectType)type);
            assert(objects[i] && (uintptr_t)objects[i] % _Alignof(KrtMaxAlign) == 0);
            memset(objects[i], 0x5a, manager.pools[type].object_size);
        }
        for (int i = 0; i < 200; i++) {
            KrtIrPoolFree(&manager, (KrtPoolObjectType)type, objects[i]);
        }
        for (int i = 199; i >= 0; i--) {
            unsigned char* obj = KrtIrPoolAlloc(&manager, (KrtPoolObjectType)type);
            assert(obj == objects[i]);
            for (size_t j = 0; j < manager.pools[type].object_size; j++) {
                assert(!obj[j]);
            }
        }
    }
    KrtIrPoolManagerDestroy(&manager);
    KrtIrArenaDestroy(arena);
}

static void* allocate_thread(void* argument) {
    KrtArena* arena = argument;
    for (int i = 0; i < 3000; i++) {
        void* ptr = KRT_MALLOC(31);
        check_alignment(ptr);
        assert(KrtPtrGetBlock(ptr));
        check_alignment(KrtArenaAlloc(arena, 31));
        KRT_FREE(ptr);
    }
    return NULL;
}

static void check_threads(void) {
    KrtArena* arena = KrtArenaCreateLocal(4096);
    assert(arena);
    /* Enable the shared-arena locking path before publishing the pointer. */
    assert(!pthread_mutex_init(&arena->mutex, NULL));
    arena->has_mutex = 1;
    pthread_t threads[8];
    for (size_t i = 0; i < 8; i++) {
        assert(!pthread_create(&threads[i], NULL, allocate_thread, arena));
    }
    for (size_t i = 0; i < 8; i++) {
        assert(!pthread_join(threads[i], NULL));
    }
    assert(arena->allocation_count == 24000);
    KrtArenaDestroy(arena);
}

int main(void) {
    check_allocations();
    check_arena();
    check_ir_pool();
    check_threads();
    assert(!KrtMemoryGetTotalUsage() && !KrtMemoryGetBlockCount());
    KrtMemorySafetyCleanup();
    puts("allocation, overflow, alignment, reuse and concurrency checks passed");
    return 0;
}
