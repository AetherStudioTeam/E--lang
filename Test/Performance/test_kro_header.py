"""Regression checks for KRO v2 header parsing in the native comparison harness."""
import importlib.util
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
KRTC = Path(os.environ.get("KRTC", ROOT / "Re.KrtC/build/KrtC")).resolve()

SPEC = importlib.util.spec_from_file_location("CodegenComparisonRun", HERE / "CodegenComparison/Run.py")
NATIVE = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(NATIVE)


def synthetic_kro():
    text = bytes.fromhex("90 90 90 90 90 90 90 90")
    rodata = b"\x01\x02\x03\x04"
    data = b"\x05\x06"
    names = [b"_ZN3FibEi", b"_KRT_RUNTIME9_L_Callee"]
    strings = b"\0" + b"\0".join(names) + b"\0"
    offsets, position = [], 1
    for name in names:
        offsets.append(position)
        position += len(name) + 1
    assert position == len(strings)
    symbols = struct.pack("<8I", offsets[0], 0, len(text), 1, 1, 1, 0, 0)
    symbols += struct.pack("<8I", offsets[1], 0, 0, 0, 1, 0, 0, 0)
    relocations = (struct.pack("<IIIi", 2, 1, 2, 0)
                   + struct.pack("<IIIi", 0, 1, 3, -4)
                   + struct.pack("<IIIi", 0, 1, 3, 0))
    header = struct.pack(
        "<17I", 0x004F524B, 2, 0, 0, len(text), len(rodata), len(data), 16,
        1, 1, 0, 1, 8, len(names), len(strings), 3, 0x8664)
    return header + text + rodata + data + symbols + relocations + strings, text


class KroHeaderChecks(unittest.TestCase):
    def test_v2_header_with_bss_relocations_parses(self):
        content, text = synthetic_kro()
        details = {"code_bytes": len(text), "instructions": [{"bytes": [f"{byte:02x}" for byte in text]}]}
        with tempfile.TemporaryDirectory(prefix="kairote-kro-", dir=ROOT) as directory:
            work = Path(directory)
            kro, binary, artifacts = work / "Synthetic.kro", work / "Synthetic.elf", work / "Artifacts"
            binary.write_bytes(b"")
            artifacts.mkdir()
            kro.write_bytes(content)
            with mock.patch.object(NATIVE, "checked", return_value=""):
                check = NATIVE.check_kro(kro, binary, details, artifacts)
        self.assertTrue(check["identical_except_relocations"])
        self.assertEqual(check["function_text_offset"], 0)
        self.assertEqual([item["symbol"] for item in check["relocations"]], ["_KRT_RUNTIME9_L_Callee"])
        self.assertEqual(check["relocations"][0]["type"], 2)
        self.assertEqual(check["relocations"][0]["width"], 4)

    def test_section_size_mismatch_reports_actual_fields(self):
        content, text = synthetic_kro()
        broken = content[:-3]
        details = {"code_bytes": len(text), "instructions": [{"bytes": [f"{byte:02x}" for byte in text]}]}
        with tempfile.TemporaryDirectory(prefix="kairote-kro-", dir=ROOT) as directory:
            work = Path(directory)
            kro, binary, artifacts = work / "Broken.kro", work / "Broken.elf", work / "Artifacts"
            binary.write_bytes(b"")
            artifacts.mkdir()
            kro.write_bytes(broken)
            with self.assertRaises(RuntimeError) as caught:
                NATIVE.check_kro(kro, binary, details, artifacts)
        message = str(caught.exception)
        self.assertIn("Unexpected KRO section sizes", message)
        self.assertIn("file=", message)
        self.assertIn("strings=", message)

    @unittest.skipUnless(KRTC.is_file() and sys.platform.startswith("linux"), "requires Linux KrtC and GNU objdump")
    def test_compiled_fib_kro_matches_linker_bytes(self):
        with tempfile.TemporaryDirectory(prefix="kairote-kro-", dir=ROOT) as directory:
            work = Path(directory)
            program, binary = work / "KrtFib35.krt", work / "KrtFib35.elf"
            shutil.copy2(HERE / "Runtime/test_fib35.krt", program)
            built = subprocess.run([str(KRTC), "--keep-temp", str(program), "output", str(binary)], cwd=work,
                                   capture_output=True, text=True, timeout=60)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            kro = program.with_suffix(".kro")
            self.assertTrue(kro.is_file())
            details = NATIVE.save_disassembly(binary, NATIVE.FIB_SYMBOL, work / "KrtFib35")
            artifacts = work / "Artifacts"
            artifacts.mkdir()
            check = NATIVE.check_kro(kro, binary, details, artifacts)
            self.assertTrue(check["identical_except_relocations"])
            self.assertEqual(check["code_bytes"], details["code_bytes"])


if __name__ == "__main__":
    unittest.main()
