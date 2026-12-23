#ifdef _WIN32
#include <windows.h>
static SRWLOCK g_stdlib_cache_mutex = SRWLOCK_INIT;
static INIT_ONCE g_stdlib_cache_once = INIT_ONCE_STATIC_INIT;
#define KRT_STDLIB_CACHE_LOCK() AcquireSRWLockExclusive(&g_stdlib_cache_mutex)
#define KRT_STDLIB_CACHE_UNLOCK() ReleaseSRWLockExclusive(&g_stdlib_cache_mutex)
#else
#include <pthread.h>
static pthread_mutex_t g_stdlib_cache_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t g_stdlib_cache_once = PTHREAD_ONCE_INIT;
#define KRT_STDLIB_CACHE_LOCK() pthread_mutex_lock(&g_stdlib_cache_mutex)
#define KRT_STDLIB_CACHE_UNLOCK() pthread_mutex_unlock(&g_stdlib_cache_mutex)
#endif

#define KRT_STDLIB_CACHE_FILES 256
#define KRT_STDLIB_CACHE_BYTES (64u * 1024u * 1024u)
/* Bump when the compiler or the standard macro set changes: a stale entry
 * parsed by an older front end must never be reused. */
#define KRT_STDLIB_CACHE_VERSION 2

typedef struct {
    char* path;
    struct stat version;
    char* source;
    char* expanded;
    Lexer* lexer;
    Parser* parser;
    ASTNode* ast;
    size_t bytes;
    unsigned long long used;
    bool expand_macros;
    unsigned cache_version;
} KrtStdlibCacheEntry;

static KrtStdlibCacheEntry g_stdlib_cache[KRT_STDLIB_CACHE_FILES];
static _Thread_local const char* g_last_stdlib_error;
static unsigned long long g_stdlib_cache_hits;
static unsigned long long g_stdlib_cache_misses;
static unsigned long long g_stdlib_cache_generation;
static size_t g_stdlib_cache_bytes;
static unsigned long long g_stdlib_cache_clock;

static void free_stdlib_entry(KrtStdlibCacheEntry* entry) {
    if (entry->parser) {
        parser_destroy(entry->parser);
    }
    if (entry->lexer) {
        lexer_destroy(entry->lexer);
    }
    KRT_FREE(entry->source);
    KRT_FREE(entry->expanded);
    KRT_FREE(entry->path);
    memset(entry, 0, sizeof(*entry));
}

void KrtStdlibCacheClear(void) {
    KRT_STDLIB_CACHE_LOCK();
    for (int i = 0; i < KRT_STDLIB_CACHE_FILES; i++) {
        free_stdlib_entry(&g_stdlib_cache[i]);
    }
    g_stdlib_cache_bytes = 0;
    g_stdlib_cache_hits = g_stdlib_cache_misses = g_stdlib_cache_clock = 0;
    g_stdlib_cache_generation++;
    KRT_STDLIB_CACHE_UNLOCK();
}

void KrtStdlibCacheGetStats(unsigned long long* hits, unsigned long long* misses) {
    KRT_STDLIB_CACHE_LOCK();
    if (hits) {
        *hits = g_stdlib_cache_hits;
    }
    if (misses) {
        *misses = g_stdlib_cache_misses;
    }
    KRT_STDLIB_CACHE_UNLOCK();
}

static void initialize_stdlib_cache(void) {
    atexit(KrtStdlibCacheClear);
}

#ifdef _WIN32
static BOOL CALLBACK stdlib_cache_init_once(PINIT_ONCE once, PVOID parameter, PVOID* context) {
    (void)once;
    (void)parameter;
    (void)context;
    initialize_stdlib_cache();
    return TRUE;
}
#endif

static void ensure_stdlib_cache_initialized(void) {
#ifdef _WIN32
    InitOnceExecuteOnce(&g_stdlib_cache_once, stdlib_cache_init_once, NULL, NULL);
#else
    pthread_once(&g_stdlib_cache_once, initialize_stdlib_cache);
#endif
}

static bool same_stdlib_version(const struct stat* a, const struct stat* b) {
    if (a->st_size != b->st_size || a->st_mtime != b->st_mtime || a->st_ctime != b->st_ctime ||
        a->st_ino != b->st_ino || a->st_dev != b->st_dev) {
        return false;
    }
#ifdef __linux__
    if (a->st_mtim.tv_nsec != b->st_mtim.tv_nsec || a->st_ctim.tv_nsec != b->st_ctim.tv_nsec) {
        return false;
    }
#elif defined(__APPLE__)
    if (a->st_mtimespec.tv_nsec != b->st_mtimespec.tv_nsec || a->st_ctimespec.tv_nsec != b->st_ctimespec.tv_nsec) {
        return false;
    }
#endif
    return true;
}

