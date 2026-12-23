"""Regression tests for thread_pool_create failure cleanup without lost wakeups."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
CC = os.environ.get("CC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")

HARNESS = r'''
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static atomic_int create_calls;
static int fail_at_create = 0;
static atomic_int worker_wait_entered;

static int test_pthread_create(pthread_t* thread, const pthread_attr_t* attr, void* (*start)(void*), void* arg);
static int test_pthread_cond_wait(pthread_cond_t* cond, pthread_mutex_t* mutex);

#define pthread_create test_pthread_create
#define pthread_cond_wait test_pthread_cond_wait
#include "Core/Platform/ThreadPool.c"
#undef pthread_create
#undef pthread_cond_wait

static int test_pthread_create(pthread_t* thread, const pthread_attr_t* attr, void* (*start)(void*), void* arg) {
    int call = atomic_fetch_add(&create_calls, 1) + 1;
    if (fail_at_create > 0 && call >= fail_at_create) {
        for (int i = 0; i < 2000 && !atomic_load(&worker_wait_entered); i++) {
            struct timespec tick = {0, 1000000};
            nanosleep(&tick, NULL);
        }
        return EAGAIN;
    }
    return pthread_create(thread, attr, start, arg);
}

static int test_pthread_cond_wait(pthread_cond_t* cond, pthread_mutex_t* mutex) {
    if (fail_at_create > 0 && atomic_fetch_add(&worker_wait_entered, 1) == 0) {
        struct timespec pause = {0, 100 * 1000 * 1000};
        nanosleep(&pause, NULL);
    }
    return pthread_cond_wait(cond, mutex);
}

static atomic_int completed;

static void count_task(void* arg) {
    (void)arg;
    atomic_fetch_add(&completed, 1);
}

int main(void) {
    fail_at_create = 2;
    atomic_store(&create_calls, 0);
    atomic_store(&worker_wait_entered, 0);
    ThreadPool* pool = thread_pool_create(2);
    if (pool != NULL) {
        fprintf(stderr, "thread_pool_create should fail\n");
        return 1;
    }
    if (atomic_load(&create_calls) != 2) {
        fprintf(stderr, "unexpected create call count\n");
        return 2;
    }

    fail_at_create = 0;
    atomic_store(&create_calls, 0);
    atomic_store(&worker_wait_entered, 0);
    atomic_store(&completed, 0);
    pool = thread_pool_create(2);
    if (!pool) {
        fprintf(stderr, "thread_pool_create failed\n");
        return 3;
    }
    for (int i = 0; i < 8; i++) {
        thread_pool_submit(pool, count_task, NULL);
    }
    thread_pool_wait(pool);
    if (atomic_load(&completed) != 8 || thread_pool_get_active_tasks(pool) != 0) {
        fprintf(stderr, "tasks did not complete\n");
        return 4;
    }
    thread_pool_destroy(pool);
    puts("thread pool ok");
    return 0;
}
'''


@unittest.skipUnless(CC, "requires a host C compiler")
class ThreadPoolTests(unittest.TestCase):
    def test_creation_failure_wakes_workers_and_pool_still_works(self):
        with tempfile.TemporaryDirectory(prefix="krt-thread-pool-") as directory:
            work = Path(directory)
            harness = work / "harness.c"
            harness.write_text(HARNESS)
            binary = work / "thread_pool_test"
            command = [
                CC, "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
                "-I" + str(ROOT / "Re.KrtC/src"), str(harness),
                str(ROOT / "Re.KrtC/src/Core/Memory/Allocator.c"),
                str(ROOT / "Re.KrtC/src/Core/Memory/LeakDetector.c"),
                "-pthread", "-o", str(binary),
            ]
            compiled = subprocess.run(command, capture_output=True, text=True, timeout=120)
            self.assertEqual(compiled.returncode, 0, compiled.stdout + compiled.stderr)
            result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=15)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("thread pool ok", result.stdout)


if __name__ == "__main__":
    unittest.main()
