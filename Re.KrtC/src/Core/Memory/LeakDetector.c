#include "LeakDetector.h"
#include "../Utils/KrtCommon.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#endif

MemoryLeakDetector g_memory_leak_detector = {0};

#ifdef _WIN32
static CRITICAL_SECTION g_leak_detector_mutex;
static INIT_ONCE g_leak_detector_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK initialize_leak_detector_mutex(PINIT_ONCE once, PVOID parameter, PVOID* context) {
    (void)once;
    (void)parameter;
    (void)context;
    InitializeCriticalSection(&g_leak_detector_mutex);
    return TRUE;
}

static void leak_detector_lock(void) {
    InitOnceExecuteOnce(&g_leak_detector_once, initialize_leak_detector_mutex, NULL, NULL);
    EnterCriticalSection(&g_leak_detector_mutex);
}

static void leak_detector_unlock(void) {
    LeaveCriticalSection(&g_leak_detector_mutex);
}
#else
static pthread_mutex_t g_leak_detector_mutex = PTHREAD_MUTEX_INITIALIZER;

static void leak_detector_lock(void) {
    pthread_mutex_lock(&g_leak_detector_mutex);
}

static void leak_detector_unlock(void) {
    pthread_mutex_unlock(&g_leak_detector_mutex);
}
#endif

void KrtMemoryLeakDetectorInit(void) {
    if (!KRT_LEAK_DETECTION_ENABLED) {
        return;
    }

    leak_detector_lock();
    if (g_memory_leak_detector.enabled || g_memory_leak_detector.allocations) {
        leak_detector_unlock();
        return;
    }

    MemoryAllocationInfo* allocations = KRT_MALLOC(sizeof(MemoryAllocationInfo) * 1024);
    if (!allocations) {
        g_memory_leak_detector.allocations = NULL;
        g_memory_leak_detector.capacity = 0;
        g_memory_leak_detector.enabled = 0;
        leak_detector_unlock();
        return;
    }

    g_memory_leak_detector.allocations = allocations;
    g_memory_leak_detector.capacity = 1024;
    g_memory_leak_detector.count = 0;
    g_memory_leak_detector.total_allocated = 0;
    g_memory_leak_detector.total_freed = 0;
    g_memory_leak_detector.peak_allocated = 0;
    g_memory_leak_detector.allocation_count = 0;
    g_memory_leak_detector.start_time = (uint64_t)time(NULL);
    g_memory_leak_detector.enabled = 1;
    leak_detector_unlock();
}

/* Caller holds leak_detector_lock. */
static bool leak_report_values_locked(size_t* count, size_t* total_leaked, size_t* total_allocated,
                                      size_t* total_freed) {
    if (g_memory_leak_detector.count == 0) {
        return false;
    }

    size_t leaked = 0;
    for (size_t i = 0; i < g_memory_leak_detector.count; i++) {
        leaked += g_memory_leak_detector.allocations[i].size;
    }

    *count = g_memory_leak_detector.count;
    *total_leaked = leaked;
    *total_allocated = g_memory_leak_detector.total_allocated;
    *total_freed = g_memory_leak_detector.total_freed;
    return true;
}

void KrtMemoryLeakDetectorCleanup(void) {
    if (!KRT_LEAK_DETECTION_ENABLED) {
        return;
    }

    size_t count = 0, total_leaked = 0, total_allocated = 0, total_freed = 0;
    leak_detector_lock();
    if (!g_memory_leak_detector.enabled) {
        leak_detector_unlock();
        return;
    }

    bool has_leaks = leak_report_values_locked(&count, &total_leaked, &total_allocated, &total_freed);

    if (g_memory_leak_detector.allocations) {
        KRT_FREE(g_memory_leak_detector.allocations);
        g_memory_leak_detector.allocations = NULL;
    }

    g_memory_leak_detector.capacity = 0;
    g_memory_leak_detector.count = 0;
    g_memory_leak_detector.total_allocated = 0;
    g_memory_leak_detector.total_freed = 0;
    g_memory_leak_detector.peak_allocated = 0;
    g_memory_leak_detector.allocation_count = 0;
    g_memory_leak_detector.enabled = 0;
    leak_detector_unlock();

    if (has_leaks) {
        KrtError("Memory leak report: blk=%zu, bytes=%zu, alloc=%zu, free=%zu", count, total_leaked, total_allocated,
                 total_freed);
    }
}

/* Caller holds leak_detector_lock. */
static bool expand_allocation_array(void) {
    if (g_memory_leak_detector.capacity == 0 || g_memory_leak_detector.capacity > SIZE_MAX / 2) {
        return false;
    }
    size_t new_capacity = g_memory_leak_detector.capacity * 2;
    if (new_capacity > SIZE_MAX / sizeof(MemoryAllocationInfo)) {
        return false;
    }
    MemoryAllocationInfo* new_allocations =
        KRT_REALLOC(g_memory_leak_detector.allocations, sizeof(MemoryAllocationInfo) * new_capacity);

    if (!new_allocations) {
        return false;
    }

    g_memory_leak_detector.allocations = new_allocations;
    g_memory_leak_detector.capacity = new_capacity;
    return true;
}

