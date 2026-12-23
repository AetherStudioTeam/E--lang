"""External buffers have no managed header. Managed arrays still enforce their extent."""
from Test.SelfHost.test_native_optimizer import NativeCompilerFixture


class ArrayViewTests(NativeCompilerFixture):
    def test_page_aligned_address_aliases_refs_and_rebinding(self):
        self.execute('''
using System.GC;
class Holder{public int32[] items;}
int32[] AsArray(int64 addr){return (int32[])addr;}
void Bump(ref int32 slot){slot++;}
int32 Fetch(int32[] data,int32 index){return data[index];}
int32 main(){
    int64 addr=syscall(9,0,4096,3,34,-1,0);
    if(addr<=0){return 1;}
    int32[] data=AsArray(addr);
    if(data==null||data.Length!=0||(int64)data!=addr){return 2;}
    Holder holder=new Holder();holder.items=data;
    int32 index=0;
    data[index++]=39;
    Bump(ref holder.items[0]);
    data[0]+=2;
    GC.Collect();
    if(index!=1||Fetch(holder.items,0)!=42){return 3;}
    unsafe(using krt.mem;){
        int32* p=(int32*)data;
        if((int64)p!=addr||p[0]!=42||(int64)&data[1]!=addr+4){return 4;}
        int32[] second=(int32[])p;
        second[1023]=19;
        if(data[1023]!=19){return 5;}
        delete second;
    }
    data=new int32[2];data[1]=7;
    if(data.Length()!=2||Fetch(data,1)!=7||holder.items[0]!=42){return 6;}
    delete holder.items;delete holder;delete data;
    return syscall(11,addr,4096)==0?0:7;
}
''')

    def test_string_view_can_read_the_terminator(self):
        self.execute('''
int32 main(){
    string text="abc";
    char[] view=(char[])text;
    int32 n=0;while(view[n]!='\\0'){n++;}
    if(n!=3||view[1]!='b'||(string)view!=text){return 1;}
    delete view;
    return 0;
}
''')

    def test_string_view_reports_string_byte_length(self):
        self.execute('''
int32 main(){
    string text="字面量";
    byte[] a=(byte[])text;
    if(a.Length!=9||((byte[])"字面量").Length!=9){return 1;}
    string abc="abc";
    byte[] b=(byte[])abc;
    byte[] c=(byte[])"abcdefghijklmnopqrstuvwxyz";
    if(b.Length!=3||c.Length!=26){return 2;}
    if(b[0]!=97||b[1]!=98||b[2]!=99){return 3;}
    string joined="a"+"bc";
    byte[] d=(byte[])joined;
    if(d.Length!=3||d[2]!=99){return 4;}
    if((int64)b!=(int64)abc||(string)b!=abc){return 5;}
    int32 sum=0;int32 count=0;
    foreach(byte value in b){sum=sum+value;count++;}
    if(count!=3||sum!=294){return 6;}
    char[] chars=(char[])"abc";
    int32 n=0;while(chars[n]!='\0'){n++;}
    if(n!=3||chars.Length!=3||chars[3]!=0){return 7;}
    delete a;delete b;delete c;delete d;delete chars;
    return 0;
}
''')

    def test_managed_cast_round_trip_preserves_identity_and_length(self):
        self.execute('''
int32 main(){
    int32[] a=[20,22];int64 address=(int64)a;
    int32[] b=(int32[])address;
    if(a!=b||b.Length!=2||b[0]+b[1]!=42){return 1;}
    int32[] c=(int32[])b;
    if(c!=a||c.Length!=2||((int32[])(int64)0)!=null){return 2;}
    delete a;return 0;
}
''')

    def test_null_negative_empty_and_managed_bounds_use_platform_exit(self):
        for name, body in {
            "null": "int32[] a=(int32[])(int64)0;return a[0];",
            "negative": "int32[] a=(int32[])syscall(9,0,4096,3,34,-1,0);return a[-1];",
            "empty": "int32[] a=new int32[0];return a[0];",
            "managed": "int32[] a=[1,2];int32[] b=(int32[])(int64)a;return b[2];",
            "unrelated": "int32[] a=(int32[])syscall(9,0,4096,3,34,-1,0);a=new int32[1];return a[1];",
        }.items():
            with self.subTest(name=name):
                self.execute("int32 main(){"+body+"}", expected=70)


class StackAllocationTests(NativeCompilerFixture):
    def test_dynamic_sizes_checked_before_scaling_alignment_and_narrowing(self):
        for element, count in (
            ("int32", "-1"),
            ("int32", "4611686018427387904"),
            ("byte", "(uint64)9223372036854775806"),
            ("byte", "18446744073709551615"),
            ("int32", "(uint128)18446744073709551616"),
            ("int32", "(int128)-1"),
        ):
            with self.subTest(element=element, count=count):
                self.execute("int main(){unsafe(using krt.mem;){var n=" + count +
                             ";var p=stackalloc " + element + "[n];}return 0;}", expected=70)

    def test_zero_wide_count_and_live_operands(self):
        self.execute('''
int Count(ref int order){order=order*10+2;return 3;}
int Mark(ref int order,int n){order=order*10+n;return n;}
int Fill(int a,int* p,int b){unsafe(using krt.mem;){
    p[0]=a;p[2]=b;return p[0]+p[2];
}}
int main(){unsafe(using krt.mem;){
    int order=0;
    var empty=stackalloc byte[0];
    int result=38+Fill(Mark(ref order,1),stackalloc int[(uint128)Count(ref order)],Mark(ref order,3));
    if(result!=42||order!=123){return 1;}
    return 0;
}}
''')
