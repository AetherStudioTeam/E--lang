"""The executable embeds the same runtime sources as the reviewable files."""
import unittest

from SelfHost.Runtime.Embed import PLATFORM, SOURCES, render
from Test.SelfHost.test_native_optimizer import COMPILER, NativeCompilerFixture


class EmbeddedRuntimeTests(unittest.TestCase):
    def test_embedded_strings_match_their_sources(self):
        for module, parts in SOURCES.items():
            with self.subTest(module=module):
                actual, expected = render(PLATFORM / f"{module}.krt", parts)
                self.assertTrue(actual == expected, "run python3 SelfHost/Runtime/Embed.py --write")


class AllocationTests(NativeCompilerFixture):
    def test_file_backing_preserves_output_and_never_opens_existing_files(self):
        source = self.work / "heap.krt"
        source.write_text("int32 main(){var p=(40,2);return p.0+p.1;}")
        regular = self.work / "regular.kro"
        backed = self.work / "backed.kro"
        scratch = self.work / "temporary slabs"
        self.command(source, "-c", "-o", regular)
        self.env["KAIROTE_HEAP_FILE"] = str(scratch)
        self.command(source, "-c", "-o", backed)
        self.assertEqual(regular.read_bytes(), backed.read_bytes())
        self.assertFalse(scratch.exists())
        scratch.write_bytes(b"keep")
        backed.write_bytes(b"previous")
        result = self.run_process([COMPILER, source, "-c", "-o", backed], cwd=self.work,
                                  env=self.env, capture_output=True, timeout=20)
        self.assertEqual(result.returncode, 1)
        self.assertIn(b"E_HEAP", result.stdout + result.stderr)
        self.assertEqual(scratch.read_bytes(), b"keep")
        self.assertEqual(backed.read_bytes(), b"previous")

    def test_size_classes_alignment_partial_tails_and_reuse(self):
        self.execute('''
class Chunk{public byte[] payload;}
int32 main(){
    int32[] sizes=[0,1,16,17,33,111,112,113,239,240,241,305,496,1008,1341,2017,
                   4079,4080,4081,4096,5104,5105,32751,32752,32753];
    for(int32 round=0;round<2;round++){
        for(int32 s=0;s<sizes.Length;s++){
            int32 size=sizes[s];
            int32 n=65536/(size+16)+4;
            Chunk[] values=new Chunk[n];
            for(int32 i=0;i<n;i++){
                Chunk block=new Chunk();
                if(block==null||block.payload!=null){return 1;}
                byte[] data=new byte[size];
                if(data==null||data.Length!=size){return 2;}
                unsafe(using krt.mem;){if(((int64)data&15)!=0){return 3;}}
                if(size>0){
                    if(data[0]!=0||data[size-1]!=0){return 4;}
                    data[0]=1;data[size-1]=(byte)(i+3);
                }
                block.payload=data;values[i]=block;
            }
            for(int32 j=n-1;j>=0;j--){
                Chunk block=values[j];
                if(block.payload.Length!=size){return 5;}
                if(size>0&&block.payload[size-1]!=(byte)(j+3)){return 6;}
                delete block.payload;delete block;
            }
            delete values;
        }
    }
    delete sizes;return 0;
}
''')
