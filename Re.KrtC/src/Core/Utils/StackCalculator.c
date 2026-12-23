#include "StackCalculator.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include "KrtCommon.h"
#include "../Memory/Size.h"

static KrtStackAnalyzer* g_stack_analyzer = NULL;

static size_t align_stack_size(size_t size) {
    size_t aligned;
    if (!KrtSizeAlign(size, KRT_STACK_ALIGNMENT, &aligned)) {
        return SIZE_MAX;
    }
    return aligned < KRT_MIN_STACK_SIZE ? KRT_MIN_STACK_SIZE : aligned;
}

#ifdef _WIN32
static INIT_ONCE g_stack_analyzer_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK initialize_global_stack_analyzer(PINIT_ONCE once, PVOID parameter, PVOID* context) {
    (void)once;
    (void)parameter;
    (void)context;
    g_stack_analyzer = KrtStackAnalyzerInit();
    return TRUE;
}
#else
static pthread_once_t g_stack_analyzer_once = PTHREAD_ONCE_INIT;

static void initialize_global_stack_analyzer(void) {
    g_stack_analyzer = KrtStackAnalyzerInit();
}
#endif

KrtStackAnalyzer* KrtStackAnalyzerInit(void) {
    KrtStackAnalyzer* analyzer = KRT_MALLOC(sizeof(KrtStackAnalyzer));
    if (!analyzer) {
        KrtError("Failed to allocate stack analyzer");
        return NULL;
    }

    analyzer->frame_capacity = 16;
    analyzer->frames = KRT_MALLOC(sizeof(KrtStackFrame) * analyzer->frame_capacity);
    if (!analyzer->frames) {
        KrtError("Failed to allocate stack frames");
        KRT_FREE(analyzer);
        return NULL;
    }

    analyzer->frame_count = 0;
    analyzer->current_depth = 0;
    analyzer->max_depth = 0;

    return analyzer;
}

void KrtStackAnalyzerDestroy(KrtStackAnalyzer* analyzer) {
    if (!analyzer) {
        return;
    }

    for (size_t i = 0; i < analyzer->frame_count; i++) {
        KrtStackFrame* frame = &analyzer->frames[i];
        if (frame->usages) {
            KRT_FREE(frame->usages);
        }
    }

    if (analyzer->frames) {
        KRT_FREE(analyzer->frames);
    }

    KRT_FREE(analyzer);
}

KrtStackFrame* KrtStackAnalyzerBeginFunction(KrtStackAnalyzer* analyzer, const char* function_name) {
    if (!analyzer || !function_name) {
        KrtError("Invalid parameters for stack analyzer begin function");
        return NULL;
    }

    if (analyzer->current_depth >= KRT_MAX_STACK_DEPTH) {
        KrtError("Maximum stack analysis depth exceeded");
        return NULL;
    }

    if (analyzer->frame_count >= analyzer->frame_capacity) {
        if (analyzer->frame_capacity > SIZE_MAX / 2 / sizeof(KrtStackFrame)) {
            KrtError("Failed to expand stack frames array");
            return NULL;
        }
        size_t new_capacity = analyzer->frame_capacity * 2;
        KrtStackFrame* new_frames = KRT_REALLOC(analyzer->frames, sizeof(KrtStackFrame) * new_capacity);
        if (!new_frames) {
            KrtError("Failed to expand stack frames array");
            return NULL;
        }
        analyzer->frames = new_frames;
        analyzer->frame_capacity = new_capacity;
    }

    KrtStackUsage* usages = KRT_MALLOC(sizeof(KrtStackUsage) * 16);
    if (!usages) {
        KrtError("Failed to allocate stack usage array");
        return NULL;
    }

    KrtStackFrame* frame = &analyzer->frames[analyzer->frame_count++];
    frame->total_size = 0;
    frame->used_size = 0;
    frame->max_usage = 0;
    frame->usage_count = 0;
    frame->usage_capacity = 16;
    frame->usages = usages;

    analyzer->current_depth++;
    if (analyzer->current_depth > analyzer->max_depth) {
        analyzer->max_depth = analyzer->current_depth;
    }
    return frame;
}

void KrtStackAnalyzerEndFunction(KrtStackAnalyzer* analyzer) {
    if (!analyzer || analyzer->current_depth == 0) {
        KrtError("Invalid stack analyzer state for end function");
        return;
    }
    analyzer->current_depth--;
}

