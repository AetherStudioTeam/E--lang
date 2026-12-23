"""Compile and run ArkLink W4 regression checks under sanitizers."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent


def library_dir():
    for candidate in (ROOT / "build/ArkLink", ROOT / "ArkLink/build"):
        if (candidate / "libarklink.a").is_file():
            return candidate
    return None


class ArkLinkW4Regressions(unittest.TestCase):
    def test_arklink_w4_regressions(self):
        libdir = library_dir()
        if libdir is None:
            self.skipTest("build ArkLink first")
        with tempfile.TemporaryDirectory(prefix="kairote-arklink-w4-") as directory:
            binary = Path(directory) / "test_arklink_w4_regressions"
            command = [
                os.environ.get("CC", "cc"),
                "-std=gnu11",
                "-O1",
                "-g",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-fsanitize=address,undefined",
                "-fno-omit-frame-pointer",
                "-I" + str(ROOT / "ArkLink/include"),
                str(HERE / "test_arklink_w4_regressions.c"),
                "-L" + str(libdir),
                "-larklink",
                "-lm",
                "-lpthread",
                "-o",
                str(binary),
            ]
            subprocess.run(command, check=True, timeout=120)
            environment = dict(
                os.environ,
                ASAN_OPTIONS="detect_leaks=0:halt_on_error=1",
                UBSAN_OPTIONS="halt_on_error=1",
            )
            result = subprocess.run(
                [str(binary), directory], env=environment, capture_output=True, text=True, timeout=60
            )
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_version_json_final_newline(self):
        self.assertTrue((ROOT / "ArkLink/Version.json").read_bytes().endswith(b"\n"))


if __name__ == "__main__":
    unittest.main()
