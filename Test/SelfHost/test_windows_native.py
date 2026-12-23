"""Run real Win64 programs, C libraries and exports under Windows or Wine."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
COMPILER = Path(os.environ.get("SELFHOST_COMPILER", ROOT / "build/selfhost/stage2/program")).resolve()
LINKER = Path(os.environ.get("ARKLINK", ROOT / "build/ArkLink/ArkLink")).resolve()
WINE = os.environ.get("SELFHOST_WINE")
if WINE:
    WINE = str(Path(WINE).resolve()) if Path(WINE).is_file() else shutil.which(WINE)
CC = shutil.which(os.environ.get("SELFHOST_WINDOWS_CC", "x86_64-w64-mingw32-gcc"))


@unittest.skipUnless(WINE and CC and COMPILER.is_file() and LINKER.is_file(),
                     "build the native compiler and ArkLink, set SELFHOST_WINE and install a Win64 C compiler for execution tests")
class WindowsNativeTests(unittest.TestCase):
    def setUp(self):
        artifacts = os.environ.get("SELFHOST_TEST_ARTIFACT_DIR")
        if artifacts:
            self.work = Path(artifacts).resolve() / self.id()
            self.work.mkdir(parents=True, exist_ok=True)
        else:
            directory = tempfile.TemporaryDirectory(prefix="kairote-win64-")
            self.addCleanup(directory.cleanup)
            self.work = Path(directory.name)
        tools = {name: {"path": str(path), "sha256": hashlib.sha256(Path(path).read_bytes()).hexdigest()}
                 for name, path in (("compiler", COMPILER), ("linker", LINKER), ("wine", WINE), ("c_compiler", CC))}
        (self.work / "tools.json").write_text(json.dumps(tools, indent=2) + "\n")

    def command(self, arguments, timeout=90, ok=True):
        result = subprocess.run(list(map(str, arguments)), cwd=self.work, env=os.environ,
                                capture_output=True, text=True, timeout=timeout)
        with (self.work / "commands.jsonl").open("a") as trace:
            trace.write(json.dumps({"argv": list(map(str, arguments)), "cwd": str(self.work),
                                    "returncode": result.returncode, "stdout": result.stdout,
                                    "stderr": result.stderr}, ensure_ascii=False) + "\n")
        if ok:
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        else:
            self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        return result

    def compile(self, source, name, level, shared=False, objects=()):
        path = self.work / (name + ".krt")
        path.write_text(source, encoding="utf-8")
        output = path.with_suffix(".dll" if shared else ".exe")
        args = [COMPILER, path, *objects, "--platform", "windows-x64", f"-O{level}",
                "-I", ROOT / "libs", "--linker", LINKER, "-o", output]
        if shared:
            args.append("--shared")
        self.command(args)
        return output

    def run_windows(self, output, *arguments):
        return self.command([WINE, output, *arguments])

    def test_utf8_quoted_arguments_console_memory_and_collection(self):
        source = '''using System;using System.Sys;using System.Memory;using System.GC;
extern "C" [library="msvcrt.dll"] int32 strcmp(string first,string second);
int64 Next(ref int32 calls){calls++;return 1;}
int32 main(int32 argc,string* argv){
    if(argc!=4){return 1;}if(strcmp(argv[1],"hello world")!=0){return 2;}
    if(strcmp(argv[2],"星绒")!=0){return 3;}if(strcmp(argv[3],"quote\\\"value")!=0){return 4;}
    unsafe(using krt.mem;){void* allocation=Memory.Allocate(4096);if(allocation==null){return 5;}
        byte[] view=(byte[])allocation;
        view[9]=42;
        if(((byte*)allocation)[9]!=42||(int64)view!=(int64)allocation){return 6;}
        delete view;
        if(((byte*)allocation)[9]!=42||!Memory.TryFree(allocation,4096)){return 10;}}
    if(Sys.Syscall(1,0,0,0,0,0,0)!=-38){return 7;}
    int32 calls=0;
    if(syscall(Next(ref calls),Next(ref calls))!=-38||calls!=2){return 9;}
    GC.Enable(false);byte[] data=new byte[33];data[9]=42;GC.Collect();if(data[9]!=42){return 8;}
    delete data;Console.WriteLine("Windows UTF8 参数与平台内存 pass");return 0;
}
'''
        for level in range(4):
            with self.subTest(level=level):
                output = self.compile(source, f"arguments-{level}", level)
                result = self.run_windows(output, "hello world", "星绒", 'quote"value')
                self.assertIn("Windows UTF8 参数与平台内存 pass", result.stdout)

    def test_platform_exit_for_uncaught_exceptions_and_null_dispatch(self):
        cases = (
            ("uncaught", "int32 main(){throw 123;}", 70),
            ("array-bounds", "int32 main(){int32[] items=[7];return items[1];}", 70),
            ("view-negative", "int32 main(){unsafe(using krt.mem;){int32* p=stackalloc int32[4];"
             "int32[] items=(int32[])p;return items[-1];}}", 70),
            ("stack-negative", "int main(){unsafe(using krt.mem;){var n=-1;"
             "var p=stackalloc int[n];}return 0;}", 70),
            ("stack-wrap", "int main(){unsafe(using krt.mem;){var n=4611686018427387904;"
             "var p=stackalloc int[n];}return 0;}", 70),
            ("stack-wide-overflow", "int main(){unsafe(using krt.mem;){var n=(uint128)18446744073709551616;"
             "var p=stackalloc int[n];}return 0;}", 70),
            ("null-dispatch", "class Widget{public virtual int32 Read(){return 9;}}"
             "int32 main(){Widget item=null;return item.Read();}", 126),
        )
        for name, source, status in cases:
            for level in range(4):
                with self.subTest(name=name, level=level):
                    program = self.compile(source, f"{name}-{level}", level)
                    result = self.command([WINE, program], ok=False)
                    self.assertEqual(result.returncode, status, result.stdout + result.stderr)

    def test_host_files_process_arguments_logs_and_static_initialization(self):
        source = (ROOT / "SelfHost/Compiler/Platform/PlatformAbstraction.krt").read_text() + r'''
static int64 KrtDriverLastErrorCode=0;
int32 main(int32 argc,string* argv){
    if(argc>1){
        if(argc!=4||!KrtDriverStringEqual((int64)argv[1],(int64)"--child")||
           !KrtDriverStringEqual((int64)argv[2],(int64)"hello 星绒")||
           !KrtDriverStringEqual((int64)argv[3],(int64)"slash\\quote\"value\\")){return 91;}
        KrtDriverPrint("child pass\n");return 23;
    }
    int64 dir=KrtDriverJoinPath(KrtDriverCurrentDirectory(),(int64)"host 星绒");
    if(!KrtDriverMakeDirectories(dir)){return 1;}
    int64 file=KrtDriverJoinPath(dir,(int64)"first 文件.txt");
    if(!KrtDriverWriteFile(file,(int64)"payload 星绒",14)){return 2;}
    KrtDriverBuffer read=new KrtDriverBuffer();
    if(!KrtDriverReadFile(file,read)||read.length!=14||!KrtDriverStringEqual(read.data,(int64)"payload 星绒")){return 3;}
    int64 target=KrtDriverJoinPath(dir,(int64)"copied.txt");if(!KrtDriverPublish(file,target,false)){return 4;}
    int64 length=0;int64 mapping=__KrtHostMapFile(target,ref length);if(mapping==0||length!=14){return 5;}
    __KrtHostUnmapFile(mapping,length);
    KrtDriverPath entries=KrtDriverListEntries(dir);int32 count=0;
    while(entries!=null){count++;entries=entries.next;}if(count!=2){return 6;}
    if(KrtDriverStringLength(KrtDriverGetEnv("KAIROTE_ROOT"))==0){return 7;}
    KrtDriverPath arguments=null;arguments=KrtDriverAppend(arguments,(int64)"--child");
    arguments=KrtDriverAppend(arguments,(int64)"hello 星绒");
    arguments=KrtDriverAppend(arguments,(int64)"slash\\quote\"value\\");
    int64 log=KrtDriverJoinPath(dir,(int64)"child.log");
    int64 process=KrtDriverProcessStart(KrtDriverExecutablePath(),arguments,log);if(process<=0){return 8;}
    int32 status=0;if(KrtDriverProcessWait(process,ref status)!=1||status!=23){return 9;}
    KrtDriverProcessClose(process);
    if(!KrtDriverReadFile(log,read)||!KrtDriverStringEqual(read.data,(int64)"child pass\n")){return 10;}
    if(!KrtDriverRemoveTree(dir)||KrtDriverIsDirectory(dir)){return 11;}
    KrtDriverPrint("host pass\n");return 0;
}
'''
        previous = os.environ.get("KAIROTE_ROOT")
        os.environ["KAIROTE_ROOT"] = str(ROOT)
        self.addCleanup(lambda: os.environ.pop("KAIROTE_ROOT", None) if previous is None
                        else os.environ.__setitem__("KAIROTE_ROOT", previous))
        for level in range(4):
            with self.subTest(level=level):
                output = self.compile(source, f"宿主服务 {level}", level)
                result = self.run_windows(output)
                self.assertIn("host pass", result.stdout)

    def test_windows_linker_utf8_long_paths_and_cross_elf(self):
        configured = os.environ.get("SELFHOST_WINDOWS_LINKER")
        if not configured:
            self.skipTest("set SELFHOST_WINDOWS_LINKER to a Windows ArkLink executable")
        linker_directory = self.work / "工具 星绒"
        linker_directory.mkdir(exist_ok=True)
        windows_linker = linker_directory / "原生 链接器.exe"
        shutil.copyfile(configured, windows_linker)
        directory = self.work
        for index in range(12):
            directory /= f"extended-path-{index:02d}"
            directory.mkdir(exist_ok=True)
        source = self.work / "源程序 星绒.krt"
        source.write_text("int32 main(){return 0;}")
        for platform, target, suffix in (("windows-x64", "pe", ".exe"), ("linux-x64", "elf", "")):
            with self.subTest(platform=platform):
                obj = directory / ("模块 星绒-" + target + ".kro")
                output = directory / ("产物 星绒-" + target + suffix)
                self.command([COMPILER, source, "--platform", platform, "-O2", "-c", "-o", obj])
                self.command([WINE, windows_linker, obj, "--target", target, "-o", output])
                previous = output.read_bytes()
                self.assertTrue(previous.startswith(b"MZ" if target == "pe" else b"\x7fELF"))
                if target == "pe":
                    self.run_windows(output)
                else:
                    output.chmod(0o755)
                    self.command([output])
                malformed = directory / "损坏 输入.kro"
                malformed.write_bytes(obj.read_bytes()[:24])
                self.command([WINE, windows_linker, malformed, "--target", target, "-o", output], ok=False)
                self.assertEqual(output.read_bytes(), previous)
        metadata = {"path": str(Path(configured).resolve()),
                    "sha256": hashlib.sha256(Path(configured).read_bytes()).hexdigest()}
        (self.work / "windows-linker-tool.json").write_text(json.dumps(metadata, indent=2) + "\n")

    def test_import_integer_float_aggregate_ref_variadic_and_capturing_callbacks(self):
        helper = self.work / "helper.c"
        helper.write_text('''#include <stdint.h>
#include <stdarg.h>
struct Mixed{double x;int64_t y;};struct Large{int64_t x,y,z;};struct Singles{float a[3];};
int64_t integers(int64_t a,int64_t b,int64_t c,int64_t d,int64_t e,int64_t f,int64_t g,int64_t h){return a+b+c+d+e+f+g+h;}
double floats(double a,double b,double c,double d,double e,double f){return a+b+c+d+e+f;}
float single(float a,float b){return a*b;}
struct Mixed mixed(struct Mixed v,int64_t n,double x){v.x+=x;v.y+=n;return v;}
struct Large large(struct Large v,int64_t n){v.x+=n;v.y+=n;v.z+=n;return v;}
struct Singles singles(struct Singles v){v.a[0]+=1.25f;v.a[1]*=2;v.a[2]+=3.5f;return v;}
void mutate(int64_t* value){*value+=17;}
double varfloats(int32_t count,...){va_list args;va_start(args,count);double v=0;for(int32_t i=0;i<count;i++)v+=va_arg(args,double);va_end(args);return v;}
int64_t varints(int32_t count,...){va_list args;va_start(args,count);int64_t v=0;for(int32_t i=0;i<count;i++)v+=va_arg(args,int);va_end(args);return v;}
struct Mixed varstruct(int64_t n,...){va_list args;va_start(args,n);struct Mixed v=va_arg(args,struct Mixed);v.x+=va_arg(args,double);v.y+=n;va_end(args);return v;}
int64_t invoke_integer(uint64_t address,int64_t value){return ((int64_t(*)(int64_t))address)(value);}
struct Mixed invoke_mixed(uint64_t address,struct Mixed value){return ((struct Mixed(*)(struct Mixed))address)(value);}
struct Large invoke_large(uint64_t address,struct Large value){return ((struct Large(*)(struct Large))address)(value);}
__int128 wide(__int128 value,__int128 extra){return value+extra;}
__int128 invoke_wide(uint64_t address,__int128 value){return ((__int128(*)(__int128))address)(value);}
''')
        self.command([CC, "-shared", "-O2", "-static-libgcc", helper, "-Wl,--export-all-symbols", "-o", self.work / "helper.dll"])
        source = '''using System.Runtime.InteropServices;
struct Mixed{public float64 x;public int64 y;}struct Large{public int64 x;public int64 y;public int64 z;}
struct Singles{public float32 a[3];}
extern "C" [library="helper.dll"] int64 integers(int64 a,int64 b,int64 c,int64 d,int64 e,int64 f,int64 g,int64 h);
extern "C" [library="helper.dll"] float64 floats(float64 a,float64 b,float64 c,float64 d,float64 e,float64 f);
extern "C" [library="helper.dll"] float32 single(float32 a,float32 b);
extern "C" [library="helper.dll"] Mixed mixed(Mixed v,int64 n,float64 x);
extern "C" [library="helper.dll"] Large large(Large v,int64 n);
extern "C" [library="helper.dll"] Singles singles(Singles v);
extern "C" [library="helper.dll"] void mutate(ref int64 value);
extern "C" [library="helper.dll"] float64 varfloats(int32 count,...);
extern "C" [library="helper.dll"] int64 varints(int32 count,...);
extern "C" [library="helper.dll"] Mixed varstruct(int64 n,...);
extern "C" [library="helper.dll"] int64 invoke_integer(int64 address,int64 value);
extern "C" [library="helper.dll"] Mixed invoke_mixed(int64 address,Mixed value);
extern "C" [library="helper.dll"] Large invoke_large(int64 address,Large value);
extern "C" [library="helper.dll"] int128 wide(int128 value,int128 extra);
extern "C" [library="helper.dll"] int128 invoke_wide(int64 address,int128 value);
int64 Make(){int64 state=10;fn(int64)->int64 action=function(int64 v)=>{state+=v;return state;};return NativeInterop.CreateCallback(action);}
int32 main(){
    if(integers(1,2,3,4,5,6,7,8)!=36){return 1;}if(floats(1.0,2.0,3.0,4.0,5.0,6.0)!=21.0){return 2;}
    if(single((float32)2.5,(float32)4)!=(float32)10){return 3;}
    Mixed m=default(Mixed);m.x=2.5;m.y=17;m=mixed(m,25,1.25);if(m.x!=3.75||m.y!=42){return 4;}
    Large l=default(Large);l.x=2;l.y=4;l.z=6;l=large(l,9);if(l.x!=11||l.y!=13||l.z!=15){return 5;}
    Singles s=default(Singles);s.a[0]=(float32)2.5;s.a[1]=(float32)4.25;s.a[2]=(float32)7.75;s=singles(s);
    if(s.a[0]!=(float32)3.75||s.a[1]!=(float32)8.5||s.a[2]!=(float32)11.25){return 6;}
    int64 value=25;mutate(ref value);if(value!=42){return 7;}
    if(varfloats(6,(float32)1.25,(float32)2.5,3.0,4.0,5.0,6.0)!=21.75){return 8;}
    if(varints(6,(int8)-3,(uint8)200,(int16)-100,(uint16)500,true,20)!=618){return 9;}
    m=varstruct(9,m,(float32)1.25);if(m.x!=5.0||m.y!=51){return 10;}
    int64 callback=Make();if(invoke_integer(callback,7)!=17||invoke_integer(callback,25)!=42){return 11;}
    fn(Mixed)->Mixed alter=function(Mixed v)=>{v.x+=1.5;v.y+=9;return v;};int64 mixedCallback=NativeInterop.CreateCallback(alter);
    m=invoke_mixed(mixedCallback,m);if(m.x!=6.5||m.y!=60){return 12;}
    fn(Large)->Large triple=function(Large v)=>{v.x+=1;v.y+=2;v.z+=3;return v;};int64 largeCallback=NativeInterop.CreateCallback(triple);
    l=invoke_large(largeCallback,l);if(l.x!=12||l.y!=15||l.z!=18){return 13;}
    fn(int64)->int64 bad=function(int64 v)=>{throw (int32)73;};int64 badCallback=NativeInterop.CreateCallback(bad);
    if(invoke_integer(badCallback,0)!=0||NativeInterop.GetCallbackError(badCallback)!=73){return 14;}
    NativeInterop.ClearCallbackError(badCallback);if(NativeInterop.GetCallbackError(badCallback)!=0){return 15;}
    int128 wideValue=((int128)37<<100)+19;if(wide(wideValue,23)!=wideValue+23){return 16;}
    fn(int128)->int128 wideAction=function(int128 v)=>v+23;int64 wideCallback=NativeInterop.CreateCallback(wideAction);
    if(invoke_wide(wideCallback,wideValue)!=wideValue+23){return 17;}
    NativeInterop.ReleaseCallback(callback);NativeInterop.ReleaseCallback(mixedCallback);NativeInterop.ReleaseCallback(largeCallback);NativeInterop.ReleaseCallback(badCallback);
    NativeInterop.ReleaseCallback(wideCallback);
    print("Windows C ABI pass");return 0;
}
'''
        for level in range(4):
            with self.subTest(level=level):
                self.run_windows(self.compile(source, f"imports-{level}", level))

    def test_c_exports_dll_and_owned_exception_packets(self):
        source = '''using System.Runtime.InteropServices;
struct Mixed{public float64 x;public int64 y;}struct Large{public int64 x;public int64 y;public int64 z;}
extern "C" int64 integer(int64 a,int64 b,int64 c,int64 d,int64 e,int64 f){return a+b+c+d+e+f;}
extern "C" float64 floating(float64 value,float64 extra){return value*2.5+extra;}
extern "C" Mixed mixed(Mixed value,int64 extra){value.x+=1.25;value.y+=extra;return value;}
extern "C" Large large(Large value,int64 extra){value.x+=extra;value.y+=extra;value.z+=extra;return value;}
extern "C" int128 wide(int128 value,int128 extra){return value+extra;}
extern "C" Mixed throwing(){Mixed value=default(Mixed);value.x=2.5;value.y=42;throw value;}
extern "C" int64 error(){return NativeInterop.GetExportError();}
extern "C" void clear(){NativeInterop.ClearExportError();}
'''
        consumer = self.work / "consumer.c"
        consumer.write_text('''#include <windows.h>
#include <stdint.h>
#include <stdio.h>
struct Mixed{double x;int64_t y;};struct Large{int64_t x,y,z;};
int main(int argc,char** argv){if(argc!=2)return 1;HMODULE lib=LoadLibraryA(argv[1]);if(!lib){printf("load %lu\\n",GetLastError());return 2;}
#define GET(type,name) type name=(type)GetProcAddress(lib,#name)
typedef int64_t(*Integer)(int64_t,int64_t,int64_t,int64_t,int64_t,int64_t);GET(Integer,integer);
typedef double(*Floating)(double,double);GET(Floating,floating);
typedef struct Mixed(*Mixed)(struct Mixed,int64_t);GET(Mixed,mixed);
typedef struct Large(*Large)(struct Large,int64_t);GET(Large,large);
typedef __int128(*Wide)(__int128,__int128);GET(Wide,wide);
typedef struct Mixed(*Throw)(void);GET(Throw,throwing);typedef int64_t(*Error)(void);GET(Error,error);typedef void(*Clear)(void);GET(Clear,clear);
if(!integer||!floating||!mixed||!large||!wide||!throwing||!error||!clear)return 3;
if(integer(1,2,3,4,5,6)!=21||floating(3,2.5)!=10)return 4;
struct Mixed m=mixed((struct Mixed){2.5,17},25);if(m.x!=3.75||m.y!=42)return 5;
struct Large l=large((struct Large){2,4,6},9);if(l.x!=11||l.y!=13||l.z!=15)return 6;
m=throwing();if(m.x!=0||m.y!=0)return 7;for(int i=0;i<16;i++)integer(i,i,i,i,i,i);
int64_t packet_address=error();struct Mixed* packet=(struct Mixed*)(uintptr_t)(packet_address+16);if(!packet_address||packet->x!=2.5||packet->y!=42)return 8;
clear();if(error()!=0)return 9;__int128 w=((__int128)37<<100)+19;if(wide(w,23)!=w+23)return 10;FreeLibrary(lib);puts("Windows C exports pass");return 0;}
''')
        executable = self.work / "consumer.exe"
        self.command([CC, "-O2", "-static-libgcc", consumer, "-o", executable])
        for level in range(4):
            with self.subTest(level=level):
                library = self.compile(source, f"exports-{level}", level, shared=True)
                self.run_windows(executable, str(library))

    def test_native_coff_bss_and_struct_calls(self):
        source = self.work / "native.c"
        source.write_text('''#include <stdint.h>
struct Mixed{double x;int64_t y;};static int64_t visits;
struct Mixed native_adjust(struct Mixed v,int64_t n){visits++;v.x+=1.25;v.y+=n;return v;}
static struct Mixed(*volatile adjust_pointer)(struct Mixed,int64_t)=native_adjust;
struct Mixed native_indirect(struct Mixed v,int64_t n){return adjust_pointer(v,n);}
int64_t native_visits(void){return visits;}
''')
        native = self.work / "native.obj"
        self.command([CC, "-c", "-O2", source, "-o", native])
        program = '''struct Mixed{public float64 x;public int64 y;}
extern "C" Mixed native_adjust(Mixed value,int64 extra);extern "C" Mixed native_indirect(Mixed value,int64 extra);extern "C" int64 native_visits();
int32 main(){Mixed value=default(Mixed);value.x=2.5;value.y=17;value=native_adjust(value,25);
if(value.x!=3.75||value.y!=42||native_visits()!=1){return 1;}value=native_indirect(value,1);return native_visits()==2?0:2;}
'''
        for level in range(4):
            with self.subTest(level=level):
                output = self.compile(program, f"coff-{level}", level, objects=(native,))
                image = output.read_bytes()
                optional = struct.unpack_from("<I", image, 60)[0] + 24
                exception_rva, exception_size = struct.unpack_from("<II", image, optional+112+3*8)
                self.assertGreater(exception_rva, 0)
                self.assertGreaterEqual(exception_size, 36)
                self.run_windows(output)

    def test_base_relocations_span_multiple_pages(self):
        source = self.work / "pages.c"
        source.write_text('''#include <stdint.h>
static int64_t answer=42;
static int64_t *volatile cells[]={''' + ",".join(["&answer"] * 2049) + '''};
int64_t read_cells(void){
    for(int i=0;i<2049;i++) if(cells[i]!=&answer || *cells[i]!=42) return i+1;
    return 0;
}
''')
        native = source.with_suffix(".obj")
        self.command([CC, "-c", "-O2", source, "-o", native])
        program = 'extern "C" int64 read_cells(); int32 main(){return read_cells()==0?0:1;}'
        output = self.compile(program, "relocations", 2, objects=(native,))
        image = output.read_bytes()
        pe = struct.unpack_from("<I", image, 60)[0]
        count = struct.unpack_from("<H", image, pe + 6)[0]
        optional_size = struct.unpack_from("<H", image, pe + 20)[0]
        directory, size = struct.unpack_from("<II", image, pe + 24 + 112 + 5 * 8)
        self.assertGreater(size, 0)
        # The PE writer may merge .reloc into another read-only section.
        for index in range(count):
            header = pe + 24 + optional_size + index * 40
            rva, length, start = struct.unpack_from("<III", image, header + 12)
            if rva <= directory and directory + size <= rva + length:
                pos = start + directory - rva
                break
        else:
            self.fail("PE relocation directory is outside the file sections")
        end = pos + size
        self.assertLessEqual(end, len(image))
        pages, locations = set(), set()
        while pos < end:
            page, block = struct.unpack_from("<II", image, pos)
            self.assertEqual(page % 4096, 0)
            self.assertNotIn(page, pages)
            pages.add(page)
            self.assertGreaterEqual(block, 8)
            self.assertEqual(block % 4, 0)
            self.assertLessEqual(pos + block, end)
            for (entry,) in struct.iter_unpack("<H", image[pos + 8:pos + block]):
                if entry >> 12 == 10:  # IMAGE_REL_BASED_DIR64
                    locations.add(page + (entry & 4095))
            pos += block
        self.assertGreaterEqual(len(pages), 5)
        self.assertGreaterEqual(len(locations), 2049)
        self.run_windows(output)

    def test_pe_dwarf_lines_parameters_and_struct_fields(self):
        source = '''struct Pair{public int64 x;public int32 y;}
int32 inspect(int32 incoming){
    Pair pair=default(Pair);pair.x=incoming+30;pair.y=9;
    return (int32)pair.x+pair.y;
}
int32 main(){return inspect(3)-42;}
'''
        path = self.work / "debug.krt"
        path.write_text(source)
        output = path.with_suffix(".exe")
        self.command([COMPILER, path, "--platform", "windows-x64", "--debug", "-O2",
                      "--linker", LINKER, "-o", output])
        information = self.command(["objdump", "--dwarf=info", output])
        self.assertIn("DW_TAG_structure_type", information.stdout)
        self.assertIn("DW_TAG_formal_parameter", information.stdout)
        self.assertIn("DW_OP_fbreg", information.stdout)
        lines = self.command(["objdump", "--dwarf=decodedline", output])
        self.assertIn("debug.krt", lines.stdout)
        self.run_windows(output)

    def test_malformed_coff_ranges_and_auxiliary_indexes_preserve_output(self):
        source = self.work / "bounded.c"
        source.write_text('''#include <stdint.h>
static int64_t value=41;int64_t native_value(void){return value;}
''')
        native = source.with_suffix(".obj")
        self.command([CC, "-c", "-O0", source, "-o", native])
        source = self.work / "main.krt"
        source.write_text('extern "C" int64 native_value();int32 main(){return (int32)native_value()-41;}')
        kro = source.with_suffix(".kro")
        self.command([COMPILER, source, "--platform", "windows-x64", "-c", "-o", kro])
        original = native.read_bytes()
        symbol_offset, symbol_count = struct.unpack_from("<II", original, 8)
        raw_size = struct.unpack_from("<I", original, 20+16)[0]
        relocations = struct.unpack_from("<I", original, 20+24)[0]
        self.assertGreater(relocations, 0)
        malformed = {}
        image = bytearray(original);struct.pack_into("<I", image, 20+20, 0xfffffff0)
        malformed["raw-range"] = image
        image = bytearray(original);image[symbol_offset+17] = 255
        malformed["aux-range"] = image
        image = bytearray(original);struct.pack_into("<I", image, relocations, raw_size+8)
        malformed["relocation-field"] = image
        image = bytearray(original);struct.pack_into("<I", image, relocations+4, symbol_count)
        malformed["relocation-symbol"] = image
        for name, image in malformed.items():
            with self.subTest(record=name):
                broken = self.work / (name + ".obj");broken.write_bytes(image)
                output = self.work / (name + ".exe");output.write_bytes(b"previous successful image")
                self.command([LINKER, kro, broken, "--target", "pe", "-o", output], ok=False)
                self.assertEqual(output.read_bytes(), b"previous successful image")

    def test_many_native_objects_keep_a_compact_pe_section_table(self):
        objects = []
        declarations = []
        calls = []
        for index in range(160):
            source = self.work / f"unit-{index}.c"
            source.write_text(f'''#include <stdint.h>
static int64_t counter={index};int64_t part_{index}(int64_t value){{counter+=value;return counter;}}
''')
            native = source.with_suffix(".obj")
            self.command([CC, "-c", "-O2", source, "-o", native])
            objects.append(native)
            declarations.append(f'extern "C" int64 part_{index}(int64 value);')
            calls.append(f"total+=part_{index}(1);")
        program = "\n".join(declarations) + '\nint32 main(){int64 total=0;' + "".join(calls) + 'return total==12880?0:1;}'
        output = self.compile(program, "many-objects", 2, objects=objects)
        image = output.read_bytes()
        signature = struct.unpack_from("<I", image, 60)[0]
        count = struct.unpack_from("<H", image, signature+6)[0]
        self.assertLessEqual(count, 12)
        self.run_windows(output)

    def test_large_fixed_stack_frames_probe_guard_pages_and_preserve_captures(self):
        program = '''using System.GC;
int32 Big(int32 first,int32 second){byte bytes[1048576];bytes[0]=(byte)first;bytes[1048575]=(byte)second;
return (int32)bytes[0]+bytes[1048575];}
int32 main(){GC.Enable(false);int64 before=GC.LiveBytes();if(Big(19,23)!=42||GC.LiveBytes()!=before){return 1;}
int32 saved=19;fn(int32)->int32 action=function(int32 value){byte bytes[1048576];bytes[0]=(byte)saved;
bytes[1048575]=(byte)value;return (int32)bytes[0]+bytes[1048575];};
int32 result=action(23);delete action;return result==42?0:2;}
'''
        for level in range(4):
            with self.subTest(level=level):
                self.run_windows(self.compile(program, f"stack-{level}", level))

    def test_large_dynamic_stack_allocation_preserves_expression_operands(self):
        program = '''int32 Dynamic(int32 count){unsafe(using krt.mem;){byte* bytes=stackalloc byte[count];bytes[0]=19;bytes[count-1]=23;
return (int32)bytes[0]+bytes[count-1];}}
int32 main(){return 7+Dynamic(1048576)+9==58?0:1;}
'''
        for level in range(4):
            with self.subTest(level=level):
                self.run_windows(self.compile(program, f"dynamic-stack-{level}", level))

    def test_gc_cycles_finalizers_and_suspended_c_callback_thread(self):
        helper = self.work / "threads.c"
        helper.write_text('''#include <windows.h>
#include <stdint.h>
static HANDLE ready,release,worker;static uint64_t callback;static int64_t result;
static DWORD WINAPI run(void* ignored){(void)ignored;result=((int64_t(*)(void))callback)();return 0;}
int32_t begin(uint64_t address){callback=address;ready=CreateEventA(0,1,0,0);release=CreateEventA(0,1,0,0);
worker=CreateThread(0,0,run,0,0,0);return ready&&release&&worker;}
int32_t wait_ready(void){return WaitForSingleObject(ready,30000)==WAIT_OBJECT_0;}
int32_t park(void){SetEvent(ready);return WaitForSingleObject(release,30000)==WAIT_OBJECT_0;}
int64_t finish(void){SetEvent(release);if(WaitForSingleObject(worker,30000)!=WAIT_OBJECT_0)return -1;
CloseHandle(worker);CloseHandle(ready);CloseHandle(release);return result;}
''')
        self.command([CC, "-shared", "-O2", helper, "-Wl,--export-all-symbols", "-o", self.work / "threads.dll"])
        program = '''using System.GC;using System;using System.Runtime.InteropServices;
extern "C" [library="threads.dll"] bool begin(int64 callback);
extern "C" [library="threads.dll"] bool wait_ready();
extern "C" [library="threads.dll"] bool park();
extern "C" [library="threads.dll"] int64 finish();
class Node{public Node next;public int32 value;}
static int32 finalized;static byte[] resurrected;
void Garbage(){int32 i=0;while(i<64){Node a=new Node();Node b=new Node();a.next=b;b.next=a;i++;}}
void Register(){byte[] bytes=new byte[17];bytes[3]=42;
__krt_register_finalizer((int64)bytes,function(int64 pointer){finalized++;unsafe(using krt.mem;){resurrected=(byte[])pointer;}});}
void Collect(){GC.Collect();}
int32 main(){GC.Enable(false);Node live=new Node();live.value=42;Garbage();int64 before=GC.LiveBytes();
GC.Enable(true);Collect();if(GC.CollectionCount()==0||GC.LiveBytes()>=before/2||live.value!=42){return 1;}
Register();Collect();Collect();if(finalized!=1||resurrected==null||resurrected[3]!=42){return 2;}
Collect();if(finalized!=1||resurrected[3]!=42){return 3;}
fn()->int64 action=function(){byte[] first=new byte[33];byte[] second=new byte[65];first[3]=19;second[5]=23;
if(!park()){return (int64)-1;}return (int64)first[3]+second[5];};
int64 callback=NativeInterop.CreateCallback(action);if(!begin(callback)||!wait_ready()){return 4;}
int64 failures=GC.SnapshotFailures();int64 count=GC.CollectionCount();Collect();
if(GC.SnapshotFailures()!=failures||GC.CollectionCount()!=count+1){return 5;}
if(finish()!=42){return 6;}NativeInterop.ReleaseCallback(callback);delete action;
resurrected=null;Collect();Collect();return finalized==1?0:7;}
'''
        for level in range(4):
            with self.subTest(level=level):
                self.run_windows(self.compile(program, f"gc-threads-{level}", level))

    def test_thread_lifetimes_release_error_roots_and_keep_metadata_bounded(self):
        from Test.SelfHost.test_managed_gc_churn import PROGRAM
        atomic = self.work / "Atomic.c"
        atomic.write_text('''#include <windows.h>
#include <stdint.h>
int64_t AtomicCas(int64_t address,int64_t expected,int64_t desired){
return InterlockedCompareExchange64((volatile LONG64 *)(uintptr_t)address,desired,expected);}
''')
        obj = atomic.with_suffix(".obj")
        self.command([CC, "-c", "-O2", "-fno-unwind-tables", "-fno-asynchronous-unwind-tables",
                      atomic, "-o", obj])
        host = self.work / "Churn.c"
        host.write_text(r'''#include <windows.h>
#include <stdint.h>
#include <stdio.h>
enum{WORKERS=4,BATCHES=128,WARMUP=16};
static volatile LONG64 control[1+WORKERS];
typedef int64_t(*worker_fn)(int64_t,int32_t);typedef int64_t(*stat_fn)(void);typedef void(*void_fn)(void);
static worker_fn worker;static void_fn leave_error;
struct job{int32_t ordinal;int64_t result;};
static DWORD WINAPI run(void *input){struct job *job=input;
job->result=worker((int64_t)(uintptr_t)control,job->ordinal);if(job->result==0)leave_error();return 0;}
static uint64_t private_bytes(void){MEMORY_BASIC_INFORMATION info;uintptr_t address=0;uint64_t bytes=0;
while(VirtualQuery((void *)address,&info,sizeof info)==sizeof info){
if(info.State==MEM_COMMIT&&info.Type==MEM_PRIVATE)bytes+=info.RegionSize;
uintptr_t next=(uintptr_t)info.BaseAddress+info.RegionSize;if(next<=address)break;address=next;}return bytes;}
static int handles_measurable(void){DWORD before=0,with_events=0;HANDLE events[64];
int available=GetProcessHandleCount(GetCurrentProcess(),&before)!=0;
for(int i=0;i<64;i++){events[i]=CreateEventW(0,FALSE,FALSE,0);if(!events[i])ExitProcess(99);}
available=GetProcessHandleCount(GetCurrentProcess(),&with_events)&&available&&with_events>=before+64;
for(int i=0;i<64;i++)CloseHandle(events[i]);
printf("handle_measurement=%s before=%lu with_events=%lu\n",available?"available":"unavailable",
(unsigned long)before,(unsigned long)with_events);return available;}
int main(int argc,char **argv){if(argc!=2)return 90;HMODULE module=LoadLibraryA(argv[1]);if(!module)return 91;
worker=(worker_fn)GetProcAddress(module,"Worker");leave_error=(void_fn)GetProcAddress(module,"LeaveError");
void_fn setup=(void_fn)GetProcAddress(module,"Setup");
stat_fn collect=(stat_fn)GetProcAddress(module,"Collect"),live=(stat_fn)GetProcAddress(module,"LiveObjects");
stat_fn errors=(stat_fn)GetProcAddress(module,"Errors"),finalizers=(stat_fn)GetProcAddress(module,"Finalizers");
if(!worker||!leave_error||!setup||!collect||!live||!errors||!finalizers)return 92;
int handle_measurement=handles_measurable();
setup();uint64_t baseline=0;DWORD baseline_handles=0;int64_t baseline_objects=0;
for(int batch=0;batch<BATCHES;batch++){
InterlockedExchange64(&control[0],0);for(int i=0;i<WORKERS;i++)InterlockedExchange64(&control[i+1],0);
HANDLE threads[WORKERS];struct job jobs[WORKERS];for(int i=0;i<WORKERS;i++){
jobs[i]=(struct job){i,-1};threads[i]=CreateThread(0,262144,run,&jobs[i],0,0);if(!threads[i])return 93;}
ULONGLONG deadline=GetTickCount64()+10000;for(;;){int ready=0;for(int i=0;i<WORKERS;i++)ready+=InterlockedCompareExchange64(&control[i+1],0,0)!=0;
if(ready==WORKERS)break;if(GetTickCount64()>=deadline)return 94;Sleep(1);}
collect();InterlockedExchange64(&control[0],1);collect();
if(WaitForMultipleObjects(WORKERS,threads,TRUE,30000)!=WAIT_OBJECT_0)return 95;
for(int i=0;i<WORKERS;i++){CloseHandle(threads[i]);if(jobs[i].result!=0)return 96;}
collect();collect();DWORD handles=0;if(handle_measurement&&!GetProcessHandleCount(GetCurrentProcess(),&handles))return 97;
if(batch==WARMUP-1){baseline=private_bytes();baseline_handles=handles;baseline_objects=live();}
if(batch%16==15){printf("batch=%d threads_created=%d private_bytes=%llu handles_available=%d handles=%lu objects=%lld finalizers=%lld\n",
batch+1,(batch+1)*WORKERS,(unsigned long long)private_bytes(),handle_measurement,(unsigned long)handles,(long long)live(),(long long)finalizers());fflush(stdout);}}
DWORD handles=0;if(handle_measurement&&!GetProcessHandleCount(GetCurrentProcess(),&handles))return 97;uint64_t now=private_bytes();
if(now>baseline+262144||(handle_measurement&&handles>baseline_handles+4)||live()!=baseline_objects||errors()!=0||finalizers()!=BATCHES*WORKERS){
fprintf(stderr,"lifecycle growth=%lld handles=%lu base_handles=%lu objects=%lld base_objects=%lld errors=%lld finalizers=%lld\n",
(long long)(now-baseline),(unsigned long)handles,(unsigned long)baseline_handles,(long long)live(),(long long)baseline_objects,(long long)errors(),(long long)finalizers());return 98;}
return 0;}
''')
        runner = self.work / "Churn.exe"
        self.command([CC, "-O2", host, "-o", runner])
        for level in range(4):
            with self.subTest(level=level):
                library = self.compile(PROGRAM, f"lifecycle-{level}", level, shared=True, objects=(obj,))
                result = self.command([WINE, runner, library], timeout=180)
                self.assertIn("threads_created=512", result.stdout)
                self.assertIn("finalizers=512", result.stdout)
                measurement = {"optimization": level,
                               "handles_available": "handle_measurement=available" in result.stdout,
                               "calibration": next(line for line in result.stdout.splitlines()
                                                   if line.startswith("handle_measurement="))}
                if not measurement["handles_available"]:
                    measurement["unavailable_reason"] = "The host did not report the 64 known live event handles."
                (self.work / f"handle-measurement-{level}.json").write_text(json.dumps(measurement, indent=2) + "\n")


if __name__ == "__main__":
    unittest.main()
