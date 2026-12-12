"""Execute Re.KrtC syntax and verify that compatibility stays opt-in."""

from pathlib import Path

from Test.SelfHost.test_native_optimizer import COMPILER, LINKER, NativeCompilerFixture

AUDIT = Path(__file__).resolve().parents[1] / "SyntaxAudit" / "cases"
COMPAT = "--compat-rekrtc"


class CompatibilityTests(NativeCompilerFixture):
    def run_program(self, path, expected=0, stdout=b""):
        result = self.run_process([str(path)], cwd=self.work, env=self.env,
                                  capture_output=True, timeout=15)
        self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
        self.assertEqual(result.stdout.rstrip(b"\n"), stdout)

    def reject(self, path, *flags, diagnostic=b"E_"):
        previous = self.work / "preserve.kro"
        previous.write_bytes(b"unchanged")
        result = self.run_process([str(COMPILER), *flags, str(path), "-c", "-o", str(previous)],
                                  cwd=self.work, env=self.env, capture_output=True, timeout=60)
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn(diagnostic, result.stderr)
        self.assertEqual(previous.read_bytes(), b"unchanged")

    def test_original_syntax_audit(self):
        # Reuse the actual inputs and expected outputs rather than editing
        # individual programs to conform to the native compiler.
        sources = sorted(AUDIT.glob("*.krt"))
        self.assertTrue(sources)
        for path in sources:
            if path.stem == "M1_lib":
                continue
            with self.subTest(source=path.name):
                files = [path]
                oracle = path.with_suffix(".exp")
                if path.stem == "M1_main":
                    files.append(AUDIT / "M1_lib.krt")
                    oracle = AUDIT / "M1_multi.exp"
                expected = oracle.read_bytes().rstrip(b"\n")
                output = self.work / path.stem
                self.command(COMPAT, *files, "-o", output)
                if expected.startswith(b"EXITCODE:"):
                    self.run_program(output, int(expected[9:]))
                else:
                    self.run_program(output, stdout=expected.removeprefix(b'"').removesuffix(b'"'))

    def test_normal_source_rules_and_reference_storage(self):
        for name in ("C64_inherit", "C70_trycatch", "C75_refparam", "test_c80_unsafe_pointers"):
            with self.subTest(strict=name):
                self.reject(AUDIT / (name + ".krt"))
        for name, body in {
            "wrong_width": "int64 x=1;Bump(x);",
            "readonly": "let x=1;Bump(x);",
            "temporary": "int x=1;Bump(x+1);",
            "pointer_outside_unsafe": "int x=42;let p=&x;let pp:int** = &p;",
            "value_inside_unsafe": "unsafe(using krt.mem;){let x=42;let p=&x;}",
        }.items():
            with self.subTest(compat=name):
                path = self.work / (name + ".krt")
                path.write_text("void Bump(ref int32 x){x++;} int main(){"+body+"return 0;}")
                self.reject(path, COMPAT)

    def test_overload_ranking_aliases_and_evaluation_order(self):
        source = self.work / "refs.krt"
        source.write_text("""
class Box {public int32 n;}
void Bump(ref int32 x){x++;}
void Pair(ref int a, ref int b){a+=2;b+=3;}
int Pick(int x){return x+1;}
int Pick(ref int x){return 11;}
int main(){
    int x=41;if(Pick(x)!=42||Pick(ref x)!=11){return 1;}
    Box b=new Box();b.n=41;Bump(b.n);if(b.n!=42){return 2;}
    int i=0;int[] a=[1,1];Pair(b:a[i++],a:a[i++]);
    if(i!=2||a[0]!=4||a[1]!=3){return 3;}
    fn(ref int)->void f=Bump;f(x);if(x!=42){return 4;}
    unsafe(using krt.mem;){
        int y=3;let p=&x;let pp:int** = &p;
        **pp+=1;*pp=&y;if(x!=43||p!=&y||*p!=3||**pp!=3){return 5;}
    }
    delete b;delete a;return 0;
}
""")
        for level in range(4):
            output = self.work / f"refs-{level}"
            self.command(COMPAT, source, f"-O{level}", "-o", output)
            self.run_program(output)

    def test_integer_promotion_pointer_offsets_and_callback_declarations(self):
        source = self.work / "widths.krt"
        source.write_text("""
int* pass(int* p){return p;}
int main(){
    int6 n=31;uint6 u=63;int10 w=-200;
    if(n+u!=(uint6)30||w+u!=-137){return 1;}
    unsafe(using krt /* separated */ . mem;){
        int x=21;let f:fn(int*)->int*=&pass;
        var slot:int*?=&x;let second:int*?*=&slot;
        *f(&x)*=2;if(x!=42||*second!=&x){return 2;}
        var p=(int*)4096;
        uint128 offset=(uint128)18446744073709551617;
        if((usize)(p+offset)!=4100||(usize)&p[offset]!=4100){return 3;}
        p+=offset;if((usize)p!=4100){return 4;}
        p-=offset;if((usize)p!=4096||(usize)(offset+p)!=4100){return 5;}
        let empty=stackalloc int[-0];
    }
    return 0;
}
""")
        for level in range(4):
            with self.subTest(level=level):
                output = self.work / f"widths-{level}"
                self.command(COMPAT, source, f"-O{level}", "-o", output)
                self.run_program(output)

    def test_memory_permission_is_lexical_and_independent_of_ffi(self):
        for name, body in {
            "ffi": "unsafe(using Acme.FFI;){let q=&x;}",
            "other": "unsafe(using krt.memory;){let q=&x;}",
            "after": "unsafe(using krt.mem;){let q=&x;}let r=&x;",
            "array": "let a=[&x];",
            "stack": "let q=stackalloc int[1];",
            "cast": "return (int)(usize)p;",
            "increment": "p++;",
            "comparison": "return p==p?0:1;",
            "index": "let a=p[1];",
        }.items():
            with self.subTest(name=name):
                path = self.work / (name + ".krt")
                path.write_text("int leak(int* p){int x=1;" + body + "return 0;} int main(){return 0;}")
                self.reject(path, COMPAT, diagnostic=b"E_UNSAFE_MEMORY")

    def test_invalid_pointer_writes_counts_and_compound_operators(self):
        for name, body in {
            "readonly_pointer": "int x=1;int y=2;let p=&x;p=&y;",
            "negative_size": "let p=stackalloc int[-1];",
            "boolean_left": "bool b=true;b&=1;",
            "boolean_right": "int x=1;x<<=true;",
            "float_left": "float64 n=1.0;n^=4;",
            "float_right": "int n=2;n|=1.5;",
        }.items():
            with self.subTest(name=name):
                path = self.work / (name + ".krt")
                path.write_text("int main(){unsafe(using krt.mem;){" + body + "}return 0;}")
                self.reject(path, COMPAT, diagnostic=b"E_STACK_SIZE" if name == "negative_size" else b"E_")

    def test_keyword_return_contract_across_modules(self):
        provider = self.work / "provider.krt"
        provider.write_text("""
public function Add(int32 x){return x+2;}
public function NoResult(){var f=function(int x)=>x+1;f(1);}
""")
        user = self.work / "consumer.krt"
        user.write_text("int main(){fn(int32)->int64 f=Add;NoResult();return f(40)==42?0:1;}")
        obj = self.work / "provider.kro"
        self.command(provider, "-c", "-o", obj)
        output = self.work / "linked"
        self.command(user, obj, "-o", output)
        self.run_program(output)

    def test_keyword_override_dispatch_from_base_reference_and_kro(self):
        provider = self.work / "base.krt"
        provider.write_text("public class A{public function Get(){return 1;}}")
        consumer = self.work / "derived.krt"
        consumer.write_text("""
class B:A{public override function Get(){return 42;}}
int main(){A a=new B();int answer=a.Get();delete a;return answer;}
""")
        obj = provider.with_suffix(".kro")
        self.command(COMPAT, provider, "-c", "-o", obj)
        for path in (provider, obj):
            with self.subTest(input=path.suffix):
                output = self.work / ("dispatch" + path.suffix + ".out")
                self.command(COMPAT, consumer, path, "-o", output)
                self.run_program(output, expected=42)

    def test_untyped_returns_and_invalid_storage_are_rejected(self):
        for name, source in {
            "void_type": "class Box<T>{T field;} int main(){Box<void> b=new Box<void>();return 0;}",
            "void_call": "int F<T>(){return 1;} int main(){return F<void>();}",
            "void_nested": "class Box<T>{T field;} int main(){Box<Box<void>> b;return 0;}",
            "void_field": "struct S{void item;}int main(){S s;return 0;}",
            "void_class": "class C{public void x;}int main(){C c=new C();return 0;}",
            "void_global": "void slot;int main(){return 0;}",
            "void_arg": "int Ignore(void x){return 1;}int main(){return 0;}",
            "void_alloc": "int main(){var x=new void[1];return 0;}",
            "void_stack": "int main(){unsafe(using krt.mem;){var x=stackalloc void[1];}return 0;}",
            "void_array": "int main(){void[] x;return 0;}",
            "void_return": "function Empty(){}int main(){var a=Empty();return 0;}",
            "float_result": "function F(){return 42.5;}int main(){return F();}",
            "wide_result": "function F(){return (int128)1<<70;}int main(){return F();}",
        }.items():
            with self.subTest(name=name):
                path = self.work / (name + ".krt")
                path.write_text(source)
                self.reject(path)
        self.execute("""
class Box<T>{public T item;}
void F(){}
int main(){unsafe(using krt.mem;){
    Box<void*> p=new Box<void*>();int x=42;p.item=(void*)&x;
    Box<fn()->void> c=new Box<fn()->void>();c.item=F;c.item();
    int y=*(int*)p.item;delete p;delete c;return y==42?0:1;
}}
""")

    def test_worker_and_project_cache_keep_the_language_mode(self):
        config = self.work / "project.krt"
        config.write_text('function Configure(Project p){p.CompileTogether(false);'
                          'p.Sources("main.krt","bump.krt");p.Output("bin/program");}')
        (self.work / "bump.krt").write_text("void Bump(ref int x){x++;}")
        (self.work / "main.krt").write_text("int main(){int x=41;Bump(x);return x==42?0:1;}")
        output = self.work / "bin/program"
        self.command("build", config, "-j2", COMPAT)
        self.run_program(output)
        previous = output.read_bytes()
        result = self.run_process([str(COMPILER), "build", str(config), "-j2", "--linker", str(LINKER)],
                                  cwd=self.work, env=self.env, capture_output=True, timeout=120)
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(output.read_bytes(), previous)
        self.command("build", config, "-j2", COMPAT)
        self.run_program(output)

    def test_nested_scope_restores_parameter(self):
        self.execute("""
int f(int x){if(x>0){let x=7;if(x!=7){return 1;}}return x;}
int main(){return f(42)==42?0:1;}
""")
        bad = self.work / "shadow.krt"
        bad.write_text("int f(int x){int x=7;return x;}int main(){return f(1);}")
        self.reject(bad)
