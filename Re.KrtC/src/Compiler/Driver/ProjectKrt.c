#include "ProjectKrt.h"
#include "ConfigManager.h"
#include "../../Core/Utils/Path.h"
#include "../../Core/Utils/Integer.h"
#include "Compiler/Frontend/Lexer/Tokenizer.h"
#include "Compiler/Frontend/Parser/Parser.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <limits.h>

#ifdef _WIN32
#include <io.h>
#define KRT_STRTOK_R(str, delim, context) strtok_s(str, delim, context)
#else
#include <dirent.h>
#define KRT_STRTOK_R(str, delim, context) strtok_r(str, delim, context)
#endif

static char* trim(char* s) {
    if (!s) {
        return s;
    }
    while (*s == ' ' || *s == '\t') {
        s++;
    }
    if (*s == '\0') {
        return s;
    }
    char* e = s + strlen(s) - 1;
    while (e > s && (*e == ' ' || *e == '\t' || *e == '\n' || *e == '\r')) {
        *e-- = '\0';
    }
    return s;
}

static int parse_project_type(const char* value, KrtProjectType* type) {
    if (strcmp(value, "console") == 0 || strcmp(value, "exe") == 0) {
        *type = KRT_PROJ_TYPE_CONSOLE;
        return 1;
    }
    if (strcmp(value, "library") == 0 || strcmp(value, "lib") == 0 || strcmp(value, "dll") == 0) {
        *type = KRT_PROJ_TYPE_LIBRARY;
        return 1;
    }
    if (strcmp(value, "web") == 0) {
        *type = KRT_PROJ_TYPE_WEB;
        return 1;
    }
    if (strcmp(value, "system") == 0) {
        *type = KRT_PROJ_TYPE_SYSTEM;
        return 1;
    }
    return 0;
}

static void extract_base_dir(KrtProjectKrtConfig* config, const char* path) {
    if (!config || !path) {
        return;
    }
    char* dir = KrtGetDirectory(path);
    if (dir && strlen(dir) > 0 && strcmp(dir, ".") != 0) {
        config->base_dir = dir;
    } else {
        config->base_dir = KRT_STRDUP("");
        KRT_FREE(dir);
    }
}

static void set_string(char** field, char* value) {
    if (!field) {
        return;
    }
    if (*field) {
        KRT_FREE(*field);
    }
    *field = value;
}

typedef struct {
    char* name;
    char* value;
} KrtProjVar;

typedef struct {
    KrtProjVar* vars;
    int var_count;
    int var_cap;
    KrtProjectKrtConfig* cfg;
    bool has_error;
} KrtProjEval;

static const char* krt_proj_builtin(const char* name, char* out, size_t out_size) {
    if (!name || !out) {
        return NULL;
    }
    if (strcmp(name, "os") == 0) {
#if defined(_WIN32)
        snprintf(out, out_size, "win32");
#elif defined(__APPLE__)
        snprintf(out, out_size, "darwin");
#else
        snprintf(out, out_size, "linux");
#endif
        return out;
    }
    if (strcmp(name, "platform") == 0) {
        return krt_proj_builtin("os", out, out_size);
    }
    if (strcmp(name, "config") == 0) {
        const char* cfg = getenv("KRT_CONFIG");
        snprintf(out, out_size, "%s", (cfg && cfg[0]) ? cfg : "release");
        return out;
    }
    return NULL;
}

static const char* krt_proj_lookup(KrtProjEval* ev, const char* name, char* out, size_t out_size) {
    for (int i = 0; i < ev->var_count; i++) {
        if (strcmp(ev->vars[i].name, name) == 0) {
            return ev->vars[i].value;
        }
    }
    return krt_proj_builtin(name, out, out_size);
}

static void krt_proj_set_var(KrtProjEval* ev, const char* name, const char* value) {
    for (int i = 0; i < ev->var_count; i++) {
        if (strcmp(ev->vars[i].name, name) == 0) {
            char* copy = KRT_STRDUP(value ? value : "");
            if (!copy) {
                KrtError("project.krt: out of memory setting variable '%s'", name);
                return;
            }
            KRT_FREE(ev->vars[i].value);
            ev->vars[i].value = copy;
            return;
        }
    }
    if (ev->var_count >= ev->var_cap) {
        if (ev->var_cap > INT_MAX / 2) {
            KrtError("project.krt: too many variables");
            return;
        }
        int cap = ev->var_cap == 0 ? 4 : ev->var_cap * 2;
        KrtProjVar* nv = (KrtProjVar*)KRT_REALLOC(ev->vars, sizeof(KrtProjVar) * (size_t)cap);
        if (!nv) {
            KrtError("project.krt: out of memory growing the variable table");
            return;
        }
        ev->vars = nv;
        ev->var_cap = cap;
    }
    char* name_copy = KRT_STRDUP(name);
    char* value_copy = KRT_STRDUP(value ? value : "");
    if (!name_copy || !value_copy) {
        if (name_copy) {
            KRT_FREE(name_copy);
        }
        if (value_copy) {
            KRT_FREE(value_copy);
        }
        ev->has_error = true;
        KrtError("project.krt: out of memory storing variable '%s'", name);
        return;
    }
    ev->vars[ev->var_count].name = name_copy;
    ev->vars[ev->var_count].value = value_copy;
    ev->var_count++;
}

