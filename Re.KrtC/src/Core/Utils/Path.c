#include "KrtCommon.h"
#include <sys/stat.h>
#include <errno.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#include <windows.h>
#include <direct.h>
#define mkdir _mkdir
#else
#include <time.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#endif

#ifndef KRT_MAX_PATH
#define KRT_MAX_PATH 1024
#endif

double KrtTimeNowSeconds(void) {
    return KrtGetTime();
}

int KrtPathExists(const char* path) {
    struct stat st;
    if (!path) {
        return 0;
    }
    return stat(path, &st) == 0;
}

int KrtCreateDirectory(const char* path) {
    if (!path || path[0] == '\0') {
        return -1;
    }

#ifdef _WIN32
    return _mkdir(path) == 0 ? 0 : -1;
#else
    return mkdir(path, 0755) == 0 ? 0 : -1;
#endif
}

int KrtPathGetFilename(const char* path, char* filename, size_t size) {
    if (!path || !filename || size == 0) {
        return -1;
    }

    size_t end = strlen(path);
    while (end > 0 && (path[end - 1] == '/' || path[end - 1] == '\\')) {
        end--;
    }
    if (end == 0 || (end == 2 && path[1] == ':')) {
        filename[0] = '\0';
        return -1;
    }

    size_t start = end;
    while (start > 0 && path[start - 1] != '/' && path[start - 1] != '\\') {
        start--;
    }

    size_t len = end - start;
    if (len >= size) {
        filename[0] = '\0';
        KrtError("File name is too long: %s", path);
        return -1;
    }

    memcpy(filename, path + start, len);
    filename[len] = '\0';
    return 0;
}

char* KrtGetDirectory(const char* path) {
    if (!path || path[0] == '\0') {
        return KRT_STRDUP(".");
    }

    const char* last = NULL;
    for (const char* p = path; *p; p++) {
        if (*p == '/' || *p == '\\') {
            last = p;
        }
    }

    if (!last) {
        return KRT_STRDUP(".");
    }

    size_t len = (size_t)(last - path);
    bool root = (len == 0) || (len == 2 && path[1] == ':');
    if (root) {
        len++;
    }
    char* dir = (char*)KRT_MALLOC(len + 1);
    if (!dir) {
        return NULL;
    }
    memcpy(dir, path, len);
    dir[len] = '\0';
    return dir;
}

int KrtGetExecutableDirectory(char* result, size_t size) {
    if (!result || size == 0) {
        return -1;
    }

#ifdef _WIN32
    char path[MAX_PATH];
    DWORD len = GetModuleFileNameA(NULL, path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH - 1) {
        KrtError("Cannot resolve the executable path");
        return -1;
    }

    char* last_slash = NULL;
    for (char* p = path; *p; p++) {
        if (*p == '\\' || *p == '/') {
            last_slash = p;
        }
    }

    if (last_slash) {
        if (last_slash == path) {
            path[1] = '\0';
        } else if (last_slash == path + 2 && path[1] == ':') {
            last_slash[1] = '\0';
        } else {
            *last_slash = '\0';
        }
    }

    if (strlen(path) >= size) {
        return -1;
    }
    strcpy(result, path);
    return 0;
#else
#ifdef __APPLE__
    char executable[PATH_MAX], path[PATH_MAX];
    uint32_t length = sizeof(executable);
    if (_NSGetExecutablePath(executable, &length) != 0 || !realpath(executable, path)) {
        KrtError("Cannot resolve the executable path");
        return -1;
    }
#else
    char path[1024];
    ssize_t len = readlink("/proc/self/exe", path, sizeof(path) - 1);
    if (len <= 0 || (size_t)len >= sizeof(path) - 1) {
        KrtError("Cannot resolve the executable path");
        return -1;
    }
    path[len] = '\0';
#endif

    char* last_slash = strrchr(path, '/');
    if (last_slash) {
        if (last_slash == path) {
            path[1] = '\0';
        } else {
            *last_slash = '\0';
        }
    }

    if (strlen(path) >= size) {
        return -1;
    }
    strcpy(result, path);
    return 0;
#endif
}

int KrtPathRemoveExtension(const char* path, char* result, size_t size) {
    if (!path || !result || size == 0) {
        return -1;
    }

    const char* basename = path;
    for (const char* p = path; *p; p++) {
        if (*p == '/' || *p == '\\') {
            basename = p + 1;
        }
    }

    const char* dot = NULL;
    for (const char* p = basename; *p; p++) {
        if (*p == '.') {
            dot = p;
        }
    }

    if (dot && dot > basename && strcmp(basename, "..") != 0) {
        size_t len = dot - path;
        if (len >= size) {
            return -1;
        }

        for (size_t i = 0; i < len && path[i]; i++) {
            result[i] = path[i];
        }
        result[len] = '\0';
    } else {

        size_t len = 0;
        for (const char* p = path; *p; p++) {
            len++;
        }
        if (len >= size) {
            return -1;
        }
        KRT_STRCPY_S(result, size, path);
    }

    return 0;
}

