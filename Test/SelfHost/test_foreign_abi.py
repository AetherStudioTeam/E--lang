"""Compile the actual platform classifier and assert both calling conventions."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
COMPILER = Path(os.environ.get("SELFHOST_COMPILER", ROOT / "build/selfhost/stage2/program")).resolve()
LINKER = Path(os.environ.get("ARKLINK", ROOT / "build/ArkLink/ArkLink")).resolve()

STUB_TYPES = """
class KrtAstNode {
public bool native_ref;public int32 native_pointer_depth;public int32 native_stride;
public bool native_void_pointer;public KrtAstNode native_function_pointer;public bool native_string;
public bool native_array;public bool native_nullable;public int32 native_fixed_length;
public int32 native_storage_size;public int32 native_alignment;public KrtAstNode native_type;
public int32 value;public KrtAstNode body;public bool native_static;public int32 native_offset;
public KrtAstNode next;public int32 native_float;public int32 native_width;
}
bool KrtNativeVoidValue(KrtAstNode type){return type.native_width==0&&type.native_type==null&&!type.native_ref;}
bool KrtNativeWideKind(KrtAstNode type){return type.native_width==16;}
KrtAstNode KrtNativeArrayElement(KrtAstNode type){return type.body;}
"""


@unittest.skipUnless(COMPILER.is_file() and LINKER.is_file(), "build the native compiler and ArkLink first")
class ForeignAbiTests(unittest.TestCase):
    def test_sysv_and_windows_register_stack_sret_and_variadic_plans(self):
        with tempfile.TemporaryDirectory(prefix="kairote-foreign-abi-") as directory:
            work = Path(directory)
            source = work / "classifier.krt"
            source.write_text(STUB_TYPES + '\nimport "' + str(ROOT / "SelfHost/Compiler/Backend/Kro/ForeignAbi.krt") + '";\n' + """
int32 main(){
    KrtForeignShape integer=KrtForeignScalar(1,8,8);
    KrtForeignShape floating=KrtForeignScalar(2,8,8);
    KrtForeignShape pair=KrtForeignScalar(3,16,8);
    KrtForeignAddField(pair,0,floating);KrtForeignAddField(pair,8,integer);
    KrtForeignShape nothing=KrtForeignScalar(0,0,1);
    KrtForeignShape[] args=new KrtForeignShape[8];int32 i=0;
    while(i<6){args[i++]=integer;}args[6]=pair;args[7]=floating;
    KrtForeignCallPlan sysv=KrtForeignPlan(args,8,pair,KrtForeignAbi.SystemV,false,8);
    if(!sysv.ok||sysv.parameters[6].first_location!=KrtForeignLocation.Stack||sysv.parameters[7].first_register!=0){return 1;}
    if(sysv.result.first_location!=KrtForeignLocation.Xmm||sysv.result.first_register!=0||sysv.result.second_location!=KrtForeignLocation.Gpr||sysv.result.second_register!=0){return 2;}
    KrtForeignShape[] winargs=new KrtForeignShape[5];winargs[0]=floating;winargs[1]=pair;winargs[2]=integer;winargs[3]=floating;winargs[4]=integer;
    KrtForeignCallPlan windows=KrtForeignPlan(winargs,5,pair,KrtForeignAbi.Windows,false,5);
    if(!windows.ok||!windows.hidden_result||windows.shadow_size!=32||windows.parameters[0].first_register!=1){return 3;}
    if(windows.parameters[1].first_location!=KrtForeignLocation.IndirectGpr||windows.parameters[1].copy_offset<48||(windows.parameters[1].copy_offset&15)!=0){return 4;}
    if(windows.parameters[3].first_location!=KrtForeignLocation.Stack||windows.parameters[3].stack_offset!=32){return 5;}
    KrtForeignShape unaligned=KrtForeignScalar(3,16,1);KrtForeignAddField(unaligned,1,floating);
    if(KrtForeignClassify(unaligned,KrtForeignAbi.SystemV,false).first!=KrtForeignClass.Memory){return 6;}
    KrtForeignShape[] varargs=new KrtForeignShape[1];varargs[0]=floating;
    KrtForeignCallPlan variadic=KrtForeignPlan(varargs,1,nothing,KrtForeignAbi.Windows,true,0);
    if(!variadic.ok||!variadic.parameters[0].duplicate_float){return 7;}
    varargs[0]=KrtForeignScalar(2,4,4);
    if(KrtForeignPlan(varargs,1,nothing,KrtForeignAbi.SystemV,true,0).ok){return 8;}
    KrtForeignShape wide=KrtForeignScalar(1,16,16);varargs[0]=wide;
    KrtForeignCallPlan wideplan=KrtForeignPlan(varargs,1,wide,KrtForeignAbi.SystemV,false,1);
    if(!wideplan.ok||wideplan.parameters[0].second_register!=1||wideplan.result.second_register!=1){return 9;}
    return 0;
}
""")
            program = work / "program"
            object_path = work / "classifier.kro"
            result = subprocess.run([str(COMPILER), str(source), "-c", "-o", str(object_path)],
                                    capture_output=True, text=True, timeout=45, cwd=ROOT)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            linked = subprocess.run([str(LINKER), str(object_path), "--target", "elf", "-o", str(program)],
                                    capture_output=True, text=True, timeout=15, cwd=ROOT)
            self.assertEqual(linked.returncode, 0, linked.stdout + linked.stderr)
            program.chmod(0o755)
            executed = subprocess.run([str(program)], capture_output=True, timeout=10)
            self.assertEqual(executed.returncode, 0, executed.stderr)


if __name__ == "__main__":
    unittest.main()
