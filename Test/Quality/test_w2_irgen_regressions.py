"""Runtime regressions for the W2 IrGen fixes (KAIR-78)."""
import os
from pathlib import Path
import resource
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
COMPILER = Path(os.environ.get("KRTC", ROOT / "Re.KrtC/build/KrtC")).resolve()


def no_core():
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))


class W2IrgenRegressions(unittest.TestCase):
    def check(self, source, expected_exit=0, expected_stdout=None, error=None, flags=()):
        with tempfile.TemporaryDirectory(prefix="kairote-w2-irgen-") as directory:
            work = Path(directory)
            libs = work / "libs"
            if not libs.exists() and (ROOT / "libs").is_dir():
                libs.symlink_to(ROOT / "libs")
            src, binary = work / "Main.krt", work / "Main"
            src.write_text(source)
            result = subprocess.run([str(COMPILER), *flags, str(src), "output", str(binary)],
                                    cwd=work, capture_output=True, text=True, timeout=30)
            output = result.stdout + result.stderr
            self.assertNotIn("AddressSanitizer", output, output)
            self.assertNotIn("[KrtMemoryError]", output, output)
            if error:
                self.assertNotEqual(result.returncode, 0, output + source)
                self.assertIn(error, output, output + source)
                self.assertFalse(binary.exists(), output)
                return
            self.assertEqual(result.returncode, 0, output + source)
            executed = subprocess.run([str(binary)], capture_output=True, text=True, timeout=5,
                                      preexec_fn=no_core)
            self.assertEqual(executed.returncode, expected_exit,
                             f"exit={executed.returncode}\n{source}\n{executed.stderr}")
            if expected_stdout is not None:
                self.assertIn(expected_stdout, executed.stdout)

    def test_bool_and_char_stores_truncate_in_arrays_fields_locals_and_returns(self):
        self.check("""
            class F { bool b; char c; }
            bool B() { return 5; }
            char C() { return 300; }
            int main() {
                bool[] b = new bool[1];
                b[0] = 5;
                if (b[0] != 1) return 1;
                char[] c = new char[1];
                c[0] = 300;
                if (c[0] != 44) return 2;
                F f = new F();
                f.b = 5;
                f.c = 300;
                if (f.b != 1) return 3;
                if (f.c != 44) return 4;
                bool x = 5;
                if (x != 1) return 5;
                char y = 300;
                if (y != 44) return 6;
                if (B() != 1) return 7;
                if (C() != 44) return 8;
                return 0;
            }
        """)

    def test_class_field_initializers_run_in_base_order_with_this(self):
        self.check("""
            class Base { int a = 1; }
            class Derived : Base { int b = a + 1; int c = this.b + 1; }
            int main() {
                Derived d = new Derived();
                if (d.a != 1) return 1;
                if (d.b != 2) return 2;
                if (d.c != 3) return 3;
                return 0;
            }
        """)

    def test_local_static_initializes_once_for_scalar_array_and_struct(self):
        self.check("""
            struct S { int x; }
            int scalar() { static int x = 5; x++; return x; }
            int array() { static int[] a = [1, 2]; a[0]++; return a[0]; }
            int record() { static S s; s.x++; return s.x; }
            int main() {
                if (scalar() != 6 || scalar() != 7) return 1;
                if (array() != 2 || array() != 3) return 2;
                if (record() != 1 || record() != 2) return 3;
                return 0;
            }
        """)

    def test_for_loop_scopes_truncate_shadowed_variables(self):
        self.check("""
            int main() {
                int sum = 0;
                for (int i = 0; i < 3; i++) { int x = i; sum += x; }
                for (int i = 0; i < 2; i++) { string x = "a"; sum += i; }
                if (sum != 4) return 1;
                return 0;
            }
        """)

    def test_nullable_array_fallback_keeps_pointer_width(self):
        self.check("""
            int main() {
                int[]? a = null;
                int[] b = a ?? [1, 2];
                if (b[0] != 1 || b[1] != 2) return 1;
                object o = null;
                if (o != null) return 2;
                return 0;
            }
        """)

    def test_virtual_dispatch_interface_bodyless_method_and_hash_tags(self):
        self.check("""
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
        """)

    def test_class_catch_matches_hash_tags_and_skips_unrelated_types(self):
        self.check("""
            class E {}
            class F : E {}
            int main() {
                try { throw new E(); }
                catch (F f) { return 1; }
                catch (E e) { return 0; }
                return 2;
            }
        """)

    def test_object_boxing_and_checked_casts(self):
        self.check("""
            struct S { int x; }
            interface I { int Get(); }
            struct T : I { int x; public int Get() { return x; } }
            class A { int x; }
            class B : A { int y; }
            int main() {
                object o = 42;
                if (!(o is int)) return 1;
                if ((int)o != 42) return 2;
                if (o is string) return 3;
                try { throw "abc"; }
                catch (object e) {
                    if (!(e is string)) return 4;
                    if ((string)e != "abc") return 5;
                    if ((int)e != 0) return 6;
                }
                int[] a = [1, 2];
                object ao = a;
                if (!(ao is int[])) return 7;
                int[] b = (int[])ao;
                if (b[1] != 2) return 8;
                S s = new S();
                s.x = 7;
                object so = s;
                if (!(so is S)) return 9;
                if (so is int) return 10;
                T ti = new T();
                ti.x = 9;
                I i = ti;
                if (i.Get() != 9) return 11;
                A aa = new B();
                if (!(aa is B)) return 12;
                B bb = aa as B;
                if (bb == null) return 13;
                A ac = new A();
                if (ac is B) return 14;
                B bd = ac as B;
                if (bd != null) return 15;
                return 0;
            }
        """)

    def test_struct_value_semantics_copy_nested_params_returns_arrays_and_interface(self):
        self.check("""
            struct Inner { int v; }
            struct Outer { Inner inner; int x; }
            struct S { int x = 5; }
            interface I { int Add(int amount); }
            struct Counter : I { int value; public int Add(int amount) { value += amount; return value; } }
            S Make(int v) { S s = new S(); s.x = v; return s; }
            int Take(S s) { s.x = 99; return s.x; }
            int main() {
                Outer a = new Outer();
                a.inner.v = 1;
                Outer b = a;
                b.inner.v = 2;
                if (a.inner.v != 1) return 1;
                S x = Make(5);
                if (x.x != 5) return 2;
                if (Take(x) != 99) return 3;
                if (x.x != 5) return 4;
                S[] arr = [Make(1), Make(2)];
                arr[0].x = 9;
                if (arr[1].x != 2) return 5;
                S[] slots = new S[2];
                S seed = new S();
                seed.x = 1;
                slots[0] = seed;
                slots[0].x = 7;
                if (seed.x != 1) return 6;
                Counter c = new Counter();
                c.value = 10;
                I i = c;
                if (i.Add(5) != 15 || i.Add(5) != 20) return 7;
                if (c.value != 10) return 8;
                return 0;
            }
        """)

    def test_call_receiver_side_effects_evaluated_once(self):
        self.check("""
            class C { int v; int Get() { return v; } }
            class Factory { C Make() { C c = new C(); c.v = 42; return c; } }
            int main() {
                Factory f = new Factory();
                if (f.Make().Get() != 42) return 1;
                return 0;
            }
        """)

    def test_string_and_char_array_operations(self):
        self.check("""
            int main() {
                string s = "a" + "b";
                if (s != "ab") return 1;
                string t = "abc";
                if (t != "abc") return 2;
                string[] a = ["x", "y"];
                if (a[1] != "y") return 3;
                char[] cs = (char[])"abc";
                if (cs[1] != 'b') return 4;
                return 0;
            }
        """)

    def test_ref_scalar_and_pointer_array_element_assignment(self):
        self.check("""
            void Set(ref int x) { x = 5; }
            int main() {
                int v = 0;
                Set(v);
                if (v != 5) return 1;
                unsafe(using krt.mem;) {
                    int[] a = [1, 2];
                    int* p = &a[0];
                    *p = 7;
                    if (a[0] != 7) return 2;
                }
                return 0;
            }
        """)

    def test_delete_class_object_without_destructor(self):
        self.check("""
            class C { int x; }
            int main() {
                C c = new C();
                c.x = 5;
                delete c;
                return 0;
            }
        """)

    def test_print_macro_compiles_to_console_write(self):
        self.check('using System;\nint main() { print("hi"); return 0; }\n', expected_stdout="hi")

    def test_top_level_executable_statements_rejected(self):
        message = "Top-level executable statements are not supported"
        self.check("int x = 1;\nx = 2;\nint main() { return 0; }\n", error=message)
        self.check('using System;\nConsole.Write("x");\nint main() { return 0; }\n', error=message)


if __name__ == "__main__":
    unittest.main()