static char* krt_proj_expand(KrtProjEval* ev, const char* s) {
    size_t cap = strlen(s) + 32, len = 0;
    char* buf = (char*)KRT_MALLOC(cap);
    if (!buf) {
        return NULL;
    }
    const char* p = s;
    while (p && *p) {
        if (p[0] == '$' && p[1] == '{') {
            const char* close = strchr(p + 2, '}');
            if (!close) {
                goto copy_literal;
            }
            char namebuf[512];
            size_t nlen = (size_t)(close - (p + 2));
            if (nlen >= sizeof(namebuf)) {
                goto copy_literal;
            }
            memcpy(namebuf, p + 2, nlen);
            namebuf[nlen] = '\0';

            const char* val = NULL;
            char varbuf[512];
            if (strncmp(namebuf, "env:", 4) == 0) {
                val = getenv(namebuf + 4);
                if (!val) {
                    val = "";
                }
            } else {
                val = krt_proj_lookup(ev, namebuf, varbuf, sizeof(varbuf));
                if (!val) {
                    KrtError("project.krt: unknown variable '${%s}'", namebuf);
                    ev->has_error = true;
                    val = "";
                }
            }
            size_t vlen = strlen(val);
            if (len + vlen + 1 > cap) {
                cap = (len + vlen + 1) * 2 + 16;
                char* nb = (char*)KRT_REALLOC(buf, cap);
                if (!nb) {
                    KRT_FREE(buf);
                    return NULL;
                }
                buf = nb;
            }
            memcpy(buf + len, val, vlen);
            len += vlen;
            p = close + 1;
            continue;
        }
    copy_literal:
        if (len + 2 > cap) {
            cap = cap * 2 + 16;
            char* nb = (char*)KRT_REALLOC(buf, cap);
            if (!nb) {
                KRT_FREE(buf);
                return NULL;
            }
            buf = nb;
        }
        buf[len++] = *p++;
    }
    buf[len] = '\0';
    return buf;
}

#ifndef _WIN32
static int krt_glob_match(const char* pat, const char* str) {
    const char *p = pat, *s = str, *star = NULL, *ss = NULL;
    while (*s) {
        if (*p == '?') {
            p++;
            s++;
        } else if (*p == '*') {
            star = ++p;
            ss = s;
        } else if (*p == *s) {
            p++;
            s++;
        } else if (star) {
            p = star;
            s = ++ss;
        } else {
            return 0;
        }
    }
    while (*p == '*') {
        p++;
    }
    return *p == '\0';
}
#endif

static int krt_list_add(char*** list, int* count, int* cap, const char* value) {
    if (!value || !*value) {
        return *count;
    }
    if (*count >= *cap) {
        if (*cap > INT_MAX / 2) {
            KrtError("project.krt: too many entries");
            return -1;
        }
        int nc = (*cap == 0) ? 4 : (*cap) * 2;
        char** nl = (char**)KRT_REALLOC(*list, sizeof(char*) * (size_t)nc);
        if (!nl) {
            KrtError("project.krt: out of memory growing an entry list");
            return -1;
        }
        *list = nl;
        *cap = nc;
    }
    char* copy = KRT_STRDUP(value);
    if (!copy) {
        KrtError("project.krt: out of memory copying an entry");
        return -1;
    }
    (*list)[(*count)++] = copy;
    return *count;
}

static int append_glob_match(const char* directory, const char* filename, char*** list, int* count, int* cap) {
    char path[KRT_MAX_PATH];
    if (KrtPathJoin(path, sizeof(path), directory, filename) != 0) {
        KrtError("project.krt: matched source path is too long");
        return -1;
    }
    return krt_list_add(list, count, cap, path);
}

