#ifndef KRT_COMPILER_ERROR_H
#define KRT_COMPILER_ERROR_H

#include <stdbool.h>
#include <stddef.h>

/** @brief Severity of a diagnostic recorded in a KrtErrorReport. */
typedef enum { KRT_ERROR_NOTE, KRT_ERROR_WARNING, KRT_ERROR_ERROR, KRT_ERROR_FATAL } KrtErrorSeverity;

/** @brief Compiler phase that produced a diagnostic. */
typedef enum {
    KRT_ERROR_STAGE_UNKNOWN,
    KRT_ERROR_STAGE_LEX,
    KRT_ERROR_STAGE_PARSE,
    KRT_ERROR_STAGE_SEMANTIC,
    KRT_ERROR_STAGE_TYPE_CHECK,
    KRT_ERROR_STAGE_CODEGEN,
    KRT_ERROR_STAGE_SSA
} KrtErrorStage;

/**
 * @brief One diagnostic entry stored inside a KrtErrorReport.
 *
 * All string fields are fixed-size copies owned by the entry; the report
 * releases the entry array in KrtErrorReportDestroy.
 */
typedef struct {
    /** Diagnostic severity. */
    KrtErrorSeverity severity;
    /** Compiler stage that produced the diagnostic. */
    KrtErrorStage stage;
    /** 1-based start line, or 0 when unknown. */
    int line;
    /** 1-based start column, or 0 when unknown. */
    int column;
    /** 1-based end line, or 0 when unknown. */
    int end_line;
    /** 1-based end column, or 0 when unknown. */
    int end_column;
    /** NUL-terminated diagnostic text. */
    char message[512];
    /** Optional hint printed under the diagnostic. */
    char hint[256];
    /** Optional cached source line; empty when not captured. */
    char source_line[256];
    /** File path copied from the report when the entry was added. */
    char file_path[256];
    /** Optional stable error code. */
    char error_code[32];
} KrtCompileError;

/**
 * @brief Collection of diagnostics for one compilation unit.
 *
 * errors and source_code are owned by the report and released by
 * KrtErrorReportDestroy; callers must not free them directly.
 */
typedef struct {
    /** Heap array of error_capacity entries; owned by the report. */
    KrtCompileError* errors;
    /** Number of entries currently stored in errors. */
    int error_count;
    /** Allocated capacity of errors. */
    int error_capacity;
    /** Number of stored entries with severity KRT_ERROR_WARNING. */
    int warning_count;
    /** Heap copy of the source text used for snippets; owned by the report. */
    char* source_code;
    /** File path applied to entries added after KrtErrorReportSetFilePath. */
    char file_path[256];
    /**
     * Lazily built offset of every line start in source_code. Rendering a
     * diagnostic snippet used to rescan the whole source from the beginning
     * for every message, which is quadratic in the number of diagnostics;
     * with the index each snippet costs O(line length).
     */
    size_t* line_offsets;
    /** Number of valid entries in line_offsets. */
    int line_offset_count;
} KrtErrorReport;

/**
 * @brief Allocate an empty error report.
 * @return New report, or NULL when allocation fails.
 */
KrtErrorReport* KrtErrorReportCreate(void);

/**
 * @brief Release a report together with its errors array and source copy.
 * @param report Report to destroy; NULL is ignored.
 */
void KrtErrorReportDestroy(KrtErrorReport* report);

/**
 * @brief Replace the source text used to render diagnostic snippets.
 * @param report Report to update; NULL is ignored.
 * @param source_code Source text copied by the report; NULL clears it.
 */
void KrtErrorReportSetSourceCode(KrtErrorReport* report, const char* source_code);

/**
 * @brief Set the file path copied into diagnostics added afterwards.
 * @param report Report to update; NULL is ignored.
 * @param file_path Path copied into the report; NULL clears it.
 */
void KrtErrorReportSetFilePath(KrtErrorReport* report, const char* file_path);

/**
 * @brief Append a diagnostic without an explicit range or error code.
 * @param report Report to append to; NULL is ignored.
 * @param severity Diagnostic severity.
 * @param stage Compiler stage that produced the diagnostic.
 * @param line 1-based line, or 0 when unknown.
 * @param column 1-based column, or 0 when unknown.
 * @param message Diagnostic text copied into the report; NULL is ignored.
 * @param hint Optional hint copied into the report; may be NULL.
 */
void KrtErrorReportAdd(KrtErrorReport* report, KrtErrorSeverity severity, KrtErrorStage stage, int line, int column,
                       const char* message, const char* hint);

/**
 * @brief Append a diagnostic with an explicit range and error code.
 * @param report Report to append to; NULL is ignored.
 * @param severity Diagnostic severity.
 * @param stage Compiler stage that produced the diagnostic.
 * @param line 1-based start line, or 0 when unknown.
 * @param column 1-based start column, or 0 when unknown.
 * @param end_line 1-based end line, or 0 when unknown.
 * @param end_column 1-based end column, or 0 when unknown.
 * @param error_code Optional stable error code copied into the report; may be NULL.
 * @param message Diagnostic text copied into the report; NULL is ignored.
 * @param hint Optional hint copied into the report; may be NULL.
 */
void KrtErrorReportAddEx(KrtErrorReport* report, KrtErrorSeverity severity, KrtErrorStage stage, int line, int column,
                         int end_line, int end_column, const char* error_code, const char* message, const char* hint);

/**
 * @brief Print all stored diagnostics to stderr with a summary line.
 * @param report Report to print; NULL or an empty report prints nothing.
 */
void KrtErrorReportPrint(KrtErrorReport* report);

/**
 * @brief Return the stable lowercase name of a compiler stage.
 * @param stage Stage to name.
 * @return Static string such as "parse"; "unknown" for unrecognized values.
 */
const char* KrtErrorStageName(KrtErrorStage stage);

/**
 * @brief Return the stable lowercase name of a diagnostic severity.
 * @param severity Severity to name.
 * @return Static string such as "error"; "unknown" for unrecognized values.
 */
const char* KrtErrorSeverityName(KrtErrorSeverity severity);

#endif
