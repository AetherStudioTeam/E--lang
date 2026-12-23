"""Compile and run ArkLink W3 low bug/memory/error-handling regressions under sanitizers."""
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


class ArkLinkW3Regressions(unittest.TestCase):
    def run_binary(self, command, arguments):
        subprocess.run(command, check=True, timeout=120)
        environment = dict(
            os.environ,
            ASAN_OPTIONS="detect_leaks=0:halt_on_error=1",
            UBSAN_OPTIONS="halt_on_error=1",
        )
        result = subprocess.run(arguments, env=environment, capture_output=True, text=True, timeout=60)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_arklink_w3_regressions(self):
        libdir = library_dir()
        if libdir is None:
            self.skipTest("build ArkLink first")
        with tempfile.TemporaryDirectory(prefix="kairote-arklink-w3-") as directory:
            binary = Path(directory) / "test_arklink_w3_regressions"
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
                str(HERE / "test_arklink_w3_regressions.c"),
                "-L" + str(libdir),
                "-larklink",
                "-lm",
                "-lpthread",
                "-o",
                str(binary),
            ]
            self.run_binary(command, [str(binary), directory])

    def test_arklink_w3_debug_allocation(self):
        with tempfile.TemporaryDirectory(prefix="kairote-arklink-w3-debug-") as directory:
            binary = Path(directory) / "test_arklink_w3_debug_alloc"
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
                str(HERE / "test_arklink_w3_debug_alloc.c"),
                "-o",
                str(binary),
            ]
            self.run_binary(command, [str(binary)])


if __name__ == "__main__":
    unittest.main()
