"""Execute Kairote-to-C calls and C-to-Kairote exports using real host ABI."""
import ctypes
from _ctypes import dlclose
import os
from pathlib import Path
import shutil
import unittest

from Test.SelfHost.test_native_optimizer import NativeCompilerFixture

ROOT = Path(__file__).resolve().parents[2]
COMPILER = Path(os.environ.get("SELFHOST_COMPILER", ROOT / "build/selfhost/stage2/program")).resolve()
LINKER = Path(os.environ.get("ARKLINK", ROOT / "build/ArkLink/ArkLink")).resolve()
if "ARKLINK" not in os.environ and not LINKER.is_file():
    LINKER = ROOT / "ArkLink/build/ArkLink"
CC = shutil.which("cc")


class NativeForeignTests(NativeCompilerFixture):
    def compile(self, source, name, level=2, shared=False, objects=(), object_mode=False):
        path = self.work / (name + ".krt")
        path.write_text(source)
        output = self.work / (name + (".so" if shared else ""))
        command = [str(COMPILER), str(path), f"-O{level}", "-I", str(ROOT / "libs"), "--linker", str(LINKER), "-o", str(output)]
        command.extend(map(str, objects))
        if object_mode:
            command.append("-c")
        if shared:
            command.append("--shared")
        result = self.run_process(command, cwd=ROOT, capture_output=True, text=True, timeout=60)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return output

    def helper(self):
        source = self.work / "helper.c"
        source.write_text("""
#include <stdint.h>
#include <stdarg.h>
struct Mixed { double x; int64_t y; };
struct Floats { double x, y; };
struct Large { int64_t x, y, z; };
struct Small { unsigned char a, b, c; };
struct SinglePair {float x,y;};
struct NestedSingles {struct SinglePair pair;int64_t count;};
struct FixedSingles {float items[3];};
int64_t integers(int64_t a,int64_t b,int64_t c,int64_t d,int64_t e,int64_t f,int64_t g,int64_t h) { return a+b+c+d+e+f+g+h; }
double floats(double a,double b,double c,double d,double e,double f,double g,double h,double i,double j) { return a+b+c+d+e+f+g+h+i+j; }
float single(float a,float b) { return a*b; }
struct Mixed mixed(struct Mixed v,int64_t n,double x) { v.x+=x;v.y+=n;return v; }
struct Floats pair(struct Floats v) { v.x+=1.5;v.y*=2;return v; }
struct Large large(struct Large v,int64_t n) { v.x+=n;v.y+=n;v.z+=n;return v; }
struct Small small(struct Small v) { ++v.a;v.b+=2;v.c+=3;return v; }
struct NestedSingles nested_singles(struct NestedSingles v) {v.pair.x+=1.25f;v.pair.y*=2.0f;v.count+=9;return v;}
struct FixedSingles fixed_singles(struct FixedSingles v) {v.items[0]+=1.25f;v.items[1]*=2.0f;v.items[2]+=3.5f;return v;}
struct Mixed rollback(int64_t a,int64_t b,int64_t c,int64_t d,int64_t e,int64_t f,struct Mixed v,double x) { v.x+=x;v.y+=a+b+c+d+e+f;return v; }
__int128 wide(__int128 value,__int128 extra) { return value+extra; }
void mutate(int64_t* value) { *value+=17; }
int64_t invoke_integer(uint64_t address,int64_t value) { return ((int64_t(*)(int64_t))address)(value); }
double invoke_float(uint64_t address,double value,double extra) { return ((double(*)(double,double))address)(value,extra); }
struct Mixed invoke_mixed(uint64_t address,struct Mixed value) { return ((struct Mixed(*)(struct Mixed))address)(value); }
struct Large invoke_large(uint64_t address,struct Large value) { return ((struct Large(*)(struct Large))address)(value); }
int64_t varints(int32_t count,...) { va_list args;va_start(args,count);int64_t value=0;for(int32_t i=0;i<count;i++)value+=va_arg(args,int);va_end(args);return value; }
double varfloats(int32_t count,...) { va_list args;va_start(args,count);double value=0;for(int32_t i=0;i<count;i++)value+=va_arg(args,double);va_end(args);return value; }
struct Mixed varstruct(int64_t n,...) { va_list args;va_start(args,n);struct Mixed value=va_arg(args,struct Mixed);double extra=va_arg(args,double);va_end(args);value.x+=extra;value.y+=n;return value; }
int64_t varwide(int32_t unused,...) { va_list args;va_start(args,unused);__int128 value=va_arg(args,__int128);va_end(args);return (int64_t)(value>>100); }
""")
        output = self.work / "helper.so"
        result = self.run_process([CC, "-shared", "-fPIC", "-O2", str(source), "-o", str(output)], capture_output=True, text=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stderr)
        return output

    @unittest.skipUnless(CC, "requires a host C compiler")
    def test_variadic_default_promotions_banks_stack_aggregate_and_wide(self):
        library = self.helper()
        source = f'''struct Mixed {{ public float64 x;public int64 y; }}
extern "C" [library="{library}"] int64 varints(int32 count,...);
extern "C" [library="{library}"] float64 varfloats(int32 count,...);
extern "C" [library="{library}"] Mixed varstruct(int64 n,...);
extern "C" [library="{library}"] int64 varwide(int32 unused,...);
int32 main() {{
    if(varints(8,(int8)-3,(uint8)200,(int16)-100,(uint16)500,true,(int32)20,(int32)30,(int32)40)!=688) {{return 1;}}
    if(varfloats(10,(float32)1.25,(float32)2.5,3.0,4.0,5.0,6.0,7.0,8.0,9.0,10.0)!=55.75) {{return 2;}}
    Mixed value=default(Mixed);value.x=2.5;value.y=17;value=varstruct(25,value,(float32)1.25);
    if(value.x!=3.75||value.y!=42) {{return 3;}}
    if(varwide(0,((int128)37<<100)+19)!=37) {{return 4;}}
    return 0;
}}
'''
        for level in range(4):
            with self.subTest(optimization=level):
                output = self.compile(source,f"variadic-{level}",level)
                result = self.run_process([str(output)],capture_output=True,timeout=10)
                self.assertEqual(result.returncode,0,result.stderr)

    @unittest.skipUnless(CC, "requires a host C compiler")
    def test_foreign_function_addresses_use_internal_callable_adapters(self):
        library = self.helper()
        source = f'''struct Mixed {{ public float64 x;public int64 y; }}
struct Large {{ public int64 x;public int64 y;public int64 z; }}
extern "C" [library="{library}"] float32 single(float32 a,float32 b);
extern "C" [library="{library}"] Mixed mixed(Mixed v,int64 n,float64 x);
extern "C" [library="{library}"] Large large(Large v,int64 n);
int32 main() {{
    fn(float32,float32)->float32 scalar=&single;if(scalar((float32)2.5,(float32)4)!=(float32)10) {{return 1;}}
    fn(Mixed,int64,float64)->Mixed aggregate=&mixed;
    Mixed m=default(Mixed);m.x=2.5;m.y=17;m=aggregate(m,25,1.25);if(m.x!=3.75||m.y!=42) {{return 2;}}
    fn(Large,int64)->Large hidden=&large;Large l=default(Large);l.x=2;l.y=4;l.z=6;l=hidden(l,9);
    if(l.x!=11||l.y!=13||l.z!=15) {{return 3;}}return 0;
}}
'''
        for level in range(4):
            with self.subTest(optimization=level):
                output = self.compile(source,f"foreign-address-{level}",level)
                result = self.run_process([str(output)],capture_output=True,timeout=10)
                self.assertEqual(result.returncode,0,result.stderr)

    def test_c_exports_import_from_binary_module_metadata(self):
        source = '''struct Mixed {public float64 x;public int64 y;}
extern "C" Mixed adjust(Mixed value,int64 extra){value.x+=1.25;value.y+=extra;return value;}
'''
        for level in range(4):
            with self.subTest(optimization=level):
                provider=self.compile(source,f"provider-{level}",level,object_mode=True)
                provider_path=provider.with_suffix(".kro")
                provider.rename(provider_path)
                output=self.compile('''int32 main(){Mixed value=default(Mixed);value.x=2.5;value.y=17;
value=adjust(value,25);if(value.x!=3.75||value.y!=42){return 1;}return 0;}
''',f"consumer-{level}",level,objects=(provider_path,))
                result=self.run_process([str(output)],capture_output=True,timeout=10)
                self.assertEqual(result.returncode,0,result.stderr)

    @unittest.skipUnless(CC, "requires a host C compiler")
    def test_c_native_object_inputs_and_platform_diagnostics(self):
        source=self.work/"static.c"
        source.write_text('''#include <stdint.h>
struct Mixed{double x;int64_t y;};
struct Mixed static_adjust(struct Mixed value,int64_t extra){value.x+=1.25;value.y+=extra;return value;}
''')
        native=self.work/"static.o"
        result=self.run_process([CC,"-c","-O2","-fPIC","-fno-asynchronous-unwind-tables",str(source),"-o",str(native)],capture_output=True,text=True,timeout=30)
        self.assertEqual(result.returncode,0,result.stderr)
        program='''struct Mixed{public float64 x;public int64 y;}
extern "C" Mixed static_adjust(Mixed value,int64 extra);
int32 main(){Mixed value=default(Mixed);value.x=2.5;value.y=17;value=static_adjust(value,25);
if(value.x!=3.75||value.y!=42){return 1;}return 0;}
'''
        for level in range(4):
            with self.subTest(optimization=level):
                output=self.compile(program,f"static-{level}",level,objects=(native,))
                result=self.run_process([str(output)],capture_output=True,timeout=10)
                self.assertEqual(result.returncode,0,result.stderr)
        output=self.work/"preserved.exe";output.write_bytes(b"previous output")
        result=self.run_process([str(COMPILER),str(self.work/"static-0.krt"),str(native),"--platform","windows-x64","--linker",str(LINKER),"-o",str(output)],capture_output=True,text=True,timeout=30)
        self.assertNotEqual(result.returncode,0,result.stdout+result.stderr)
        self.assertIn("E_OBJECT_PLATFORM",result.stdout+result.stderr)
        self.assertEqual(output.read_bytes(),b"previous output")

    def test_export_exceptions_own_aggregate_and_wide_packets_after_return(self):
        source='''using System.Runtime.InteropServices;
struct Packet{public float64 x;public int64 y;}
extern "C" int64 ThrowScalar(int32 code){throw code;}
extern "C" Packet ThrowPacket(){Packet value=default(Packet);value.x=2.5;value.y=42;throw value;}
extern "C" void ThrowWide(){throw ((int128)37<<100)+19;}
extern "C" int64 LastError(){return NativeInterop.GetExportError();}
extern "C" int64 LastType(){return NativeInterop.GetExportErrorType();}
extern "C" void ClearError(){NativeInterop.ClearExportError();}
extern "C" int64 Disturb(int64 value){int64 values[128];int64 total=0;int32 i=0;while(i<128){values[i]=value+i;total+=values[i];i++;}return total;}
'''
        class Packet(ctypes.Structure):
            _fields_=[("x",ctypes.c_double),("y",ctypes.c_int64)]
        for level in range(4):
            with self.subTest(optimization=level):
                library=ctypes.CDLL(str(self.compile(source,f"export-errors-{level}",level,True)))
                self.addCleanup(dlclose, library._handle)
                library.ThrowScalar.argtypes=[ctypes.c_int32];library.ThrowScalar.restype=ctypes.c_int64
                library.ThrowPacket.restype=Packet;library.ThrowWide.restype=None
                library.LastError.restype=ctypes.c_int64;library.LastType.restype=ctypes.c_int64;library.ClearError.restype=None
                library.Disturb.argtypes=[ctypes.c_int64];library.Disturb.restype=ctypes.c_int64
                self.assertEqual(library.ThrowScalar(73),0);self.assertEqual(library.LastError(),73)
                library.ClearError();self.assertEqual(library.LastError(),0)
                value=library.ThrowPacket();self.assertEqual((value.x,value.y),(0.0,0))
                for i in range(16):library.Disturb(i+10)
                pointer=library.LastError();kind=library.LastType()
                self.assertLess(kind,0);self.assertEqual(kind&3,3)
                retained=Packet.from_address(pointer+16);self.assertEqual((retained.x,retained.y),(2.5,42))
                library.ClearError();library.ThrowWide()
                for i in range(16):library.Disturb(i+100)
                pointer=library.LastError();words=(ctypes.c_uint64*2).from_address(pointer+16)
                self.assertEqual(words[0]|words[1]<<64,(37<<100)+19)
                library.ClearError();self.assertEqual(library.LastError(),0)

    @unittest.skipUnless(CC, "requires a host C compiler")
    def test_import_scalar_float_aggregate_ref_and_register_rollback(self):
        library = self.helper()
        declarations = """struct Mixed { public float64 x; public int64 y; }
struct Floats { public float64 x; public float64 y; }
struct Large { public int64 x; public int64 y; public int64 z; }
struct Small { public uint8 a; public uint8 b; public uint8 c; }
struct SinglePair {public float32 x;public float32 y;}
struct NestedSingles {public SinglePair pair;public int64 count;}
struct FixedSingles {public float32 items[3];}
"""
        prototypes = """int64 integers(int64 a,int64 b,int64 c,int64 d,int64 e,int64 f,int64 g,int64 h);
float64 floats(float64 a,float64 b,float64 c,float64 d,float64 e,float64 f,float64 g,float64 h,float64 i,float64 j);
float32 single(float32 a,float32 b);
Mixed mixed(Mixed v,int64 n,float64 x);
Floats pair(Floats v);
Large large(Large v,int64 n);
Small small(Small v);
NestedSingles nested_singles(NestedSingles v);
FixedSingles fixed_singles(FixedSingles v);
Mixed rollback(int64 a,int64 b,int64 c,int64 d,int64 e,int64 f,Mixed v,float64 x);
int128 wide(int128 value,int128 extra);
void mutate(ref int64 value);
"""
        foreign = "".join(f'extern "C" [library="{library}"] {line}\n' for line in prototypes.splitlines())
        body = """int32 main() {
if(integers(1,2,3,4,5,6,7,8)!=36) { return 1; }
if(floats(1.0,2.0,3.0,4.0,5.0,6.0,7.0,8.0,9.0,10.0)!=55.0) { return 2; }
if(single((float32)2.5,(float32)4.0)!=(float32)10.0) { return 3; }
Mixed m=default(Mixed);m.x=2.5;m.y=7;m=mixed(m,11,1.25);
if(m.x!=3.75||m.y!=18) { return 4; }
Floats p=default(Floats);p.x=3.5;p.y=4.25;p=pair(p);
if(p.x!=5.0||p.y!=8.5) { return 5; }
Large l=default(Large);l.x=2;l.y=4;l.z=6;l=large(l,9);
if(l.x!=11||l.y!=13||l.z!=15) { return 6; }
Small s=default(Small);s.a=10;s.b=20;s.c=30;s=small(s);
if(s.a!=11||s.b!=22||s.c!=33) { return 7; }
m=rollback(1,2,3,4,5,6,m,2.25);if(m.x!=6.0||m.y!=39) { return 8; }
int128 v=((int128)1<<100)+19;if(wide(v,(int128)23)!=v+23) { return 9; }
int64 n=25;mutate(ref n);if(n!=42) { return 10; }
NestedSingles ns=default(NestedSingles);ns.pair.x=(float32)2.5;ns.pair.y=(float32)4.25;ns.count=33;ns=nested_singles(ns);
if(ns.pair.x!=(float32)3.75||ns.pair.y!=(float32)8.5||ns.count!=42){return 11;}
FixedSingles fs=default(FixedSingles);fs.items[0]=(float32)2.5;fs.items[1]=(float32)4.25;fs.items[2]=(float32)7.75;fs=fixed_singles(fs);
if(fs.items[0]!=(float32)3.75||fs.items[1]!=(float32)8.5||fs.items[2]!=(float32)11.25){return 12;}
return 0; }
"""
        for level in range(4):
            with self.subTest(optimization=level):
                output = self.compile(declarations + foreign + body, f"imports-{level}", level)
                result = self.run_process([str(output)], capture_output=True, timeout=10)
                self.assertEqual(result.returncode, 0, result.stderr)

    def test_c_exports_and_internal_calls_to_exports(self):
        source = """struct Mixed { public float64 x; public int64 y; }
struct Floats { public float64 x; public float64 y; }
struct Large { public int64 x; public int64 y; public int64 z; }
extern "C" int64 integer(int64 a,int64 b,int64 c,int64 d,int64 e,int64 f,int64 g,int64 h) { return a+b+c+d+e+f+g+h; }
extern "C" float64 floating(float64 value,float64 extra) { return value*2.5+extra; }
extern "C" Mixed mixed(Mixed value,int64 n,float64 x) { value.x=value.x+x;value.y=value.y+n;return value; }
extern "C" Floats pair(Floats value) { value.x=value.x+1.5;value.y=value.y*2;return value; }
extern "C" Large large(Large value,int64 n) { value.x=value.x+n;value.y=value.y+n;value.z=value.z+n;return value; }
extern "C" float64 nested(float64 value) { return floating(value,7.5); }
"""
        class Mixed(ctypes.Structure):
            _fields_ = [("x", ctypes.c_double), ("y", ctypes.c_int64)]
        class Floats(ctypes.Structure):
            _fields_ = [("x", ctypes.c_double), ("y", ctypes.c_double)]
        class Large(ctypes.Structure):
            _fields_ = [("x", ctypes.c_int64), ("y", ctypes.c_int64), ("z", ctypes.c_int64)]
        for level in range(4):
            with self.subTest(optimization=level):
                library = ctypes.CDLL(str(self.compile(source, f"exports-{level}", level, True)))
                self.addCleanup(dlclose, library._handle)
                library.integer.argtypes = [ctypes.c_int64] * 8
                library.integer.restype = ctypes.c_int64
                self.assertEqual(library.integer(1,2,3,4,5,6,7,8),36)
                library.floating.argtypes = [ctypes.c_double,ctypes.c_double]
                library.floating.restype = ctypes.c_double
                self.assertEqual(library.floating(3.0,2.5),10.0)
                library.nested.argtypes = [ctypes.c_double]
                library.nested.restype = ctypes.c_double
                self.assertEqual(library.nested(3.0),15.0)
                library.mixed.argtypes = [Mixed,ctypes.c_int64,ctypes.c_double]
                library.mixed.restype = Mixed
                value = library.mixed(Mixed(2.0,7),11,1.25)
                self.assertEqual((value.x,value.y),(3.25,18))
                library.pair.argtypes = [Floats]
                library.pair.restype = Floats
                value = library.pair(Floats(3.5,4.25))
                self.assertEqual((value.x,value.y),(5.0,8.5))
                library.large.argtypes = [Large,ctypes.c_int64]
                library.large.restype = Large
                value = library.large(Large(2,4,6),9)
                self.assertEqual((value.x,value.y,value.z),(11,13,15))

    @unittest.skipUnless(CC, "requires a host C compiler")
    def test_callback_captures_outlive_original_scope_and_exceptions_stay_in_c_boundary(self):
        library = self.helper()
        source = f'''using System.Runtime.InteropServices;
struct Mixed {{ public float64 x; public int64 y; }}
struct Large {{ public int64 x; public int64 y; public int64 z; }}
extern "C" [library="{library}"] int64 invoke_integer(int64 address,int64 value);
extern "C" [library="{library}"] float64 invoke_float(int64 address,float64 value,float64 extra);
extern "C" [library="{library}"] Mixed invoke_mixed(int64 address,Mixed value);
extern "C" [library="{library}"] Large invoke_large(int64 address,Large value);
int64 Make(int64 initial) {{
    int64 state=initial;
    fn(int64)->int64 action=function(int64 value)=>{{state+=value;return state;}};
    return NativeInterop.CreateCallback(action);
}}
int64 Plain(int64 value) {{return value+19;}}
int32 main() {{
    int64 registered=Make(10);
    if(registered==0||invoke_integer(registered,7)!=17||invoke_integer(registered,25)!=42) {{return 1;}}
    fn(int64)->int64 plain=&Plain;int64 plainAddress=NativeInterop.CreateCallback(plain);
    if(invoke_integer(plainAddress,23)!=42) {{return 2;}}
    float64 bias=1.25;fn(float64,float64)->float64 floating=function(float64 value,float64 extra)=>value*extra+bias;
    int64 floatAddress=NativeInterop.CreateCallback(floating);if(invoke_float(floatAddress,2.5,4.0)!=11.25) {{return 3;}}
    fn(Mixed)->Mixed mixed=function(Mixed value)=>{{value.x+=1.5;value.y+=9;return value;}};
    Mixed m=default(Mixed);m.x=2.5;m.y=33;int64 mixedAddress=NativeInterop.CreateCallback(mixed);m=invoke_mixed(mixedAddress,m);
    if(m.x!=4.0||m.y!=42) {{return 4;}}
    fn(Large)->Large large=function(Large value)=>{{value.x+=1;value.y+=2;value.z+=3;return value;}};
    Large l=default(Large);l.x=10;l.y=20;l.z=30;int64 largeAddress=NativeInterop.CreateCallback(large);l=invoke_large(largeAddress,l);
    if(l.x!=11||l.y!=22||l.z!=33) {{return 5;}}
    fn(int64)->int64 throwing=function(int64 value)=>{{if(value<0){{throw (int32)73;}}return value;}};
    int64 throwingAddress=NativeInterop.CreateCallback(throwing);
    if(invoke_integer(throwingAddress,-1)!=0||NativeInterop.GetCallbackError(throwingAddress)!=73) {{return 6;}}
    NativeInterop.ClearCallbackError(throwingAddress);if(NativeInterop.GetCallbackError(throwingAddress)!=0||invoke_integer(throwingAddress,42)!=42) {{return 7;}}
    NativeInterop.ReleaseCallback(registered);NativeInterop.ReleaseCallback(plainAddress);NativeInterop.ReleaseCallback(floatAddress);
    NativeInterop.ReleaseCallback(mixedAddress);NativeInterop.ReleaseCallback(largeAddress);NativeInterop.ReleaseCallback(throwingAddress);
    return 0;
}}
'''
        for level in range(4):
            with self.subTest(optimization=level):
                output = self.compile(source, f"callbacks-{level}", level)
                result = self.run_process([str(output)], capture_output=True, timeout=10)
                self.assertEqual(result.returncode, 0, result.stderr)

    @unittest.skipUnless(CC, "requires a host C compiler")
    def test_callback_aggregate_and_wide_error_packets_survive_return_and_collection(self):
        library = self.helper()
        source = f'''using System.Runtime.InteropServices;
struct Packet{{public float64 x;public int64 y;}}
extern "C" [library="{library}"] int64 invoke_integer(int64 address,int64 value);
int64 Disturb(int64 value){{int64 total=0;int64 values[128];int32 i=0;while(i<128){{values[i]=value+i;total+=values[i];i++;}}return total;}}
int32 main(){{
    fn(int64)->int64 packet=function(int64 value)=>{{Packet data=default(Packet);data.x=2.5;data.y=value;throw data;}};
    int64 address=NativeInterop.CreateCallback(packet);if(invoke_integer(address,42)!=0){{return 1;}}
    int32 i=0;while(i<16){{Disturb(i);i++;}}__krt_gc_collect();
    int64 pointer=NativeInterop.GetCallbackError(address);int64 type=NativeInterop.GetCallbackErrorType(address);
    if(pointer==0||type>=0||(type&3)!=3){{return 2;}}
    unsafe(using krt.mem;){{Packet* data=(Packet*)(pointer+16);if(data.x!=2.5||data.y!=42){{return 3;}}}}
    NativeInterop.ClearCallbackError(address);if(NativeInterop.GetCallbackError(address)!=0){{return 4;}}
    fn(int64)->int64 wide=function(int64 value)=>{{throw ((int128)37<<100)+19;}};
    int64 wideAddress=NativeInterop.CreateCallback(wide);if(invoke_integer(wideAddress,0)!=0){{return 5;}}
    i=0;while(i<16){{Disturb(i);i++;}}__krt_gc_collect();pointer=NativeInterop.GetCallbackError(wideAddress);
    unsafe(using krt.mem;){{if(pointer==0||((int128*)(pointer+16))[0]!=((int128)37<<100)+19){{return 6;}}}}
    NativeInterop.ClearCallbackError(wideAddress);NativeInterop.ReleaseCallback(address);NativeInterop.ReleaseCallback(wideAddress);return 0;
}}
'''
        for level in range(4):
            with self.subTest(optimization=level):
                output = self.compile(source, f"callback-errors-{level}", level)
                result = self.run_process([str(output)], capture_output=True, timeout=15)
                self.assertEqual(result.returncode, 0, result.stderr)


if __name__ == "__main__":
    unittest.main()
