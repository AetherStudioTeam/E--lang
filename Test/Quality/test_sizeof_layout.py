"""Regression tests for sizeof layout resolution (W1 item 75)."""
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


class SizeofLayoutTests(unittest.TestCase):
    def check_program(self, source, expected_exit=0, error=None):
        if not COMPILER.is_file():
            self.skipTest(f"KrtC compiler not found at {COMPILER}")
        with tempfile.TemporaryDirectory(prefix="kairote-sizeof-") as directory:
            work = Path(directory)
            libs = work / "libs"
            if not libs.exists() and (ROOT / "libs").is_dir():
                libs.symlink_to(ROOT / "libs")
            source_path = work / "Main.krt"
            binary = work / "Main"
            source_path.write_text(source)
            result = subprocess.run([str(COMPILER), str(source_path), "output", str(binary)], cwd=work,
                                    capture_output=True, text=True, timeout=60)
            output = result.stdout + result.stderr
            self.assertNotIn("[KrtMemoryError]", output, output + source)
            self.assertNotIn("AddressSanitizer", output, output + source)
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

    def test_struct_and_generic_layouts(self):
        self.check_program("""
struct Small{byte tag;int32 number;uint16 end;}
struct Outer{byte tag;Small inner;int64 last;}
struct Wide{byte tag;uint128 number;byte end;}
struct Empty{}
struct Box<T>{byte tag;T value;}
struct Pair{int64 x;int64 y;}
struct SockAddrIn{uint16 family;uint16 port;uint32 address;byte zero[8];}
struct SocketTimeout{int64 seconds;int64 microseconds;}
int32 main(){
    if(sizeof(Small)!=12){return 1;}
    if(sizeof(Outer)!=24){return 2;}
    if(sizeof(Wide)!=48){return 3;}
    if(sizeof(Empty)!=1){return 4;}
    if(sizeof(Box<byte>)!=2){return 5;}
    if(sizeof(Box<int64>)!=16){return 6;}
    if(sizeof(Box<Pair>)!=24){return 7;}
    if(sizeof(SockAddrIn)!=16){return 8;}
    if(sizeof(SocketTimeout)!=16){return 9;}
    return 0;
}
""")

    def test_basic_pointer_array_and_function_sizes(self):
        self.check_program("""
struct Small{byte tag;int32 number;uint16 end;}
int32 main(){
    if(sizeof(byte)!=1 || sizeof(bool)!=1 || sizeof(char)!=1){return 1;}
    if(sizeof(int16)!=2 || sizeof(uint16)!=2){return 2;}
    if(sizeof(int32)!=4 || sizeof(uint32)!=4 || sizeof(float32)!=4){return 3;}
    if(sizeof(int64)!=8 || sizeof(uint64)!=8 || sizeof(float64)!=8){return 4;}
    if(sizeof(int128)!=16 || sizeof(uint128)!=16){return 5;}
    if(sizeof(int2)!=1 || sizeof(int8)!=1 || sizeof(int16)!=2 || sizeof(int32)!=4 || sizeof(int64)!=8 ||
       sizeof(int128)!=16){return 6;}
    if(sizeof(int32*)!=8 || sizeof(int32**)!=8 || sizeof(Small*)!=8){return 7;}
    if(sizeof(int32[])!=8 || sizeof(string)!=8 || sizeof(object)!=8){return 8;}
    if(sizeof(fn(int32)->int32)!=8 || sizeof(fn()->int32[])!=8){return 9;}
    if(sizeof(delegate int32(int32))!=8){return 10;}
    if(sizeof((byte,int64,byte))!=24){return 11;}
    return 0;
}
""")

    def test_nested_fixed_array_and_generic_fields(self):
        self.check_program("""
struct Small{byte tag;int32 number;uint16 end;}
struct Outer{byte tag;Small inner;int64 last;}
struct Atom{uint16 a;byte b;}
struct Header{uint16 family;uint16 port;uint32 address;byte zero[8];}
struct Packet{byte tag;Header entries[4];uint16 tail;}
struct Native{Atom atoms[3];byte bytes[5];}
struct Box<T>{byte tag;T value;}
struct WithBox{byte tag;Box<byte> inner;}
struct WithBoxSmall{byte tag;Box<Small> inner;}
struct WithBoxWide{byte tag;Box<Wide> inner;}
struct WithBoxEmpty{byte tag;Box<Empty> inner;}
struct WithBoxPair{byte tag;Box<Pair> inner;}
struct Pair{int64 x;int64 y;}
struct Wide{byte tag;uint128 number;byte end;}
struct Empty{}
struct WithDyn{byte tag;int32[] values;}
struct WithStr{byte tag;string text;}
struct WithObj{byte tag;object obj;}
struct WithFixedWide{byte tag;uint128 wide[2];}
struct WithFixedStruct{byte tag;Small items[2];}
struct WithFixedStr{byte tag;string strings[2];}
struct WithBoxNested{byte tag;Box<Box<byte>> inner;}
class Ref{int32 value;}
struct WithRef{byte tag;Ref reference;}
int32 main(){
    if(sizeof(Outer)!=24){return 1;}
    if(sizeof(Packet)!=72){return 2;}
    if(sizeof(Native)!=18){return 3;}
    if(sizeof(WithBox)!=3){return 4;}
    if(sizeof(WithBoxSmall)!=20){return 5;}
    if(sizeof(WithBoxWide)!=80){return 6;}
    if(sizeof(WithBoxEmpty)!=3){return 7;}
    if(sizeof(WithBoxPair)!=32){return 8;}
    if(sizeof(WithDyn)!=16 || sizeof(WithStr)!=16 || sizeof(WithObj)!=16){return 9;}
    if(sizeof(WithFixedWide)!=48 || sizeof(WithFixedStruct)!=28 || sizeof(WithFixedStr)!=24){return 10;}
    if(sizeof(WithBoxNested)!=4){return 11;}
    if(sizeof(Ref)!=8 || sizeof(WithRef)!=16){return 12;}
    return 0;
}
""")

    def test_generic_struct_method_sizeof_type_parameter(self):
        self.check_program("""
struct Box<T>{byte tag;T value;int32 Size(){return sizeof(T);}}
struct Small{byte tag;int32 number;uint16 end;}
int32 main(){
    Box<byte> b=new Box<byte>();
    Box<Small> s=new Box<Small>();
    if(b.Size()!=1){return 1;}
    if(s.Size()!=12){return 2;}
    if(sizeof(Box<byte>)!=2 || sizeof(Box<Small>)!=16){return 3;}
    return 0;
}
""")

    def test_sizeof_in_const_and_fixed_array_size(self):
        self.check_program("""
struct Small{byte tag;int32 number;uint16 end;}
const int32 N = sizeof(Small);
struct Buf{byte data[N];}
int32 main(){
    if(N!=12){return 1;}
    if(sizeof(Buf)!=12){return 2;}
    byte buf[sizeof(Small)];
    if(buf.Length!=12){return 3;}
    return 0;
}
""")

    def test_class_reference_and_enum_sizes(self):
        self.check_program("""
class Pair{public int32 x;public int32 y;}
class Box<T>{byte tag;T value;}
struct Holder{byte tag;Box<byte> inner;}
enum Color{Red,Green,Blue}
struct WithEnum{byte tag;Color color;}
int32 main(){
    if(sizeof(Pair)!=8){return 1;}
    if(sizeof(Box<byte>)!=8 || sizeof(Holder)!=16){return 2;}
    if(sizeof(Color)!=4){return 3;}
    if(sizeof(WithEnum)!=8){return 4;}
    return 0;
}
""")

    def test_unknown_and_cyclic_sizeof_types_are_rejected(self):
        self.check_program("int32 main(){return sizeof(NoSuchType);}", error="Cannot determine sizeof type")
        self.check_program("struct A{B b;}struct B{A a;}int32 main(){return sizeof(A);}",
                           error="Cannot determine sizeof type")


if __name__ == "__main__":
    unittest.main()