void KrtRecordAllocation(void* ptr, size_t size, const char* file, int line, const char* function, const char* type) {
    if (!KRT_LEAK_DETECTION_ENABLED || !ptr) {
        return;
    }

    leak_detector_lock();
    if (!g_memory_leak_detector.enabled) {
        leak_detector_unlock();
        return;
    }

    if (g_memory_leak_detector.count >= g_memory_leak_detector.capacity) {
        if (!expand_allocation_array()) {
            leak_detector_unlock();
            return;
        }
    }

    MemoryAllocationInfo* info = &g_memory_leak_detector.allocations[g_memory_leak_detector.count];
    info->ptr = ptr;
    info->size = size;
    info->file = file;
    info->line = line;
    info->function = function;
    info->timestamp = (uint64_t)time(NULL);
    info->type = type;

    g_memory_leak_detector.count++;
    g_memory_leak_detector.total_allocated += size;
    g_memory_leak_detector.allocation_count++;
    size_t current = g_memory_leak_detector.total_allocated - g_memory_leak_detector.total_freed;
    if (current > g_memory_leak_detector.peak_allocated) {
        g_memory_leak_detector.peak_allocated = current;
    }
    leak_detector_unlock();
}

void KrtRecordDeallocation(void* ptr, const char* file, int line, const char* function) {
    (void)file;
    (void)line;
    (void)function;
    if (!KRT_LEAK_DETECTION_ENABLED || !ptr) {
        return;
    }

    leak_detector_lock();
    if (!g_memory_leak_detector.enabled) {
        leak_detector_unlock();
        return;
    }

    for (size_t i = 0; i < g_memory_leak_detector.count; i++) {
        if (g_memory_leak_detector.allocations[i].ptr == ptr) {

            g_memory_leak_detector.total_freed += g_memory_leak_detector.allocations[i].size;

            if (i < g_memory_leak_detector.count - 1) {
                g_memory_leak_detector.allocations[i] =
                    g_memory_leak_detector.allocations[g_memory_leak_detector.count - 1];
            }

            g_memory_leak_detector.count--;
            leak_detector_unlock();
            return;
        }
    }
    leak_detector_unlock();
}

void KrtReportMemoryLeaks(void) {
    if (!KRT_LEAK_DETECTION_ENABLED) {
        return;
    }

    size_t count = 0, total_leaked = 0, total_allocated = 0, total_freed = 0;
    leak_detector_lock();
    bool has_leaks = g_memory_leak_detector.enabled &&
                     leak_report_values_locked(&count, &total_leaked, &total_allocated, &total_freed);
    leak_detector_unlock();

    if (has_leaks) {
        KrtError("Memory leak report: blk=%zu, bytes=%zu, alloc=%zu, free=%zu", count, total_leaked, total_allocated,
                 total_freed);
    }
}

void KrtGetMemoryStats(size_t* current_usage, size_t* peak_usage, size_t* total_allocations, size_t* total_leaks) {
    if (!KRT_LEAK_DETECTION_ENABLED) {
        if (current_usage) {
            *current_usage = 0;
        }
        if (peak_usage) {
            *peak_usage = 0;
        }
        if (total_allocations) {
            *total_allocations = 0;
        }
        if (total_leaks) {
            *total_leaks = 0;
        }
        return;
    }

    leak_detector_lock();
    if (!g_memory_leak_detector.enabled) {
        leak_detector_unlock();
        if (current_usage) {
            *current_usage = 0;
        }
        if (peak_usage) {
            *peak_usage = 0;
        }
        if (total_allocations) {
            *total_allocations = 0;
        }
        if (total_leaks) {
            *total_leaks = 0;
        }
        return;
    }

    if (current_usage) {
        *current_usage = g_memory_leak_detector.total_allocated - g_memory_leak_detector.total_freed;
    }
    if (peak_usage) {
        *peak_usage = g_memory_leak_detector.peak_allocated;
    }
    if (total_allocations) {
        *total_allocations = g_memory_leak_detector.allocation_count;
    }
    if (total_leaks) {
        *total_leaks = g_memory_leak_detector.count;
    }
    leak_detector_unlock();
}

void* KrtMallocLeakDetected(size_t size, const char* file, int line) {
    void* ptr = KRT_MALLOC(size);
    if (ptr) {
        KrtRecordAllocation(ptr, size, file, line, __func__, "malloc");
    }
    return ptr;
}

void* KrtCallocLeakDetected(size_t count, size_t size, const char* file, int line) {
    void* ptr = KRT_CALLOC(count, size);
    if (ptr) {
        KrtRecordAllocation(ptr, count * size, file, line, __func__, "calloc");
    }
    return ptr;
}

void* KrtReallocLeakDetected(void* ptr, size_t size, const char* file, int line) {
    if (size == 0) {
        if (ptr) {
            KrtRecordDeallocation(ptr, file, line, __func__);
            KRT_FREE(ptr);
        }
        return NULL;
    }

    void* new_ptr = KRT_REALLOC(ptr, size);
    if (new_ptr) {
        if (ptr) {
            KrtRecordDeallocation(ptr, file, line, __func__);
        }
        KrtRecordAllocation(new_ptr, size, file, line, __func__, "realloc");
        return new_ptr;
    }

    return NULL;
}

char* KrtStrdupLeakDetected(const char* str, const char* file, int line) {
    if (!str) {
        return NULL;
    }

    size_t len = strlen(str);
    char* new_str = KRT_MALLOC(len + 1);
    if (new_str) {
        KRT_STRCPY_S(new_str, len + 1, str);
        KrtRecordAllocation(new_str, len + 1, file, line, __func__, "strdup");
    }
    return new_str;
}

void KrtFreeLeakDetected(void* ptr, const char* file, int line) {
    if (ptr) {
        KrtRecordDeallocation(ptr, file, line, __func__);
    }
    KRT_FREE(ptr);
}
