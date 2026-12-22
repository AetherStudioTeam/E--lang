"""Check parallel tail-edge words, register forwarding, and bounded shift counts."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
COMPILER = Path(os.environ.get("KRTC", ROOT / "Re.KrtC/build/KrtC")).resolve()
MASK = (1 << 64) - 1


def run_native(source):
    with tempfile.TemporaryDirectory(prefix="kairote-register-edges-") as directory:
        work = Path(directory)
        src = work / "Probe.krt"
        src.write_text(source)
        for level in (0, 2, 3):
            binary = work / f"Probe{level}"
            subprocess.run([COMPILER, f"-O{level}", src, "-o", binary], cwd=work,
                           capture_output=True, check=True, timeout=60)
            subprocess.run([binary], cwd=work, check=True, timeout=10)


class RegisterEdges(unittest.TestCase):
    def test_parallel_moves_and_preserved_words(self):
        values = (0xffffffffffffffe1, 3, 17, 0x8000000000000009)
        args = ",".join(f"(uint64){x}" for x in values)
        permutations = ((1, 0, 3, 2), (2, 0, 3, 1), (1, 1, 3, 0), (3, 0, 0, 0), (0, 1, 2, 3))
        functions, checks = [], []
        for index, perm in enumerate(permutations):
            name = f"Route{index}"
            update = ",".join("abcd"[j] for j in perm)
            functions.append(f"uint64 {name}(uint64 n,uint64 a,uint64 b,uint64 c,uint64 d) {{"
                             f"if (n == 0) {{ return (a+3*b) ^ (7*c+11*d); }} "
                             f"return {name}(n-1,{update}); }}")
            words = values
            for depth in range(13):
                a, b, c, d = words
                result = ((a + 3*b) ^ (7*c + 11*d)) & MASK
                checks.append(f"if ({name}({depth},{args}) != (uint64){result}) {{ return 1; }}")
                words = tuple(words[j] for j in perm)
        prelude = """
static uint64 visits=0;
uint64 Twice(uint64 x) { visits++; return x*2; }
uint64 Chain(uint64 n) { if (n <= 1) { return 5; } return Twice(n-1)+Chain(n-1); }
uint64 Across(uint64 a,uint64 b,uint64 c,uint64 d,uint64 e,uint64 f,uint64 g) {
    uint64 saved=a+b+c+d+e+f+g;
    return saved+Chain(b);
}
"""
        checks.append("if (Across(11,9,5,7,19,23,29) != 180 || visits != 8) { return 2; }")
        run_native(prelude + "\n".join(functions) + "\nint32 main() {\n" +
                   "\n".join(checks) + "\nreturn 0; }")

    def test_shift_index_and_offset_boundaries(self):
        functions = """
uint64 Logical(uint64 x,uint6 b) { return x >> b; }
int64 Signed(int64 x,uint4 b) { return x >> b; }
uint32 Local(uint32 x,uint4 b) { uint32 y=x+4294967167; return (y << b) ^ (y >> 13); }
uint64 Offset(uint64 x) { return x+(uint64)4294967167; }
int32 AddAndCall(int32 n) { return n+17; }
int64 CheckCall(int32 n) { return AddAndCall(n+127); }
"""
        checks = []
        for value in (0, 1, 0x8000000100000001, MASK-15, MASK):
            signed = value if value < (1 << 63) else value - (1 << 64)
            for count in (0, 1, 3, 7, 15, 30, 63):
                checks.append(f"if (Logical((uint64){value},(uint6){count}) != "
                              f"(uint64){value >> count}) {{ return 1; }}")
                b = count & 15
                checks.append(f"if (Signed((int64){signed},(uint4){b}) != "
                              f"(int64){signed >> b}) {{ return 2; }}")
                word = ((value & 0xffffffff) + 4294967167) & 0xffffffff
                expected = ((word << b) ^ (word >> 13)) & 0xffffffff
                checks.append(f"if (Local((uint32){value & 0xffffffff},(uint4){b}) != "
                              f"(uint32){expected}) {{ return 3; }}")
            expected = (value + 4294967167) & MASK
            checks.append(f"if (Offset((uint64){value}) != (uint64){expected}) {{ return 4; }}")
        for n in (-2147483648, -1, 0, 2147483646, 2147483647):
            expected = (n + 127 + 17 + (1 << 31)) % (1 << 32) - (1 << 31)
            checks.append(f"if (CheckCall({n}) != (int64){expected}) {{ return 5; }}")
        run_native(functions + "\nint32 main() {\n" + "\n".join(checks) + "\nreturn 0; }")


if __name__ == "__main__":
    unittest.main()
