"""Pinning and monitors follow lexical cleanup through every exit edge."""
import re
import subprocess
from Test.SelfHost.test_native_optimizer import NativeCompilerFixture


class ScopedRuntimeTests(NativeCompilerFixture):
    def test_fixed_arrays_strings_struct_fields_and_exception_cleanup(self):
        self.execute('''
struct Packet{public byte payload[4];public uint128 wide;}
int32 Read(byte[] value){unsafe(using krt.mem;){fixed(byte* p=value){p[2]=42;return p[2];}}}
int32 main(){byte[] bytes=new byte[4];if(Read(bytes)!=42||bytes[2]!=42){return 1;}
Packet packet=default(Packet);packet.payload[1]=7;packet.wide=(uint128)1<<100;
unsafe(using krt.mem;){fixed(byte* p=packet.payload){p[1]+=5;}
fixed(uint128* p=packet.wide){p[0]+=3;}
fixed(char* text="site"){if(text[0]!='s'||text[3]!='e'){return 2;}}
try{fixed(byte* p=bytes){p[0]=11;throw 17;}}catch(int32 error){if(error!=17){return 3;}}}
int32 result=packet.payload[1]==12&&packet.wide==((uint128)1<<100)+3&&bytes[0]==11?0:4;delete bytes;return result;}
''')

    def test_lock_evaluates_once_reenters_and_releases_after_throw_return_and_loop_exit(self):
        self.execute('''
class Gate{public int32 count;}
Gate Select(Gate gate,ref int32 calls){calls++;return gate;}
int32 Locked(Gate gate){lock(gate){gate.count++;return 42;}}
int32 main(){Gate gate=new Gate();int32 calls=0;
try{lock(Select(gate,ref calls)){lock(gate){gate.count++;throw 19;}}}catch(int32 error){if(error!=19){return 1;}}
if(calls!=1||Locked(gate)!=42){return 2;}
for(int32 i=0;i<4;i++){lock(gate){gate.count++;if(i==0){continue;}if(i==2){break;}}}
lock(gate){gate.count++;}int32 result=gate.count==6?0:3;delete gate;return result;}
''')

    def test_pinned_pointer_cannot_escape_its_scope(self):
        from Test.SelfHost.test_native_optimizer import COMPILER, LINKER
        for name,source in {
            'return':'byte* Bad(byte[] value){unsafe(using krt.mem;){fixed(byte* p=value){return p;}}}',
            'outer':'void Bad(byte[] value){unsafe(using krt.mem;){byte* result=(byte*)0;fixed(byte* p=value){result=p;}}}',
            'heap':'class Box{public byte* value;}void Bad(byte[] value,Box box){unsafe(using krt.mem;){fixed(byte* p=value){box.value=p;}}}',
            'cast':'int64 Bad(byte[] value){unsafe(using krt.mem;){fixed(byte* p=value){return (int64)(p+1);}}}',
        }.items():
            with self.subTest(name=name):
                path=self.work/f'pin-escape-{name}.krt';path.write_text(source+'int32 main(){return 0;}')
                output=self.work/'preserved.kro';output.write_bytes(b'previous artifact')
                result=subprocess.run([str(COMPILER),'--linker',str(LINKER),str(path),'-c','-o',str(output)],
                                      cwd=self.work,env=self.env,capture_output=True,text=True,timeout=60)
                self.assertNotEqual(result.returncode,0,result.stdout+result.stderr)
                diagnostics=result.stdout+result.stderr
                self.assertEqual(set(re.findall(r'\bE_[A-Z0-9_]+\b',diagnostics)),{'E_SCOPED_RUNTIME'},diagnostics)
                self.assertEqual(output.read_bytes(),b'previous artifact')

    def test_using_resource_disposes_exactly_once_for_all_exit_edges(self):
        self.execute('''
class Audit{public int32 log;}
struct Resource{public Audit audit;public void Dispose(){audit.log++;}}
int32 Early(Resource resource){using(Resource owned=resource){return 42;}}
int32 main(){Audit audit=new Audit();Resource resource=default(Resource);resource.audit=audit;
if(Early(resource)!=42||audit.log!=1){return 1;}
try{using(resource){throw 17;}}catch(int32 error){if(error!=17||audit.log!=2){return 2;}}
for(int32 i=0;i<3;i++){using(resource){if(i==0){continue;}if(i==1){break;}}}
Resource missing=default(Resource);missing.audit=audit;using(missing){}
int32 result=audit.log==5?0:3;delete audit;return result;}
''')
