"""Regression tests for SelfHost IR/backend W3 low fixes."""
from pathlib import Path
import subprocess
import tempfile
import unittest

from Test.SelfHost.test_contract import ROOT, KRTC, seed_source_bundle


class W3IrRegressionTests(unittest.TestCase):
    def test_ir_and_kro_low_fixes(self):
        parts = [str(path.relative_to(ROOT)) for path in sorted(p for p in (ROOT / "SelfHost").rglob("*.krt") if p.name != "project.krt") if path.name not in {"Main.krt", "project.krt"}]
        parts.append("Test/SelfHost/test_w3_ir_regressions.krt")
        with tempfile.TemporaryDirectory(prefix="krt-w3-ir-") as directory:
            work = Path(directory)
            source = work / "W3Ir.krt"
            source.write_text(seed_source_bundle(ROOT / part for part in parts))
            binary = work / "w3-ir"
            build = subprocess.run([str(KRTC), "-O2", str(source), "output", str(binary)],
                                   cwd=work, capture_output=True, text=True, timeout=300)
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            result = subprocess.run([str(binary)], cwd=work, capture_output=True, text=True, timeout=30)
            self.assertEqual(result.returncode, 0, f"probe returned {result.returncode}")


if __name__ == "__main__":
    unittest.main()
