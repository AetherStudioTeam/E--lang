#include "ArkLink/Context.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ARK_CONTEXT_ERROR_SIZE 512
#define ARK_CONTEXT_REGISTRY_SIZE 64

typedef struct ArkLinkContext {
    ArkLinkTarget target;
    void* backend_data;
    char error[ARK_CONTEXT_ERROR_SIZE];
} ArkLinkContext;

static ArkLinkContext* context_registry[ARK_CONTEXT_REGISTRY_SIZE];

static int context_is_registered(const ArkLinkContext* ctx) {
    for (size_t i = 0; i < ARK_CONTEXT_REGISTRY_SIZE; i++) {
        if (context_registry[i] == ctx) {
            return 1;
        }
    }
    return 0;
}

ArkLinkContext* ark_context_create(ArkLinkTarget target) {
    ArkLinkContext* ctx = (ArkLinkContext*)calloc(1, sizeof(ArkLinkContext));
    if (!ctx) {
        return NULL;
    }

    ctx->target = target;
    for (size_t i = 0; i < ARK_CONTEXT_REGISTRY_SIZE; i++) {
        if (!context_registry[i]) {
            context_registry[i] = ctx;
            break;
        }
    }
    return ctx;
}

void ark_context_destroy(ArkLinkContext* ctx) {
    if (!ctx) {
        return;
    }
    for (size_t i = 0; i < ARK_CONTEXT_REGISTRY_SIZE; i++) {
        if (context_registry[i] == ctx) {
            context_registry[i] = NULL;
            break;
        }
    }
    free(ctx);
}

void ark_context_set_error(ArkLinkContext* ctx, const char* message) {
    if (!ctx || !context_is_registered(ctx)) {
        return;
    }
    if (!message) {
        ctx->error[0] = 0;
        return;
    }
    snprintf(ctx->error, sizeof(ctx->error), "%s", message);
}

const char* ark_context_error(const ArkLinkContext* ctx) {
    if (!ctx || !context_is_registered(ctx)) {
        return "";
    }
    return ctx->error;
}
