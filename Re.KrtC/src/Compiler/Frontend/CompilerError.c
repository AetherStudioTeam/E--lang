#include "CompilerError.h"
#include "../../Core/Utils/KrtCommon.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define KRT_ERROR_INITIAL_CAPACITY 16

#define KRT_COL_RED "\033[31m"
#define KRT_COL_YELLOW "\033[33m"
#define KRT_COL_CYAN "\033[36m"
#define KRT_COL_GRAY "\033[90m"
#define KRT_COL_RESET "\033[0m"

const char* KrtErrorStageName(KrtErrorStage stage) {
    switch (stage) {
    case KRT_ERROR_STAGE_LEX:
        return "lex";
    case KRT_ERROR_STAGE_PARSE:
        return "parse";
    case KRT_ERROR_STAGE_SEMANTIC:
        return "semantic";
    case KRT_ERROR_STAGE_TYPE_CHECK:
        return "typecheck";
    case KRT_ERROR_STAGE_CODEGEN:
        return "codegen";
    case KRT_ERROR_STAGE_SSA:
        return "ssa";
    default:
        return "unknown";
    }
}

const char* KrtErrorSeverityName(KrtErrorSeverity severity) {
    switch (severity) {
    case KRT_ERROR_NOTE:
        return "note";
    case KRT_ERROR_WARNING:
        return "warning";
    case KRT_ERROR_ERROR:
        return "error";
    case KRT_ERROR_FATAL:
        return "fatal";
    default:
        return "unknown";
    }
}

KrtErrorReport* KrtErrorReportCreate(void) {
    KrtErrorReport* report = (KrtErrorReport*)KRT_MALLOC(sizeof(KrtErrorReport));
    if (!report) {
        return NULL;
    }

    report->errors = (KrtCompileError*)KRT_MALLOC(KRT_ERROR_INITIAL_CAPACITY * sizeof(KrtCompileError));
    if (!report->errors) {
        KRT_FREE(report);
        return NULL;
    }

    report->error_count = 0;
    report->error_capacity = KRT_ERROR_INITIAL_CAPACITY;
    report->warning_count = 0;
    report->source_code = NULL;
    report->file_path[0] = '\0';
    report->line_offsets = NULL;
    report->line_offset_count = 0;

    return report;
}

void KrtErrorReportDestroy(KrtErrorReport* report) {
    if (!report) {
        return;
    }
    if (report->errors) {
        KRT_FREE(report->errors);
    }
    if (report->source_code) {
        KRT_FREE(report->source_code);
    }
    if (report->line_offsets) {
        KRT_FREE(report->line_offsets);
    }
    KRT_FREE(report);
}

void KrtErrorReportSetSourceCode(KrtErrorReport* report, const char* source_code) {
    if (!report || source_code == report->source_code) {
        return;
    }

    if (report->source_code) {
        KRT_FREE(report->source_code);
        report->source_code = NULL;
    }
    if (report->line_offsets) {
        KRT_FREE(report->line_offsets);
        report->line_offsets = NULL;
        report->line_offset_count = 0;
    }

    if (source_code) {
        report->source_code = KRT_STRDUP(source_code);
        if (!report->source_code) {
            KrtError("无法复制错误报告的源码: %s", source_code);
        }
    }
}

void KrtErrorReportSetFilePath(KrtErrorReport* report, const char* file_path) {
    if (!report) {
        return;
    }

    if (file_path) {
        strncpy(report->file_path, file_path, sizeof(report->file_path) - 1);
        report->file_path[sizeof(report->file_path) - 1] = '\0';
    } else {
        report->file_path[0] = '\0';
    }
}

static void init_error(KrtCompileError* error) {
    memset(error, 0, sizeof(KrtCompileError));
}

void KrtErrorReportAdd(KrtErrorReport* report, KrtErrorSeverity severity, KrtErrorStage stage, int line, int column,
                       const char* message, const char* hint) {
    KrtErrorReportAddEx(report, severity, stage, line, column, line, column, "", message, hint);
}

void KrtErrorReportAddEx(KrtErrorReport* report, KrtErrorSeverity severity, KrtErrorStage stage, int line, int column,
                         int end_line, int end_column, const char* error_code, const char* message, const char* hint) {
    if (!report || !message) {
        return;
    }

    if (report->error_count >= report->error_capacity) {
        if (report->error_capacity > INT_MAX / 2) {
            KrtMemoryReportError("ERROR_REPORT_FULL", report, __FILE__, __LINE__,
                                 "Error report capacity cannot grow beyond %d", report->error_capacity);
            return;
        }
        int new_capacity = report->error_capacity * 2;
        KrtCompileError* new_errors =
            (KrtCompileError*)KRT_REALLOC(report->errors, new_capacity * sizeof(KrtCompileError));
        if (!new_errors) {
            return;
        }
        report->errors = new_errors;
        report->error_capacity = new_capacity;
    }

    KrtCompileError* error = &report->errors[report->error_count++];
    init_error(error);

    error->severity = severity;
    error->stage = stage;
    error->line = line;
    error->column = column;
    error->end_line = end_line;
    error->end_column = end_column;

    strncpy(error->message, message, sizeof(error->message) - 1);
    error->message[sizeof(error->message) - 1] = '\0';

    if (hint) {
        strncpy(error->hint, hint, sizeof(error->hint) - 1);
        error->hint[sizeof(error->hint) - 1] = '\0';
    }

    if (error_code) {
        strncpy(error->error_code, error_code, sizeof(error->error_code) - 1);
        error->error_code[sizeof(error->error_code) - 1] = '\0';
    }

    if (report->file_path[0] != '\0') {
        memcpy(error->file_path, report->file_path, sizeof(error->file_path));
        error->file_path[sizeof(error->file_path) - 1] = '\0';
    }

    if (severity == KRT_ERROR_WARNING) {
        report->warning_count++;
    }
}

