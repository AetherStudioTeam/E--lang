"""Interpolation preserves lexical scope, source positions and evaluation order."""
from Test.SelfHost.test_native_optimizer import COMPILER, NativeCompilerFixture


class InterpolationTests(NativeCompilerFixture):
    def test_mixed_formats_and_left_to_right_evaluation(self):
        self.execute(r'''
int32 Next(ref int32 i){i++;return i;}
int32 main(){
    int32 i=0;string name="星绒";char mark='!';
    string text=$"{{{name}}} {Next(ref i)}{Next(ref i)}{Next(ref i)} {true}/{false}{mark}";
    if(text!="{星绒} 123 True/False!"||i!=3){return 1;}
    int64 n=-9223372036854775808;uint128 u=((uint128)1<<100)+5;
    if($"{n} {u}"!="-9223372036854775808 1267650600228229401496703205381"){return 2;}
    float32 first=1.5;float64 second=3.75;
    if($"{first} {second}"!="1.5 3.75"){return 3;}
    string none=null;if($"a{none}{null}b"!="ab"||$""!=""){return 4;}
    return $"v{2}".Length()==2?0:5;
}
''')

    def test_nested_quotes_comments_unicode_and_capture(self):
        self.execute(r'''
int32 main(){
    int32 n=40;var f=function(int32 value)=>$"{n+value}";
    if($"a{true ? $"v={f(2)}" : "b"}"!="av=42"){return 1;}
    if($"a{"}"}b{1/*}*/+2}"!="a}b3"){return 2;}
    if($"abc\n\u4f60{1}\t\"end\""!="abc\n你1\t\"end\""){return 3;}
    return 0;
}
''')

    def test_long_segments_and_adjacent_holes(self):
        prefix = "abc" * 1000
        values = list(range(128))
        holes = ''.join('{' + str(i) + '}' for i in values)
        expected = ''.join(map(str, values))
        self.execute(f'int32 main(){{string s=$"{prefix}{holes}";'
                     f'return s=="{prefix}{expected}"?0:1;}}', levels=(0, 2))

    def test_malformed_and_untyped_holes_prevent_publication(self):
        source = self.work / "bad.krt"
        output = self.work / "preserved.kro"
        for text in ('{}', '{invalid}', '{1', 'a}b', '{1 2}', '{1+}', '{F()}', r'\uD800'):
            with self.subTest(text=text):
                source.write_text('void F(){}int32 main(){string s=$"prefix'+text+'";return 0;}')
                output.write_bytes(b'previous')
                result = self.run_process([COMPILER, '-c', source, '-o', output], cwd=self.work,
                                          env=self.env, capture_output=True, text=True, timeout=20)
                self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
                self.assertIn("E_", result.stderr)
                if text == "{invalid}":
                    self.assertIn(f":1:{source.read_text().index('invalid') + 1}:", result.stderr)
                self.assertEqual(output.read_bytes(), b'previous')
