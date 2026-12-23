"""ARM64 lowering for KRT_IR_DOUBLE_TO_STRING and KRT_IR_INT_TO_STRING."""
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
COMPILER = Path(os.environ.get("KRTC", ROOT / "Re.KrtC/build/KrtC")).resolve()
HARNESS_SOURCE = r"""
#include "Compiler/Backend/Kro/Arm64/Arm64Codegen.h"
#include "Compiler/Middle/Ir/Ir.h"
#include <stdio.h>

static KrtIRFunction* begin(KrtIRBuilder* builder, const char* name, KrtTokenType param) {
    KrtIRParam parameter = {.name = "v", .type = param};
    KrtIRFunction* function = KrtIrFunctionCreate(builder, name, &parameter, 1, TOKEN_TYPE_STRING);
    KrtIrFunctionSetEntry(builder, function);
    return function;
}

int main(int argc, char** argv) {
    if (argc < 2) {
        return 2;
    }
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    if (!builder) {
        return 2;
    }
    begin(builder, "conv_double", TOKEN_FLOAT64);
    KrtIrReturn(builder, KrtIrDoubleToString(builder, KrtIrArg(builder, 0)));
    begin(builder, "conv_float", TOKEN_FLOAT32);
    KrtIrReturn(builder, KrtIrDoubleToString(builder, KrtIrArg(builder, 0)));
    begin(builder, "conv_int", TOKEN_INT64);
    KrtIrReturn(builder, KrtIrIntToString(builder, KrtIrArg(builder, 0)));
    bool ok = KrtArm64Generate(NULL, argv[1], builder->module);
    KrtIrBuilderDestroy(builder);
    return ok ? 0 : 1;
}
"""


def parse_kro(path):
    data = path.read_bytes()
    header = struct.unpack_from("<17I", data, 0)
    version, text_size, rodata_size, data_size = header[1], header[4], header[5], header[6]
    sym_count, strtab_size, reloc_count, arch = header[13], header[14], header[15], header[16]
    if version != 2:
        raise AssertionError(f"unexpected KRO version {version}")
    offset = 68
    text = data[offset:offset + text_size]
    offset += text_size + rodata_size + data_size
    symbols = [struct.unpack_from("<8I", data, offset + i * 32) for i in range(sym_count)]
    offset += sym_count * 32
    relocs = [struct.unpack_from("<4I", data, offset + i * 16) for i in range(reloc_count)]
    offset += reloc_count * 16
    strings = data[offset:offset + strtab_size]

    def name_at(index):
        end = strings.find(b"\0", index)
        return strings[index:end].decode()

    names = {index: name_at(symbol[0]) for index, symbol in enumerate(symbols)}
    return arch, text, symbols, names, relocs


class Arm64StringConversion(unittest.TestCase):
    def compile_harness(self, directory):
        source = directory / "harness.c"
        binary = directory / "harness"
        output = directory / "out.kro"
        source.write_text(HARNESS_SOURCE)
        prefix = ROOT / "Re.KrtC/src"
        sources = [
            prefix / "Compiler/Backend/Kro/Arm64/Arm64Codegen.c",
            prefix / "Tools/KroWriter.c",
            prefix / "Compiler/Middle/Ir/Ir.c",
            prefix / "Compiler/Middle/Ir/IrType.c",
            prefix / "Compiler/Middle/Ir/IrMemory.c",
            prefix / "Compiler/Frontend/Lexer/Tokenizer.c",
            prefix / "Compiler/Frontend/Semantic/SymbolTable.c",
            prefix / "Compiler/Frontend/Semantic/NameMangling.c",
            prefix / "Core/Memory/Allocator.c",
            prefix / "Core/Memory/Arena.c",
            prefix / "Core/Utils/KrtString.c",
            prefix / "Accelerator.c",
        ]
        command = [os.environ.get("CC", "cc"), "-std=gnu11", "-O1",
                   "-I" + str(prefix), "-I" + str(prefix / "Core"), "-I" + str(prefix / "Tools"),
                   str(source), *[str(item) for item in sources], "-lm", "-lpthread", "-o", str(binary)]
        build = subprocess.run(command, capture_output=True, text=True, timeout=120)
        self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
        run = subprocess.run([str(binary), str(output)], capture_output=True, text=True, timeout=30)
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        return output

    def test_synthetic_ir_calls_runtime_helpers_with_aapcs64_registers(self):
        with tempfile.TemporaryDirectory(prefix="kairote-arm64-strings-") as temporary:
            arch, text, symbols, names, relocs = parse_kro(self.compile_harness(Path(temporary)))
        self.assertEqual(arch, 0xAA64)
        undefined = {names[index] for index, symbol in enumerate(symbols) if symbol[3] == 0}
        self.assertIn("KrtDoubleToString", undefined)
        self.assertIn("KrtIntToString", undefined)

        functions = {names[index]: symbol[1] for index, symbol in enumerate(symbols) if symbol[3] == 1}
        ordered = sorted((offset, name) for name, offset in functions.items())
        bounds = {name: (offset, ordered[i + 1][0] if i + 1 < len(ordered) else len(text))
                  for i, (offset, name) in enumerate(ordered)}

        for function, symbol_name in (("conv_double", "KrtDoubleToString"),
                                      ("conv_float", "KrtDoubleToString"),
                                      ("conv_int", "KrtIntToString")):
            start, end = bounds[function]
            calls = [reloc for reloc in relocs
                     if start <= reloc[0] < end and names[reloc[1]] == symbol_name]
            self.assertEqual(len(calls), 1, f"{function} should call {symbol_name} once")
            offset, _, reloc_type, _ = calls[0]
            self.assertEqual(reloc_type, 0x43)
            instruction = struct.unpack_from("<I", text, offset)[0]
            self.assertEqual(instruction & 0xFC000000, 0x94000000)
            store = struct.unpack_from("<I", text, offset + 4)[0]
            self.assertEqual(store & 0xFFC003FF, 0xF90003A0, f"{function} must store x0 into the result slot")
            words = [struct.unpack_from("<I", text, position)[0] for position in range(start, offset, 4)]
            if function == "conv_float":
                self.assertIn(0x1E22C000, words, "float32 must be widened with fcvt d0, s0")
            elif function == "conv_double":
                self.assertIn(0x9E670120, words, "float64 must be loaded into d0")
            else:
                self.assertNotIn(0x1E22C000, words)

    def test_arm64_compile_accepts_double_to_string_program(self):
        with tempfile.TemporaryDirectory(prefix="kairote-arm64-strings-") as temporary:
            directory = Path(temporary)
            (directory / "Main.krt").write_text("""
int main() {
    string joined = "hello" + "world";
    if (joined == "helloworld") { return 0; }
    return 1;
}
""")
            result = subprocess.run([str(COMPILER), "Main.krt", "target", "arm64", "--keep-temp",
                                     "output", str(directory / "Main.bin")],
                                    cwd=directory, capture_output=True, text=True, timeout=30)
            messages = result.stdout + result.stderr
            self.assertNotIn("unsupported opcode", messages)
            self.assertNotIn("compile Main.krt FAILED", messages)
            self.assertTrue((directory / "Main.kro").is_file(), messages)
            arch, _, _, names, _ = parse_kro(directory / "Main.kro")
            self.assertEqual(arch, 0xAA64)
            if result.returncode != 0:
                self.assertIn("Undefined symbol: KrtDoubleToString", messages)
                self.assertIn("KrtDoubleToString", names.values())


if __name__ == "__main__":
    unittest.main()
