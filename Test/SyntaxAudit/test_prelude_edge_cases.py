"""Edge-case regressions for the SyntaxAudit prelude helpers around INT32_MIN."""
import os
from pathlib import Path
import resource
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent
COMPILER = Path(os.environ.get("KRTC", ROOT / "Re.KrtC/build/KrtC")).resolve()
VALUES = [-2147483648, -2147483647, -12345, -1, 0, 7, 2147483647]


def no_core():
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))


class PreludeEdgeCases(unittest.TestCase):
    def run_prelude(self, prelude, harness):
        with tempfile.TemporaryDirectory(prefix="kairote-prelude-") as directory:
            work = Path(directory)
            source = work / "Main.krt"
            source.write_text(harness)
            binary = work / "Program"
            compiled = subprocess.run([str(COMPILER), str(HERE / prelude), str(source), "output", str(binary)],
                                      cwd=work, capture_output=True, text=True, timeout=30)
            output = compiled.stdout + compiled.stderr
            self.assertEqual(compiled.returncode, 0, output)
            executed = subprocess.run([str(binary)], capture_output=True, timeout=5, preexec_fn=no_core)
            self.assertEqual(executed.returncode, 0, executed.stderr)
            return executed.stdout.decode()

    def test_outint_handles_int32_min_and_boundaries(self):
        harness = "function main() {\n" + "\n".join(f"OutInt({value}); OutNL();" for value in VALUES) + "\n}\n"
        self.assertEqual(self.run_prelude("Prelude.krt", harness), "\n".join(map(str, VALUES)) + "\n")

    def test_printnum_handles_int32_min_and_boundaries(self):
        harness = "function main() {\n" + "\n".join(
            f'PrintNum({value}); P("\\n", 1);' for value in VALUES) + "\n}\n"
        self.assertEqual(self.run_prelude("Prelude2.krt", harness), "\n".join(map(str, VALUES)) + "\n")


if __name__ == "__main__":
    unittest.main()
