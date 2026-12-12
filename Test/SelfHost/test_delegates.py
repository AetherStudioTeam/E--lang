"""Named delegates use the fn calling convention and participate in module contracts."""

from Test.SelfHost.test_native_optimizer import COMPILER, NativeCompilerFixture


class DelegateTests(NativeCompilerFixture):
    def test_function_values_closures_and_refs(self):
        self.execute('''
delegate int32 Mapper(int32 value);
delegate void Update(ref int32);
delegate Mapper Factory(int32);
class Job{public Mapper run;}
int32 Increment(int32 n){return n+1;}
void Bump(ref int32 n){n++;}
Mapper Add(int32 n){return function(int32 x)=>x+n;}
int32 Apply(Mapper f,int32 value){return f(value);}
int32 main(){
    Mapper m=&Increment;fn(int32)->int32 g=m;
    if(Apply(g,41)!=42||Apply(Increment,41)!=42){return 1;}
    Factory factory=Add;Job job=new Job();job.run=factory(2);
    if(job.run(40)!=42){return 2;}
    int32 value=41;Update update=Bump;update(ref value);
    if(value!=42){return 3;}
    Mapper[] callbacks=new Mapper[1];callbacks[0]=m;
    int32 result=callbacks[0](41);delete callbacks;delete job;
    return result==42?0:4;
}
''')

    def test_generic_and_nested_signatures_are_independent(self):
        self.execute('''
namespace A{public delegate T Map<T>(T value);}
namespace B{public delegate void Map(int32);}
class Box{public delegate R Convert<T,R>(T value);}
int32 Plus(int32 x){return x+2;}
string Text(int32 x){return x==42?"yes":"no";}
int32 main(){
    A.Map<int32> add=Plus;Box.Convert<int32,string> text=Text;
    A.Map<string> suffix=function(string s)=>s+"!";
    return suffix(text(add(40)))=="yes!"?0:1;
}
''')

    def test_object_metadata_and_cross_module_signatures(self):
        provider = self.work / "provider.krt"
        provider.write_text('''namespace Work{
public delegate int32 Mapper(int32 i);
public int32 Apply(Mapper m,int32 i){return m(i);}
}''')
        consumer = self.work / "consumer.krt"
        consumer.write_text('''using Work;
int32 main(){int32 baseValue=39;Mapper f=function(int32 x)=>baseValue+x;
return Apply(f,3)==42?0:1;}''')
        obj = self.work / "provider.kro"
        binary = self.work / "linked"
        for level in (0, 2, 3):
            with self.subTest(level=level):
                self.command(provider, f"-O{level}", "-c", "-o", obj)
                self.command(consumer, obj, f"-O{level}", "-o", binary)
                self.assertEqual(self.run_process([binary], cwd=self.work, timeout=10).returncode, 0)

    def test_conflicting_signatures_are_rejected_even_without_call_sites(self):
        objects = []
        for index, parameter in enumerate(("int32", "ref int32")):
            path = self.work / f"module{index}.krt"
            path.write_text(f'public delegate int32 Mapper({parameter} i);' +
                            ('int32 main(){return 0;}' if not index else 'public int32 Other(){return 2;}'))
            objects.append(path.with_suffix(".kro"))
            self.command(path, "-c", "-o", objects[-1])
        self.reject(objects, "E_ABI_LAYOUT")

    def reject(self, inputs, expected="E_"):
        output = self.work / "saved"
        output.write_bytes(b"unchanged")
        result = self.run_process([COMPILER, *inputs, "-o", output], cwd=self.work, env=self.env,
                                  capture_output=True, text=True, timeout=20)
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn(expected, result.stdout + result.stderr)
        self.assertEqual(output.read_bytes(), b"unchanged")

    def test_invalid_delegates_do_not_publish(self):
        for source in (
            'delegate int32 D(int32 x,int32 x);',
            'delegate int32 D(int32,);',
            'delegate void D(void);',
            'delegate int32 D(int32 x){return x;}',
            'delegate void D();class D{}',
            'delegate A B();delegate B A();',
            'delegate Missing D(int32);',
            'delegate void D();class Derived:D{}',
            'delegate void D(ref int32);void F(int32 x){}void Bad(){D d=F;}',
            'delegate int32 D(int32);void Bad(){D d=function(int32 x)=>x;d();}',
            'delegate void D();void Bad(){D d=new D();}',
        ):
            with self.subTest(source=source):
                path = self.work / "invalid.krt"
                path.write_text(source + 'int32 main(){return 0;}')
                self.reject([path])
