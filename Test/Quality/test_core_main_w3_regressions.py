"""Regressions for the W3 Re.KrtC Core and Main low-severity fixes."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
CC = os.environ.get("CC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
SOURCE = ROOT / "Re.KrtC/src"
COMPILER = Path(os.environ.get("KRTC", ROOT / "Re.KrtC/build/KrtC")).resolve()
if "KRTC" not in os.environ and not COMPILER.is_file():
    COMPILER = (ROOT / "build/Re.KrtC/KrtC").resolve()


def compile_for_compiler():
    includes = [SOURCE, SOURCE / "Core", SOURCE / "Tools", ROOT / "Re.KrtC/Shared", ROOT / "Re.KrtC/StubInclude"]
    return [CC, "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", *["-I" + str(path) for path in includes]]


def compile_sources(self, sources, text=None, extra=None):
    self.assertTrue(CC, "A C compiler is required")
    sources = [SOURCE / name for name in sources]
    with tempfile.TemporaryDirectory(prefix="kairote-core-w3-") as directory:
        work = Path(directory)
        if text is not None:
            harness = work / "Harness.c"
            harness.write_text(text)
            sources = [harness, *sources]
        binary = work / "Harness"
        command = compile_for_compiler() + [str(path) for path in sources]
        if extra:
            command += extra
        command += ["-lm", "-lpthread", "-ldl", "-o", str(binary)]
        build = subprocess.run(command, capture_output=True, text=True, timeout=120)
        self.assertEqual(build.returncode, 0, build.stderr)
        return subprocess.run([str(binary)], capture_output=True, text=True, timeout=60)


def extend_to_length(path, target):
    while len(str(path)) < target:
        remaining = target - len(str(path))
        if remaining >= 3:
            name = "d" * min(200, remaining - 1)
        elif remaining == 2:
            name = "d"
        else:
            return None
        path = path / name
        try:
            path.mkdir()
        except OSError:
            return None
    return path


class CoreMainW3Regressions(unittest.TestCase):
    def test_accelerator_hash_string_uses_unsigned_bytes(self):
        result = compile_sources(
            self,
            ["Accelerator.c"],
            r'''
#include "Accelerator.h"
#include <assert.h>

int main(void) {
    assert(accelerator_hash_string(NULL) == 0);
    assert(accelerator_hash_string("") == 5381);
    assert(accelerator_hash_string("a") == 5381u * 33u + (unsigned char)'a');
    assert(accelerator_hash_string("\x80") == 5381u * 33u + 0x80u);
    assert(accelerator_hash_string("\xFF") == 5381u * 33u + 0xFFu);
    return 0;
}
''')
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_bounds_and_buffer_check_semantics(self):
        result = compile_sources(
            self,
            ["Core/Memory/Allocator.c"],
            r'''
#include "Core/Memory/Allocator.h"
#include <assert.h>
#include <stdint.h>

int main(void) {
    char buffer[8] = {0};
    assert(KrtBoundsCheck(buffer, 0, 4, 8));
    assert(KrtBoundsCheck(buffer, 1, 4, 8));
    assert(!KrtBoundsCheck(buffer, 2, 4, 8));
    assert(KrtBoundsCheck(buffer, 0, 8, 8));
    assert(!KrtBoundsCheck(buffer, 0, 9, 8));
    assert(!KrtBoundsCheck(buffer, SIZE_MAX / 2 + 1, 2, 8));
    assert(!KrtBoundsCheck(NULL, 0, 4, 8));
    assert(!KrtBoundsCheck(buffer, 0, 0, 8));

    assert(KrtBufferCheck(buffer, 8, 0, 8));
    assert(KrtBufferCheck(buffer, 0, 0, 0));
    assert(!KrtBufferCheck(buffer, 9, 0, 8));
    assert(!KrtBufferCheck(NULL, 0, 0, 8));
    assert(KrtBufferCheck(buffer, 8, 8, 16));
    assert(!KrtBufferCheck(buffer, 8, 9, 16));
    return 0;
}
''')
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_realloc_zero_size_and_canary_overflow_report(self):
        result = compile_sources(
            self,
            ["Core/Memory/Allocator.c"],
            r'''
#include "Core/Utils/KrtCommon.h"
#include <assert.h>
#include <stdint.h>

int main(void) {
    void* ptr = KRT_SAFE_MALLOC(16);
    assert(ptr);
    void* zeroed = KRT_SAFE_REALLOC(ptr, 0);
    assert(zeroed != NULL);
    assert(KrtMemoryPtrIsValid(zeroed));
    KRT_SAFE_FREE(zeroed);

    void* fresh = KRT_SAFE_REALLOC(NULL, 0);
    assert(fresh != NULL);
    assert(KrtMemoryPtrIsValid(fresh));
    KRT_SAFE_FREE(fresh);

    g_krt_memory_error_flag = 0;
    assert(KRT_SAFE_MALLOC(SIZE_MAX) == NULL);
    assert(g_krt_memory_error_flag != 0);
    KrtMemorySafetyCleanup();
    return 0;
}
''')
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_arena_shared_creation_initializes_mutex(self):
        result = compile_sources(
            self,
            ["Core/Memory/Arena.c", "Core/Memory/Allocator.c"],
            r'''
#include "Core/Memory/Arena.h"
#include <assert.h>
#include <pthread.h>

static void* worker(void* argument) {
    KrtArena* arena = argument;
    for (int i = 0; i < 2000; i++) {
        assert(KrtArenaAlloc(arena, (size_t)(i % 31) + 1));
    }
    return NULL;
}

int main(void) {
    KrtArena* arena = KrtArenaCreateShared(0);
    assert(arena && arena->has_mutex);
    assert(arena->block_size == KRT_ARENA_DEFAULT_BLOCK_SIZE);
    pthread_t threads[4];
    for (int i = 0; i < 4; i++) {
        assert(pthread_create(&threads[i], NULL, worker, arena) == 0);
    }
    for (int i = 0; i < 4; i++) {
        assert(pthread_join(threads[i], NULL) == 0);
    }
    assert(arena->allocation_count == 8000);
    KrtArenaDestroy(arena);

    KrtArena* local = KrtArenaCreateLocal(128);
    assert(local && !local->has_mutex && local->block_size == 128);
    KrtArenaDestroy(local);
    assert(KrtMemoryGetBlockCount() == 0);
    KrtMemorySafetyCleanup();
    return 0;
}
''')
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_debug_macro_consistency_and_portable_breakpoint(self):
        harness = r'''
#include "Core/Utils/KrtCommon.h"
#if KRT_DEBUG_ENABLED != EXPECTED_DEBUG
#error "KRT_DEBUG_ENABLED mismatch"
#endif
int main(void) {
    return 0;
}
'''
        for flags, expected in (([], 0), (["-DDEBUG"], 1), (["-DKRT_DEBUG"], 1)):
            with self.subTest(flags=flags):
                result = compile_sources(self, [], harness, extra=flags + [f"-DEXPECTED_DEBUG={expected}"])
                self.assertEqual(result.returncode, 0, result.stderr)
        result = compile_sources(self, ["Core/Memory/Allocator.c"], "int main(void) { return 0; }", extra=["-DKRT_DEBUG=1"])
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_integer_normalize_clamps_bits_above_128(self):
        result = compile_sources(
            self,
            [],
            r'''
#include "Core/Utils/Integer.h"
#include <assert.h>

int main(void) {
    KrtUInt128 high = ((KrtUInt128)1 << 127) | 5;
    assert(KrtIntegerNormalize(high, 200, true) == high);
    assert(KrtIntegerNormalize(high, 200, false) == high);
    assert(KrtIntegerNormalize((KrtUInt128)0x80, 8, false) == (~(KrtUInt128)0xFF | 0x80));
    assert(KrtIntegerNormalize((KrtUInt128)0x80, 8, true) == 0x80);
    assert(KrtIntegerNormalize((KrtUInt128)0x1FF, 8, true) == 0xFF);
    assert(KrtIntegerNormalize((KrtUInt128)0x1234, 0, true) == 0x1234);
    assert(KrtIntegerNormalize((KrtUInt128)0x1234, -5, true) == 0x1234);
    return 0;
}
''',
            extra=["-fsanitize=undefined"])
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_krtstring_macro_truncation_edges(self):
        result = compile_sources(
            self,
            ["Core/Memory/Allocator.c"],
            r'''
#include "Core/Utils/KrtCommon.h"
#include <assert.h>
#include <string.h>

int main(int argc, char** argv) {
    (void)argv;
    const char* null_src = argc > 1 ? "x" : NULL;
    char full[4] = "abc";
    g_krt_memory_error_flag = 0;
    KRT_STRCAT_S(full, sizeof(full), "");
    assert(g_krt_memory_error_flag == 0);
    assert(strcmp(full, "abc") == 0);
    KRT_STRCAT_S(full, sizeof(full), "x");
    assert(g_krt_memory_error_flag != 0);
    assert(strcmp(full, "abc") == 0);

    char dest[8] = "hello";
    KRT_STRCPY_S(dest, sizeof(dest), null_src);
    assert(dest[0] == '\0');
    char* null_dest = argc > 1 ? dest : NULL;
    size_t zero_size = argc > 1 ? 8 : 0;
    KRT_STRCPY_S(null_dest, 8, "x");
    KRT_STRCPY_S(dest, zero_size, "x");
    KRT_STRCAT_S(null_dest, 8, "x");
    KrtMemorySafetyCleanup();
    return 0;
}
''')
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_krtstring_safe_helpers_edge_cases(self):
        result = compile_sources(
            self,
            ["Core/Utils/KrtString.c", "Core/Memory/Allocator.c"],
            r'''
#include "Core/Utils/KrtString.h"
#include <assert.h>
#include <string.h>

int main(void) {
    char buffer[8] = "abc";
    assert(KrtStrlcpy(NULL, "hello", 0) == 5);
    assert(KrtStrlcpy(buffer, "hello", 0) == 5);
    assert(strcmp(buffer, "abc") == 0);
    assert(KrtStrlcpy(buffer, "hello", sizeof(buffer)) == 5);
    assert(strcmp(buffer, "hello") == 0);
    assert(KrtStrlcpy(buffer, NULL, sizeof(buffer)) == 0);
    assert(buffer[0] == '\0');

    assert(KrtStrlcat(buffer, "abc", 0) == 3);
    assert(KrtStrlcat(buffer, "abc", sizeof(buffer)) == 3);
    assert(strcmp(buffer, "abc") == 0);
    assert(KrtStrlcat(buffer, "defgh", 5) == 8);
    assert(strcmp(buffer, "abcd") == 0);
    assert(KrtStrlcat(buffer, NULL, sizeof(buffer)) == 4);

    const char* parts[] = {"b", NULL, "cd"};
    assert(KrtCalculateConcatenatedSize(NULL, NULL, 0) == 0);
    assert(KrtCalculateConcatenatedSize("a", NULL, 1) == 0);
    assert(KrtCalculateConcatenatedSize("a", parts, -1) == 0);
    assert(KrtCalculateConcatenatedSize("a", parts, 3) == 5);

    char full[4] = "abc";
    assert(KrtStrcatSafe(full, sizeof(full), "") == full);
    assert(strcmp(full, "abc") == 0);
    assert(KrtStrcatSafe(full, sizeof(full), "x") == full);
    assert(strcmp(full, "abc") == 0);
    assert(KrtSprintfSafe(buffer, sizeof(buffer), "%s", "1234567890") == 10);
    return 0;
}
''')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("[KRT_WARNING] String truncation in strcat_safe", result.stderr)
        self.assertIn("[KRT_WARNING] String truncation in sprintf_safe", result.stderr)

    def test_leak_detector_init_guard_and_report_format(self):
        result = compile_sources(
            self,
            ["Core/Memory/LeakDetector.c", "Core/Memory/Allocator.c"],
            r'''
#include "Core/Utils/KrtCommon.h"
#include <assert.h>

int main(void) {
    KrtMemoryLeakDetectorInit();
    assert(g_memory_leak_detector.enabled);
    MemoryAllocationInfo* first = g_memory_leak_detector.allocations;
    size_t blocks = KrtMemoryGetBlockCount();
    KrtMemoryLeakDetectorInit();
    assert(g_memory_leak_detector.allocations == first);
    assert(KrtMemoryGetBlockCount() == blocks);

    void* leaked = KRT_MALLOC_LEAK(100);
    assert(leaked);
    KrtReportMemoryLeaks();
    KrtMemoryLeakDetectorCleanup();
    assert(!g_memory_leak_detector.enabled && g_memory_leak_detector.allocations == NULL);
    KrtMemorySafetyCleanup();
    return 0;
}
''',
            extra=["-DKRT_LEAK_DETECTION_ENABLED=1"])
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("[KrtError] Memory leak report: blk=1, bytes=100, alloc=100, free=0\n", result.stderr)
        self.assertNotIn("Memory leak report: blk=1, bytes=100, alloc=100, free=0\n\n", result.stderr)
        self.assertNotIn("[LEAK]", result.stderr)

    def test_leak_detector_thread_safety(self):
        result = compile_sources(
            self,
            ["Core/Memory/LeakDetector.c", "Core/Memory/Allocator.c"],
            r'''
#include "Core/Utils/KrtCommon.h"
#include <assert.h>
#include <pthread.h>

static void* worker(void* argument) {
    (void)argument;
    for (int i = 0; i < 500; i++) {
        void* ptr = KRT_MALLOC_LEAK(16);
        assert(ptr);
        KRT_FREE_LEAK(ptr);
    }
    return NULL;
}

int main(void) {
    KrtMemoryLeakDetectorInit();
    pthread_t threads[4];
    for (int i = 0; i < 4; i++) {
        assert(pthread_create(&threads[i], NULL, worker, NULL) == 0);
    }
    for (int i = 0; i < 4; i++) {
        assert(pthread_join(threads[i], NULL) == 0);
    }
    size_t current = 1, peak = 0, allocations = 0, leaks = 1;
    KrtGetMemoryStats(&current, &peak, &allocations, &leaks);
    assert(current == 0 && leaks == 0 && allocations == 2000);
    assert(peak >= 16 && peak <= 64);
    KrtMemoryLeakDetectorCleanup();
    KrtMemorySafetyCleanup();
    return 0;
}
''',
            extra=["-DKRT_LEAK_DETECTION_ENABLED=1"])
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_logger_duplicate_and_null_stream(self):
        result = compile_sources(
            self,
            ["Core/Utils/Logger.c", "Core/Memory/Allocator.c"],
            r'''
#include "Core/Utils/Logger.h"
#include "Core/Memory/Allocator.h"
#include <assert.h>

int main(void) {
    assert(KrtPrintf("printf %d\n", 1) > 0);
    assert(KrtPrintFormat("format %d\n", 2) > 0);
    assert(KrtFprintf(NULL, "null stream %d\n", 3) > 0);
    assert(KrtFprintf(stdout, "stdout %d\n", 4) > 0);
    assert(KrtPrintf(NULL) == -1);
    assert(KrtPrintFormat(NULL) == -1);
    assert(KrtFprintf(stdout, NULL) == -1);
    KrtMemorySafetyCleanup();
    return 0;
}
''')
        self.assertEqual(result.returncode, 0, result.stderr)
        for line in ("printf 1", "format 2", "null stream 3", "stdout 4"):
            self.assertIn(line, result.stdout)

    def test_path_root_and_join_edge_cases(self):
        result = compile_sources(
            self,
            ["Core/Utils/Path.c", "Core/Utils/KrtTime.c", "Core/Memory/Allocator.c"],
            r'''
#include "Core/Utils/KrtCommon.h"
#include "Core/Utils/Path.h"
#include <assert.h>
#include <string.h>

static void expect_dir(const char* input, const char* expected) {
    char* dir = KrtGetDirectory(input);
    assert(dir && strcmp(dir, expected) == 0);
    KRT_FREE(dir);
}

int main(void) {
    expect_dir("", ".");
    expect_dir("foo", ".");
    expect_dir("/foo", "/");
    expect_dir("\\foo", "\\");
    expect_dir("C:/foo", "C:/");
    expect_dir("C:\\foo", "C:\\");
    expect_dir("C:/", "C:/");
    expect_dir("C:\\", "C:\\");
    expect_dir("a/b/c", "a/b");

    char filename[32];
    assert(KrtPathGetFilename("/foo/bar/", filename, sizeof(filename)) == 0);
    assert(strcmp(filename, "bar") == 0);
    assert(KrtPathGetFilename("foo", filename, sizeof(filename)) == 0 && strcmp(filename, "foo") == 0);
    assert(KrtPathGetFilename("/", filename, sizeof(filename)) != 0);
    assert(KrtPathGetFilename("C:\\", filename, sizeof(filename)) != 0);

    char joined[16];
    assert(KrtPathJoin(joined, 4, "a", "b") == 0 && strcmp(joined, "a/b") == 0);
    assert(KrtPathJoin(joined, 3, "a", "b") != 0);
    assert(KrtPathJoin(joined, 4, "a/", "b") == 0 && strcmp(joined, "a/b") == 0);
    assert(KrtPathJoin(joined, 4, "a", "/b") == 0 && strcmp(joined, "a/b") == 0);
    assert(KrtPathJoin(joined, 4, "a/", "/b") == 0 && strcmp(joined, "a/b") == 0);
    assert(KrtPathJoin(joined, 1, "", "") == 0 && joined[0] == '\0');
    assert(KrtPathJoin(joined, 1, "a", "") != 0);
    assert(KrtPathJoin(joined, 16, "abcdefghijklmnop", "x") != 0);

    char exe_dir[1024];
    assert(KrtGetExecutableDirectory(exe_dir, sizeof(exe_dir)) == 0);
    assert(exe_dir[0] != '\0');
    return 0;
}
''')
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_platform_macros_time_and_file_exists(self):
        result = compile_sources(
            self,
            [],
            r'''
#include "Core/Platform/Platform.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#if !defined(KRT_PLATFORM_WINDOWS) || !defined(KRT_PLATFORM_LINUX) || !defined(KRT_PLATFORM_MACOS)
#error "platform macros must all be defined"
#endif
#if KRT_PLATFORM_WINDOWS + KRT_PLATFORM_LINUX + KRT_PLATFORM_MACOS != 1
#error "exactly one platform must be active"
#endif
#if defined(__APPLE__)
#if KRT_PLATFORM_MACOS != 1 || KRT_PLATFORM_WINDOWS != 0 || KRT_PLATFORM_LINUX != 0
#error "macOS platform macros wrong"
#endif
#endif

int main(void) {
#if defined(__APPLE__)
    assert(strcmp(KRT_ASM_FORMAT, "macho64") == 0);
#elif defined(__linux__)
    assert(strcmp(KRT_ASM_FORMAT, "elf64") == 0);
#endif
    unsigned long long first = KrtTimeUs();
    unsigned long long first_ms = KrtTimeMs();
    KrtSleepMs(1050);
    unsigned long long second = KrtTimeUs();
    unsigned long long second_ms = KrtTimeMs();
    assert(second > first);
    assert(second - first >= 1000000ULL);
    assert(second - first < 5000000ULL);
    assert(second_ms >= first_ms);
    assert(second_ms - first_ms >= 1000ULL);

    char path[64];
    snprintf(path, sizeof(path), "/tmp/krt_file_exists_%ld", (long)getpid());
    FILE* file = fopen(path, "w");
    assert(file);
    fclose(file);
    assert(KrtFileExists(path));
    assert(!KrtFileExists("/tmp"));
    assert(!KrtFileExists("/"));
    assert(!KrtFileExists("/tmp/krt_missing_file_probe"));
    remove(path);
    return 0;
}
''')
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_stack_calculator_overflow_and_portability(self):
        source = (SOURCE / "Core/Utils/StackCalculator.c").read_text()
        self.assertNotIn("__attribute__((unused))", source)
        result = compile_sources(
            self,
            ["Core/Utils/StackCalculator.c", "Core/Memory/Allocator.c"],
            r'''
#include "Core/Utils/KrtCommon.h"
#include "Core/Utils/StackCalculator.h"
#include <assert.h>
#include <stdint.h>

int main(void) {
    assert(KrtPredictStackUsage(NULL, 6, 10) >= 128);
    assert(KrtPredictStackUsage("f", 10, 10) > KrtPredictStackUsage("f", 6, 10));
    assert(KrtPredictStackUsage("f", SIZE_MAX, 1) == SIZE_MAX);
    assert(KrtPredictStackUsage("f", 1, SIZE_MAX) == SIZE_MAX);
    assert(KrtCalculateDynamicStackSize(NULL) == KRT_MIN_STACK_SIZE);
    assert(KrtCalculateDynamicStackSize("a\nb\nc\n") >= KRT_MIN_STACK_SIZE);

    KrtStackAnalyzer* analyzer = KrtStackAnalyzerInit();
    assert(analyzer);
    KrtStackFrame* frame = KrtStackAnalyzerBeginFunction(analyzer, "f");
    assert(frame);
    KrtStackFrameAddUsage(frame, SIZE_MAX, KRT_STACK_TYPE_LOCAL_VAR, "huge", "f.krt", 1);
    assert(frame->used_size == SIZE_MAX);
    KrtStackFrameAddUsage(frame, 1, KRT_STACK_TYPE_LOCAL_VAR, "overflow", "f.krt", 2);
    assert(frame->used_size == SIZE_MAX && frame->usage_count == 1);
    KrtStackFrameOptimizeLayout(frame);
    assert(frame->total_size == SIZE_MAX);
    assert(KrtStackFrameGetTotalSize(frame) == SIZE_MAX);
    KrtStackAnalyzerDestroy(analyzer);
    KrtMemorySafetyCleanup();
    return 0;
}
''')
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_thread_pool_shutdown_and_tail_insertion(self):
        result = compile_sources(
            self,
            ["Core/Platform/ThreadPool.c", "Core/Memory/Allocator.c", "Core/Memory/LeakDetector.c"],
            r'''
#include "Core/Platform/ThreadPool.h"
#include <assert.h>
#include <stdatomic.h>

static atomic_int completed;

static void count_task(void* argument) {
    (void)argument;
    atomic_fetch_add(&completed, 1);
}

int main(void) {
    ThreadPool* pool = thread_pool_create(2);
    assert(pool);
    for (int i = 0; i < 2000; i++) {
        thread_pool_submit(pool, count_task, NULL);
    }
    thread_pool_wait(pool);
    assert(atomic_load(&completed) == 2000);

    pthread_mutex_lock(&pool->queue_mutex);
    pool->shutdown = 1;
    pthread_mutex_unlock(&pool->queue_mutex);
    size_t blocks = KrtMemoryGetBlockCount();
    thread_pool_submit(pool, count_task, NULL);
    assert(pool->task_queue == NULL && pool->task_tail == NULL);
    assert(KrtMemoryGetBlockCount() == blocks);

    thread_pool_destroy(pool);
    KrtMemorySafetyCleanup();
    return 0;
}
''')
        self.assertEqual(result.returncode, 0, result.stderr)


@unittest.skipUnless(COMPILER.is_file(), "build KrtC first")
class CoreMainW3CliRegressions(unittest.TestCase):
    def run_compiler(self, *arguments, cwd, expected=None):
        result = subprocess.run([str(COMPILER), *map(str, arguments)], cwd=cwd, capture_output=True, text=True,
                                timeout=60)
        if expected is not None:
            self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
        return result

    def test_cli_argument_parsing_edge_cases(self):
        with tempfile.TemporaryDirectory(prefix="kairote-cli-w3-") as directory:
            work = Path(directory)
            source = work / "Main.krt"
            source.write_text("int main(){return 0;}\n")

            result = self.run_compiler("--bogus", cwd=work)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("未知选项: --bogus", result.stdout + result.stderr)

            result = self.run_compiler("-x", cwd=work)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("未知选项: -x", result.stdout + result.stderr)

            for value in ("abc", "12x", "0", "-1", "99999999999999999999"):
                with self.subTest(threads=value):
                    result = self.run_compiler("--threads", value, cwd=work)
                    self.assertNotEqual(result.returncode, 0)
                    self.assertIn("线程数必须为正整数", result.stdout + result.stderr)

            result = self.run_compiler("-O4", cwd=work)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("-O0", result.stdout + result.stderr)

            binary = work / "Program"
            result = self.run_compiler("--threads", "2", "build", str(source), "output", str(binary), cwd=work)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertTrue(binary.exists())

            too_many = [f"f{i}.krt" for i in range(33)]
            result = self.run_compiler(*too_many, cwd=work)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("Too many input files (max 32)", result.stdout + result.stderr)

            result = self.run_compiler(*too_many[:32], "build", "extra.krt", cwd=work)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("Too many input files (max 32)", result.stdout + result.stderr)

    def test_new_system_empty_name_falls_back_to_type_name(self):
        with tempfile.TemporaryDirectory(prefix="kairote-new-w3-") as directory:
            work = Path(directory)
            result = self.run_compiler("new", "system", "", cwd=work)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertTrue((work / "system" / "project.krt").is_file())
            self.assertTrue((work / "system" / "kernel.krt").is_file())

    def test_project_output_path_truncation_is_reported(self):
        with tempfile.TemporaryDirectory(prefix="kairote-out-w3-") as directory:
            work = Path(directory)
            (work / "Main.krt").write_text("int32 main() { return 0; }\n")
            (work / "project.krt").write_text(
                "function Configure(Project p) {\n"
                '    p.Name("OutDemo");\n'
                '    p.Type("console");\n'
                '    p.Sources("Main.krt");\n'
                "    p.CompileTogether(false);\n"
                '    p.Output("Program");\n'
                "}\n"
            )
            long_output = str(work / ("x" * 1100))
            result = self.run_compiler("build", "project.krt", "-o", long_output, cwd=work)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("项目输出路径过长", result.stdout + result.stderr)

            (work / "project.krt").write_text(
                "function Configure(Project p) {\n"
                '    p.Name("OutDemo");\n'
                '    p.Type("console");\n'
                '    p.Sources("Main.krt");\n'
                "    p.CompileTogether(true);\n"
                f'    p.Output("{"y" * 1100}");\n'
                "}\n"
            )
            result = self.run_compiler("build", "project.krt", cwd=work)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("项目输出文件名过长", result.stdout + result.stderr)

    def test_compile_together_aggregate_path_truncation_is_reported(self):
        with tempfile.TemporaryDirectory(prefix="kairote-agg-w3-") as directory:
            base = Path(directory)
            root = extend_to_length(base, 990)
            if root is None:
                self.skipTest("filesystem does not allow long paths")
            (root / "Main.krt").write_text("int32 main() { return 0; }\n")
            (root / "project.krt").write_text(
                "function Configure(Project p) {\n"
                '    p.Name("AggDemo");\n'
                '    p.Type("console");\n'
                '    p.Sources("Main.krt");\n'
                "    p.CompileTogether(true);\n"
                '    p.Output("Program");\n'
                "}\n"
            )
            result = self.run_compiler("build", str(root / "project.krt"), cwd=base)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("合并项目源码路径过长", result.stdout + result.stderr)

    def test_remove_directory_recursive_skips_truncated_entries(self):
        with tempfile.TemporaryDirectory(prefix="kairote-clean-w3-") as directory:
            base = Path(directory)
            root = extend_to_length(base, 985)
            if root is None:
                self.skipTest("filesystem does not allow long paths")
            obj = root / "obj"
            obj.mkdir()
            deep = extend_to_length(obj, 1022)
            if deep is None:
                self.skipTest("filesystem does not allow long paths")
            try:
                (deep / "x").write_text("keep")
            except OSError:
                self.skipTest("filesystem does not allow paths beyond KRT_MAX_PATH")
            result = self.run_compiler("clean", str(root), cwd=base)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("Directory entry path is too long", result.stdout + result.stderr)
            self.assertTrue((deep / "x").exists())


if __name__ == "__main__":
    unittest.main()
