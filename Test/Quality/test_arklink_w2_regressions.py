"""Run ArkLink W2 regression checks and verify diagnostic/naming decisions."""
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


class ArkLinkW2Regressions(unittest.TestCase):
    def test_diagnostic_prefixes(self):
        for name in (
            "ArkLink/src/Backend/BackendCommon.c",
            "ArkLink/src/Backend/BackendElf.c",
            "ArkLink/src/Backend/BackendPe.c",
            "ArkLink/src/Loader/LoaderElf.c",
        ):
            source = (ROOT / name).read_text()
            self.assertNotIn('"ArkLink: ', source, name)
            self.assertIn("[KrtError]", source, name)
        self.assertIn("[KRT_WARNING]", (ROOT / "ArkLink/src/Backend/BackendPe.c").read_text())
        self.assertIn("[KRT_WARNING]", (ROOT / "ArkLink/src/Loader/LoaderElf.c").read_text())

    def test_build_minios_renamed(self):
        self.assertTrue((ROOT / "ArkLink/BuildMinios.sh").is_file())
        self.assertFalse((ROOT / "ArkLink/build_minios.sh").exists())
        document = (ROOT / "Docs/SelfHost/MiniOS.md").read_text()
        self.assertIn("ArkLink/BuildMinios.sh", document)
        self.assertNotIn("ArkLink/build_minios.sh", document)

    def test_arklink_w2_regressions(self):
        libdir = library_dir()
        if libdir is None:
            self.skipTest("build ArkLink first")
        with tempfile.TemporaryDirectory(prefix="kairote-arklink-w2-") as directory:
            binary = Path(directory) / "test_arklink_w2_regressions"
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
                str(HERE / "test_arklink_w2_regressions.c"),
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


if __name__ == "__main__":
    unittest.main()
