"""Build and execute three self-hosted generations; retain all evidence.

Only seed() invokes the C-written Stage 0 and assembles its single input module.
Subsequent compiler generations read the original Kairote source files through
their native CLI with an empty PATH. The Python harness records evidence and
links emitted KROs through the absolute ArkLink path.
"""
import argparse
import ast
from contextlib import nullcontext
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[2]
SEED_DEFAULT = ROOT / "build/Re.KrtC/KrtC"
LINKER_DEFAULT = ROOT / "build/ArkLink/ArkLink"
KRTC = Path(os.environ.get("KRTC", SEED_DEFAULT if SEED_DEFAULT.exists() else ROOT / "Re.KrtC/build/KrtC")).resolve()
ARKLINK = Path(os.environ.get("ARKLINK", LINKER_DEFAULT if LINKER_DEFAULT.exists() else ROOT / "ArkLink/build/ArkLink")).resolve()

# VM tests are deprecated; keep bootstrap acceptance on the native CLI only.
NATIVE_DRIVER_MODULES = (
    "Test.SelfHost.test_native_driver",
    "Test.SelfHost.test_native_registers",
    "Test.SelfHost.test_native_ssa",
    "Test.SelfHost.test_semantic_restoration",
    "Test.SelfHost.test_http_server",
    "Test.SelfHost.test_struct_linkage",
    "Test.SelfHost.test_native_backend",
    "Test.SelfHost.test_generator_modules",
    "Test.SelfHost.test_module_abi",
    "Test.SelfHost.test_native_linking",
    "Test.SelfHost.test_linkage_boundaries",
    "Test.SelfHost.test_inheritance",
    "Test.SelfHost.test_interfaces",
    "Test.SelfHost.test_native_exceptions",
    "Test.SelfHost.test_native_collections",
)



def compiler_sources(root=ROOT):
    return sorted(p for p in (root / "SelfHost").rglob("*.krt") if p.name != "project.krt")


def seed_support(root=ROOT):
    """Linux platform adapters exist only in the C compiler's translation unit."""
    return tuple(root / "SelfHost" / name for name in (
        "Bootstrap/Stage0Linux.krt.inc", "Runtime/PlatformLinux.krt.inc", "Bootstrap/HostLinux.krt.inc",
    ))


def seed_source_bundle(sources, root=ROOT):
    return "\n".join(path.read_text() for path in (*sources, *seed_support(root)))


def file_sha256(path):
    try:
        return hashlib.sha256(Path(path).read_bytes()).hexdigest()
    except OSError as error:
        raise RuntimeError(f"Cannot verify artifact {path}: {error}") from error


def summary_sha256(value):
    return hashlib.sha256(json.dumps(value, sort_keys=True, separators=(",", ":")).encode()).hexdigest()


def unittest_summary(stderr):
    count = re.search(r"Ran (\d+) tests? in", stderr)
    summary = re.search(r"^OK(?: \((.*)\))?$", stderr, re.MULTILINE)
    details = summary.group(1) or "" if summary else ""
    skipped = re.search(r"skipped=(\d+)", details)
    expected_failures = re.search(r"expected failures=(\d+)", details)
    return {"test_count": int(count.group(1)) if count else None,
            "ok": summary is not None,
            "skipped": int(skipped.group(1)) if skipped else 0,
            "expected_failures": int(expected_failures.group(1)) if expected_failures else 0}

PROBES = {
    "constant": ("int32 main() { return 7; }", 7),
    "logic": ("int32 main() { if (!true || !false != true) { return 1; } return 19; }", 19),
    "nested": ("int32 main() { int32 n = 0; while (n < 9) { int32 x = n + 1; "
               "if (x == 3) { n = x; continue; } else if (x == 7) { break; } "
               "else { n = x; } } return n; }", 6),
    "recursive": ("int32 fib(int32 n) { if (n < 2) { return n; } return fib(n-1)+fib(n-2); } "
                  "int32 main() { return fib(9); }", 34),
    "reference": ("void add(ref int32 n, int32 amount) { n = n + amount; } "
                  "int32 main() { int32 n = 3; add(ref n, 14); return n; }", 17),
    "arguments": ("int32 sum(int32 a,int32 b,int32 c,int32 d,int32 e,int32 f,int32 g,int32 h,int32 i) "
                  "{ return a+b+c+d+e+f+g+h+i; } int32 main() { return sum(1,2,3,4,5,6,7,8,9); }", 45),
    "arrays": ("int32 main() { byte[] b = new byte[3]; int32[] a = new int32[3]; "
               "b[0]=2; b[1]=5; b[2]=7; a[0]=100; a[1]=-30; a[2]=b[1]; return a[0]+a[1]+a[2]+b[2]; }", 82),
    "stack": ("int32 main() { unsafe(using krt.mem;) { byte* b = stackalloc byte[4]; "
              "b[0]=4; b[1]=8; b[2]=16; return b[0]+b[1]+b[2]; } }", 28),
    "ternary_argument": ("int32 sum(int32 x,int32 y) { return x+y; } int32 main() "
                         "{ int32 flag=0; return sum(flag ? 3 : 11, 5); }", 16),
    "object_fields": ((ROOT / "Test/SelfHost/test_object_fields.krt").read_text(), 0),
    "syscall": ('int32 main() { int64 fd=syscall(2,(int64)"program.krt",0,0,0,0,0); '
                'if(fd<0) { return 1; } syscall(3,fd,0,0,0,0,0); return 23; }', 23),
    'negative_ref': ('void f(ref int32 n) { n = 7; } int32 main() { int32 n=-1; f(ref n); if(n != 7) { return 1; } return 0; }', 0),
    'negative_field_ref': ('class Box { public int32 n; } void f(ref int32 n) { n=7; } int32 main() { Box b=new Box(); b.n=-1; f(ref b.n); if(b.n!=7) { return 1; } return 0; }', 0),
    'nested_loop': ('int32 main() { int32 outer=0; int32 total=0; while(outer<4) { outer=outer+1; int32 inner=0; while(inner<10) { inner=inner+1; if(inner==1) { continue; } if(inner==3) { continue; } if(inner==4) { break; } if(inner==9) { break; } total=total+inner; } if(outer==2) { continue; } total=total+10; } return total; }', 38),
    'typed_pointer': ('int32 main() { unsafe(using krt.mem;) { int32* p=stackalloc int32[3]; p[0]=11; p[1]=29; p[2]=37; int32* q=p+1; return q[0]; } }', 29),
    'pointer_deref': ('int32 main() { unsafe(using krt.mem;) { int32* p=stackalloc int32[2]; p[0]=-31; p[1]=88; return *p+100; } }', 69),
    'compound': ('int32 main() { int32 n=2; n+=3; n*=7; n-=5; n/=3; n%=6; return n; }', 4),
    'postfix': ('int32 main() { int32 n=6; int32 a=n++; int32 b=n--; return a+b+n; }', 19),
    'indexed_postfix': ('int32 main() { int32[] n=new int32[2]; n[0]=6; int32 a=n[0]++; int32 b=n[0]--; return a+b+n[0]; }', 19),
    'forloop': ('int32 main() { int32 n=0; for(int32 i=0;i<7;i++) { if(i==2) { continue; } if(i==6) { break; } n+=i; } return n; }', 13),
    'dowhile': ('int32 main() { int32 n=0; int32 s=0; do { n++; if(n==3) { continue; } if(n==6) { break; } s+=n; } while(n<9); return s; }', 12),
}