static int krt_glob_append(KrtProjEval* ev, const char* base_dir, const char* pattern, char*** list, int* count,
                           int* cap) {
    if (!pattern) {
        return *count;
    }
    if (!strchr(pattern, '*') && !strchr(pattern, '?')) {
        return krt_list_add(list, count, cap, pattern);
    }

    char dirbuf[KRT_MAX_PATH];
    const char* slash = strrchr(pattern, '/');
#if defined(_WIN32)
    const char* bslash = strrchr(pattern, '\\');
    if (!slash || (bslash && bslash > slash)) {
        slash = bslash;
    }
#endif
    const char* filepat;
    if (slash) {
        size_t dlen = (size_t)(slash - pattern);
        if (dlen >= sizeof(dirbuf)) {
            KrtError("project.krt: source directory is too long");
            return -1;
        }
        memcpy(dirbuf, pattern, dlen);
        dirbuf[dlen] = '\0';
        filepat = slash + 1;
    } else {
        dirbuf[0] = '\0';
        filepat = pattern;
    }

    char joined[KRT_MAX_PATH];
    const char* dirpath = base_dir && base_dir[0] ? base_dir : ".";
    if (dirbuf[0]) {
        if (KrtPathJoin(joined, sizeof(joined), dirpath, dirbuf) != 0) {
            KrtError("project.krt: source directory is too long");
            return -1;
        }
        dirpath = joined;
    }

#if defined(_WIN32)
    char full_pat[KRT_MAX_PATH];
    int length = snprintf(full_pat, sizeof(full_pat), "%s%c%s", dirpath, KRT_PATH_SEPARATOR, filepat);
    if (length < 0 || (size_t)length >= sizeof(full_pat)) {
        KrtError("project.krt: source pattern is too long");
        ev->has_error = true;
        return *count;
    }
    struct _finddata_t fd;
    intptr_t h = _findfirst(full_pat, &fd);
    if (h == -1) {
        if (errno != ENOENT || !KrtDirectoryExists(dirpath)) {
            KrtError("project.krt: cannot open source directory '%s'", dirpath);
            ev->has_error = true;
        }
        return *count;
    }
    do {
        if (strcmp(fd.name, ".") == 0 || strcmp(fd.name, "..") == 0) {
            continue;
        }
        if (append_glob_match(dirbuf, fd.name, list, count, cap) < 0) {
            _findclose(h);
            return -1;
        }
    } while (_findnext(h, &fd) == 0);
    _findclose(h);
#else
    DIR* d = opendir(dirpath);
    if (!d) {
        KrtError("project.krt: cannot open source directory '%s'", dirpath);
        ev->has_error = true;
        return *count;
    }
    struct dirent* e;
    while ((e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) {
            continue;
        }
        if (!krt_glob_match(filepat, e->d_name)) {
            continue;
        }
        if (append_glob_match(dirbuf, e->d_name, list, count, cap) < 0) {
            closedir(d);
            return -1;
        }
    }
    closedir(d);
#endif
    return *count;
}

static int krt_proj_add_sources(KrtProjEval* ev, char*** list, int* count, int* cap, const char* spec) {
    if (!spec) {
        return *count;
    }
    char* copy = KRT_STRDUP(spec);
    if (!copy) {
        KrtError("project.krt: out of memory expanding sources");
        return -1;
    }
    char* p = copy;
    while (*p) {
        if (*p == ',' || *p == ';') {
            *p = ' ';
        }
        p++;
    }
    char* save = NULL;
    char* tok = KRT_STRTOK_R(copy, " \t", &save);
    while (tok) {
        char* item = trim(tok);
        if (*item) {
            char* exp = krt_proj_expand(ev, item);
            if (!exp) {
                KrtError("project.krt: out of memory expanding entry");
                ev->has_error = true;
                KRT_FREE(copy);
                return -1;
            }
            if (krt_glob_append(ev, ev->cfg->base_dir, exp, list, count, cap) < 0) {
                KRT_FREE(exp);
                KRT_FREE(copy);
                return -1;
            }
            KRT_FREE(exp);
        }
        tok = KRT_STRTOK_R(NULL, " \t", &save);
    }
    KRT_FREE(copy);
    return *count;
}

static int krt_proj_add_libraries(KrtProjEval* ev, char*** list, int* count, int* cap, const char* spec) {
    if (!spec) {
        return *count;
    }
    char* copy = KRT_STRDUP(spec);
    if (!copy) {
        KrtError("project.krt: out of memory expanding libraries");
        return -1;
    }
    char* p = copy;
    while (*p) {
        if (*p == ',' || *p == ';') {
            *p = ' ';
        }
        p++;
    }
    char* save = NULL;
    char* tok = KRT_STRTOK_R(copy, " \t", &save);
    while (tok) {
        char* item = trim(tok);
        if (*item) {
            char* exp = krt_proj_expand(ev, item);
            if (!exp) {
                KrtError("project.krt: out of memory expanding entry");
                ev->has_error = true;
                KRT_FREE(copy);
                return -1;
            }
            if (krt_glob_append(ev, ev->cfg->base_dir, exp, list, count, cap) < 0) {
                KRT_FREE(exp);
                KRT_FREE(copy);
                return -1;
            }
            KRT_FREE(exp);
        }
        tok = KRT_STRTOK_R(NULL, " \t", &save);
    }
    KRT_FREE(copy);
    return *count;
}

static void krt_proj_eval_destroy(KrtProjEval* ev) {
    if (!ev) {
        return;
    }
    for (int i = 0; i < ev->var_count; i++) {
        KRT_FREE(ev->vars[i].name);
        KRT_FREE(ev->vars[i].value);
    }
    KRT_FREE(ev->vars);
    ev->vars = NULL;
    ev->var_count = 0;
    ev->var_cap = 0;
}

static const char* krt_proj_str_arg(KrtProjEval* ev, ASTNode* arg, char** out) {
    if (!arg) {
        return NULL;
    }
    if (arg->type == AST_STRING) {
        *out = krt_proj_expand(ev, arg->data.string_value);
        return *out;
    }
    if (arg->type == AST_IDENTIFIER) {
        char buf[512];
        const char* v = krt_proj_lookup(ev, arg->data.identifier_name, buf, sizeof(buf));
        if (!v) {
            return NULL;
        }
        *out = KRT_STRDUP(v);
        return *out;
    }
    return NULL;
}

