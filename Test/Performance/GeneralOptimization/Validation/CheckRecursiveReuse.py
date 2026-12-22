"""Entry-point tests for non-speculative recursive value reuse."""
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[4]
COMPILER = Path(os.environ.get("KRTC", ROOT / "Re.KrtC/build/KrtC")).resolve()


def execute(source, with_ir=False):
    with tempfile.TemporaryDirectory(prefix="krt-middle-loops-") as folder:
        folder = Path(folder)
        code = folder / "Program.krt"
        code.write_text(source)
        ir = ""
        for level in (1, 2, 3):
            args = [COMPILER, f"-O{level}", code]
            binary = folder / f"Program{level}"
            subprocess.run([*args, "-o", binary], cwd=folder, capture_output=True, check=True, timeout=60)
            subprocess.run([binary], cwd=folder, capture_output=True, check=True, timeout=10)
            if with_ir and level == 2:
                output = folder / "Program.ir"
                subprocess.run([*args, "target", "ir", "-o", output], cwd=folder,
                               capture_output=True, check=True, timeout=60)
                ir = output.read_text()
        return ir


def body(ir, name):
    match = re.search(rf"^function _ZN{len(name)}{name}E[^\n]*\n(.*?)(?=^function |\Z)", ir, re.M | re.S)
    if not match:
        raise AssertionError(name)
    return match[1]


class RecursiveReuseTests(unittest.TestCase):
    def test_only_equal_memory_free_self_calls(self):
        source = """
static int32 writes=0;
int32 Same(int32 depth, int32 v) {
    if (depth <= 0) { return v; }
    return Same(depth-1,v+3)+Same(depth-1,v+3);
}
int32 Other(int32 depth, int32 v) {
    if (depth <= 0) { return v; }
    return Other(depth-1,v+3)+Other(depth-1,v+7);
}
int32 Effects(int32 depth) {
    if(depth <= 0){ writes++; return writes; }
    return Effects(depth-1)+Effects(depth-1);
}
int32 main(){
    if(Same(12,-5)!=126976 || Same(0,-5)!=-5 || Other(3,-3)!=96) { return 1; }
    if(Effects(3)!=36 || writes!=8) { return 2; }
    return 0;
}
"""
        ir = execute(source, True)
        for name, expected in (("Same", 1), ("Other", 2), ("Effects", 2)):
            self.assertEqual(body(ir, name).count(f"call _ZN{len(name)}{name}E"), expected)


    def test_narrow_and_wide_wrap(self):
        for width in (2, 6, 30, 62, 66, 126, 128):
            for signed in (False, True):
                kind = ("int" if signed else "uint") + str(width)
                value = (1 << (width - 1)) - 1
                expected = value * 8 % (1 << width)
                if signed and expected >= 1 << (width - 1):
                    expected -= 1 << width
                code = f"""
{kind} Walk(int32 depth, {kind} seed) {{
  if(depth<=0){{return seed;}}
  return Walk(depth-1,seed)+Walk(depth-1,seed);
}}
int32 main(){{return Walk(3,({kind}){value})==({kind}){expected} ? 0 : 1;}}
"""
                with self.subTest(kind=kind):
                    ir = execute(code, True)
                    self.assertEqual(body(ir, "Walk").count("call _ZN4WalkE"), 1)

    def test_no_reuse_across_effects_or_arms(self):
        source = """
static int64 effects=0;
int64 Tick(int64 x) { effects++; return x+effects; }
int64 Invoke(int32 d, int64 x) {
    if(d==0) {return Tick(x);}
    return Invoke(d-1,x)+Invoke(d-1,x);
}
int32 Point(int32 d, ref int32 x) {
    if(d==0){x++; return x;}
    return Point(d-1,ref x)+Point(d-1,ref x);
}
int32 Branch(int32 d, int32 side) {
    if(d<=0){return side;}
    if(side==0){return 1+Branch(d-1,side);}
    return 2+Branch(d-1,side);
}
int32 main(){
    int32 x=4;
    if(Invoke(2,1)!=14 || effects!=4){ return 1; }
    if(Point(2,ref x)!=26 || x!=8){ return 2; }
    return Branch(17,0)==17 && Branch(17,1)==35 ? 0 : 3;
}
"""
        ir = execute(source, True)
        for name in ("Invoke", "Point", "Branch"):
            self.assertEqual(body(ir, name).count(f"call _ZN{len(name)}{name}E"), 2)

    def test_first_trap_not_removed(self):
        import resource
        import signal

        def no_core():
            resource.setrlimit(resource.RLIMIT_CORE, (0, 0))

        source = """
int32 Checked(int32 depth,int32 denominator){
    if(depth==0){ return 35/denominator; }
    return Checked(depth-1,denominator)-Checked(depth-1,denominator);
}
int32 main(){ return Checked(3,0); }
"""
        with tempfile.TemporaryDirectory(prefix="krt-middle-trap-") as folder:
            folder = Path(folder)
            code, binary = folder / "Trap.krt", folder / "Trap"
            code.write_text(source)
            for level in (1,2):
                subprocess.run([COMPILER, f"-O{level}", code, "-o", binary], cwd=folder,
                               capture_output=True, check=True, timeout=60)
                result = subprocess.run([binary], cwd=folder, capture_output=True, preexec_fn=no_core, timeout=5)
                self.assertEqual(result.returncode, -signal.SIGFPE)


if __name__ == "__main__":
    unittest.main()
