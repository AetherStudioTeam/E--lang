"""Regression tests for W2 semantic support fixes."""
import os
from pathlib import Path
import resource
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
COMPILER = Path(os.environ.get("KRTC", ROOT / "Re.KrtC/build/KrtC")).resolve()
HARNESS_SOURCES = (
    "Re.KrtC/src/Compiler/Frontend/Semantic/Generics.c",
    "Re.KrtC/src/Compiler/Frontend/Semantic/SymbolTable.c",
    "Re.KrtC/src/Core/Memory/Allocator.c",
)


def no_core():
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))


class SemanticSupportRegressions(unittest.TestCase):
    def check(self, source, error=None, expected_exit=0):
        if not COMPILER.is_file():
            self.skipTest(f"KrtC compiler not found at {COMPILER}")
        with tempfile.TemporaryDirectory(prefix="kairote-w2-sem-") as directory:
            work = Path(directory)
            libs = ROOT / "libs"
            if libs.is_dir():
                (work / "libs").symlink_to(libs)
            source_path = work / "Main.krt"
            binary = work / "Main"
            source_path.write_text(source)
            result = subprocess.run([str(COMPILER), str(source_path), "output", str(binary)], cwd=work,
                                    capture_output=True, text=True, timeout=60)
            output = result.stdout + result.stderr
            self.assertNotIn("[KrtMemoryError]", output, output + source)
            self.assertNotIn("AddressSanitizer", output, output + source)
            self.assertNotIn("runtime error:", output, output + source)
            if error is not None:
                self.assertNotEqual(result.returncode, 0, output + source)
                self.assertIn(error, output, output + source)
                self.assertFalse(binary.exists(), output)
                return
            self.assertEqual(result.returncode, 0, output + source)
            try:
                executed = subprocess.run([str(binary)], capture_output=True, text=True, timeout=10,
                                          preexec_fn=no_core)
            except OSError as exc:
                self.skipTest(f"compiled binary cannot execute on this host: {exc}")
            self.assertEqual(executed.returncode, expected_exit,
                             f"exit={executed.returncode}\n{source}\n{executed.stderr}")

    def run_harness(self, source):
        compiler = os.environ.get("CC", "cc")
        with tempfile.TemporaryDirectory(prefix="kairote-w2-harness-") as directory:
            work = Path(directory)
            harness = work / "Harness.c"
            binary = work / "Harness"
            harness.write_text(source)
            includes = [ROOT / "Re.KrtC/src", ROOT / "Re.KrtC/src/Core", ROOT / "Re.KrtC/Shared"]
            command = [compiler, "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
                       *["-I" + str(path) for path in includes], str(harness),
                       *[str(ROOT / path) for path in HARNESS_SOURCES], "-lpthread", "-lm", "-o", str(binary)]
            try:
                build = subprocess.run(command, capture_output=True, text=True, timeout=120)
            except OSError as exc:
                self.skipTest(f"C compiler unavailable: {exc}")
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            executed = subprocess.run([str(binary)], capture_output=True, text=True, timeout=30)
            self.assertEqual(executed.returncode, 0, executed.stdout + executed.stderr)

    def test_array_literals_match_array_parameter_overloads(self):
        self.check("""
class Pick {
    public static int32 Sum(int32[] values) { return values[1]; }
    public static int32 Sum(int32[] values, int32 extra) { return values[1] + extra; }
}
int32 main() {
    int32 first = Pick.Sum([1, (int64)2]);
    int32 second = Pick.Sum([1, (int64)2], 3);
    if (first != 2 || second != 5) { return 1; }
    return 0;
}
""")
        self.check("""
class Pick { public static int32 Sum(int32[] values) { return values[1]; } }
int32 main() {
    int64[] wide = [1, 2];
    return Pick.Sum(wide);
}
""", error="Undefined method: Pick.Sum")

    def test_receiver_methods_named_syscall_and_global_prefix_resolve_normally(self):
        self.check("""
int32 plain() { return 5; }
class Box {
    public int32 syscall() { return 7; }
}
class StaticBox {
    public static int32 syscall() { return 9; }
}
int32 main() {
    Box box = new Box();
    if (box.syscall() != 7) { return 1; }
    if (StaticBox.syscall() != 9) { return 2; }
    if (global::plain() != 5) { return 3; }
    return 0;
}
""")

    def test_mangled_parameter_scoring_matches_int8_and_char(self):
        self.check("""
class Pick {
    public static int32 Select(int8 value) { return 1; }
    public static int32 Select(int16 value) { return 2; }
    public static int32 ByChar(char value) { return 3; }
    public static int32 ByChar(int8 value) { return 4; }
}
int32 main() {
    byte b = 65;
    if (Pick.Select(100) != 2) { return 1; }
    if (Pick.ByChar(b) != 3) { return 2; }
    if (Pick.ByChar('A') != 3) { return 3; }
    if (Pick.ByChar((int8)-5) != 4) { return 4; }
    return 0;
}
""")

    def test_nonclass_variable_method_call_is_reported(self):
        cases = [
            ("""class Box { public int32 Read() { return 7; } }
int32 main() { int32 x = 1; return x.Read(); }
""", "'x' is not a class instance and has no method 'Read'"),
            ("""int32 x__Read() { return 5; }
class Box { public int32 Read() { return 7; } }
int32 main() { int32 x = 1; return x.Read(); }
""", "'x' is not a class instance and has no method 'Read'"),
            ("""class Foo { public static int32 Value() { return 7; } }
int32 main() { int32 Foo = 3; return Foo.Value(); }
""", "'Foo' is not a class instance and has no method 'Value'"),
            ("""class Foo { public static int32 Value() { return 7; } }
class Other { public int32 x; }
int32 main() { Other Foo = new Other(); return Foo.Value(); }
""", "Undefined method: Other.Value"),
        ]
        for source, diagnostic in cases:
            with self.subTest(diagnostic=diagnostic):
                self.check(source, error=diagnostic)
        self.check("""
class Box { public static int32 Read() { return 7; } }
int32 main() { return Box.Read() - 7; }
""")

    def test_static_protected_access_control(self):
        self.check("""
class Box { protected static int32 Read() { return 7; } }
int32 main() { return Box.Read(); }
""", error="Cannot access protected member 'Read' of Box")
        self.check("""
class Box { private static int32 Read() { return 7; } }
int32 main() { return Box.Read(); }
""", error="Cannot access private member 'Read' of Box")
        self.check("""
class Parent { protected static int32 Secret() { return 7; } }
class Child : Parent { public static int32 Use() { return Parent.Secret(); } }
int32 main() { return Child.Use() - 7; }
""")

    def test_generics_null_type_arguments_are_rejected(self):
        self.run_harness(r'''
#include "Compiler/Frontend/Semantic/Generics.h"
#include "Core/Utils/KrtCommon.h"
#include <assert.h>
#include <string.h>

int main(void) {
    GenericRegistry* registry = generics_create_registry();
    assert(registry);
    GenericParameter* params = NULL;
    assert(generics_add_parameter(&params, "A"));
    assert(generics_add_parameter(&params, "B"));
    assert(generics_register_type(registry, "Box", params, 2, NULL));
    GenericType* type = generics_lookup_type(registry, "Box");
    assert(type && type->parameter_count == 2);
    const char* valid[2] = {"int32", "char"};
    const char* with_null[2] = {"int32", NULL};
    assert(generics_validate_instantiation(type, valid, 2));
    assert(!generics_validate_instantiation(type, with_null, 2));
    assert(!generics_validate_instantiation(type, NULL, 2));
    assert(!generics_validate_instantiation(type, valid, 1));
    assert(!generics_validate_instantiation(NULL, valid, 2));
    SymbolTable* table = symbol_table_create();
    assert(table);
    assert(!generics_instantiate_type(registry, "Box", with_null, 2, table));
    assert(!symbol_table_lookup(table, "Box<int32,>"));
    assert(generics_instantiate_type(registry, "Box", valid, 2, table));
    assert(symbol_table_lookup(table, "Box<int32,char>"));
    assert(!generics_build_instantiated_name("Box", with_null, 2));
    const char* built = generics_build_instantiated_name("Box", valid, 2);
    assert(built && !strcmp(built, "Box<int32,char>"));
    KRT_FREE((void*)built);
    symbol_table_destroy(table);
    generics_destroy_registry(registry);
    return 0;
}
''')

    def test_symbol_table_namespace_lookup_does_not_fall_back_to_outer_scope(self):
        self.run_harness(r'''
#include "Compiler/Frontend/Semantic/SymbolTable.h"
#include <assert.h>

int main(void) {
    SymbolTable* table = symbol_table_create();
    assert(table);
    SymbolEntry* box = symbol_table_declare(table, "Box", SYMBOL_CLASS, 0);
    assert(box);
    box->nested_table = symbol_table_create();
    assert(box->nested_table);
    SymbolEntry* member = symbol_table_declare(box->nested_table, "Present", SYMBOL_FUNCTION, 0);
    assert(member);
    SymbolEntry* global = symbol_table_declare(table, "Read", SYMBOL_FUNCTION, 0);
    assert(global);
    assert(symbol_table_lookup_in_namespace(table, "Box", "Present") == member);
    assert(symbol_table_lookup_in_namespace(table, "Box", "Read") == NULL);
    symbol_table_destroy(table);
    return 0;
}
''')

    def test_generic_substitutes_new_array_and_as_types(self):
        self.check("""
class Base {}
class Derived : Base {}
class Buffer<T> {
    public T[] items;
    public void Resize() { items = new T[4]; }
}
class Box<T> {
    public bool Is(object value) { return (value as T) != null; }
}
int32 main() {
    Buffer<int32> numbers = new Buffer<int32>();
    numbers.Resize();
    if (numbers.items.Length != 4) { return 1; }
    numbers.items[2] = 17;
    if (numbers.items[2] != 17) { return 2; }
    Box<Derived> objects = new Box<Derived>();
    Derived item = new Derived();
    object boxed = item;
    if (!objects.Is(boxed)) { return 3; }
    object empty = null;
    if (objects.Is(empty)) { return 4; }
    return 0;
}
""")
        self.check("""
namespace Ns {
    class Item { public int32 id; }
    class Buffer<T> {
        public T[] items;
        public void Make() { items = new T[2]; }
    }
    class Box<T> {
        public bool Is(object value) { return (value as T) != null; }
    }
}
int32 main() {
    Ns.Buffer<Ns.Item> buffer = new Ns.Buffer<Ns.Item>();
    buffer.Make();
    if (buffer.items.Length != 2) { return 1; }
    Ns.Item item = new Ns.Item();
    item.id = 1;
    buffer.items[0] = item;
    if (buffer.items[0].id != 1) { return 2; }
    Ns.Box<Ns.Item> box = new Ns.Box<Ns.Item>();
    object boxed = item;
    if (!box.Is(boxed)) { return 3; }
    return 0;
}
""")

    def test_namespace_resolution_respects_local_shadowing(self):
        self.check("""
namespace Ns {
    class Foo { public int32 x; public Foo() { x = 5; } }
    int32 Test() { Foo Foo = new Foo(); Foo.x = 7; return Foo.x; }
}
int32 main() { return Ns.Test() - 7; }
""")
        self.check("""
namespace Ns {
    int32 foo() { return 1; }
    int32 Test() { var foo = function(int32 x) => x + 1; return foo(41); }
}
int32 main() { return Ns.Test() - 42; }
""")
        self.check("""
namespace Ns {
    int32 foo() { return 1; }
    int32 Apply(fn(int32)->int32 foo) { return foo(41); }
}
int32 main() { return Ns.Apply(function(int32 x) => x + 1) - 42; }
""")

    def test_namespace_static_function_call_is_rewritten(self):
        self.check("""
namespace Ns {
    static int32 Helper() { return 5; }
    static int32 Add(int32 a, int32 b) { return a + b; }
}
int32 main() {
    if (Ns.Helper() != 5) { return 1; }
    if (Ns.Add(20, 22) != 42) { return 2; }
    return 0;
}
""")

    def test_generic_static_variable_type_is_synced(self):
        self.check("""
class Counter<T> {
    public static T value;
    public static T Get() { return value; }
    public static void Set(T next) { value = next; }
}
class Store<T> {
    public static T[] items;
    public static void Init() { items = new T[4]; }
    public static void Put(int32 index, T value) { items[index] = value; }
    public static T Read(int32 index) { return items[index]; }
}
int32 main() {
    Counter<int32> counter = new Counter<int32>();
    counter.Set(17);
    if (counter.Get() != 17) { return 1; }
    Store<int32> store = new Store<int32>();
    store.Init();
    store.Put(2, 42);
    if (store.Read(2) != 42) { return 2; }
    return 0;
}
""")


if __name__ == "__main__":
    unittest.main()