static int krt_proj_eval_block(KrtProjEval* ev, ASTNode* b);

static int krt_proj_eval_condition(KrtProjEval* ev, ASTNode* cond) {
    if (!cond) {
        return 0;
    }
    if (cond->type == AST_IDENTIFIER) {
        char buf[64];
        const char* v = krt_proj_lookup(ev, cond->data.identifier_name, buf, sizeof(buf));
        if (!v) {
            KrtError("project.krt: unknown variable '%s' in condition", cond->data.identifier_name);
            ev->has_error = true;
            return 0;
        }
        return strcmp(v, "true") == 0 || strcmp(v, "1") == 0;
    }
    if (cond->type == AST_BOOLEAN) {
        return cond->data.boolean_value != 0;
    }
    if (cond->type != AST_BINARY_OPERATION) {
        KrtError("project.krt: unsupported condition expression");
        ev->has_error = true;
        return 0;
    }

    KrtTokenType op = cond->data.binary_op.operator;
    if (op == TOKEN_AND) {
        return krt_proj_eval_condition(ev, cond->data.binary_op.left) &&
               krt_proj_eval_condition(ev, cond->data.binary_op.right);
    }
    if (op == TOKEN_OR) {
        return krt_proj_eval_condition(ev, cond->data.binary_op.left) ||
               krt_proj_eval_condition(ev, cond->data.binary_op.right);
    }
    if (op != TOKEN_EQUAL && op != TOKEN_NOT_EQUAL && op != TOKEN_LESS && op != TOKEN_LESS_EQUAL &&
        op != TOKEN_GREATER && op != TOKEN_GREATER_EQUAL) {
        KrtError("project.krt: unsupported condition operator");
        ev->has_error = true;
        return 0;
    }

    ASTNode* l = cond->data.binary_op.left;
    ASTNode* r = cond->data.binary_op.right;
    char lbuf[512], rbuf[512];
    const char *lval = NULL, *rval = NULL;
    if (l && l->type == AST_IDENTIFIER) {
        lval = krt_proj_lookup(ev, l->data.identifier_name, lbuf, sizeof(lbuf));
    } else if (l && l->type == AST_STRING) {
        lval = l->data.string_value;
    }
    if (r && r->type == AST_IDENTIFIER) {
        rval = krt_proj_lookup(ev, r->data.identifier_name, rbuf, sizeof(rbuf));
    } else if (r && r->type == AST_STRING) {
        rval = r->data.string_value;
    }
    if (!lval || !rval) {
        KrtError("project.krt: condition compares an unknown variable");
        ev->has_error = true;
        return 0;
    }
    if (op == TOKEN_EQUAL || op == TOKEN_NOT_EQUAL) {
        int eq = strcmp(lval, rval) == 0;
        return op == TOKEN_EQUAL ? eq : !eq;
    }

    /* Ordered comparison: numeric when both sides parse as integers. */
    char* lend = NULL;
    char* rend = NULL;
    long long lnum = strtoll(lval, &lend, 10);
    long long rnum = strtoll(rval, &rend, 10);
    int numeric = lend != lval && rend != rval && *lend == '\0' && *rend == '\0';
    int cmp;
    if (numeric) {
        cmp = (lnum > rnum) - (lnum < rnum);
    } else {
        cmp = strcmp(lval, rval);
    }
    switch (op) {
    case TOKEN_LESS:
        return cmp < 0;
    case TOKEN_LESS_EQUAL:
        return cmp <= 0;
    case TOKEN_GREATER:
        return cmp > 0;
    default:
        return cmp >= 0;
    }
}

