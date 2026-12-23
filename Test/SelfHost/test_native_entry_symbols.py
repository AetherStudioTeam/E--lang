"""Undefined main stays undefined in native ELF and KRO symbol schemas."""
import hashlib
from pathlib import Path
import shutil

from Test.SelfHost.test_compact_api import abi_entry_source
from Test.SelfHost.test_native_linking import read_object
from Test.SelfHost.test_native_optimizer import LINKER, NativeCompilerFixture


class NativeEntrySymbolsTests(NativeCompilerFixture):
    def assembly(self, name, source):
        cc=shutil.which('cc') or next((path for path in ('/usr/bin/cc','/bin/cc') if Path(path).is_file()),None)
        self.assertIsNotNone(cc,'a host C assembler driver is required')
        cc=Path(cc)
        path=self.work/(name+'.S');path.write_text(source);output=path.with_suffix('.o')
        result=self.run_process([str(cc),'-c',str(path),'-o',str(output)],cwd=self.work,
             env=dict(self.env,PATH=f'{cc.parent}:/usr/bin:/bin'),capture_output=True,timeout=15,
             metadata={'assembler_driver_sha256':hashlib.sha256(cc.read_bytes()).hexdigest()})
        self.assertEqual(result.returncode,0,result.stdout+result.stderr)
        return output

    def caller(self):
        return self.assembly('caller',abi_entry_source())

    def provider(self,name,value):
        return self.assembly(name,f'.text\n.global main\n.type main,@function\nmain:\n    movl ${value},%eax\n    ret\n.size main,.-main\n.section .note.GNU-stack,"",@progbits\n')

    def link(self, objects, output):
        return self.run_process([str(LINKER),*map(str,objects),'--target','elf','-o',str(output)],
             cwd=self.work,env=self.env,capture_output=True,timeout=10)

    def execute_both_orders(self,caller,provider,stem,expected=42):
        for order,objects in enumerate(((caller,provider),(provider,caller))):
            with self.subTest(provider=stem,order=order):
                output=self.work/f'{stem}-{order}';result=self.link(objects,output)
                self.assertEqual(result.returncode,0,result.stdout+result.stderr)
                self.assertEqual(output.read_bytes()[:4],b'\x7fELF');output.chmod(0o755)
                result=self.run_process([str(output)],cwd=self.work,env=self.env,capture_output=True,timeout=10)
                self.assertEqual(result.returncode,expected,result.stdout+result.stderr)

    def reject_preserving_output(self,objects,stem):
        for previous in (None,b'previous executable remains intact\x00\xff'):
            with self.subTest(stem=stem,previous=previous is not None):
                output=self.work/f'{stem}-previous-{previous is not None}'
                if previous is not None:output.write_bytes(previous)
                result=self.link(objects,output)
                self.assertNotEqual(result.returncode,0,result.stdout+result.stderr)
                if previous is None:self.assertFalse(output.exists())
                else:self.assertEqual(output.read_bytes(),previous)

    def test_native_elf_caller_uses_real_elf_and_defined_kro_main_in_both_orders(self):
        caller=self.caller();provider=self.provider('provider',42)
        self.execute_both_orders(caller,provider,'elf')
        path=self.work/'provider.krt';path.write_text('int32 main(){return 42;}')
        output=path.with_suffix('.kro');self.command(path,'-O2','-c','-o',output)
        entries=[record for name,record in read_object(output)[1] if name=='main']
        self.assertEqual(len(entries),1);self.assertEqual(entries[0][3:6],(1,1,1))
        self.execute_both_orders(caller,output,'kro')
        binary=self.work/'defined-kro-direct';result=self.link((output,),binary)
        self.assertEqual(result.returncode,0,result.stdout+result.stderr);binary.chmod(0o755)
        result=self.run_process([str(binary)],cwd=self.work,env=self.env,capture_output=True,timeout=10)
        self.assertEqual(result.returncode,42,result.stdout+result.stderr)

    def test_native_elf_missing_main_rejects_without_replacing_output(self):
        self.reject_preserving_output((self.caller(),),'missing-elf-main')

    def test_kro_undefined_main_reference_rejects_without_replacing_output(self):
        path=self.work/'consumer.krt'
        path.write_text('extern int32 MissingMain();public int32 Invoke(){return MissingMain();}')
        original=path.with_suffix('.kro');self.command(path,'-O2','-c','-o',original)
        before=hashlib.sha256(original.read_bytes()).hexdigest()
        header,symbols,relocations=read_object(original)
        missing=[(index,record) for index,(name,record) in enumerate(symbols)
                 if name=='_KRT1$MissingMain$$i32']
        self.assertEqual(len(missing),1);index,record=missing[0]
        self.assertEqual(record[3:6],(0,1,1));self.assertEqual(record[2],0)
        self.assertEqual(len([item for item in relocations if item[1]==index]),1)
        # This is a symbol-format fixture: mutate only an undefined name in a
        # copied real object. Section, binding, target index and code stay real.
        data=bytearray(original.read_bytes())
        strings=64+sum(header[4:7])+header[12]*32+header[14]*16
        offset=strings+record[0];data[offset:offset+5]=b'main\x00'
        copied=self.work/'undefined-main.kro';copied.write_bytes(data)
        self.assertEqual(read_object(copied)[1][index][0],'main')
        self.assertEqual(read_object(copied)[1][index][1],record)
        self.reject_preserving_output((copied,),'missing-kro-main')
        self.assertEqual(hashlib.sha256(original.read_bytes()).hexdigest(),before)

    def test_duplicate_native_elf_main_rejects_both_orders_and_preserves_output(self):
        caller=self.caller();first=self.provider('first',17);second=self.provider('second',42)
        for order,providers in enumerate(((first,second),(second,first))):
            self.reject_preserving_output((caller,*providers),f'duplicate-main-{order}')
