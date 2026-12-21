"""A local write may disappear only if its uses can consume exactly the same value."""
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[4]
COMPILER = Path(os.environ.get("KRTC", ROOT / "Re.KrtC/build/KrtC")).resolve()


class ForwardingTests(unittest.TestCase):
    def test_typed_local_and_observers(self):
        samples = (0, 1, 513, 0x7fffffff, 0xfffffffe)
        checks = []
        mask = (1 << 32) - 1
        for n in samples:
            x = (n * 29 + 7) & mask
            y = (x ^ (x >> 7)) & mask
            checks += [f"if (Fold((uint32){n}) != (uint32){y}) {{return 1;}}",
                       f"if (Observe((uint32){n}) != (uint32){y}) {{return 2;}}",
                       f"if (Global((uint32){n}) != (uint32){y} || state!=(uint32){y}) {{return 3;}}",
                       f"if (Early((uint32){n},true)!=(uint32){x}) {{return 4;}}",
                       f"if (Narrow((uint32){n})!=(uint32){(x & 255) ^ ((x & 255) >> 2)}) {{return 5;}}"]
        source = """
static uint32 state=0;
uint32 Fold(uint32 a){ uint32 x=(a*29+7); x = x^(x>>7); return x; }
uint32 Peek(ref uint32 x){return x;}
uint32 Observe(uint32 a){ uint32 x=(a*29+7); uint32 t=Peek(ref x); x=t^(x>>7); return x; }
uint32 Global(uint32 a){ state=(a*29+7); state=state^(state>>7); return state; }
uint32 Early(uint32 a,bool yes){ uint32 x=(a*29+7); if(yes){ return x; } x=x^(x>>7); return x; }
uint32 Narrow(uint32 a){ uint8 x=(uint8)(a*29+7); x=(uint8)(x^(x>>2)); return (uint32)x; }
""" + "int32 main(){\n" + "\n".join(checks) + "\nreturn 0;}"
        with tempfile.TemporaryDirectory(prefix="krt-local-forward-") as directory:
            path = Path(directory)
            code = path / "Inputs.krt"
            code.write_text(source)
            for level in (0,1,2,3):
                binary = path / f"Run{level}"
                subprocess.run([COMPILER, f"-O{level}", code, "-o", binary], cwd=path,
                               capture_output=True, check=True, timeout=60)
                subprocess.run([binary], capture_output=True, check=True, timeout=10)
            ir = path / "Inputs.ir"
            subprocess.run([COMPILER, "-O2", code, "target", "ir", "-o", ir], cwd=path,
                           capture_output=True, check=True, timeout=60)
            text = ir.read_text()
            for name, local, expected in (("Fold", "x", 1), ("Observe", "x", 2), ("Early", "x", 2),
                                          ("Global", "state", 2), ("Narrow", "x", 2)):
                match = re.search(rf"^function _ZN{len(name)}{name}E[^\n]*\n(.*?)(?=^function |\Z)",
                                  text, re.M | re.S)
                self.assertIsNotNone(match)
                self.assertEqual(len(re.findall(rf"^    {local} = copy ", match[1], re.M)), expected, match[1])


if __name__ == "__main__":
    unittest.main()
