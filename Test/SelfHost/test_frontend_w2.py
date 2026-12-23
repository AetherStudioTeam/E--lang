"""Regression tests for SelfHost frontend W2 fixes (lexer, parser, semantic)."""
import json
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

from Test.SelfHost.test_contract import ROOT, KRTC, ARKLINK, compiler_prelude
from Test.SelfHost.test_native_optimizer import COMPILER, LINKER, NativeCompilerFixture

COMPAT = "--compat-rekrtc"


def normalize_probe(body):
    if not body.rstrip().endswith('return 0;'):
        body = body.rstrip() + '\n    return 0;'
    return body


def ast_probe_body(source_text, assertions, compilation_unit=False, expected_errors=0):
    parse = "KrtParserParseCompilationUnit" if compilation_unit else "KrtParserParseFunction"
    return f'''
    string input = {json.dumps(source_text, ensure_ascii=False)};
    KrtLexer lexer = new KrtLexer(); KrtToken token = new KrtToken();
    KrtParser parser = new KrtParser();
    unsafe(using krt.mem;) {{ KrtLexerInit(lexer, (byte*)(int64)input, {len(source_text.encode())}); }}
    KrtParserInit(parser, lexer, token);
    KrtAstNode unit = {parse}(parser);
    if (parser.errors != {expected_errors} || token.kind != KrtTokenKind.Eof) {{ return 1; }}
    {assertions}
    return 0;
'''


class FrontendProbeTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.probes = {}

        def collect(body):
            cls.probes.setdefault(normalize_probe(body), len(cls.probes))

        for name in unittest.defaultTestLoader.getTestCaseNames(cls):
            fixture = cls(name)
            fixture.check_probe = collect
            getattr(fixture, name)()

        directory = tempfile.TemporaryDirectory(prefix='krt-frontend-w2-')
        cls.addClassCleanup(directory.cleanup)
        cls.work = Path(directory.name)
        cls.binary = cls.work / 'frontend-w2-test'
        source = cls.work / 'FrontendW2Test.krt'
        compiler = os.environ.get("SELFHOST_COMPILER")
        parts = ('Compiler/Frontend/Lexer/Lexer.krt', 'Compiler/Frontend/Parser/Parser.krt')
        prelude = compiler_prelude(parts, native=bool(compiler))
        functions = [f'\nint32 Probe{index}() {{\n{body}\n}}\n' for body, index in cls.probes.items()]
        dispatch = [f'    if(id=={i}){{return Probe{i}();}}' for i in cls.probes.values()]
        source.write_text('\n'.join([
            prelude, *functions, 'int32 main(){int32 id=0;',
            '    unsafe(using krt.mem;){if(syscall(0,0,(int64)&id,4,0,0,0)!=4){return 254;}}',
            *dispatch, '    return 255;', '}',
        ]))
        command = ([str(Path(compiler).resolve()), '-O2', '--linker', str(ARKLINK)] if compiler
                   else [str(KRTC), '-O2'])
        result = subprocess.run([*command, str(source), 'output', str(cls.binary)], cwd=cls.work,
                                capture_output=True, text=True, timeout=900)
        if result.returncode:
            raise AssertionError(result.stdout + result.stderr)

    def check_probe(self, body):
        index = self.probes[normalize_probe(body)]
        result = subprocess.run([str(self.binary)], cwd=self.work, input=index.to_bytes(4, 'little'),
                                capture_output=True, timeout=10)
        self.assertEqual(result.returncode, 0, (result.stdout, result.stderr))

    def check_ast(self, source_text, assertions, compilation_unit=False, expected_errors=0):
        self.check_probe(ast_probe_body(source_text, assertions, compilation_unit, expected_errors))

    def test_crlf_and_isolated_cr_count_one_line(self):
        crlf = "int32 main() {\r\n    int32 value = 1;\r\n    return value;\r\n}"
        self.check_probe(f'''
    string input = {json.dumps(crlf)};
    KrtLexer lexer = new KrtLexer(); KrtToken token = new KrtToken();
    unsafe(using krt.mem;) {{ KrtLexerInit(lexer, (byte*)(int64)input, {len(crlf)}); }}
    KrtLexerNext(lexer, token);
    if (token.line != 1 || token.column != 1) {{ return 2; }}
    KrtLexerNext(lexer, token); KrtLexerNext(lexer, token); KrtLexerNext(lexer, token); KrtLexerNext(lexer, token);
    if (token.line != 1 || token.column != 14) {{ return 3; }}
    KrtLexerNext(lexer, token);
    if (token.line != 2 || token.column != 5) {{ return 4; }}
    KrtLexerNext(lexer, token); KrtLexerNext(lexer, token); KrtLexerNext(lexer, token); KrtLexerNext(lexer, token);
    KrtLexerNext(lexer, token);
    if (token.line != 3 || token.column != 5) {{ return 5; }}
    KrtLexerNext(lexer, token); KrtLexerNext(lexer, token); KrtLexerNext(lexer, token);
    if (token.line != 4 || token.column != 1) {{ return 6; }}
    KrtLexerNext(lexer, token);
    if (token.kind != KrtTokenKind.Eof || token.line != 4 || token.column != 2) {{ return 7; }}
''')
        cr = "int32 main() {\r    return 0;\r}"
        self.check_probe(f'''
    string input = {json.dumps(cr)};
    KrtLexer lexer = new KrtLexer(); KrtToken token = new KrtToken();
    unsafe(using krt.mem;) {{ KrtLexerInit(lexer, (byte*)(int64)input, {len(cr)}); }}
    KrtLexerNext(lexer, token); KrtLexerNext(lexer, token); KrtLexerNext(lexer, token);
    KrtLexerNext(lexer, token); KrtLexerNext(lexer, token); KrtLexerNext(lexer, token);
    if (token.line != 2 || token.column != 5) {{ return 2; }}
    KrtLexerNext(lexer, token); KrtLexerNext(lexer, token); KrtLexerNext(lexer, token);
    if (token.line != 3 || token.column != 1) {{ return 3; }}
    KrtLexerNext(lexer, token);
    if (token.kind != KrtTokenKind.Eof || token.line != 3 || token.column != 2) {{ return 4; }}
''')
        lf = "int32 main() {\n    return 0;\n}"
        self.check_probe(f'''
    string input = {json.dumps(lf)};
    KrtLexer lexer = new KrtLexer(); KrtToken token = new KrtToken();
    unsafe(using krt.mem;) {{ KrtLexerInit(lexer, (byte*)(int64)input, {len(lf)}); }}
    KrtLexerNext(lexer, token); KrtLexerNext(lexer, token); KrtLexerNext(lexer, token);
    KrtLexerNext(lexer, token); KrtLexerNext(lexer, token); KrtLexerNext(lexer, token);
    if (token.line != 2 || token.column != 5) {{ return 2; }}
    KrtLexerNext(lexer, token); KrtLexerNext(lexer, token); KrtLexerNext(lexer, token);
    if (token.line != 3 || token.column != 1) {{ return 3; }}
    KrtLexerNext(lexer, token);
    if (token.kind != KrtTokenKind.Eof || token.line != 3 || token.column != 2) {{ return 4; }}
''')

    def test_declaration_boundary_recognizes_extern_c(self):
        for source in ('extern "C" int32 foreign(int32 value);',
                       'extern "C" [library="m"] int32 other(int32 value);'):
            with self.subTest(source=source):
                self.check_probe(f'''
    string input = {json.dumps(source)};
    KrtLexer lexer = new KrtLexer(); KrtToken token = new KrtToken(); KrtParser parser = new KrtParser();
    unsafe(using krt.mem;) {{ KrtLexerInit(lexer, (byte*)(int64)input, {len(source)}); }}
    KrtParserInit(parser, lexer, token);
    if (!KrtParserDeclarationBoundary(parser)) {{ return 2; }}
''')

    def test_partial_is_type_modifier_only(self):
        self.check_probe('''
    string input = "partial void foo();";
    KrtLexer lexer = new KrtLexer(); KrtToken token = new KrtToken(); KrtParser parser = new KrtParser();
    unsafe(using krt.mem;) { KrtLexerInit(lexer, (byte*)(int64)input, 19); }
    KrtParserInit(parser, lexer, token);
    if (KrtParserFunctionDeclarationAhead(parser)) { return 2; }
''')
        self.check_probe('''
    string input = "partial foo() { return 0; }";
    KrtLexer lexer = new KrtLexer(); KrtToken token = new KrtToken(); KrtParser parser = new KrtParser();
    unsafe(using krt.mem;) { KrtLexerInit(lexer, (byte*)(int64)input, 27); }
    KrtParserInit(parser, lexer, token);
    if (!KrtParserFunctionDeclarationAhead(parser)) { return 2; }
''')
        self.check_ast('partial class Kept { int32 value; } int32 main(){ return 0; }', '''
    if (unit.declarations == null || unit.declarations.kind != KrtAstKind.TypeDeclaration || unit.declarations.syntax_modifiers != 2048) { return 2; }
    if (unit.left == null || unit.left.name_length != 4) { return 3; }
''', compilation_unit=True)

    def test_expression_statements_start_with_dollar_and_bracket(self):
        self.check_ast('int32 main(){ $"value"; [1,2]; return 0; }', '''
    KrtAstNode block = unit.left;
    if (block.kind != KrtAstKind.Block || block.left.kind != KrtAstKind.Expression || block.left.left.kind != KrtAstKind.InterpolatedString) { return 2; }
    if (block.left.next.kind != KrtAstKind.Expression || block.left.next.left.kind != KrtAstKind.ArrayLiteral) { return 3; }
    if (block.left.next.left.child_count != 2) { return 4; }
    if (block.left.next.next.kind != KrtAstKind.Return || block.left.next.next.left.value != 0) { return 5; }
''')

    def test_operator_guards_eof_and_non_punctuation(self):
        self.check_probe('''
    string input = "abcXYZ";
    KrtLexer lexer = new KrtLexer(); KrtToken token = new KrtToken(); KrtParser parser = new KrtParser();
    unsafe(using krt.mem;) { KrtLexerInit(lexer, (byte*)(int64)input, 3); }
    KrtParserInit(parser, lexer, token);
    if (KrtParserOperator(parser) != 0) { return 2; }
    KrtLexerNext(parser.lexer, parser.token);
    if (parser.token.kind != KrtTokenKind.Eof || KrtParserOperator(parser) != 0) { return 3; }
''')
        self.check_probe('''
    string input = "+ == is &=";
    KrtLexer lexer = new KrtLexer(); KrtToken token = new KrtToken(); KrtParser parser = new KrtParser();
    unsafe(using krt.mem;) { KrtLexerInit(lexer, (byte*)(int64)input, 10); }
    KrtParserInit(parser, lexer, token);
    if (KrtParserOperator(parser) != 43) { return 2; }
    KrtLexerNext(parser.lexer, parser.token);
    if (KrtParserOperator(parser) != 61) { return 3; }
    KrtLexerNext(parser.lexer, parser.token);
    if (KrtParserOperator(parser) != 115) { return 4; }
    KrtLexerNext(parser.lexer, parser.token);
    if (KrtParserOperator(parser) != 117) { return 5; }
''')

    def test_unary_spans_include_operator(self):
        source = 'int32 main(){return -x + !y + *p + ~z + &w + ref q;}'
        minus = source.index('-x')
        bang = source.index('!y')
        star = source.index('*p')
        tilde = source.index('~z')
        amp = source.index('&w')
        ref = source.index('ref q')
        end = source.index('q;') + 1
        self.check_ast(source, f'''
    KrtAstNode expression = unit.left.left.left;
    if (expression.kind != KrtAstKind.Binary || expression.start != {minus} || expression.length != {end - minus}) {{ return 2; }}
    KrtAstNode ref_node = expression.right;
    if (ref_node.kind != KrtAstKind.Unary || ref_node.op != 200 || ref_node.start != {ref} || ref_node.length != 5) {{ return 3; }}
    KrtAstNode amp_node = expression.left.right;
    if (amp_node.kind != KrtAstKind.Unary || amp_node.op != 38 || amp_node.start != {amp} || amp_node.length != 2) {{ return 4; }}
    KrtAstNode tilde_node = expression.left.left.right;
    if (tilde_node.kind != KrtAstKind.Unary || tilde_node.op != 126 || tilde_node.start != {tilde} || tilde_node.length != 2) {{ return 5; }}
    KrtAstNode star_node = expression.left.left.left.right;
    if (star_node.kind != KrtAstKind.Unary || star_node.op != 42 || star_node.start != {star} || star_node.length != 2) {{ return 6; }}
    KrtAstNode bang_node = expression.left.left.left.left.right;
    if (bang_node.kind != KrtAstKind.Unary || bang_node.op != 33 || bang_node.start != {bang} || bang_node.length != 2) {{ return 7; }}
    KrtAstNode minus_node = expression.left.left.left.left.left;
    if (minus_node.kind != KrtAstKind.Unary || minus_node.op != 45 || minus_node.start != {minus} || minus_node.length != 2) {{ return 8; }}
    if (minus_node.left.kind != KrtAstKind.Identifier || minus_node.left.start != {minus + 1} || minus_node.left.length != 1) {{ return 9; }}
''')


