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

KrtCompilePipeline* KrtCompilePipelineCreate(KrtConfig* config, KrtPlatform* platform);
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
int KrtCompilePipelineExecute(KrtCompilePipeline* pipeline, const char* input_file, const char* output_file);
void KrtCompilePipelineSetMergedAst(KrtCompilePipeline* pipeline, ASTNode* merged_ast);
void KrtCompilePipelineSetSemanticAnalyzer(KrtCompilePipeline* pipeline, SemanticAnalyzer* analyzer);
int KrtCompilePipelineReadSource(KrtCompilePipeline* pipeline);
int KrtCompilePipelinePreprocess(KrtCompilePipeline* pipeline);
int KrtCompilePipelineLex(KrtCompilePipeline* pipeline);
int KrtCompilePipelineParse(KrtCompilePipeline* pipeline);
int KrtCompilePipelineSemantic(KrtCompilePipeline* pipeline);
int KrtCompilePipelineCodegen(KrtCompilePipeline* pipeline);
int KrtCompilePipelineGetSuccess(KrtCompilePipeline* pipeline);
const char* KrtCompilePipelineGetError(KrtCompilePipeline* pipeline);
const char* KrtCompilePipelineGetFailedStageName(KrtCompilePipeline* pipeline);
const KrtCompileStageResult* KrtCompilePipelineGetStageResults(KrtCompilePipeline* pipeline, int* count);
double KrtCompilePipelineGetTotalDuration(KrtCompilePipeline* pipeline);
bool KrtCompilePipelineAddImportedFile(KrtCompilePipeline* pipeline, const char* file_path);
const char* const* KrtCompilePipelineGetImportedFiles(KrtCompilePipeline* pipeline, int* count);
void KrtCompilePipelinePrintErrorReport(KrtCompilePipeline* pipeline);

#endif
