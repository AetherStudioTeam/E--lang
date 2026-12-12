"""Link real ELF/COFF tentative definitions and call the resulting libraries."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import unittest

from Test.SelfHost.test_native_optimizer import NativeCompilerFixture, LINKER, COMPILER


CC = shutil.which("cc")
WIN_CC = shutil.which(os.environ.get("SELFHOST_WINDOWS_CC", "x86_64-w64-mingw32-gcc"))
WINE = os.environ.get("SELFHOST_WINE")
WIN_LINKER = os.environ.get("SELFHOST_WINDOWS_LINKER")

FIRST = r'''
#include <stdint.h>
unsigned char cells[7];int64_t count;
uintptr_t AddressA(void){return (uintptr_t)cells;}
uintptr_t CountAddressA(void){return (uintptr_t)&count;}
int64_t CountA(void){return count;}
void SetA(void){cells[3]=42;count=91;}
'''
SECOND = r'''
#include <stdint.h>
unsigned char cells[257];int64_t count;
uintptr_t AddressB(void){return (uintptr_t)cells;}
uintptr_t CountAddressB(void){return (uintptr_t)&count;}
int CheckZeroB(void){for(int i=0;i<257;i++)if(cells[i])return 0;return 1;}
int CheckB(void){return cells[3]==42&&count==91;}
void SetTailB(void){cells[256]=73;}
int TailB(void){return cells[256];}
'''
RUNNER = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#include <windows.h>
#define OPEN(p) LoadLibraryA(p)
#define SYMBOL(m,n) GetProcAddress((HMODULE)m,n)
#else
#include <dlfcn.h>
#define OPEN(p) dlopen(p,RTLD_NOW)
#define SYMBOL(m,n) dlsym(m,n)
#endif
int main(int argc,char**argv){if(argc!=3)return 90;
void*module=(void*)OPEN(argv[1]);if(!module){
#ifndef _WIN32
puts(dlerror());
#endif
return 91;}
typedef uintptr_t(*address_fn)(void);typedef int64_t(*count_fn)(void);
typedef int(*check_fn)(void);typedef void(*action_fn)(void);
address_fn a=(address_fn)SYMBOL(module,"AddressA"),b=(address_fn)SYMBOL(module,"AddressB");
address_fn ca=(address_fn)SYMBOL(module,"CountAddressA"),cb=(address_fn)SYMBOL(module,"CountAddressB");
count_fn count=(count_fn)SYMBOL(module,"CountA");
check_fn zero=(check_fn)SYMBOL(module,"CheckZeroB"),check=(check_fn)SYMBOL(module,"CheckB"),tail=(check_fn)SYMBOL(module,"TailB");
action_fn set=(action_fn)SYMBOL(module,"SetA"),settail=(action_fn)SYMBOL(module,"SetTailB");
if(!a||!b||!ca||!cb||!count||!zero||!check||!tail||!set||!settail)return 92;
if(a()!=b()||ca()!=cb()||(a()&31)||(ca()&7))return 93;
if(!zero()||count()!=strtoll(argv[2],0,10))return 94;
set();if(!check())return 95;settail();if(tail()!=73)return 96;
printf("common size=257 alignment=32 shared_addresses=1 initial=%s\n",argv[2]);return 0;}
'''


def elf_symbols(data):
    """Return test mutation locations, retaining the actual compiler's records."""
    section_offset = struct.unpack_from("<Q", data, 40)[0]
    count = struct.unpack_from("<H", data, 60)[0]
    for index in range(count):
        header = section_offset + index * 64
        if struct.unpack_from("<I", data, header + 4)[0] != 2:
            continue
        offset, size = struct.unpack_from("<QQ", data, header + 24)
        string_index = struct.unpack_from("<I", data, header + 40)[0]
        string_header = section_offset + string_index * 64
        string_offset, string_size = struct.unpack_from("<QQ", data, string_header + 24)
        strings = data[string_offset:string_offset + string_size]
        result = {}
        for position in range(offset, offset + size, 24):
            name_offset = struct.unpack_from("<I", data, position)[0]
            name = strings[name_offset:].split(b"\0", 1)[0].decode()
            result[name] = position
        return result
    raise AssertionError("missing ELF symtab")


def coff_symbols(data):
    offset, count = struct.unpack_from("<II", data, 8)
    strings = data[offset + count * 18:]
    result = {}
    index = 0
    while index < count:
        position = offset + index * 18
        if data[position:position + 4] == b"\0" * 4:
            name_offset = struct.unpack_from("<I", data, position + 4)[0]
            name = strings[name_offset:].split(b"\0", 1)[0].decode()
        else:
            name = data[position:position + 8].split(b"\0", 1)[0].decode()
        result[name] = position
        index += 1 + data[position + 17]
    return result