int KrtPathJoin(char* result, size_t size, const char* path1, const char* path2) {
    if (!result || !path1 || !path2 || size == 0) {
        return -1;
    }

    size_t len1 = strlen(path1);
    size_t len2 = strlen(path2);
    if (len1 > 0 && (path1[len1 - 1] == '/' || path1[len1 - 1] == '\\') && len2 > 0 &&
        (path2[0] == '/' || path2[0] == '\\')) {
        path2++;
        len2--;
    }
    bool need_separator = len1 > 0 && path1[len1 - 1] != '/' && path1[len1 - 1] != '\\' && len2 > 0 &&
                          path2[0] != '/' && path2[0] != '\\';
    size_t separator_len = need_separator ? 1 : 0;
    if (len1 > size - 1 || separator_len > size - 1 - len1 || len2 > size - 1 - len1 - separator_len) {
        return -1;
    }

    memcpy(result, path1, len1);
    size_t offset = len1;
    if (need_separator) {
        result[offset++] = KRT_PATH_SEPARATOR;
    }
    memcpy(result + offset, path2, len2);
    result[offset + len2] = '\0';
    return 0;
}

char* KrtGetCurrentDirectory(void) {
    char* result = KRT_MALLOC(KRT_MAX_PATH);
    if (!result) {
        return NULL;
    }

#ifdef _WIN32
    if (_getcwd(result, KRT_MAX_PATH) == NULL) {
        KRT_FREE(result);
        return NULL;
    }
#else
    if (getcwd(result, KRT_MAX_PATH) == NULL) {
        KRT_FREE(result);
        return NULL;
    }
#endif
    return result;
}

int KrtEnsureDirectoryRecursive(const char* path) {
    if (!path || path[0] == '\0') {
        return -1;
    }

    char temp[KRT_MAX_PATH];
    size_t len = 0;
    for (const char* p = path; *p; p++) {
        len++;
    }
    if (len >= sizeof(temp)) {
        KrtError("Directory path is too long: %s", path);
        return -1;
    }

    KRT_STRCPY_S(temp, sizeof(temp), path);

#ifdef _WIN32

    /* Only "C:/..." is drive-absolute; "C:foo" is drive-relative. */
    if (len > 2 && temp[1] == ':' && (temp[2] == '/' || temp[2] == '\\')) {
        char* p = temp + 3;

        while (*p) {
            char* slash = NULL;
            for (const char* q = p; *q; q++) {
                if (*q == '/' || *q == '\\') {
                    slash = (char*)q;
                    break;
                }
            }
            if (!slash) {
                break;
            }

            char saved_separator = *slash;
            *slash = '\0';

            size_t temp_len = 0;
            for (const char* t = temp; *t; t++) {
                temp_len++;
            }
            if (temp_len > 0 && !KrtPathExists(temp)) {
#ifdef _WIN32
                if (mkdir(temp) != 0 && errno != EEXIST) {
                    return -1;
                }
#else
                if (mkdir(temp, 0755) != 0 && errno != EEXIST) {
                    return -1;
                }
#endif
            }
            *slash = saved_separator;
            p = slash + 1;
        }

        size_t temp_len = 0;
        for (const char* t = temp; *t; t++) {
            temp_len++;
        }
        if (temp_len > 0 && !KrtPathExists(temp)) {
#ifdef _WIN32
            return mkdir(temp) == 0 || errno == EEXIST ? 0 : -1;
#else
            return mkdir(temp, 0755) == 0 || errno == EEXIST ? 0 : -1;
#endif
        }
        return 0;
    }
#endif

    char* p = temp;
    if (*p == '/' || *p == '\\') {
        p++;
    }

    while (*p) {
        char* slash = NULL;
        for (const char* q = p; *q; q++) {
            if (*q == '/' || *q == '\\') {
                slash = (char*)q;
                break;
            }
        }
        if (!slash) {
            break;
        }

        char saved_separator = *slash;
        *slash = '\0';

        size_t temp_len = 0;
        for (const char* t = temp; *t; t++) {
            temp_len++;
        }
        if (temp_len > 0 && !KrtPathExists(temp)) {
#ifdef _WIN32
            if (mkdir(temp) != 0 && errno != EEXIST) {
                return -1;
            }
#else
            if (mkdir(temp, 0755) != 0 && errno != EEXIST) {
                return -1;
            }
#endif
        }
        *slash = saved_separator;
        p = slash + 1;
    }

    size_t temp_len = 0;
    for (const char* t = temp; *t; t++) {
        temp_len++;
    }
    if (temp_len > 0 && !KrtPathExists(temp)) {
#ifdef _WIN32
        return mkdir(temp) == 0 || errno == EEXIST ? 0 : -1;
#else
        return mkdir(temp, 0755) == 0 || errno == EEXIST ? 0 : -1;
#endif
    }

    return 0;
}
