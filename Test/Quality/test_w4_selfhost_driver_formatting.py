"""Regression checks for the W4 SelfHost driver/pipeline/platform/runtime formatting."""
import re
import subprocess
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
FILES = (
    "SelfHost/Compiler/Build/BuildSystem.krt",
    "SelfHost/Compiler/Pipeline/CompilerPipeline.krt",
    "SelfHost/Compiler/Driver/Driver.krt",
    "SelfHost/Runtime/ForeignProgram.krt.inc",
    "SelfHost/Bootstrap/HostLinux.krt.inc",
    "SelfHost/Runtime/HostMiniOS.krt.inc",
    "SelfHost/Runtime/HostWindows.krt.inc",
    "SelfHost/Runtime/ManagedGcProgram.krt.inc",
    "SelfHost/Runtime/ManagedGcWindowsProgram.krt.inc",
    "SelfHost/Runtime/ManagedProgram.krt.inc",
    "SelfHost/Compiler/Driver/PackageHash.krt",
    "SelfHost/Compiler/Driver/PackageRegistry.krt",
    "SelfHost/Compiler/Driver/PackageVersion.krt",
    "SelfHost/Compiler/Driver/Packages.krt",
    "SelfHost/Compiler/Platform/PlatformAbstraction.krt",
    "SelfHost/Runtime/PlatformLinux.krt.inc",
    "SelfHost/Runtime/PlatformMiniOS.krt.inc",
    "SelfHost/Runtime/PlatformWindows.krt.inc",
    "SelfHost/Compiler/Driver/ProjectUnits.krt",
    "SelfHost/Compiler/Driver/Project.krt",
    "SelfHost/Compiler/Pipeline/RuntimeSource.krt",
    "SelfHost/Compiler/Driver/SourceIdentity.krt",
    "SelfHost/Compiler/Driver/SourceImports.krt",
    "SelfHost/Compiler/Driver/SourceProvenance.krt",
    "SelfHost/Bootstrap/Stage0Linux.krt.inc",
    "SelfHost/Compiler/Driver/WeakRuntime.krt",
)


def code_only(line):
    line = re.sub(r'"(?:\\.|[^"\\])*"', '""', line)
    line = re.sub(r"'(?:\\.|[^'\\])*'", "''", line)
    return re.sub(r'//.*', '', line)


class SelfHostDriverFormattingTests(unittest.TestCase):
    def test_no_single_line_control_blocks(self):
        for name in FILES:
            for number, line in enumerate((ROOT / name).read_text(encoding="utf-8").splitlines(), 1):
                code = code_only(line)
                self.assertIsNone(re.search(r'\bif\s*\([^;{}]*\)\s*\{[^{}]*\}', code),
                                  f"{name}:{number}: single-line if block")
                self.assertIsNone(re.search(r'\b(while|for|foreach)\s*\([^;{}]*\)\s*\{[^{}]*\}', code),
                                  f"{name}:{number}: single-line loop block")

    def test_no_multi_statement_lines(self):
        for name in FILES:
            for number, line in enumerate((ROOT / name).read_text(encoding="utf-8").splitlines(), 1):
                code = code_only(line)
                depth = 0
                semicolons = 0
                for character in code:
                    if character in "([":
                        depth += 1
                    elif character in ")]":
                        depth = max(0, depth - 1)
                    elif character == ";" and depth == 0:
                        semicolons += 1
                self.assertLess(semicolons, 2, f"{name}:{number}: multiple statements on one line")

    def test_column_limit_except_long_string_literals(self):
        for name in FILES:
            for number, line in enumerate((ROOT / name).read_text(encoding="utf-8").splitlines(), 1):
                if len(line) <= 120:
                    continue
                literals = re.findall(r'"(?:\\.|[^"\\])*"', line)
                self.assertTrue(any(len(literal) > 100 for literal in literals),
                                f"{name}:{number}: line exceeds 120 columns")

    def test_braces_follow_kr_style(self):
        for name in FILES:
            for number, line in enumerate((ROOT / name).read_text(encoding="utf-8").splitlines(), 1):
                code = code_only(line).strip()
                if not code:
                    continue
                self.assertFalse(code.startswith("{"), f"{name}:{number}: opening brace at line start")
                if "}" in code and code != "}":
                    self.assertRegex(code, r'^\}\s*(else|catch|finally|while)\b',
                                     f"{name}:{number}: closing brace shares a line")

    def test_embedded_runtime_sources_are_current(self):
        result = subprocess.run([sys.executable, str(ROOT / "SelfHost/Runtime/Embed.py")],
                                capture_output=True, text=True, timeout=60)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