static int krt_proj_eval_call(KrtProjEval* ev, ASTNode* c) {
    if (!c || c->type != AST_CALL) {
        return 0;
    }
    const char* m = c->data.call.name;
    if (!m) {
        return 0;
    }

    if (strcmp(m, "CompileTogether") == 0 || strcmp(m, "compileTogether") == 0 || strcmp(m, "compile_together") == 0) {
        if (c->data.call.argument_count != 1) {
            KrtError("project.krt: CompileTogether requires one boolean argument");
            return -1;
        }
        ASTNode* value = c->data.call.arguments[0];
        if (value && value->type == AST_BOOLEAN) {
            ev->cfg->compile_together = value->data.boolean_value != 0;
            return 0;
        }
        char* alloc = NULL;
        const char* text = krt_proj_str_arg(ev, value, &alloc);
        if (!text || (strcmp(text, "true") != 0 && strcmp(text, "false") != 0)) {
            if (alloc) {
                KRT_FREE(alloc);
            }
            KrtError("project.krt: CompileTogether expects true or false");
            return -1;
        }
        ev->cfg->compile_together = strcmp(text, "true") == 0;
        if (alloc) {
            KRT_FREE(alloc);
        }
        return 0;
    }

    if (strcmp(m, "Name") == 0 || strcmp(m, "name") == 0) {
        if (c->data.call.argument_count >= 1) {
            char* alloc = NULL;
            const char* v = krt_proj_str_arg(ev, c->data.call.arguments[0], &alloc);
            if (v) {
                char* copy = KRT_STRDUP(v);
                if (!copy) {
                    KrtError("project.krt: out of memory setting project name");
                    ev->has_error = true;
                } else {
                    set_string(&ev->cfg->project_name, copy);
                }
            }
            if (alloc) {
                KRT_FREE(alloc);
            }
        }
        return 0;
    }
    if (strcmp(m, "Type") == 0 || strcmp(m, "type") == 0) {
        if (c->data.call.argument_count >= 1) {
            char* alloc = NULL;
            const char* v = krt_proj_str_arg(ev, c->data.call.arguments[0], &alloc);
            if (v) {
                if (!parse_project_type(v, &ev->cfg->type)) {
                    KrtError("project.krt: unknown project type '%s'", v);
                    ev->has_error = true;
                }
            }
            if (alloc) {
                KRT_FREE(alloc);
            }
        }
        return 0;
    }
    if (strcmp(m, "Output") == 0 || strcmp(m, "output") == 0) {
        if (c->data.call.argument_count >= 1) {
            char* alloc = NULL;
            const char* v = krt_proj_str_arg(ev, c->data.call.arguments[0], &alloc);
            if (v) {
                char* copy = KRT_STRDUP(v);
                if (!copy) {
                    KrtError("project.krt: out of memory setting output name");
                    ev->has_error = true;
                } else {
                    set_string(&ev->cfg->output_name, copy);
                }
            }
            if (alloc) {
                KRT_FREE(alloc);
            }
        }
        return 0;
    }
    if (strcmp(m, "Sources") == 0 || strcmp(m, "sources") == 0) {
        int cap = ev->cfg->source_count == 0 ? 0 : ev->cfg->source_count;
        for (int i = 0; i < c->data.call.argument_count; i++) {
            char* alloc = NULL;
            const char* v = krt_proj_str_arg(ev, c->data.call.arguments[i], &alloc);
            if (v && krt_proj_add_sources(ev, &ev->cfg->sources, &ev->cfg->source_count, &cap, v) < 0) {
                if (alloc) {
                    KRT_FREE(alloc);
                }
                return -1;
            }
            if (alloc) {
                KRT_FREE(alloc);
            }
        }
        return 0;
    }
    if (strcmp(m, "Libraries") == 0 || strcmp(m, "libraries") == 0 || strcmp(m, "Using") == 0 ||
        strcmp(m, "using") == 0) {
        int cap = ev->cfg->library_count == 0 ? 0 : ev->cfg->library_count;
        for (int i = 0; i < c->data.call.argument_count; i++) {
            char* alloc = NULL;
            const char* v = krt_proj_str_arg(ev, c->data.call.arguments[i], &alloc);
            if (v && krt_proj_add_libraries(ev, &ev->cfg->libraries, &ev->cfg->library_count, &cap, v) < 0) {
                if (alloc) {
                    KRT_FREE(alloc);
                }
                return -1;
            }
            if (alloc) {
                KRT_FREE(alloc);
            }
        }
        return 0;
    }
    return 0;
}

static int krt_proj_eval_stmt(KrtProjEval* ev, ASTNode* s) {
    if (!s) {
        return 0;
    }
    switch (s->type) {
    case AST_VARIABLE_DECLARATION: {
        const char* vname = s->data.variable_decl.name;
        ASTNode* value = s->data.variable_decl.value;
        char* alloc = NULL;
        const char* v = NULL;
        if (value && value->type == AST_STRING) {
            alloc = krt_proj_expand(ev, value->data.string_value);
            v = alloc;
        } else if (value && value->type == AST_NUMBER) {
            char numbuf[64];
            if (value->is_integer_literal) {
                KrtIntegerFormat(value->integer_value, true, numbuf);
            } else {
                snprintf(numbuf, sizeof(numbuf), "%.17g", value->data.number_value);
            }
            alloc = KRT_STRDUP(numbuf);
            v = alloc;
        } else if (value && value->type == AST_BOOLEAN) {
            alloc = KRT_STRDUP(value->data.boolean_value ? "true" : "false");
            v = alloc;
        } else if (value) {
            KrtError("project.krt: unsupported variable value type");
            ev->has_error = true;
        }
        if (vname) {
            krt_proj_set_var(ev, vname, v ? v : "");
        }
        if (alloc) {
            KRT_FREE(alloc);
        }
        return 0;
    }
    case AST_CALL:
        return krt_proj_eval_call(ev, s);
    case AST_IF_STATEMENT:
        if (krt_proj_eval_condition(ev, s->data.if_stmt.condition)) {
            return krt_proj_eval_block(ev, s->data.if_stmt.then_branch);
        } else if (s->data.if_stmt.else_branch) {
            return krt_proj_eval_stmt(ev, s->data.if_stmt.else_branch);
        }
        return 0;
    case AST_BLOCK:
        return krt_proj_eval_block(ev, s);
    default:
        return 0;
    }
}

