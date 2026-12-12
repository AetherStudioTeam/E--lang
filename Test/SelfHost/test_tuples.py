"""Tuple values must keep their field types, evaluation order and module ABI."""

from Test.SelfHost.test_native_optimizer import COMPILER, LINKER, NativeCompilerFixture


class TupleTests(NativeCompilerFixture):
    def test_value_copy_nested_members_and_lvalues(self):
        self.execute('''
int32 Next(ref int32 n){n++;return n;}
void Inc(ref int32 n){n++;}
struct Point{public int32 x;}
int32 main(){
    int32 n=39;
    var p=(Next(ref n),Next(ref n));
    if(n!=41||p.0!=40||p.1!=41){return 1;}
    var saved=p;
    p=(p.1,p.0);
    Inc(ref p.0);
    if((p).0!=42||p.1!=40||saved.0!=40||saved.1!=41){return 2;}
    Point origin;origin.x=2;
    var nested=(origin,(p,"hello"));
    origin.x=0;nested.1.0.1++;
    if(nested.0.x!=2||nested.1.0.1!=41||nested.1.1.Length()!=5||p.1!=40){return 3;}
    var many=(0,1,2,3,4,5,6,7,8,9,42);
    return many.10==42&&.5*84==42?0:4;
}
''')

    def test_layout_arrays_wide_elements_and_boxing(self):
        self.execute('''
class Holder{public (int32,int64) pair;}
struct Record{public (byte,int64,byte) data;}
(int32,int32) global=(40,2);
int32 main(){
    if(sizeof((byte,int64,byte))!=24||sizeof(Record)!=24){return 1;}
    Record record;record.data=(1,40,1);
    if(record.data.1+record.data.0+record.data.2!=42){return 2;}
    var zero=default((int32,int64));if(zero.0!=0||zero.1!=0){return 3;}
    Holder h=new Holder();h.pair=(40,2);
    (int32,int64)[] values=new (int32,int64)[2];values[1]=h.pair;h.pair.0=0;
    if(values[1].0+values[1].1!=42){return 4;}
    (int128,float64) wide=(((int128)1<<94)+42,2.5);
    if((int32)wide.0!=42||wide.1!=2.5){return 5;}
    object boxed=global;var unboxed=((int32,int32))boxed;
    return unboxed.0+unboxed.1==42?0:6;
}
''')

    def test_contextual_arguments_overloads_and_inference(self):
        self.execute('''
int32 Inc(int32 x){return x+1;}
int32 Apply((fn(int32)->int32,int32) p){return p.0(p.1);}
int32 Pick((int32,int64) p){return 1;}
int32 Pick((int32,int32) p){return 2;}
int32 Widen((int32,int64) p){return p.0+(int32)p.1;}
int32 Value<T>((T,int32) p){return p.1;}
T Last<T>((int32,T)[] a){return a[0].1;}
(T,T) Pair<T>(T x,T y){return (x,y);}
int32 WithNull((string?,int32) p){return p.1;}
int32 main(){
    if(Apply((Inc,41))!=42||Apply((function(int32 x)=>x+2,40))!=42){return 1;}
    if(Value(("a",42))!=42||Widen((40,2))!=42||WithNull((null,42))!=42){return 2;}
    if(Pick((40,2))!=2||Pick((40,(int64)2))!=1){return 3;}
    (int32,string)[] data=[(1,"abc")];var s=Last(data);
    var p=Pair<int32>(40,2);
    return s=="abc"&&p.0+p.1==42?0:4;
}
''')

    def test_independent_modules(self):
        provider = self.work / "pairs.krt"
        provider.write_text('''namespace Pairs {
public (int32,string) Make(int32 x){return (x,"hi");}
public int32 Sum((int32,string) p){return p.0+(int32)p.1.Length;}
public (int32,int64) Swap((int64,int32) p){return (p.1,p.0);}
}''')
        client = self.work / "main.krt"
        client.write_text('''using Pairs;
int32 main(){
    (int32,string) p=Make(40);
    (int64,int32) a=(40,2);
    var b=Swap(a);
    return Sum(p)==42&&b.0==2&&b.1==40?0:1;
}''')
        obj = provider.with_suffix(".kro")
        binary = self.work / "client"
        for level in (0, 2, 3):
            with self.subTest(level=level):
                self.command(provider, f"-O{level}", "-c", "-o", obj)
                self.command(client, obj, f"-O{level}", "-o", binary)
                self.assertEqual(self.run_process([binary], cwd=self.work, timeout=10).returncode, 0)

    def test_bad_shapes_do_not_replace_output(self):
        path = self.work / "invalid.krt"
        output = self.work / "saved"
        output.write_bytes(b"unchanged")
        for body in (
            "var p=(1,2);return p.2;",
            "var p=(1,2);return p.999999999999999999999999;",
            "var p=(1,2);return p.x;",
            "var p=(1,2,);return 0;",
            "var p=(null,1);return 0;",
            "(int32,string) p=(1,2);return 0;",
            "(int32,int32) p=(1,2,3);return 0;",
            "(void,int32) p;return 0;",
            "(var,int32) p;return 0;",
            "var p=(1,2);(int32,int64) q=p;return 0;",
        ):
            with self.subTest(body=body):
                path.write_text("int32 main(){" + body + "}")
                result = self.run_process([COMPILER, path, "--linker", LINKER, "-o", output],
                                          cwd=self.work, env=self.env, capture_output=True, timeout=15)
                self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
                self.assertIn(b"E_", result.stdout + result.stderr)
                self.assertEqual(output.read_bytes(), b"unchanged")
