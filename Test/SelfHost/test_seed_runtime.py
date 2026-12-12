"""Exercise the runtime paths used when the C compiler builds Stage 1."""
from pathlib import Path
import subprocess
import tempfile
import unittest

from Test.SelfHost.Bootstrap import KRTC, seed_source_bundle


@unittest.skipUnless(KRTC.is_file(), "build the seed compiler first")
class SeedRuntimeTests(unittest.TestCase):
    def check_program(self, source, *, allocator=False):
        with tempfile.TemporaryDirectory(prefix="kairote-seed-runtime-") as directory:
            work = Path(directory)
            code = work / "test.krt"
            code.write_text(source)
            if allocator:
                code.write_text(seed_source_bundle([code]))
            program = work / "test"
            for level in range(4):
                with self.subTest(level=level):
                    compiled = subprocess.run([KRTC, f"-O{level}", code, "output", program], cwd=work,
                                              capture_output=True, text=True, timeout=45)
                    self.assertEqual(compiled.returncode, 0, compiled.stdout + compiled.stderr)
                    result = subprocess.run([program], cwd=work, capture_output=True, timeout=15)
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_nullable_local_is_cleared_on_every_loop_iteration(self):
        self.check_program('''
int main(){unsafe(using krt.mem;){
    int n=42;
    for(int i=0;i<4;i++){
        var p:int*?;
        if(p!=null){return 1;}
        p=&n;
        if(p is int* hit){if(*hit!=42){return 2;}}else{return 3;}
    }
    return 0;
}}
''')

    def test_return_and_loop_exits_run_only_their_pending_finally_blocks(self):
        self.check_program('''
int32 Snapshot(ref int32 n){
    try{try{return n;}finally{n+=20;}}finally{n+=18;}
}
int32 main(){
    int32 n=2;int32 result=Snapshot(ref n);
    if(n!=40||result!=2){return 1;}
    int32 i=0;n=0;
    try{
        while(i<30){i++;try{if(i<20){continue;}break;}finally{n+=2;}}
        if(n!=40){return 2;}
    }finally{n+=2;}
    if(n!=42){return 3;}
    i=0;while(i<20000){try{i++;}finally{n++;}}
    return n==20042?0:4;
}
''')

    def test_rethrow_preserves_exception_and_cleans_up_once(self):
        self.check_program('''
int32 Save(ref int32 n){
    try{return 17;}finally{try{throw 25;}catch(int32 x){n=x;}}
}
int32 main(){
    int32 n=1;
    try{
        try{throw 39;}catch(int32 x){throw;}finally{n+=2;}
    }catch(int32 value){n+=value;}
    if(n!=42){return 1;}
    n=0;int32 result=Save(ref n);
    return result==17&&n==25?0:2;
}
''')

    def test_slab_boundaries_zero_fill_reuse_and_large_mapping(self):
        self.check_program('''
class Cell {public int64 value;public Cell next;public byte[] data;}
int32 main(){
    int32[] sizes=[0,1,16,17,33,65,111,112,113,1341,2017,4079,4080,4081,100003];
    Cell[] cells=new Cell[100];
    for(int32 s=0;s<sizes.Length;s++){
        int32 size=sizes[s];
        for(int32 round=0;round<2;round++){
            for(int32 i=0;i<cells.Length;i++){
                Cell value=new Cell();
                if(value==null||value.value!=0||value.next!=null||value.data!=null){return 1;}
                value.value=i;value.next=value;value.data=new byte[size];
                if(value.data==null||value.data.Length!=size){return 2;}
                if(size>0){
                    if(value.data[0]!=0||value.data[size-1]!=0){return 3;}
                    value.data[0]=1;value.data[size-1]=(byte)(i+3);
                }
                cells[i]=value;
            }
            for(int32 j=0;j<cells.Length;j++){
                Cell current=cells[j];
                if(current.next!=current||current.value!=j){return 4;}
                if(size>0&&current.data[size-1]!=j+3){return 5;}
                delete current.data;delete current;
            }
        }
    }
    delete cells;delete sizes;return 0;
}
''', allocator=True)