static int krt_proj_eval_block(KrtProjEval* ev, ASTNode* b) {
    if (!b || b->type != AST_BLOCK) {
        return 0;
    }
    for (int i = 0; i < b->data.block.statement_count; i++) {
        if (krt_proj_eval_stmt(ev, b->data.block.statements[i]) != 0) {
            return -1;
        }
    }
    return 0;
}

static void krt_proj_collect_vars(KrtProjEval* ev, ASTNode* node) {
    if (!ev || !node) {
        return;
    }
    if (node->type == AST_VARIABLE_DECLARATION) {
        krt_proj_eval_stmt(ev, node);
        return;
    }
    if (node->type == AST_PROGRAM || node->type == AST_BLOCK) {
        for (int i = 0; i < node->data.block.statement_count; i++) {
            krt_proj_collect_vars(ev, node->data.block.statements[i]);
        }
        return;
    }
    if (node->type == AST_NAMESPACE_DECLARATION) {
        krt_proj_collect_vars(ev, node->data.namespace_decl.body);
    }
}

static void krt_proj_eval_top_level_vars(KrtProjEval* ev, ASTNode* ast) {
    krt_proj_collect_vars(ev, ast);
}

static ASTNode* krt_proj_find_configure(ASTNode* ast) {
    if (!ast) {
        return NULL;
    }
    if (ast->type == AST_PROGRAM) {
        for (int i = 0; i < ast->data.block.statement_count; i++) {
            ASTNode* f = krt_proj_find_configure(ast->data.block.statements[i]);
            if (f) {
                return f;
            }
        }
    } else if (ast->type == AST_NAMESPACE_DECLARATION) {
        return krt_proj_find_configure(ast->data.namespace_decl.body);
    } else if (ast->type == AST_FUNCTION_DECLARATION || ast->type == AST_STATIC_FUNCTION_DECLARATION) {
        const char* nm = (ast->type == AST_FUNCTION_DECLARATION) ? ast->data.function_decl.name
                                                                 : ast->data.static_function_decl.name;
        if (nm && strcmp(nm, "Configure") == 0) {
            return ast;
        }
    }
    return NULL;
}

KrtProjectKrtConfig* KrtProjectKrtLoad(const char* path) {
    if (!path) {
        return NULL;
    }

    FILE* fp = fopen(path, "r");
    if (!fp) {
        KrtError("project.krt: cannot open '%s': %s", path, strerror(errno));
        return NULL;
    }
    if (fseek(fp, 0, SEEK_END) != 0) {
        KrtError("project.krt: cannot seek '%s'", path);
        fclose(fp);
        return NULL;
    }
    long fsize = ftell(fp);
    if (fsize < 0 || fseek(fp, 0, SEEK_SET) != 0) {
        KrtError("project.krt: cannot determine size of '%s'", path);
        fclose(fp);
        return NULL;
    }

    char* source = (char*)KRT_MALLOC((size_t)fsize + 1);
    if (!source) {
        fclose(fp);
        return NULL;
    }
    size_t read = fread(source, 1, (size_t)fsize, fp);
    int read_failed = ferror(fp) != 0;
    fclose(fp);
    if (read != (size_t)fsize || read_failed) {
        KRT_FREE(source);
        KrtError("project.krt: failed to read '%s' (%zu/%ld bytes)", path, read, fsize);
        return NULL;
    }
    source[read] = '\0';

    KrtProjectKrtConfig* config = (KrtProjectKrtConfig*)KRT_CALLOC(1, sizeof(KrtProjectKrtConfig));
    if (!config) {
        KRT_FREE(source);
        return NULL;
    }
    config->type = KRT_PROJ_TYPE_CONSOLE;
    /* Project source files share a namespace by default, like C# projects. */
    config->compile_together = true;
    extract_base_dir(config, path);

    KrtProjEval ev;
    memset(&ev, 0, sizeof(ev));
    ev.cfg = config;

    Lexer* lexer = lexer_create(source);
    Parser* parser = lexer ? parser_create(lexer) : NULL;
    if (!parser) {
        if (lexer) {
            lexer_destroy(lexer);
        }
        KRT_FREE(source);
        KrtProjectKrtDestroy(config);
        KrtError("project.krt: 无法解析项目文件 '%s'", path);
        return NULL;
    }

    ASTNode* ast = parser_parse(parser);
    int lexer_errors = lexer->error_count;
    int parser_errors = parser->error_count;
    if (!ast || lexer_errors > 0 || parser_errors > 0) {
        parser_destroy(parser);
        lexer_destroy(lexer);
        KRT_FREE(source);
        KrtProjectKrtDestroy(config);
        KrtError("project.krt: 解析错误 '%s' (词法错误 %d 处, 语法错误 %d 处)", path, lexer_errors, parser_errors);
        return NULL;
    }
    ASTNode* configure = krt_proj_find_configure(ast);
    if (!configure) {
        parser_destroy(parser);
        lexer_destroy(lexer);
        KRT_FREE(source);
        KrtProjectKrtDestroy(config);
        KrtError("project.krt: 未找到 Configure 函数: %s", path);
        return NULL;
    }

    ASTNode* body = (configure->type == AST_FUNCTION_DECLARATION) ? configure->data.function_decl.body
                                                                  : configure->data.static_function_decl.body;

    krt_proj_eval_top_level_vars(&ev, ast);

    int rc = krt_proj_eval_block(&ev, body);
    int had_error = ev.has_error;

    krt_proj_eval_destroy(&ev);
    parser_destroy(parser);
    lexer_destroy(lexer);
    KRT_FREE(source);

    if (rc != 0 || had_error) {
        KrtProjectKrtDestroy(config);
        return NULL;
    }

    if (!config->project_name) {
        config->project_name = KRT_STRDUP("Untitled");
        if (!config->project_name) {
            KrtError("project.krt: out of memory setting default project name");
            KrtProjectKrtDestroy(config);
            return NULL;
        }
    }
    if (!config->output_name) {
        config->output_name = KRT_STRDUP(config->project_name ? config->project_name : "output");
        if (!config->output_name) {
            KrtError("project.krt: out of memory setting default output name");
            KrtProjectKrtDestroy(config);
            return NULL;
        }
    }

#if KRT_DEBUG_ENABLED
    fprintf(stderr, "[KrtProj.debug] name='%s' out='%s' type=%d\n", config->project_name, config->output_name,
            (int)config->type);
    for (int i = 0; i < config->source_count; i++) {
        fprintf(stderr, "[KrtProj.debug]   src[%d]=%s\n", i, config->sources[i]);
    }
    for (int i = 0; i < config->library_count; i++) {
        fprintf(stderr, "[KrtProj.debug]   lib[%d]=%s\n", i, config->libraries[i]);
    }
#endif

    return config;
}

