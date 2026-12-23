"""Large-module KRO text emission capacity regressions."""
from pathlib import Path
import subprocess
import tempfile
import unittest

from Test.SelfHost.Bootstrap import KRTC, seed_support

ROOT = Path(__file__).resolve().parents[2]


class LargeModuleEmitTests(unittest.TestCase):
    def test_many_functions_emit_within_text_limit(self):
        with tempfile.TemporaryDirectory(prefix="krt-large-emit-") as directory:
            work = Path(directory)
            parts = [path.read_text() for path in sorted(p for p in (ROOT / "SelfHost").rglob("*.krt")
                                                         if p.name != "project.krt")
                     if path.name not in {"Main.krt", "project.krt"}]
            parts.extend(path.read_text() for path in seed_support())
            body = """
int32 main() {
    KrtNativeModule m = new KrtNativeModule();
    KrtKroObject o = new KrtKroObject();
    if (!KrtNativeInit(m)) { return 1; }
    int32 total = 90000;
    if (!KrtNativeReserveFunctions(m, total)) { return 2; }
    m.function_count = total; m.entry = 0;
    int32 function_index = 0;
    while (function_index < total) {
        m.starts[function_index] = m.count;
        m.local_counts[function_index] = 0;
        m.parameter_counts[function_index] = 0;
        KrtNativeEmit(m, (int32)KrtNativeOp.Const, function_index, 0);
        KrtNativeEmit(m, (int32)KrtNativeOp.Return, 0, 1);
        function_index = function_index + 1;
    }
    if (!KrtKroEmitNativeModule(m, o)) { return 3; }
    if (!KrtKroObjectIsValid(o) || o.text_size <= 0 || o.text_size > 67108864) { return 4; }
    KrtKroObject t = new KrtKroObject();
    if (!KrtKroBeginText(t, 1)) { return 5; }
    if (!KrtKroEmitTextU32(t, 0, 305419896)) { return 6; }
    int32 index = 0;
    while (index < 6000) {
        if (!KrtKroEmitTextByte(t, index + 4, (index * 7) & 255)) { return 7; }
        index = index + 1;
    }
    if (t.text_size != 6004) { return 8; }
    index = 0;
    while (index < 6004) {
        int32 expected = index < 4 ? ((305419896 >> (index * 8)) & 255) : (((index - 4) * 7) & 255);
        int32 actual = (t.text_words[index / 4] >> ((index % 4) * 8)) & 255;
        if (actual != expected) { return 9; }
        index = index + 1;
    }
    if (KrtKroEmitTextByte(t, 67108864, 1)) { return 10; }
    return 0;
}
"""
            source = work / "large_emit.krt"
            source.write_text("\n".join(parts) + body)
            emitter = work / "emitter"
            build = subprocess.run([str(KRTC), "-O2", str(source), "output", str(emitter)],
                                   cwd=work, capture_output=True, text=True, timeout=180)
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            result = subprocess.run([str(emitter)], cwd=work, capture_output=True, text=True, timeout=120)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