PROBES.update({
    "methods": ('class Left { int32 value; public void Set(int32 n) { value=n; } '
                'public int32 Get() { return value; } } '
                'class Right { public int32 Get() { return 5; } } '
                'int32 main() { Left a=new Left(); Right b=new Right(); a.Set(12); '
                'int32 result=a.Get()+b.Get(); delete a; delete b; return result; }', 17),
    "overloads": ('static class MathTest { public static int32 Add(int32 a) { return a+1; } '
                  'public static int32 Add(int32 a,int32 b) { return a+b; } } '
                  'class Box { public int32 Get() { return 3; } public int32 Get(int32 x) { return x; } } '
                  'int32 main() { Box b=new Box(); int32 result=MathTest.Add(5)+MathTest.Add(2,3)+b.Get()+b.Get(3); '
                  'delete b; return result; }', 17),
    "hex_char": ("int32 main() { char letter='A'; char newline='\\n'; "
                 "if(letter!=65 || newline!=10) { return 1; } return 0x2a; }", 42),
    "global_class_constants": ('const int32 Base=17; static class Limits { public const int32 Extra=11; } '
                               'int32 main() { return Base+Limits.Extra; }', 28),
    "floating_values": ((ROOT / "Test/SelfHost/fixtures/numeric/arithmetic_calls_arrays_fields.krt").read_text(), 0),
    "floating_ieee_rounding": ((ROOT / "Test/SelfHost/fixtures/numeric/literal_rounding.krt").read_text(), 0),
    "integer_precision": ((ROOT / "Test/SelfHost/fixtures/numeric/nonstandard_widths.krt").read_text(), 0),
    "wide_integer_values": ((ROOT / "Test/SelfHost/fixtures/numeric/wide_arithmetic.krt").read_text(), 0),
    "integer_widths": ('int32 main() { int8 a=-7; int16 b=-30000; uint32 wide=(uint32)-1; '
                       'uint64 high=(uint64)-1; int8[] bytes=new int8[1]; bytes[0]=a; '
                       'if(a!=-7 || b!=-30000 || bytes[0]!=a || wide!=4294967295) { return 1; } '
                       'if(high<=1 || high/3!=6148914691236517205 || high%3!=0 || high>>63!=1) { return 2; } '
                       'int32 maximum=2147483647; if(maximum+1>=0) { return 3; } delete bytes; return 0; }', 0),
    "string_values": ('int32 main() { string a="ab"; string b="cd"; string same="ab"; '
                      'string combined=a+b; string nothing=null; string copied=nothing+a; '
                      'if(a!=same || a==b || combined!="abcd" || combined.Length!=4 || copied!=a) { return 1; } '
                      'if(nothing!=null || nothing.Length!=0) { return 2; } return 0; }', 0),
    "array_length_delete": ('using System;using System.GC;int32 main(){GC.Enable(false);'
                            'int64 objects=GC.LiveObjects();int64 bytes=GC.LiveBytes();'
                            'byte[] data=new byte[4096];int64[] empty=new int64[0];'
                            'if(data==null||empty==null||data.Length!=4096||empty.Length!=0){return 1;}'
                            'if(GC.LiveObjects()!=objects+2||GC.LiveBytes()<=bytes){return 2;}'
                            'delete data;delete empty;delete null;'
                            'return GC.LiveObjects()==objects&&GC.LiveBytes()==bytes?0:3;}',0),
    "console_library": ('using System.Console;int32 main() { Console.WriteLine("hello"); '
                        'Console.WriteLine((int32)17); Console.WriteLine((uint64)-1); Console.WriteLine(true); return 0; }', 0),
})
PROBE_STDOUT = {"console_library": "hello\n17\n18446744073709551615\nTrue\n"}

