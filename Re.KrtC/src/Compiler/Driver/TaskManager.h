#ifndef KRT_TASK_MANAGER_H
#define KRT_TASK_MANAGER_H

#include <stddef.h>

typedef enum {
    KRT_TASK_RESULT_EXECUTED = 0,
    KRT_TASK_RESULT_UP_TO_DATE,
    KRT_TASK_RESULT_SKIPPED,
    KRT_TASK_RESULT_FAILED
} KrtTaskResult;

typedef struct {
    int executed;
    int up_to_date;
    int skipped;
    int failed;
} KrtTaskStats;

typedef struct {
    KrtTaskStats stats;
    double total_duration;
    int failed;
} KrtBuildSummary;

/** @brief Record a task result, update stats and print its status line; stage and stats must be non-NULL. */
void KrtTaskReport(const char* stage, const char* file, KrtTaskResult result, double duration, KrtTaskStats* stats);
/** @brief Reset the global build summary and active task line state. */
void KrtBuildSummaryReset(void);
/** @brief Print the accumulated build summary; no-op when no tasks were recorded. */
void KrtPrintBuildSummary(void);
/** @brief Set the total build duration shown in the summary. */
void KrtBuildSummarySetDuration(double duration);
/** @brief Set the failed flag shown in the summary. */
void KrtBuildSummarySetFailed(int failed);
/** @brief Return the process-wide task statistics table. */
KrtTaskStats* KrtGetGlobalTaskStats(void);

#endif
