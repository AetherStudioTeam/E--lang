"""Regression coverage for W2 semantic analyzer fixes (KAIR-79)."""
import os
from pathlib import Path
import resource
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
COMPILER = Path(os.environ.get('KRTC', ROOT / 'Re.KrtC/build/KrtC')).resolve()


def no_core():
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))


class SemanticRegressions(unittest.TestCase):
    def check(self, source, error=None, flags=(), expected_exit=0, env=None):
        with tempfile.TemporaryDirectory(prefix='kairote-semantic-') as directory:
            work = Path(directory)
            link = work / 'libs'
            if not link.exists():
                os.symlink(ROOT / 'libs', link, target_is_directory=True)
            src, binary = work / 'Main.krt', work / 'Main'
            src.write_text(source)
            run_env = os.environ.copy()
            if env:
                run_env.update(env)
            result = subprocess.run([str(COMPILER), *flags, str(src), 'output', str(binary)],
                                    cwd=work, capture_output=True, text=True, timeout=30, env=run_env)
            output = result.stdout + result.stderr
            self.assertNotIn('AddressSanitizer', output, output)
            self.assertNotIn('[KrtMemoryError]', output, output)
            self.assertNotIn('runtime error:', output, output)
            if error:
                self.assertGreater(result.returncode, 0, source + output)
                self.assertIn(error, output, output)
                self.assertFalse(binary.exists(), output)
            else:
                self.assertEqual(result.returncode, 0, output + source)
                result = subprocess.run([str(binary)], capture_output=True, timeout=5, preexec_fn=no_core)
                self.assertEqual(result.returncode, expected_exit, f'exit={result.returncode}\n{source}')

    def test_let_scope_rules(self):
        self.check('let int32 x = 1; int main(){ return 0; }', error='let cannot be used at global scope')
        self.check('namespace N { let int32 x = 1; } int main(){ return 0; }',
                   error='let cannot be used at global scope')
        self.check('class C { let int32 x = 1; } int main(){ return 0; }',
                   error='let cannot be used at global scope')
        self.check('int main(){ let int32 x = 3; return x == 3 ? 0 : 1; }')

    def test_auto_void_and_static_validation(self):
        self.check('void f(){} int main(){ var x = f(); return 0; }',
                   error='Cannot declare a variable of type void')
        self.check('static void x; int main(){ return 0; }', error='Cannot declare a variable of type void')
        self.check('static NoSuchType x; int main(){ return 0; }', error='Undefined type: NoSuchType')
        self.check('static int32* p; int main(){ return 0; }',
                   error="Pointer variable 'p' requires unsafe")
        self.check('int main(){ unsafe(using krt.mem;){ static int32* p; } return 0; }',
                   error='Non-nullable pointer requires an initializer')
        self.check('static var x = 1; int main(){ return x == 1 ? 0 : 1; }')
        self.check('static int32 count; int main(){ return count == 0 ? 0 : 1; }')
        self.check('static int32[] items = [1, 2]; int main(){ return items.Length == 2 ? 0 : 1; }')

    def test_analysis_order_static_before_class(self):
        self.check('''
            class C { int32 f() { return g; } }
            static int32 g = 7;
            int main(){ C c = new C(); return c.f() == 7 ? 0 : 1; }
        ''')
        self.check('''
            static int32 a = b + 1;
            static int32 b = 4;
            int main(){ return 0; }
        ''')

    def test_bodyless_declarations_and_entry_point(self):
        self.check('int32 f(); int32 f(){ return 7; } int main(){ return f() == 7 ? 0 : 1; }')
        self.check('int32 main(); int32 main(){ return 0; }')
        self.check('int32 f(); int32 f(); int32 f(){ return 0; } int main(){ return f(); }')

    def test_duplicate_parameter_is_analyzer_error(self):
        self.check('int32 f(int32 x, int32 x){ return x; } int main(){ return 0; }',
                   error="Duplicate parameter 'x'")
        self.check('int32 f(int32 x, int32 y){ return x + y; } int main(){ return f(1, 2) == 3 ? 0 : 1; }')

    def test_do_while_and_ternary_conditions_require_bool(self):
        self.check('int main(){ do { } while (5); return 0; }', error='Condition must be of type bool')
        self.check('int main(){ int32 x = 5 ? 1 : 2; return x; }', error='Condition must be of type bool')
        self.check('int main(){ int32 i = 0; do { i++; } while (i < 3); int32 x = i == 3 ? 1 : 2; return x == 1 ? 0 : 1; }')

    def test_ternary_branch_compatibility(self):
        self.check('int main(){ bool c = true; int32 x = c ? 1 : "s"; return 0; }',
                   error='Cannot convert between string and non-string values implicitly')
        self.check('int main(){ bool c = true; bool b = c ? true : 1; return 0; }',
                   error='Incompatible value types')
        self.check('int main(){ bool c = true; int32[] a = [1]; int64[] b = [2]; var x = c ? a : b; return 0; }',
                   error='Conditional array operands must have the same element type')
        self.check('int main(){ bool c = true; string s = c ? "a" : null; return s != null ? 0 : 1; }')
        self.check('int main(){ bool c = true; int32[] a = [1]; int32[] b = c ? a : null; return b != null ? 0 : 1; }')
        self.check('int main(){ bool c = true; unsafe(using krt.mem;){ int32 x = 1; int32* p = &x; int32*? q = c ? p : null; return q != null ? 0 : 1; } }')

    def test_array_bounds_and_pointer_index(self):
        self.check('int32 g = 5; int main(){ return g[0]; }', error='Attempting to access non-array as array')
        self.check('int32[] a = [1, 2, 3]; int main(){ return a[-1]; }',
                   error='Array index -1 is out of bounds (size 3)')
        self.check('int32[] a = [1, 2, 3]; int main(){ a[5] += 1; return 0; }',
                   error='Array index 5 is out of bounds (size 3)')
        self.check('int32[] a = [1, 2, 3]; int main(){ return a[5]; }',
                   error='Array index 5 is out of bounds (size 3)')
        self.check('class C { public int32 x; } int main(){ C c = new C(); return c.x[0]; }',
                   error='Attempting to access non-array as array')
        self.check('int32[] g = [1, 2, 3]; class C { int32 f(){ return g[5]; } } int main(){ C c = new C(); return c.f(); }',
                   error='Array index 5 is out of bounds (size 3)')
        self.check('int32[] a = [1, 2, 3]; int main(){ a[-1] += 1; return 0; }',
                   error='Array index -1 is out of bounds (size 3)')
        self.check('int main(){ unsafe(using krt.mem;){ int32 x = 1; int32* p = &x; int32[] a = [1, 2]; return a[p]; } }',
                   error='Array index must be an integer')
        self.check('int main(){ unsafe(using krt.mem;){ int32 x = 1; int32* p = &x; int32[] a = new int32[p]; return 0; } }',
                   error='Array size must be an integer')
        self.check('int32[] a = [1, 2, 3]; int main(){ return a[2] == 3 ? 0 : 1; }')

    def test_128bit_constant_range_checks(self):
        self.check('int main(){ int32 arr[18446744073709551616]; return 0; }',
                   error='Array size is out of range')
        self.check('int main(){ int32[] a = [1]; return a[18446744073709551616]; }',
                   error='Array index is out of range')
        self.check('int main(){ switch(0){ case 18446744073709551616: return 1; default: return 0; } }',
                   error='Switch case value is out of range')
        self.check('int main(){ int32[] a = [1]; return a[-9223372036854775809]; }',
                   error='Array index is out of range')
        self.check('int main(){ int32[] a = [1, 2]; return a[1] == 2 ? 0 : 1; }')

    def test_switch_constant_and_scope(self):
        self.check('const int32 a = 1; const int32 b = 2; int main(){ switch(0){ case a: return 1; case b: return 2; default: return 0; } }')
        self.check('int main(){ switch(0){ case 1 + 2: return 1; case 3: return 2; default: return 0; } }',
                   error='Duplicate switch case value')
        self.check("int main(){ char c = 'a'; switch(c){ case 'a': return 0; default: return 1; } }")
        self.check('int main(){ switch(0){ case 1.5: return 1; default: return 0; } }',
                   error='Switch case value must be an integer constant expression')
        self.check('int main(){ switch(0){ case "a": return 1; default: return 0; } }',
                   error='Switch case value must be a constant expression')
        self.check('int main(){ switch(1){ case true: return 1; default: return 0; } }',
                   error='Switch case type is incompatible with the switch expression')
        self.check('int main(){ switch(1){ case 1: { int32 x = 1; break; } case 2: { int32 x = 2; break; } default: return 0; } return 0; }')
        self.check('enum Code { Next = 7 } int main(){ Code a = Code.Next; switch(a){ case Code.Next: return 0; default: return 1; } }')

    def test_foreach_iterable_order_and_types(self):
        self.check('int main(){ int32[] x = [1, 2]; int32 sum = 0; foreach (int32 x in x) { sum += x; } return sum == 3 ? 0 : 1; }')
        self.check('''
            class Box { public int32 v; function Box(int32 x){ v = x; } }
            int main(){ Box[] boxes = [new Box(3), new Box(4)]; int32 sum = 0;
                foreach (int32 b in boxes) { sum += b.v; } return sum == 7 ? 0 : 1; }
        ''')
        self.check('int main(){ foreach (int32 x in 5) { } return 0; }',
                   error='Foreach requires an array or string iterable')
        self.check('int main(){ string s = "ab"; int32 sum = 0; foreach (char c in s) { sum += c; } return sum == (\'a\' + \'b\') ? 0 : 1; }')
        self.check('int main(){ int32[] a = null; int32 n = 0; foreach (int32 x in a) { n++; } return n == 0 ? 0 : 1; }')

    def test_return_guarantees(self):
        self.check('class X {} int32 f(){ throw new X(); } int main(){ return 0; }')
        self.check('int32 f(){ do { return 1; } while (false); } int main(){ return f() == 1 ? 0 : 1; }')
        self.check('int32 f(){ for (;;) { return 1; } } int main(){ return f() == 1 ? 0 : 1; }')
        self.check('int32 f(){ try { return 1; } catch (int32 e) { return 2; } } int main(){ return f() == 1 ? 0 : 1; }')
        self.check('int32 f(){ try { return 1; } catch (int32 e) { } finally { return 3; } } int main(){ return f() == 3 ? 0 : 1; }')
        self.check('int32 f(){ try { return 1; } catch (int32 e) { } } int main(){ return 0; }',
                   error='Not all control paths return a value')
        self.check('int32 f(){ fixed (null) { return 1; } } int main(){ return f() == 1 ? 0 : 1; }')

    def test_delegate_redeclaration_and_signature(self):
        self.check('delegate int32 D(int32 x); delegate int32 D(int32 y); int main(){ return 0; }')
        self.check('delegate int32 D(int32 x); delegate int32 D(int64 x); int main(){ return 0; }',
                   error="Delegate 'D' redeclared with a different signature")
        self.check('delegate int32 D(int32 x); delegate int64 D(int32 x); int main(){ return 0; }',
                   error="Delegate 'D' redeclared with a different signature")
        self.check('class D {} delegate int32 D(int32 x); int main(){ return 0; }',
                   error="Symbol 'D' is already declared as a different kind")

    def test_string_indexing_and_object_conversion(self):
        self.check("int main(){ string s = \"abc\"; return s[0] == 'a' && s[2] == 'c' ? 0 : 1; }")
        self.check("int main(){ return \"abc\"[1] == 'b' ? 0 : 1; }")
        self.check('int main(){ object o = "s"; return o != null ? 0 : 1; }')
        self.check('int main(){ string s = 1; return 0; }',
                   error='Cannot convert between string and non-string values implicitly')

    def test_pointer_array_element_type(self):
        self.check('''
            int main(){ unsafe(using krt.mem;){
                int32 a = 5; int32 b = 6; int32*[] ptrs = [&a, &b];
                int32* p = ptrs[0]; int32* q = ptrs[1];
                return (*p == 5 && *q == 6) ? 0 : 1;
            } }
        ''')
        self.check('''
            int main(){ unsafe(using krt.mem;){
                int32 a = 5; int32 b = 6; int32*[] ptrs = [&a, &b];
                ptrs[0] = &b; return *ptrs[0] == 6 ? 0 : 1;
            } }
        ''')

    def test_debug_output_removed(self):
        self.check('int32 F(int32 x){ return x; } int main(){ unsafe(using krt.mem;){ let f: fn(int32) -> int32 = &F; return f(3) == 3 ? 0 : 1; } }',
                   env={'KRT_DEBUG_FN': '1'})

    def test_new_constructor_validation(self):
        self.check('class Box { public int32 x; function Box(int32 v){ x = v; } } int main(){ var b = new Box(); return 0; }',
                   error='has no constructor accepting 0 argument(s)')
        self.check('class Box { public int32 x; function Box(int32 v){ x = v; } } int main(){ var b = new Box(1, 2); return 0; }',
                   error='has no constructor accepting 2 argument(s)')
        self.check('class Box { public int32 x; function Box(int32 v){ x = v; } } int main(){ var b = new Box(5); return b.x == 5 ? 0 : 1; }')
        self.check('class Box { public int32 x; } int main(){ var b = new Box(1); return 0; }',
                   error='has no constructor accepting 1 argument(s)')

    def test_this_static_field_and_lambda_capture(self):
        self.check('class C { public static int32 x; int32 f(){ return this.x; } } int main(){ return 0; }',
                   error="Cannot access static member 'x' through 'this'")
        self.check('class C { public static int32 x; int32 f(){ return C.x; } } int main(){ C.x = 4; C c = new C(); return c.f() == 4 ? 0 : 1; }')
        self.check('''
            class C { public int32 x; function C(int32 v){ x = v; }
                int32 Run(){ var f = function() => this.x; var g = function() => x; return f() + g(); } }
            int main(){ C c = new C(7); return c.Run() == 14 ? 0 : 1; }
        ''')

    def test_imported_class_layout_and_constructor(self):
        self.check('''
            int main(){ try { throw new Exception("boom", 7); }
                catch (Exception e) { return (e.Message == "boom" && e.Code == 7) ? 0 : 1; } }
        ''')
        self.check('int main(){ var e = new Exception("x"); return e.ToString() == "x" ? 0 : 1; }')


if __name__ == '__main__':
    unittest.main()

