"""Regressions for the Re.KrtC Core and Main fixes."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
CC = os.environ.get("CC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
SOURCE = ROOT / "Re.KrtC/src"


def compile_for_compiler():
    includes = [SOURCE, SOURCE / "Core", SOURCE / "Tools", ROOT / "Re.KrtC/Shared", ROOT / "Re.KrtC/StubInclude"]
    return [CC, "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", *["-I" + str(path) for path in includes]]


def compile_sources(self, sources, text=None, extra=None):
    self.assertTrue(CC, "A C compiler is required")
    sources = [SOURCE / name for name in sources]
    with tempfile.TemporaryDirectory(prefix="kairote-core-") as directory:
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


class CoreMainRegressions(unittest.TestCase):
    def test_encode_utf8_validation(self):
        result = compile_sources(
            self,
            ["Accelerator.c"],
            r'''
#include "Accelerator.h"
#include <assert.h>

int main(void) {
    char buffer[8];

    assert(encode_utf8(NULL, 'A', 8) == 0);
    assert(encode_utf8(buffer, -1, 8) == 0);
    assert(encode_utf8(buffer, 0x110000, 8) == 0);
    assert(encode_utf8(buffer, 0xD800, 8) == 0);
    assert(encode_utf8(buffer, 0xDFFF, 8) == 0);
    assert(encode_utf8(buffer, 'A', 0) == 0);
    assert(encode_utf8(buffer, 'A', 1) == 1 && buffer[0] == 'A');
    assert(encode_utf8(buffer, 0x7FF, 8) == 2);
    assert((unsigned char)buffer[0] == 0xDF && (unsigned char)buffer[1] == 0xBF);
    assert(encode_utf8(buffer, 0x800, 8) == 3);
    assert(encode_utf8(buffer, 0x10000, 3) == 0);
    assert(encode_utf8(buffer, 0x10FFFF, 8) == 4);
    assert((unsigned char)buffer[0] == 0xF4 && (unsigned char)buffer[1] == 0x8F);
    assert((unsigned char)buffer[2] == 0xBF && (unsigned char)buffer[3] == 0xBF);
    return 0;
}
''')
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_strncpy_macro_semantics(self):
        result = compile_sources(
            self,
            [],
            r'''
#include "Core/Utils/KrtCommon.h"
#include <assert.h>
#include <string.h>

int main(void) {
    char buffer[8];

    memset(buffer, 'x', sizeof(buffer));
    KRT_STRNCPY(buffer, "abcdefghij", sizeof(buffer));
    assert(strcmp(buffer, "abcdefg") == 0);

    KRT_STRNCPY(buffer, "abcdefghij", 7);
    assert(strcmp(buffer, "abcdefg") == 0);

    KRT_STRNCPY(buffer, "abcdefghij", 3);
    assert(strcmp(buffer, "abc") == 0);

    memset(buffer, 'x', sizeof(buffer));
    KRT_STRNCPY(buffer, "abcdefghij", 0);
    assert(buffer[0] == 'x');

    KRT_STRNCPY_SAFE(buffer, "1234567890");
    assert(strcmp(buffer, "1234567") == 0);
    return 0;
}
''')
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_krt_string_declarations_and_warning_format(self):
        result = compile_sources(
            self,
            ["Core/Utils/KrtString.c"],
            r'''
#include "Core/Utils/KrtString.h"
#include <assert.h>
#include <string.h>

int main(void) {
    char buffer[8];
    char small[6];
    assert(KrtStrcpySafe(buffer, sizeof(buffer), "abc") == buffer);
    assert(strcmp(buffer, "abc") == 0);
    assert(KrtStrcpySafe(NULL, sizeof(buffer), "abc") == NULL);
    assert(KrtStrcatSafe(buffer, sizeof(buffer), "def") == buffer);
    assert(strcmp(buffer, "abcdef") == 0);
    assert(KrtStrcatSafe(NULL, sizeof(buffer), "abc") == NULL);

    assert(KrtStrcpySafe(small, sizeof(small), "abc") == small);
    assert(KrtStrcatSafe(small, sizeof(small), "defgh") == small);
    assert(strcmp(small, "abcde") == 0);

    assert(KrtStrcpySafe(buffer, sizeof(buffer), "1234567890") == buffer);
    assert(strcmp(buffer, "1234567") == 0);
    assert(KrtSprintfSafe(buffer, sizeof(buffer), "%s", "1234567890") == 10);
    return 0;
}
''')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("[KRT_WARNING] String truncation in strcpy_safe", result.stderr)
        self.assertIn("[KRT_WARNING] String truncation in strcat_safe", result.stderr)
        self.assertIn("[KRT_WARNING] String truncation in sprintf_safe", result.stderr)
        self.assertNotIn("SAFE_STRING_WARNING", result.stderr)

    def test_path_extension_dotfiles_and_time_sources(self):
        result = compile_sources(
            self,
            ["Core/Utils/Path.c", "Core/Utils/KrtTime.c", "Core/Memory/Allocator.c"],
            r'''
#include "Core/Utils/KrtCommon.h"
#include <assert.h>
#include <string.h>

static void expect_path(const char* input, const char* expected) {
    char output[64];
    assert(KrtPathRemoveExtension(input, output, sizeof(output)) == 0);
    assert(strcmp(output, expected) == 0);
}

int main(void) {
    expect_path(".bashrc", ".bashrc");
    expect_path("dir/.hidden", "dir/.hidden");
    expect_path(".", ".");
    expect_path("..", "..");
    expect_path("dir/..", "dir/..");
    expect_path("dir/.hidden.txt", "dir/.hidden");
    expect_path("a.b.c", "a.b");
    expect_path("dir/file.c", "dir/file");
    expect_path("plain", "plain");

    double first = KrtGetTime();
    double second = KrtTimeNowSeconds();
    assert(first > 0.0);
    assert(second > 0.0);
    assert(second >= first);
    assert(second - first < 1.0);
    return 0;
}
''')
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_atomic_macros_match_cross_platform_semantics(self):
        result = compile_sources(
            self,
            [],
            r'''
#include "Core/Platform/Platform.h"
#include <assert.h>

int main(void) {
    int value = 10;
    assert(KrtAtomicAdd(&value, 5) == 10);
    assert(value == 15);
    assert(KrtAtomicCmpXchg(&value, 15, 20) == 15);
    assert(value == 20);
    assert(KrtAtomicCmpXchg(&value, 15, 99) == 20);
    assert(value == 20);
    assert(KrtAtomicInc(&value) == 21);
    assert(KrtAtomicDec(&value) == 20);
    assert(KrtAtomicXchg(&value, 7) == 20);
    assert(value == 7);
    return 0;
}
''')
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_allocator_realloc_and_concurrent_lifecycle(self):
        result = compile_sources(
            self,
            ["Core/Memory/Allocator.c"],
            r'''
#include "Core/Memory/Allocator.h"
#include <assert.h>
#include <pthread.h>
#include <string.h>

static void* worker(void* argument) {
    (void)argument;
    for (int i = 0; i < 1000; i++) {
        char* ptr = (char*)KRT_SAFE_MALLOC((size_t)(i % 64) + 1);
        assert(ptr);
        ptr[0] = (char)i;
        char* grown = (char*)KRT_SAFE_REALLOC(ptr, (size_t)(i % 32) + 33);
        assert(grown && grown[0] == (char)i);
        assert(KrtMemoryPtrIsValid(grown));
        KRT_SAFE_FREE(grown);
    }
    return NULL;
}

int main(void) {
    char* ptr = (char*)KRT_SAFE_MALLOC(16);
    assert(ptr && KrtMemoryPtrIsValid(ptr));
    memcpy(ptr, "hello", 6);
    char* grown = (char*)KRT_SAFE_REALLOC(ptr, 64);
    assert(grown && grown != ptr && KrtMemoryPtrIsValid(grown));
    assert(strcmp(grown, "hello") == 0);
    for (int i = 6; i < 16; i++) {
        assert(grown[i] == 0);
    }
    KRT_SAFE_FREE(grown);
    assert(!KrtMemoryPtrIsValid(grown));
    assert(KrtMemoryGetBlockCount() == 0);

    pthread_t threads[4];
    for (int i = 0; i < 4; i++) {
        assert(pthread_create(&threads[i], NULL, worker, NULL) == 0);
    }
    for (int i = 0; i < 4; i++) {
        assert(pthread_join(threads[i], NULL) == 0);
    }
    assert(KrtMemoryGetBlockCount() == 0);
    KrtMemorySafetyCleanup();
    return 0;
}
''')
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_leak_detector_enabled_paths(self):
        result = compile_sources(
            self,
            ["Core/Memory/LeakDetector.c", "Core/Memory/Allocator.c"],
            r'''
#include "Core/Utils/KrtCommon.h"
#include <assert.h>

int main(void) {
    KRT_LEAK_DETECTOR_INIT();
    assert(g_memory_leak_detector.enabled);
    void* a = KRT_MALLOC_LEAK(100);
    assert(a);

    size_t current = 0, peak = 0, allocations = 0, leaks = 0;
    KRT_GET_MEMORY_STATS(&current, &peak, &allocations, &leaks);
    assert(current == 100 && peak == 100 && allocations == 1 && leaks == 1);

    void* b = KRT_MALLOC_LEAK(50);
    assert(b);
    KRT_GET_MEMORY_STATS(&current, &peak, &allocations, &leaks);
    assert(current == 150 && peak == 150 && allocations == 2 && leaks == 2);

    KRT_FREE_LEAK(a);
    KRT_GET_MEMORY_STATS(&current, &peak, &allocations, &leaks);
    assert(current == 50 && peak == 150 && allocations == 2 && leaks == 1);

    void* failed = KRT_REALLOC_LEAK(b, SIZE_MAX);
    assert(!failed);
    KRT_GET_MEMORY_STATS(&current, &peak, &allocations, &leaks);
    assert(current == 50 && peak == 150 && allocations == 2 && leaks == 1);

    void* c = KRT_REALLOC_LEAK(b, 200);
    assert(c);
    KRT_GET_MEMORY_STATS(&current, &peak, &allocations, &leaks);
    assert(current == 200 && peak == 200 && allocations == 3 && leaks == 1);

    assert(!KRT_REALLOC_LEAK(c, 0));
    KRT_GET_MEMORY_STATS(&current, &peak, &allocations, &leaks);
    assert(current == 0 && peak == 200 && allocations == 3 && leaks == 0);

    KrtMemoryLeakDetectorCleanup();
    g_memory_leak_detector.enabled = 1;
    g_memory_leak_detector.allocations = NULL;
    g_memory_leak_detector.capacity = SIZE_MAX / 2 + 1;
    g_memory_leak_detector.count = g_memory_leak_detector.capacity;
    KrtRecordAllocation((void*)(uintptr_t)0x1234, 16, "file", 1, "function", "type");
    assert(g_memory_leak_detector.count == g_memory_leak_detector.capacity);
    g_memory_leak_detector.enabled = 0;
    KrtMemorySafetyCleanup();
    return 0;
}
''',
            extra=["-DKRT_LEAK_DETECTION_ENABLED=1"])
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_stack_calculator_report_and_depth_limit(self):
        result = compile_sources(
            self,
            ["Core/Utils/StackCalculator.c", "Core/Memory/Allocator.c"],
            r'''
#include "Core/Utils/KrtCommon.h"
#include "Core/Utils/StackCalculator.h"
#include <assert.h>

int main(void) {
    KrtStackAnalyzer* analyzer = KrtStackAnalyzerInit();
    assert(analyzer);
    KrtStackFrame* frame = KrtStackAnalyzerBeginFunction(analyzer, "main");
    assert(frame && analyzer->frame_count == 1 && analyzer->current_depth == 1);
    KrtStackFrameAddUsage(frame, 32, KRT_STACK_TYPE_LOCAL_VAR, "value", "file.krt", 7);
    assert(KrtStackFrameGetTotalSize(frame) >= 128);
    assert(KrtStackFrameCheckOverflow(frame, 64) == 1);
    assert(KrtStackFrameCheckOverflow(frame, 4096) == 0);
    assert(KrtStackFrameCheckOverflow(NULL, 4096) == 0);
    KrtStackFrameGenerateReport(frame);

    analyzer->current_depth = KRT_MAX_STACK_DEPTH;
    assert(KrtStackAnalyzerBeginFunction(analyzer, "nested") == NULL);
    assert(analyzer->frame_count == 1);
    analyzer->current_depth = 1;
    KrtStackAnalyzerEndFunction(analyzer);
    KrtStackAnalyzerDestroy(analyzer);

    KrtStackAnalyzer* global = KrtGetGlobalStackAnalyzer();
    assert(global && KrtGetGlobalStackAnalyzer() == global);
    KrtCleanupGlobalStackAnalyzer();
    KrtMemorySafetyCleanup();
    return 0;
}
''')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("[KrtStack] frame total=", result.stderr)
        self.assertIn("value", result.stderr)

    def test_krtc_cli_clean_and_temp_kro(self):
        compiler = Path(os.environ.get("KRTC", ROOT / "build/Re.KrtC/KrtC"))
        if not compiler.is_file():
            compiler = ROOT / "Re.KrtC/build/KrtC"
        if not compiler.is_file():
            self.skipTest("KrtC executable is not built")
        with tempfile.TemporaryDirectory(prefix="kairote-cli-") as directory:
            work = Path(directory)
            source = work / "Main.krt"
            source.write_text("int main(){return 0;}\n")

            binary = work / "Program"
            result = subprocess.run([str(compiler), "build", str(source), "output", str(binary)],
                                    cwd=work, capture_output=True, text=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertTrue(binary.exists())
            self.assertFalse((work / "Main.kro").exists(), result.stdout + result.stderr)

            result = subprocess.run([str(compiler), "--keep-temp", "build", str(source), "output", str(binary)],
                                    cwd=work, capture_output=True, text=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertTrue((work / "Main.kro").exists())

            second = work / "Extra.krt"
            source.write_text("int main(){return 0;}\r\n")
            second.write_text("int Extra(){return 41;}\r\n")
            result = subprocess.run([str(compiler), str(source), str(second), "output", str(binary)],
                                    cwd=work, capture_output=True, text=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

            project = work / "project"
            project.mkdir()
            (project / "obj").mkdir()
            (project / "bin").mkdir()
            (project / "keep.txt").write_text("keep")
            parent_objects = work / "obj"
            parent_bins = work / "bin"
            parent_objects.mkdir()
            parent_bins.mkdir()
            result = subprocess.run([str(compiler), "clean", str(project)],
                                    cwd=work, capture_output=True, text=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertFalse((project / "obj").exists())
            self.assertFalse((project / "bin").exists())
            self.assertTrue((project / "keep.txt").exists())
            self.assertTrue(parent_objects.exists() and parent_bins.exists())

            (project / "obj").mkdir()
            (project / "bin").mkdir()
            result = subprocess.run([str(compiler), "clean", str(project) + "/"],
                                    cwd=work, capture_output=True, text=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertFalse((project / "obj").exists())
            self.assertFalse((project / "bin").exists())

            (project / "obj").mkdir()
            (project / "bin").mkdir()
            project_file = project / "project.krt"
            project_file.write_text("")
            result = subprocess.run([str(compiler), "clean", str(project_file)],
                                    cwd=work, capture_output=True, text=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertFalse((project / "obj").exists())
            self.assertFalse((project / "bin").exists())
            self.assertTrue(parent_objects.exists() and parent_bins.exists())

            result = subprocess.run([str(compiler), "clean", "C:\\"],
                                    cwd=work, capture_output=True, text=True, timeout=30)
            self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("拒绝清理根目录", result.stdout + result.stderr)
            self.assertFalse((work / "C:").exists())

            result = subprocess.run([str(compiler), "version"],
                                    cwd=work, capture_output=True, text=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("1.0.0", result.stdout + result.stderr)
            self.assertNotIn("0.00.0006cc", result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
