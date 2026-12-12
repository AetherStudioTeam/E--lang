"""Sized local declarators own element bytes, including real ABI buffers."""
import subprocess

from Test.SelfHost.test_native_optimizer import COMPILER, LINKER, NativeCompilerFixture
from Test.SelfHost import test_language_completion as language_completion
from Test.SelfHost import test_native_ssa as native_ssa


class LocalFixedArrayTests(NativeCompilerFixture):
    execute_targets = language_completion.LanguageCompletionTests.execute_targets
    ir = native_ssa.NativeSsaTests.ir

    def test_kernel_reads_and_writes_the_inline_buffer_address(self):
        source = '''int32 main(){unsafe(using krt.mem;){
int64 previous[4]=[101,103,107,109];
if((int64)&previous!=(int64)&previous[0]){return 1;}
if(syscall(14,10,0,(int64)&previous,8)!=0||previous[0]!=0){return 2;}
int32 descriptors[2];if(syscall(22,(int64)&descriptors)!=0){return 3;}
byte payload[4]=[17,29,41,53];byte response[4];
if(syscall(1,descriptors[1],(int64)&payload,4)!=4){return 4;}
if(syscall(0,descriptors[0],(int64)&response,4)!=4){return 5;}
syscall(3,descriptors[0]);syscall(3,descriptors[1]);
for(int32 index=0;index<4;index++){if(response[index]!=payload[index]){return 6;}}
return 0;}}
'''
        self.execute_targets(source, 'inline-kernel-buffers')
        for level in range(4):
            graph = self.ir(source, level).split('function 1 {', 1)[0]
            self.assertIn('aggregate.address', graph)
            self.assertNotIn('allocate', graph)

    def test_zero_short_initializers_full_copies_and_self_aliases(self):
        self.execute_targets('''static int32 calls=0;
int32 Next(){calls++;return calls*7;}
int32 main(){const int32 baseCount=2;const int32 count=baseCount+3;int32 empty[count];int32 values[5]=[Next(),Next()];
if(empty[0]!=0||empty[4]!=0||values[0]!=7||values[1]!=14||values[4]!=0||calls!=2){return 1;}
int32 copied[5]=values;copied[0]=29;if(values[0]!=7||copied[1]!=14){return 2;}
values=[values[1],values[0],Next()];if(values[0]!=14||values[1]!=7||values[2]!=21||values[3]!=0||calls!=3){return 3;}
values=values;var inferred[5]=[1,2,3];var snapshot=inferred;snapshot[0]=31;
int32 total=0;foreach(int32 value in inferred){total+=value;}
if(values.Length!=5||inferred.Length!=5||snapshot[0]!=31||inferred[0]!=1||total!=6){return 4;}
return 0;}
''', 'local-fixed-values')

    def test_struct_wide_nested_storage_generic_elements_and_field_copies(self):
        self.execute_targets('''struct Row{public int64 id;public uint128 amount;public byte key[5];}
class Holder{public Row rows[2];}
T First<T>(T value){T pair[2]=[value];pair[1]=pair[0];return pair[1];}
int32 main(){Row row=default(Row);row.id=17;row.amount=((uint128)1<<100)+19;row.key[4]=23;
Row rows[2]=[First(row)];Row copies[2]=rows;copies[0].key[4]=29;copies[0].amount+=31;
Holder holder=new Holder();holder.rows=rows;Row imported[2]=holder.rows;imported[0].id=37;
if(rows[0].id!=17||rows[0].key[4]!=23||rows[0].amount!=row.amount||rows[1].id!=0||rows[1].amount!=0){return 1;}
if(copies[0].key[4]!=29||copies[0].amount!=row.amount+31||holder.rows[0].id!=17||imported[0].id!=37){return 2;}
int32[] first=new int32[2];first[0]=41;int32[] nested[2]=[first];
if(nested[0][0]!=41||nested[1]!=null){return 3;}
delete first;delete holder;return 0;}
''', 'local-fixed-structs')

    def test_escaping_closure_owns_complete_fixed_value_and_shares_mutations(self):
        self.execute_targets('''struct Row{public int64 id;public byte key[3];}
fn()->int32 Keep(){Row row=default(Row);row.id=17;row.key[2]=19;Row values[2]=[row];
return function(){values[0].id++;values[1]=values[0];return (int32)(values[1].id+values[1].key[2]);};}
int32 main(){var callback=Keep();if(callback()!=37||callback()!=38){return 1;}delete callback;return 0;}
''', 'captured-local-fixed-array')

    def test_invalid_shapes_readonly_and_borrowed_addresses_are_rejected(self):
        cases = {
            'dynamic-initializer': 'int32[] source=new int32[2];int32 values[2]=source;',
            'dynamic-alias': 'int32 values[2];int32[] source=values;',
            'zero-count': 'int32 values[0];',
            'negative-count': 'int32 values[-1];',
            'runtime-count': 'int32 count=2;int32 values[count];',
            'float-count': 'int32 values[2.5];',
            'void-element': 'void values[2];',
            'excess-initializers': 'int32 values[2]=[1,2,3];',
            'different-count': 'int32 values[2];int32 copy[3]=values;',
            'readonly-elements': 'let int32 values[2]=[1,2];values[0]=3;',
            'readonly-copy': 'let int32 values[2]=[1,2];values=[3,4];',
            'delete-inline': 'int32 values[2];delete values;',
            'borrowed-capture': 'int32 values[2];unsafe(using krt.mem;){int32* pointers[1]=[&values[0]];var callback=function()=>pointers[0][0];}',
            'address-capture': 'int32 values[2];unsafe(using krt.mem;){var address=&values;var callback=function()=> (int64)address;}',
        }
        for name, body in cases.items():
            with self.subTest(name=name):
                path=self.work/f'{name}.krt';path.write_text('int32 main(){'+body+'return 0;}')
                output=self.work/f'{name}.kro';output.write_bytes(b'previous artifact')
                result=subprocess.run([str(COMPILER),'--linker',str(LINKER),str(path),'-c','-o',str(output)],
                                      cwd=self.work,env=self.env,capture_output=True,text=True,timeout=60)
                self.assertNotEqual(result.returncode,0,result.stdout+result.stderr)
                self.assertNotIn('E_PARSE',result.stdout+result.stderr)
                self.assertEqual(output.read_bytes(),b'previous artifact')
