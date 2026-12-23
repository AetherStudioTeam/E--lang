"""Build and run the W4 IR core regression harness with sanitizers."""
from pathlib import Path
import os
import shutil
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
    PREFIX + "Compiler/Middle/Ir/IrParamTable.c",
    PREFIX + "Compiler/Frontend/Lexer/Tokenizer.c",
    PREFIX + "Compiler/Frontend/Semantic/SymbolTable.c",
    PREFIX + "Compiler/Frontend/Semantic/NameMangling.c",
    PREFIX + "Accelerator.c",
]


class IrW4CoreRegression(unittest.TestCase):
    def test_ir_w4_core_regressions(self):
        with tempfile.TemporaryDirectory(prefix="kairote-ir-w4-") as temporary:
            binary = Path(temporary) / "test_w4_ir_core"
            command = [
                os.environ.get("CC", "cc"), "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
                "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
                "-I" + str(ROOT / "Re.KrtC/src"), "-I" + str(ROOT / "ArkLink/include"),
                "-I" + str(ROOT / "Re.KrtC/Shared"), "-I" + str(ROOT / "ArkLink/src"),
                str(HERE / "test_w4_ir_core.c"),
            ]
            command += [str(ROOT / source) for source in SOURCES]
            command += ["-lm", "-lpthread", "-o", str(binary)]
            build = subprocess.run(command, capture_output=True, text=True, timeout=120)
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            environment = dict(os.environ, ASAN_OPTIONS="detect_leaks=0:halt_on_error=1",
                               UBSAN_OPTIONS="halt_on_error=1")
            result = subprocess.run([str(binary)], env=environment, capture_output=True, text=True, timeout=60)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("IR W4 core regression checks passed", result.stdout)
            nm = shutil.which("nm")
            if nm:
                symbols = subprocess.run([nm, str(binary)], capture_output=True, text=True, timeout=30)
                self.assertEqual(symbols.returncode, 0, symbols.stderr)
                self.assertNotIn("KrtIrSsaInsertPhisForVar", symbols.stdout)
                self.assertIn("KrtIrParamTableDestroy", symbols.stdout)


if __name__ == "__main__":
    unittest.main()
