"""Regressions for the W4 Re.KrtC Core and Main low-severity fixes."""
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


def compile_harness(self, text, extra=None, standard="gnu11"):
    self.assertTrue(CC, "A C compiler is required")
    includes = [SOURCE, SOURCE / "Core", SOURCE / "Tools", ROOT / "Re.KrtC/Shared", ROOT / "Re.KrtC/StubInclude"]
    with tempfile.TemporaryDirectory(prefix="kairote-core-w4-") as directory:
        work = Path(directory)
        harness = work / "Harness.c"
        harness.write_text(text)
        binary = work / "Harness"
        command = [CC, "-std=" + standard, "-O1", "-g", "-Wall", "-Wextra", "-Werror",
                   *["-I" + str(path) for path in includes], str(harness)]
        if extra:
            command += extra
        command += ["-lm", "-lpthread", "-ldl", "-o", str(binary)]
        build = subprocess.run(command, capture_output=True, text=True, timeout=120)
        self.assertEqual(build.returncode, 0, build.stderr)
        return subprocess.run([str(binary)], capture_output=True, text=True, timeout=60)


def dead_platform_branches(source, macro="_WIN32"):
    stack = []
    dead = []
    for number, line in enumerate(source.splitlines(), 1):
        stripped = line.strip()
        parent = stack[-1][1] if stack else False
        if stripped.startswith("#ifdef ") or stripped.startswith("#ifndef "):
            name = stripped.split()[1]
            if name == macro:
                if parent:
                    dead.append(number)
                stack.append((True, stripped.startswith("#ifdef ")))
            else:
                stack.append((False, parent))
        elif stripped.startswith("#if "):
            stack.append((False, parent))
        elif stripped.startswith("#else"):
            if stack:
                is_macro, state = stack[-1]
                stack[-1] = (is_macro, (not state) if is_macro else state)
        elif stripped.startswith("#endif"):
            if stack:
                stack.pop()
    return dead