@unittest.skipUnless(COMPILER.is_file() and LINKER.is_file(), "build the native compiler and ArkLink first")
class FrontendSemanticTests(NativeCompilerFixture):
    def reject(self, source, *flags, diagnostic="E_"):
        path = self.work / "reject.krt"
        path.write_text(source)
        result = self.run_process([str(COMPILER), "--linker", str(LINKER), *flags, str(path), "--check"],
                                  cwd=self.work, env=self.env, capture_output=True, text=True, timeout=60)
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn(diagnostic, result.stderr)
        return result

    def run_compat(self, source, expected=0):
        path = self.work / "program.krt"
        path.write_text(source)
        output = self.work / "program"
        result = self.run_process([str(COMPILER), "--linker", str(LINKER), COMPAT, str(path), "-o", str(output)],
                                  cwd=self.work, env=self.env, capture_output=True, text=True, timeout=60)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        run = self.run_process([str(output)], cwd=self.work, env=self.env, capture_output=True, timeout=15)
        self.assertEqual(run.returncode, expected, run.stdout + run.stderr)

    def test_ternary_null_rejects_inline_values(self):
        cases = {
            'struct-null-first': 'struct Pair{public int32 a;public int32 b;}int32 main(){bool flag=true;Pair p=default(Pair);Pair q=flag?null:p;return q.a;}',
            'struct-null-last': 'struct Pair{public int32 a;public int32 b;}int32 main(){bool flag=true;Pair p=default(Pair);Pair q=flag?p:null;return q.a;}',
            'fixed-array-null-first': 'int32 main(){bool flag=true;int32 values[2]=[1,2];int32 other[2]=flag?null:values;return other[0];}',
            'fixed-array-null-last': 'int32 main(){bool flag=true;int32 values[2]=[1,2];int32 other[2]=flag?values:null;return other[0];}',
            'wide-null-first': 'int32 main(){bool flag=true;int128 wide=1;int128 other=flag?null:wide;return 0;}',
            'wide-null-last': 'int32 main(){bool flag=true;int128 wide=1;int128 other=flag?wide:null;return 0;}',
        }
        for name, source in cases.items():
            with self.subTest(case=name):
                self.reject(source, diagnostic="E_")

    def test_ternary_null_allows_reference_values(self):
        self.execute('''
class Box{public int32 value=7;}
int32 main(){bool flag=true;Box box=new Box();Box maybe=flag?null:box;Box other=flag?box:null;
int32[] items=[1,2];int32[] none=flag?null:items;int32[] none2=flag?items:null;
if(maybe!=null||other==null||none!=null||none2==null){return 1;}
return 0;}
''')

    def test_unsafe_depth_inherited_by_probes_and_lambdas(self):
        self.run_compat('''
int32 Sum(int32[] values){return values[0];}
int32 Pick(int32 value){return value;}
int32 Pick(int32 left,int32 right){return left+right;}
T First<T>(T[] values){return values[0];}
int32 main(){
    unsafe(using krt.mem;){
        int32 x=20;int32 y=22;int32* p=&x;int32* q=&y;
        if(Sum([*p])!=20){return 1;}
        if(First([*p])!=20){return 2;}
        if(Pick(true?*p:*q)!=20){return 3;}
        fn(int32*)->int32 read=function(int32* slot)=>*slot;
        if(read(p)!=20){return 4;}
    }
    return 0;
}
''')

    def test_candidate_probe_isolates_access_error(self):
        api = self.work / "api.krt"
        api.write_text('''
private class Hidden{public int32 value;}
public void Consume(ref Hidden value){value.value=42;}
public int32 Consume(int32 value){return value+1;}
public class Box{
    public Box(ref Hidden value){}
    public Box(int32 value){}
}
''')
        source = self.work / "main.krt"
        source.write_text('''
int32 main(){
    int32 x=1;
    if(Consume(x)!=2){return 1;}
    Box box=new Box(x);
    return missing;
}
''')
        result = self.run_process([str(COMPILER), "--linker", str(LINKER), COMPAT, str(api), str(source), "--check"],
                                  cwd=self.work, env=self.env, capture_output=True, text=True, timeout=60)
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn("E_LOWER", result.stderr)
        self.assertNotIn("E_ACCESS", result.stderr)