void KrtProjectKrtDestroy(KrtProjectKrtConfig* config) {
    if (!config) {
        return;
    }
    set_string(&config->project_name, NULL);
    set_string(&config->output_name, NULL);
    set_string(&config->base_dir, NULL);
    for (int i = 0; i < config->source_count; i++) {
        if (config->sources[i]) {
            KRT_FREE(config->sources[i]);
        }
    }
    KRT_FREE(config->sources);
    for (int i = 0; i < config->library_count; i++) {
        if (config->libraries[i]) {
            KRT_FREE(config->libraries[i]);
        }
    }
    KRT_FREE(config->libraries);
    KRT_FREE(config);
}

static int write_krt_string_literal(FILE* fp, const char* text) {
    if (fputc('"', fp) == EOF) {
        return -1;
    }
    for (const unsigned char* p = (const unsigned char*)(text ? text : ""); *p; p++) {
        switch (*p) {
        case '"':
            if (fputs("\\\"", fp) == EOF) {
                return -1;
            }
            break;
        case '\\':
            if (fputs("\\\\", fp) == EOF) {
                return -1;
            }
            break;
        case '\n':
            if (fputs("\\n", fp) == EOF) {
                return -1;
            }
            break;
        case '\r':
            if (fputs("\\r", fp) == EOF) {
                return -1;
            }
            break;
        case '\t':
            if (fputs("\\t", fp) == EOF) {
                return -1;
            }
            break;
        default:
            if (fputc(*p, fp) == EOF) {
                return -1;
            }
            break;
        }
    }
    return fputc('"', fp) == EOF ? -1 : 0;
}

static int write_krt_call_arguments(FILE* fp, char* const* items, int count) {
    for (int i = 0; i < count; i++) {
        if (fprintf(fp, "        ") < 0 || write_krt_string_literal(fp, items[i] ? items[i] : "") != 0 ||
            fprintf(fp, "%s\n", i + 1 < count ? "," : "") < 0) {
            return -1;
        }
    }
    return 0;
}

int KrtProjectKrtSave(const KrtProjectKrtConfig* config, const char* path) {
    if (!config || !path) {
        return -1;
    }

    FILE* fp = fopen(path, "w");
    if (!fp) {
        KrtError("project.krt: cannot write '%s': %s", path, strerror(errno));
        return -1;
    }

    static const char* const type_names[] = {"console", "library", "web", "system"};
    int type_index = (int)config->type;
    if (type_index < KRT_PROJ_TYPE_CONSOLE || type_index > KRT_PROJ_TYPE_SYSTEM) {
        type_index = KRT_PROJ_TYPE_CONSOLE;
    }

    int ok = 1;
    ok &= fprintf(fp, "// Kairote Lang project file\n") >= 0;
    ok &= fprintf(fp, "function Configure(Project p) {\n") >= 0;
    ok &= fprintf(fp, "    p.Name(") >= 0;
    ok &= write_krt_string_literal(fp, config->project_name ? config->project_name : "Untitled") == 0;
    ok &= fprintf(fp, ");\n") >= 0;
    ok &= fprintf(fp, "    p.Type(") >= 0;
    ok &= write_krt_string_literal(fp, type_names[type_index]) == 0;
    ok &= fprintf(fp, ");\n") >= 0;
    ok &= fprintf(fp, "    p.CompileTogether(%s);\n", config->compile_together ? "true" : "false") >= 0;
    if (config->source_count > 0) {
        ok &= fprintf(fp, "    p.Sources(\n") >= 0;
        ok &= write_krt_call_arguments(fp, config->sources, config->source_count) == 0;
        ok &= fprintf(fp, "    );\n") >= 0;
    }
    if (config->library_count > 0) {
        ok &= fprintf(fp, "    p.Libraries(\n") >= 0;
        ok &= write_krt_call_arguments(fp, config->libraries, config->library_count) == 0;
        ok &= fprintf(fp, "    );\n") >= 0;
    }
    ok &= fprintf(fp, "    p.Output(") >= 0;
    ok &= write_krt_string_literal(fp, config->output_name ? config->output_name : "output") == 0;
    ok &= fprintf(fp, ");\n") >= 0;
    ok &= fprintf(fp, "}\n") >= 0;

    if (fclose(fp) != 0) {
        ok = 0;
    }
    if (!ok) {
        KrtError("project.krt: cannot write '%s': %s", path, strerror(errno));
        return -1;
    }
    return 0;
}

