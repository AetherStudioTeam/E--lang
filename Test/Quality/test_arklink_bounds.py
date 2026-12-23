"""Compile and run ArkLink dynamic-ELF and loader bounds regressions under sanitizers."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent

SOURCES = [
    "ArkLink/src/Backend/BackendCommon.c",
    "ArkLink/src/Backend/BackendElfDynamic.c",
    "ArkLink/src/Core/HostFiles.c",
    "ArkLink/src/Loader/Loader.c",
    "ArkLink/src/Loader/LoaderCoff.c",
    "ArkLink/src/Loader/LoaderElf.c",
    "ArkLink/src/Loader/LoaderKro.c",
]


class ArklinkBounds(unittest.TestCase):
    def test_dynamic_arch_and_loader_bounds(self):
        with tempfile.TemporaryDirectory(prefix="kairote-arklink-bounds-") as directory:
            binary = Path(directory) / "test_arklink_bounds"
            command = [
                os.environ.get("CC", "cc"), "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
                "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
                "-I" + str(ROOT / "ArkLink/include"),
                str(HERE / "test_arklink_bounds.c"),
                *[str(ROOT / name) for name in SOURCES],
                "-o", str(binary),
            ]
            subprocess.run(command, check=True, timeout=60)
            environment = dict(os.environ, ASAN_OPTIONS="detect_leaks=0:halt_on_error=1", UBSAN_OPTIONS="halt_on_error=1")
            result = subprocess.run([str(binary), directory], env=environment, capture_output=True, text=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