def localize_elf_common(data, name):
    """Keep ELF local-before-global order and repair relocation symbol indexes."""
    symbols = elf_symbols(data)
    data[symbols[name] + 4] &= 15
    headers = struct.unpack_from("<Q", data, 40)[0]
    count = struct.unpack_from("<H", data, 60)[0]
    table_index = next(i for i in range(count) if struct.unpack_from("<I", data, headers + i * 64 + 4)[0] == 2)
    table = headers + table_index * 64
    offset, size = struct.unpack_from("<QQ", data, table + 24)
    records = [(i, bytes(data[pos:pos + 24])) for i, pos in enumerate(range(offset, offset + size, 24))]
    ordered = sorted(records, key=lambda item: item[1][4] >> 4 != 0)
    mapping = {original: current for current, (original, _) in enumerate(ordered)}
    data[offset:offset + size] = b"".join(record for _, record in ordered)
    struct.pack_into("<I", data, table + 44, sum(record[4] >> 4 == 0 for _, record in ordered))
    for i in range(count):
        header = headers + i * 64
        kind = struct.unpack_from("<I", data, header + 4)[0]
        if kind not in (4, 9) or struct.unpack_from("<I", data, header + 40)[0] != table_index:
            continue
        start, length = struct.unpack_from("<QQ", data, header + 24)
        stride = 24 if kind == 4 else 16
        for pos in range(start, start + length, stride):
            info = struct.unpack_from("<Q", data, pos + 8)[0]
            struct.pack_into("<Q", data, pos + 8, mapping[info >> 32] << 32 | (info & 0xffffffff))
    return data


