"""Exercise managed liveness, cycles, finalizers and allocation reuse."""
from Test.SelfHost.test_native_optimizer import NativeCompilerFixture


class ManagedGcTests(NativeCompilerFixture):
    def test_collecting_an_empty_heap_is_a_successful_collection(self):
        self.execute('''using System.GC;
int32 main(){int64 first=GC.CollectionCount();int64 failures=GC.SnapshotFailures();
GC.Collect();GC.Collect();
if(GC.CollectionCount()!=first+2||GC.SnapshotFailures()!=failures){return 1;}
byte[] bytes=new byte[17];delete bytes;first=GC.CollectionCount();GC.Collect();
return GC.CollectionCount()==first+1&&GC.SnapshotFailures()==failures?0:2;}
''')

    def test_collects_cycles_without_losing_live_graph_or_global(self):
        self.execute('''using System.GC;using System;
class Node{public Node next;public int32 value;}
static Node saved;
void Garbage(){int32 i=0;while(i<128){Node a=new Node();Node b=new Node();a.next=b;b.next=a;a.value=i;i++;}}
void Save(){saved=new Node();saved.value=42;saved.next=new Node();saved.next.value=7;}
int32 main(){GC.Enable(false);Save();Node live=new Node();live.value=19;live.next=new Node();live.next.value=23;
Garbage();int64 before=GC.LiveBytes();GC.Enable(true);GC.Collect();
if(GC.CollectionCount()==0||GC.LiveBytes()>=before/2){return 1;}
if(saved.value!=42||saved.next.value!=7||live.value+live.next.value!=42){return 2;}
saved=null;delete live.next;delete live;GC.Collect();return 0;}
''')

    def test_interior_pointer_and_captured_environment_are_roots(self):
        self.execute('''using System.GC;using System;
fn()->int32 Capture(){byte[] bytes=new byte[32];bytes[9]=42;return function(){return bytes[9];};}
int32 main(){fn()->int32 callback=Capture();byte[] bytes=new byte[64];bytes[17]=19;
unsafe(using krt.mem;){byte* interior=(byte*)((int64)bytes+17);bytes=null;GC.Collect();
if(interior[0]!=19||callback()!=42){return 1;}}
delete callback;GC.Collect();return 0;}
''')

    def test_caller_register_and_spilled_roots_survive_nested_collection(self):
        self.execute('''using System.GC;using System;
void Collect(){GC.Collect();}
int32 Verify(){byte[] first=new byte[33];byte[] second=new byte[65];
byte[] third=new byte[129];byte[] fourth=new byte[257];
first[3]=7;second[5]=11;third[9]=13;fourth[17]=19;
unsafe(using krt.mem;){int64* frame=stackalloc int64[3];frame[0]=(int64)first;
frame[1]=(int64)third;frame[2]=(int64)fourth;Collect();
if(((byte*)frame[0])[3]!=7||((byte*)frame[1])[9]!=13||((byte*)frame[2])[17]!=19){return 1;}}
return first[3]+second[5]+third[9]+fourth[17]==50?0:2;}
int32 main(){GC.Enable(false);int32 result=Verify();GC.Enable(true);
result=Verify();GC.Collect();return result;}
''')

    def test_finalization_is_once_and_resurrection_preserves_object(self):
        self.execute('''using System.GC;using System;
static int32 finalized;static byte[] resurrected;
void Register(){byte[] bytes=new byte[17];bytes[3]=42;
__krt_register_finalizer((int64)bytes,function(int64 pointer){finalized++;unsafe(using krt.mem;){resurrected=(byte[])pointer;}});}
void Collect(){GC.Collect();}
int32 main(){Register();Collect();Collect();
if(finalized!=1||resurrected==null||resurrected[3]!=42){return 1;}
Collect();if(finalized!=1||resurrected[3]!=42){return 2;}
resurrected=null;Collect();Collect();return finalized==1?0:3;}
''')

    def test_throwing_finalizer_does_not_disable_collection(self):
        self.execute('''using System.GC;using System;
static int32 finalized;
void Register(){byte[] bytes=new byte[17];__krt_register_finalizer((int64)bytes,function(int64 pointer){finalized++;throw 73;});}
int32 main(){Register();GC.Collect();GC.Collect();int64 count=GC.CollectionCount();GC.Collect();
return finalized==1&&GC.FinalizerErrors()==1&&GC.CollectionCount()>count?0:1;}
''')

    def test_manual_delete_updates_statistics_and_reused_payload_is_zero(self):
        self.execute('''using System.GC;using System;
int32 main(){GC.Enable(false);int64 bytes=GC.LiveBytes();int64 objects=GC.LiveObjects();
byte[] storage=new byte[33];storage[0]=99;storage[32]=77;
if(GC.LiveBytes()!=bytes+33||GC.LiveObjects()!=objects+1){return 1;}
delete storage;if(GC.LiveBytes()!=bytes||GC.LiveObjects()!=objects){return 2;}
byte[] reused=new byte[33];int32 i=0;while(i<33){if(reused[i]!=0){return 3;}i++;}
delete reused;return 0;}
''')

    def test_automatic_collection_bounds_unreachable_heap_growth(self):
        self.execute('''using System.GC;using System;
void Allocate(){int32 i=0;while(i<96){byte[] bytes=new byte[1048576];bytes[0]=(byte)i;i++;}}
int32 main(){Allocate();if(GC.CollectionCount()==0){return 1;}GC.Collect();
return GC.LiveBytes()<8388608?0:2;}
''', levels=(0, 2, 3))

    def test_global_inline_fixed_array_wide_and_closure_roots_survive_until_cleared(self):
        self.execute('''using System.GC;
class Node{public int32 value;}
struct Packet{public Node node;public Node items[2];public uint128 wide;}
int32 Empty(){return 0;}
static Packet saved;static fn()->int32 reader=&Empty;static int32 finalized;
Node MakeNode(int32 value){Node node=new Node();node.value=value;
__krt_register_finalizer((int64)node,function(int64 pointer){finalized++;});return node;}
Packet MakePacket(){Packet packet=default(Packet);packet.node=MakeNode(19);
packet.items[0]=MakeNode(23);packet.items[1]=MakeNode(29);
packet.wide=((uint128)1<<100)+37;return packet;}
fn()->int32 MakeReader(){Node captured=MakeNode(31);return function(){return captured.value;};}
void Initialize(){saved=MakePacket();reader=MakeReader();}
int32 Verify(){if(finalized!=0){return 1;}
return saved.node.value==19&&saved.items[0].value==23&&saved.items[1].value==29&&
saved.wide==(((uint128)1<<100)+37)&&reader()==31?0:2;}
void Clear(){delete reader;reader=&Empty;saved=default(Packet);}
int32 main(){Initialize();GC.Collect();GC.Collect();if(Verify()!=0){return 1;}
Clear();GC.Collect();GC.Collect();if(finalized!=4){return 2;}
GC.Collect();return finalized==4?0:3;}
''')
