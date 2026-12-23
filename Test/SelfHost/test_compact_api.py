"""Public compiler object API: typed binding, compatible encoding and full programs."""
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile

from Test.SelfHost.test_native_optimizer import COMPILER, LINKER, ROOT, NativeCompilerFixture
from Test.SelfHost.test_native_linking import read_object


def abi_entry_source():
    return '.text\n.global _start\n.type _start,@function\n_start:\n    andq $-16,%rsp\n    call main\n    movl %eax,%edi\n    movl $60,%eax\n    syscall\n.size _start,.-_start\n.section .note.GNU-stack,"",@progbits\n'


def public_object_fields():
    text=(ROOT/'SelfHost/Compiler/Backend/Kro/KroBackend.krt').read_text()
    text=text.split('class KrtKroObject {',1)[1].split('\n}',1)[0]
    return re.findall(r'^    public ([^;]+) (\w+);$',text,re.M)


def callable_harness():
    # These are the production compiler components, including the public API.
    # The CLI main is replaced by a client of that API; no compiler code is
    # reproduced in Python and no program is selected by name or text.
    source='\n'.join(path.read_text() for path in sorted((ROOT/'SelfHost').rglob('*.krt')) if path.name not in ('Main.krt','project.krt'))
    fields=public_object_fields()
    main=r'''
int32 main(){
    KrtDriverQuiet=true;
    KrtDriverBuffer input=new KrtDriverBuffer();KrtDriverBuffer request=new KrtDriverBuffer();
    if(!KrtDriverReadFile((int64)"program.krt",input)||!KrtDriverReadFile((int64)"request.txt",request)||request.length!=2){return 1;}
    bool expected=false;
    unsafe(using krt.mem;){KrtDriverOptimization=((byte*)request.data)[0]-48;expected=((byte*)request.data)[1]==43;}
    KrtNativeModule previous_module=new KrtNativeModule();
    KrtCompilerDiagnostics previous_diagnostics=new KrtCompilerDiagnostics();
    KrtDriverLastModule=previous_module;KrtDriverArtifactTarget=4;
    KrtDriverInterfaceOnly=true;KrtCurrentDiagnostics=previous_diagnostics;
    KrtKroObject output=new KrtKroObject();KrtKroObject unchanged=new KrtKroObject();
'''
    for index,(typ,name) in enumerate(fields,1):
        value=(f'new {typ[:-2]}[1]' if typ.endswith('[]') else
               ('previous_module' if typ=='KrtNativeModule' else str(index+100)))
        main+=f'    output.{name}={value}; unchanged.{name}=output.{name};\n'
    main+=r'''
    bool accepted=KrtCompileSource((string)input.data,(int32)input.length,output);
    if(accepted!=expected){return 2;}
    if(KrtDriverArtifactTarget!=4||!KrtDriverInterfaceOnly||KrtDriverLastModule!=previous_module||
       KrtCurrentDiagnostics!=previous_diagnostics){return 3;}
    if(!accepted){
'''
    main+=''.join(f'        if(output.{name}!=unchanged.{name}){{return 4;}}\n' for _,name in fields)
    main+=r'''
        if(KrtDriverLastErrorCode==0){return 5;}
        if(KrtCompileSourceToPath((string)input.data,(int32)input.length,"path.kro")){return 6;}
        int64 fd=__KrtHostOpen((int64)"fd.kro",1,420);if(fd<0){return 7;}
        bool fd_accepted=KrtCompileSourceToFd((string)input.data,(int32)input.length,fd);
        int32 closed=__KrtHostClose(fd);if(fd_accepted||closed!=0){return 8;}
        return 0;
    }
    if(!KrtKroObjectIsValid(output)||output.magic!=5198411||output.version!=2||output.architecture!=34404||
       !KrtKroWriteObjectToPath(output,"object.kro")){return 9;}
    if(!KrtCompileSourceToPath((string)input.data,(int32)input.length,"path.kro")){return 10;}
    int64 fd=__KrtHostOpen((int64)"fd.kro",577,420);if(fd<0){return 11;}
    bool fd_accepted=KrtCompileSourceToFd((string)input.data,(int32)input.length,fd);
    int32 closed=__KrtHostClose(fd);if(!fd_accepted||closed!=0){return 12;}
    if(KrtDriverArtifactTarget!=4||!KrtDriverInterfaceOnly||KrtDriverLastModule!=previous_module||
       KrtCurrentDiagnostics!=previous_diagnostics){return 13;}
    return 0;
}
'''
    return source+'\n'+main


