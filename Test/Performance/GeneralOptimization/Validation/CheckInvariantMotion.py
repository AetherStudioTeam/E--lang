"""Entry-point tests for scalar loop-invariant motion."""
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[4]
COMPILER = Path(os.environ.get("KRTC", ROOT / "Re.KrtC/build/KrtC")).resolve()


def execute(source, with_ir=False):
    with tempfile.TemporaryDirectory(prefix="krt-middle-loops-") as folder:
        folder = Path(folder)
        code = folder / "Program.krt"
        code.write_text(source)
        ir = ""
        for level in (1, 2, 3):
            args = [COMPILER, f"-O{level}", code]
            binary = folder / f"Program{level}"
            subprocess.run([*args, "-o", binary], cwd=folder, capture_output=True, check=True, timeout=60)
            subprocess.run([binary], cwd=folder, capture_output=True, check=True, timeout=10)
            if with_ir and level == 2:
                output = folder / "Program.ir"
                subprocess.run([*args, "target", "ir", "-o", output], cwd=folder,
                               capture_output=True, check=True, timeout=60)
                ir = output.read_text()
        return ir


def body(ir, name):
    match = re.search(rf"^function _ZN{len(name)}{name}E[^\n]*\n(.*?)(?=^function |\Z)", ir, re.M | re.S)
    if not match:
        raise AssertionError(name)
    return match[1]


class InvariantMotionTests(unittest.TestCase):
    def test_scalar_parameters_and_rejections(self):
        checks = []
        for n in (0, 1, 2, 7, 20):
            for a, b in ((0, 37), (5, 9), (18446744073709551614, 11)):
                for name, step in (("Stable", 0), ("Changed", 1), ("Aliased", 1)):
                    value, x = 1, a
                    for i in range(n):
                        value = ((value ^ (x * b)) + i) % (1 << 64)
                        x += step
                    checks.append(f"if ({name}({n},(uint64){a},{b}) != (uint64){value}) {{ return 1; }}")
        source = """
uint64 Stable(uint64 n,uint64 a,uint64 b) {
    uint64 s=1; for(uint64 i=0;i<n;i++){ s=(s^(a*b))+i; } return s;
}
uint64 Changed(uint64 n,uint64 a,uint64 b) {
    uint64 s=1; for(uint64 i=0;i<n;i++){ s=(s^(a*b))+i; a++; } return s;
}
void Advance(ref uint64 a) { a++; }
uint64 Aliased(uint64 n,uint64 a,uint64 b) {
    uint64 s=1; for(uint64 i=0;i<n;i++){ s=(s^(a*b))+i; Advance(ref a); } return s;
}
uint64 Maybe(uint64 n,uint64 a,uint64 b) {
    uint64 s=0; for(uint64 i=0;i<n;i++){ s+=a/b; } return s;
}
""" + "int32 main(){\n" + "\n".join(checks) + "\nreturn Maybe(0,17,0)==0 && Maybe(3,17,2)==24 ? 0 : 2; }"
        ir = execute(source, True)
        for name in ("Stable", "Changed", "Aliased"):
            part = body(ir, name)
            self.assertEqual("mul arg1 arg2" in part.split("for_cond", 1)[0], name == "Stable")
            self.assertIn("mul arg1 arg2", part)
        self.assertNotIn("div ", body(ir, "Maybe").split("for_cond", 1)[0])


if __name__ == "__main__":
    unittest.main()
