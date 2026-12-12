"""Bidirectional inference and interface bodies retain real value semantics."""
import subprocess
import hashlib
import json

from Test.SelfHost.test_native_optimizer import COMPILER, LINKER, ROOT, NativeCompilerFixture
from Test.SelfHost import test_struct_linkage as struct_linkage


class LanguageCompletionTests(NativeCompilerFixture):
    invoke = struct_linkage.StructLinkageTests.invoke
    object = struct_linkage.StructLinkageTests.object
    execute_objects = struct_linkage.StructLinkageTests.execute_objects
    def execute_targets(self, source, name):
        self.execute(source)

    def test_length_calls_share_read_only_properties_and_evaluate_receivers_once(self):
        self.execute('''
string Read(ref int32 count){count++;return "星绒";}
int32[] Values(ref int32 count){count++;return [3,4,5];}
class Named{public int32 Length(){return 7;}}
int32 main(){
    int32 count=0;
    if(Read(ref count).Length()!=6||count!=1){return 1;}
    if(Values(ref count).Length()!=3||count!=2){return 2;}
    byte[] empty=new byte[0];int32 fixedValues[4];
    if(empty.Length()!=empty.Length||fixedValues.Length()!=4){return 3;}
    Named n=new Named();if(n.Length()!=7){return 4;}
    delete n;delete empty;return 0;
}
''')

    def test_target_inference_in_initializers_assignments_returns_and_value_shapes(self):
        self.execute_targets('''
struct Row{int32 id;uint128 amount;byte key[5];}
class Box<T>{public T value;Box(T seed){value=seed;}}
T Zero<T>(){return default(T);}
Box<T> Boxed<T>(){return new Box<T>(default(T));}
T[] Empty<T>(){return [];}
Row Read(){return Zero();}
Box<Row> Make(){return Boxed();}
T Echo<T>(T value){return value;}
int32 main(){Row row=Zero();row.id=17;row.amount=((uint128)1<<100)+19;row.key[4]=31;
Row next=Read();if(next.id!=0||next.amount!=0||next.key[4]!=0){return 1;}
next=Zero();Box<Row> box=Make();Box<Row> direct=Boxed();
if(box.value.id!=0||direct.value.amount!=0){return 2;}
uint128 wide=Zero();wide=Zero();Row[] rows=Empty();uint128[][] nested=Empty();
if(wide!=0||rows.Length!=0||nested.Length!=0){return 3;}
int64 widened=Echo((int32)17);if(widened!=17||sizeof(int64)!=8){return 4;}
delete rows;delete nested;delete box;delete direct;return 0;}
''', 'target-inference-values')

    def test_type_and_method_names_distinguish_generic_arities(self):
        self.execute_targets('''
namespace Data{
interface Reader{int32 Read();}interface Reader<T>{T Read();}
struct Row{int32 id;uint128 amount;byte bytes[5];}
class Cell:Reader{public int32 Read(){return 17;}}
class Cell<T>:Reader<T>{public T value;Cell(T seed){value=seed;}public T Read(){return value;}public Cell Plain(){return new Cell();}}
class Cell<T,U>{public T first;public U second;Cell(T one,U two){first=one;second=two;}}
int32 Count(){return 1;}int32 Count<T>(){return 2;}int32 Count<T,U>(){return 3;}
}
using Data;using Alias=Data;
int32 main(){Row row=default(Row);row.id=23;row.amount=((uint128)1<<100)+29;row.bytes[4]=31;
Reader first=new Cell();Cell<Row> typed=new Cell<Row>(row);Reader<Row> second=typed;Cell plain=typed.Plain();
Alias.Cell<Row,int32> pair=new Alias.Cell<Row,int32>(row,37);
Row result=second.Read();if(first.Read()!=17||result.id!=23||result.amount!=row.amount||result.bytes[4]!=31){return 1;}
if(pair.first.id!=23||pair.second!=37||plain.Read()!=17||Count()!=1||Count<int32>()!=2||Count<Row,int32>()!=3){return 2;}
delete first;delete second;delete pair;delete plain;return 0;}
''', 'generic-name-arities')

    def test_target_inference_preserves_nullable_arrays_and_callback_return_shapes(self):
        self.execute_targets('''
T Empty<T>(){return default(T);}
T[] Rows<T>(){return [];}
fn()->T Callback<T>(){return function(){return default(T);};}
fn(int32)->T Mapper<T>(){return function(int32 index){return default(T);};}
int32 main(){fn()->uint128 wide=Callback();fn(int32)->float64 fraction=Mapper();
int32*? pointer=Empty();int32*?[] pointers=Rows();
if(wide()!=0||fraction(7)!=0.0||pointer!=null||pointers.Length!=0){return 1;}
delete wide;delete fraction;delete pointers;return 0;}
''', 'target-inference-callbacks')

    def test_nested_generic_calls_use_selected_argument_and_cast_destinations(self):
        self.execute_targets('''
struct Row{int32 id;uint128 amount;byte bytes[5];}
T Zero<T>(){return default(T);}T[] Empty<T>(){return [];}
int32 Read(Row row){return row.id;}int32 Count(Row[][] rows){return rows.Length;}
T Pick<T>(T first,T second){return first;}
int32 main(){Row row=(Row)Zero();uint128 wide=(uint128)Zero();
if(Read(Zero())!=0||Count(Empty())!=0||Count([Empty(),[]])!=2||wide!=0){return 1;}
Row chosen=Pick(Zero(),row);Row[] items=[Zero(),row];
if(chosen.amount!=0||items[0].bytes[4]!=0||items.Length!=2){return 2;}
delete items;return 0;}
''', 'nested-generic-destinations')

    def test_interface_defaults_use_dynamic_this_for_classes_and_boxed_structs(self):
        self.execute_targets('''
interface Reader{int32 Read();int32 Twice(){return Read()*2;}void Touch(ref int32 n){n+=Read();}}
class Cell:Reader{public int32 value=17;public int32 Read(){return value;}}
struct Row:Reader{public int32 value;public int32 Read(){return value;}}
int32 main(){Cell cell=new Cell();Reader reader=cell;Row row=default(Row);row.value=21;Reader boxed=row;
int32 total=0;reader.Touch(ref total);boxed.Touch(ref total);
if(reader.Twice()!=34||boxed.Twice()!=42||total!=38||row.value!=21){return 1;}
delete reader;delete boxed;return 0;}
''', 'interface-default-dynamic-this')

    def test_default_diamond_and_reabstracted_contracts_choose_most_specific_body(self):
        self.execute_targets('''
interface Root{int32 Read(){return 7;}}
interface Left:Root{int32 Read(){return 11;}}
interface Right:Root{}
interface Both:Left,Right{}
interface Required:Root{int32 Read();}
class First:Both{}
class Second:Required{public int32 Read(){return 19;}}
int32 main(){Both both=new First();Root root=both;Left left=both;Required required=new Second();
if(both.Read()!=11||root.Read()!=11||left.Read()!=11||required.Read()!=19){return 1;}
delete both;delete required;return 0;}
''', 'interface-default-diamond')

    def test_direct_struct_default_calls_box_values_and_allow_this_to_escape(self):
        self.execute_targets('''
interface Reader{int32 Read();Reader Snapshot(){return this;}int32 Twice(){return Read()*2;}}
struct Row:Reader{public int32 value;public int32 Read(){return value;}}
int32 main(){Row row=default(Row);row.value=17;Reader snapshot=row.Snapshot();
row.value=29;if(snapshot.Read()!=17||row.Twice()!=58){return 1;}
delete snapshot;return 0;}
''', 'default-struct-box-escape')

    def test_explicit_interfaces_keep_distinct_return_contracts_and_public_hiding(self):
        self.execute_targets('''
namespace Contracts{interface Number{int32 Read();}interface Text{string Read();}}
class Cell:Contracts.Number,Contracts.Text{
public int32 value=17;public int32 Read(){return 99;}
int32 Contracts.Number.Read(){return value;}
string Contracts.Text.Read(){return "ready";}}
interface Wide<T>{T Read();void Change(ref T value);}
struct Row:Wide<uint128>{public uint128 value;
uint128 Wide<uint128>.Read(){return value;}
void Wide<uint128>.Change(ref uint128 next){next+=value;}}
int32 main(){Cell cell=new Cell();Contracts.Number number=cell;Contracts.Text text=cell;
if(number.Read()!=17||text.Read()!="ready"||cell.Read()!=99){return 1;}
Row row=default(Row);row.value=((uint128)1<<100)+7;Wide<uint128> boxed=row;uint128 next=3;
boxed.Change(ref next);if(boxed.Read()!=row.value||next!=row.value+3){return 2;}
delete cell;delete boxed;return 0;}
''', 'explicit-interface-values')

    def test_invalid_default_and_explicit_contracts_preserve_previous_artifact(self):
        cases = {
            'ambiguous-default': 'interface R{int32 Read();}interface A:R{int32 Read(){return 1;}}interface B:R{int32 Read(){return 2;}}class C:A,B{}',
            'reabstract-missing': 'interface R{int32 Read(){return 1;}}interface I:R{int32 Read();}class C:I{}',
            'explicit-unimplemented': 'interface I{int32 Read();}class C{int32 I.Read(){return 1;}}',
            'explicit-wrong-return': 'interface I{int32 Read();}class C:I{int64 I.Read(){return 1;}}',
            'explicit-duplicate': 'interface I{int32 Read();}class C:I{int32 I.Read(){return 1;}int32 I.Read(){return 2;}}',
            'explicit-not-member': 'interface I{int32 Read();}class C:I{int32 I.Other(){return 1;}}',
            'explicit-call-leak': 'interface I{int32 Read();}class C:I{int32 I.Read(){return 1;}}int32 test(){C c=new C();return c.Read();}',
            'unknown-target': 'T Zero<T>(){return default(T);}int32 test(){var value=Zero();return 0;}',
            'unbounded-generic-expansion': 'class Box<T>{}void Expand<T>(){Expand<Box<T>>();}int32 test(){Expand<int32>();return 0;}',
        }
        for name, source in cases.items():
            path = self.work / (name + '.krt')
            path.write_text(source + '\nint32 main(){return 0;}')
            output = self.work / f'{name}-native'
            before = b'previous artifact\x00must survive'
            output.write_bytes(before)
            result = subprocess.run([str(COMPILER), '--linker', str(LINKER), str(path), '-O2',
                                     '-o', str(output)], cwd=self.work, env=self.env,
                                    capture_output=True, timeout=60)
            self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
            self.assertIn(b'E_', result.stderr)
            self.assertEqual(output.read_bytes(), before)

    def test_jagged_arrays_preserve_struct_rows_aliases_refs_and_contextual_leaves(self):
        self.execute_targets('''
struct Row{int32 id;uint128 amount;byte key[5];}
T First<T>(T[] values){return values[0];}
void Replace<T>(ref T[] row,T[] value){row=value;}
int32 Sum(byte[][] rows){int32 total=0;foreach(var row in rows){foreach(var value in row){total+=value;}}return total;}
Row[][] Make(){Row first=default(Row);first.id=17;first.amount=((uint128)1<<100)+7;first.key[4]=31;return [[first],[]];}
int32 main(){byte[][] bytes=[[255,3],[],[7]];byte[][] allocated=new byte[3][];
allocated[0]=bytes[0];allocated[1]=new byte[0];allocated[2]=bytes[2];
if(Sum(bytes)!=265||Sum(allocated)!=265||Sum([[255,3],[],[7]])!=265){return 1;}
Row[][] rows=Make();Row value=First(rows[0]);value.key[4]=99;
if(rows.Length!=2||rows[1].Length!=0||rows[0][0].key[4]!=31||value.amount!=((uint128)1<<100)+7){return 2;}
Row[] replacement=[value];Row[] old=rows[0];Replace(ref rows[0],replacement);
if(rows[0][0].key[4]!=99||old[0].key[4]!=31){return 3;}
uint128[][][] cube=new uint128[2][][];cube[0]=[[(uint128)1<<110]];cube[1]=[];
if(cube[0][0][0]!=((uint128)1<<110)||cube[1].Length!=0){return 4;}
delete cube[0][0];delete cube[0];delete cube[1];delete cube;
delete old;delete rows[0];delete rows[1];delete rows;
delete allocated[1];delete allocated;delete bytes[0];delete bytes[1];delete bytes[2];delete bytes;return 0;}
''', 'jagged-value-rows')

    def test_generic_virtual_and_interface_methods_keep_alpha_renaming_sret_and_refs(self):
        self.execute_targets('''
struct Row{int32 id;uint128 amount;byte bytes[5];}
class Base{public int32 calls;
public virtual T Echo<T>(T value){calls=1;return value;}
public virtual T Zero<T>(){calls=3;return default(T);}
public virtual void Copy<T>(ref T destination,T value){calls=5;destination=value;}}
class Derived:Base{
public override U Echo<U>(U value){calls=2;return value;}
public override U Zero<U>(){calls=4;return default(U);}
public override void Copy<U>(ref U destination,U value){calls=6;destination=value;}}
interface Mapper{T Echo<T>(T value);T Again<T>(T value){return Echo<T>(value);}}
class Service:Mapper{public T Echo<T>(T value){return value;}}
struct Value:Mapper{T Mapper.Echo<T>(T value){return value;}}
int32 main(){Base instance=new Derived();Row row=default(Row);row.id=17;row.amount=((uint128)1<<100)+7;row.bytes[4]=31;
Row copy=instance.Echo(row);copy.bytes[4]=99;
if(instance.calls!=2||copy.id!=17||copy.amount!=row.amount||row.bytes[4]!=31){return 1;}
uint128 wide=instance.Echo((uint128)1<<110);if(instance.calls!=2||wide!=((uint128)1<<110)){return 2;}
Row empty=instance.Zero();if(instance.calls!=4||empty.id!=0||empty.amount!=0){return 3;}
instance.Copy(ref empty,row);if(instance.calls!=6||empty.bytes[4]!=31){return 4;}
Mapper service=new Service();Value value=default(Value);Mapper boxed=value;
Row returned=service.Again(row);Row second=boxed.Again(row);
if(returned.amount!=row.amount||second.bytes[4]!=31||service.Echo("ready")!="ready"||boxed.Echo(42)!=42){return 5;}
delete instance;delete service;delete boxed;return 0;}
''', 'generic-open-slots')

    def test_multiple_class_bases_share_diamond_storage_and_override_every_slot(self):
        self.execute_targets('''
struct Row{uint128 amount;byte bytes[5];}
class Root{public int32 common;public virtual int32 Read(){return common;}}
class Left:Root{public int32 left;public virtual int32 Side(){return left;}}
class Right:Root{public Row right;public virtual int32 Side(){return (int32)right.amount;}}
class Both:Left,Right{public int32 own;public override int32 Side(){return left+(int32)right.amount+own;}}
int32 main(){Both value=new Both();Left left=value;Right right=value;Root root=value;
value.common=7;left.left=11;Row row=default(Row);row.amount=((uint128)1<<100)+19;row.bytes[4]=31;right.right=row;value.own=13;
if((int64)value!=(int64)left||(int64)value!=(int64)right||(int64)value!=(int64)root){return 1;}
if(right.common!=7||root.Read()!=7||value.left!=11||value.right.bytes[4]!=31){return 2;}
right.common=17;if(left.common!=17||value.Read()!=17){return 3;}
if(left.Side()!=43||right.Side()!=43||value.Side()!=43){return 4;}
if(!(value is Left)||!(value is Right)||!(value is Root)){return 5;}
Right checked=(Right)(object)value;if(checked.right.amount!=row.amount){return 6;}
try{throw value;}catch(Right caught){if(caught.right.bytes[4]!=31||caught.common!=17){return 7;}}
delete value;return 0;}
''', 'multiple-base-value-areas')

    def test_multiple_base_constructors_preserve_order_and_construct_shared_owner_once(self):
        self.execute_targets('''
int64 trace;int32 events;int32 Mark(int32 value){trace=trace*10+value;events+=1;return value;}
struct Row{uint128 amount;byte bytes[5];}
class Root{public int32 common;public int32 tag=Mark(4);Root(int32 seed){common=seed;Mark(5);}}
class Left:Root{public int32 left=Mark(6);Left(int32 seed):base(seed+Mark(3)){Mark(7);}}
class Right:Root{public int32 right=Mark(9);public Row row;Right(int32 seed):base(seed+Mark(8)){Mark(0);}}
class Both:Left,Right{public int32 own=Mark(1);Both():base<Right>(Mark(2)),base<Left>(Mark(1)){Mark(2);}}
int32 main(){Both value=new Both();Right right=value;Root root=right;
if(trace!=13456729012||events!=11||root.common!=4||right.tag!=4||value.left!=6||right.right!=9||value.own!=1){return 1;}
right.row.amount=((uint128)1<<100)+17;right.row.bytes[4]=31;
if(value.row.amount!=right.row.amount||value.row.bytes[4]!=31){return 2;}
trace=0;events=0;Both next=new Both();
if(trace!=13456729012||events!=11||next.common!=4||next.row.amount!=0){return 3;}
delete value;delete next;return 0;}
''', 'constructor-shared-owner-plan')

    def test_invalid_multiple_base_constructors_and_ambiguous_members_are_rejected(self):
        cases = {
            'missing-secondary-argument': 'class A{}class B{B(int32 n){}}class C:A,B{}',
            'duplicate-initializer': 'class A{}class B{}class C:A,B{C():base<A>(),base<A>(){}}',
            'unrelated-initializer': 'class A{}class B{}class C:A{C():base<B>(){}}',
            'duplicate-shared-arguments-still-typechecked': 'class R{R(int32 n){}}class A:R{A():base(1){}}class B:R{B():base("bad"){}}class C:A,B{}',
            'ambiguous-field': 'class A{public int32 value;}class B{public int32 value;}class C:A,B{}int32 read(){C c=new C();return c.value;}',
            'ambiguous-final-overrides': 'class R{public virtual int32 Read(){return 0;}}class A:R{public override int32 Read(){return 1;}}class B:R{public override int32 Read(){return 2;}}class C:A,B{}',
            'unequal-distance-method-ambiguity': 'class A{public int32 Read(){return 1;}}class P:A{}class B{public int32 Read(){return 2;}}class C:P,B{}int32 read(){C c=new C();return c.Read();}',
        }
        for name, source in cases.items():
            path = self.work / (name + '.krt')
            path.write_text(source + '\nint32 main(){return 0;}')
            result = subprocess.run([str(COMPILER), '--linker', str(LINKER), str(path), '-O2', '-c',
                                     '-o', str(self.work / (name + '.kro'))], cwd=self.work, env=self.env,
                                    capture_output=True, timeout=60)
            self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
            self.assertIn(b'E_', result.stderr)

    def test_metadata_only_generic_slots_defaults_explicit_methods_and_constructor_graph(self):
        provider = '''namespace Records;
public struct Row{int32 id;uint128 amount;byte bytes[5];}
public interface Mapper{T Echo<T>(T value);T Again<T>(T value){return Echo<T>(value);}int32 Read();int32 Twice(){return Read()*2;}}
public class Root{public int32 common;public Root(int32 seed){common=seed;}
public virtual T Echo<T>(T value){return value;}}
public class Left:Root{public int32 left;public Left(int32 seed):base(seed+10){left=seed;}}
public class Right:Root{public Row row;public Right(int32 seed):base(seed+20){row.id=seed;row.amount=((uint128)1<<100)+seed;}}
private class Hidden:Root,Mapper{public Hidden(int32 seed):base(seed){}
public override U Echo<U>(U value){common+=1;return value;}
int32 Mapper.Read(){return common;}}
private struct Value:Mapper{public int32 number;T Mapper.Echo<T>(T value){return value;}int32 Mapper.Read(){return number;}}
Root Create(int32 seed){return new Hidden(seed);}Mapper Box(int32 seed){Value value=default(Value);value.number=seed;return value;}
T Zero<T>(){return default(T);}T[] Empty<T>(){return [];}
'''
        consumer = '''using Records;
class Both:Left,Right{public int32 own;Both(int32 seed):base<Right>(seed+2),base<Left>(seed+1){own=seed+3;}}
int32 main(){Both both=new Both(7);Right right=both;Root root=right;
if(root.common!=18||both.left!=8||right.row.id!=9||right.row.amount!=((uint128)1<<100)+9||both.own!=10){return 1;}
right.row.bytes[4]=31;if(both.row.bytes[4]!=31){return 2;}
Root hidden=Create(17);Row row=Zero();row.id=23;row.amount=((uint128)1<<110)+29;row.bytes[4]=37;
Row copy=hidden.Echo(row);if(copy.amount!=row.amount||hidden.common!=18){return 3;}
Mapper mapper=(Mapper)(object)hidden;Row again=mapper.Again(row);
if(again.bytes[4]!=37||mapper.Twice()!=38){return 4;}
Mapper boxed=Box(21);uint128 wide=boxed.Again((uint128)1<<120);
if(wide!=((uint128)1<<120)||boxed.Read()!=21||boxed.Twice()!=42){return 5;}
Row[][] empty=Empty();if(empty.Length!=0){return 6;}
delete empty;delete both;delete hidden;delete boxed;return 0;}
'''
        for level in range(4):
            library = self.object('language-metadata-provider', provider, level)
            (library.parent / 'Program.krt').unlink()
            folder = self.work / f'language-metadata-consumer-o{level}'; folder.mkdir()
            path = folder / 'Consumer.krt'; path.write_text(consumer)
            client = folder / 'Consumer.kro'
            result = self.invoke(path, library, f'-O{level}', '-c', '-o', client)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.execute_objects(library, client, level)

    def test_frozen_abi3_primary_classes_and_abi2_structs_mix_with_abi4(self):
        fixture = ROOT / 'Test/SelfHost/fixtures/class-abi3'
        provenance = json.loads((fixture / 'provenance.json').read_text())
        self.assertEqual(provenance['compiler_sha256'], 'dd7c5df6c233644dd302283bc180df3011b1766277736711cfbe79359be10af5')
        self.assertEqual(hashlib.sha256((fixture / 'Legacy.krt').read_bytes()).hexdigest(), provenance['source_sha256'])
        source = '''using Legacy;
class Current:Child{public int32 tail;Current(int32 seed):base(seed){tail=3;}public override int32 Read(){return root+own+tail;}}
int32 main(){Root old=Create(17);if(old.root!=18||old.Read()!=37||ReadRoot(old)!=18){return 1;}
Current current=new Current(7);Root primary=current;
if(primary.root!=8||primary.Read()!=20||ReadRoot(primary)!=8||!(old is Child)||!(current is Root)){return 2;}
Pair row=default(Pair);row.first=5;row.second=7;row.bytes[4]=11;Pair copy=Echo(row);
if(copy.first!=12||copy.second!=18||copy.bytes[4]!=24||row.bytes[4]!=11){return 3;}
delete old;delete current;return 0;}
'''
        for record in provenance['objects']:
            level = record['level']; data = bytes.fromhex((fixture / record['hex_path']).read_text())
            self.assertEqual(hashlib.sha256(data).hexdigest(), record['object_sha256'])
            self.assertIn(b'_KRTD3$', data);self.assertIn(b'_KRT_ABI3_MANIFEST', data)
            library = self.work / f'legacy-primary-o{level}.kro';library.write_bytes(data)
            path = self.work / f'legacy-primary-o{level}.krt';path.write_text(source)
            client = self.work / f'legacy-client-o{level}.kro'
            result = self.invoke(path, library, f'-O{level}', '-c', '-o', client)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn(b'_KRTD4$', client.read_bytes())
            self.execute_objects(library, client, level)

    def test_legacy_secondary_constructor_and_fixed_owner_access_are_rejected(self):
        fixture = ROOT / 'Test/SelfHost/fixtures/class-abi3'
        library = self.work / 'legacy-secondary.kro';library.write_bytes(bytes.fromhex((fixture / 'legacy-o2.kro.hex').read_text()))
        cases = {
            'secondary-construction': 'using Legacy;class Side{public int64 own;}class Both:Side,Root{Both():base<Root>(7){}}int32 main(){return 0;}',
            'secondary-method-receiver': 'using Legacy;class Side{public int64 own;}abstract class Both:Side,Root{Both():base<Root>(7){}}int32 Read(Both value){return value.Read();}int32 main(){return 0;}',
        }
        for name, source in cases.items():
            path = self.work / (name + '.krt');path.write_text(source)
            output = path.with_suffix('.kro');previous = b'previous object must survive';output.write_bytes(previous)
            result = self.invoke(path, library, '-O2', '-c', '-o', output)
            self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
            self.assertIn('E_ABI_LAYOUT', result.stderr)
            self.assertEqual(output.read_bytes(), previous)