# Exercise newly implemented syntax in every self-compiled generation.
PROBES.update({
    "generic_class_function": ('class Box<T>{public T value;public Box(T x){value=x;}public T Get(){return value;}} '
                               'T identity<T>(T value){return value;} int32 main(){Box<int32> b=new Box<int32>(42);'
                               'int32 result=identity(b.Get());delete b;return result;}',42),
    "generic_ref_array": ('void swap<T>(ref T a,ref T b){T c=a;a=b;b=c;} T first<T>(T[] values){return values[0];}'
                          'int32 main(){int32 a=17;int32 b=42;swap(ref a,ref b);string[] names=["ok"];'
                          'if(first<string>(names)!="ok"){return 1;}delete names;return a;}',42),
    "generic_static_state": ('static int32 sequence=0;int32 next(){sequence++;return sequence;}'
                              'class State<T>{public static T value=default(T);public static int32 id=next();}'
                              'int32 main(){State<int32>.value=17;State<string>.value="ok";'
                              'if(State<int32>.value!=17 || State<string>.value!="ok"){return 1;}'
                              'return sequence==2 && State<int32>.id==1 && State<string>.id==2 ? 0 : 2;}',0),
    "generic_constraints": ('class Box{public int32 n=17;} T create<T>() where T:new(){return new T();}'
                            'T add<T>(T a,T b) where T:struct{return a+b;}'
                            'int32 main(){Box b=create<Box>();int32 result=b.n+add<int32>(7,18);'
                            'delete b;return result;}',42),
    "constructors": ('class Box { public int32 x=7; public Box(int32 n){x+=n;} public int32 Get(){return x;} } '
                     'int32 main(){Box b=new Box(35);int32 n=b.Get();delete b;return n;}',42),
    "array_literals_foreach": ('byte[] values(){return [1,3,5,7];} int32 main(){byte[] a=values();int32 n=0;'
                              'foreach(var x in a){if(x==3){continue;}n+=x;}delete a;return n;}',13),
    "exception_unwind": ('class Failure {public int32 n;public Failure(int32 value){n=value;}} '
                         'void fail(){throw new Failure(42);} int32 main(){int32 n=0;'
                         'try{try{fail();}finally{n++;}}catch(Failure e){n+=e.n;delete e;}return n;}',43),
    "exception_finally_return": ('int32 value(ref int32 n){try{return 17;}finally{try{throw 9;}catch(int32 x){n=x;}}} '
                                 'int32 main(){int32 n=0;int32 result=value(ref n);return result+n;}',26),
    "inheritance_constructor": ('class Base{public int32 n=7;public function Base(int32 x){n+=x;}public int32 Get(){return n;}} '
                                'class Child:Base{public int32 extra=n+1;public function Child(int32 x):base(x){}} '
                                'int32 main(){Child child=new Child(13);Base root=child;int32 n=root.Get()+child.extra;delete root;return n;}',41),
    "inheritance_exception": ('class Base{public int32 n=42;}class Child:Base{}void raise(Base e){throw e;} '
                              'int32 main(){int32 n=0;try{try{Base e=new Child();raise(e);}catch(Base e){n++;throw;}}'
                              'catch(Child e){n+=e.n;delete e;}return n;}',43),
    "virtual_dispatch": ('abstract class Base{public abstract int32 Read();public virtual int32 Extra(){return 2;}'
                         'public int32 Total(){return Read()+Extra();}public virtual int32 Apply(Child value){return 1;}'
                         'public virtual int32 Apply(int32 value){return value;}}'
                         'class Child:Base{public override int32 Read(){return 37;}'
                         'public override int32 Extra(){return base.Extra()+3;}public override int32 Apply(Child value){return 3;}}'
                         'int32 main(){Child child=new Child();Base value=child;'
                         'if(value.Apply(child)!=3 || value.Apply(17)!=17){return 1;}'
                         'int32 n=value.Total();delete value;return n;}',42),
    "interface_dispatch": ('interface IValue{int32 Read();}interface IExtra:IValue{int32 Extra();}'
                           'class Item:IExtra{public int32 Read(){return 40;}public int32 Extra(){return 2;}}'
                           'class Child:Item{public int32 Read(){return 99;}}'
                           'int32 read<T>(T item) where T:IValue{return item.Read();}'
                           'int32 main(){IExtra item=new Child();IValue value=item;int32 n=read(value)+item.Extra();delete item;return n;}',42),
    "interface_exception": ('interface IValue{int32 Read();}class Failure:IValue{public int32 Read(){return 42;}}'
                            'int32 main(){int32 n=0;try{IValue value=new Failure();throw value;}'
                            'catch(IValue error){n=error.Read();delete error;}finally{n++;}return n;}',43),
})


PROBES.update({
    "nullable_response": ('struct Reply{int32 status;byte tag[2];}class Route{public Reply reply;}'
                          'int32 main(){Route missing=null;Route live=new Route();live.reply.status=42;live.reply.tag[1]=7;'
                          'Route selected=missing??live;Reply empty=missing?.reply;Reply copy=selected?.reply;'
                          'selected.reply.status=99;if(empty.status!=0||empty.tag[1]!=0||copy.status!=42||copy.tag[1]!=7){return 1;}'
                          'delete live;return 0;}',0),
    "foreach_inferred_char": ('void bump(ref char value){value=\'x\';}'
                              'int32 main(){int32 sum=0;foreach(auto value in "ab"){char before=value;bump(ref value);sum+=before;}'
                              'foreach(let value in [7,11]){sum+=value;}return sum==213?0:1;}',0),
})

PROBES.update({
    "closure_shared_escape": ('fn(int32)->int32 Counter(int32 initial){return function(int32 amount)=>{initial+=amount;return initial;};}'
                             'int32 main(){var first=Counter(5);var second=Counter(100);int32 a=first(7);int32 b=first(3);'
                             'int32 c=second(9);delete first;delete second;return a==12&&b==15&&c==109?42:1;}',42),
    "closure_transitive": ('fn()->fn(int32)->int32 Factory(int32 offset){return function()=>function(int32 value)=>value+offset;}'
                           'int32 main(){var outer=Factory(19);var inner=outer();delete outer;int32 value=inner(23);delete inner;return value;}',42),
    "closure_recursive": ('int32 main(){var factorial=function(int32 value)->int32{if(value<2){return 1;}return value*factorial(value-1);};'
                          'int32 result=factorial(5);delete factorial;return result==120?42:1;}',42),
    "closure_struct_copy": ('struct Packet{int32 value;int32 tag[2];}fn()->int32 Read(Packet value){return function()=>value.value+value.tag[1];}'
                            'int32 main(){Packet value=default(Packet);value.value=19;value.tag[1]=23;var read=Read(value);'
                            'value.value=99;value.tag[1]=100;int32 result=read();delete read;return result;}',42),
    "closure_temporary_throw": ('int32 main(){int32 captured=35;try{(function()=>{throw captured+7;})();}'
                                'catch(int32 error){return error;}return 1;}',42),
})

