"""Registered callbacks own callable environments and release them exactly once."""
from Test.SelfHost.test_native_optimizer import NativeCompilerFixture


class ManagedFinalizerTests(NativeCompilerFixture):
    def test_capture_clone_survives_deleted_callable_and_source_scope(self):
        self.execute('''class Audit{public int32 value;}
void Register(byte[] storage,Audit audit){int32 captured=7;
fn(int64)->void callback=function(int64 pointer){unsafe(using krt.mem;){byte* bytes=(byte*)pointer;audit.value=captured+bytes[1];}};
__krt_register_finalizer((int64)storage,callback);delete callback;}
int32 main(){Audit audit=new Audit();byte[] storage=new byte[3];storage[1]=35;Register(storage,audit);
if(audit.value!=0){return 1;}delete storage;int32 result=audit.value==42?0:2;delete audit;return result;}
''')

    def test_callback_replacement_unregister_and_null_allocation(self):
        self.execute('''class Audit{public int32 value;}
int32 main(){Audit audit=new Audit();byte[] first=new byte[1];
fn(int64)->void old=function(int64 pointer){audit.value+=100;};
fn(int64)->void current=function(int64 pointer){audit.value+=7;};
__krt_register_finalizer((int64)first,old);__krt_register_finalizer((int64)first,current);delete old;delete current;
delete first;if(audit.value!=7){return 1;}byte[] second=new byte[1];
fn(int64)->void canceled=function(int64 pointer){audit.value+=1000;};__krt_register_finalizer((int64)second,canceled);
unsafe(using krt.mem;){__krt_register_finalizer((int64)second,(fn(int64)->void)0);}
delete canceled;delete second;__krt_register_finalizer(0,function(int64 pointer){audit.value++;});
int32 result=audit.value==7?0:2;delete audit;return result;}
''')

    def test_throwing_callback_releases_storage_and_runs_once(self):
        self.execute('''class Audit{public int32 count;}
int32 main(){Audit audit=new Audit();byte[] storage=new byte[3];
fn(int64)->void callback=function(int64 pointer){audit.count++;throw 17;};__krt_register_finalizer((int64)storage,callback);delete callback;
try{delete storage;return 1;}catch(int32 error){if(error!=17||audit.count!=1){return 2;}}
byte[] reused=new byte[3];reused[1]=42;int32 result=reused[1]==42&&audit.count==1?0:3;delete reused;delete audit;return result;}
''')

    def test_callback_self_pin_keeps_payload_alive_until_callback_returns(self):
        self.execute('''class Audit{public int32 value;}
int32 main(){Audit audit=new Audit();byte[] storage=new byte[64];storage[0]=42;
__krt_register_finalizer((int64)storage,function(int64 pointer){unsafe(using krt.mem;){
byte[] borrowed=(byte[])pointer;fixed(byte* pinned=borrowed){if(pinned[0]!=42){throw 91;}}
byte[] replacement=new byte[64];replacement[0]=99;audit.value=((byte*)pointer)[0];delete replacement;}});
delete storage;int32 result=audit.value==42?0:1;delete audit;return result;}
''')

    def test_callback_self_monitor_keeps_object_alive_until_callback_returns(self):
        self.execute('''class Audit{public int32 value;}class Storage{public int32 value;public byte padding[48];}
int32 main(){Audit audit=new Audit();Storage storage=new Storage();storage.value=42;
__krt_register_finalizer((int64)storage,function(int64 pointer){unsafe(using krt.mem;){
Storage borrowed=(Storage)pointer;lock(borrowed){if(borrowed.value!=42){throw 91;}}
Storage replacement=new Storage();replacement.value=99;audit.value=borrowed.value;delete replacement;}});
delete storage;int32 result=audit.value==42?0:1;delete audit;return result;}
''')
