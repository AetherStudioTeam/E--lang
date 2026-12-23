"""Regression tests for W4 repository docs, build configuration and compiler fixes."""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent
COMPILER = Path(os.environ.get("KRTC", ROOT / "Re.KrtC/build/KrtC")).resolve()
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))
import CheckStandards as standards


class W4DocsBuildRegressions(unittest.TestCase):
    def test_arklink_stub_header_documents_add_import(self):
        stub_path = ROOT / "Re.KrtC/StubInclude/ArkLink/Arklink.h"
        real_path = ROOT / "ArkLink/include/ArkLink/Arklink.h"
        stub = stub_path.read_text()
        real = real_path.read_text()
        self.assertIn("arklink_session_add_import", stub)
        self.assertIn("/** @brief Bind an undefined symbol to a dynamic library. */", stub)
        signature = re.search(r"ArkLinkResult arklink_session_add_import\([^;]*\);", real, re.S)
        self.assertIsNotNone(signature)
        normalized = re.sub(r"\s+", " ", signature.group(0))
        self.assertIn(normalized, re.sub(r"\s+", " ", stub))
        self.assertEqual(standards.check_rules(stub_path, stub, stub), ([], []))
        extended = stub.replace(
            "#ifdef __cplusplus\n}\n#endif",
            "/** @brief Test-only stub declaration. */\nArkLinkResult arklink_session_test_stub(void);\n\n"
            "#ifdef __cplusplus\n}\n#endif",
        )
        self.assertEqual(standards.check_rules(stub_path, extended, stub), ([], []))
        wrong_path = ROOT / "Re.KrtC/src/StandardsFixture.h"
        findings, _ = standards.check_rules(
            wrong_path,
            "#ifndef KRT_FIXTURE_H\n#define KRT_FIXTURE_H\n/** @brief Test. */\nint arklink_session_test_stub(void);\n#endif\n",
            "",
        )
        self.assertTrue(any("Krt-prefixed PascalCase" in finding for finding in findings), findings)

    def test_clang_format_config_matches_shared_rules(self):
        self.assertEqual((ROOT / ".clang-format").read_text(), (ROOT / "Test/Quality/ClangFormat.yaml").read_text())

    def test_issue_template_has_no_trailing_whitespace(self):
        text = (ROOT / ".github/ISSUE_TEMPLATE/config.yml").read_text()
        self.assertTrue(text.endswith("\n"))
        for number, line in enumerate(text.splitlines(), 1):
            self.assertEqual(line, line.rstrip(), f"trailing whitespace on line {number}")

    def test_krowriter_uses_krt_allocator(self):
        source = (ROOT / "Re.KrtC/src/Tools/KroWriter.c").read_text()
        code = "\n".join(line.split("//", 1)[0] for line in source.splitlines())
        for name in ("malloc", "calloc", "realloc", "free"):
            self.assertIsNone(re.search(r"(?<![A-Za-z0-9_])" + name + r"\s*\(", code), name)
        for macro in ("KRT_MALLOC(", "KRT_CALLOC(", "KRT_REALLOC(", "KRT_FREE("):
            self.assertIn(macro, source)
        runner = (ROOT / "Test/Quality/RunTests.py").read_text()
        self.assertIn('prefix + "Core/Memory/Allocator.c", prefix + "Tools/KroWriter.c"', runner)

    def test_krowriter_new_names_follow_standards(self):
        header = (ROOT / "Re.KrtC/src/Tools/KroWriter.h").read_text()
        source = (ROOT / "Re.KrtC/src/Tools/KroWriter.c").read_text()
        arm64 = (ROOT / "Re.KrtC/src/Compiler/Backend/Kro/Arm64/Arm64Codegen.c").read_text()
        self.assertIn("KrtPatchCode", header)
        self.assertIn("KrtPatchCode", source)
        self.assertIn("KrtPatchCode", arm64)
        self.assertIsNone(re.search(r"\bkro_patch_code\b", header + source + arm64))
        self.assertIn("KRT_KRO_RELOC_AARCH64_", header)
        self.assertIsNone(re.search(r"\bKRO_RELOC_AARCH64_", header + source + arm64))
        self.assertIn("KRT_KRO_RELOC_AARCH64_", arm64)

    def test_minios_acceptance_script_uses_pascal_case(self):
        self.assertTrue((ROOT / "Test/SelfHost/RunMiniosAcceptance.py").is_file())
        self.assertFalse((ROOT / "Test/SelfHost/run_minios_acceptance.py").exists())
        for relative in ("Docs/SelfHost/MiniOS.md", "Test/Quality/test_tooling_regressions.py",
                         "Test/SelfHost/test_w3_harness_regressions.py"):
            text = (ROOT / relative).read_text()
            self.assertIn("RunMiniosAcceptance.py", text, relative)
            self.assertNotIn("run_minios_acceptance.py", text, relative)

    def compile_program(self, source, error=None, extra_files=None):
        if not COMPILER.is_file():
            self.skipTest(f"KrtC compiler not found at {COMPILER}")
        with tempfile.TemporaryDirectory(prefix="kairote-w4-alias-") as directory:
            work = Path(directory)
            extra_files = extra_files or {}
            if not any(name.startswith("libs/") for name in extra_files) and (ROOT / "libs").is_dir():
                (work / "libs").symlink_to(ROOT / "libs")
            for relative, content in extra_files.items():
                target = work / relative
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_text(content)
            source_path = work / "Main.krt"
            binary = work / "Main"
            source_path.write_text(source)
            result = subprocess.run([str(COMPILER), str(source_path), "output", str(binary)], cwd=work,
                                    capture_output=True, text=True, timeout=60)
            output = result.stdout + result.stderr
            self.assertNotIn("[KrtMemoryError]", output, output + source)
            self.assertNotIn("AddressSanitizer", output, output + source)
            if error is not None:
                self.assertNotEqual(result.returncode, 0, output + source)
                self.assertIn(error, output, output + source)
                return
            self.assertEqual(result.returncode, 0, output + source)

    def test_using_alias_compiles_for_project_and_library_targets(self):
        self.compile_program("""namespace A {
    class Box {
        public int32 Value() { return 7; }
    }
}
using Chosen = A.Box;
int main() {
    Chosen b = new Chosen();
    return b.Value();
}
""")
        self.compile_program("""namespace A {
    class B {
        public static int32 Value() { return 3; }
    }
}
using Chosen = A.B;
int main() {
    return Chosen.Value();
}
""")
        self.compile_program("""namespace A {
    namespace B {
        class Box {
            public static int32 Value() { return 4; }
        }
    }
}
using Chosen = A.B;
int main() {
    return Chosen.Box.Value();
}
""")
        library = {"libs/Ext/A.krt": "namespace Ext;\npublic static class A { public static int32 Value() { return 9; } }\n"}
        self.compile_program("""using Alias = Ext;
int32 main() { return Alias.A.Value() == 9 ? 0 : 1; }
""", extra_files=library)
        self.compile_program("""using Alias = Ext.A;
int32 main() { return Alias.Value() == 9 ? 0 : 1; }
""", extra_files=library)
        self.compile_program("""using Alias = Ext.A;
int32 main() { Alias a = new Alias(); return 0; }
""", extra_files={"libs/Ext/A.krt": "namespace Ext;\npublic class A { public int32 Value() { return 9; } }\n"})

    def test_using_alias_rejects_missing_semicolon_and_wildcard_target(self):
        self.compile_program("""namespace A { class Box { } }
using Chosen = A.Box
int main() { return 0; }
""", error="expected ';' after using directive")
        self.compile_program("""namespace A { class Box { } }
using Chosen = A.*;
int main() { return 0; }
""", error="Using alias cannot target a wildcard namespace")


if __name__ == "__main__":
    unittest.main()
