"""Cooperative async futures really suspend and retain typed activation state."""
import re
import subprocess
from Test.SelfHost.test_native_optimizer import NativeCompilerFixture, COMPILER, LINKER


PREFIX='''using System.Threading.Tasks;
class Signal<T>:Task<T>{public bool ready;public T value;public int32 resumes;
public bool IsCompleted(){return ready;}public bool Resume(){resumes++;return ready;}
public T GetResult(){if(!ready){throw 17;}return value;}
public Task<T> GetAwaiter(){return this;}public void Dispose(){} public Task DisposeAsync(){return new CompletedTask();} }
'''


class AsyncRuntimeTests(NativeCompilerFixture):
    def test_factory_stops_at_pending_then_resumes_with_left_operands_once(self):
        self.execute(PREFIX+'''
class Audit{public int32 log;}
int32 Before(Audit audit,int32 digit){audit.log=audit.log*10+digit;return digit;}
async Task<int32> Work(Signal<int32> signal,Audit audit){int32 local=Before(audit,1);
int32 value=Before(audit,2)+(await signal)+Before(audit,3);audit.log=audit.log*10+4;return local+value;}
int32 main(){Signal<int32> signal=new Signal<int32>();signal.value=36;Audit audit=new Audit();
Task<int32> task=Work(signal,audit);if(task.IsCompleted()||audit.log!=12||signal.resumes!=1){return 1;}
if(task.Resume()||audit.log!=12||signal.resumes!=2){return 2;}signal.ready=true;
if(!task.Resume()||!task.IsCompleted()||task.GetResult()!=42||task.GetResult()!=42||audit.log!=1234){return 3;}
task.Dispose();delete signal;delete audit;return 0;}
''')

    def test_nested_awaits_calls_structs_fixed_fields_and_wide_intermediates(self):
        self.execute(PREFIX+'''
struct Packet{public int32 code;public byte bytes[3];public uint128 wide;}
int32 Sum(int32 first,int32 second,int32 third){return first+second+third;}
async Task<Packet> Work(Signal<uint128> wide,Signal<int32> code,Packet seed){
seed.wide=((uint128)1<<100)+await wide;seed.code=Sum(1,await code,5);seed.bytes[2]++;return seed;}
int32 main(){Signal<uint128> wide=new Signal<uint128>();wide.value=7;Signal<int32> code=new Signal<int32>();code.value=36;
Packet seed=default(Packet);seed.bytes[0]=4;seed.bytes[2]=10;var task=Work(wide,code,seed);seed.bytes[2]=99;
if(task.IsCompleted()){return 1;}wide.ready=true;if(task.Resume()){return 2;}code.ready=true;
if(!task.Resume()){return 3;}Packet first=task.GetResult();Packet second=task.GetResult();first.bytes[2]=77;
int32 result=second.code==42&&second.bytes[0]==4&&second.bytes[2]==11&&second.wide==((uint128)1<<100)+7?0:4;
task.Dispose();delete wide;delete code;return result;}
''')

    def test_await_in_catch_and_finally_retains_packet_and_cleanup_order(self):
        self.execute(PREFIX+'''
class Audit{public int32 log;}
async Task<int32> Work(Signal<int32> first,Signal<int32> cleanup,Audit audit){
try{try{throw 31;}catch(int32 error){audit.log=error;int32 value=await first;audit.log+=value;}}
finally{audit.log*=10;int32 final=await cleanup;audit.log+=final;}return audit.log;}
int32 main(){Signal<int32> first=new Signal<int32>();first.value=2;Signal<int32> cleanup=new Signal<int32>();cleanup.value=3;
Audit audit=new Audit();var task=Work(first,cleanup,audit);if(task.IsCompleted()||audit.log!=31){return 1;}
first.ready=true;if(task.Resume()||audit.log!=330){return 2;}cleanup.ready=true;
if(!task.Resume()||task.GetResult()!=333||audit.log!=333){return 3;}
task.Dispose();delete first;delete cleanup;delete audit;return 0;}
''')

    def test_async_closure_and_generator_capture_environment_outlive_callable(self):
        self.execute(PREFIX+'''using System.Collections.Generic;
fn()->Task<int32> Make(Signal<int32> signal){int32 count=7;return async function()->Task<int32>{count+=await signal;return count;};}
int32 main(){Signal<int32> signal=new Signal<int32>();signal.value=35;var callback=Make(signal);var task=callback();delete callback;
signal.ready=true;if(!task.Resume()||task.GetResult()!=42){return 1;}task.Dispose();delete signal;
int32 shared=5;fn(int32)->IEnumerable<int32> items=function(int32 count){try{for(int32 i=0;i<count;i++){shared++;yield return shared;}}finally{shared+=10;}};
var sequence=items(2);delete items;var first=sequence.GetEnumerator();var second=sequence.GetEnumerator();delete sequence;
if(!first.MoveNext()||first.Current()!=6||!second.MoveNext()||second.Current()!=7){return 2;}
first.Dispose();if(!second.MoveNext()||second.Current()!=18){return 3;}second.Dispose();return shared==28?0:4;}
''')

    def test_inferred_anonymous_generator_copies_fixed_array_elements(self):
        self.execute('''using System.Collections.Generic;
struct Packet{public int32 values[3];}
int32 main(){Packet packet=default(Packet);packet.values[0]=7;packet.values[2]=11;
var produce=function(){yield return packet.values;packet.values[0]++;yield return packet.values;};
var sequence=produce();var cursor=sequence.GetEnumerator();delete produce;delete sequence;
if(!cursor.MoveNext()){return 1;}var first=cursor.Current();first[0]=99;
if(!cursor.MoveNext()){return 2;}var second=cursor.Current();cursor.Dispose();return first[0]==99&&second[0]==8&&second[2]==11?0:3;}
''')

    def test_repeated_fault_observers_get_owned_struct_snapshots(self):
        self.execute(PREFIX+'''
struct Failure{public uint128 detail;public int32 marks[2];}
async Task<int32> Work(Signal<int32> signal){int32 value=await signal;Failure failure=default(Failure);
failure.detail=((uint128)1<<100)+(uint128)value;failure.marks[1]=42;throw failure;}
int32 main(){Signal<int32> signal=new Signal<int32>();signal.value=7;var task=Work(signal);signal.ready=true;
if(!task.Resume()||!task.IsCompleted()){return 1;}for(int32 i=0;i<3;i++){try{task.GetResult();return 2;}
catch(Failure failure){if(failure.detail!=((uint128)1<<100)+7||failure.marks[1]!=42){return 3;}failure.marks[1]=99;}}
task.Dispose();delete signal;return 0;}
''')

    def test_async_stream_is_lazy_has_independent_cursors_and_copied_current(self):
        self.execute(PREFIX+'''using System.Collections.Generic;
struct Packet{public int32 fields[2];public uint128 wide;}
class Audit{public int32 log;}
async IAsyncEnumerable<Packet> Stream(Signal<int32> signal,Audit audit,Packet seed){
try{audit.log++;seed.fields[0]+=await signal;yield return seed;seed.fields[0]++;yield return seed;}
finally{audit.log+=10;}}
int32 main(){Signal<int32> signal=new Signal<int32>();signal.value=7;Audit audit=new Audit();
Packet seed=default(Packet);seed.fields[0]=5;seed.fields[1]=42;seed.wide=(uint128)1<<100;
var sequence=Stream(signal,audit,seed);if(audit.log!=0){return 1;}seed.fields[0]=99;
var first=sequence.GetAsyncEnumerator();var second=sequence.GetAsyncEnumerator();delete sequence;
var move=first.MoveNextAsync();if(move.IsCompleted()||audit.log!=1){return 2;}
var other=second.MoveNextAsync();if(other.IsCompleted()||audit.log!=2){return 3;}
signal.ready=true;if(!move.Resume()||!move.GetResult()||!other.Resume()||!other.GetResult()){return 4;}
move.Dispose();other.Dispose();Packet current=first.Current();current.fields[0]=99;
if(second.Current().fields[0]!=12||second.Current().fields[1]!=42||second.Current().wide!=((uint128)1<<100)){return 5;}
move=first.MoveNextAsync();if(!move.IsCompleted()||!move.GetResult()||first.Current().fields[0]!=13){return 6;}move.Dispose();
var cleanup=first.DisposeAsync();if(!cleanup.IsCompleted()){return 7;}cleanup.GetResult();cleanup.Dispose();
cleanup=second.DisposeAsync();if(!cleanup.IsCompleted()){return 8;}cleanup.GetResult();cleanup.Dispose();
int32 result=audit.log==22?0:9;delete signal;delete audit;return result;}
''')

    def test_dispose_async_suspends_finally_and_completes_all_nested_cleanup(self):
        self.execute(PREFIX+'''using System.Collections.Generic;
class Audit{public int32 log;}
async IAsyncEnumerable<int32> Stream(Signal<int32> cleanup,Audit audit){
try{try{yield return 7;yield return 8;}finally{audit.log=1;int32 value=await cleanup;audit.log=audit.log*10+value;}}
finally{audit.log=audit.log*10+3;}}
int32 main(){Signal<int32> signal=new Signal<int32>();signal.value=2;Audit audit=new Audit();
var sequence=Stream(signal,audit);var cursor=sequence.GetAsyncEnumerator();delete sequence;
var move=cursor.MoveNextAsync();if(!move.IsCompleted()||!move.GetResult()||cursor.Current()!=7){return 1;}move.Dispose();
var dispose=cursor.DisposeAsync();if(dispose.IsCompleted()||audit.log!=1){return 2;}
if(dispose.Resume()||audit.log!=1){return 3;}signal.ready=true;
if(!dispose.Resume()||!dispose.IsCompleted()||audit.log!=123){return 4;}dispose.GetResult();dispose.Dispose();
delete signal;delete audit;return 0;}
''')

    def test_await_foreach_break_and_return_await_disposal(self):
        self.execute(PREFIX+'''using System.Collections.Generic;
class Audit{public int32 log;}
async IAsyncEnumerable<int32> Stream(Signal<int32> first,Signal<int32> cleanup,Audit audit){
try{yield return await first;yield return 99;}finally{audit.log=1;int32 value=await cleanup;audit.log=value;}}
async Task<int32> Consume(IAsyncEnumerable<int32> sequence){int32 total=0;await foreach(int32 value in sequence){total+=value;break;}return total;}
async Task<int32> Early(IAsyncEnumerable<int32> sequence){await foreach(int32 value in sequence){return value+1;}return 0;}
int32 main(){Signal<int32> first=new Signal<int32>();first.value=41;Signal<int32> cleanup=new Signal<int32>();cleanup.value=7;
Audit audit=new Audit();var sequence=Stream(first,cleanup,audit);var consume=Consume(sequence);
if(consume.IsCompleted()||audit.log!=0){return 1;}first.ready=true;
if(consume.Resume()||audit.log!=1){return 2;}cleanup.ready=true;
if(!consume.Resume()||consume.GetResult()!=41||audit.log!=7){return 3;}consume.Dispose();
var early=Early(sequence);if(!early.IsCompleted()||early.GetResult()!=42||audit.log!=7){return 4;}early.Dispose();
delete sequence;delete first;delete cleanup;delete audit;return 0;}
''')

    def test_async_stream_fault_packets_and_overlapping_requests(self):
        self.execute(PREFIX+'''using System.Collections.Generic;
struct Failure{public uint128 detail;public int32 marks[2];}
async IAsyncEnumerable<int32> Stream(Signal<int32> signal){yield return await signal;
Failure failure=default(Failure);failure.detail=(uint128)1<<100;failure.marks[1]=42;throw failure;}
int32 main(){Signal<int32> signal=new Signal<int32>();signal.value=7;var sequence=Stream(signal);var cursor=sequence.GetAsyncEnumerator();delete sequence;
var first=cursor.MoveNextAsync();try{cursor.MoveNextAsync();return 1;}catch(int32 error){if(error!=-2147483602){return 2;}}
signal.ready=true;if(!first.Resume()||!first.GetResult()){return 3;}first.Dispose();
var failed=cursor.MoveNextAsync();if(!failed.IsCompleted()){return 4;}
for(int32 i=0;i<2;i++){try{failed.GetResult();return 5;}catch(Failure error){if(error.detail!=((uint128)1<<100)||error.marks[1]!=42){return 6;}error.marks[1]=99;}}
failed.Dispose();var dispose=cursor.DisposeAsync();if(!dispose.IsCompleted()){return 7;}dispose.GetResult();dispose.Dispose();delete signal;return 0;}
''')

    def test_reentrant_resume_and_abandoned_operation_preserve_claimed_activation(self):
        self.execute(PREFIX+'''using System.Collections.Generic;
class Reentrant:Task<int32>{public Task<int32> target;public bool ready;public int32 rejected;
public bool IsCompleted(){return ready;}public bool Resume(){if(target!=null){try{target.Resume();throw 91;}
catch(int32 error){if(error!=-2147483602){throw error;}rejected++;}}return ready;}
public int32 GetResult(){return 42;}public Task<int32> GetAwaiter(){return this;}
public void Dispose(){}public Task DisposeAsync(){return new CompletedTask();}}
async Task<int32> Work(Reentrant signal){return await signal;}
class Audit{public int32 entered;}
async IAsyncEnumerable<int32> Stream(Signal<int32> signal,Audit audit){audit.entered++;yield return await signal;}
int32 main(){Reentrant reentrant=new Reentrant();var task=Work(reentrant);reentrant.target=task;
if(task.Resume()||reentrant.rejected!=1){return 1;}reentrant.ready=true;
if(!task.Resume()||task.GetResult()!=42){return 2;}reentrant.target=null;task.Dispose();delete reentrant;
Signal<int32> signal=new Signal<int32>();signal.value=42;Audit audit=new Audit();var sequence=Stream(signal,audit);
var cursor=sequence.GetAsyncEnumerator();delete sequence;var old=cursor.MoveNextAsync();
if(old.IsCompleted()||audit.entered!=1){return 3;}delete old;var current=cursor.MoveNextAsync();
if(current.IsCompleted()||audit.entered!=1){return 4;}signal.ready=true;
if(!current.Resume()||!current.GetResult()||cursor.Current()!=42||audit.entered!=1){return 5;}
current.Dispose();var cleanup=cursor.DisposeAsync();cleanup.GetResult();cleanup.Dispose();delete signal;delete audit;return 0;}
''')

    def test_reentrant_operation_dispose_preserves_running_future(self):
        self.execute('''using System.Threading.Tasks;using System.Collections.Generic;
class Reentrant:Task<int32>{public Task<bool> target;public bool ready;public int32 rejected;
public bool IsCompleted(){return ready;}
public bool Resume(){if(target!=null){try{target.Dispose();throw 91;}
catch(int32 error){if(error!=-2147483602){throw error;}rejected++;}
try{target.DisposeAsync();throw 92;}catch(int32 error){if(error!=-2147483602){throw error;}rejected++;}}return ready;}
public int32 GetResult(){return 42;}public Task<int32> GetAwaiter(){return this;}
public void Dispose(){}public Task DisposeAsync(){return new CompletedTask();}}
async IAsyncEnumerable<int32> Stream(Reentrant signal){yield return await signal;}
int32 main(){Reentrant signal=new Reentrant();var sequence=Stream(signal);var cursor=sequence.GetAsyncEnumerator();delete sequence;
var move=cursor.MoveNextAsync();signal.target=move;if(move.Resume()||signal.rejected!=2){return 1;}
signal.ready=true;if(!move.Resume()||!move.GetResult()||cursor.Current()!=42){return 2;}
signal.target=null;move.Dispose();var cleanup=cursor.DisposeAsync();cleanup.GetResult();cleanup.Dispose();delete signal;return 0;}
''')

    def test_anonymous_async_generator_retains_captures_until_dispose_async(self):
        self.execute(PREFIX+'''using System.Collections.Generic;
int32 main(){Signal<int32> signal=new Signal<int32>();signal.value=35;int32 shared=7;
var produce=async function(){try{shared+=await signal;yield return shared;}finally{shared++;}};
var sequence=produce();delete produce;var cursor=sequence.GetAsyncEnumerator();delete sequence;
var next=cursor.MoveNextAsync();if(next.IsCompleted()){return 1;}signal.ready=true;
if(!next.Resume()||!next.GetResult()||cursor.Current()!=42){return 2;}next.Dispose();
var cleanup=cursor.DisposeAsync();if(!cleanup.IsCompleted()){return 3;}cleanup.GetResult();cleanup.Dispose();
int32 result=shared==43?0:4;delete signal;return result;}
''')

    def test_async_finalizer_never_waits_for_unready_external_signal(self):
        self.execute(PREFIX+'''using System.Collections.Generic;
class Audit{public int32 log;}
async IAsyncEnumerable<int32> Stream(Signal<int32> cleanup,Audit audit){try{yield return 7;}finally{audit.log=1;int32 value=await cleanup;audit.log=value;}}
int32 main(){Signal<int32> signal=new Signal<int32>();Audit audit=new Audit();var sequence=Stream(signal,audit);
var cursor=sequence.GetAsyncEnumerator();delete sequence;var move=cursor.MoveNextAsync();move.GetResult();move.Dispose();
var cleanup=cursor.DisposeAsync();if(cleanup.IsCompleted()||audit.log!=1){return 1;}
delete cursor;if(!cleanup.IsCompleted()){return 2;}try{cleanup.GetResult();return 3;}catch(int32 error){if(error!=-2147483603){return 4;}}
cleanup.Dispose();int32 result=audit.log==1?0:5;delete signal;delete audit;return result;}
''')

    def test_async_resource_scope_preserves_pending_exception_and_early_return(self):
        self.execute(PREFIX+'''
class Audit{public int32 log;}
struct Failure{public uint128 detail;public int32 marks[2];}
class Resource{public Signal<int32> signal;public Audit audit;
public async Task DisposeAsync(){audit.log=audit.log*10+1;int32 value=await signal;audit.log=audit.log*10+value;}}
async Task<int32> Early(Resource resource){await using(Resource owned=resource){return 42;}}
async Task<int32> Fault(Resource resource){try{await using(resource){Failure failure=default(Failure);
failure.detail=(uint128)1<<100;failure.marks[1]=42;throw failure;}}
catch(Failure failure){return failure.detail==((uint128)1<<100)&&failure.marks[1]==42?42:9;}}
int32 main(){Signal<int32> signal=new Signal<int32>();signal.value=2;Audit audit=new Audit();
Resource resource=new Resource();resource.signal=signal;resource.audit=audit;var task=Early(resource);
if(task.IsCompleted()||audit.log!=1){return 1;}signal.ready=true;
if(!task.Resume()||task.GetResult()!=42||audit.log!=12){return 2;}task.Dispose();
signal.ready=false;audit.log=0;task=Fault(resource);if(task.IsCompleted()||audit.log!=1){return 3;}
signal.ready=true;if(!task.Resume()||task.GetResult()!=42||audit.log!=12){return 4;}
task.Dispose();delete resource;delete signal;delete audit;return 0;}
''')

    def test_suspended_finally_fault_replaces_pending_owned_packet(self):
        self.execute(PREFIX+'''
struct Original{public uint128 detail;}
struct Failure{public uint128 detail;public int32 marks[2];}
class Audit{public int32 calls;}
async Task<int32> Work(Signal<int32> signal,Audit audit){
try{Original original=default(Original);original.detail=(uint128)1<<120;throw original;}
finally{audit.calls++;int32 value=await signal;Failure failure=default(Failure);
failure.detail=((uint128)1<<100)+(uint128)value;failure.marks[1]=42;throw failure;}}
int32 main(){Signal<int32> signal=new Signal<int32>();signal.value=7;Audit audit=new Audit();var task=Work(signal,audit);
if(task.IsCompleted()||audit.calls!=1){return 1;}signal.ready=true;if(!task.Resume()){return 2;}
for(int32 index=0;index<3;index++){try{task.GetResult();return 3;}
catch(Failure failure){if(failure.detail!=((uint128)1<<100)+7||failure.marks[1]!=42){return 4;}failure.marks[1]=99;}}
task.Dispose();int32 result=audit.calls==1?0:5;delete signal;delete audit;return result;}
''')

    def test_async_iterator_cleanup_fault_has_owned_repeatable_observations(self):
        self.execute(PREFIX+'''using System.Collections.Generic;
struct Failure{public uint128 detail;public int32 marks[2];}
class Audit{public int32 calls;}
async IAsyncEnumerable<int32> Stream(Signal<int32> signal,Audit audit){try{yield return 7;}
finally{audit.calls++;int32 value=await signal;Failure failure=default(Failure);
failure.detail=((uint128)1<<100)+(uint128)value;failure.marks[1]=42;throw failure;}}
int32 main(){Signal<int32> signal=new Signal<int32>();signal.value=7;Audit audit=new Audit();
var sequence=Stream(signal,audit);var cursor=sequence.GetAsyncEnumerator();delete sequence;
var move=cursor.MoveNextAsync();if(!move.IsCompleted()||!move.GetResult()||cursor.Current()!=7){return 1;}move.Dispose();
var cleanup=cursor.DisposeAsync();if(cleanup.IsCompleted()||audit.calls!=1){return 2;}signal.ready=true;
if(!cleanup.Resume()){return 3;}for(int32 index=0;index<3;index++){try{cleanup.GetResult();return 4;}
catch(Failure failure){if(failure.detail!=((uint128)1<<100)+7||failure.marks[1]!=42){return 5;}failure.marks[1]=99;}}
cleanup.Dispose();int32 result=audit.calls==1?0:6;delete signal;delete audit;return result;}
''')

    def test_lowered_temporaries_and_constructor_arguments_survive_suspend(self):
        self.execute(PREFIX+'''
interface IValue{int32 Read();}
struct Small:IValue{public int32 value;public int32 Read(){return value;}}
class Pair{public int32 first;public int32 second;public Pair(int32 left,int32 right){first=left;second=right;}}
int32 Total(IValue first,int32 second){return first.Read()+second;}
async Task<int32> Work(Signal<int32> signal){Small value=default(Small);value.value=5;
Pair pair=new Pair(Total(value,2),await signal);int32 result=Total(value,await signal)+pair.first+pair.second;delete pair;return result;}
int32 main(){Signal<int32> signal=new Signal<int32>();signal.value=15;var task=Work(signal);
if(task.IsCompleted()){return 1;}signal.ready=true;if(!task.Resume()||task.GetResult()!=42){return 2;}
task.Dispose();delete signal;return 0;}
''')

    def test_task_dispose_async_runs_pending_finally_without_running_body(self):
        self.execute(PREFIX+'''
class Audit{public int32 log;}
async Task<int32> Work(Signal<int32> first,Signal<int32> cleanup,Audit audit){
try{int32 value=await first;audit.log=99;return value;}finally{audit.log=1;int32 final=await cleanup;audit.log=final;}}
int32 main(){Signal<int32> first=new Signal<int32>();Signal<int32> cleanup=new Signal<int32>();cleanup.value=7;
Audit audit=new Audit();var task=Work(first,cleanup,audit);if(task.IsCompleted()||audit.log!=0){return 1;}
var dispose=task.DisposeAsync();if(dispose.IsCompleted()||audit.log!=1){return 2;}
cleanup.ready=true;if(!dispose.Resume()||audit.log!=7){return 3;}dispose.GetResult();
var finished=dispose.DisposeAsync();if(!finished.IsCompleted()){return 4;}finished.GetResult();finished.Dispose();
delete first;delete cleanup;delete audit;return 0;}
''')

    def test_inferred_async_lambda_task_and_void_task(self):
        self.execute(PREFIX+'''
class Audit{public int32 log;}
int32 main(){Signal<int32> signal=new Signal<int32>();signal.value=35;Audit audit=new Audit();int32 count=7;
var compute=async function(){count+=await signal;return count;};var task=compute();delete compute;
if(task.IsCompleted()){return 1;}signal.ready=true;if(!task.Resume()||task.GetResult()!=42){return 2;}task.Dispose();
signal.ready=false;var write=async function(){audit.log=await signal;};var pending=write();delete write;
if(pending.IsCompleted()){return 3;}signal.ready=true;if(!pending.Resume()||audit.log!=35){return 4;}pending.GetResult();pending.Dispose();
delete signal;delete audit;return 0;}
''')

    def test_struct_instance_async_and_generators_snapshot_and_rebase_receiver(self):
        self.execute(PREFIX+'''using System.Collections.Generic;
struct Producer{public int32 value;public uint128 wide;
public IEnumerable<int32> Values(){yield return value++;yield return value++;}
public async Task<int32> Work(Signal<int32> signal){value+=await signal;return value;}
public async IAsyncEnumerable<uint128> WideValues(Signal<int32> signal){wide+=(uint128)(await signal);yield return wide;}}
int32 main(){Producer producer=default(Producer);producer.value=7;producer.wide=(uint128)1<<100;
var values=producer.Values();producer.value=99;var first=values.GetEnumerator();var second=values.GetEnumerator();delete values;
if(!first.MoveNext()||first.Current()!=7||!second.MoveNext()||second.Current()!=7||!first.MoveNext()||first.Current()!=8){return 1;}
first.Dispose();second.Dispose();producer.value=7;Signal<int32> signal=new Signal<int32>();signal.value=35;
var task=producer.Work(signal);producer.value=99;signal.ready=true;if(!task.Resume()||task.GetResult()!=42||producer.value!=99){return 2;}task.Dispose();
signal.ready=false;signal.value=3;var sequence=producer.WideValues(signal);producer.wide=0;
var cursor=sequence.GetAsyncEnumerator();delete sequence;var move=cursor.MoveNextAsync();if(move.IsCompleted()){return 3;}
signal.ready=true;if(!move.Resume()||!move.GetResult()||cursor.Current()!=((uint128)1<<100)+3){return 4;}move.Dispose();
var cleanup=cursor.DisposeAsync();cleanup.GetResult();cleanup.Dispose();delete signal;return producer.wide==0?0:5;}
''')

    def test_fixed_pointer_survives_suspension_and_abandon_releases_only_owned_pins(self):
        self.execute(PREFIX+'''
class Audit{public int32 cleanup;}
struct Scratch{public byte bytes[3];}
async Task<int32> Hold(byte[] storage,Signal<int32> signal,Audit audit){Scratch inline=default(Scratch);inline.bytes[1]=7;
unsafe(using krt.mem;){fixed(byte* first=storage){fixed(byte* second=inline.bytes){
try{int32 value=await signal;return value+first[0]+second[1];}finally{audit.cleanup++;}}}}}
int32 main(){Signal<int32> signal=new Signal<int32>();signal.value=28;Audit audit=new Audit();byte[] storage=new byte[3];storage[0]=7;
var task=Hold(storage,signal,audit);if(task.IsCompleted()){return 1;}delete storage;
byte[] replacement=new byte[3];replacement[0]=99;signal.ready=true;
if(!task.Resume()||task.GetResult()!=42||audit.cleanup!=1){return 2;}task.Dispose();delete replacement;
signal.ready=false;audit.cleanup=0;storage=new byte[3];var abandoned=Hold(storage,signal,audit);delete storage;delete abandoned;
if(audit.cleanup!=0){return 3;}byte[] reused=new byte[3];reused[0]=42;delete reused;delete signal;delete audit;return 0;}
''')

    def test_conditional_arms_and_array_loops_preserve_live_expression_operands(self):
        self.execute(PREFIX+'''
class Audit{public int32 log;}
int32 Before(Audit audit,int32 value){audit.log=audit.log*10+value;return value;}
async Task<int32> Choose(bool choice,Signal<int32> first,Signal<int32> second,Audit audit){
return Before(audit,2)+(choice?await first:await second)+Before(audit,5);}
async Task<int32> Sum(Signal<int32> signal){int32[] values=new int32[2];values[0]=9;values[1]=21;
try{int32 total=0;foreach(int32 value in values){total+=value+await signal;}return total;}finally{delete values;}}
int32 main(){Signal<int32> first=new Signal<int32>();first.value=35;Signal<int32> second=new Signal<int32>();second.value=35;
Audit left=new Audit();Audit right=new Audit();var a=Choose(true,first,second,left);var b=Choose(false,first,second,right);
if(a.IsCompleted()||b.IsCompleted()||left.log!=2||right.log!=2||first.resumes!=1||second.resumes!=1){return 1;}
first.ready=true;second.ready=true;if(!a.Resume()||!b.Resume()||a.GetResult()!=42||b.GetResult()!=42||left.log!=25||right.log!=25){return 2;}
a.Dispose();b.Dispose();first.ready=false;first.value=6;var total=Sum(first);if(total.IsCompleted()){return 3;}
first.ready=true;if(!total.Resume()||total.GetResult()!=42){return 4;}total.Dispose();delete first;delete second;delete left;delete right;return 0;}
''')

    def test_struct_awaiter_keeps_mutable_state_fixed_fields_and_wide_result(self):
        self.execute(PREFIX+'''
struct Awaiter{public int32 polls;public uint128 value;public int32 marks[2];
public bool IsCompleted(){return polls>=3;}public bool Resume(){polls++;marks[1]++;return IsCompleted();}
public uint128 GetResult(){if(!IsCompleted()||marks[0]!=7||marks[1]!=3){throw 90;}return value;}
public Awaiter GetAwaiter(){return this;}}
async Task<uint128> Read(Awaiter input){return ((uint128)1<<100)+await input;}
int32 main(){Awaiter source=default(Awaiter);source.value=42;source.marks[0]=7;var task=Read(source);
source.value=99;source.marks[0]=0;if(task.IsCompleted()||task.Resume()){return 1;}
if(!task.Resume()||task.GetResult()!=((uint128)1<<100)+42||source.polls!=0){return 2;}
task.Dispose();return 0;}
''')

    def test_local_fixed_arrays_are_owned_values_across_await_and_capture(self):
        self.execute(PREFIX+'''
async Task<int32> Local(Signal<int32> signal){int32 values[3];values[0]=5;values[2]=7;
values[1]=await signal;return values[0]+values[1]+values[2];}
fn()->Task<int32> Make(Signal<int32> signal){int32 values[3];values[0]=5;values[2]=7;
return async function()->Task<int32>{values[1]+=await signal;return values[0]+values[1]+values[2];};}
int32 main(){Signal<int32> signal=new Signal<int32>();signal.value=30;var local=Local(signal);var callback=Make(signal);
var captured=callback();delete callback;if(local.IsCompleted()||captured.IsCompleted()){return 1;}
signal.ready=true;if(!local.Resume()||!captured.Resume()||local.GetResult()!=42||captured.GetResult()!=42){return 2;}
local.Dispose();captured.Dispose();delete signal;return 0;}
''')

    def test_gc_abandon_does_not_root_self_pinned_activations_or_wait_external_signal(self):
        self.execute(PREFIX+'''using System.GC;using System;
class Audit{public int32 cleanup;}
void Abandon(Signal<int32> signal,Audit audit){byte[] storage=new byte[64];storage[0]=7;
fn()->Task<int32> callback=async function()->Task<int32>{
unsafe(using krt.mem;){fixed(byte* pointer=storage){try{return pointer[0]+await signal;}finally{audit.cleanup++;}}}};
var pending=callback();delete callback;}
int32 main(){GC.Enable(false);Signal<int32> signal=new Signal<int32>();Audit audit=new Audit();
int64 initial=GC.LiveBytes();for(int32 i=0;i<128;i++){Abandon(signal,audit);}
int64 pending=GC.LiveBytes();if(pending<=initial+8192){return 1;}
GC.Enable(true);GC.Collect();GC.Collect();
if(audit.cleanup!=0||signal.ready||GC.LiveBytes()>=pending/2){return 2;}
delete signal;delete audit;return 0;}
''')

    def test_await_non_protocol_and_async_ref_parameters_reject_without_overwrite(self):
        for name,source in {
            'plain-value':'int32 main(){return await 7;}',
            'ref-async':'using System.Threading.Tasks;async Task<int32> Bad(ref int32 value){return value;}int32 main(){return 0;}',
            'await-in-lock':PREFIX+'class Gate{}async Task<int32> Bad(Gate gate,Signal<int32> signal){lock(gate){return await signal;}}int32 main(){return 0;}',
        }.items():
            with self.subTest(name=name):
                path=self.work/f'{name}.krt';path.write_text(source);output=path.with_suffix('.kro');output.write_bytes(b'previous artifact')
                result=subprocess.run([str(COMPILER),'--linker',str(LINKER),path,'-c','-o',output],cwd=self.work,env=self.env,capture_output=True,text=True,timeout=60)
                self.assertNotEqual(result.returncode,0,result.stdout+result.stderr)
                diagnostics=result.stdout+result.stderr
                expected='E_SCOPED_RUNTIME' if name=='await-in-lock' else 'E_ASYNC'
                self.assertEqual(set(re.findall(r'\bE_[A-Z0-9_]+\b',diagnostics)),{expected},diagnostics)
                self.assertEqual(output.read_bytes(),b'previous artifact')

    def test_struct_receiver_managed_fixed_wide_state_survives_gc_async_disposal_and_faults(self):
        self.execute(PREFIX+'''using System.Collections.Generic;using System.GC;
class Payload{public int32 value;public byte[] bytes;}
class Audit{public int32 work;public int32 started;public int32 finished;public int32 total;}
struct Source{public Payload item;public Audit audit;public Signal<int32> signal;public Signal<int32> cleanup;
public int32 marks[3];public uint128 wide;
public async Task<uint128> Work(){try{marks[0]+=await signal;GC.Collect();
if(item.value!=7||item.bytes[0]!=31||item.bytes[7]!=37||marks[2]!=13||wide!=((uint128)1<<100)){throw 91;}
return wide+(uint128)marks[0];}finally{audit.work++;}}
public async IAsyncEnumerable<uint128> Values(bool fault){try{marks[0]+=await signal;GC.Collect();
if(item.value!=7||item.bytes[0]!=31||item.bytes[7]!=37||marks[2]!=13||wide!=((uint128)1<<100)){throw 92;}
yield return wide+(uint128)marks[0];if(fault){throw 77;}yield return wide+(uint128)(marks[0]+1);
}finally{audit.started++;int32 amount=await cleanup;
if(item.bytes[7]!=37||marks[2]!=13){throw 93;}audit.total+=marks[0]+marks[2]+amount;audit.finished++;}}}
Source Seed(Audit audit,Signal<int32> signal,Signal<int32> cleanup){Source result=default(Source);
result.item=new Payload();result.item.value=7;result.item.bytes=new byte[8];result.item.bytes[0]=31;result.item.bytes[7]=37;
result.audit=audit;result.signal=signal;result.cleanup=cleanup;result.marks[0]=5;result.marks[2]=13;result.wide=(uint128)1<<100;return result;}
Task<uint128> MakeTask(Audit audit,Signal<int32> signal,Signal<int32> cleanup){Source origin=Seed(audit,signal,cleanup);
var task=origin.Work();origin.item=null;origin.audit=null;origin.signal=null;origin.cleanup=null;origin.marks[0]=99;origin.marks[2]=0;origin.wide=0;return task;}
IAsyncEnumerable<uint128> MakeSequence(Audit audit,Signal<int32> signal,Signal<int32> cleanup){Source origin=Seed(audit,signal,cleanup);
var sequence=origin.Values(false);origin.item=null;origin.audit=null;origin.signal=null;origin.cleanup=null;
origin.marks[0]=99;origin.marks[2]=0;origin.wide=0;return sequence;}
IAsyncEnumerable<uint128> MakeFault(Audit audit,Signal<int32> signal,Signal<int32> cleanup){Source origin=Seed(audit,signal,cleanup);
var sequence=origin.Values(true);origin.item=null;origin.audit=null;origin.signal=null;origin.cleanup=null;
origin.marks[0]=99;origin.marks[2]=0;origin.wide=0;return sequence;}
int32 main(){GC.Enable(false);Audit audit=new Audit();Signal<int32> signal=new Signal<int32>();signal.value=3;
Signal<int32> cleanup=new Signal<int32>();cleanup.value=4;var task=MakeTask(audit,signal,cleanup);
GC.Enable(true);GC.Collect();GC.Collect();if(task.IsCompleted()){return 1;}signal.ready=true;
if(!task.Resume()||task.GetResult()!=((uint128)1<<100)+8||audit.work!=1){return 2;}task.Dispose();
signal.ready=false;var sequence=MakeSequence(audit,signal,cleanup);var cursor=sequence.GetAsyncEnumerator();delete sequence;
var move=cursor.MoveNextAsync();GC.Collect();if(move.IsCompleted()){return 3;}signal.ready=true;
if(!move.Resume()||!move.GetResult()||cursor.Current()!=((uint128)1<<100)+8){return 4;}move.Dispose();
var disposal=cursor.DisposeAsync();if(disposal.IsCompleted()||audit.started!=1||audit.finished!=0){return 5;}
GC.Collect();cleanup.ready=true;if(!disposal.Resume()){return 6;}disposal.GetResult();disposal.Dispose();
if(audit.started!=1||audit.finished!=1||audit.total!=25){return 7;}
cleanup.ready=false;var faults=MakeFault(audit,signal,cleanup);var broken=faults.GetAsyncEnumerator();delete faults;
var first=broken.MoveNextAsync();if(!first.GetResult()||broken.Current()!=((uint128)1<<100)+8){return 8;}first.Dispose();
var failure=broken.MoveNextAsync();if(failure.IsCompleted()||audit.started!=2||audit.finished!=1){return 9;}
GC.Collect();cleanup.ready=true;if(!failure.Resume()){return 10;}
for(int32 i=0;i<2;i++){try{failure.GetResult();return 11;}catch(int32 error){if(error!=77){return 12;}}}
failure.Dispose();var finish=broken.DisposeAsync();finish.GetResult();finish.Dispose();
int32 result=audit.work==1&&audit.started==2&&audit.finished==2&&audit.total==50?0:13;
delete signal;delete cleanup;delete audit;return result;}
''')
