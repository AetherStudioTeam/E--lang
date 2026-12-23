"""Regression tests for SelfHost frontend W4 fixes (diagnostics, memory, formatting)."""
import subprocess
import unittest

from Test.SelfHost.test_native_optimizer import COMPILER, LINKER, NativeCompilerFixture


class FrontendW4Tests(NativeCompilerFixture):
    def compile_source(self, name, source, level=0):
        path = self.work / f'{name}.krt'
        path.write_text(source, encoding='utf-8')
        binary = self.work / name
        result = self.run_process(
            [str(COMPILER), '--linker', str(LINKER), str(path), f'-O{level}', '-o', str(binary)],
            cwd=self.work, env=self.env, capture_output=True, text=True, timeout=120)
        return result, binary

    def test_print_runtime_formats_values(self):
        result, binary = self.compile_source('print-runtime', '''
int32 main(){
    print(42, " ", -7, " ", (uint128)18446744073709551623, " ", 1.5, " ", true, " ", (char)65);
    return 0;
}
''')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        run = subprocess.run([str(binary)], cwd=self.work, env=self.env, capture_output=True, timeout=15)
        self.assertEqual(run.returncode, 0, run.stderr)
        self.assertEqual(run.stdout, b'42 -7 18446744073709551623 1.5 True A\n')

    def test_generic_dispatch_constraint_failure_reports_diagnostic(self):
        source = '''class Base<T>{public virtual U Echo<U>(T key,U value) where U:class {return value;}}
class Derived:Base<int32>{public override U Echo<U>(int32 key,U value) where U:class {return value;}}
int32 main(){Derived d=new Derived();Base<int32> b=d;b.Echo<int32>(1,2);return 0;}
'''
        result, binary = self.compile_source('generic-dispatch-constraint', source)
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn('E_GENERIC_CONSTRAINT', result.stderr)
        self.assertNotIn('E_LOWER', result.stderr)
        self.assertRegex(result.stderr, r'generic-dispatch-constraint\.krt:3:54: E_GENERIC_CONSTRAINT:')
        self.assertFalse(binary.exists())

    def test_nested_type_path_resolves_and_runs(self):
        result, binary = self.compile_source('nested-type-path', '''
namespace Outer { class Inner { public int32 value=42; } }
int32 main(){ Outer.Inner x = new Outer.Inner(); int32 v = x.value; delete x; return v==42 ? 0 : 1; }
''')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        run = subprocess.run([str(binary)], cwd=self.work, env=self.env, capture_output=True, timeout=15)
        self.assertEqual(run.returncode, 0, run.stderr)


if __name__ == '__main__':
    unittest.main()