/* Build the line-start index once per source; O(bytes) total instead of
 * O(bytes) per diagnostic. */
static bool ensure_line_index(KrtErrorReport* report) {
    if (report->line_offsets) {
        return true;
    }
    if (!report->source_code) {
        return false;
    }

    int lines = 1;
    for (const char* p = report->source_code; *p; p++) {
        if (*p == '\n') {
            lines++;
        }
    }

    size_t* offsets = (size_t*)KRT_MALLOC((size_t)lines * sizeof(size_t));
    if (!offsets) {
        return false;
    }

    int index = 0;
    offsets[index++] = 0;
    for (const char* p = report->source_code; *p; p++) {
        if (*p == '\n' && index < lines) {
            offsets[index++] = (size_t)(p + 1 - report->source_code);
        }
    }

    report->line_offsets = offsets;
    report->line_offset_count = index;
    return true;
}

static const char* get_source_line(KrtErrorReport* report, int line, char* buf, int buf_size) {
    if (!report || !report->source_code || line <= 0 || buf_size <= 0) {
        return NULL;
    }
    if (!ensure_line_index(report) || line > report->line_offset_count) {
        return NULL;
    }

    const char* pos = report->source_code + report->line_offsets[line - 1];
    const char* line_end = strchr(pos, '\n');
    int line_len = line_end ? (int)(line_end - pos) : (int)strlen(pos);
    if (line_len >= buf_size) {
        line_len = buf_size - 1;
    }

    memcpy(buf, pos, (size_t)line_len);
    buf[line_len] = '\0';

    return buf;
}

static const char* get_filename(const char* path) {
    if (!path) {
        return "unknown";
    }

    const char* filename = strrchr(path, '/');
    if (filename) {
        return filename + 1;
    }

    filename = strrchr(path, '\\');
    if (filename) {
        return filename + 1;
    }

    return path;
}

void KrtErrorReportPrint(KrtErrorReport* report) {
    if (!report || report->error_count == 0) {
        return;
    }

    int error_count = 0;
    int warning_count = 0;
    int note_count = 0;
    for (int i = 0; i < report->error_count; i++) {
        KrtErrorSeverity severity = report->errors[i].severity;
        if (severity >= KRT_ERROR_ERROR) {
            error_count++;
        } else if (severity == KRT_ERROR_WARNING) {
            warning_count++;
        } else {
            note_count++;
        }
    }

    fprintf(stderr, "%s%d%s %s, %s%d%s %s", KRT_COL_RED, error_count, KRT_COL_RESET,
            error_count == 1 ? "error" : "errors", KRT_COL_YELLOW, warning_count, KRT_COL_RESET,
            warning_count == 1 ? "warning" : "warnings");
    if (note_count > 0) {
        fprintf(stderr, ", %s%d%s %s", KRT_COL_CYAN, note_count, KRT_COL_RESET, note_count == 1 ? "note" : "notes");
    }
    fprintf(stderr, "\n");

    for (int i = 0; i < report->error_count; i++) {
        KrtCompileError* error = &report->errors[i];
        const char* label = error->severity == KRT_ERROR_WARNING ? "[KRT_WARNING]"
                            : error->severity == KRT_ERROR_FATAL ? "[KRT_COMPILE_ERROR]"
                                                                 : "[KrtError]";

        const char* raw_path = error->file_path[0] ? error->file_path : report->file_path;
        const char* filename = raw_path[0] ? get_filename(raw_path) : NULL;

        if (error->line > 0 && filename) {
            fprintf(stderr, "%s %s:%d: %s\n", label, filename, error->line, error->message);
        } else if (error->line > 0) {
            fprintf(stderr, "%s %d: %s\n", label, error->line, error->message);
        } else if (filename) {
            fprintf(stderr, "%s %s: %s\n", label, filename, error->message);
        } else {
            fprintf(stderr, "%s %s\n", label, error->message);
        }

        if (error->error_code[0] != '\0') {
            fprintf(stderr, "    %s[%s]%s\n", KRT_COL_GRAY, error->error_code, KRT_COL_RESET);
        }

        if (error->hint[0] != '\0') {
            fprintf(stderr, "    %s->%s %s\n", KRT_COL_CYAN, KRT_COL_RESET, error->hint);
        }

        char line_buf[256] = {0};
        const char* source_line = error->source_line;

        if (source_line[0] == '\0' && report->source_code && error->line > 0) {
            source_line = get_source_line(report, error->line, line_buf, sizeof(line_buf));
        }

        if (source_line && source_line[0] != '\0') {
            fprintf(stderr, "   %s%4d |%s %s\n", KRT_COL_GRAY, error->line, KRT_COL_RESET, source_line);

            if (error->column > 0) {
                fprintf(stderr, "     %s|%s ", KRT_COL_GRAY, KRT_COL_RESET);
                int spaces = error->column - 1;
                if (spaces > 60) {
                    spaces = 60;
                }
                for (int j = 0; j < spaces; j++) {
                    fprintf(stderr, " ");
                }
                fprintf(stderr, "%s^%s\n", KRT_COL_RED, KRT_COL_RESET);
            }
        }

        if (i < report->error_count - 1) {
            fprintf(stderr, "\n");
        }
    }

    fflush(stderr);
}
