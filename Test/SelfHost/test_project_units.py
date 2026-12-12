"""Native project artifacts are linked from workers sharing declaration context."""
from pathlib import Path
import socket

from Test.SelfHost.test_native_optimizer import NativeCompilerFixture, COMPILER, LINKER, ROOT
from Test.SelfHost import test_http_server as http_server


class ProjectUnitTests(NativeCompilerFixture):
    start = http_server.HttpServerTests.start
    receive = http_server.HttpServerTests.receive
    finish = http_server.HttpServerTests.finish

    def project(self, name, files):
        folder = self.work / name
        folder.mkdir()
        source = folder / 'src'
        source.mkdir()
        for filename, body in files.items():
            (source / filename).write_text(body)
        config = folder / 'project.krt'
        config.write_text('function Configure(Project p){p.CompileTogether(false);'
                          'p.Sources("src/*.krt");p.Output("bin/program");}')
        return folder, config

    def build(self, config, level, jobs=4, linker=LINKER, expected=0):
        result = self.run_process(
            [str(COMPILER), 'build', str(config), '--linker', str(linker),
             '--rebuild', f'-O{level}', '-j', str(jobs)],
            cwd=config.parent, env=self.env, capture_output=True, text=True, timeout=120)
        self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
        return result

    def execute_program(self, folder):
        result = self.run_process([str(folder / 'bin/program')], cwd=folder,
                                  env=self.env, capture_output=True, timeout=20)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_combined_project_uses_sibling_layout_and_restores_one_artifact(self):
        folder, config = self.project('combined', {
            'Types.krt': 'struct Point{public int32 x;}',
            'Main.krt': 'class Item{public Point value;} int32 main(){'
                        'Item a=new Item();a.value.x=42;return a.value.x-42;}',
        })
        config.write_text(config.read_text().replace('CompileTogether(false)', 'CompileTogether(true)'))
        result = self.build(config, 2)
        self.assertNotIn('compiling units:', result.stdout)
        self.assertFalse(list(folder.rglob('unit-*.kro')))
        self.execute_program(folder)
        output = folder / 'bin/program'
        before = output.read_bytes()
        output.unlink()
        self.command('build', config, '-O2')
        self.assertEqual(output.read_bytes(), before)
        self.execute_program(folder)

        # With the option omitted we still publish any independent objects.
        config.write_text(config.read_text().replace('p.CompileTogether(true);', ''))
        result = self.build(config, 2)
        self.assertIn('object deferred:', result.stdout)
        self.assertTrue((folder / 'obj/src/Types.kro').is_file())
        self.execute_program(folder)
        # Invalid combined layouts must still fail before publication.
        previous = output.read_bytes()
        (folder / 'src/Types.krt').write_text('struct Point{public Missing x;}')
        result = self.build(config, 2, expected=1)
        self.assertIn('E_LAYOUT', result.stderr)
        self.assertEqual(output.read_bytes(), previous)

    def test_final_link_uses_worker_objects_with_cross_file_calls(self):
        folder, config = self.project('workers', {
            'A.krt': 'int64 Add(int64 a,int64 b){return a+b;}',
            'B.krt': 'int64 Twice(int64 n){return Add(n,n);}',
            'Main.krt': 'int32 main(){return Twice(21)==42?0:1;}',
        })
        spy = folder / 'linker-spy'
        spy.write_text('#!/bin/sh\nprintf \'%s\\n\' "$@" > "$KRT_TEST_LINK_LOG"\n'
                       'exec "$KRT_TEST_LINKER" "$@"\n')
        spy.chmod(0o755)
        self.env.update(KRT_TEST_LINKER=str(LINKER), KRT_TEST_LINK_LOG=str(folder / 'link-inputs'))
        for level in (0, 2, 3):
            result = self.build(config, level, linker=spy)
            self.assertNotIn('object deferred:', result.stdout)
            inputs = (folder / 'link-inputs').read_text().splitlines()
            objects = [Path(value) for value in inputs if value.endswith('.kro')]
            self.assertEqual(len(objects), 3, inputs)
            self.assertEqual({path.name for path in objects}, {'unit-0.kro', 'unit-1.kro', 'unit-2.kro'})
            self.assertTrue(all('.build-' in str(path.parent) for path in objects), inputs)
            self.execute_program(folder)

    def test_initializers_preserve_order_and_once_only_calls_across_units(self):
        folder, config = self.project('initializers', {
            'A.krt': 'public static int32 first=Step(1);',
            'B.krt': 'public static int32 second=Step(2);',
            'C.krt': '''private static int32 trace;private static int32 count;
public int32 Step(int32 value){trace=trace*10+value;count++;return trace;}
public int32 Trace(){return trace;}public int32 Count(){return count;}''',
            'Main.krt': '''int32 main(){if(first!=1||second!=12||Trace()!=12||Count()!=2){return 1;}
return first==1&&second==12&&Trace()==12&&Count()==2?0:2;}''',
        })
        for level in range(4):
            self.build(config, level, jobs=1 if level == 0 else 4)
            self.execute_program(folder)

    def test_struct_fixed_storage_generic_templates_boxing_and_owned_closures(self):
        folder, config = self.project('request-values', {
            'Model.krt': 'public struct Request{public int64 id;public int32 samples[3];}',
            'Provider.krt': '''public Request Make(int64 id){Request value=new Request();
value.id=id;value.samples=[3,5,7];return value;}
public fn(Request)->int64 MakeMeasure(int64 offset){return function(Request value)=>value.id+value.samples[1]+offset;}''',
            'Generic.krt': 'public T RoundTrip<T>(T value){return value;}',
            'Main.krt': '''int32 main(){Request input=Make(29);object boxed=input;Request restored=(Request)boxed;
fn(Request)->int64 measure=MakeMeasure(11);
Request copied=RoundTrip<Request>(restored);input.samples[1]=17;
return measure(copied)==45&&copied.samples[2]==7&&restored.id==29?0:1;}''',
        })
        for level in (0, 2, 3):
            self.build(config, level)
            self.execute_program(folder)

    def test_module_internal_members_keep_project_authority(self):
        folder, config = self.project('internal', {
            'Counter.krt': '''internal class Counter{public int64 value;
public Counter(int64 initial){value=initial;}public int64 Read(){return value;}}''',
            'Read.krt': 'internal int64 Query(Counter value){return value.Read();}',
            'Main.krt': 'int32 main(){Counter counter=new Counter(42);return Query(counter)==42?0:1;}',
        })
        for level in (0, 2, 3):
            self.build(config, level)
            self.execute_program(folder)

    def test_earlier_initializer_observes_later_constant_storage_before_assignment(self):
        folder, config = self.project('later-storage', {
            'A.krt': 'public static int64 observed=ReadLater();',
            'B.krt': 'public static int64 later=41;public int64 ReadLater(){return later;}',
            'Main.krt': 'int32 main(){return observed==0&&later==41?0:1;}',
        })
        for level in range(4):
            self.build(config, level, jobs=1 if level == 0 else 4)
            self.execute_program(folder)

    def test_project_http_server_uses_cross_unit_struct_response_and_captured_handler(self):
        folder, config = self.project('http-project', {
            'Server.krt': (ROOT / 'examples/async-http-server/Server.krt').read_text(),
            'Routing.krt': '''public fn(string)->AsyncHttpResponse CreateHandler(string body){
return function(string path){AsyncHttpResponse response=default(AsyncHttpResponse);
response.status=path=="/"?200:404;response.body=response.status==200?body:"Missing\\n";return response;};}''',
            'Main.krt': '''int32 main(){fn(string)->AsyncHttpResponse handler=CreateHandler("project server\\n");
try{return AsyncHttpServer.Run(0,4,1500,handler);}finally{delete handler;}}''',
        })
        for level in (0, 2):
            self.build(config, level)
            process, port = self.start(folder / 'bin/program')
            with socket.create_connection(('127.0.0.1', port), timeout=3) as slow:
                slow.sendall(b'GET / HTTP/1.1\r\nHost: slow\r\n')
                with socket.create_connection(('127.0.0.1', port), timeout=3) as fast:
                    fast.sendall(b'GET /missing HTTP/1.1\r\n\r\n')
                    self.receive(fast, 404, b'Missing\n')
                slow.sendall(b'\r\n')
                self.receive(slow, 200, b'project server\n')
            with socket.create_connection(('127.0.0.1', port), timeout=3) as abandoned:
                abandoned.sendall(b'GET / HT')
            with socket.create_connection(('127.0.0.1', port), timeout=3) as final:
                final.sendall(b'GET / HTTP/1.1\r\n\r\n')
                self.receive(final, 200, b'project server\n')
            self.finish(process, port)

    def test_failed_project_preserves_previous_program_and_manifest(self):
        folder, config = self.project('transaction', {
            'Helper.krt': 'int64 Value(){return 42;}',
            'Main.krt': 'int32 main(){return Value()==42?0:1;}',
        })
        self.build(config, 2)
        output = folder / 'bin/program'
        previous = output.read_bytes()
        manifests = list(folder.rglob('manifest.krtcache'))
        self.assertEqual(len(manifests), 1)
        manifest = manifests[0]
        previous_manifest = manifest.read_bytes()
        (folder / 'src/Helper.krt').write_text('int64 Value(){return Missing();}')
        self.build(config, 2, expected=1)
        self.assertEqual(output.read_bytes(), previous)
        self.assertEqual(manifest.read_bytes(), previous_manifest)
        self.execute_program(folder)