void KrtStackFrameAddUsage(KrtStackFrame* frame, size_t size, KrtStackUsageType type, const char* description,
                           const char* file, int line) {
    if (!frame || size == 0) {
        KrtError("Invalid parameters for stack frame add usage");
        return;
    }

    if (size > SIZE_MAX - frame->used_size) {
        KrtError("Stack usage overflow");
        return;
    }

    if (frame->usage_count >= frame->usage_capacity) {
        if (frame->usage_capacity > SIZE_MAX / 2 / sizeof(KrtStackUsage)) {
            KrtError("Failed to expand stack usage array");
            return;
        }
        size_t new_capacity = frame->usage_capacity * 2;
        KrtStackUsage* new_usages = KRT_REALLOC(frame->usages, sizeof(KrtStackUsage) * new_capacity);
        if (!new_usages) {
            KrtError("Failed to expand stack usage array");
            return;
        }
        frame->usages = new_usages;
        frame->usage_capacity = new_capacity;
    }

    KrtStackUsage* usage = &frame->usages[frame->usage_count++];
    usage->offset = frame->used_size;
    usage->size = size;
    usage->type = type;
    usage->description = description ? description : "unknown";
    usage->file = file ? file : "unknown";
    usage->line = line;

    frame->used_size += size;
    if (frame->used_size > frame->max_usage) {
        frame->max_usage = frame->used_size;
    }
}

void KrtStackFrameOptimizeLayout(KrtStackFrame* frame) {
    if (!frame) {
        return;
    }

    frame->total_size = align_stack_size(frame->used_size);
}

size_t KrtStackFrameGetTotalSize(const KrtStackFrame* frame) {
    if (!frame) {
        return KRT_MIN_STACK_SIZE;
    }

    if (frame->total_size == 0) {
        return align_stack_size(frame->used_size);
    }

    return frame->total_size;
}

void KrtStackFrameGenerateReport(const KrtStackFrame* frame) {
    if (!frame) {
        return;
    }

    size_t total_size = KrtStackFrameGetTotalSize(frame);
    fprintf(stderr, "[KrtStack] frame total=%zu used=%zu max_usage=%zu usages=%zu\n", total_size, frame->used_size,
            frame->max_usage, frame->usage_count);
    for (size_t i = 0; i < frame->usage_count && frame->usages; i++) {
        const KrtStackUsage* usage = &frame->usages[i];
        fprintf(stderr, "[KrtStack]   offset=%zu size=%zu type=%d at %s:%d (%s)\n", usage->offset, usage->size,
                (int)usage->type, usage->file ? usage->file : "unknown", usage->line,
                usage->description ? usage->description : "unknown");
    }
}

int KrtStackFrameCheckOverflow(const KrtStackFrame* frame, size_t stack_limit) {
    if (!frame) {
        return 0;
    }

    size_t required_size = KrtStackFrameGetTotalSize(frame);

    if (required_size > stack_limit) {
        return 1;
    }

    return 0;
}

size_t KrtCalculateDynamicStackSize(const char* ir_code) {

    if (!ir_code) {
        return KRT_MIN_STACK_SIZE;
    }

    size_t instruction_count = 0;
    const char* ptr = ir_code;
    while (*ptr) {
        if (*ptr == '\n') {
            instruction_count++;
        }
        ptr++;
    }

    size_t base_size = KRT_MIN_STACK_SIZE;
    size_t dynamic_size;
    if (!KrtSizeMultiply(instruction_count / 10, 64, &dynamic_size) || dynamic_size > SIZE_MAX - base_size) {
        return SIZE_MAX;
    }

    size_t total_size = base_size + dynamic_size;
    return align_stack_size(total_size);
}

size_t KrtPredictStackUsage(const char* function_signature, size_t param_count, size_t local_var_count) {
    (void)function_signature;

    size_t base_size = 16;
    size_t param_size = 0;
    if (param_count > 6 && !KrtSizeMultiply(param_count - 6, 8, &param_size)) {
        return SIZE_MAX;
    }
    size_t local_size;
    if (!KrtSizeMultiply(local_var_count, 8, &local_size)) {
        return SIZE_MAX;
    }
    size_t register_size = 5 * 8;

    if (param_size > SIZE_MAX - base_size || local_size > SIZE_MAX - base_size - param_size ||
        register_size > SIZE_MAX - base_size - param_size - local_size) {
        return SIZE_MAX;
    }
    size_t total_size = base_size + param_size + local_size + register_size;

    if (total_size < KRT_MIN_STACK_SIZE) {
        total_size = KRT_MIN_STACK_SIZE;
    }

    return align_stack_size(total_size);
}

KrtStackAnalyzer* KrtGetGlobalStackAnalyzer(void) {
#ifdef _WIN32
    InitOnceExecuteOnce(&g_stack_analyzer_once, initialize_global_stack_analyzer, NULL, NULL);
#else
    pthread_once(&g_stack_analyzer_once, initialize_global_stack_analyzer);
#endif
    return g_stack_analyzer;
}

void KrtCleanupGlobalStackAnalyzer(void) {
    if (g_stack_analyzer) {
        KrtStackAnalyzerDestroy(g_stack_analyzer);
        g_stack_analyzer = NULL;
    }
}
