"""Exercise register/constant integer forms, packed neighbours and ABI-width results."""
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
COMPILER = Path(os.environ.get("KRTC", ROOT / "Re.KrtC/build/KrtC")).resolve()


def integer(value, width, unsigned):
    result = value % (1 << width)
    if not unsigned and result >= 1 << (width - 1):
        result -= 1 << width
    return result


class ScalarForms(unittest.TestCase):
    def test_immediate_and_register_arithmetic(self):
        constants = (3, 5, 9, -128, 127, -129, 128, 0x80000000, 0x100000003)
        values = (0, -1, 0x7fffffff, 0x80000000, -0x80000001, 0x7000000000000005)
        functions, checks = [], []
        for width in (32, 64):
            for unsigned in (False, True):
                kind = ("uint" if unsigned else "int") + str(width)
                for i, constant in enumerate(constants):
                    name = f"Calc{kind}{i}"
                    functions.append(
                        f"{kind} {name}({kind} a, {kind} b, {kind} c) {{ "
                        f"return c * ({kind}){constant} + a + b; }}")
                    for index in range(len(values)):
                        a, b, c = (integer(values[j % len(values)], width, unsigned)
                                   for j in (index + 1, index + 2, index))
                        result = integer(c * constant + a + b, width, unsigned)
                        checks.append(f"if ({name}(({kind}){a}, ({kind}){b}, ({kind}){c}) != "
                                      f"({kind}){result}) {{ return 1; }}")
        functions.append("int64 Packed(int32 a, uint32 b) { return (int64)(a * 5) + (int64)b; }")
        checks.append("if (Packed(-2, (uint32)4294967295) != 4294967285) { return 2; }")
        source = "\n".join(functions) + "\nint32 main() {\n" + "\n".join(checks) + "\nreturn 0; }\n"
        with tempfile.TemporaryDirectory(prefix="kro-scalar-forms-") as directory:
            root = Path(directory)
            program = root / "Check.krt"
            program.write_text(source)
            for level in (2, 3):
                out = root / f"Out{level}"
                subprocess.run([COMPILER, f"-O{level}", program, "-o", out], cwd=root, capture_output=True,
                               check=True, timeout=60)
                subprocess.run([out], cwd=root, capture_output=True, check=True, timeout=10)
                assembly = subprocess.check_output(["objdump", "-d", "-Mintel", out], text=True)
                self.assertRegex(assembly, r"lea\s+eax,\[[^\]]+\*[248]\b")
                self.assertTrue(re.search(r"imul\s+eax,[^\n,]+,0x", assembly))


if __name__ == "__main__":
    unittest.main()