ERROR_CASES = {
    "closure_ref_capture": "fn()->int32 Read(ref int32 value){return function()=>value;}int32 main(){return 0;}",
    "closure_stack_capture": "int32 main(){unsafe(using krt.mem;){int32* value=stackalloc int32[1];var read=function()=>value[0];}return 0;}",
    "closure_pattern_borrow": "int32 main(){unsafe(using krt.mem;){int32 value=7;int32* pointer=&value;if(pointer is int32* live){var read=function()=>*live;}}return 0;}",
    "closure_missing_context": "int32 main(){var read=function(value)=>value;return 0;}",
    "conditional_assignment": "class A{public int32 n;}int32 main(){A a=null;a?.n=7;return 0;}",
    "void_value": "void log(){}int32 main(){int32 n=log();return n;}",
    "readonly_foreach": "int32 main(){foreach(let n in [1,2]){n++;}return 0;}",
    "syntax": "int32 main() { return (1 + ); }",
    "undefined": "int32 main() { return missing; }",
    "type": 'int32 main() { int32 value = "text"; return value; }',
    "arity": "int32 f(int32 x) { return x; } int32 main() { return f(); }",
    "reference": "void f(ref int32 x) { x=1; } int32 main() { f(ref 7); return 0; }",
    "duplicate": "int32 main() { int32 x=1; int32 x=2; return x; }",
    "return": "int32 main() { int32 x=1; }",
    "break": "int32 main() { break; return 0; }",
    "invalid_hex": "int32 main() { return 0x; }",
    "invalid_hex_digit": "int32 main() { return 0xGG; }",
    "literal_overflow": "int32 main() { uint64 x=18446744073709551616; return 0; }",
    "array_length_mutation": "int32 main() { int32[] x=new int32[2]; x.Length=7; return 0; }",
    "string_length_mutation": 'int32 main() { string x="abc"; x.Length=7; return 0; }',
    "string_arithmetic": 'int32 main() { string x="abc"; string y=x-1; return 0; }',
    "float_bitwise": "int32 main() { float64 x=3; return (int32)(x & 1); }",
    "float_reference_width": "void f(ref float32 x) { x=1; } int32 main() { float64 x=0; f(ref x); return 0; }",
    "float_array_index": "int32 main() { int32[] x=new int32[2]; return x[1.0]; }",
    "wide_literal_overflow": "int32 main() { uint128 x=340282366920938463463374607431768211456; return 0; }",
    "constructor_arity": "class Box {public Box(int32 x){}} int32 main(){Box b=new Box();return 0;}",
    "foreach_scope": "int32 main(){foreach(var x in [1,2]){}return x;}",
    "array_literal_mixed": 'int32 main(){int32[] x=[1,"wrong"];return 0;}',
    "rethrow_without_catch": "int32 main(){throw;}",
    "generic_instance_mismatch": "class Box<T>{T value;}int32 main(){Box<int32> b=new Box<string>();return 0;}",
    "generic_inference_mismatch": 'T pick<T>(T a,T b){return a;}int32 main(){return pick(1,"wrong");}',
    "generic_class_constraint": 'class H<T> where T:class{}int32 main(){H<int32> h=new H<int32>();return 0;}',
    "generic_constructor_constraint": 'class A{public A(int32 n){}}T create<T>() where T:new(){return new T();}int32 main(){create<A>();return 0;}',
    "inheritance_cycle": 'class A:B{}class B:A{}int32 main(){return 0;}',
    "implicit_downcast": 'class A{}class B:A{}int32 main(){A a=new A();B b=a;return 0;}',
    "abstract_instance": 'abstract class A{public abstract int32 Read();}int32 main(){A a=new A();return 0;}',
    "missing_abstract_override": 'abstract class A{public abstract int32 Read();}class B:A{}int32 main(){return 0;}',
    "missing_interface_method": 'interface I{int32 Read();}class A:I{}int32 main(){return 0;}',
    "interface_cycle": 'interface I:J{}interface J:I{}int32 main(){return 0;}',
    "implicit_interface_conversion": 'interface I{}class A{}int32 main(){A a=new A();I i=a;return 0;}',

}