static int krt_proj_join_path(char* out, size_t out_size, const char* base, const char* part) {
    int written;
    if (base && base[0] != '\0') {
        written = snprintf(out, out_size, "%s%c%s", base, KRT_PATH_SEPARATOR, part);
    } else {
        written = snprintf(out, out_size, "%s", part);
    }
    if (written < 0 || (size_t)written >= out_size) {
        KrtError("project.krt: path is too long");
        return 0;
    }
    return 1;
}

char* KrtProjectKrtResolveProjectFile(const char* base_dir) {
    char path[KRT_MAX_PATH];
    if (!krt_proj_join_path(path, sizeof(path), base_dir, "project.krt")) {
        return NULL;
    }
    if (KrtPathExists(path)) {
        return KRT_STRDUP(path);
    }
    return NULL;
}

static int probe_flat(const char* base, const char* prefix, const char* lib_name, char* out, size_t out_size) {
    size_t lib_len = strlen(lib_name);
    const char* suffix = (lib_len >= 4 && strcmp(lib_name + lib_len - 4, ".kro") == 0) ? "" : ".kro";
    char filename[KRT_MAX_PATH];
    int written = snprintf(filename, sizeof(filename), "%s%s", lib_name, suffix);
    if (written < 0 || (size_t)written >= sizeof(filename)) {
        KrtError("project.krt: library path is too long");
        return 0;
    }
    char relative[KRT_MAX_PATH];
    if (prefix && prefix[0] != '\0') {
        if (!krt_proj_join_path(relative, sizeof(relative), prefix, filename)) {
            return 0;
        }
    } else {
        KRT_STRNCPY(relative, filename, sizeof(relative));
    }
    if (!krt_proj_join_path(out, out_size, base, relative)) {
        return 0;
    }
    return KrtPathExists(out);
}

char* KrtProjectKrtFindLibrary(const char* base_dir, const char* lib_name) {
    if (!lib_name || lib_name[0] == '\0') {
        return NULL;
    }

    char out[KRT_MAX_PATH];

    if (!krt_proj_join_path(out, sizeof(out), NULL, lib_name)) {
        return NULL;
    }
    if (KrtPathExists(out)) {
        return KRT_STRDUP(out);
    }
    if (base_dir && base_dir[0] != '\0') {
        if (!krt_proj_join_path(out, sizeof(out), base_dir, lib_name)) {
            return NULL;
        }
        if (KrtPathExists(out)) {
            return KRT_STRDUP(out);
        }
    }

    if (probe_flat(base_dir, NULL, lib_name, out, sizeof(out))) {
        return KRT_STRDUP(out);
    }
    if (probe_flat(base_dir, "libs", lib_name, out, sizeof(out))) {
        return KRT_STRDUP(out);
    }
    if (probe_flat(base_dir, "libs" KRT_PATH_SEPARATOR_STR "System", lib_name, out, sizeof(out))) {
        return KRT_STRDUP(out);
    }

    if (probe_flat(".", NULL, lib_name, out, sizeof(out))) {
        return KRT_STRDUP(out);
    }
    if (probe_flat(".", "libs", lib_name, out, sizeof(out))) {
        return KRT_STRDUP(out);
    }
    if (probe_flat(".", "libs" KRT_PATH_SEPARATOR_STR "System", lib_name, out, sizeof(out))) {
        return KRT_STRDUP(out);
    }

    char exe_dir[KRT_MAX_PATH];
    if (KrtGetExecutableDirectory(exe_dir, sizeof(exe_dir)) == 0) {
        if (probe_flat(exe_dir, ".." KRT_PATH_SEPARATOR_STR "libs" KRT_PATH_SEPARATOR_STR "System", lib_name, out,
                       sizeof(out))) {
            return KRT_STRDUP(out);
        }
        if (probe_flat(exe_dir, "libs" KRT_PATH_SEPARATOR_STR "System", lib_name, out, sizeof(out))) {
            return KRT_STRDUP(out);
        }
        if (probe_flat(exe_dir, ".." KRT_PATH_SEPARATOR_STR "libs", lib_name, out, sizeof(out))) {
            return KRT_STRDUP(out);
        }
    }

    return NULL;
}
