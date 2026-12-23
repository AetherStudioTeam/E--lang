#ifndef KRT_PREPROCESSOR_H
#define KRT_PREPROCESSOR_H

#include "../../Core/Utils/KrtCommon.h"

/* Bounds macro re-expansion so a self-referential macro cannot loop forever. */
#define KRT_PREPROCESSOR_MAX_PASSES 8

typedef struct {
    char* name;
    char* replacement;
    size_t name_length;
    size_t replacement_length;
    unsigned hash;
} Macro;

typedef struct {
    Macro* macros;
    int macro_count;
    int macro_capacity;
    int* buckets;
    int bucket_count;
} Preprocessor;

/** @brief Create an empty macro preprocessor; returns NULL on allocation failure. */
Preprocessor* PreprocessorCreate(void);
/** @brief Destroy a preprocessor and all registered macros. */
void PreprocessorDestroy(Preprocessor* preprocessor);
/** @brief Register or replace a macro; returns false for an invalid name or allocation failure. */
bool PreprocessorAddMacro(Preprocessor* preprocessor, const char* name, const char* replacement);
/** @brief Return a newly allocated copy of source with macros expanded; caller frees; NULL on failure. */
char* PreprocessorProcess(Preprocessor* preprocessor, const char* source);

#endif
