#ifndef KRT_COMPILER_PIPELINE_H
#define KRT_COMPILER_PIPELINE_H

#include "../../Core/Utils/KrtCommon.h"
#include "../Driver/ConfigManager.h"
#include "../Platform/PlatformAbstraction.h"
#include "../Frontend/Lexer/Tokenizer.h"
#include "../Frontend/Parser/Parser.h"
#include "../Frontend/Semantic/SemanticAnalyzer.h"
#include "../Driver/Preprocessor.h"
#include "../Driver/Compiler.h"

typedef enum {
    KRT_STAGE_READ_SOURCE,
    KRT_STAGE_PREPROCESS,
    KRT_STAGE_LEX,
    KRT_STAGE_PARSE,
    KRT_STAGE_SEMANTIC,
    KRT_STAGE_TYPE_CHECK,
    KRT_STAGE_CODEGEN,
    KRT_STAGE_COMPLETE
} KrtCompileStage;

typedef enum { KRT_RESULT_SUCCESS, KRT_RESULT_FAILED, KRT_RESULT_UP_TO_DATE } KrtCompileResult;

typedef struct {
    KrtCompileStage stage;
    KrtCompileResult result;
    double duration;
    const char* file_name;
    char error_message[1024];
} KrtCompileStageResult;

typedef struct {

    KrtConfig* config;
    KrtPlatform* platform;
    char* input_file;
    char* output_file;
    KrtCompileStage current_stage;
    char* source_code;
    char* processed_source;
    Lexer* lexer;
    Parser* parser;
    ASTNode* ast;
    SemanticAnalyzer* semantic_analyzer;
    SemanticAnalysisResult* semantic_result;
    KrtCompiler* compiler;
    char** imported_files;
    int imported_file_count;
    int imported_file_capacity;
    KrtCompileStageResult stage_results[8];
    int stage_count;
    double total_duration;
    int success;
    int owns_semantic_analyzer; /* 非零=管线自建并负责销毁 */
    char error_message[1024];
    char failed_stage_name[64];
    int error_line;
    int error_column;
    char error_hint[512];
} KrtCompilePipeline;

/** @brief Create a pipeline borrowing config and platform; returns NULL on invalid config or OOM. */
KrtCompilePipeline* KrtCompilePipelineCreate(KrtConfig* config, KrtPlatform* platform);
/** @brief Destroy the pipeline and all state it owns. */
void KrtCompilePipelineDestroy(KrtCompilePipeline* pipeline);
/** Release per-file state while retaining the borrowed configuration and platform for reuse. */
void KrtCompilePipelineReset(KrtCompilePipeline* pipeline);
/** Append private clones of standard-library declarations; return 1 on success and 0 on failure. */
int KrtCompilePipelineLoadStandardLibrary(KrtCompilePipeline* pipeline, const char* directory);
/** Clear the process-wide parsed-library cache and counters under its mutex. */
void KrtStdlibCacheClear(void);
/** Read cache counters atomically; either output pointer may be NULL. */
void KrtStdlibCacheGetStats(unsigned long long* hits, unsigned long long* misses);
/** Diagnostic for this thread's last clone attempt, or NULL after a successful clone. */
const char* KrtStdlibCacheLastError(void);
/** Clone the cached AST into arena, reparsing changed files; return NULL on read/parse/allocation failure. */
ASTNode* KrtStdlibCacheClone(const char* path, KrtArena* arena, bool expand_macros);
/** @brief Run the full compile pipeline for input_file into output_file; returns 1 on success and 0 on failure. */
int KrtCompilePipelineExecute(KrtCompilePipeline* pipeline, const char* input_file, const char* output_file);
/** @brief Replace the pipeline AST with a caller-owned merged tree. */
void KrtCompilePipelineSetMergedAst(KrtCompilePipeline* pipeline, ASTNode* merged_ast);
/** @brief Use a caller-owned semantic analyzer; the pipeline will not destroy it. */
void KrtCompilePipelineSetSemanticAnalyzer(KrtCompilePipeline* pipeline, SemanticAnalyzer* analyzer);
/** @brief Read input_file into source_code; returns 1 on success and 0 on failure. */
int KrtCompilePipelineReadSource(KrtCompilePipeline* pipeline);
/** @brief Preprocess source_code into processed_source; returns 1 on success and 0 on failure. */
int KrtCompilePipelinePreprocess(KrtCompilePipeline* pipeline);
/** @brief Create the lexer for processed_source; returns 1 on success and 0 on failure. */
int KrtCompilePipelineLex(KrtCompilePipeline* pipeline);
/** @brief Parse the lexer output into ast; returns 1 on success and 0 on failure. */
int KrtCompilePipelineParse(KrtCompilePipeline* pipeline);
/** @brief Run semantic analysis on ast; returns 1 on success and 0 on failure. */
int KrtCompilePipelineSemantic(KrtCompilePipeline* pipeline);
/** @brief Generate code for ast; returns 1 on success and 0 on failure. */
int KrtCompilePipelineCodegen(KrtCompilePipeline* pipeline);
/** @brief Return non-zero when the pipeline has not recorded a failure. */
int KrtCompilePipelineGetSuccess(KrtCompilePipeline* pipeline);
/** @brief Return the pipeline error message, or "Unknown error" for a NULL pipeline. */
const char* KrtCompilePipelineGetError(KrtCompilePipeline* pipeline);
/** @brief Return the failed stage name, or NULL when the pipeline succeeded. */
const char* KrtCompilePipelineGetFailedStageName(KrtCompilePipeline* pipeline);
/** @brief Return the stage result table and store its length in count; NULL for invalid arguments. */
const KrtCompileStageResult* KrtCompilePipelineGetStageResults(KrtCompilePipeline* pipeline, int* count);
/** @brief Return the total compile duration in seconds. */
double KrtCompilePipelineGetTotalDuration(KrtCompilePipeline* pipeline);
/** @brief Record an imported file path (deduplicated); returns false on invalid input or allocation failure. */
bool KrtCompilePipelineAddImportedFile(KrtCompilePipeline* pipeline, const char* file_path);
/** @brief Return the imported-file list and store its length in count; NULL for invalid arguments. */
const char* const* KrtCompilePipelineGetImportedFiles(KrtCompilePipeline* pipeline, int* count);
/** @brief Print a formatted diagnostic report for a failed pipeline; no-op on success. */
void KrtCompilePipelinePrintErrorReport(KrtCompilePipeline* pipeline);

#endif