static char* read_stdlib_source(const char* path, const struct stat* version) {
    if (version->st_size < 0 || (uintmax_t)version->st_size >= SIZE_MAX) {
        g_last_stdlib_error = "invalid source file size";
        return NULL;
    }
    FILE* file = fopen(path, "rb");
    if (!file) {
        g_last_stdlib_error = "could not open the source file";
        return NULL;
    }
    size_t length = (size_t)version->st_size;
    char* source = KRT_MALLOC(length + 1);
    if (!source) {
        fclose(file);
        g_last_stdlib_error = "out of memory while reading the source";
        return NULL;
    }
    size_t read = fread(source, 1, length, file);
    bool ok = read == length && fgetc(file) == EOF && !ferror(file);
    fclose(file);
    source[read] = '\0';
    if (!ok) {
        KRT_FREE(source);
        g_last_stdlib_error = "source file changed size or could not be read";
        return NULL;
    }
    return source;
}

static bool parse_stdlib_entry(KrtStdlibCacheEntry* entry, const char* path) {
    if (entry->expand_macros) {
        Preprocessor* preprocessor = PreprocessorCreate();
        if (!preprocessor) {
            g_last_stdlib_error = "could not create the preprocessor";
            return false;
        }
        load_standard_macros(preprocessor);
        entry->expanded = PreprocessorProcess(preprocessor, entry->source);
        PreprocessorDestroy(preprocessor);
        if (!entry->expanded) {
            g_last_stdlib_error = "preprocessor produced no output";
            return false;
        }
        if (!strcmp(entry->expanded, entry->source)) {
            KRT_FREE(entry->expanded);
            entry->expanded = NULL;
        }
    }
    entry->path = KRT_STRDUP(path);
    if (!entry->path) {
        g_last_stdlib_error = "out of memory while recording the path";
        return false;
    }
    entry->lexer = lexer_create(entry->expanded ? entry->expanded : entry->source);
    if (!entry->lexer || entry->lexer->error_count) {
        g_last_stdlib_error = "lexical analysis failed";
        return false;
    }
    entry->parser = parser_create(entry->lexer);
    if (!entry->parser) {
        g_last_stdlib_error = "could not create the parser";
        return false;
    }
    entry->parser->source_name = entry->path;
    entry->ast = parser_parse(entry->parser);
    if (!entry->ast || entry->parser->error_count || entry->lexer->error_count || entry->ast->type != AST_PROGRAM) {
        g_last_stdlib_error = entry->ast ? "syntax analysis failed" : "parser produced no tree";
        return false;
    }
    entry->bytes = (size_t)entry->version.st_size + 1 + (entry->expanded ? strlen(entry->expanded) + 1 : 0) +
                   entry->parser->arena->total_allocated +
                   (entry->lexer->arena ? entry->lexer->arena->total_allocated : 0);
    return true;
}

const char* KrtStdlibCacheLastError(void) {
    return g_last_stdlib_error;
}

/* Under the cache lock, prefer the same key, then a vacant slot, then the LRU. */
static KrtStdlibCacheEntry* stdlib_cache_slot(const char* path, bool expand_macros) {
    KrtStdlibCacheEntry* slot = &g_stdlib_cache[0];
    for (int i = 0; i < KRT_STDLIB_CACHE_FILES; i++) {
        KrtStdlibCacheEntry* entry = &g_stdlib_cache[i];
        if (entry->path && entry->expand_macros == expand_macros && strcmp(entry->path, path) == 0) {
            return entry;
        }
        if (entry->used < slot->used) {
            slot = entry;
        }
    }
    return slot;
}

static void publish_stdlib_entry(KrtStdlibCacheEntry* parsed) {
    KrtStdlibCacheEntry* slot = stdlib_cache_slot(parsed->path, parsed->expand_macros);
    g_stdlib_cache_bytes -= slot->bytes;
    free_stdlib_entry(slot);
    *slot = *parsed;
    slot->used = ++g_stdlib_cache_clock;
    slot->cache_version = KRT_STDLIB_CACHE_VERSION;
    g_stdlib_cache_bytes += slot->bytes;
    while (g_stdlib_cache_bytes > KRT_STDLIB_CACHE_BYTES) {
        KrtStdlibCacheEntry* oldest = NULL;
        for (int i = 0; i < KRT_STDLIB_CACHE_FILES; i++) {
            KrtStdlibCacheEntry* entry = &g_stdlib_cache[i];
            if (entry->path && (!oldest || entry->used < oldest->used)) {
                oldest = entry;
            }
        }
        if (!oldest) {
            break;
        }
        g_stdlib_cache_bytes -= oldest->bytes;
        free_stdlib_entry(oldest);
    }
}

static ASTNode* clone_stdlib_ast(KrtArena* arena, const ASTNode* ast) {
    ASTNode* copy = KrtAstClone(arena, ast);
    if (!copy) {
        g_last_stdlib_error = "could not clone the syntax tree";
    }
    return copy;
}

