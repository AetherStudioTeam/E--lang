"""KRO x86 codegen guards: operand checks, ARG fallback, indirect stores and tail-call names."""
import os
from pathlib import Path
import struct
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
    PREFIX + "Compiler/Frontend/Lexer/Tokenizer.c",
    PREFIX + "Compiler/Frontend/Semantic/SymbolTable.c",
    PREFIX + "Compiler/Frontend/Semantic/NameMangling.c",
    PREFIX + "Accelerator.c",
    PREFIX + "Tools/KroWriter.c",
]


def parse_kro_text(path):
    data = path.read_bytes()
    header = struct.unpack_from("<17I", data, 0)
    text_size = header[4]
    return data[68:68 + text_size]


class KroCodegenGuards(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.directory = tempfile.TemporaryDirectory(prefix="kairote-kro-guards-")
        cls.path = Path(cls.directory.name)
        cls.binary = cls.path / "test_kro_codegen_guards"
        command = [
            os.environ.get("CC", "cc"), "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
            "-I" + str(ROOT / "Re.KrtC/src"), "-I" + str(ROOT / "ArkLink/include"),
            "-I" + str(ROOT / "Re.KrtC/Shared"), "-I" + str(ROOT / "ArkLink/src"),
            str(HERE / "test_kro_codegen_guards.c"),
        ]
        command += [str(ROOT / source) for source in SOURCES]
        command += ["-lm", "-lpthread", "-o", str(cls.binary)]
        build = subprocess.run(command, capture_output=True, text=True, timeout=180)
        if build.returncode != 0:
            raise AssertionError(build.stdout + build.stderr)
        cls.environment = dict(os.environ, ASAN_OPTIONS="detect_leaks=0:halt_on_error=1",
                               UBSAN_OPTIONS="halt_on_error=1")

    @classmethod
    def tearDownClass(cls):
        cls.directory.cleanup()

    def run_harness(self, *arguments):
        return subprocess.run([str(self.binary), *arguments], env=self.environment, capture_output=True, text=True,
                              timeout=60)

    def test_malformed_ir_is_rejected(self):
        scenarios = [
            "address_of_no_operands", "address_of_bad_storage", "address_of_arg_oob", "address_of_null_var",
            "stackalloc_short", "arg_oob",
        ]
        for scenario in scenarios:
            with self.subTest(scenario=scenario):
                output = self.path / f"{scenario}.kro"
                run = self.run_harness(scenario, str(output))
                self.assertEqual(run.returncode, 0, f"{scenario}: {run.stdout}{run.stderr}")
                self.assertIn("[KrtError]", run.stderr)

    def test_valid_address_of_stackalloc_and_args_still_generate(self):
        for scenario in ("address_of_valid", "stackalloc_valid", "arg_valid"):
            with self.subTest(scenario=scenario):
                output = self.path / f"{scenario}.kro"
                run = self.run_harness(scenario, str(output))
                self.assertEqual(run.returncode, 0, f"{scenario}: {run.stdout}{run.stderr}")
                self.assertTrue(output.is_file())

    def test_store_indirect_preserves_value_in_rax(self):
        cases = [
            (0, 2, bytes.fromhex("488910")),
            (1, 0, bytes.fromhex("4889C24889C8488910")),
            (2, 0, bytes.fromhex("4989D24889C24C89D0488910")),
            (1, 2, bytes.fromhex("4889C8488910")),
            (2, 1, bytes.fromhex("4889D04889CA488910")),
        ]
        for address_reg, value_reg, expected in cases:
            with self.subTest(address_reg=address_reg, value_reg=value_reg):
                output = self.path / f"store_{address_reg}_{value_reg}.kro"
                run = self.run_harness("store_indirect", str(output), str(address_reg), str(value_reg))
                self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
                self.assertEqual(parse_kro_text(output), expected)

    def test_tail_call_match_rejects_missing_function_name(self):
        run = self.run_harness("tail_null_name")
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)

    def test_null_string_const_uses_negative_symbol_index(self):
        run = self.run_harness("null_string_const_index")
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)


if __name__ == "__main__":
    unittest.main()
