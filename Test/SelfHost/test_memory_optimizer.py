"""Memory value numbering preserves aliasing, effects and first-access traps."""
import re
import signal

from Test.SelfHost.test_native_optimizer import NativeCompilerFixture
from Test.SelfHost import test_language_completion as language_completion
from Test.SelfHost import test_native_ssa as native_ssa


class MemoryOptimizerTests(NativeCompilerFixture):
    execute_targets = language_completion.LanguageCompletionTests.execute_targets
    ir = native_ssa.NativeSsaTests.ir

    def first_function(self, source, level):
        return self.ir(source, level).split('function 1 {', 1)[0]

    def test_repeated_reads_and_addresses_share_the_first_successful_access(self):
        source = '''int64 Read(int64* values){unsafe(using krt.mem;){
int64 first=values[1];int64 second=values[1];return first+second;}}
int32 main(){int64 values[2]=[7,17];unsafe(using krt.mem;){return Read(&values[0])==34?0:1;}}
'''
        self.execute_targets(source, 'repeated-array-element-read')
        self.assertEqual(len(re.findall(r'= load %', self.first_function(source, 0))), 2)
        for level in (2, 3):
            graph = self.first_function(source, level)
            self.assertEqual(len(re.findall(r'= load %', graph)), 1, graph)
            self.assertEqual(len(re.findall(r'= address %', graph)), 1, graph)

    def test_exact_stores_forward_only_normalized_values_of_the_same_shape(self):
        source = '''int64 Write(int64* value){unsafe(using krt.mem;){value[0]=17;return value[0]+value[0];}}
int32 main(){int64 values[1];unsafe(using krt.mem;){
if(Write(&values[0])!=34||values[0]!=17){return 1;}
byte narrow[2];narrow[0]=(byte)255;int8 signed[1];signed[0]=(int8)255;
uint32 unsigned[1];unsigned[0]=(uint32)-1;float64 floats[1];floats[0]=1.25;
if(narrow[0]!=255||signed[0]!=-1||unsigned[0]!=4294967295||floats[0]!=1.25){return 2;}
return 0;}}
'''
        self.execute_targets(source, 'typed-store-forwarding')
        for level in (2, 3):
            self.assertNotRegex(self.first_function(source, level), r'= load %')
            self.assertIn('store ', self.first_function(source, level))

    def test_aliasing_writes_and_transitive_calls_end_the_memory_epoch(self):
        source = '''void Change(int64* value){unsafe(using krt.mem;){value[0]=29;}}
void Relay(int64* value){Change(value);}
int64 ReadAfterWrite(int64* first,int64* second){unsafe(using krt.mem;){
int64 previous=first[0];second[0]=19;return previous+first[0];}}
int64 ReadAfterCall(int64* first,int64* second){unsafe(using krt.mem;){
int64 previous=first[0];Relay(second);return previous+first[0];}}
int32 main(){int64 values[2]=[17,23];unsafe(using krt.mem;){
if(ReadAfterWrite(&values[0],&values[0])!=36){return 1;}
values[0]=17;if(ReadAfterWrite(&values[0],&values[1])!=34){return 2;}
values[0]=17;if(ReadAfterCall(&values[0],&values[0])!=46){return 3;}
values[0]=17;if(ReadAfterCall(&values[0],&values[1])!=34){return 4;}return 0;}}
'''
        self.execute_targets(source, 'memory-alias-and-call-effects')

    def test_system_calls_preserve_later_reads(self):
        self.execute_targets('''int32 main(){int64 previous[4]=[101,103,107,109];
unsafe(using krt.mem;){int64 first=previous[0];
if(syscall(14,10,0,(int64)&previous,8)!=0||first!=101||previous[0]!=0){return 1;}
return 0;}}
''', 'syscall-memory-effects')

    def test_different_width_reads_observe_the_actual_bytes(self):
        self.execute_targets('''int32 main(){uint64 values[1]=[(uint64)0x8877665544332211];
unsafe(using krt.mem;){byte* bytes=(byte*)&values[0];uint16* halves=(uint16*)&values[0];
if(bytes[0]!=17||halves[0]!=8721||bytes[1]!=34||halves[1]!=17459){return 1;}
bytes[1]=255;if(halves[0]!=65297||values[0]!=(uint64)0x887766554433ff11){return 2;}
return 0;}}
''', 'mixed-width-memory-accesses')

    def test_first_read_and_first_store_keep_null_pointer_traps(self):
        read = '''int64 Read(int64* pointer){unsafe(using krt.mem;){return pointer[0]+pointer[0];}}
int32 main(){unsafe(using krt.mem;){return (int32)Read((int64*)0);}}
'''
        store = '''int64 Write(int64* pointer){unsafe(using krt.mem;){pointer[0]=17;return pointer[0];}}
int32 main(){unsafe(using krt.mem;){return (int32)Write((int64*)0);}}
'''
        self.execute(read, expected=-signal.SIGSEGV)
        self.execute(store, expected=-signal.SIGSEGV)
        for level in (2, 3):
            self.assertRegex(self.first_function(read, level), r'= load %')
            self.assertIn('store ', self.first_function(store, level))