ASTNode* KrtStdlibCacheClone(const char* path, KrtArena* arena, bool expand_macros) {
    g_last_stdlib_error = NULL;
    if (!path || !*path || !arena) {
        g_last_stdlib_error = "missing source path or destination arena";
        return NULL;
    }
    struct stat version;
    if (stat(path, &version) != 0) {
        g_last_stdlib_error = "could not stat the source file";
        return NULL;
    }
    /* Two equal-sized writes can share both timestamps, even on filesystems
     * reporting nanoseconds. Read outside the lock and parse these same bytes
     * on a miss. The original bytes also distinguish macro-expanded sources. */
    KrtStdlibCacheEntry parsed = {.version = version, .expand_macros = expand_macros};
    parsed.source = read_stdlib_source(path, &version);
    if (!parsed.source) {
        return NULL;
    }
    ensure_stdlib_cache_initialized();
    KRT_STDLIB_CACHE_LOCK();
    KrtStdlibCacheEntry* entry = stdlib_cache_slot(path, expand_macros);
    if (entry->path && entry->expand_macros == expand_macros && strcmp(entry->path, path) == 0 &&
        entry->cache_version == KRT_STDLIB_CACHE_VERSION && same_stdlib_version(&entry->version, &version) &&
        !memcmp(entry->source, parsed.source, (size_t)version.st_size)) {
        entry->used = ++g_stdlib_cache_clock;
        g_stdlib_cache_hits++;
        ASTNode* copy = clone_stdlib_ast(arena, entry->ast);
        KRT_STDLIB_CACHE_UNLOCK();
        KRT_FREE(parsed.source);
        return copy;
    }
    unsigned long long generation = g_stdlib_cache_generation;
    g_stdlib_cache_misses++;
    KRT_STDLIB_CACHE_UNLOCK();

    /* Keep the parser and its arena private until the tree is complete. Clear
     * and eviction can run concurrently without touching an in-flight parse. */
    if (!parse_stdlib_entry(&parsed, path)) {
        free_stdlib_entry(&parsed);
        return NULL;
    }
    struct stat current;
    if (stat(path, &current) != 0 || !same_stdlib_version(&version, &current)) {
        free_stdlib_entry(&parsed);
        g_last_stdlib_error = "source changed during parsing";
        return NULL;
    }
    ASTNode* copy = clone_stdlib_ast(arena, parsed.ast);
    if (!copy || parsed.bytes > KRT_STDLIB_CACHE_BYTES) {
        free_stdlib_entry(&parsed);
        return copy;
    }
    KRT_STDLIB_CACHE_LOCK();
    if (generation == g_stdlib_cache_generation) {
        publish_stdlib_entry(&parsed);
    } else {
        free_stdlib_entry(&parsed);
    }
    KRT_STDLIB_CACHE_UNLOCK();
    return copy;
}

static int compare_stdlib_paths(const void* a, const void* b) {
    return strcmp(*(const char* const*)a, *(const char* const*)b);
}

int KrtCompilePipelineLoadStandardLibrary(KrtCompilePipeline* pipeline, const char* directory) {
    if (!pipeline || !pipeline->ast || !pipeline->parser || !pipeline->parser->arena) {
        return 0;
    }
    char* paths[KRT_STDLIB_CACHE_FILES];
    ASTNode* roots[KRT_STDLIB_CACHE_FILES];
    int count = 0;
    if (!scan_stdlib_directory(directory, paths, KRT_STDLIB_CACHE_FILES, &count)) {
        pipeline->success = 0;
        snprintf(pipeline->error_message, sizeof(pipeline->error_message),
                 "Failed to scan standard library directory: %s", directory ? directory : "(null)");
        return 0;
    }
    qsort(paths, count, sizeof(char*), compare_stdlib_paths);
    int total = pipeline->ast->data.block.statement_count;
    bool ok = true;
    for (int i = 0; i < count; i++) {
        roots[i] = KrtStdlibCacheClone(paths[i], pipeline->parser->arena, true);
        if (!roots[i] || roots[i]->type != AST_PROGRAM) {
            ok = false;
            snprintf(pipeline->error_message, sizeof(pipeline->error_message), "Failed to parse standard library: %s",
                     paths[i]);
        } else {
            total += roots[i]->data.block.statement_count;
        }
        KRT_FREE(paths[i]);
    }
    if (!ok) {
        pipeline->success = 0;
        return 0;
    }
    if (!count) {
        return 1;
    }
    ASTNode** statements = KrtArenaAlloc(pipeline->parser->arena, sizeof(ASTNode*) * (size_t)total);
    if (!statements && total) {
        pipeline->success = 0;
        snprintf(pipeline->error_message, sizeof(pipeline->error_message),
                 "Failed to allocate standard library statement table");
        return 0;
    }
    int used = pipeline->ast->data.block.statement_count;
    if (used) {
        memcpy(statements, pipeline->ast->data.block.statements, sizeof(ASTNode*) * (size_t)used);
    }
    for (int i = 0; i < count; i++) {
        int length = roots[i]->data.block.statement_count;
        if (length) {
            memcpy(statements + used, roots[i]->data.block.statements, sizeof(ASTNode*) * (size_t)length);
        }
        used += length;
    }
    pipeline->ast->data.block.statements = statements;
    pipeline->ast->data.block.statement_count = total;
    return 1;
}
