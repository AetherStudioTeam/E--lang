"""Build and run the SSA/optimizer medium-severity regression harness with sanitizers."""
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
IRTYPE = PREFIX + "Compiler/Middle/Ir/IrType.c"


class SsaMediumRegression(unittest.TestCase):
    def test_ssa_medium_regressions(self):
        sources = list(SOURCES)
        if (ROOT / IRTYPE).exists():
            sources.insert(4, IRTYPE)
        with tempfile.TemporaryDirectory(prefix="kairote-ssa-medium-") as temporary:
            binary = Path(temporary) / "test_ssa_medium"
            command = [
                os.environ.get("CC", "cc"), "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
                "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
                "-I" + str(ROOT / "Re.KrtC/src"), "-I" + str(ROOT / "ArkLink/include"),
                "-I" + str(ROOT / "Re.KrtC/Shared"), "-I" + str(ROOT / "ArkLink/src"),
                str(HERE / "test_ssa_medium.c"),
            ]
            command += [str(ROOT / source) for source in sources]
            if sys.platform.startswith("linux"):
                command += ["-DKRT_TEST_ALLOC_WRAP=1", "-Wl,--wrap=KrtSafeCalloc", "-Wl,--wrap=KrtIrArenaAlloc",
                            "-Wl,--wrap=KrtIrArenaStrdup"]
            command += ["-lm", "-lpthread", "-o", str(binary)]
            build = subprocess.run(command, capture_output=True, text=True, timeout=120)
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            environment = dict(os.environ, ASAN_OPTIONS="detect_leaks=0:halt_on_error=1",
                               UBSAN_OPTIONS="halt_on_error=1")
            result = subprocess.run([str(binary)], env=environment, capture_output=True, text=True, timeout=60)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("SSA medium regression checks passed", result.stdout)


if __name__ == "__main__":
    unittest.main()
