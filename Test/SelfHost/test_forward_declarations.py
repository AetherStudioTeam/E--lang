"""Function forward declarations share the matching definition."""
from Test.SelfHost.test_native_optimizer import NativeCompilerFixture, COMPILER, LINKER


class ForwardDeclarationTests(NativeCompilerFixture):
    def compile_failure(self, source, name):
        path = self.work / f"{name}.krt"
        path.write_text(source)
        output = self.work / f"{name}.kro"
        result = self.run_process(
            [str(COMPILER), "--linker", str(LINKER), str(path), "-c", "-o", str(output)],
            cwd=self.work, env=self.env, capture_output=True, text=True, timeout=60)
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertFalse(output.exists())
        return result.stdout + result.stderr

    def test_forward_declaration_merges_with_definition(self):
        self.execute('''
int64 Helper(int64 x);
int64 Helper(int64 x) { return x + 1; }
int32 main() { return Helper(41) == 42 ? 0 : 1; }
''')
        self.execute('''
int64 Helper(int64 x) { return x + 1; }
int64 Helper(int64 x);
int32 main() { return Helper(41) == 42 ? 0 : 1; }
''')
        self.execute('''
int64 Helper(int64 x);
int32 Use() { return Helper(41); }
int64 Helper(int64 y) { return y + 1; }
int32 main() { return Use() == 42 ? 0 : 1; }
''')
        self.execute('''
T Identity<T>(T x);
T Identity<T>(T x) { return x; }
int32 main() { return Identity<int32>(42) == 42 ? 0 : 1; }
''')
        self.execute('''
int64 Helper(int64 x);
int64 Helper(int64 x) { return x; }
int64 Helper(int32 x) { return x; }
int32 main() { return Helper((int64)41) == 41 ? 0 : 1; }
''')

    def test_forward_declaration_across_imported_files(self):
        (self.work / "helper.krt").write_text("int64 Helper(int64 x) { return x + 1; }\n")
        self.execute('''
import "helper.krt";
int64 Helper(int64 x);
int32 main() { return Helper(41) == 42 ? 0 : 1; }
''')
        (self.work / "helper-decl.krt").write_text("int64 Helper(int64 x);\n")
        self.execute('''
import "helper-decl.krt";
int64 Helper(int64 x) { return x + 1; }
int32 main() { return Helper(41) == 42 ? 0 : 1; }
''')

    def test_duplicate_definition_reports_symbol_name(self):
        diagnostics = self.compile_failure('''
int64 Helper(int64 x) { return x; }
int64 Helper(int64 x) { return x + 1; }
int32 main() { return 0; }
''', "duplicate")
        self.assertIn("E_MODULE", diagnostics)
        self.assertIn("Helper", diagnostics)
        diagnostics = self.compile_failure('''
int64 Helper(int64 x);
int64 Helper(int64 x) { return x; }
int64 Helper(int64 x) { return x + 1; }
int32 main() { return 0; }
''', "duplicate-after-declaration")
        self.assertIn("E_MODULE", diagnostics)
        self.assertIn("Helper", diagnostics)

    def test_declaration_definition_signature_mismatch_is_rejected(self):
        cases = {
            "parameter-type": "int64 Helper(int64 x);\nint64 Helper(int32 x) { return x; }\nint32 main() { return 0; }",
            "parameter-count": "int64 Helper(int64 x);\nint64 Helper(int64 x, int64 y) { return x; }\nint32 main() { return 0; }",
            "return-type": "int64 Helper(int64 x);\nint32 Helper(int64 x) { return 0; }\nint32 main() { return 0; }",
            "reference": "int64 Helper(ref int64 x);\nint64 Helper(int64 x) { return x; }\nint32 main() { return 0; }",
        }
        for name, source in cases.items():
            with self.subTest(name=name):
                diagnostics = self.compile_failure(source, f"mismatch-{name}")
                self.assertIn("E_MODULE", diagnostics)
                self.assertIn("Helper", diagnostics)

    def test_declaration_only_keeps_existing_rejection(self):
        diagnostics = self.compile_failure('''
int64 Helper(int64 x);
int32 main() { return 0; }
''', "declaration-only")
        self.assertIn("E_LOWER", diagnostics)
        diagnostics = self.compile_failure('''
int64 Helper(int64 x);
int32 main() { return Helper(1) == 2 ? 0 : 1; }
''', "declaration-only-called")
        self.assertIn("E_LOWER", diagnostics)
