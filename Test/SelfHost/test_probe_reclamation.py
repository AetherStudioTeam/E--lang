"""Closure probe rollback releases speculative AST nodes without breaking escapes."""
import subprocess
import unittest
from pathlib import Path

from Test.SelfHost.test_native_optimizer import COMPILER, LINKER, NativeCompilerFixture

ROOT = Path(__file__).resolve().parents[2]


class ProbeReclamationTests(NativeCompilerFixture):
    def test_closure_probe_reclamation_keeps_behavior(self):
        self.execute('''
class Box<T>{public T value;public Box(T seed){value=seed;}public T Get(){return value;}}
T Increment<T>(T value){return value+1;}
Box<T> Wrap<T>(T value){Box<T> box=new Box<T>(value);return box;}
T First<T>(T[] values){return values[0];}
int32 Choose(fn(int32)->int32 callback){return callback(41);}
int32 Choose(fn(string)->int32 callback){return callback("bad")+1;}
int32 Pair(int32 first,int32 second){return first*100+second;}
int32 main(){
if(Choose(function(value)=>Increment(value))!=42){return 1;}
Box<int32> box=Wrap(40);if(box.Get()+2!=42){return 2;}delete box;
int32 picked=First([40]);if(picked+2!=42){return 3;}
int32 captured=40;var callback=function(int32 value)=>value+captured;int32 result=callback(2);delete callback;
if(result!=42){return 4;}
var factory=function(bool left)=>{if(left){return function(int32 value)=>value+1;}return function(int32 value)=>value+2;};
var first=factory(true);var second=factory(false);if(first(41)!=42||second(40)!=42){return 5;}delete first;delete second;delete factory;
if(Pair(0,42)!=42){return 6;}
return 0;}
''')

    def test_probe_rollback_releases_allocated_ast_nodes(self):
        work = self.work / 'probe-reclamation-harness'
        work.mkdir()
        parts = [path.read_text() for path in sorted((ROOT / 'SelfHost').rglob('*.krt'))
                 if path.name not in {'Main.krt', 'project.krt'}]
        body = '''int32 main(){
GC.Enable(false);
KrtAstNode module=KrtAstMake(KrtAstKind.Program,0,0);
KrtAstNode source=KrtAstMake(KrtAstKind.Function,0,0);
source.left=KrtAstMake(KrtAstKind.Block,0,0);
int64 objects=GC.LiveObjects();
KrtNativeClosureProbeState state=KrtNativeClosureProbeBegin(module);
KrtAstNode appended=KrtAstMake(KrtAstKind.Function,0,0);
appended.left=KrtAstMake(KrtAstKind.Block,0,0);
KrtParserAppendDeclaration(module,appended);
KrtAstNode copy=KrtNativeCloneAst(source,null,false);
if(module.left!=appended||copy==null){return 1;}
KrtNativeClosureProbeEnd(module,state);
if(module.left!=null){return 2;}
if(GC.LiveObjects()!=objects){return 3;}
objects=GC.LiveObjects();
KrtNativeClosureProbeState outer=KrtNativeClosureProbeBegin(module);
KrtAstNode first=KrtAstMake(KrtAstKind.Function,0,0);
KrtParserAppendDeclaration(module,first);
KrtNativeClosureProbeState inner=KrtNativeClosureProbeBegin(module);
KrtAstNode second=KrtAstMake(KrtAstKind.TypeDeclaration,0,0);
KrtParserAppendDeclaration(module,second);
KrtAstNode inner_copy=KrtNativeCloneAst(source,null,false);
KrtNativeClosureProbeEnd(module,inner);
if(module.left!=first||module.declarations!=null||inner_copy==null){return 4;}
if(GC.LiveObjects()!=objects+4){return 5;}
KrtNativeClosureProbeEnd(module,outer);
if(module.left!=null||module.declarations!=null){return 6;}
if(GC.LiveObjects()!=objects){return 7;}
objects=GC.LiveObjects();
KrtNativeClosureProbeState escaped=KrtNativeClosureProbeBegin(module);
KrtAstNode keep=KrtAstMake(KrtAstKind.Type,7,0);
keep.native_type=KrtAstMake(KrtAstKind.Type,8,0);keep.native_type.value=42;
keep.native_element_type=KrtAstMake(KrtAstKind.Type,9,0);
KrtAstNode dropped=KrtAstMake(KrtAstKind.Function,0,0);
KrtParserAppendDeclaration(module,dropped);
KrtAstNode dropped_copy=KrtNativeCloneAst(source,null,false);
KrtNativeClosureProbeEndKeep(module,escaped,keep);
if(module.left!=null||keep.native_type==null||keep.native_type.value!=42||keep.native_element_type==null){return 8;}
if(GC.LiveObjects()!=objects+3){return 9;}
delete keep.native_element_type;delete keep.native_type;delete keep;
if(GC.LiveObjects()!=objects){return 10;}
delete source.left;delete source;delete module;
return 0;}
'''
        source_path = work / 'probe-harness.krt'
        source_path.write_text('using System;\nusing System.GC;\n' + '\n'.join(parts) + '\n' + body)
        emitter = work / 'probe-harness'
        command = [str(COMPILER), '-O2', '--linker', str(LINKER), str(source_path), '-o', str(emitter)]
        built = subprocess.run(command, cwd=work, env=self.env, capture_output=True, text=True, timeout=300)
        self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
        executed = subprocess.run([str(emitter)], cwd=work, capture_output=True, text=True, timeout=30)
        self.assertEqual(executed.returncode, 0,
                         f'status {executed.returncode}: {executed.stdout}{executed.stderr}')


if __name__ == '__main__':
    unittest.main()
