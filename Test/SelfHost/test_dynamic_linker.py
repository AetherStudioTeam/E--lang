"""Run generated shared images through the system loader, not just readelf."""
import ctypes
from _ctypes import dlclose
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
LINKER = Path(os.environ.get("KRT_SELFHOST_ARKLINK", os.environ.get("ARKLINK", ROOT / "build/ArkLink/ArkLink"))).resolve()
CC = shutil.which("cc")


@unittest.skipUnless(sys.platform.startswith("linux") and LINKER.is_file() and CC,
                     "requires Linux, ArkLink and a host C compiler")
class DynamicLinkerTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory(prefix="kairote-shared-")
        self.work = Path(self.directory.name)
        self.addCleanup(self.directory.cleanup)

    def object(self, name, source, pic=False):
        path = self.work / (name + ".c")
        path.write_text(source)
        output = path.with_suffix(".o")
        result = subprocess.run([CC, "-c", "-O2", "-fno-pic", "-fno-pie", "-fno-stack-protector",
                                 "-fno-asynchronous-unwind-tables", *( ["-fPIC"] if pic else []), str(path), "-o", str(output)],
                                capture_output=True, text=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stderr)
        return output

    def test_pic_global_and_function_pointer_got_relocations(self):
        source = self.object("pic", """
#include <stdlib.h>
long counter = 10;
long (*callback)(long) = labs;
long* address(void) { return &counter; }
long evaluate(long input) { counter += 1; return callback(input) + counter; }
""", pic=True)
        output = self.link([source], self.work / "pic.so", "--shared", "--import", "libc.so.6:labs")
        library = ctypes.CDLL(str(output))
        self.addCleanup(dlclose, library._handle)
        library.address.restype = ctypes.POINTER(ctypes.c_long)
        self.assertEqual(library.address().contents.value, 10)
        library.evaluate.argtypes = [ctypes.c_long]
        library.evaluate.restype = ctypes.c_long
        self.assertEqual(library.evaluate(-31), 42)
        self.assertEqual(library.address().contents.value, 11)

    def link(self, inputs, output, *options):
        result = subprocess.run([str(LINKER), *map(str, inputs), "--target", "elf", *options, "-o", str(output)],
                                capture_output=True, text=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return output

    def test_shared_scalar_float_struct_and_mutable_data_exports(self):
        source = self.object("exports", """
long counter = 17;
long add(long a, long b) { counter += 1; return a + b + counter; }
double scale(double value) { return value * 2.5; }
struct Pair { double x; long y; };
struct Pair adjust(struct Pair value) { value.x += 1.25; value.y += 9; return value; }
""")
        output = self.link([source], self.work / "exports.so", "--shared")
        image = output.read_bytes()
        self.assertEqual(struct.unpack_from("<H", image, 16)[0], 3)
        self.assertEqual(struct.unpack_from("<Q", image, 24)[0], 0)
        library = ctypes.CDLL(str(output))
        self.addCleanup(dlclose, library._handle)
        library.add.argtypes = [ctypes.c_long, ctypes.c_long]
        library.add.restype = ctypes.c_long
        self.assertEqual(library.add(2, 3), 23)
        self.assertEqual(ctypes.c_long.in_dll(library, "counter").value, 18)
        library.scale.argtypes = [ctypes.c_double]
        library.scale.restype = ctypes.c_double
        self.assertEqual(library.scale(4.0), 10.0)
        class Pair(ctypes.Structure):
            _fields_ = [("x", ctypes.c_double), ("y", ctypes.c_long)]
        library.adjust.argtypes = [Pair]
        library.adjust.restype = Pair
        value = library.adjust(Pair(2.0, 7))
        self.assertEqual((value.x, value.y), (3.25, 16))

    def test_shared_internal_absolute_relocations_preserve_load_bias(self):
        source = self.object("pointers", """
long value = 41;
long* address = &value;
long read_value(void) { return *address; }
""")
        output = self.link([source], self.work / "pointers.so", "--shared")
        library = ctypes.CDLL(str(output))
        self.addCleanup(dlclose, library._handle)
        library.read_value.restype = ctypes.c_long
        self.assertEqual(library.read_value(), 41)
        ctypes.c_long.in_dll(library, "value").value = 57
        self.assertEqual(library.read_value(), 57)

    def test_imported_calls_repeated_sites_and_absolute_function_pointer(self):
        source = self.object("imports", """
extern long labs(long);
long (*callback)(long) = labs;
long call_external(long a) { return labs(a) + labs(a - 1) + callback(a - 2); }
""")
        output = self.link([source], self.work / "imports.so", "--shared", "--import", "libc.so.6:labs")
        library = ctypes.CDLL(str(output))
        self.addCleanup(dlclose, library._handle)
        library.call_external.argtypes = [ctypes.c_long]
        library.call_external.restype = ctypes.c_long
        self.assertEqual(library.call_external(-10), 33)

    def test_shared_multiple_input_orders(self):
        first = self.object("first", "long base = 8; long get(void) { return base; }")
        second = self.object("second", "extern long get(void); long next(void) { return get() + 1; }")
        for order, inputs in enumerate(([first, second], [second, first])):
            with self.subTest(order=order):
                output = self.link(inputs, self.work / f"order-{order}.so", "--shared")
                library = ctypes.CDLL(str(output))
                self.addCleanup(dlclose, library._handle)
                library.next.restype = ctypes.c_long
                self.assertEqual(library.next(), 9)

    def test_dynamic_executable_real_system_loader(self):
        source = self.object("executable", """
extern long labs(long);
void _start(void) {
    long code = labs(-17) == 17 ? 0 : 1;
    __asm__ volatile("mov $60, %%rax; mov %0, %%rdi; syscall" : : "r"(code) : "rax", "rdi");
    __builtin_unreachable();
}
""")
        output = self.link([source], self.work / "executable", "--import", "libc.so.6:labs")
        output.chmod(0o755)
        result = subprocess.run([str(output)], capture_output=True, timeout=5)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_invalid_options_and_failed_link_preserve_previous_output(self):
        source = self.object("invalid", "extern long missing(void); long run(void) { return missing(); }")
        output = self.work / "sentinel.so"
        output.write_bytes(b"previous-output")
        for options in (["--shared"], ["--shared", "--import", "invalid"], ["--unknown"]):
            result = subprocess.run([str(LINKER), str(source), "--target", "elf", *options, "-o", str(output)],
                                    capture_output=True, timeout=10)
            self.assertNotEqual(result.returncode, 0)
            self.assertEqual(output.read_bytes(), b"previous-output")

    def test_pe_shared_header_and_exports_are_real_dll(self):
        source = self.object("dll", "long add(long a,long b) { return a+b; }")
        output = self.work / "library.dll"
        result = subprocess.run([str(LINKER), str(source), "--target", "pe", "--shared", "-o", str(output)],
                                capture_output=True, timeout=15)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        data = output.read_bytes()
        pe = struct.unpack_from("<I", data, 0x3c)[0]
        self.assertEqual(data[pe:pe + 4], b"PE\0\0")
        self.assertTrue(struct.unpack_from("<H", data, pe + 22)[0] & 0x2000)
        export_rva, export_size = struct.unpack_from("<II", data, pe + 24 + 112)
        self.assertGreater(export_rva, 0)
        self.assertGreater(export_size, 0)


if __name__ == "__main__":
    unittest.main()