class CoreMainW4Regressions(unittest.TestCase):
    def test_allocator_uses_standard_allocation_functions(self):
        source = (SOURCE / "Core/Memory/Allocator.c").read_text()
        for builtin in ("__builtin_calloc", "__builtin_malloc", "__builtin_free"):
            self.assertNotIn(builtin, source)
        result = compile_harness(
            self,
            r'''
#include "Core/Memory/Allocator.h"
#include <assert.h>

int main(void) {
    void* ptr = KRT_SAFE_MALLOC(32);
    assert(ptr);
    assert(KrtMemoryPtrIsValid(ptr));
    KRT_SAFE_FREE(ptr);
    assert(!KrtMemoryPtrIsValid(ptr));
    return 0;
}
''',
            extra=[str(SOURCE / "Core/Memory/Allocator.c")],
        )
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_allocator_header_guard_and_platform_mutex(self):
        header = (SOURCE / "Core/Memory/Allocator.h").read_text()
        self.assertIn("#ifndef KRT_ALLOCATOR_H", header)
        self.assertNotIn("KRT_MEMORY_H", header)
        self.assertNotIn("typedef CRITICAL_SECTION KrtMutexT", header)
        self.assertNotIn("typedef pthread_mutex_t KrtMutexT", header)
        result = compile_harness(
            self,
            r'''
#include "Core/Memory/Allocator.h"
#include "Core/Memory/Allocator.h"
#ifndef KRT_ALLOCATOR_H
#error "Allocator.h guard missing"
#endif
#ifndef KRT_PLATFORM_H
#error "Platform.h must provide KrtMutexT"
#endif

int main(void) {
    KrtMutexT mutex;
    (void)mutex;
    return 0;
}
''',
        )
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_kairotarget_header_standalone(self):
        result = compile_harness(
            self,
            r'''
#include "Core/Target/KairoteTarget.h"
#include <stddef.h>
#ifndef KRT_KAIROTE_TARGET_H
#error "KairoteTarget.h guard missing"
#endif

int main(void) {
    void* ptr = KRT_ALIGNED_ALLOC(16, 17);
    if (!ptr) {
        return 1;
    }
    KRT_ASSERT_ALIGNED(ptr, max_align_t);
    char* bytes = (char*)ptr;
    for (int i = 0; i < 17; i++) {
        bytes[i] = (char)i;
    }
    KRT_ALIGNED_FREE(ptr);
    return 0;
}
''',
            standard="gnu17",
        )
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_version_header_guard_and_line_endings(self):
        data = (SOURCE / "Version.h").read_bytes()
        self.assertNotIn(b"\r", data)
        self.assertIn(b"#ifndef KRT_VERSION_H", data)
        self.assertIn(b"#define KRT_VERSION_H", data)
        self.assertNotIn(b"#ifndef VERSION_H", data)
        self.assertNotIn(b"#define VERSION_H", data)
        result = compile_harness(
            self,
            r'''
#include "Version.h"
#include "Version.h"
#ifndef KRT_VERSION_H
#error "Version.h guard missing"
#endif

int main(void) {
    return KRT_COMPILER_VERSION[0] == '\0';
}
''',
        )
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_krtcommon_free_leak_macro_uses_krt_prefix(self):
        header = (SOURCE / "Core/Utils/KrtCommon.h").read_text()
        self.assertNotIn("KrtFree_LEAK", header)
        self.assertEqual(header.count("#define KRT_FREE_LEAK(ptr)"), 2)
        result = compile_harness(
            self,
            r'''
#include "Core/Utils/KrtCommon.h"
#include <assert.h>

int main(void) {
    void* ptr = KRT_MALLOC_LEAK(8);
    assert(ptr);
    KRT_FREE_LEAK(ptr);
    return 0;
}
''',
            extra=[str(SOURCE / "Core/Memory/Allocator.c")],
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        result = compile_harness(
            self,
            r'''
#include "Core/Utils/KrtCommon.h"
#include <assert.h>

int main(void) {
    KrtMemoryLeakDetectorInit();
    void* ptr = KRT_MALLOC_LEAK(8);
    assert(ptr);
    KRT_FREE_LEAK(ptr);
    size_t current = 1, peak = 0, allocations = 0, leaks = 1;
    KrtGetMemoryStats(&current, &peak, &allocations, &leaks);
    assert(current == 0 && leaks == 0 && allocations == 1);
    KrtMemoryLeakDetectorCleanup();
    KrtMemorySafetyCleanup();
    return 0;
}
''',
            extra=[
                str(SOURCE / "Core/Memory/Allocator.c"),
                str(SOURCE / "Core/Memory/LeakDetector.c"),
                "-DKRT_LEAK_DETECTION_ENABLED=1",
            ],
        )
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_path_ensure_directory_has_no_dead_platform_branches(self):
        source = (SOURCE / "Core/Utils/Path.c").read_text()
        self.assertEqual(dead_platform_branches(source), [])

    def test_build_success_message_uses_stdout(self):
        if not COMPILER.is_file():
            self.skipTest("build KrtC first")
        with tempfile.TemporaryDirectory(prefix="kairote-core-w4-cli-") as directory:
            work = Path(directory)
            (work / "Add.krt").write_text("int add(int a, int b) { return a + b; }\n")
            (work / "Main.krt").write_text("int add(int a, int b);\nint main() { return add(1, 2) - 3; }\n")
            result = subprocess.run(
                [str(COMPILER), "Main.krt", "Add.krt", "output", "program"],
                cwd=work,
                capture_output=True,
                text=True,
                timeout=60,
            )
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("BUILD SUCCESSFUL", result.stdout)
            self.assertNotIn("BUILD SUCCESSFUL", result.stderr)

    def test_project_bin_directory_failure_reports_error(self):
        if not COMPILER.is_file():
            self.skipTest("build KrtC first")
        with tempfile.TemporaryDirectory(prefix="kairote-core-w4-project-") as directory:
            work = Path(directory)
            (work / "Main.krt").write_text("int main() { return 0; }\n")
            (work / "project.krt").write_text(
                "function Configure(Project p) {\n"
                '    p.Name("Probe");\n'
                '    p.Type("console");\n'
                '    p.Sources("Main.krt");\n'
                "    p.CompileTogether(true);\n"
                '    p.Output("Program");\n'
                "}\n"
            )
            (work / "bin").write_text("not a directory\n")
            result = subprocess.run(
                [str(COMPILER), "project.krt", "-o", "Program"],
                cwd=work,
                capture_output=True,
                text=True,
                timeout=60,
            )
            self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
            self.assertIn("无法创建项目输出目录", result.stderr)


if __name__ == "__main__":
    unittest.main()
