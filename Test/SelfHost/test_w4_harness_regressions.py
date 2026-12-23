"""Regression tests for W4 SelfHost harness guards, fixtures and bootstrap deferral."""
import ast
from pathlib import Path
import tempfile
import unittest

from Test.SelfHost import Bootstrap

ROOT = Path(__file__).resolve().parents[2]


class BootstrapDeferredToolTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory(prefix="krt-bootstrap-deferred-")
        self.addCleanup(self.directory.cleanup)
        self.original = (Bootstrap.KRTC, Bootstrap.ARKLINK)
        self.addCleanup(self.restore)
        Bootstrap.KRTC = Path(self.directory.name) / "missing-seed"
        Bootstrap.ARKLINK = Path(self.directory.name) / "missing-linker"

    def restore(self):
        Bootstrap.KRTC, Bootstrap.ARKLINK = self.original

    def test_construction_defers_missing_seed_and_linker_until_use(self):
        build = Bootstrap.Bootstrap(Path(self.directory.name) / "work")
        self.assertNotIn("seed_sha256", build.report)
        self.assertNotIn("linker_sha256", build.report)
        with self.assertRaisesRegex(RuntimeError, "Cannot verify artifact"):
            build.seed()
        with self.assertRaisesRegex(RuntimeError, "Cannot verify artifact"):
            build.compile(Path(self.directory.name) / "compiler", "int32 main(){return 0;}", "probe")


class ParserProbeCollectionTests(unittest.TestCase):
    def test_parser_probe_methods_only_collect_ast(self):
        path = ROOT / "Test/SelfHost/test_parser.py"
        tree = ast.parse(path.read_text(encoding="utf-8"))
        classes = {node.name: node for node in tree.body if isinstance(node, ast.ClassDef)}
        self.assertIn("SeedParserTests", classes)
        self.assertIn("test_seed_executes_function_cast_typed_stackalloc_and_ordered_names",
                      {item.name for item in classes["SeedParserTests"].body if isinstance(item, ast.FunctionDef)})
        for item in classes["ParserTests"].body:
            if isinstance(item, ast.FunctionDef) and item.name.startswith("test_"):
                calls = {node.func.attr for node in ast.walk(item)
                         if isinstance(node, ast.Call) and isinstance(node.func, ast.Attribute)}
                self.assertIn("check_ast", calls, item.name)


class FixtureFormatTests(unittest.TestCase):
    def test_numeric_fixtures_use_four_space_indentation_and_final_newline(self):
        for path in sorted((ROOT / "Test/SelfHost/fixtures/numeric").glob("*.krt")):
            with self.subTest(fixture=path.name):
                text = path.read_text(encoding="utf-8")
                self.assertTrue(text.endswith("\n"), path.name)
                for number, line in enumerate(text.splitlines(), 1):
                    leading = len(line) - len(line.lstrip(" "))
                    self.assertEqual(leading % 4, 0, f"{path.name}:{number}: {line!r}")

    def test_literal_rounding_body_is_indented_inside_unsafe_block(self):
        lines = (ROOT / "Test/SelfHost/fixtures/numeric/literal_rounding.krt").read_text(encoding="utf-8").splitlines()
        self.assertEqual(lines[0], "int32 main(){unsafe(using krt.mem;){")
        self.assertTrue(all(line.startswith("        ") for line in lines[1:]))

    def test_contract_fixture_line_93_is_indented(self):
        lines = (ROOT / "Test/SelfHost/test_contract.krt").read_text(encoding="utf-8").splitlines()
        self.assertTrue(lines[92].startswith("    if (!KrtKroEmitConstantHelperCall"), lines[92])


if __name__ == "__main__":
    unittest.main()
