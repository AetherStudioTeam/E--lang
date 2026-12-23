"""Regression checks for ArkLink CLI parsing of --import options."""
import os
from pathlib import Path
import platform
import struct
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
LINKER = Path(os.environ.get("ARKLINK", ROOT / "build/ArkLink/ArkLink"))
if not LINKER.is_file():
    LINKER = ROOT / "ArkLink/build/ArkLink"


@unittest.skipUnless(LINKER.is_file(), "build ArkLink first")
class CliImportParsing(unittest.TestCase):
    def run_linker(self, *arguments):
        return subprocess.run([str(LINKER), *arguments], capture_output=True, text=True, timeout=30)

    def test_import_option_consumed_as_value_does_not_crash(self):
        for arguments in (["missing.kro", "-o", "--import"], ["missing.kro", "--entry", "--import"]):
            with self.subTest(arguments=arguments):
                result = self.run_linker(*arguments)
                self.assertGreater(result.returncode, 0, result.stdout + result.stderr)
                self.assertNotIn("Segmentation fault", result.stderr)

    def test_trailing_import_option_requires_argument(self):
        for option in ("--import", "--import-data"):
            with self.subTest(option=option):
                result = self.run_linker("missing.kro", option)
                self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
                self.assertIn("requires an argument", result.stderr)

    def test_arm64_dynamic_output_is_rejected_but_static_succeeds(self):
        with tempfile.TemporaryDirectory(prefix="kairote-arklink-arm64-") as directory:
            work = Path(directory)
            kro = work / "arm64.kro"
            text = struct.pack("<I", 0xD65F03C0)
            strings = b"_start\0"
            header = struct.pack("<17I", 0x004F524B, 2, 0, 0, len(text), 0, 0, 0, 0, 0, 0, 0, 8, 1, len(strings), 0, 0xAA64)
            symbol = struct.pack("<8I", 0, 0, len(text), 1, 1, 1, 0, 0)
            kro.write_bytes(header + text + symbol + strings)
            shared = work / "arm64.so"
            result = self.run_linker(str(kro), "--target", "elf", "--shared", "-o", str(shared))
            self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
            self.assertFalse(shared.exists())
            self.assertIn("Backend linking failed", result.stdout + result.stderr)
            static = work / "arm64"
            result = self.run_linker(str(kro), "--target", "elf", "-o", str(static))
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            image = static.read_bytes()
            self.assertEqual(image[:4], b"\x7fELF")
            self.assertEqual(int.from_bytes(image[18:20], "little"), 183)

    @unittest.skipUnless(platform.system() == "Linux", "requires an ELF object input")
    def test_import_options_collected_in_single_pass(self):
        with tempfile.TemporaryDirectory(prefix="kairote-arklink-cli-") as directory:
            work = Path(directory)
            source = work / "imports.c"
            source.write_text("extern long labs(long);\nlong call_labs(long value) { return labs(value) + 1; }\n")
            obj = work / "imports.o"
            compiled = subprocess.run(
                ["cc", "-c", "-O2", "-fno-pic", "-fno-pie", "-fno-stack-protector", str(source), "-o", str(obj)],
                capture_output=True, text=True, timeout=30)
            self.assertEqual(compiled.returncode, 0, compiled.stderr)
            output = work / "imports.so"
            result = self.run_linker(str(obj), "--target", "elf", "--shared", "--import", "libc.so.6:labs",
                                     "-o", str(output))
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            image = output.read_bytes()
            self.assertEqual(image[:4], b"\x7fELF")
            self.assertEqual(int.from_bytes(image[18:20], "little"), 62)
            result = self.run_linker(str(obj), "--target", "elf", "--shared", "--import-data", "libc.so.6:environ",
                                     "-o", str(output))
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
