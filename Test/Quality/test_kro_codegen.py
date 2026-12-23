"""Build and run the KRO x86 codegen regression harness with sanitizers."""
from pathlib import Path
import os
import subprocess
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
    PREFIX + "Compiler/Middle/Ir/IrType.c",
    PREFIX + "Compiler/Frontend/Lexer/Tokenizer.c",
    PREFIX + "Compiler/Frontend/Semantic/SymbolTable.c",
    PREFIX + "Compiler/Frontend/Semantic/NameMangling.c",
    PREFIX + "Accelerator.c",
    PREFIX + "Tools/KroWriter.c",
    PREFIX + "Compiler/Backend/Kro/X86/KroCodegen.c",
]


class KroCodegenRegression(unittest.TestCase):
    def test_kro_codegen_guards_and_float32_remainder(self):
        with tempfile.TemporaryDirectory(prefix="kairote-kro-codegen-") as temporary:
            binary = Path(temporary) / "test_kro_codegen"
            command = [
                os.environ.get("CC", "cc"), "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
                "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
                "-I" + str(ROOT / "Re.KrtC/src"), "-I" + str(ROOT / "ArkLink/include"),
                "-I" + str(ROOT / "Re.KrtC/Shared"), "-I" + str(ROOT / "ArkLink/src"),
                str(HERE / "test_kro_codegen.c"),
            ]
            command += [str(ROOT / source) for source in SOURCES]
            command += ["-lm", "-lpthread", "-o", str(binary)]
            build = subprocess.run(command, capture_output=True, text=True, timeout=120)
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            environment = dict(os.environ, ASAN_OPTIONS="detect_leaks=0:halt_on_error=1",
                               UBSAN_OPTIONS="halt_on_error=1")
            result = subprocess.run([str(binary), temporary], env=environment, capture_output=True, text=True,
                                    timeout=60)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("KRO codegen regression checks passed", result.stdout)


if __name__ == "__main__":
    unittest.main()