class Bootstrap:
    low_memory = False

    def __init__(self, work):
        self.work = Path(work).resolve()
        self.work.mkdir(parents=True, exist_ok=True)
        self.commands = []
        self.report = {"complete": False, "commands": self.commands, "hashes": {}, "probes": {}}
        self.sources = compiler_sources()
        self.source = seed_source_bundle(self.sources)
        self.report["source_sha256"] = hashlib.sha256(self.source.encode()).hexdigest()
        self.report["source_files"] = [path.relative_to(ROOT).as_posix() for path in self.sources]
        self.report["source_file_sha256"] = {path.relative_to(ROOT).as_posix(): file_sha256(path)
                                            for path in (*self.sources, *seed_support())}
        self.report["seed_compiler"] = str(KRTC)
        if KRTC.is_file():
            self.report["seed_sha256"] = file_sha256(KRTC)
        self.report["linker"] = str(ARKLINK)
        if ARKLINK.is_file():
            self.report["linker_sha256"] = file_sha256(ARKLINK)
        (self.work / "Compiler.krt").write_text(self.source)
        (self.work / "empty-path").mkdir(exist_ok=True)

    @classmethod
    def load_resume(cls, work):
        """Read a saved generation chain without seeding or replacing its report."""
        build = cls.__new__(cls)
        build.work = Path(work).resolve()
        try:
            build.report = json.loads((build.work / "report.json").read_text())
            build.commands = build.report["commands"]
            build.sources = compiler_sources()
            build.source = seed_source_bundle(build.sources)
            build.validate_saved_stages()
        except (OSError, KeyError, TypeError, ValueError) as error:
            raise RuntimeError(f"Invalid saved bootstrap report: {error}") from error
        return build

    def source_hashes(self):
        return {path.relative_to(ROOT).as_posix(): file_sha256(path)
                for path in (*compiler_sources(), *seed_support())}

    def record_artifacts(self, *paths):
        hashes = self.report.setdefault("artifact_sha256", {})
        for path in paths:
            hashes[str(Path(path).relative_to(self.work))] = file_sha256(path)

    def artifact_paths(self):
        paths = [self.work / "Compiler.krt", self.work / "Compiler.kro", self.work / "stage1"]
        for name in ("stage2", "stage3", "stage4-check"):
            paths.extend(self.work / name / filename for filename in ("stage1-probe.kro", "program"))
        for label in ("stage1", "stage2", "stage3"):
            for name in PROBES:
                paths.extend(self.work / f"{label}-{name}" / filename
                             for filename in ("program.krt", "stage1-probe.kro", "program"))
        for label in ("stage2", "stage3"):
            paths.extend(self.work / f"{label}-error-{name}" / "program.krt" for name in ERROR_CASES)
        return paths

    def evidence_snapshot(self):
        inputs = {}
        for directory in (ROOT / "Test/SelfHost", ROOT / "libs", ROOT / "examples"):
            for path in sorted(directory.rglob("*")):
                if path.is_file() and path.suffix in (".py", ".krt", ".kproj", ".json", ".hex", ".txt", ".c", ".h"):
                    inputs[path.relative_to(ROOT).as_posix()] = file_sha256(path)
        for path in (ROOT / "SelfHost/RunNativeCompiler", ROOT / "SelfHost/Runtime/Embed.py"):
            inputs[path.relative_to(ROOT).as_posix()] = file_sha256(path)
        return {
            "source_file_sha256": self.source_hashes(),
            "seed_sha256": file_sha256(KRTC), "linker_sha256": file_sha256(ARKLINK),
            "artifact_sha256": {str(path.relative_to(self.work)): file_sha256(path)
                                for path in self.artifact_paths()},
            "acceptance_input_sha256": inputs,
        }

    def validate_saved_stages(self):
        """Require the original source/tool identity and every prior successful gate."""
        report = self.report
        files = [path.relative_to(ROOT).as_posix() for path in self.sources]
        if report.get("source_files") != files or report.get("source_file_sha256") != self.source_hashes():
            raise RuntimeError("Compiler source files differ from the saved bootstrap")
        source_hash = hashlib.sha256(self.source.encode()).hexdigest()
        if report.get("source_sha256") != source_hash or file_sha256(self.work / "Compiler.krt") != source_hash:
            raise RuntimeError("Seed source bundle differs from the saved bootstrap")
        if report.get("seed_compiler") != str(KRTC) or report.get("seed_sha256") != file_sha256(KRTC):
            raise RuntimeError("Seed compiler differs from the saved bootstrap")
        if report.get("linker", str(ARKLINK)) != str(ARKLINK) or report.get("linker_sha256") != file_sha256(ARKLINK):
            raise RuntimeError("Linker differs from the saved bootstrap")
        empty_path = self.work / "empty-path"
        if not empty_path.is_dir() or any(empty_path.iterdir()):
            raise RuntimeError("Saved isolated PATH is missing or contains files")
        if "source_file_sha256_after" in report and report["source_file_sha256_after"] != report["source_file_sha256"]:
            raise RuntimeError("Saved bootstrap reports changed compiler sources")

        def require_command(argv, cwd, isolated, status=0, stdout=None, stderr=None, count=1):
            matches = [record for record in self.commands
                       if record.get("argv") == list(map(str, argv)) and record.get("cwd") == str(cwd)
                       and record.get("isolated_path") is isolated and record.get("returncode") == status
                       and (stdout is None or record.get("stdout") == stdout)
                       and (stderr is None or record.get("stderr") == stderr)]
            if len(matches) < count:
                raise RuntimeError(f"Missing successful saved command evidence: {argv}")

        def require_object(name):
            output = self.work / name / "stage1-probe.kro"
            if report.get("hashes", {}).get(name) != file_sha256(output):
                raise RuntimeError(f"Saved KRO hash differs: {name}")
            return output

        self._resume_link_checks = []
        self._resume_seed_replay = False

        def require_binary(output, binary, cwd):
            if not binary.is_file() or not os.access(binary, os.X_OK):
                raise RuntimeError(f"Saved executable is missing: {binary}")
            recorded = report.get("artifact_sha256", {}).get(str(binary.relative_to(self.work)))
            if recorded is not None:
                if recorded != file_sha256(binary):
                    raise RuntimeError(f"Saved executable hash differs: {binary}")
            else:
                # Reports predating executable hashes must prove the executable
                # bytes. Stage 0 configures its embedded linker differently
                # from the ArkLink CLI, so its seed requires isolated replay.
                if binary == self.work / "stage1":
                    self._resume_seed_replay = True
                else:
                    self._resume_link_checks.append((output, binary, cwd))

        stage1 = self.work / "stage1"
        require_command([KRTC, "-O2", self.work / "Compiler.krt", "output", stage1, "--keep-temp"], self.work, False)
        require_binary(self.work / "Compiler.kro", stage1, self.work)
        generation_hashes = []
        compiler = stage1
        for name in ("stage2", "stage3", "stage4-check"):
            cwd = self.work / name
            output = require_object(name)
            binary = cwd / "program"
            require_command([compiler, *self.sources, "-c", "-o", output], cwd, True)
            require_command([ARKLINK, output, "--target", "elf", "-o", binary], cwd, True)
            require_binary(output, binary, cwd)
            generation_hashes.append(report["hashes"][name])
            compiler = binary
        if len(set(generation_hashes)) != 1:
            raise RuntimeError("Saved compiler generations are not a KRO fixed point")

        expectations = {name: {"exit": status, "stdout": PROBE_STDOUT.get(name, ""),
                               "source_sha256": hashlib.sha256(source.encode()).hexdigest()}
                        for name, (source, status) in PROBES.items()}
        if report.get("probe_expectations") != expectations:
            raise RuntimeError("Saved language probe definitions differ")
        for label in ("stage1", "stage2", "stage3"):
            compiler = stage1 if label == "stage1" else self.work / label / "program"
            for name, (source, status) in PROBES.items():
                key = f"{label}-{name}"
                cwd = self.work / key
                if file_sha256(cwd / "program.krt") != expectations[name]["source_sha256"]:
                    raise RuntimeError(f"Saved probe source differs: {key}")
                output = require_object(key)
                binary = cwd / "program"
                if report.get("probes", {}).get(key) != status:
                    raise RuntimeError(f"Saved probe did not pass: {key}")
                require_command([compiler], cwd, True)
                require_command([ARKLINK, output, "--target", "elf", "-o", binary], cwd, True)
                require_command([binary], cwd, True, status, PROBE_STDOUT.get(name, ""))
                require_binary(output, binary, cwd)
                if label == "stage3" and report["hashes"][key] != report["hashes"][f"stage2-{name}"]:
                    raise RuntimeError(f"Saved probe generations differ: {name}")
        diagnostics = report.get("diagnostics", {})
        if diagnostics.get("stage2") != diagnostics.get("stage3") or set(diagnostics.get("stage2", {})) != set(ERROR_CASES):
            raise RuntimeError("Saved diagnostic generations are incomplete or differ")
        for label in ("stage2", "stage3"):
            for name, source in ERROR_CASES.items():
                cwd = self.work / f"{label}-error-{name}"
                if file_sha256(cwd / "program.krt") != hashlib.sha256(source.encode()).hexdigest():
                    raise RuntimeError(f"Saved diagnostic source differs: {label}/{name}")
                diagnostic = diagnostics[label][name]
                if not diagnostic.startswith("E_") or (cwd / "stage1-probe.kro").exists():
                    raise RuntimeError(f"Saved error produced an artifact or invalid diagnostic: {label}/{name}")
                require_command([self.work / label / "program"], cwd, True, 1, stderr=diagnostic, count=2)
        for path in self.artifact_paths():
            digest = file_sha256(path)
            recorded = report.get("artifact_sha256", {}).get(str(path.relative_to(self.work)))
            if recorded is not None and recorded != digest:
                raise RuntimeError(f"Saved artifact hash differs: {path}")

    def resume_native_driver(self):
        """Finish native acceptance after validating, never regenerating, the chain."""
        self.validate_saved_stages()
        before = self.evidence_snapshot()
        if self._resume_seed_replay:
            with tempfile.TemporaryDirectory(prefix="resume-seed-", dir=self.work) as directory:
                cwd = Path(directory)
                binary = cwd / "stage1"
                self.run([KRTC, "-O2", self.work / "Compiler.krt", "output", binary, "--keep-temp"], cwd, timeout=300)
                if (file_sha256(binary) != file_sha256(self.work / "stage1") or
                        file_sha256(cwd / "Compiler.kro") != file_sha256(self.work / "Compiler.kro")):
                    raise RuntimeError("Saved seed executable or KRO differs from isolated Stage 0 replay")
        for output, binary, cwd in self._resume_link_checks:
            with tempfile.TemporaryDirectory(prefix="resume-link-", dir=self.work) as directory:
                linked = Path(directory) / "program"
                self.run([ARKLINK, output, "--target", "elf", "-o", linked], cwd, isolated=True)
                if file_sha256(linked) != file_sha256(binary):
                    raise RuntimeError(f"Saved executable does not match its KRO: {binary}")
        if self.evidence_snapshot() != before:
            raise RuntimeError("Bootstrap evidence changed during resume validation")
        self.record_artifacts(*self.artifact_paths())
        self.report["complete"] = False
        history = {"command_index": len(self.commands), "basis_sha256": summary_sha256(before),
                   "previous_failure": self.report.get("failure"),
                   "validated_executables": len(self._resume_link_checks),
                   "seed_replayed": self._resume_seed_replay}
        self.report.setdefault("resumes", []).append(history)
        self.save()
        self.native_driver(self.work / "stage2/program", "stage2")
        self.native_driver(self.work / "stage3/program", "stage3")
        if self.evidence_snapshot() != before:
            raise RuntimeError("Bootstrap evidence changed during resumed native acceptance")
        history["complete"] = True
        self.finish()

    def finish(self):
        self.report["source_file_sha256_after"] = self.source_hashes()
        if self.report["source_file_sha256"] != self.report["source_file_sha256_after"]:
            raise RuntimeError("Compiler sources changed during bootstrap")
        if not all(self.report.get("native_driver", {}).get(label) for label in ("stage2", "stage3")):
            raise RuntimeError("Both native compiler generations must pass acceptance")
        self.report["artifact_sha256_after"] = self.evidence_snapshot()["artifact_sha256"]
        self.report.pop("failure", None)
        self.report["complete"] = True
        self.save()

    def save(self):
        (self.work / "report.json").write_text(json.dumps(self.report, indent=2) + "\n")

    def run(self, argv, cwd, expected=0, isolated=False, timeout=120, file_backed=False):
        env = os.environ.copy()
        if isolated:
            env["KAIROTE_ROOT"] = str(ROOT)
            env["PATH"] = str(self.work / "empty-path")
        with (tempfile.TemporaryDirectory(dir=cwd, prefix=".heap-") if file_backed else nullcontext()) as heap:
            if heap:
                env["KAIROTE_HEAP_FILE"] = str(Path(heap) / "slabs")
            result = subprocess.run(list(map(str, argv)), cwd=cwd, env=env,
                                    capture_output=True, encoding="utf-8", errors="replace", timeout=timeout)
        record = {"argv": list(map(str, argv)), "cwd": str(cwd), "isolated_path": isolated,
                  "returncode": result.returncode, "stdout": result.stdout, "stderr": result.stderr}
        if file_backed:
            record["file_backed_heap"] = True
        self.commands.append(record)
        self.save()
        if result.returncode != expected:
            raise RuntimeError(f"{argv[0]} returned {result.returncode}, expected {expected}\n"
                               f"{result.stdout}{result.stderr}")
        return result

    def require_seed(self):
        if not KRTC.is_file():
            raise RuntimeError(f"Cannot verify artifact {KRTC}: seed compiler is missing")
        return KRTC

    def require_linker(self):
        if not ARKLINK.is_file():
            raise RuntimeError(f"Cannot verify artifact {ARKLINK}: linker is missing")
        return ARKLINK

    def seed(self):
        self.require_seed()
        binary = self.work / "stage1"
        self.run([KRTC, "-O2", self.work / "Compiler.krt", "output", binary, "--keep-temp"], self.work, timeout=300)
        binary.chmod(0o755)
        self.record_artifacts(self.work / "Compiler.krt", self.work / "Compiler.kro", binary)
        self.save()
        return binary

    def compile(self, compiler, source, name):
        self.require_linker()
        work = self.work / name
        work.mkdir(exist_ok=True)
        (work / "program.krt").write_text(source)
        output = work / "stage1-probe.kro"
        if output.exists():
            output.unlink()  # Never accept an artifact from an earlier invocation.
        self.run([compiler], work, isolated=True)
        if not output.is_file():
            raise RuntimeError(f"Compiler produced no KRO: {work}")
        digest = hashlib.sha256(output.read_bytes()).hexdigest()
        self.report["hashes"][name] = digest
        binary = work / "program"
        self.run([ARKLINK, output, "--target", "elf", "-o", binary], work, isolated=True)
        binary.chmod(0o755)
        self.record_artifacts(work / "program.krt", output, binary)
        self.save()
        return binary, digest

    def compile_sources(self, compiler, sources, name):
        """Exercise native source loading without generating a combined file."""
        self.require_linker()
        work = self.work / name
        work.mkdir(exist_ok=True)
        output = work / "stage1-probe.kro"
        output.unlink(missing_ok=True)
        self.run([compiler, *sources, "-c", "-o", output], work, isolated=True,
                 timeout=600 if self.low_memory else 300, file_backed=self.low_memory)
        if not output.is_file():
            raise RuntimeError(f"Native CLI produced no KRO: {work}")
        digest = hashlib.sha256(output.read_bytes()).hexdigest()
        self.report["hashes"][name] = digest
        binary = work / "program"
        self.run([ARKLINK, output, "--target", "elf", "-o", binary], work, isolated=True)
        binary.chmod(0o755)
        self.record_artifacts(output, binary)
        self.save()
        return binary, digest

    def native_test_dependencies(self, modules):
        """Resolve test modules and their statically imported SelfHost helpers."""
        pending = list(modules) + ["Test.SelfHost.Bootstrap"]
        paths = set()
        while pending:
            name = pending.pop()
            parts = name.split(".")
            path = None
            while parts:
                candidate = ROOT.joinpath(*parts).with_suffix(".py")
                if candidate.is_file():
                    path = candidate
                    break
                package = ROOT.joinpath(*parts, "__init__.py")
                if package.is_file():
                    path = package
                    break
                parts.pop()
            if path is None:
                continue
            relative = path.relative_to(ROOT).as_posix()
            if relative in paths:
                continue
            paths.add(relative)
            tree = ast.parse(path.read_text(encoding="utf-8"), filename=str(path))
            for node in ast.walk(tree):
                if isinstance(node, ast.Import):
                    pending.extend(alias.name for alias in node.names
                                   if alias.name.startswith("Test.SelfHost."))
                elif isinstance(node, ast.ImportFrom) and node.module:
                    if node.module == "Test.SelfHost":
                        pending.extend(node.module + "." + alias.name for alias in node.names
                                       if alias.name != "*")
                    elif node.module.startswith("Test.SelfHost."):
                        pending.append(node.module)
        return paths

    def native_driver(self, compiler, label):
        """Run direct CLI regressions while Python executables are absent from PATH."""
        self.require_linker()
        compiler = Path(compiler).resolve()
        before = self.evidence_snapshot()
        env = os.environ.copy()
        env["SELFHOST_COMPILER"] = str(compiler)
        env["ARKLINK"] = str(ARKLINK)
        env["PATH"] = str(self.work / "empty-path")
        batches = [NATIVE_DRIVER_MODULES[start:start + 8]
                   for start in range(0, len(NATIVE_DRIVER_MODULES), 8)]
        total_tests = 0
        for batch_index, modules in enumerate(batches, 1):
            argv = [sys.executable, "-m", "unittest", *modules]
            batch_before = self.evidence_snapshot()
            dependencies = self.native_test_dependencies(modules)
            previous = next((record for record in reversed(self.commands)
                             if record.get("native_driver") == label and
                             record.get("returncode") == 0 and record.get("argv") == argv and
                             record.get("compiler_sha256") == file_sha256(compiler) and
                             record.get("evidence_before") == record.get("evidence_after")), None)
            if previous:
                old_inputs = previous["evidence_after"].get("acceptance_input_sha256", {})
                new_inputs = batch_before.get("acceptance_input_sha256", {})
                changed_inputs = {path for path in old_inputs.keys() | new_inputs.keys()
                                  if old_inputs.get(path) != new_inputs.get(path)}
                unrelated_test_edits = all(
                    path.startswith("Test/SelfHost/") and path.endswith(".py") and path not in dependencies
                    for path in changed_inputs)
                previous_evidence = previous["evidence_after"]
                same_artifacts = all(previous_evidence.get(key) == batch_before.get(key)
                                     for key in ("source_file_sha256", "seed_sha256", "linker_sha256",
                                                 "artifact_sha256"))
                if unrelated_test_edits and same_artifacts:
                    count = previous.get("test_count") or 0
                    total_tests += count
                    self.report.setdefault("native_driver_reused_batches", []).append({
                        "label": label, "batch_index": batch_index,
                        "modules": list(modules), "test_count": count,
                        "compiler_sha256": file_sha256(compiler),
                        "dependencies": {path: batch_before["acceptance_input_sha256"].get(path)
                                         for path in sorted(dependencies)},
                        "previous_evidence_sha256": previous.get("evidence_after_sha256"),
                        "current_evidence_sha256": summary_sha256(batch_before),
                    })
                    self.save()
                    print(f"REUSE {label}: batch {batch_index}/{len(batches)} "
                          f"({count} tests; compiler and imported test inputs unchanged)", flush=True)
                    continue
            started = time.perf_counter()
            try:
                result = subprocess.run(argv, cwd=ROOT, env=env, capture_output=True,
                                        encoding="utf-8", errors="replace", timeout=900)
            except subprocess.TimeoutExpired as error:
                elapsed = time.perf_counter() - started
                stdout = error.stdout.decode(errors="replace") if isinstance(error.stdout, bytes) else (error.stdout or "")
                stderr = error.stderr.decode(errors="replace") if isinstance(error.stderr, bytes) else (error.stderr or "")
                self.commands.append({"argv": argv, "cwd": str(ROOT), "isolated_path": True,
                                      "returncode": None, "timed_out": True, "stdout": stdout,
                                      "stderr": stderr, "native_driver": label,
                                      "batch_index": batch_index, "batch_count": len(batches),
                                      "env": {name: env[name] for name in ("SELFHOST_COMPILER", "ARKLINK", "PATH")},
                                      "compiler_sha256": file_sha256(compiler),
                                      "runner_sha256": file_sha256(sys.executable),
                                      "elapsed_seconds": elapsed,
                                      "evidence_before": batch_before,
                                      "evidence_before_sha256": summary_sha256(batch_before)})
                self.save()
                raise RuntimeError(f"Native CLI regressions timed out for {label} batch "
                                   f"{batch_index}/{len(batches)} after {elapsed:.1f}s:\n{stdout}{stderr}") from error
            elapsed = time.perf_counter() - started
            batch_after = self.evidence_snapshot()
            summary = unittest_summary(result.stderr)
            passed = (result.returncode == 0 and batch_before == batch_after and summary["ok"])
            self.commands.append({"argv": argv, "cwd": str(ROOT), "isolated_path": True,
                                  "returncode": result.returncode, "stdout": result.stdout,
                                  "stderr": result.stderr, "native_driver": label,
                                  "batch_index": batch_index, "batch_count": len(batches),
                                  "env": {name: env[name] for name in ("SELFHOST_COMPILER", "ARKLINK", "PATH")},
                                  "compiler_sha256": file_sha256(compiler),
                                  "runner_sha256": file_sha256(sys.executable),
                                  "elapsed_seconds": elapsed,
                                  "evidence_before": batch_before, "evidence_after": batch_after,
                                  "evidence_before_sha256": summary_sha256(batch_before),
                                  "evidence_after_sha256": summary_sha256(batch_after),
                                  "test_count": summary["test_count"],
                                  "skipped": summary["skipped"],
                                  "expected_failures": summary["expected_failures"]})
            self.save()
            if not passed:
                raise RuntimeError(f"Native CLI regressions failed for {label} batch "
                                   f"{batch_index}/{len(batches)}:\n{result.stdout}{result.stderr}")
            batch_tests = summary["test_count"] or 0
            total_tests += batch_tests
            print(f"PASS {label}: native CLI batch {batch_index}/{len(batches)} "
                  f"({batch_tests} tests, {elapsed:.1f}s)", flush=True)
        after = self.evidence_snapshot()
        passed = before == after
        self.report.setdefault("native_driver", {})[label] = passed
        self.save()
        if not passed:
            raise RuntimeError(f"Native CLI acceptance evidence changed for {label}")
        print(f"PASS {label}: native CLI acceptance ({total_tests} tests)", flush=True)

    def probes(self, compiler, label):
        hashes = {}
        for name, (source, expected) in PROBES.items():
            binary, digest = self.compile(compiler, source, f"{label}-{name}")
            result = self.run([binary], binary.parent, expected=expected, isolated=True, timeout=15)
            expected_stdout = PROBE_STDOUT.get(name, "")
            if result.stdout != expected_stdout:
                raise RuntimeError(f"{label}/{name} stdout {result.stdout!r}, expected {expected_stdout!r}")
            self.report.setdefault("probe_expectations", {})[name] = {
                "exit": expected, "stdout": expected_stdout,
                "source_sha256": hashlib.sha256(source.encode()).hexdigest(),
            }
            hashes[name] = digest
            self.report["probes"][f"{label}-{name}"] = expected
            self.save()
            print(f"PASS {label}: {name}", flush=True)
        return hashes

    def errors(self, compiler, label):
        cases = ERROR_CASES
        diagnostics = {}
        for name, source in cases.items():
            work = self.work / f"{label}-error-{name}"
            work.mkdir(exist_ok=True)
            (work / "program.krt").write_text(source)
            output = work / "stage1-probe.kro"
            if output.exists():
                output.unlink()
            first = self.run([compiler], work, expected=1, isolated=True, timeout=15)
            second = self.run([compiler], work, expected=1, isolated=True, timeout=15)
            if not first.stderr.startswith("E_") or first.stderr != second.stderr or output.exists():
                raise RuntimeError(f"Unstable diagnostic or artifact for {name}: {first.stderr!r}")
            diagnostics[name] = first.stderr
        self.report.setdefault("diagnostics", {})[label] = diagnostics
        self.save()
        return diagnostics

    def verify(self, probes_only=False):
        stage1 = self.seed()
        self.probes(stage1, "stage1")
        if probes_only:
            return
        stage2, hash2 = self.compile_sources(stage1, self.sources, "stage2")
        print(f"Stage 2 linked: {hash2}", flush=True)
        stage3, hash3 = self.compile_sources(stage2, self.sources, "stage3")
        print(f"Stage 3 linked: {hash3}", flush=True)
        _, hash4 = self.compile_sources(stage3, self.sources, "stage4-check")
        if len({hash2, hash3, hash4}) != 1:
            raise RuntimeError("Compiler KRO differs across generations")
        probes2 = self.probes(stage2, "stage2")
        probes3 = self.probes(stage3, "stage3")
        if probes2 != probes3:
            raise RuntimeError("Probe KRO differs between Stage 2 and Stage 3")
        if self.errors(stage2, "stage2") != self.errors(stage3, "stage3"):
            raise RuntimeError("Diagnostics differ between Stage 2 and Stage 3")
        self.native_driver(stage2, "stage2")
        self.native_driver(stage3, "stage3")
        self.finish()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--work", type=Path, default=ROOT / "build/selfhost")
    parser.add_argument("--low-memory", action="store_true",
                        help="back compiler slabs with temporary files under --work during self-compilation")
    parser.add_argument("--probes-only", action="store_true", help="Develop native features without claiming bootstrap completion")
    parser.add_argument("--resume-native-driver", action="store_true",
                        help="Validate saved generations and rerun both complete native acceptance suites")
    args = parser.parse_args()
    if args.probes_only and args.resume_native_driver:
        parser.error("--probes-only cannot be combined with --resume-native-driver")
    build = None
    try:
        build = Bootstrap.load_resume(args.work) if args.resume_native_driver else Bootstrap(args.work)
        build.low_memory = args.low_memory
        if args.resume_native_driver:
            build.resume_native_driver()
        else:
            build.verify(args.probes_only)
    except (RuntimeError, subprocess.TimeoutExpired, OSError) as error:
        if build is not None:
            build.report["complete"] = False
            build.report["failure"] = str(error)
            build.save()
        print(error, file=sys.stderr)
        return 1
    print(f"Evidence: {build.work / 'report.json'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
