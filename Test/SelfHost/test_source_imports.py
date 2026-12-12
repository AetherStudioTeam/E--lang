"""Binary using scopes retain exact files without reopening provider sources."""
import struct

from Test.SelfHost.test_native_optimizer import NativeCompilerFixture, COMPILER, LINKER
from Test.SelfHost.test_native_linking import read_object
from Test.SelfHost import test_language_completion as language_completion


class SourceImportTests(NativeCompilerFixture):
    execute_targets = language_completion.LanguageCompletionTests.execute_targets

    def invoke(self, *arguments):
        return self.run_process([str(COMPILER),'--linker',str(LINKER),*map(str,arguments)],
                                cwd=self.work,env=self.env,capture_output=True,text=True,timeout=90)

    def provider(self, name, level, files, entry='Entry.krt'):
        folder=self.work/f'{name}-o{level}';folder.mkdir()
        for filename,body in files.items():
            path=folder/filename;path.parent.mkdir(parents=True,exist_ok=True);path.write_text(body)
        library=folder/'Provider.kro'
        result=self.invoke(folder/entry,f'-O{level}','-c','-o',library)
        self.assertEqual(result.returncode,0,result.stdout+result.stderr)
        return folder,library

    def consumer(self, folder, objects, source, level):
        path=folder/'Consumer.krt';path.write_text(source);output=folder/'program'
        for order in (tuple(objects),tuple(reversed(objects))):
            result=self.invoke(path,*order,f'-O{level}','-o',output)
            self.assertEqual(result.returncode,0,result.stdout+result.stderr)
            result=self.run_process([str(output)],cwd=folder,env=self.env,capture_output=True,timeout=15)
            self.assertEqual(result.returncode,0,result.stdout+result.stderr)

    def graph(self, library):
        data=library.read_bytes();header,symbols,_=read_object(library)
        marker=next(record for name,record in symbols if name=='_KRT_SOURCE4_IMPORTS')
        start=64+header[4]+marker[1];cursor=start+16;files=[]
        for _ in range(struct.unpack_from('<I',data,start+8)[0]):
            length,count=struct.unpack_from('<II',data,cursor);cursor+=8
            path=data[cursor:cursor+length].decode();cursor+=length;directives=[]
            for _ in range(count):
                record=cursor;position,name_length,flags,targets=struct.unpack_from('<IIII',data,cursor);cursor+=16
                name=data[cursor:cursor+name_length].decode();name_offset=cursor;cursor+=name_length
                dependencies=[]
                for _ in range(targets):
                    size=struct.unpack_from('<I',data,cursor)[0];cursor+=4
                    dependencies.append((cursor,data[cursor:cursor+size].decode()));cursor+=size
                directives.append(dict(record=record,position=position,flags=flags,name=name,
                                       name_offset=name_offset,targets=dependencies))
            files.append((path,directives))
        self.assertEqual(cursor,start+marker[2])
        return data,start,files

    def test_complete_type_imports_and_aliases_follow_lexical_frames(self):
        self.execute_targets('''namespace Time{public static class Clock{public static int64 Read(){return 17;}}}
namespace First{using Time.Clock;public int64 Read(){return Clock.Read();}}
namespace Second{using Alias=Time.Clock;public int64 Read(){return Alias.Read()+2;}}
int32 main(){return First.Read()==17&&Second.Read()==19?0:1;}
''','qualified-type-using')
        for level in range(4):
            source=self.work/f'sibling-o{level}.krt'
            source.write_text('''namespace Time{public static class Clock{public static int64 Read(){return 17;}}}
namespace First{using Time.Clock;public int64 Read(){return Clock.Read();}}
namespace Second{public int64 Read(){return Clock.Read();}}
int32 main(){return (int32)First.Read();}
''')
            result=self.invoke(source,f'-O{level}','-c','-o',source.with_suffix('.kro'))
            self.assertNotEqual(result.returncode,0)
            self.assertFalse(source.with_suffix('.kro').exists())

    def test_file_module_aliases_in_private_bodies_survive_deleted_provider_sources(self):
        for level in range(4):
            folder,library=self.provider('file-scopes',level,{
                'Clock.krt':'namespace Other;public static class ActualClock{public static int64 Read(){return 42;}}',
                'Entry.krt':'''using Imported=Clock;namespace Api;public static class Service{
private static int64 Hidden(){return Imported.ActualClock.Read();}
public static int64 Read(){return Hidden();}}
''',
            })
            _,_,files=self.graph(library)
            directive=next(d for path,items in files if path.endswith('/Entry.krt') for d in items)
            self.assertEqual(directive['name'],'Clock')
            self.assertEqual(len(directive['targets']),1)
            self.assertTrue(directive['targets'][0][1].endswith('/Clock.krt'))
            (folder/'Clock.krt').unlink();(folder/'Entry.krt').unlink()
            self.consumer(folder,[library],'''using Entry;
int32 main(){return Service.Read()==42?0:1;}''',level)
            self.assertFalse((folder/'Clock.krt').exists())
            self.assertFalse((folder/'Entry.krt').exists())

    def test_directory_edges_do_not_capture_later_sibling_objects(self):
        for level in (0,2,3):
            folder,library=self.provider('directory-scopes',level,{
                'Modules/A.krt':'namespace First;public static class Clock{public static int64 Read(){return 7;}}',
                'Entry.krt':'''using Modules.*;namespace Api;public static class Service{
private static int64 Hidden(){return Clock.Read();}public static int64 Read(){return Hidden();}}
''',
            })
            later=folder/'Modules/C.krt'
            later.write_text('namespace Second;public static class Clock{public static int64 Read(){return 99;}}')
            extra=folder/'Extra.kro';result=self.invoke(later,f'-O{level}','-c','-o',extra)
            self.assertEqual(result.returncode,0,result.stdout+result.stderr)
            for path in folder.rglob('*.krt'):path.unlink()
            self.consumer(folder,[library,extra],'using Entry;int32 main(){return Service.Read()==7?0:1;}',level)
            source=folder/'Ambiguous.krt';source.write_text('using Modules.*;int32 main(){return (int32)Clock.Read();}')
            result=self.invoke(source,library,extra,f'-O{level}','-c','-o',source.with_suffix('.kro'))
            self.assertNotEqual(result.returncode,0)
            self.assertFalse(source.with_suffix('.kro').exists())

    def test_directory_loading_keeps_not_yet_indexed_source_siblings(self):
        for level in (0,2,3):
            folder=self.work/f'partially-indexed-o{level}';folder.mkdir();modules=folder/'Modules';modules.mkdir()
            first=modules/'A.krt';first.write_text('namespace First;public static class Alpha{public static int64 Read(){return 17;}}')
            (modules/'B.krt').write_text('namespace Second;public static class Beta{public static int64 Read(){return 25;}}')
            main=folder/'Main.krt';main.write_text('using Modules.*;int32 main(){return Alpha.Read()+Beta.Read()==42?0:1;}')
            output=folder/'program'
            # A is an explicit root, so the directory is already partially
            # indexed when Main's using directive visits its B sibling.
            result=self.invoke(first,main,f'-O{level}','-o',output)
            self.assertEqual(result.returncode,0,result.stdout+result.stderr)
            result=self.run_process([str(output)],cwd=folder,env=self.env,capture_output=True,timeout=15)
            self.assertEqual(result.returncode,0,result.stdout+result.stderr)

    def test_objects_without_the_optional_graph_keep_namespace_and_type_imports(self):
        for level in (0,2,3):
            folder,library=self.provider('legacy-scopes',level,{
                'Entry.krt':'namespace Api;public static class Service{public static int64 Read(){return 23;}}',
            })
            # Keep the valid ABI/runtime payload and remove only the optional
            # marker identity, modelling readers of the earlier interface.
            payload=library.read_bytes();self.assertIn(b'_KRT_SOURCE4_IMPORTS\0',payload)
            library.write_bytes(payload.replace(b'_KRT_SOURCE4_IMPORTS\0',b'_KRT_IGNORED_IMPORTS\0'))
            (folder/'Entry.krt').unlink()
            for prefix in ('using Api;','using Api.Service;','using Pick=Api.Service;'):
                name='Pick' if 'Pick=' in prefix else 'Service'
                self.consumer(folder,[library],prefix+f'int32 main(){{return {name}.Read()==23?0:1;}}',level)

    def test_malformed_dependency_graphs_reject_before_replacing_the_output(self):
        folder,library=self.provider('invalid-graph',2,{
            'Clock.krt':'namespace Other;public static class ActualClock{public static int64 Read(){return 42;}}',
            'Entry.krt':'''using Clock;namespace Api;public static class Service{
private static int64 Hidden(){return ActualClock.Read();}public static int64 Read(){return Hidden();}}
''',
        })
        original,start,files=self.graph(library)
        directive=next(d for path,items in files if path.endswith('/Entry.krt') for d in items)
        for path in folder.rglob('*.krt'):path.unlink()
        source=folder/'Consumer.krt';source.write_text('using Api;int32 main(){return Service.Read()==42?0:1;}')
        changes={
            'version':(start+4,255,4),'size':(start+12,0,4),'file-count':(start+8,0xffffffff,4),
            'flags':(directive['record']+8,255,4),'target-count':(directive['record']+12,0xffffffff,4),
            'name':(directive['name_offset'],ord('X'),1),'target':(directive['targets'][0][0],ord('X'),1),
        }
        for name,(offset,value,width) in changes.items():
            with self.subTest(corruption=name):
                damaged=bytearray(original)
                if width==4:struct.pack_into('<I',damaged,offset,value)
                else:damaged[offset]=value
                bad=folder/f'{name}.kro';bad.write_bytes(damaged)
                output=folder/f'{name}.out';sentinel=b'previous artifact must survive\0';output.write_bytes(sentinel)
                result=self.invoke(source,bad,'-O2','-c','-o',output)
                self.assertNotEqual(result.returncode,0)
                self.assertIn('E_MODULE_METADATA',result.stderr)
                self.assertEqual(output.read_bytes(),sentinel)
