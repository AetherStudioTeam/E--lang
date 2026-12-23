"""Regression coverage for the Re.KrtC middle-end and semantic fixes."""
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


class MiddleRegressions(unittest.TestCase):
    def check(self, source, error=None, flags=(), expected_exit=0):
        with tempfile.TemporaryDirectory(prefix='kairote-middle-') as directory:
            work = Path(directory)
            link = work / 'libs'
            if not link.exists():
                os.symlink(ROOT / 'libs', link, target_is_directory=True)
            src, binary = work / 'Main.krt', work / 'Main'
            src.write_text(source)
            result = subprocess.run([str(COMPILER), *flags, str(src), 'output', str(binary)],
                                    cwd=work, capture_output=True, text=True, timeout=30)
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

    def test_foreach_managed_control_flow_and_loop_variable_shadowing(self):
        self.check('''
            int main() {
                int[] values = [1, 2, 3, 4, 5];
                int sum = 0;
                foreach (int value in values) {
                    if (value == 2) { continue; }
                    if (value == 5) { break; }
                    sum += value;
                }
                if (sum != 8) { return 1; }
                int outer = 0;
                for (int i = 0; i < 3; i++) {
                    foreach (int value in values) {
                        if (value > 2) { break; }
                        if (value == 2) { continue; }
                        outer += i * 10 + value;
                    }
                }
                if (outer != 33) { return 2; }
                int item = 99;
                int total = 0;
                foreach (int item in values) { total += item; }
                if (item != 99 || total != 15) { return 3; }
                int after = 0;
                for (int i = 0; i < 5; i++) {
                    if (i == 2) { break; }
                    after += i;
                }
                if (after != 1) { return 4; }
                int count = 0;
                foreach (int value in values) {
                    foreach (int nested in values) {
                        if (nested == 4) { break; }
                        if (nested == 3) { continue; }
                        count += 1;
                    }
                    if (value == 2) { break; }
                }
                if (count != 4) { return 5; }
                return 0;
            }
        ''')

    def test_foreach_string_unmanaged_view_and_null_arrays(self):
        self.check('''
            public static extern int64 syscall(int64 n, int64 a1, int64 a2, int64 a3,
                                               int64 a4, int64 a5, int64 a6);
            int main() {
                string text = "abc";
                int sum = 0;
                foreach (char c in text) { sum += c; }
                if (sum != ('a' + 'b' + 'c')) { return 1; }
                int count = 0;
                foreach (char c in "") { count++; }
                if (count != 0) { return 2; }
                string none = null;
                count = 0;
                foreach (char c in none) { count++; }
                if (count != 0) { return 3; }
                int32[] absent = null;
                count = 0;
                foreach (int32 value in absent) { count++; }
                if (count != 0) { return 4; }
                unsafe(using krt.mem;) {
                    int64 address = syscall(9, 0, 4096, 3, 34, -1, 0);
                    if (address <= 0) { return 5; }
                    int32[] view = (int32[])(int64)address;
                    view[0] = 40;
                    view[1] = 2;
                    int seen = 0;
                    foreach (int32 value in view) { seen += value; }
                    if (seen != 0) { return 6; }
                    if (view.Length != 0) { return 7; }
                    if (syscall(11, address, 4096, 0, 0, 0, 0) != 0) { return 8; }
                }
                return 0;
            }
        ''')

    def test_array_length_managed_null_and_string_view(self):
        self.check('''
            int main() {
                int32[] values = [10, 20, 30];
                if (values.Length != 3) { return 1; }
                int32[] empty = new int32[0];
                if (empty.Length != 0) { return 2; }
                int32[] missing = null;
                if (missing.Length != 0) { return 3; }
                string text = "abc";
                unsafe(using krt.mem;) {
                    char[] view = (char[])text;
                    if (view != null && view.Length != 0) { return 4; }
                }
                if (text.Length != 3) { return 5; }
                return 0;
            }
        ''')

    def test_pointer_array_declaration_and_length(self):
        self.check('''
            int main() {
                unsafe(using krt.mem;) {
                    int32 a = 1;
                    int32 b = 2;
                    int32 c = 3;
                    int32*[] pointers = [&a, &b, &c];
                    if (pointers.Length != 3) { return 1; }
                    int32*[] other = [&a, &b];
                    if (other.Length != 2) { return 2; }
                    delete pointers;
                    delete other;
                }
                return 0;
            }
        ''')

    def test_class_array_parameters_static_methods_and_declaration_scope(self):
        self.check('''
            int first() { return 1; }
            class Mid {
                public int32[] stored;
                function Mid(int32[] init) { stored = init; }
                public int64 Total(int32[] values) {
                    int64 total = 0;
                    foreach (int32 value in values) { total += value; }
                    return total;
                }
                public int32 First(int32[] values) { return values[0]; }
                public int32 Stored() { return stored[0]; }
                public static int64 Sum(int32[] values) {
                    int64 total = 0;
                    foreach (int32 value in values) { total += value; }
                    return total;
                }
                public int Get() { return 10; }
            }
            int second() {
                int value = 0;
                value += 2;
                return value;
            }
            int main() {
                Mid mid = new Mid([10, 20, 30]);
                if (mid.Total([1, 2, 3]) != 6) { return 1; }
                if (mid.Total(mid.stored) != 60) { return 2; }
                if (mid.First([7, 8]) != 7) { return 3; }
                if (mid.Stored() != 10) { return 4; }
                if (Mid.Sum([4, 5]) != 9) { return 5; }
                if (first() != 1 || second() != 2) { return 6; }
                if (mid.Get() != 10) { return 7; }
                return 0;
            }
            class AfterMain {
                public int Value() { return 42; }
            }
            int tail() {
                AfterMain item = new AfterMain();
                return item.Value();
            }
        ''')
        self.check('''
            class AfterMain { public int Value() { return 42; } }
            int main() { AfterMain item = new AfterMain(); return item.Value(); }
        ''', expected_exit=42)

    def test_new_without_constructors_and_overloads(self):
        self.check('''
            class Empty { public int32 value; public int32 extra; }
            class One {
                public int32 a;
                function One(int32 value) { a = value; }
            }
            class Many {
                public int32 a;
                public int32 b;
                public int32 c;
                public int32 d;
                function Many() { a = 1; b = 2; c = 3; d = 4; }
                function Many(int32 x) { a = x; b = 2; c = 3; d = 4; }
                function Many(int32 x, int32 y) { a = x; b = y; c = 3; d = 4; }
                function Many(int32 x, int32 y, int32 z, int32 w) { a = x; b = y; c = z; d = w; }
            }
            class Box<T> {
                public T value;
                function Box(T v) { value = v; }
            }
            int main() {
                Empty empty = new Empty();
                empty.value = 7;
                if (empty.value != 7) { return 1; }
                empty = new Empty();
                if (empty.value != 0 || empty.extra != 0) { return 2; }
                One one = new One(42);
                if (one.a != 42) { return 3; }
                Many none = new Many();
                Many single = new Many(5);
                Many pair = new Many(6, 7);
                Many full = new Many(8, 9, 10, 11);
                if (none.a + none.b + none.c + none.d != 10) { return 4; }
                if (single.a + single.b != 7 || pair.a + pair.b != 13) { return 5; }
                if (full.a + full.b + full.c + full.d != 38) { return 6; }
                var box = new Box<int32>(17);
                if (box.value != 17) { return 7; }
                var wide = new Box<uint128>((uint128)18446744073709551625);
                if (wide.value != (uint128)18446744073709551625) { return 8; }
                delete empty;
                delete one;
                delete none;
                delete single;
                delete pair;
                delete full;
                delete box;
                delete wide;
                return 0;
            }
        ''')
        self.check('''
            class Explicit { function Explicit(int32 a, int32 b) {} }
            int main() { Explicit value = new Explicit(1); return 0; }
        ''', error='has no constructor accepting 1 argument')
        self.check('''
            class Explicit { function Explicit(int32 a) {} }
            int main() { Explicit value = new Explicit(1, 2); return 0; }
        ''', error='no constructor accepting 2 argument')

    def test_parameter_shadowing_in_nested_blocks_and_functions(self):
        self.check('''
            int Shadow(int32 value) {
                int32 sum = 0;
                if (true) {
                    int32 value = 5;
                    sum += value;
                    {
                        int32 value = 8;
                        sum += value;
                    }
                    sum += value;
                }
                return sum + value;
            }
            int main() {
                if (Shadow(10) != 28) { return 1; }
                int32 outer = 3;
                for (int32 i = 0; i < 2; i++) {
                    int32 outer = i + 4;
                    if (outer != i + 4) { return 2; }
                }
                if (outer != 3) { return 3; }
                return 0;
            }
        ''')

    def test_string_equality_null_and_rejections(self):
        self.check('''
            int main() {
                string text = "hello";
                string missing = null;
                if (!(text == "hello")) { return 1; }
                if (text != "hello") { return 2; }
                if (text == null || null == text) { return 3; }
                if (!(text != null) || !(null != text)) { return 4; }
                if (!(missing == null) || !(null == missing)) { return 5; }
                if (missing != null || null != missing) { return 6; }
                if (missing == text || text == missing) { return 7; }
                if (!(missing != text) || !(text != missing)) { return 8; }
                return 0;
            }
        ''')
        self.check('''
            int main() { string text = "a"; if (text < "b") { return 1; } return 0; }
        ''', error='String values only support equality comparisons')
        self.check('''
            int main() { string text = "a"; if (text >= "b") { return 1; } return 0; }
        ''', error='String values only support equality comparisons')
        self.check('''
            int main() { string text = "a"; if (text == 1) { return 1; } return 0; }
        ''', error='String values only support equality comparisons with another string or null')

    def test_string_concatenation_compound_and_interpolation(self):
        self.check('''
            class Holder { public string text; }
            int main() {
                string left = "ab";
                string right = "cd";
                if (left + right != "abcd") { return 1; }
                if ("a" + "b" != "ab") { return 2; }
                string missing = null;
                string interp = $"x{missing}y";
                if (interp != "xy") { return 3; }
                if ($"{left}{right}" != "abcd") { return 4; }
                string text = "hello";
                text += " world";
                if (text != "hello world") { return 5; }
                text += missing;
                if (text != "hello world") { return 6; }
                Holder holder = new Holder();
                holder.text = "a" + "b";
                if (holder.text != "ab") { return 7; }
                string[] items = ["c"];
                items[0] += "d";
                if (items[0] != "cd") { return 8; }
                string empty = null;
                empty += "z";
                if (empty != "z") { return 9; }
                return 0;
            }
        ''')
        self.check('''
            int main() { string text = "a"; text -= "b"; return 0; }
        ''', error='String values only support += concatenation')
        self.check('''
            int main() { string text = "a"; text += 1; return 0; }
        ''', error='String concatenation requires another string or null')

    def test_switch_multiple_cases_default_continue_and_nested(self):
        self.check('''
            int main() {
                int32 sum = 0;
                for (int32 i = 0; i < 6; i++) {
                    switch (i) {
                        case 0: sum += 1; break;
                        case 1: sum += 2; break;
                        case 2: continue;
                        case 3: sum += 4; break;
                        default: sum += 8; break;
                    }
                    sum += 100;
                }
                if (sum != 523) { return 1; }
                int32 x = 0;
                for (int32 i = 0; i < 5; i++) {
                    switch (i) {
                        case 0: x += 1; break;
                        case 1: x += 2; break;
                        case 2: x += 4; break;
                        case 3: x += 8; break;
                    }
                    x += 10;
                }
                if (x != 65) { return 2; }
                int32 nested = 0;
                for (int32 i = 0; i < 5; i++) {
                    switch (i) {
                        case 0: continue;
                        case 1:
                            switch (2) {
                                case 2: nested += 10; break;
                                default: return 3;
                            }
                            break;
                        case 2: continue;
                        case 3: nested += 30; break;
                        default: nested += 40; break;
                    }
                    nested++;
                }
                if (nested != 83) { return 4; }
                int32 single = 0;
                switch (7) { case 1: single = 1; break; case 7: single = 7; break; }
                if (single != 7) { return 5; }
                return 0;
            }
        ''')

    def test_try_multiple_catch_types_finally_and_catch_variable(self):
        self.check('''
            int ReturnThroughFinally(ref int32 log) {
                try { return 42; } finally { log += 1; }
            }
            int main() {
                int32 log = 0;
                try {
                    log += 1;
                    throw new Exception("boom");
                    log += 100;
                } catch (Exception e) {
                    if (e.Message != "boom") { return 1; }
                    log += 10;
                } finally {
                    log += 100;
                }
                if (log != 111) { return 2; }
                int32 caught = 0;
                try {
                    throw 7;
                } catch (string text) {
                    return 3;
                } catch (int32 code) {
                    caught = code;
                } finally {
                    log += 1;
                }
                if (caught != 7 || log != 112) { return 4; }
                int32 outer = 0;
                try {
                    try {
                        throw 9;
                    } catch (string text) {
                        outer = 100;
                    } finally {
                        log += 10;
                    }
                } catch (int32 value) {
                    outer = value;
                }
                if (outer != 9 || log != 122) { return 5; }
                if (ReturnThroughFinally(ref log) != 42) { return 6; }
                if (log != 123) { return 7; }
                try {
                    throw "text";
                } catch (int32 code) {
                    return 8;
                } catch (string message) {
                    if (message != "text") { return 9; }
                } catch (Exception e) {
                    return 10;
                }
                int32 catches = 0;
                try {
                    throw new Exception("fallback");
                } catch (int32 code) {
                    return 11;
                } catch () {
                    catches = 1;
                }
                if (catches != 1) { return 12; }
                return 0;
            }
        ''')

    def test_delete_unmanaged_view_noop_and_stackalloc_rejections(self):
        self.check('''
            public static extern int64 syscall(int64 n, int64 a1, int64 a2, int64 a3,
                                               int64 a4, int64 a5, int64 a6);
            int main() {
                unsafe(using krt.mem;) {
                    int64 address = syscall(9, 0, 4096, 3, 34, -1, 0);
                    if (address <= 0) { return 1; }
                    int32[] view = (int32[])(int64)address;
                    view[0] = 42;
                    delete view;
                    if (view[0] != 42) { return 2; }
                    if (syscall(11, address, 4096, 0, 0, 0, 0) != 0) { return 3; }
                    string text = "abc";
                    char[] chars = (char[])text;
                    delete chars;
                    if (text != "abc") { return 4; }
                }
                int32[] owned = [1, 2, 3];
                delete owned;
                return 0;
            }
        ''')
        self.check('''
            int main() {
                unsafe(using krt.mem;) {
                    int32[] buffer = stackalloc int32[4];
                    delete buffer;
                }
                return 0;
            }
        ''', error='delete cannot be applied to a stackalloc')
        self.check('''
            int main() {
                unsafe(using krt.mem;) {
                    int32[] buffer = stackalloc int32[4];
                    int32[] alias = buffer;
                    delete alias;
                }
                return 0;
            }
        ''', error='delete cannot be applied to a stackalloc')
        self.check('''
            int main() {
                unsafe(using krt.mem;) {
                    int32[] buffer = stackalloc int32[4];
                    int32[] alias = (int32[])buffer;
                    delete alias;
                }
                return 0;
            }
        ''', error='delete cannot be applied to a stackalloc')

    def test_duplicate_cross_file_definition_is_reported(self):
        with tempfile.TemporaryDirectory(prefix='kairote-middle-files-') as directory:
            work = Path(directory)
            first = work / 'Main.krt'
            second = work / 'Other.krt'
            first.write_text('int Same() { return 1; }\nint main() { return Same(); }\n')
            second.write_text('int Same() { return 2; }\n')
            result = subprocess.run([str(COMPILER), str(first), str(second), 'output', str(work / 'Main')],
                                    cwd=work, capture_output=True, text=True, timeout=30)
            output = result.stdout + result.stderr
            self.assertGreater(result.returncode, 0, output)
            self.assertIn('already defined', output)
            self.assertFalse((work / 'Main').exists(), output)


if __name__ == '__main__':
    unittest.main()
