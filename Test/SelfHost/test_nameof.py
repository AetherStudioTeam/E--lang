"""Resolve names in scope without executing the referenced expression."""
import subprocess

from Test.SelfHost.test_native_optimizer import COMPILER, NativeCompilerFixture


class NameOfTests(NativeCompilerFixture):
    def test_variables_types_methods_and_null_receivers(self):
        self.execute("""
class Box {
    public int32 item;
    public int32 Get(){return 1;}
    public int32 Get(int32 x){return x;}
}
int32 combine(int32 first,int32 second){return first+second;}
int32 main(){
    Box box=null;
    int64 value=42;
    if(nameof(value)!="value" || nameof(Box)!="Box" || nameof(combine)!="combine"){return 1;}
    if(nameof(box.item)!="item" || nameof(box.Get)!="Get" || nameof(Box.Get)!="Get"){return 2;}
    if(nameof(value)+nameof(box.item)!="valueitem"){return 3;}
    return 0;
}
""")

    def test_an_explicit_function_can_still_be_called(self):
        self.execute("int32 nameof(int32 i){return i+2;}int32 main(){return nameof(40);}", expected=42)

    def test_invalid_uses_leave_existing_output(self):
        for expression in ("missing", "b.hidden", "Box.hidden", "b.unknown", "1+2", "call()", "x,y", ""):
            with self.subTest(expression=expression):
                text = ("class Box{private int32 hidden;} int32 call(){return 1;}"
                        "int32 main(){Box b=null;int32 x=1;int32 y=2;var name=nameof("
                        + expression + ");return 0;}")
                path = self.work / "names.krt"
                output = self.work / "names.kro"
                path.write_text(text)
                output.write_bytes(b"old object")
                result = subprocess.run([COMPILER, "-c", path, "-o", output], cwd=self.work,
                                        env=self.env, capture_output=True, timeout=15)
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertRegex(result.stderr, rb"E_(LOWER|ACCESS)")
                self.assertEqual(output.read_bytes(), b"old object")
