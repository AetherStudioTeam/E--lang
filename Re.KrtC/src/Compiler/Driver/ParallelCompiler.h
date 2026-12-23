#ifndef KRT_PARALLEL_COMPILER_H
#define KRT_PARALLEL_COMPILER_H

#include "../../Core/Utils/KrtCommon.h"
#include "Project.h"
#include "../../Core/Platform/ThreadPool.h"
#include "../Frontend/Semantic/Generics.h"
#include "ConfigManager.h"
#include <pthread.h>

typedef struct CompileTask {
    char* input_file;
    char* output_file;
    char* obj_file;
    int target_type;
    int show_ir;
    int result;
    bool has_object_code;
    char* error_message;
    double duration;
    void* compiler_context;
} CompileTask;

typedef struct ParallelCompiler {
    ThreadPool* thread_pool;
    CompileTask** tasks;
    int task_count;
    int max_threads;
    int next_task;
    pthread_mutex_t result_mutex;
    pthread_mutex_t registry_mutex;
    int any_failed;
    KrtConfig* config;
    struct {
        int total_files;
        int succeeded;
        int failed;
        double total_time;
    } stats;
    GenericRegistry* shared_generic_registry;
} ParallelCompiler;

/** @brief Create a parallel compiler with max_threads workers (defaults to 4) borrowing config; NULL on failure. */
ParallelCompiler* ParallelCompilerCreate(int max_threads, KrtConfig* config);
/** @brief Destroy the compiler, its tasks, thread pool and shared generic registry. */
void ParallelCompilerDestroy(ParallelCompiler* compiler);
/** @brief Append a compile task; returns 0 on success and -1 on invalid arguments or allocation failure. */
int ParallelCompilerAddFile(ParallelCompiler* compiler, const char* input_file, const char* output_file,
                            const char* obj_file, int target_type, int show_ir);
/** @brief Compile all queued tasks; returns 0 when every task succeeded and -1 otherwise. */
int ParallelCompilerExecute(ParallelCompiler* compiler);

/** @brief Store task totals in the optional output pointers. */
void ParallelCompilerGetStats(ParallelCompiler* compiler, int* total, int* succeeded, int* failed);

/** @brief Link all produced objects into final_output; returns 0 on success and -1 on failure. */
int ParallelCompilerLinkResults(ParallelCompiler* compiler, const char* final_output);

/** @brief Scan task sources and register generic type declarations; returns 0 on success and -1 on failure. */
int ParallelCompilerCollectGenericTypes(ParallelCompiler* compiler);

/** @brief Resolve a runtime object name to a path in result; result is empty when not found. */
void FindRuntimeObj(const char* obj_name, char* result, size_t size);

#endif
