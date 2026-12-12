"""Null-producing runtime type conversions, including cross-module values."""
import subprocess

from Test.SelfHost.test_native_optimizer import COMPILER, LINKER, NativeCompilerFixture


class SafeCasts(NativeCompilerFixture):
    def test_reference_casts_match_runtime_types_once(self):
        self.execute("""
interface Readable { int32 Read(); }
class Base { public int32 x = 19; }
class Value : Base, Readable { public int32 Read(){return x + 23;} }
class Other : Base {}
Base make(ref int32 calls){calls++;return new Value();}
int32 main(){
    int32 calls=0;
    Value value=make(ref calls) as Value;
    if(calls!=1 || value==null || value.Read()!=42){return 1;}
    Base original=value;
    Readable reader=original as Readable;
    if(reader==null || reader.Read()!=42){return 2;}
    Other other=original as Other;
    if(other!=null || (reader as Base)!=original){return 3;}
    Base missing=null;
    if((missing as Value)!=null || (null as Value)!=null){return 4;}
    if((missing as Value ?? value).Read()!=42){return 5;}
    delete value;
    return 0;
}
""")

    def test_boxed_string_array_generic_and_failure(self):
        self.execute("""
class Box<T>{public T value;}
int32 main(){
    object word="kairote";
    if((word as string)!="kairote" || (word as int32[])!=null){return 1;}
    int32[] values=[19,23];
    object items=values;
    int32[] copy=items as int32[];
    if(copy==null || copy[0]+copy[1]!=42 || (items as string)!=null){return 2;}
    Box<int32> box=new Box<int32>();box.value=42;
    object opaque=box;
    if((opaque as Box<string>)!=null || (opaque as Box<int32>).value!=42){return 3;}
    delete box;delete items;delete values;delete word;return 0;
}
""")

    def test_illegal_casts_do_not_publish_output(self):
        for name, body in {
            "non_reference": "object n=1;var x=n as int32;",
            "missing": "var x=null as Missing;",
            "pattern": "object x=null;var y=x as object a;",
            "void": "object x=null;var y=x as void;",
            "pointer": "unsafe(using krt.mem;){object x=null;var y=x as int32*;}",
            "type_required": "object x=null;var y=x as ;",
        }.items():
            with self.subTest(case=name):
                source = self.work / (name + ".krt")
                source.write_text("int32 main(){" + body + "return 0;}")
                output = source.with_suffix(".kro")
                output.write_bytes(b"previous")
                result = subprocess.run([COMPILER, "--linker", LINKER, "-c", source, "-o", output],
                                        cwd=self.work, env=self.env, capture_output=True, timeout=10)
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertRegex(result.stderr, rb'E_(LOWER|PARSE|NOT_NULLABLE)')
                self.assertEqual(output.read_bytes(), b"previous")
