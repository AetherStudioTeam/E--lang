"""Ordinary Kairote futures drive nonblocking sockets through a shared event loop."""
from Test.SelfHost.test_native_optimizer import NativeCompilerFixture


class AsyncIoTests(NativeCompilerFixture):
    def test_argument_validation_throws_int64_and_completed_dispose_returns_new_task(self):
        self.execute('''using System.Threading.Tasks;using System.Threading.EventLoop;using System.Threading.AsyncSocket;
int32 main(){
try{AsyncSocket.WaitReady(-1);return 1;}catch(int64 error){if(error!=-22){return 2;}}
EventLoop loop=new EventLoop();
Work missingWork=null;
try{loop.Schedule(missingWork);return 3;}catch(int64 error){if(error!=-22){return 4;}}
try{loop.WaitUntil(missingWork,0);return 5;}catch(int64 error){if(error!=-22){return 6;}}
try{loop.Run(-1);return 7;}catch(int64 error){if(error!=-22){return 8;}}
Task<int32> missingGeneric=null;
try{Run<int32>(missingGeneric);return 9;}catch(int64 error){if(error!=-22){return 10;}}
Task missingTask=null;
try{Run(missingTask);return 11;}catch(int64 error){if(error!=-22){return 12;}}
CompletedTask completed=new CompletedTask();
Task cleanup=completed.DisposeAsync();
if(cleanup==null){return 13;}
if(cleanup==completed){return 14;}
if(!cleanup.IsCompleted()){return 15;}
cleanup.GetResult();cleanup.Dispose();delete cleanup;delete completed;
loop.Dispose();delete loop;return 0;}
''')

    def test_event_loop_preserves_reentrant_schedule_and_fair_tick(self):
        self.execute('''using System.Threading.Tasks;using System.Threading.EventLoop;
class Audit{public int32 value;}
class Child:Work{public Audit audit;private bool done;
public bool IsCompleted(){return done;}public bool Resume(){audit.value++;done=true;return true;}}
class Parent:Work{public EventLoop loop;public Child child;private bool done;
public bool IsCompleted(){return done;}public bool Resume(){loop.Schedule(child);done=true;return true;}}
int32 main(){Audit audit=new Audit();Child child=new Child();child.audit=audit;
EventLoop loop=new EventLoop();Parent parent=new Parent();parent.loop=loop;parent.child=child;loop.Schedule(parent);
if(loop.Tick()!=1||audit.value!=0){return 1;}if(loop.Tick()!=0||audit.value!=1){return 2;}
loop.Dispose();delete loop;delete parent;delete child;delete audit;return 0;}
''')

    def test_two_socket_pairs_suspend_interleave_and_release_interest(self):
        self.execute('''using System.Sys;using System.Threading.Tasks;
using System.Threading.EventLoop;using System.Threading.AsyncSocket;
class Audit{public int32 total;public int32 cleanups;}
async Task<int32> ReadRequest(int64 fd,Audit audit){byte[] request=new byte[4];
try{var input=AsyncSocket.Read(fd,request,0,4);int64 count=await input;input.Dispose();
if(count!=1){return 90;}int32 value=request[0];audit.total+=value;return value;}
finally{audit.cleanups++;delete request;}}
int32 main(){int64 first=0;int64 second=0;int64 third=0;int64 fourth=0;
unsafe(using krt.mem;){int32* pair=stackalloc int32[2];if(Sys.Syscall(53,1,2049,0,(int64)pair,0,0)!=0){return 1;}
first=pair[0];second=pair[1];if(Sys.Syscall(53,1,2049,0,(int64)pair,0,0)!=0){return 2;}third=pair[0];fourth=pair[1];}
Audit audit=new Audit();EventLoop loop=new EventLoop();var a=ReadRequest(first,audit);var b=ReadRequest(third,audit);
loop.Schedule(a);loop.Schedule(b);if(loop.Tick()!=2||a.IsCompleted()||b.IsCompleted()){return 3;}
byte[] left=new byte[1];left[0]=7;var one=AsyncSocket.Write(second,left,0,1);loop.Schedule(one);
loop.WaitUntil(a,10);if(a.GetResult()!=7||!one.IsCompleted()||b.IsCompleted()){return 4;}
byte[] right=new byte[1];right[0]=35;var two=AsyncSocket.Write(fourth,right,0,1);loop.Schedule(two);loop.Run(10);
if(b.GetResult()!=35||audit.total!=42||audit.cleanups!=2||one.GetResult()!=1||two.GetResult()!=1){return 5;}
a.Dispose();b.Dispose();one.Dispose();two.Dispose();loop.Dispose();
var pending=AsyncSocket.Read(first,left,0,1);if(pending.Resume()){return 6;}pending.Dispose();
try{pending.GetResult();return 7;}catch(int64 error){if(error!=-125){return 8;}}
if(AsyncSocket.WaitReady(0)!=0){return 9;}delete pending;
Sys.Syscall(3,first,0,0,0,0,0);Sys.Syscall(3,second,0,0,0,0,0);Sys.Syscall(3,third,0,0,0,0,0);Sys.Syscall(3,fourth,0,0,0,0,0);
delete left;delete right;delete loop;delete audit;return 0;}
''')

    def test_partial_write_eof_timeouts_errors_and_finalizer_release(self):
        self.execute('''using System.Sys;using System.Threading.Tasks;using System.Threading.AsyncSocket;
int32 main(){int64 reader=0;int64 writer=0;
unsafe(using krt.mem;){int32* pair=stackalloc int32[2];if(Sys.Syscall(53,1,2049,0,(int64)pair,0,0)!=0){return 1;}
reader=pair[0];writer=pair[1];int32 capacity=4096;if(Sys.Syscall(54,writer,1,7,(int64)&capacity,4,0)!=0){return 2;}}
byte[] data=new byte[262144];byte[] packet=new byte[4096];for(int32 i=0;i<262144;i++){data[i]=(byte)(i%251);}
var output=AsyncSocket.Write(writer,data,0,262144,5000);if(output.Resume()||output.IsCompleted()){return 3;}
int64 received=0;int32 iterations=0;
while(received<262144&&iterations<10000){iterations++;output.Resume();var input=AsyncSocket.Read(reader,packet,0,4096,5000);
if(input.Resume()){int64 count=input.GetResult();if(count<=0){return 4;}
for(int32 i=0;i<count;i++){if(packet[i]!=(byte)((received+i)%251)){return 5;}}received+=count;}
input.Dispose();delete input;}
if(received!=262144||!output.IsCompleted()||output.GetResult()!=262144){return 6;}output.Dispose();delete output;
var timeout=AsyncSocket.Read(reader,packet,0,1,0);if(!timeout.Resume()){return 7;}
try{timeout.GetResult();return 8;}catch(int64 error){if(error!=-110){return 9;}}delete timeout;
var pending=AsyncSocket.Read(reader,packet,0,1);if(pending.Resume()){return 10;}delete pending;
if(AsyncSocket.WaitReady(0)!=0){return 11;}
Sys.Syscall(3,writer,0,0,0,0,0);var eof=AsyncSocket.Read(reader,packet,0,1);
if(!eof.Resume()||eof.GetResult()!=0){return 12;}delete eof;Sys.Syscall(3,reader,0,0,0,0,0);
var closed=AsyncSocket.Read(reader,packet,0,1);if(!closed.Resume()){return 13;}
try{closed.GetResult();return 14;}catch(int64 error){if(error!=-9){return 15;}}delete closed;
try{AsyncSocket.Read(0,packet,-1,2);return 16;}catch(int64 error){if(error!=-22){return 17;}}
try{AsyncSocket.Write(0,packet,4095,2);return 18;}catch(int64 error){if(error!=-22){return 19;}}
delete data;delete packet;return 0;}
''')

    def test_accept_owns_only_unobserved_connections(self):
        self.execute('''using System.Sys;using System.Threading.Tasks;using System.Threading.AsyncSocket;
struct Address{public uint16 family;public uint16 port;public uint32 address;public byte zero[8];}
int32 main(){int64 listener=Sys.Syscall(41,2,526337,0,0,0,0);if(listener<0){return 1;}
Address address=default(Address);address.family=2;address.address=16777343;
unsafe(using krt.mem;){if(Sys.Syscall(49,listener,(int64)&address,16,0,0,0)!=0||Sys.Syscall(50,listener,4,0,0,0,0)!=0){return 2;}
int32 size=16;if(Sys.Syscall(51,listener,(int64)&address,(int64)&size,0,0,0)!=0){return 3;}}
var waiting=AsyncSocket.Accept(listener,0);if(!waiting.Resume()){return 4;}
try{waiting.GetResult();return 5;}catch(int64 error){if(error!=-110){return 6;}}delete waiting;
int64 client=Sys.Syscall(41,2,526337,0,0,0,0);
unsafe(using krt.mem;){int64 result=Sys.Syscall(42,client,(int64)&address,16,0,0,0);if(result!=0&&result!=-115){return 7;}}
var accept=AsyncSocket.Accept(listener,1000);while(!accept.Resume()){AsyncSocket.WaitReady(1);}int64 accepted=accept.GetResult();
accept.Dispose();delete accept;if(Sys.Syscall(72,accepted,1,0,0,0,0)<0){return 8;}
Sys.Syscall(3,client,0,0,0,0,0);Sys.Syscall(3,accepted,0,0,0,0,0);
client=Sys.Syscall(41,2,526337,0,0,0,0);
unsafe(using krt.mem;){int64 result=Sys.Syscall(42,client,(int64)&address,16,0,0,0);if(result!=0&&result!=-115){return 9;}}
var abandoned=AsyncSocket.Accept(listener,1000);while(!abandoned.Resume()){AsyncSocket.WaitReady(1);}delete abandoned;
byte[] storage=new byte[1];var input=AsyncSocket.Read(client,storage,0,1,1000);while(!input.Resume()){AsyncSocket.WaitReady(1);}
if(input.GetResult()!=0){return 10;}delete input;delete storage;Sys.Syscall(3,client,0,0,0,0,0);
var pending=AsyncSocket.Accept(listener);if(pending.Resume()){return 11;}delete pending;
if(AsyncSocket.WaitReady(0)!=0){return 12;}Sys.Syscall(3,listener,0,0,0,0,0);return 0;}
''')
