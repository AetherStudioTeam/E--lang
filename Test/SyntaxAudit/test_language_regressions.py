"""Executable and diagnostic regressions for the Re.KrtC frontend and code generator."""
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


class LanguageRegressions(unittest.TestCase):
    def check(self, source, error=None, flags=(), expected_exit=0):
        with tempfile.TemporaryDirectory(prefix='kairote-language-') as directory:
            src, binary = Path(directory) / 'Main.krt', Path(directory) / 'Main'
            src.write_text(source)
            result = subprocess.run([str(COMPILER), *flags, str(src), 'output', str(binary)],
                                    cwd=directory, capture_output=True, text=True, timeout=30)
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

    def check_optimizations(self, source):
        for level in range(4):
            with self.subTest(level=level):
                self.check(source, flags=[f'-O{level}'])

    def test_static_initializers_run_once_in_declaration_order(self):
        self.check_optimizations("""
            static int calls = 0;
            static int first = Next();
            class State {
                public static int value = Next();
                public static int[] items = [value, Next()];
            }
            static int last = Next();
            int Next() { calls++; return calls; }
            int main() {
                if (calls != 4 || first != 1 || State.value != 2 || last != 4) return 1;
                if (State.items[0] != 2 || State.items[1] != 3) return 2;
                return 0;
            }
        """)

    def test_recursive_main_keeps_static_storage(self):
        self.check_optimizations("""
            static int depth = 0;
            static int[] values = [7];
            int main() {
                if (depth == 0) {
                    depth = 1;
                    values[0] = 42;
                    return main();
                }
                if (values[0] != 42) return 1;
                return 0;
            }
        """)

    def test_initializer_scope_excludes_entry_parameters(self):
        for prefix in ('', 'static '):
            with self.subTest(prefix=prefix):
                self.check_optimizations("""
                    static int[] values = [40, 2];
                    static int result = values[0] + values[1];
                    static string label = "ready";
                    """ + prefix + """int main(int values) {
                        if (result != 42 || label != "ready") return 1;
                        return 0;
                    }
                """)

    def test_local_and_class_storage_shadow_module_globals(self):
        self.check_optimizations("""
            static int n = 7;
            static int64[] values = [10, 20];
            class State {
                public static int n = 1;
                public static int16[] values = [40, 2];
                public static int second = values[1];
                public static int Read() { n += 1; return values[0] + n; }
                public static int main() { return 9; }
            }
            int Local() {
                int n = 9;
                int[] values = [1, 2];
                return n + values[1];
            }
            int main() {
                if (Local() != 11 || n != 7 || values[1] != 20) return 1;
                if (State.second != 2 || State.Read() != 42 || State.n != 2) return 2;
                if (n != 7 || values[1] != 20 || State.main() != 9) return 3;
                return 0;
            }
        """)

    def test_tuple_indices_are_decimal_bounded_and_distinct_from_fractions(self):
        self.check('int main(){var t=(5,3);float32 f=.5f;if(f!=.5)return 1;return t.1;}', expected_exit=3)
        for index in ('0f', '1e2', '0x1', '4294967296'):
            with self.subTest(index=index):
                self.check('int main(){var t=(5,3);return t.' + index + ';}', error='decimal tuple index')
        for expr in ('t.2', 'copy.3', '(1,2).2', 't.2147483647'):
            with self.subTest(expression=expr):
                self.check('int main(){var t=(5,3);var copy=t;return ' + expr + ';}', error='out of bounds')

    def test_null_coalescing_evaluates_only_needed_operands(self):
        self.check_optimizations('''
            static int calls = 0;
            string First() { calls = 10*calls + 1; return null; }
            string Second() { calls = 10*calls + 2; return "yes"; }
            string Third() { calls = 10*calls + 3; return "no"; }
            int main() {
                string value = First() ?? Second() ?? Third();
                if (calls != 12 || value != "yes") return 1;
                string again = value ?? Third();
                if (calls != 12 || again != value) return 2;
                return 0;
            }
        ''')

    def test_null_conditional_receiver_and_scalar_zero(self):
        self.check_optimizations('''
            class Item { public int pad; public int count; public string name; }
            class Holder { public Item item; }
            static int calls = 0;
            Holder Get() {
                calls++;
                Item i = new Item();
                i.pad = 10;
                i.count = 42;
                Holder h = new Holder();
                h.item = i;
                return h;
            }
            int main() {
                int first = Get()?.item?.count ?? 7;
                if (first != 42 || calls != 1) return 1;
                Item i = new Item();
                i.count = 0;
                int zero = i?.count ?? 7;
                if (zero != 0) return 2;
                string name = i?.name ?? "empty";
                if (name != "empty") return 3;
                i = null;
                int missing = i?.count ?? 7;
                if (missing != 7) return 4;
                return 0;
            }
        ''')

    def test_null_conditional_requires_visible_field(self):
        self.check('class A{} int main(){int y=3; A a=new A(); return a?.y;}', 'Undefined member')
        for access in ('.', '?.'):
            self.check('class A{private int x;} int main(){A a=new A();return a' + access + 'x;}',
                       'Cannot access private member')

    def test_null_fallback_type_and_boxing(self):
        self.check_optimizations('''
            class Holder { public object value; }
            int main() {
                Holder h = new Holder();
                object result = h?.value ?? 42;
                if ((int32)result != 42) return 1;
                h.value = 0;
                result = h?.value ?? 42;
                if ((int32)result != 0) return 2;
                return 0;
            }
        ''')
        self.check('class A{public int x;} int main(){A a=null;return a?.x ?? "bad";}',
                   'Cannot convert between string and non-string')
        self.check('class A{} class B{} int main(){A a=null; A c=a ?? new B();return 0;}',
                   'Incompatible value types')

    def test_lambda_arguments_captures_and_shadowing(self):
        self.check_optimizations('''
            int Apply(int v, fn(int32)->int32 f) { return f(v); }
            int main() {
                int x = 12;
                int y = 10;
                var sum = function(int32 v) => x + y + v;
                var outer = function(int32 x) => function(int32 v) => sum(x) + v;
                var inner = outer(15);
                if (Apply(5, inner) != 42 || x != 12) return 1;
                if (Apply(41, function(int32 n) => n + 1) != 42) return 2;
                return 0;
            }
        ''')

    def test_lambda_wide_capture_and_typed_result(self):
        self.check_optimizations('''
            int main() {
                uint128 wide = (uint128)18446744073709551627;
                int extra = 3;
                var f = function(int32 n) => (int32)(wide >> 64) + extra + n;
                if (f(38) != 42) return 1;
                var add = function(int64 n) => n + 1;
                if (add(4294967337) != 4294967338) return 2;
                float64 delta = 1.5;
                var g = function(float64 x) => x + delta;
                if (g(40.5) != 42.0) return 3;
                return 0;
            }
        ''')

    def test_object_storage_calls_and_patterns(self):
        self.check_optimizations('''
            class Box { public object item; }
            object Make() { return 42; }
            int Read(object x) { return (int32)x; }
            int main() {
                object x = null;
                if (x != null || x is int32 || (int32)x != 0) return 1;
                x = 42;
                if (x is int32 n) { if (n != 42) return 2; } else { return 3; }
                if (!(x is object) || (int64)x != 0) return 4;
                if (Read(42) != 42 || Read(Make()) != 42) return 5;
                Box b = new Box();
                b.item = 42;
                if (Read(b.item) != 42) return 6;
                x = null;
                if (x is object) return 7;
                return 0;
            }
        ''')

    def test_wide_values_mixed_arguments_and_stack_storage(self):
        self.check_optimizations('''
            uint128 Combine(int a, float64 scale, uint128 x, uint128 y, uint128 z, uint128 tail, int last) {
                if (a != 3 || scale != 2.5 || last != 9) return 0;
                return (x * y + z) / tail;
            }
            int main() {
                uint128 high = (uint128)1 << 100;
                uint128 divisor = high + 3;
                unsafe(using krt.mem;) {
                    int count = 17;
                    var p = stackalloc uint128[count];
                    p[0] = divisor;
                    p[count - 1] = high;
                    if (Combine(3, 2.5, divisor, 42, high, divisor, 9) != 42) return 1;
                    if ((p[0] * 42 + p[count - 1]) % divisor != high) return 2;
                    if (p[0] <= high || p[count - 1] >> 100 != 1) return 3;
                }
                return 0;
            }
        ''')

    def test_object_payload_width_and_type(self):
        self.check_optimizations('''
            int main() {
                uint128 wide = (uint128)18446744073709551627;
                object x = wide;
                if ((uint128)x != wide) return 1;
                if (x is uint128 n) { if (n != wide) return 2; } else { return 3; }
                x = 2.5;
                if (x is float64 f) { if (f != 2.5) return 4; } else { return 5; }
                x = false;
                if (x is bool b) { if (b) return 6; } else { return 7; }
                return 0;
            }
        ''')

    def test_runtime_class_checks(self):
        self.check_optimizations('''
            class Base {}
            class Child : Base { public int n; }
            class Other : Base {}
            int main() {
                Base x = new Child();
                if (x is Child c) { c.n = 42; } else { return 1; }
                object o = x;
                Child child = o as Child;
                if (child == null || child.n != 42) return 2;
                if (!(o is Base) || o is Other) return 3;
                Other other = o as Other;
                if (other != null) return 4;
                return 0;
            }
        ''')
        self.check('class A{} int main(){int x=42; A a=x as A;return 0;}', 'requires an object')

    def test_inherited_storage_and_virtual_arguments(self):
        self.check_optimizations('''
            class Base {
                public uint128 wide;
                public virtual int Add(int x) { return x; }
                public int Read() { return (int32)this.wide; }
            }
            class Middle : Base {
                public int delta;
                public override int Add(int x) { return this.delta + x; }
            }
            class Leaf : Middle { public int last; }
            int main() {
                Leaf leaf = new Leaf();
                Base baseValue = leaf;
                baseValue.wide = (uint128)18446744073709551627;
                leaf.delta = 2;
                leaf.last = 9;
                if (baseValue.Add(40) != 42 || leaf.Add(40) != 42) return 1;
                if (leaf.Read() != 11 || leaf?.wide != (uint128)18446744073709551627) return 2;
                if (leaf.last != 9 || leaf.delta != 2) return 3;
                return 0;
            }
        ''')

    def test_dispatch_uses_exact_signature_and_inherited_implementation(self):
        self.check_optimizations('''
            interface Reader { int Read(int n); }
            class Parent : Reader {
                public virtual int Read(int n) { return n + 1; }
                public int Fixed() { return 42; }
            }
            class Child : Parent {
                public int Read(int64 n) { return 0; }
                public int Fixed() { return 0; }
            }
            class Empty : Parent {}
            int main() {
                Reader r = new Child();
                Parent p = new Child();
                Parent q = new Empty();
                if (r.Read(41) != 42 || p.Read(41) != 42) return 1;
                if (q.Read(41) != 42 || p.Fixed() != 42) return 2;
                return 0;
            }
        ''')

    def test_class_table_and_inheritance_diagnostics(self):
        classes = ''.join(f'class C{i} {{}}' for i in range(514))
        self.check(classes + 'int main(){object o=new C513(); if(o is C513)return 0;return 1;}')
        self.check('class A:B{} class B:A{} int main(){return 0;}', 'Cyclic class hierarchy')
        self.check('class A:Missing{} int main(){return 0;}', 'Unknown base class')
        self.check('class B:A{public int Read(){return n;}}class A{private int n;}int main(){return 0;}',
                   'Cannot access private member')
        self.check('class A{private int F(){return 1;}} class B:A{} int main(){B b=new B();return b.F();}',
                   'Cannot access private member')

    def test_forward_base_and_member_shadowing(self):
        self.check_optimizations('''
            class Leaf : Middle {
                public int Run() {
                    x = 39;
                    x += 1;
                    x++;
                    if (Read() != 41 || this.Read() != 41) return 1;
                    { int x = 1; x = 42; if (x != 42 || this.x != 41) return 2; }
                    this.x++;
                    return x;
                }
            }
            class Middle : Base {}
            class Base { protected int x; public int Read(){return x;} }
            Leaf Make() { return new Leaf(); }
            int main() { return Make().Run() - 42; }
        ''')

    def test_null_virtual_receiver_exits_before_reading_tag(self):
        for derived in ('', 'class B:A{public override int F(){return 2;}}'):
            with self.subTest(derived=derived):
                self.check('class A{public virtual int F(){return 1;}}' + derived +
                           'int main(){A a=null;return a.F();}', expected_exit=126)

    def test_readonly_values_cannot_be_updated_or_aliased(self):
        for body in ('n++;', '--n;', 'Bump(ref n);', 'Bump(n);', 'unsafe(using krt.mem;){int* p=&n;}'):
            with self.subTest(body=body):
                self.check('void Bump(ref int x){x++;} int main(){const int n=41;' + body + 'return n;}',
                           'Cannot assign to constant')
        for body in ('A.n=0;', 'A.n++;'):
            self.check('class A{public const int n=41;} int main(){' + body + 'return 0;}', 'Cannot assign to constant')
        for body in ('int[] a=[1]; a.Length++;', 'string s="abc"; --s.Length;',
                     'int Length=42; int[] a=[1]; a.Length=Length;',
                     'int[] a=[1]; unsafe(using krt.mem;){int* p=&a.Length;}'):
            self.check('int main(){' + body + 'return 0;}', 'read-only member')
        for body in ('int[] a=[1]; a++;', 'string s="abc"; s--;'):
            self.check('int main(){' + body + 'return 0;}', 'numeric or pointer lvalue')
        self.check_optimizations('''
            class A {
                public int Length;
                public static int count;
                public int Size(string s){return Length+s.Length;}
            }
            int main(){
                A a=new A();
                a.Length=41;
                A.count=2;
                if(a.Length++!=41 || --A.count!=1)return 1;
                if(a.Length!=42 || A.count!=1)return 2;
                int Length=40;
                int[] values=[1,2];
                if(Length+values.Length!=42 || a.Size("ab")!=44)return 3;
                return 0;
            }
        ''')

    def test_overload_tie_is_rejected_unless_a_better_match_exists(self):
        narrow = 'public int F(int4 n){return 1;} public int F(uint4 n){return 2;}'
        wider = 'public int F(int16 n){return 42;}'
        main = 'int main(){X x=new X();int8 n=5;return x.F(n)-42;}'
        self.check('class X{' + narrow + '}' + main, 'Ambiguous overload')
        for methods in (wider + narrow, narrow + wider):
            with self.subTest(methods=methods):
                self.check('class X{' + methods + '}' + main)

    def test_keyword_function_result_does_not_change_void_rules(self):
        self.check_optimizations('''
            function Count(int n) {
                if (n > 0) { return 4294967296 + n; }
                return 0;
            }
            function NoValue() { var f = function(int32 n) => n + 1; return; }
            int main() {
                NoValue();
                if (Count(1) != 4294967297 || Count(0) != 0) return 1;
                return 0;
            }
        ''')
        self.check('void Bad(){return 1;} int main(){return 0;}', 'Void function cannot return a value')
        self.check('int Zero(int a){int b;return b+a;} int main(){return 0;}', 'read before it is assigned')
        self.check('int Dead(int n){return n+1;n+=100;} int main(){return 0;}', 'Unreachable code')
        self.check('int Sum(int n){if(n>0)return n+Sum(n-1);} int main(){return 0;}',
                   'Not all control paths return a value')

    def test_multifile_imports_preserve_existing_objects_and_clean_temporary_files(self):
        with tempfile.TemporaryDirectory(prefix='kairote-objects-') as directory:
            work = Path(directory)
            (work / 'libs').mkdir()
            temp = work / 'temporary objects'
            temp.mkdir()
            (work / 'libs/Helper.krt').write_text('int FromLib(int n){return n+1;}')
            (work / 'More.krt').write_text('int Increment(int n){return n+1;}')
            (work / 'Main.krt').write_text('using Helper; int main(){return FromLib(Increment(40))-42;}')
            objects = [work / name for name in ('Main.kro', 'More.kro', 'libs/Helper.kro')]
            for obj in objects:
                obj.write_bytes(b'existing')

            def build(*sources, fail=False, keep=False):
                binary = work / 'Program'
                binary.unlink(missing_ok=True)
                flags = ['--keep-temp'] if keep else []
                result = subprocess.run([str(COMPILER), *flags, *sources, 'output', str(binary)], cwd=work,
                                        env=dict(os.environ, TMPDIR=str(temp)), capture_output=True, text=True, timeout=30)
                self.assertNotIn('AddressSanitizer', result.stderr)
                self.assertNotIn('runtime error:', result.stderr)
                self.assertEqual(list(temp.iterdir()), [])
                if fail:
                    self.assertGreater(result.returncode, 0, result.stderr)
                    self.assertIn('Undefined', result.stderr + result.stdout)
                    self.assertFalse(binary.exists())
                else:
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                    run = subprocess.run([str(binary)], cwd=work, capture_output=True, timeout=5, preexec_fn=no_core)
                    self.assertEqual(run.returncode, 0, run.stderr)
                if not keep:
                    for obj in objects:
                        self.assertEqual(obj.read_bytes(), b'existing')

            build('Main.krt', 'More.krt')
            build('More.krt', 'Main.krt')
            build('Main.krt', 'More.krt', 'libs/Helper.krt')
            (work / 'Bad.krt').write_text('int Bad(){return UnknownValue;}')
            build('More.krt', 'Bad.krt', fail=True)
            self.assertFalse((work / 'Bad.kro').exists())
            for obj in objects:
                obj.unlink()
            build('Main.krt', 'More.krt', keep=True)
            for obj in objects:
                self.assertGreater(obj.stat().st_size, 0)

    def test_output_filename_can_reach_filesystem_limit(self):
        with tempfile.TemporaryDirectory(prefix='kairote-filename-') as directory:
            work = Path(directory)
            (work / 'Main.krt').write_text('int main(){return 42;}')
            output = work / 'results'
            output.mkdir()
            limit = os.pathconf(output, 'PC_NAME_MAX')
            if not 0 < limit <= 512:
                self.skipTest('No suitable filename limit reported by the filesystem')
            binary = output / ('x' * limit)
            binary.write_bytes(b'previous')
            command = [str(COMPILER), 'Main.krt', 'output']
            result = subprocess.run([*command, str(binary)], cwd=work, capture_output=True, text=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            result = subprocess.run([*command, str(binary) + 'x'], cwd=work, capture_output=True, text=True, timeout=30)
            self.assertGreater(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn('Failed to publish output file', result.stderr)
            self.assertEqual(list(output.iterdir()), [binary])
            self.assertEqual(subprocess.run([str(binary)], cwd=work, timeout=5).returncode, 42)

    def test_project_rejects_truncated_glob_directories(self):
        with tempfile.TemporaryDirectory(prefix='kairote-glob-') as directory:
            work = Path(directory)
            (work / 'Main.krt').write_text('int main(){return 0;}')
            pattern = './' * 516 + 'absent/Main*.krt'
            (work / 'project.krt').write_text(
                'function Configure(){Name("LongGlob");Output("Program");Sources("' + pattern + '");}')
            result = subprocess.run([str(COMPILER), 'build', 'project.krt'], cwd=work,
                                    capture_output=True, text=True, timeout=30)
            self.assertGreater(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn('source directory is too long', result.stderr)
            self.assertNotIn('AddressSanitizer', result.stderr)
            self.assertNotIn('runtime error:', result.stderr)
            self.assertFalse((work / 'bin/linux/Program').exists())

    def test_independent_sources_with_same_basename_and_restrictive_umask(self):
        with tempfile.TemporaryDirectory(prefix='kairote-independent-') as directory:
            work = Path(directory)
            (work / 'a').mkdir()
            (work / 'b').mkdir()
            (work / 'a/Values.krt').write_text('int Left(){return 41;}')
            (work / 'b/Values.krt').write_text('int Right(){return 1;}')
            (work / 'Values.3.krt').write_text('static int64 distinct_data = 9;')
            (work / 'Main.krt').write_text('int Left(); int Right(); int main(){return Left()+Right()-42;}')
            (work / 'project.krt').write_text('''
                function Configure() {
                    Name("SameName");
                    Output("Program");
                    CompileTogether(false);
                    Sources("Main.krt", "Values.3.krt", "a/*.krt", "b/*.krt");
                }
            ''')
            binary = work / 'bin/linux/Program'
            for jobs in (1, 4):
                with self.subTest(jobs=jobs):
                    result = subprocess.run([str(COMPILER), '-j', str(jobs), 'build', 'project.krt'],
                                            cwd=work, capture_output=True, text=True, timeout=60, umask=0o077)
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                    self.assertNotIn('[KrtMemoryError]', result.stderr)
                    objects = list((work / 'obj').glob('*.kro'))
                    self.assertEqual(len(objects), 4, objects)
                    self.assertTrue(all(not (obj.stat().st_mode & 0o111) for obj in objects))
                    self.assertEqual(binary.stat().st_mode & 0o777, 0o700)
                    program = subprocess.run([str(binary)], cwd=work, capture_output=True,
                                             timeout=5, preexec_fn=no_core)
                    self.assertEqual(program.returncode, 0, program.stderr)

    def test_enum_values_and_constants(self):
        self.check('''
            enum Code { Zero, One, Negative=-7, Next, Flags=1<<4, Both=Flags|One, Max=2147483647, Min=-2147483648, }
            int32 echo(Code code) { return code; }
            int main() {
                Code a=Code.Next;
                if (a!=-6 || Code.Zero!=0 || Code.One!=1 || Code.Both!=17) return 1;
                if (echo(Code.Min)!=-2147483648 || echo(Code.Max)!=2147483647) return 2;
                switch (a) { case Code.Next: return 0; default: return 3; }
            }
        ''')

    def test_enum_invalid_definitions(self):
        for body in ('A, A', 'A=2147483648', 'A=-2147483649', 'A=2147483647, B',
                     'A=1/0', 'A=1<<32', 'A=Missing', 'A=1.5', 'A=F()', 'A=1 B=2'):
            with self.subTest(body=body):
                self.check('int F(){return 1;} enum E {' + body + '} int main(){return 0;}', 'Invalid enum')

    def test_enum_missing_member_and_immutable(self):
        self.check('enum E { A } int main(){return E.Missing;}', 'Unknown enum member')
        self.check('enum E { A } int main(){E.A++; return 0;}', 'lvalue')
        self.check('enum E { A } int main(){E.A=2; return 0;}', 'lvalue')

    def test_namespace_paths_and_collisions(self):
        self.check('''
            namespace Left { class Helper { public static int Value(){return 3;} } }
            namespace Right { class Helper { public static int Value(){return 7;} } }
            namespace Outer.Inner { class Helper { public static int Value(){return 11;} }
                int Call(){return Helper.Value();}
            }
            namespace Outer { namespace Inner { int Other(){return Helper.Value()+1;} } }
            int main(){
                if(Left.Helper.Value()!=3 || Right.Helper.Value()!=7) return 1;
                if(Outer.Inner.Helper.Value()!=11 || Outer.Inner.Call()!=11 || Outer.Inner.Other()!=12) return 2;
                return 0;
            }
        ''')

    def test_namespace_instances(self):
        self.check('''
            namespace A.B { class Counter { int x; public void Set(int v){x=v;} public int Get(){return x;} } }
            int main(){A.B.Counter c=new A.B.Counter(); c.Set(37); if(c.Get()!=37)return 1; return 0;}
        ''')

    def test_namespace_invalid_path(self):
        self.check('namespace A {class H {public static int Get(){return 1;}}} int main(){return B.H.Get();}', 'Undefined')

    def test_generic_distinct_storage_and_instances(self):
        self.check('''
            class Box<T> { T value; public void Set(T v){value=v;} public T Get(){return value;} }
            int main(){
                Box<int32> a=new Box<int32>(); Box<uint128> b=new Box<uint128>();
                Box<int32> c=new Box<int32>(); Box<int30> d=new Box<int30>();
                a.Set(5); b.Set((uint128)1267650600228229401496703205379); c.Set(9); d.Set((int30)-13);
                if(a.Get()!=5 || c.Get()!=9 || d.Get()!=-13)return 1;
                if(b.Get()!=(uint128)1267650600228229401496703205379)return 2;
                return 0;
            }
        ''')

    def test_generic_multiple_type_parameters(self):
        self.check('''
            class Pair<A,B> { A first; B second;
                public void Set(A a,B b){first=a; second=b;}
                public A First(){return first;} public B Second(){return second;}
            }
            int main(){Pair<uint128,int32> p=new Pair<uint128,int32>();
                p.Set((uint128)18446744073709551623,-3);
                if(p.First()!=(uint128)18446744073709551623 || p.Second()!=-3)return 1;
                return 0;
            }
        ''')

    def test_generic_float_storage(self):
        self.check('''
            class Box<T>{T value; public void Set(T v){value=v;} public T Get(){return value;}}
            int main(){Box<float32> a=new Box<float32>(); Box<float64> b=new Box<float64>();
                a.Set((float32)1.25); b.Set(3.5); if(a.Get()!=1.25 || b.Get()!=3.5)return 1; return 0;}
        ''')

    def test_generic_in_namespace_and_forward_declaration(self):
        self.check('''
            int main(){A.Box<int32> p=new A.Box<int32>(); p.Set(41); if(p.Get()!=41)return 1; return 0;}
            namespace A {class Box<T>{T value; public void Set(T v){value=v;} public T Get(){return value;}}}
        ''')

    def test_generic_invalid_arguments(self):
        for kind in ('Box<>', 'Box<int32,int64>', 'Box<void>', 'Box<Missing>'):
            with self.subTest(kind=kind):
                self.check('class Box<T>{T value;} int main(){'+kind+' p=new '+kind+'(); return 0;}', 'generic')
        self.check('class Box<T,T>{T value;} int main(){return 0;}', 'Duplicate generic parameter')

    def test_ref_alias_and_forwarding(self):
        self.check('''
            function Bump(ref int x){x=x+1;}
            void Pair(ref int a,ref int b){a=3; b+=a; ++a; b--;}
            void Forward(ref int x){Bump(x); Pair(x,x);}
            int main(){int x=9; Bump(x); if(x!=10)return 1; Forward(x); if(x!=6)return 2;
                {int x=40; Bump(x); if(x!=41)return 3;} if(x!=6)return 4; return 0;}
        ''')

    def test_ref_integer_widths(self):
        for kind in ('int2','int30','int64','int66','int126','int128','uint2','uint30','uint64','uint66','uint128'):
            with self.subTest(kind=kind):
                self.check(f'''
                    void Set(ref {kind} x){{x=({kind})-1;}}
                    int main(){{{kind} x=0; int neighbor=99; Set(x);
                        if(x!=({kind})-1 || neighbor!=99)return 1; return 0;}}
                ''')

    def test_ref_float_and_global(self):
        self.check('''
            static float32 g=1.0;
            void Add(ref float32 v){v+=1.25; v++;}
            void Set(ref float64 v){v=7.5;}
            int main(){Add(g); float64 x=0.0; Set(x); if(g!=3.25 || x!=7.5)return 1; return 0;}
        ''')

    def test_ref_pointer_and_callback(self):
        self.check('''
            void Replace(ref int* p,int* q){unsafe(using krt.mem;){p=q;}}
            void Bump(ref int x){x++;}
            int main(){unsafe(using krt.mem;){
                int a=2; int b=7; var p=&a; Replace(p,&b); if(*p!=7)return 1;
                let f:fn(ref int)->void=&Bump; f(b); if(b!=8)return 2;
                Bump(*p); if(b!=9)return 3;
            }return 0;}
        ''')

    def test_ref_array_evaluation_once(self):
        self.check('''
            void Pair(ref int x,ref int y){x+=10; y+=20;}
            int main(){int[] a=[1,2,3]; int i=0; Pair(a[i++],a[i++]);
                if(i!=2 || a[0]!=11 || a[1]!=22 || a[2]!=3)return 1; return 0;}
        ''')

    def test_ref_many_arguments(self):
        parameters=','.join(f'ref int p{i}' for i in range(10))
        assignments=''.join(f'p{i}={i+1};' for i in range(10))
        variables=''.join(f'int x{i}=0;' for i in range(10))
        arguments=','.join(f'x{i}' for i in range(10))
        checks=' || '.join(f'x{i}!={i+1}' for i in range(10))
        self.check(f'void Set({parameters}){{{assignments}}} int main(){{{variables}Set({arguments});if({checks})return 1;return 0;}}')

    def test_ref_invalid_arguments(self):
        for argument in ('1', 'x+1', '(int)x', 'F()'):
            with self.subTest(argument=argument):
                self.check('int F(){return 0;} void Set(ref int v){v=1;} int main(){int x=0; Set('+argument+');return 0;}', 'lvalue')
        self.check('void Set(ref int32 v){v=1;} int main(){int64 x=0; Set(x);return 0;}', 'match exactly')
        self.check('void Set(ref int32 v){v=1;} int main(){int[] x=[0]; Set(x);return 0;}', 'scalar slot')


    def test_ref_explicit_modifier_and_signature(self):
        self.check("void Bump(ref int x){x++;} int main(){int x=1; Bump(ref x); if(x!=2)return 1; return 0;}")
        self.check("void Value(int x){} int main(){int x=1; Value(ref x); return 0;}", "value parameter")
        self.check("void Bump(ref int x){x++;} int main(){unsafe(using krt.mem;){let f:fn(int)->void=&Bump;} return 0;}", "Incompatible")

    def test_ref_array_wide_and_nullable_slot(self):
        self.check('''
            void Set(ref uint128 x){x=(uint128)18446744073709551625;}
            void Clear(ref int*? p){unsafe(using krt.mem;){p=null;}}
            int main(){uint128[] a=[0,0]; Set(a[1]);
                if(a[0]!=0 || a[1]!=(uint128)18446744073709551625)return 1;
                unsafe(using krt.mem;){int x=1; var p:int*?=&x; Clear(p); if(p!=null)return 2;}
                return 0;
            }
        ''')
        self.check("void Clear(ref int*? p){} int main(){unsafe(using krt.mem;){int x=1; var p=&x; Clear(p);}return 0;}", "match exactly")

    def test_ref_cross_file_all_orders(self):
        from itertools import permutations
        sources = {
            "Main.krt": "int main(){int66 x=0; Forward(x); if(x!=(int66)18446744073709551625)return 1; return 0;}",
            "Set.krt": "void Set(ref int66 x){x=(int66)18446744073709551625;}",
            "Forward.krt": "void Forward(ref int66 x){Set(x);}",
        }
        for order in permutations(sources):
            with self.subTest(order=order), tempfile.TemporaryDirectory(prefix='kairote-ref-files-') as directory:
                paths=[]
                for name in order:
                    path=Path(directory)/name
                    path.write_text(sources[name])
                    paths.append(str(path))
                result=subprocess.run([str(COMPILER),*paths,'output','Program'],cwd=directory,capture_output=True,text=True,timeout=30)
                output=result.stdout+result.stderr
                self.assertEqual(result.returncode,0,output)
                self.assertNotIn('AddressSanitizer',output,output)
                self.assertNotIn('runtime error:',output,output)
                binary = Path(directory) / ('Program' if (Path(directory) / 'Program').exists() else 'Program.exe')
                result=subprocess.run([str(binary)],capture_output=True,timeout=5,preexec_fn=no_core)
                self.assertEqual(result.returncode,0,result.stderr)

    def test_generic_nested_and_small_wide_argument(self):
        self.check('''
            class Box<T>{T value; public void Set(T v){value=v;} public T Get(){return value;}}
            int main(){Box<uint128> inner=new Box<uint128>(); inner.Set(5);
                Box<Box<uint128>> outer=new Box<Box<uint128>>(); outer.Set(inner);
                Box<uint128> copy=outer.Get(); if(copy.Get()!=5)return 1; return 0;}
        ''')


    def test_generic_class_function_parameters_and_returns(self):
        self.check('''
            class Box<T>{T value; public void Set(T v){value=v;} public T Get(){return value;}}
            Box<int32> Use(Box<int32> b){b.Set(11); return b;}
            int main(){Box<int32> b=new Box<int32>(); Box<int32> c=Use(b);
                if(c.Get()!=11 || b.Get()!=11)return 1; return 0;}
        ''')
        self.check("class Box<T>{T value;} int main(){Box<int32> x=new Box<uint128>(); return 0;}", "Incompatible generic")

    def test_ref_methods_and_recursion(self):
        self.check('''
            class Box<T>{public void Set(ref T x,T value){x=value;}}
            class Helper{public static void Bump(ref int x){x++;}}
            void Walk(ref int x,int n){if(n==0)return; x++; Walk(x,n-1);}
            int main(){Box<uint128> b=new Box<uint128>(); uint128 wide=0;
                b.Set(wide,(uint128)18446744073709551627);
                int x=0; Helper.Bump(ref x); Walk(x,7);
                if(x!=8 || wide!=(uint128)18446744073709551627)return 1; return 0;}
        ''')


    def test_generic_constructors_and_inferred_instances(self):
        self.check('''
            class Box<T>{T value; function Box(T v){this.value=v;} public T Get(){return this.value;}}
            int main(){var a=new Box<int32>(17); var b=new Box<uint128>(5);
                if(a.Get()!=17 || b.Get()!=5)return 1; return 0;}
        ''')
        fields = ''.join(f'T field{i};' for i in range(300))
        self.check('class Large<T>{'+fields+'''
            function Large(T v){field0=1; field299=v;}
            public T Get(){return field299+field0;}}
            int main(){var box=new Large<uint128>((uint128)18446744073709551625);
                if(box.Get()!=(uint128)18446744073709551626)return 1; return 0;}
        ''')


if __name__ == '__main__':
    unittest.main()