class CompactApiTests(NativeCompilerFixture):
    @classmethod
    def setUpClass(cls):
        super().setUpClass()
        artifact_root=os.environ.get('SELFHOST_TEST_ARTIFACT_DIR')
        if artifact_root:
            work=Path(artifact_root).resolve()/'compact-api-callable-fixture'
            work.mkdir(parents=True,exist_ok=False)
        else:
            directory=tempfile.TemporaryDirectory(prefix='krt-compact-api-fixture-')
            cls.addClassCleanup(directory.cleanup)
            work=Path(directory.name)
        cls.harness_work=work;cls.harness=work/'callable-compiler'
        source=work/'CallableCompiler.krt';source.write_text(callable_harness())
        argv=[str(COMPILER),'--linker',str(LINKER),'-O2',str(source),'-o',str(cls.harness)]
        result=subprocess.run(argv,cwd=work,env=dict(os.environ,PATH='',KAIROTE_ROOT=str(ROOT)),capture_output=True,timeout=900)
        (work/'build.stdout').write_bytes(result.stdout);(work/'build.stderr').write_bytes(result.stderr)
        (work/'build.json').write_text(json.dumps({'argv':argv,'returncode':result.returncode,
             'compiler_sha256':hashlib.sha256(COMPILER.read_bytes()).hexdigest(),
             'source_sha256':hashlib.sha256(source.read_bytes()).hexdigest()},indent=2)+'\n')
        if result.returncode!=0:
            raise AssertionError((result.stdout+result.stderr).decode(errors='replace'))
        cls.harness.chmod(0o755)
        # Compact raw objects expose a callable main. A real System V caller
        # supplies process startup without altering their byte/ABI contract.
        cc=shutil.which('cc') or next((path for path in ('/usr/bin/cc','/bin/cc') if Path(path).is_file()),None)
        if cc is None:
            raise AssertionError('a host C assembler driver is required for the ABI caller')
        cc=Path(cc)
        assembly=work/'Entry.S';assembly.write_text(abi_entry_source())
        cls.entry_object=work/'Entry.o'
        result=subprocess.run([str(cc),'-c',str(assembly),'-o',str(cls.entry_object)],cwd=work,
                              env=dict(os.environ,PATH=f'{cc.parent}:/usr/bin:/bin'),capture_output=True,timeout=15)
        (work/'entry-build.stdout').write_bytes(result.stdout);(work/'entry-build.stderr').write_bytes(result.stderr)
        (work/'entry-build.json').write_text(json.dumps({'argv':[str(cc),'-c',str(assembly),'-o',str(cls.entry_object)],
             'returncode':result.returncode,'assembler_driver_sha256':hashlib.sha256(cc.read_bytes()).hexdigest(),
             'source_sha256':hashlib.sha256(assembly.read_bytes()).hexdigest()},indent=2)+'\n')
        if result.returncode!=0:
            raise AssertionError((result.stdout+result.stderr).decode(errors='replace'))

    def api(self,name,source,level,accepted=True,expected=0,text_size=None,text_bytes=None):
        directory=self.work/f'{name}-o{level}';directory.mkdir()
        (directory/'program.krt').write_text(source)
        (directory/'request.txt').write_text(str(level)+('+' if accepted else '-'))
        sentinel=b'previous object bytes remain intact\x00\xff'
        for output in ('path.kro','fd.kro'):(directory/output).write_bytes(sentinel)
        result=self.run_process([str(self.harness)],cwd=directory,env=self.env,
            metadata={'public_api':True,'optimization':level,'accepted':accepted},capture_output=True,timeout=15)
        self.assertEqual(result.returncode,0,result.stdout+result.stderr)
        if not accepted:
            self.assertFalse((directory/'object.kro').exists())
            for output in ('path.kro','fd.kro'):self.assertEqual((directory/output).read_bytes(),sentinel)
            self.assertFalse(list(directory.glob('.krt-output-*')))
            return
        payload=(directory/'object.kro').read_bytes()
        self.assertEqual(payload,(directory/'path.kro').read_bytes())
        self.assertEqual(payload,(directory/'fd.kro').read_bytes())
        self.assertFalse(list(directory.glob('.krt-output-*')))
        header=struct.unpack_from('<16I',payload)
        entries=[item for name,item in read_object(directory/'object.kro')[1] if name=='main']
        self.assertEqual(len(entries),1)
        self.assertEqual(entries[0][3:6],(1,1,1))
        self.assertEqual(entries[0][1],header[3])
        self.assertEqual(header[:3],(5198411,2,0))
        if text_size is not None:self.assertEqual(header[4],text_size)
        if text_bytes is not None:self.assertEqual(payload[64:64+header[4]],text_bytes)
        binary=directory/'linked'
        link=self.run_process([str(LINKER),str(directory/'object.kro'),str(self.entry_object),'--target','elf','-o',str(binary)],
            cwd=directory,env=self.env,capture_output=True,timeout=10)
        self.assertEqual(link.returncode,0,link.stdout+link.stderr);binary.chmod(0o755)
        run=self.run_process([str(binary)],cwd=directory,env=self.env,
             metadata={'target':'native','optimization':level},capture_output=True,timeout=15)
        self.assertEqual(run.returncode,expected,run.stdout+run.stderr)

    def test_original_compact_object_shapes_keep_bytes_and_abi(self):
        cases=(
            ('constant','int32 main(){return 7;}',7,6,bytes.fromhex('b807000000c3')),
            ('unused-helper','int32 Spare(){return 99;}int32 main(){return 7;}',7,6,bytes.fromhex('b807000000c3')),
            ('zero-argument','int32 Obtain(){return 7;}int32 main(){return Obtain();}',7,20,bytes.fromhex('b807000000c3e8f5ffffff89c7b83c0000000f05')),
            ('zero-reversed','int32 main(){return Obtain();}int32 Obtain(){return 7;}',7,20,bytes.fromhex('b807000000c3e8f5ffffff89c7b83c0000000f05')),
            ('one-argument','int32 Echo(int32 value){return value;}int32 main(){return Echo(7);}',7,22,bytes.fromhex('8bc7c3bf07000000e8f3ffffff89c7b83c0000000f05')),
            ('one-reversed','int32 main(){return Echo(7);}int32 Echo(int32 value){return value;}',7,22,bytes.fromhex('8bc7c3bf07000000e8f3ffffff89c7b83c0000000f05')),
            ('two-arguments','int32 Pick(int32 first,int32 second){return second;}int32 main(){return Pick(7,9);}',9,27,bytes.fromhex('89f0c3bf07000000be09000000e8eeffffff89c7b83c0000000f05')),
            ('unused-types','enum Flag{Off=0,On=1}class Marker{public int32 value;}int32 main(){return 7;}',7,6,bytes.fromhex('b807000000c3')),
            ('local','int32 main(){int32 x=5;return x;}',5,16,bytes.fromhex('554889e5c745f8050000008b45f85dc3')),
        )
        for level in range(4):
            for name,source,expected,size,text in cases:
                with self.subTest(level=level,name=name):self.api(name,source,level,expected=expected,text_size=size,text_bytes=text)

    def test_bound_overload_and_parameter_identity_determine_actual_result(self):
        cases=(
            ('first','int32 Choose(int32 first,int32 second){return first;}int32 main(){return Choose(7,9);}',7),
            ('second-high-byte','int32 Choose(int32 first,int32 second){return second;}int32 main(){return Choose(7,305419896);}',120),
            ('overload','int32 Choose(){return 7;}int32 Choose(int32 input){return 11;}int32 main(){return Choose(3);}',11),
            ('overload-reversed','int32 Choose(int32 input){return 11;}int32 Choose(){return 7;}int32 main(){return Choose(3);}',11),
            ('named','int32 Choose(int32 first,int32 second){return first;}int32 main(){return Choose(second:9,first:7);}',7),
            ('int32-local-wrap','int32 main(){int32 value=2147483647;value=value+1;return value==-2147483648?0:1;}',0),
            ('narrow-cast','int32 main(){return (int8)255==-1?0:1;}',0),
            ('typed-condition','int32 main(){if((2147483647+1)>0){return 1;}else{return 0;}}',1),
        )
        for level in range(4):
            for name,source,expected in cases:
                with self.subTest(level=level,name=name):self.api(name,source,level,expected=expected)

    def test_bound_public_names_link_from_another_module_and_private_names_stay_local(self):
        for level in range(4):
            with self.subTest(level=level):
                source='public int32 BoundAnswer(){return 42;}int32 main(){return BoundAnswer();}'
                self.api('public-bound-name',source,level,expected=42,text_size=20,
                    text_bytes=bytes.fromhex('b82a000000c3e8f5ffffff89c7b83c0000000f05'))
                provider=self.work/f'public-bound-name-o{level}'/'object.kro'
                symbols=read_object(provider)[1]
                self.assertEqual([name for name,_ in symbols],['_KRT1$BoundAnswer$$i32','main'])
                self.assertTrue(all(item[3:6]==(1,1,1) for _,item in symbols))
                path=self.work/f'consumer-o{level}.krt'
                path.write_text('extern int32 BoundAnswer();public int32 Through(){return BoundAnswer();}')
                consumer=path.with_suffix('.kro')
                self.command(path,f'-O{level}','-c','-o',consumer)
                _,consumer_symbols,relocations=read_object(consumer)
                undefined=[(index,name) for index,(name,item) in enumerate(consumer_symbols) if item[3]==0]
                self.assertEqual([name for _,name in undefined],['_KRT1$BoundAnswer$$i32'])
                selected=[record for record in relocations if record[1]==undefined[0][0]]
                self.assertEqual(len(selected),1)
                self.assertEqual(selected[0][2:],(3,0))
                for order,objects in enumerate(((provider,consumer),(consumer,provider))):
                    binary=self.work/f'bound-two-module-o{level}-{order}'
                    self.command(*objects,'-o',binary)
                    result=self.run_process([str(binary)],cwd=self.work,env=self.env,capture_output=True,timeout=15)
                    self.assertEqual(result.returncode,42,result.stdout+result.stderr)
                self.api('private-bound-name','private int32 Hidden(){return 7;}int32 main(){return Hidden();}',
                    level,expected=7,text_size=20)
                private_symbols=read_object(self.work/f'private-bound-name-o{level}'/'object.kro')[1]
                self.assertEqual(private_symbols[0][0],'_KRT1$Hidden$$i32$local0')
                self.assertEqual(private_symbols[0][1][3:6],(1,0,1))
                self.assertEqual(private_symbols[1][0],'main')

    def test_full_binding_rejects_invalid_programs_and_preserves_all_outputs(self):
        cases=(
            ('missing-argument','int32 Need(int32 value){return 7;}int32 main(){return Need();}'),
            ('extra-argument','int32 Need(){return 7;}int32 main(){return Need(1);}'),
            ('void-value','void Need(){return 7;}int32 main(){return Need();}'),
            ('void-use','void Need(){}int32 main(){return Need();}'),
            ('missing-return-value','int32 Need(){return;}int32 main(){return Need();}'),
            ('missing-return-path','int32 Need(int32 value){if(value>0){return 7;}}int32 main(){return Need(1);}'),
            ('wrong-argument','int32 Need(int32 value){return value;}int32 main(){return Need("wrong");}'),
            ('ambiguous-overload','int32 Need(int32 value){return 7;}int32 Need(int32 value){return 9;}int32 main(){return Need(1);}'),
            ('dead-invalid-helper','int32 Unused(){return Missing();}int32 main(){return 7;}'),
            ('trailing-effect','int32 Need(){return 7;Missing();}int32 main(){return Need();}'),
        )
        for level in range(4):
            for name,source in cases:
                with self.subTest(level=level,name=name):self.api(name,source,level,accepted=False)

    def test_argument_body_and_global_side_effects_use_complete_native_pipeline(self):
        cases=(
            ('argument-effect','static int32 count=0;int32 Tick(){count+=1;return 99;}int32 Ignore(int32 value){return 7;}int32 main(){int32 result=Ignore(Tick());return result==7&&count==1?0:1;}'),
            ('helper-effect','static int32 count=0;int32 Read(){count+=1;return 7;}int32 main(){int32 value=Read();return value==7&&count==1?0:1;}'),
            ('global-initializer','int32 Make(){return 19;}static int32 initialized=Make();int32 main(){return initialized==19?0:1;}'),
            ('rodata-and-callback','int32 Read(string value){return value.Length==5?42:1;}int32 main(){fn(string)->int32 callback=&Read;return callback("hello")==42?0:1;}'),
            ('true-object-target','int32 main(){return __krt_target_windows()?1:0;}'),
        )
        for level in range(4):
            for name,source in cases:
                with self.subTest(level=level,name=name):self.api(name,source,level)

    def test_typed_struct_closure_and_callback_business_programs(self):
        cases=(
            ('struct-value-ref-callback',r'''struct Pair{int64 x;int64 y;}
Pair Change(Pair value){value.x+=100;return value;}void Mutate(ref Pair value){value.y+=9;}
Pair Through(fn(Pair)->Pair callback,Pair value){return callback(value);}
int32 main(){Pair original=default(Pair);original.x=7;original.y=11;fn(Pair)->Pair callback=&Change;
Pair changed=Through(callback,original);Mutate(ref original);
return original.x==7&&original.y==20&&changed.x==107&&changed.y==11?0:1;}'''),
            ('shared-closure-cell',r'''struct Pair{fn(int32)->int32 add;fn()->int32 read;}
Pair Make(int32 initial){int32 value=initial;Pair callbacks=default(Pair);
callbacks.add=function(int32 amount)=>{value+=amount;return value;};callbacks.read=function()=>value;return callbacks;}
int32 main(){Pair first=Make(5);Pair second=Make(100);var shared=first.add;
if(first.read()!=5||shared(7)!=12||first.read()!=12||second.add(9)!=109||first.add(3)!=15){return 1;}return 0;}'''),
            ('named-evaluation-order',r'''struct Pair{int32 x;int32 y;}
int32 Later(ref Pair value){value.x=99;return 3;}int32 Consume(Pair value,int32 marker){return value.x*100+marker;}
int32 main(){Pair original=default(Pair);original.x=7;
if(Consume(original,Later(ref original))!=703||original.x!=99){return 1;}original.x=7;
if(Consume(marker:Later(ref original),value:original)!=9903){return 2;}return 0;}'''),
        )
        for level in range(4):
            for name,source in cases:
                with self.subTest(level=level,name=name):self.api(name,source,level)