@unittest.skipUnless(CC, "requires a host C compiler")
class NativeCommonTests(NativeCompilerFixture):
    def setUp(self):
        super().setUp()
        additional = {}
        for name, path in (("c_compiler", CC), ("windows_c_compiler", WIN_CC),
                           ("wine", WINE), ("windows_linker", WIN_LINKER)):
            if path:
                additional[name] = {"path": str(Path(path).resolve()),
                                    "sha256": hashlib.sha256(Path(path).read_bytes()).hexdigest()}
        (self.work / "additional-tools.json").write_text(json.dumps(additional, indent=2) + "\n")

    def invoke(self, command, *, success=True, timeout=30):
        result = self.run_process(command, cwd=self.work, env=os.environ,
                                  capture_output=True, text=True, timeout=timeout,
                                  metadata={"native_object_sha256": {str(Path(argument)): hashlib.sha256(Path(argument).read_bytes()).hexdigest()
                                            for argument in command if Path(str(argument)).is_file()}})
        if success:
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        else:
            self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        return result

    def object(self, name, source, platform="elf", common=True):
        path = self.work / (name + ".c")
        path.write_text(source)
        output = path.with_suffix(".obj" if platform == "pe" else ".o")
        compiler = WIN_CC if platform == "pe" else CC
        self.invoke([compiler, "-c", "-O2", "-fPIC", "-fcommon" if common else "-fno-common",
                     "-fno-asynchronous-unwind-tables", "-fno-unwind-tables", path, "-o", output])
        return output

    def link(self, objects, name, platform="elf", windows_host=False, success=True):
        output = self.work / (name + (".dll" if platform == "pe" else ".so"))
        prefix = [WINE, WIN_LINKER] if windows_host else [LINKER]
        if not success:
            output.write_bytes(b"previous successful output")
        self.invoke([*prefix, *objects, "--target", platform, "--shared", "-o", output], success=success)
        if not success:
            self.assertEqual(output.read_bytes(), b"previous successful output")
        return output

    def runner(self, platform):
        path = self.work / ("runner-" + platform + ".c")
        path.write_text(RUNNER)
        output = path.with_suffix(".exe" if platform == "pe" else "")
        command = [WIN_CC if platform == "pe" else CC, "-O2", path, "-o", output]
        if platform == "elf":
            command.append("-ldl")
        self.invoke(command)
        return output

    def matrix(self, platform, windows_host=False):
        first = self.object("first", FIRST, platform)
        second = self.object("second", SECOND, platform)
        initialized = self.object("initialized", "#include <stdint.h>\nint64_t count=77;\n", platform, False)
        strong_bss = self.object("strong-bss", "#include <stdint.h>\nint64_t count;\n", platform, False)
        runner = self.runner(platform)
        cases = [([first, second], 0), ([second, first], 0)]
        for override, initial in ((initialized, 77), (strong_bss, 0)):
            cases.append(([override, first, second], initial))
            cases.append(([second, first, override], initial))
        if platform == "elf":
            weak = self.object("weak", "#include <stdint.h>\n__attribute__((weak)) int64_t count=77;\n", platform)
            cases.extend([([weak, first, second], 0), ([second, first, weak], 0)])
        for index, (objects, expected) in enumerate(cases):
            with self.subTest(platform=platform, windows_host=windows_host, case=index):
                library = self.link(objects, f"combined-{index}", platform, windows_host)
                prefix = [WINE] if platform == "pe" else []
                result = self.invoke([*prefix, runner, library, str(expected)])
                self.assertIn("shared_addresses=1", result.stdout)

    def test_elf_common_size_alignment_zeroing_definition_and_weak_precedence(self):
        self.matrix("elf")

    @unittest.skipUnless(WIN_CC and WINE, "requires MinGW and Wine")
    def test_coff_common_real_c_objects_and_windows_execution(self):
        self.matrix("pe")

    @unittest.skipUnless(WIN_CC and WINE and WIN_LINKER, "requires Windows ArkLink, MinGW and Wine")
    def test_windows_host_links_common_elf_and_coff(self):
        for platform in ("elf", "pe"):
            with self.subTest(platform=platform):
                self.matrix(platform, True)

    def test_elf_common_type_size_and_zero_sized_address(self):
        native = self.object("typed", "char common[33];char empty[1];void* Empty(void){return empty;}\n")
        data = bytearray(native.read_bytes())
        symbols = elf_symbols(data)
        data[symbols["common"] + 4] = 0x15  # STB_GLOBAL | STT_COMMON
        struct.pack_into("<Q", data, symbols["empty"] + 16, 0)
        native.write_bytes(data)
        library = self.link([native], "typed-common")
        result = self.invoke(["readelf", "--wide", "--dyn-syms", library])
        self.assertRegex(result.stdout, r"\b33\s+COMMON\s+GLOBAL[^\n]*\bcommon\b")
        runner = self.work / "empty-runner.c"
        runner.write_text('#include <dlfcn.h>\nint main(int n,char**a){void*m=dlopen(a[1],2);if(!m)return 1;'
                          'void*(*f)(void)=dlsym(m,"Empty");void*p=dlsym(m,"empty");return !f||!p||f()!=p;}\n')
        binary = runner.with_suffix("")
        self.invoke([CC, runner, "-ldl", "-o", binary])
        self.invoke([binary, library])

    def test_common_pic_references_resolve_to_strong_executable_exports(self):
        first = self.object("preempt-first", FIRST)
        second = self.object("preempt-second", SECOND)
        library = self.link([first, second], "preempted-common")
        runner = self.work / "preempt-runner.c"
        runner.write_text(RUNNER.replace("count_fn count=", "count_fn read_count=").replace("||!count||", "||!read_count||").replace("count()", "read_count()")
                          .replace("int main(int argc", "int64_t count=77;__attribute__((aligned(32))) unsigned char cells[257];\nint main(int argc")
                          .replace("if(a()!=b()", "if(a()!=(uintptr_t)cells||ca()!=(uintptr_t)&count||a()!=b()"))
        binary = runner.with_suffix("")
        self.invoke([CC, "-Wl,--export-dynamic", runner, "-ldl", "-o", binary])
        self.invoke([binary, library, "77"])

    def test_local_common_does_not_merge_and_explicit_alignment_is_retained(self):
        first = self.object("local-first", FIRST)
        second = self.object("local-second", SECOND)
        for native in (first, second):
            native.write_bytes(localize_elf_common(bytearray(native.read_bytes()), "cells"))
        library = self.link([first, second], "local-common")
        source = RUNNER.replace("a()!=b()", "a()==b()").replace("if(!check())return 95;", "if(check()||*((unsigned char*)a()+3)!=42)return 95;")
        path = self.work / "local-runner.c"
        path.write_text(source)
        runner = path.with_suffix("")
        self.invoke([CC, path, "-ldl", "-o", runner])
        self.invoke([runner, library, "0"])
        for platform in ("elf", "pe") if WIN_CC else ("elf",):
            aligned = self.object("aligned-" + platform, "__attribute__((aligned(64))) char value[3];void* Address(void){return value;}\n", platform)
            library = self.link([aligned], "aligned-library-" + platform, platform)
            # Inspect the real output symbol's address independently of C ABI.
            if platform == "elf":
                result = self.invoke(["readelf", "--wide", "--dyn-syms", library])
                row = next(line for line in result.stdout.splitlines() if line.split()[-1:] == ["value"])
                self.assertEqual(int(row.split()[1], 16) % 64, 0)
            elif WINE:
                runner_path = self.work / "aligned-runner.c"
                runner_path.write_text('#include <windows.h>\n#include <stdint.h>\nint main(int n,char**a){HMODULE m=LoadLibraryA(a[1]);'
                                       'void*(*f)(void)=(void*(*)(void))GetProcAddress(m,"Address");return !f||((uintptr_t)f()&63);}\n')
                binary = runner_path.with_suffix(".exe")
                self.invoke([WIN_CC, runner_path, "-o", binary])
                self.invoke([WINE, binary, library])

    def test_kairote_executable_calls_c_common_objects_at_all_optimization_levels(self):
        source = self.work / "consumer.krt"
        source.write_text('''extern "C" int64 AddressA();extern "C" int64 AddressB();
extern "C" int64 CountAddressA();extern "C" int64 CountAddressB();
extern "C" int64 CountA();extern "C" void SetA();extern "C" int32 CheckZeroB();
extern "C" int32 CheckB();extern "C" void SetTailB();extern "C" int32 TailB();
int32 main(){if(AddressA()!=AddressB()||CountAddressA()!=CountAddressB()){return 1;}
if((AddressA()&31)!=0||CountA()!=0||CheckZeroB()!=1){return 2;}
SetA();if(CheckB()!=1){return 3;}SetTailB();return TailB()==73?0:4;}\n''')
        platforms = [("elf", "linux-x64")]
        if WIN_CC and WINE:
            platforms.append(("pe", "windows-x64"))
        for platform, target in platforms:
            first = self.object("static-first-" + platform, FIRST, platform)
            second = self.object("static-second-" + platform, SECOND, platform)
            for level in range(4):
                with self.subTest(platform=platform, optimization=level):
                    output = self.work / (f"consumer-{platform}-{level}" + (".exe" if platform == "pe" else ""))
                    self.invoke([COMPILER, source, first, second, "--platform", target, f"-O{level}",
                                 "--linker", LINKER, "-o", output], timeout=60)
                    self.invoke([*([WINE] if platform == "pe" else []), output])

    def test_invalid_common_and_duplicate_strong_definitions_preserve_output(self):
        platforms = ["elf"] + (["pe"] if WIN_CC else [])
        for platform in platforms:
            original = self.object("malformed-" + platform, FIRST, platform)
            base = original.read_bytes()
            offsets = elf_symbols(base) if platform == "elf" else coff_symbols(base)
            cases = ["layout-overflow", "function"]
            cases.extend(["alignment", "size"] if platform == "elf" else ["storage", "directive-exponent", "directive-unknown"])
            for case in cases:
                with self.subTest(platform=platform, malformed=case):
                    data = bytearray(base)
                    position = offsets["cells"]
                    if platform == "elf":
                        if case == "alignment": struct.pack_into("<Q", data, position + 8, 3)
                        if case == "size": struct.pack_into("<Q", data, position + 16, 1 << 32)
                        if case == "function": data[position + 4] = 0x12
                        if case == "layout-overflow":
                            for name in ("cells", "count"): struct.pack_into("<Q", data, offsets[name] + 16, 0xfffffff0)
                    else:
                        if case == "function": struct.pack_into("<H", data, position + 14, 0x20)
                        if case == "storage": data[position + 16] = 3
                        if case == "layout-overflow":
                            for name in ("cells", "count"): struct.pack_into("<I", data, offsets[name] + 8, 0xfffffff0)
                        if case == "directive-exponent": data = data.replace(b'"count",3', b'"count",x')
                        if case == "directive-unknown": data = data.replace(b'-aligncomm:', b'-aliencomm:')
                    malformed = self.work / (platform + "-" + case + original.suffix)
                    self.assertNotEqual(bytes(data), base)
                    malformed.write_bytes(data)
                    self.link([malformed], "rejected-" + platform + "-" + case, platform, success=False)
            strong_a = self.object("strong-a-" + platform, "int collision=1;\n", platform, False)
            strong_b = self.object("strong-b-" + platform, "int collision=2;\n", platform, False)
            for index, inputs in enumerate(([strong_a, strong_b], [strong_b, strong_a])):
                self.link(inputs, f"duplicate-{platform}-{index}", platform, success=False)


if __name__ == "__main__":
    unittest.main()