class LegacySemanticContractTests(unittest.TestCase):
    def test_else_if_final_alternate_is_validated_and_bound(self):
        parts = [
            'Compiler/Frontend/Lexer/Lexer.krt',
            'Compiler/Frontend/Parser/Parser.krt',
            'Compiler/Frontend/Semantic/Semantic.krt',
        ]
        prelude = compiler_prelude(parts)
        cases = [
            ('void worker(int32 value){if(value==1){return;}else if(value==2){return;}else{break;}}', 'validate', False),
            ('int32 main(){int32 x=1;if(x==1){return 1;}else if(x==2){return 2;}else{missing;return 0;}}', 'bind', False),
            ('int32 main(){int32 x=1;if(x==1){if(x==2){return 1;}else if(x==3){return 2;}else{missing;return 3;}}return 0;}', 'bind', False),
            ('int32 helper(int32 a){return a;}int32 main(){int32 x=1;if(x==1){return 1;}else if(x==2){return 2;}else{return helper();}}', 'resolve', False),
            ('int32 main(){int32 x=1;if(x==1){return 1;}else if(x==2){return 2;}else{return 3;}}', 'bind', True),
        ]
        functions = []
        dispatch = []
        for index, (text, mode, expected) in enumerate(cases):
            parse = 'KrtParserParseCompilationUnit' if mode == 'resolve' else 'KrtParserParseFunction'
            if mode == 'validate':
                check = 'if (KrtSemanticValidateFunction(unit)) { return 2; }'
            elif mode == 'bind':
                check = f'if (KrtSemanticBindLocals(unit, lexer.source) != {str(expected).lower()}) {{ return 2; }}'
            else:
                check = 'if (KrtSemanticResolveModuleCalls(unit, lexer.source)) { return 2; }'
            functions.append(f'''
int32 Case{index}() {{
    string input = {json.dumps(text)};
    KrtLexer lexer = new KrtLexer(); KrtToken token = new KrtToken(); KrtParser parser = new KrtParser();
    unsafe(using krt.mem;) {{ KrtLexerInit(lexer, (byte*)(int64)input, {len(text)}); }}
    KrtParserInit(parser, lexer, token);
    KrtAstNode unit = {parse}(parser);
    if (parser.errors != 0) {{ return 1; }}
    {check}
    return 0;
}}
''')
            dispatch.append(f'    if(id=={index}){{return Case{index}();}}')
        main = '\n'.join([
            prelude, *functions, 'int32 main(){int32 id=0;',
            '    unsafe(using krt.mem;){if(syscall(0,0,(int64)&id,4,0,0,0)!=4){return 254;}}',
            *dispatch, '    return 255;', '}',
        ])
        with tempfile.TemporaryDirectory(prefix='krt-legacy-elseif-') as directory:
            work = Path(directory)
            source = work / 'LegacyElseIf.krt'
            source.write_text(main)
            binary = work / 'legacy-elseif'
            build = subprocess.run([str(KRTC), '-O2', str(source), 'output', str(binary)],
                                   cwd=work, capture_output=True, text=True, timeout=300)
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            self.assertEqual(subprocess.run([str(binary)], input=(0).to_bytes(4, 'little'), timeout=10).returncode, 0)


if __name__ == "__main__":
    unittest.main()
