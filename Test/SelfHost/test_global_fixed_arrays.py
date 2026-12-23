"""Global and static fixed arrays own sized storage instead of scalar slots."""
import subprocess
import unittest

from Test.SelfHost.test_native_optimizer import COMPILER, LINKER, NativeCompilerFixture
from Test.SelfHost import test_language_completion as language_completion


class GlobalFixedArrayTests(NativeCompilerFixture):
    execute_targets = language_completion.LanguageCompletionTests.execute_targets

    def test_global_fixed_arrays_preserve_neighbors_length_and_initializers(self):
        self.execute_targets('''static int32 before=17;
static int32 words[3];
static int32 after=19;
static int16 halves[3];
static byte packed[3]=[5,7,9];
static int32 calls=0;
int32 Next(){calls++;return calls*7;}
static int32 counted[4]=[Next(),Next()];
void Update(int32 index,int32 value){words[index]=value;}
int32 main(){
if(before!=17||after!=19){return 1;}
if(words.Length!=3||words[0]!=0||words[2]!=0){return 2;}
words[0]=3;words[1]=5;words[2]=7;Update(1,11);
if(words[0]+words[1]+words[2]!=21||words.Length!=3){return 3;}
if(halves.Length!=3||halves[2]!=0){return 4;}
halves[2]=-30000;if(halves[2]!=-30000||before!=17||after!=19){return 5;}
if(packed[0]!=5||packed[1]!=7||packed[2]!=9||packed.Length!=3){return 6;}
if(counted[0]!=7||counted[1]!=14||counted[2]!=0||counted[3]!=0||calls!=2){return 7;}
if(before!=17||after!=19){return 8;}
return 0;}
''', 'global-fixed-values')

    def test_static_class_fixed_fields_and_const_bound_counts(self):
        self.execute_targets('''const int32 Base=2;
const int32 Count=Base+3;
static int32 sized[Count];
class Store {
    public static int32 slots[3];
    public static int32 tail=23;
    public static int32 Sum(){int32 total=0;for(int32 i=0;i<slots.Length;i++){total+=slots[i];}return total;}
}
int32 main(){
if(sized.Length!=5||sized[4]!=0){return 1;}
sized[4]=Count;if(sized[4]!=5){return 2;}
Store.slots[0]=3;Store.slots[1]=5;Store.slots[2]=7;
if(Store.Sum()!=15||Store.tail!=23||Store.slots.Length!=3){return 3;}
return 0;}
''', 'global-fixed-class-fields')

    def test_postfix_dynamic_suffix_global_array_is_pointer_storage(self):
        self.execute_targets('''static int32 values[];
int32 main(){
if(values!=null){return 1;}
values=new int32[2];values[1]=11;
if(values.Length!=2||values[1]!=11){return 2;}
delete values;return 0;}
''', 'global-postfix-dynamic')


    def test_wide_struct_global_fixed_arrays_keep_alignment_and_sized_copies(self):
        self.execute_targets('''struct Row{public int64 id;public uint128 amount;public byte key[5];}
static int32 before=17;
static uint128 wide[2];
static int32 after=19;
static Row rows[2]=[default(Row)];
int32 main(){
if(wide.Length!=2||wide[0]!=0||wide[1]!=0){return 1;}
wide[1]=((uint128)1<<100)+7;
if(before!=17||after!=19||wide[1]!=(((uint128)1<<100)+7)){return 2;}
if(rows.Length!=2||rows[0].id!=0||rows[1].id!=0){return 3;}
rows[1].id=41;rows[1].key[4]=9;
if(rows[0].id!=0||rows[1].id!=41||rows[1].key[4]!=9||before!=17||after!=19){return 4;}
return 0;}
''', 'global-fixed-wide-structs')

    def test_invalid_global_fixed_array_shapes_and_delete_are_rejected(self):
        cases = {
            'zero-count': 'static int32 words[0];',
            'negative-count': 'static int32 words[-1];',
            'runtime-count': 'static int32 count=2;static int32 words[count];',
            'float-count': 'static int32 words[2.5];',
            'void-element': 'static void words[2];',
            'excess-initializers': 'static int32 words[2]=[1,2,3];',
            'delete-inline': 'static int32 words[2];',
        }
        for name, declaration in cases.items():
            with self.subTest(name=name):
                body = 'delete words;' if name == 'delete-inline' else ''
                path = self.work / f'{name}.krt'
                path.write_text(declaration + 'int32 main(){' + body + 'return 0;}')
                output = self.work / f'{name}.kro'
                output.write_bytes(b'previous artifact')
                result = subprocess.run([str(COMPILER), '--linker', str(LINKER), str(path), '-c', '-o', str(output)],
                                        cwd=self.work, env=self.env, capture_output=True, text=True, timeout=60)
                self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertNotIn('E_PARSE', result.stdout + result.stderr)
                self.assertEqual(output.read_bytes(), b'previous artifact')


if __name__ == '__main__':
    unittest.main()
