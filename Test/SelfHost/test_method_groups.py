"""Callable destinations select named declarations through the same ABI as &."""
import subprocess

from Test.SelfHost.test_native_optimizer import COMPILER, LINKER, NativeCompilerFixture
from Test.SelfHost import test_language_completion as language_completion
from Test.SelfHost import test_struct_linkage as struct_linkage


class MethodGroupTests(NativeCompilerFixture):
    execute_targets = language_completion.LanguageCompletionTests.execute_targets
    invoke = struct_linkage.StructLinkageTests.invoke
    object = struct_linkage.StructLinkageTests.object
    execute_objects = struct_linkage.StructLinkageTests.execute_objects

    def test_named_functions_in_declarations_assignments_returns_and_conditionals(self):
        self.execute_targets('''int32 First(int32 value){return value+7;}
int64 First(int64 value){return value+11;}
int32 Second(int32 value){return value+19;}
fn(int32)->int32 Select(){return First;}
int32 main(){fn(int32)->int32 callback=First;if(callback(3)!=10){return 1;}
callback=Second;if(callback(3)!=22||Select()(3)!=10){return 2;}
fn(int32)->int32 conditional=true?First:Second;if(conditional(5)!=12){return 3;}
fn(int64)->int64 wide=&First;if(wide(5)!=16){return 4;}
fn(int32)->int32 callbacks[2]=[First,Second];if(callbacks[0](5)!=12||callbacks[1](5)!=24){return 5;}
return 0;}
''', 'contextual-named-functions')

    def test_parameter_overloads_generics_refs_and_aggregate_returns(self):
        self.execute_targets('''struct Row{public int64 id;public uint128 amount;}
T Identity<T>(T value){return value;}
int32 Identity(int32 value){return value+1;}
T Zero<T>(){return default(T);}
void Add(ref int32 value){value+=7;}
int32 AddOne(int32 value){return value+1;}
int32 Apply<T>(fn(T)->T callback,T value){return (int32)callback(value);}
int32 Consume(fn(int32)->int32 callback){return callback(11);}
int32 Consume(fn(string)->string callback){return 91;}
int32 main(){fn(Row)->Row echo=Identity;Row row=default(Row);row.id=17;row.amount=((uint128)1<<100)+19;
Row copy=echo(row);copy.id=23;if(row.id!=17||copy.amount!=row.amount){return 1;}
fn()->Row empty=Zero;if(empty().id!=0||empty().amount!=0){return 2;}
fn(ref int32)->void update=Add;int32 value=29;update(ref value);if(value!=36){return 3;}
if(Apply(Identity,(int32)7)!=8||Consume(AddOne)!=12){return 4;}
fn(int64)->int64 explicitType=Identity<int64>;if(explicitType(41)!=41){return 5;}
return 0;}
''', 'method-group-overloads-and-generics')

    def test_namespace_static_methods_foreign_adapters_and_shadowing(self):
        self.execute_targets('''namespace Values{public int32 Read(int32 value){return value+7;}}
class Readers{public static int32 Read(int32 value){return value+11;}}
extern "C" int64 Exported(int64 value){return value+19;}
int32 Read(int32 value){return value+23;}
int32 main(){fn(int32)->int32 named=Values.Read;fn(int32)->int32 method=Readers.Read;
fn(int64)->int64 foreign=Exported;if(named(3)!=10||method(3)!=14||foreign(3)!=22){return 1;}
fn(int32)->int32 Read=Readers.Read;fn(int32)->int32 shadow=Read;if(shadow(3)!=14){return 2;}
return 0;}
''', 'static-foreign-and-shadowed-method-groups')

    def test_bound_receivers_are_evaluated_once_and_keep_the_original_object(self):
        self.execute_targets('''static int32 evaluations=0;
class Reader{public int32 seed;Reader(int32 value){seed=value;}public int32 Read(int32 value){return seed+value;}
public fn(int32)->int32 Capture(){return Read;}}
Reader Identity(Reader value){evaluations++;return value;}
fn(int32)->int32 Make(Reader value){return Identity(value).Read;}
int32 main(){Reader first=new Reader(7);Reader second=new Reader(19);Reader current=first;
fn(int32)->int32 callback=Identity(current).Read;current=second;
if(evaluations!=1||callback(3)!=10||callback(5)!=12||evaluations!=1){return 1;}
fn(int32)->int32 escaped=Make(first);if(evaluations!=2||escaped(11)!=18){return 2;}
fn(int32)->int32 implicitReceiver=first.Capture();if(implicitReceiver(13)!=20){return 3;}
fn(int32)->int32 callbacks[2]=[first.Read,second.Read];if(callbacks[0](1)!=8||callbacks[1](1)!=20){return 4;}
fn(int32)->int32 explicitAddress=&first.Read;if(explicitAddress(17)!=24){return 5;}
delete callback;delete escaped;delete implicitReceiver;delete callbacks[0];delete callbacks[1];delete explicitAddress;delete first;delete second;return 0;}
''', 'bound-receiver-once-and-escape')

    def test_bound_structs_own_mutable_copies_including_wide_and_fixed_fields(self):
        self.execute_targets('''struct Row{public int64 id;public uint128 amount;public byte key[3];
public Row Bump(ref int32 count){id++;amount+=7;key[1]++;count++;return this;}public void Touch(ref int32 count){count++;}}
fn(ref int32)->Row Capture(ref Row value){return value.Bump;}
int32 main(){Row original=default(Row);original.id=17;original.amount=((uint128)1<<100)+19;original.key[1]=23;
fn(ref int32)->Row callback=Capture(ref original);original.id=31;original.key[1]=29;int32 count=0;
Row a=callback(ref count);Row b=callback(ref count);
if(count!=2||a.id!=18||b.id!=19||a.amount+7!=b.amount||a.key[1]!=24||b.key[1]!=25){return 1;}
if(original.id!=31||original.amount+14!=b.amount||original.key[1]!=29){return 2;}
fn(ref int32)->void touch=original.Touch;touch(ref count);if(count!=3){return 3;}
let Row frozen=original;fn(ref int32)->Row readonlyCallback=frozen.Bump;Row c=readonlyCallback(ref count);
if(count!=4||c.id!=32||frozen.id!=31){return 4;}
delete callback;delete touch;delete readonlyCallback;return 0;}
''', 'bound-struct-owned-copy')

    def test_bound_virtual_generic_default_explicit_and_secondary_methods(self):
        self.execute_targets('''interface IReader{int32 Read(int32 value){return value+41;}}
class Base{public virtual T Echo<T>(T value){return value;}public virtual int32 Read(int32 value){return value+7;}}
class Other{public int32 seed;Other(int32 value){seed=value;}public int32 Offset(int32 value){return seed+value;}}
class Derived:Base,Other,IReader{Derived():base<Base>(),base<Other>(19){}
public override T Echo<T>(T value){return value;}
public override int32 Read(int32 value){return value+11;}
int32 IReader.Read(int32 value){return value+23;}
public fn(int32)->int32 CaptureBase(){return base.Read;}}
class Defaults:IReader{}
int32 main(){Derived object=new Derived();Base baseValue=object;IReader view=object;
fn(int32)->int32 virtualCall=baseValue.Read;fn(int64)->int64 genericCall=baseValue.Echo;
fn(int64)->int64 explicitGeneric=object.Echo<int64>;
fn(int32)->int32 secondary=object.Offset;fn(int32)->int32 explicitCall=view.Read;
fn(int32)->int32 directBase=object.CaptureBase();Defaults defaults=new Defaults();IReader defaultView=defaults;
fn(int32)->int32 defaultCall=defaultView.Read;
if(virtualCall(3)!=14||genericCall(43)!=43||explicitGeneric(47)!=47||secondary(3)!=22||explicitCall(3)!=26||directBase(3)!=10||defaultCall(3)!=44){return 1;}
delete virtualCall;delete genericCall;delete explicitGeneric;delete secondary;delete explicitCall;delete directBase;delete defaultCall;
delete object;delete defaults;return 0;}
''', 'bound-polymorphic-generic-methods')

    def test_repeated_bound_conversions_replace_the_lexical_owner_without_retargeting_values(self):
        self.execute_targets('''class Reader{public int32 seed;Reader(int32 value){seed=value;}public int32 Read(){return seed;}}
int32 main(){Reader first=new Reader(7);Reader second=new Reader(19);fn()->int32 callbacks[8];int32 i=0;
while(i<8){callbacks[i]=(i%2==0?first:second).Read;i++;}
i=0;while(i<8){if(callbacks[i]()!=(i%2==0?7:19)){return 1;}delete callbacks[i];i++;}
delete first;delete second;return 0;}
''', 'repeated-bound-receiver-conversions')

    def test_bound_group_rejections_preserve_access_and_borrow_rules(self):
        cases = {
            'private-member': 'class Reader{private int32 Read(){return 7;}}int32 main(){Reader value=new Reader();fn()->int32 callback=value.Read;return 0;}',
            'wrong-bound-ref': 'class Reader{public void Change(ref int32 value){value++;}}int32 main(){Reader value=new Reader();fn(int32)->void callback=value.Change;return 0;}',
            'borrowed-struct': 'struct Reader{public int32* value;public int32 Read(){unsafe(using krt.mem;){return *value;}}}fn()->int32 Capture(){unsafe(using krt.mem;){int32 value=7;Reader reader=default(Reader);reader.value=&value;return reader.Read;}}int32 main(){return 0;}',
            'ambiguous-bases': 'class A{public int32 Read(){return 7;}}class B{public int32 Read(){return 11;}}class Reader:A,B{}int32 main(){Reader value=new Reader();fn()->int32 callback=value.Read;return 0;}',
        }
        for name, source in cases.items():
            with self.subTest(name=name):
                path=self.work/f'{name}.krt';path.write_text(source);output=path.with_suffix('.kro')
                output.write_bytes(b'previous artifact')
                result=subprocess.run([str(COMPILER),'--linker',str(LINKER),str(path),'-c','-o',str(output)],
                                      cwd=self.work,env=self.env,capture_output=True,text=True,timeout=60)
                self.assertNotEqual(result.returncode,0,result.stdout+result.stderr)
                self.assertNotIn('E_PARSE',result.stdout+result.stderr)
                if name=='borrowed-struct':
                    self.assertIn('E_CAPTURE_BORROW',result.stdout+result.stderr)
                self.assertEqual(output.read_bytes(),b'previous artifact')

    def test_bound_groups_use_metadata_only_providers_and_the_existing_callable_abi(self):
        provider = '''namespace Records;
public struct Row{int64 id;uint128 amount;byte key[5];}
public interface Reader{int32 Read();T Echo<T>(T value){return value;}}
public class Base{public int32 seed;public Base(int32 value){seed=value;}
public virtual T Echo<T>(T value){return value;}public virtual int32 Read(){return seed;}}
private class Hidden:Base,Reader{public Hidden(int32 value):base(value){}
public override U Echo<U>(U value){seed++;return value;}int32 Reader.Read(){return seed+7;}}
Base Create(int32 value){return new Hidden(value);}
Row Invoke(fn(Row)->Row callback,Row value){return callback(value);}
'''
        consumer = '''using Records;
class Side{public int32 extra;Side(int32 value){extra=value;}public int32 Offset(){return extra;}}
class Both:Side,Base{Both():base<Side>(11),base<Base>(19){}}
int32 main(){Base value=Create(23);Reader view=(Reader)(object)value;
fn(Row)->Row echo=value.Echo;fn(int32)->int32 defaultEcho=view.Echo;fn()->int32 read=view.Read;
Row row=default(Row);row.id=31;row.amount=((uint128)1<<100)+37;row.key[4]=41;
Row copied=Invoke(echo,row);if(copied.amount!=row.amount||copied.key[4]!=41||read()!=31||defaultEcho(43)!=43){return 1;}
Both both=new Both();fn()->int32 secondary=both.Read;fn()->int32 primary=both.Offset;
if(secondary()!=19||primary()!=11){return 2;}
delete echo;delete defaultEcho;delete read;delete secondary;delete primary;delete value;delete both;return 0;}
'''
        for level in range(4):
            library=self.object('method-group-provider',provider,level)
            (library.parent/'Program.krt').unlink()
            folder=self.work/f'method-group-consumer-o{level}';folder.mkdir()
            path=folder/'Consumer.krt';path.write_text(consumer);client=folder/'Consumer.kro'
            result=self.invoke(path,library,f'-O{level}','-c','-o',client)
            self.assertEqual(result.returncode,0,result.stdout+result.stderr)
            self.execute_objects(library,client,level)

    def test_named_finalizers_share_ordinary_contextual_function_binding(self):
        self.execute_targets('''static int32 calls=0;
void Finalize(int64 pointer){calls++;}
int32 main(){byte[] values=new byte[16];
__krt_register_finalizer((int64)values,Finalize);
unsafe(using krt.mem;){__krt_register_finalizer((int64)values,(fn(int64)->void)0);}
fn(int64)->void callback=Finalize;__krt_register_finalizer((int64)values,callback);
delete values;return calls==1?0:1;}
''', 'named-managed-finalizer')

    def test_incompatible_and_ambiguous_method_groups_preserve_artifacts(self):
        cases = {
            'wrong-result': 'int64 Read(int32 value){return value;}int32 main(){fn(int32)->int32 callback=Read;return 0;}',
            'wrong-ref': 'void Change(ref int32 value){}int32 main(){fn(int32)->void callback=Change;return 0;}',
            'ambiguous-imports': 'namespace A{public int32 Pick(int32 value){return value;}}namespace B{public int32 Pick(int32 value){return value+1;}}using A;using B;int32 main(){fn(int32)->int32 callback=Pick;return 0;}',
        }
        for name, source in cases.items():
            with self.subTest(name=name):
                path=self.work/f'{name}.krt';path.write_text(source);output=path.with_suffix('.kro')
                output.write_bytes(b'previous artifact')
                result=subprocess.run([str(COMPILER),'--linker',str(LINKER),str(path),'-c','-o',str(output)],
                                      cwd=self.work,env=self.env,capture_output=True,text=True,timeout=60)
                self.assertNotEqual(result.returncode,0,result.stdout+result.stderr)
                self.assertNotIn('E_PARSE',result.stdout+result.stderr)
                self.assertEqual(output.read_bytes(),b'previous artifact')
