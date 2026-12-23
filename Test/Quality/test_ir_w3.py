"""Build and run the W3 IR/SSA low-severity regression harness with sanitizers."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent
PREFIX = "Re.KrtC/src/"
SOURCES = [
    PREFIX + "Core/Memory/Allocator.c",
    PREFIX + "Core/Memory/Arena.c",
    PREFIX + "Compiler/Middle/Ir/IrMemory.c",
    PREFIX + "Compiler/Middle/Ir/Ir.c",
    PREFIX + "Compiler/Middle/Ir/IrOptimizer.c",
    PREFIX + "Compiler/Middle/Ir/IrSsa.c",
    PREFIX + "Compiler/Frontend/Lexer/Tokenizer.c",
    PREFIX + "Compiler/Frontend/Semantic/SymbolTable.c",
    PREFIX + "Compiler/Frontend/Semantic/NameMangling.c",
    PREFIX + "Accelerator.c",
]


class IrW3Regression(unittest.TestCase):
    def run_variant(self, temporary, name, extra_flags):
        binary = Path(temporary) / name
        command = [
            os.environ.get("CC", "cc"), "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
            "-I" + str(ROOT / "Re.KrtC/src"), "-I" + str(ROOT / "ArkLink/include"),
            "-I" + str(ROOT / "Re.KrtC/Shared"), "-I" + str(ROOT / "ArkLink/src"),
            str(HERE / "test_ir_w3.c"),
        ]
        command += [str(ROOT / source) for source in SOURCES]
        command += extra_flags
        if sys.platform.startswith("linux"):
            command += ["-DKRT_TEST_ALLOC_WRAP=1", "-Wl,--wrap=KrtSafeCalloc", "-Wl,--wrap=KrtIrArenaStrdup"]
        command += ["-lm", "-lpthread", "-o", str(binary)]
        build = subprocess.run(command, capture_output=True, text=True, timeout=120)
        self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
        environment = dict(os.environ, ASAN_OPTIONS="detect_leaks=0:halt_on_error=1",
                           UBSAN_OPTIONS="halt_on_error=1")
        result = subprocess.run([str(binary)], env=environment, capture_output=True, text=True, timeout=60)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("IR W3 regression checks passed", result.stdout)

    def test_ir_w3_regressions(self):
        with tempfile.TemporaryDirectory(prefix="kairote-ir-w3-") as temporary:
            self.run_variant(temporary, "test_ir_w3", [])
            self.run_variant(temporary, "test_ir_w3_profiling", ["-DENABLE_IR_PROFILING"])


if __name__ == "__main__":
    unittest.main()
