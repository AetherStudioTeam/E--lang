"""Regression tests for SelfHost frontend W3 fixes (parser, semantic, runtime)."""
import json
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

from Test.SelfHost.test_contract import ROOT, KRTC, ARKLINK, compiler_prelude
from Test.SelfHost.test_native_optimizer import COMPILER, LINKER, NativeCompilerFixture
from Test.SelfHost.Bootstrap import seed_source_bundle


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

        directory = tempfile.TemporaryDirectory(prefix='krt-frontend-w3-')
        cls.addClassCleanup(directory.cleanup)
        cls.work = Path(directory.name)
        cls.binary = cls.work / 'frontend-w3-test'
        source = cls.work / 'FrontendW3Test.krt'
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

    def test_base_constructor_call_span(self):
        source = 'class Parent{public Parent(int32 value){}}class Child:Parent{public Child(int32 value):base(value){}}'
        start = source.index('base(value)')
        self.check_ast(source, f'''
    KrtAstNode child = unit.declarations.next;
    if (child == null || child.declarations == null) {{ return 2; }}
    KrtAstNode call = child.declarations.native_base_call;
    if (call == null || call.kind != KrtAstKind.Call || call.op != 222) {{ return 3; }}
    if (call.start != {start} || call.length != 11) {{ return 4; }}
''', compilation_unit=True)

    def test_global_constant_length_and_child_count(self):
        source = 'const int32 Limit = 42; int32 main(){return 0;}'
        self.check_ast(source, '''
    KrtAstNode constant = unit.body;
    if (constant == null || constant.kind != KrtAstKind.Variable) { return 2; }
    if (constant.length != 17 || constant.child_count != 1) { return 3; }
    if (constant.left == null || constant.left.value != 42) { return 4; }
''', compilation_unit=True)

    def test_keyword_member_without_paren_reports_error(self):
        self.check_ast('class Bad { function x; } int32 main(){return 0;}', '''
    KrtAstNode type = unit.declarations;
    if (type == null || type.kind != KrtAstKind.TypeDeclaration) { return 2; }
    if (type.body != null) { return 3; }
''', compilation_unit=True, expected_errors=1)

    def test_parse_body_preserves_outer_closing_brace(self):
        self.check_ast('int32 main(){ if(1) }', '''
    KrtAstNode block = unit.left;
    if (block == null || block.kind != KrtAstKind.Block) { return 2; }
    KrtAstNode malformed = block.left;
    if (malformed == null || malformed.kind != KrtAstKind.Invalid || malformed.left == null) { return 3; }
    KrtAstNode statement = malformed.left;
    if (statement.kind != KrtAstKind.If) { return 4; }
    if (statement.right == null || statement.right.kind != KrtAstKind.Block || statement.right.left != null) { return 5; }
''', expected_errors=1)

    def test_postfix_error_paths_finish_guard(self):
        source = 'int32 main(){ return a?.; }'
        self.check_ast(source, '''
    KrtAstNode malformed = unit.left.left;
    if (malformed == null || malformed.kind != KrtAstKind.Invalid || malformed.left == null) { return 2; }
    KrtAstNode statement = malformed.left;
    if (statement.kind != KrtAstKind.Return) { return 3; }
    KrtAstNode guard = statement.left;
    if (guard == null || guard.kind != KrtAstKind.NullConditional) { return 4; }
    if (guard.length != 1) { return 5; }
''', expected_errors=1)

    def test_type_arguments_span_excludes_trailing_trivia(self):
        source = 'int32 main(){ Foo<int> x; return 0; }'
        self.check_ast(source, '''
    KrtAstNode statement = unit.left.left;
    if (statement == null || statement.kind != KrtAstKind.Variable) { return 2; }
    KrtAstNode type = statement.syntax_type;
    if (type == null || type.left == null) { return 3; }
    if (type.left.length != 5 || type.left.type_length != 5) { return 4; }
''')


class SemanticProbeTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.probes = {}

        def collect(body):
            cls.probes.setdefault(normalize_probe(body), len(cls.probes))

        for name in unittest.defaultTestLoader.getTestCaseNames(cls):
            fixture = cls(name)
            fixture.check_probe = collect
            getattr(fixture, name)()

        directory = tempfile.TemporaryDirectory(prefix='krt-semantic-w3-')
        cls.addClassCleanup(directory.cleanup)
        cls.work = Path(directory.name)
        cls.binary = cls.work / 'semantic-w3-test'
        source = cls.work / 'SemanticW3Test.krt'
        parts = sorted(path for path in (ROOT / 'SelfHost').rglob('*.krt')
                       if path.name not in {'Main.krt', 'project.krt'})
        prelude = seed_source_bundle(parts)
        functions = [f'\nint32 Probe{index}() {{\n{body}\n}}\n' for body, index in cls.probes.items()]
        dispatch = [f'    if(id=={i}){{return Probe{i}();}}' for i in cls.probes.values()]
        source.write_text('\n'.join([
            prelude, *functions, 'int32 main(){int32 id=0;',
            '    unsafe(using krt.mem;){if(syscall(0,0,(int64)&id,4,0,0,0)!=4){return 254;}}',
            *dispatch, '    return 255;', '}',
        ]))
        result = subprocess.run([str(KRTC), '-O2', str(source), 'output', str(cls.binary)],
                                cwd=cls.work, capture_output=True, text=True, timeout=900)
        if result.returncode:
            raise AssertionError(result.stdout + result.stderr)

    def check_probe(self, body):
        index = self.probes[normalize_probe(body)]
        result = subprocess.run([str(self.binary)], cwd=self.work, input=index.to_bytes(4, 'little'),
                                capture_output=True, timeout=10)
        self.assertEqual(result.returncode, 0, (result.stdout, result.stderr))

    def test_array_literal_argument_does_not_rebind_new_or_typetest(self):
        source = ('class Foo{} class Bar{} int32 f(Foo[] xs){return 0;} int32 g(bool[] xs){return 0;}'
                  'int32 withArray(){int32 x=1;Foo foo=new Foo();Bar b=new Bar();f([new Foo()]);g([b is Bar]);return 0;}'
                  'int32 withoutArray(){int32 x=1;Foo foo=new Foo();Bar b=new Bar();return 0;}')
        self.check_probe(f'''
    string input = {json.dumps(source)};
    KrtLexer lexer = new KrtLexer(); KrtToken token = new KrtToken(); KrtParser parser = new KrtParser();
    unsafe(using krt.mem;) {{ KrtLexerInit(lexer, (byte*)(int64)input, {len(source)}); }}
    KrtParserInit(parser, lexer, token);
    KrtAstNode module = KrtParserParseCompilationUnit(parser);
    if (parser.errors != 0) {{ return 2; }}
    KrtAstNode withArray = null; KrtAstNode withoutArray = null; KrtAstNode current = module.left;
    while (current != null) {{
        if (current.name_length == 9) {{ withArray = current; }} else if (current.name_length == 12) {{ withoutArray = current; }}
        current = current.next;
    }}
    if (withArray == null || withoutArray == null) {{ return 3; }}
    if (!KrtNativeBindFunction(withArray, module, (int64)lexer.source)) {{ return 4; }}
    if (!KrtNativeBindFunction(withoutArray, module, (int64)lexer.source)) {{ return 5; }}
    if (withArray.native_locals - withoutArray.native_locals != 2) {{ return 6; }}
''')

    def test_bind_function_aggregate_frame_failure_sets_offset(self):
        source = 'struct Big{public int32 data[4194304];} void f(Big a,Big b){}'
        offset = source.index('Big b') + 4
        self.check_probe(f'''
    string input = {json.dumps(source)};
    KrtLexer lexer = new KrtLexer(); KrtToken token = new KrtToken(); KrtParser parser = new KrtParser();
    unsafe(using krt.mem;) {{ KrtLexerInit(lexer, (byte*)(int64)input, {len(source)}); }}
    KrtParserInit(parser, lexer, token);
    KrtAstNode module = KrtParserParseCompilationUnit(parser);
    if (parser.errors != 0) {{ return 2; }}
    KrtAstNode entry = module.left;
    if (entry == null || entry.parameter_count != 2) {{ return 3; }}
    if (KrtNativeBindFunction(entry, module, (int64)lexer.source)) {{ return 4; }}
    if (entry.native_offset != {offset}) {{ return 5; }}
''')

    def test_link_number_int32_min(self):
        self.check_probe('''
    KrtLinkName name = KrtLinkNameNew();
    KrtLinkNumber(name, -2147483648);
    KrtLinkName expected = KrtLinkNameNew();
    KrtLinkText(expected, "-2147483648");
    if (!name.valid || !KrtLinkNamesEqual(name, expected)) { return 2; }
''')

    def test_foreign_variadic_failure_sets_error(self):
        source = 'extern "C" int64 varints(int32 count,...); int32 main(){ return varints(); }'
        call = source.index('varints()')
        self.check_probe(f'''
    string input = {json.dumps(source)};
    KrtLexer lexer = new KrtLexer(); KrtToken token = new KrtToken(); KrtParser parser = new KrtParser();
    unsafe(using krt.mem;) {{ KrtLexerInit(lexer, (byte*)(int64)input, {len(source)}); }}
    KrtParserInit(parser, lexer, token);
    KrtAstNode module = KrtParserParseCompilationUnit(parser);
    if (parser.errors != 0) {{ return 2; }}
    KrtAstNode entry = null; KrtAstNode current = module.left;
    while (current != null) {{
        if (current.name_length == 4) {{ entry = current; }}
        current = current.next;
    }}
    if (entry == null) {{ return 3; }}
    if (KrtNativeBindFunction(entry, module, (int64)lexer.source)) {{ return 4; }}
    if (module.native_error != 2) {{ return 5; }}
    if (entry.native_offset != {call}) {{ return 6; }}
''')

    def test_generator_type_members_saved_before_snapshot(self):
        source = ('interface Cursor{bool MoveNext();int32 Current();void Dispose();}'
                  'interface Sequence{Cursor GetEnumerator();}'
                  'Sequence Numbers(){yield return 1;}')
        self.check_probe(f'''
    string input = {json.dumps(source)};
    KrtLexer lexer = new KrtLexer(); KrtToken token = new KrtToken(); KrtParser parser = new KrtParser();
    unsafe(using krt.mem;) {{ KrtLexerInit(lexer, (byte*)(int64)input, {len(source)}); }}
    KrtParserInit(parser, lexer, token);
    KrtAstNode module = KrtParserParseCompilationUnit(parser);
    if (parser.errors != 0) {{ return 2; }}
    KrtAstNode entry = module.left;
    if (entry == null || !KrtNativeBindFunction(entry, module, (int64)lexer.source)) {{ return 3; }}
    KrtAstNode type = module.declarations; bool found = false; int32 max_count = 0;
    while (type != null) {{
        if (type.native_generator != null) {{
            found = true;
            if (!type.native_members_saved) {{ return 4; }}
            int32 count = 0; KrtAstNode method = KrtNativeTypeMemberFirst(type);
            while (method != null && method.native_owner == type) {{ count = count + 1; method = KrtNativeTypeMemberNext(method); }}
            if (count < 1) {{ return 5; }}
            if (count > max_count) {{ max_count = count; }}
        }}
        type = type.next;
    }}
    if (!found) {{ return 6; }}
    if (max_count < 2) {{ return 7; }}
''')

    def test_prepare_dispatch_failure_marks_state_three(self):
        source = 'interface I{void M();} class C:I{}'
        self.check_probe(f'''
    string input = {json.dumps(source)};
    KrtLexer lexer = new KrtLexer(); KrtToken token = new KrtToken(); KrtParser parser = new KrtParser();
    unsafe(using krt.mem;) {{ KrtLexerInit(lexer, (byte*)(int64)input, {len(source)}); }}
    KrtParserInit(parser, lexer, token);
    KrtAstNode module = KrtParserParseCompilationUnit(parser);
    if (parser.errors != 0) {{ return 2; }}
    KrtAstNode type = module.declarations.next;
    if (type == null || type.kind != KrtAstKind.TypeDeclaration) {{ return 3; }}
    if (!KrtNativeResolveInheritance(type, module, (int64)lexer.source)) {{ return 4; }}
    if (KrtNativePrepareDispatch(type, module, (int64)lexer.source)) {{ return 5; }}
    if (type.native_dispatch_state != 3) {{ return 6; }}
    if (KrtNativePrepareDispatch(type, module, (int64)lexer.source)) {{ return 7; }}
''')

    def test_scoped_runtime_restores_slots_and_preserves_selector_error(self):
        source = ('void f(byte[] value){fixed(int32* p=value){}}'
                  'void g(){lock(missing){}}')
        self.check_probe(f'''
    string input = {json.dumps(source)};
    KrtLexer lexer = new KrtLexer(); KrtToken token = new KrtToken(); KrtParser parser = new KrtParser();
    unsafe(using krt.mem;) {{ KrtLexerInit(lexer, (byte*)(int64)input, {len(source)}); }}
    KrtParserInit(parser, lexer, token);
    KrtAstNode module = KrtParserParseCompilationUnit(parser);
    if (parser.errors != 0) {{ return 2; }}
    KrtAstNode f = module.left; KrtAstNode g = f == null ? null : f.next;
    if (f == null || g == null) {{ return 3; }}
    if (KrtNativeBindFunction(f, module, (int64)lexer.source)) {{ return 4; }}
    if (f.native_locals != 1) {{ return 5; }}
    module.native_error = 0;
    if (KrtNativeBindFunction(g, module, (int64)lexer.source)) {{ return 6; }}
    if (module.native_error == 20) {{ return 7; }}
''')

    def test_fixed_array_count_preserves_syntax_array_size(self):
        source = 'int32 main(){const int32 n=2;int32 values[n];return 0;}'
        self.check_probe(f'''
    string input = {json.dumps(source)};
    KrtLexer lexer = new KrtLexer(); KrtToken token = new KrtToken(); KrtParser parser = new KrtParser();
    unsafe(using krt.mem;) {{ KrtLexerInit(lexer, (byte*)(int64)input, {len(source)}); }}
    KrtParserInit(parser, lexer, token);
    KrtAstNode module = KrtParserParseCompilationUnit(parser);
    if (parser.errors != 0) {{ return 2; }}
    KrtAstNode entry = module.left;
    if (entry == null || !KrtNativeBindFunction(entry, module, (int64)lexer.source)) {{ return 3; }}
    KrtAstNode statement = entry.left.left.next;
    if (statement == null || statement.kind != KrtAstKind.Variable) {{ return 4; }}
    if (statement.native_fixed_length != 2) {{ return 5; }}
    if (statement.syntax_array_size == null || statement.syntax_array_size.kind != KrtAstKind.Identifier) {{ return 6; }}
''')

    def test_alias_name_frame_copies_type_owner(self):
        self.check_probe('''
    KrtAstNode owner = KrtAstMake(KrtAstKind.TypeDeclaration, 0, 0);
    KrtUsingScope scope = KrtParserUsingScope(null, null, 0);
    scope.type_owner = owner;
    KrtUsingScope copy = KrtNativeAliasNameFrame(scope);
    if (copy == null || copy.type_owner != owner) { return 2; }
''')

    def test_instantiate_function_does_not_attach_on_registry_failure(self):
        source = 'T id<T>(T x){return x;}'
        self.check_probe(f'''
    string input = {json.dumps(source)};
    KrtLexer lexer = new KrtLexer(); KrtToken token = new KrtToken(); KrtParser parser = new KrtParser();
    unsafe(using krt.mem;) {{ KrtLexerInit(lexer, (byte*)(int64)input, {len(source)}); }}
    KrtParserInit(parser, lexer, token);
    KrtAstNode module = KrtParserParseCompilationUnit(parser);
    if (parser.errors != 0) {{ return 2; }}
    KrtAstNode declaration = module.left;
    if (declaration == null || declaration.native_generic_parameters == null) {{ return 3; }}
    KrtAstNode arguments = KrtAstMake(KrtAstKind.Type, 0, 0); arguments.native_bits = 32; arguments.native_width = 4;
    KrtGenericRegistry registry = KrtGenericRegistryFor(module);
    if (registry == null) {{ return 4; }}
    int32 slot = KrtGenericRegistrySlot(registry, declaration, arguments);
    if (slot < 0) {{ return 5; }}
    registry.declarations[slot] = declaration; registry.arguments[slot] = arguments;
    registry.instances[slot] = KrtAstMake(KrtAstKind.Type, 0, 0); registry.states[slot] = 1;
    if (KrtNativeInstantiateFunction(declaration, arguments, module) != null) {{ return 6; }}
    if (declaration.native_instances != null) {{ return 7; }}
''')


@unittest.skipUnless(COMPILER.is_file() and LINKER.is_file(), "build the native compiler and ArkLink first")
class NativeCompilerTests(NativeCompilerFixture):
    def check_reject(self, source, diagnostic, absent=None):
        path = self.work / "reject.krt"
        path.write_text(source)
        result = self.run_process([str(COMPILER), "--linker", str(LINKER), str(path), "--check"],
                                  cwd=self.work, env=self.env, capture_output=True, text=True, timeout=60)
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn(diagnostic, result.stderr)
        if absent is not None:
            self.assertNotIn(absent, result.stderr)
        return result

    def test_async_foreach_preserves_underlying_binding_error(self):
        self.check_reject('''
using System.Threading.Tasks;
async Task<int32> Work(){await foreach(int32 value in missing){return value;}return 0;}
int32 main(){return 0;}
''', "E_LOWER", absent="E_ASYNC")

    def test_async_prepare_reports_async_error_for_invalid_get_result(self):
        self.check_reject('''
interface BadTask<T>{bool Resume();void GetResult();void Dispose();bool IsCompleted();BadTask<T> GetAwaiter();void DisposeAsync();}
async BadTask<int32> Work(){return 0;}
int32 main(){return 0;}
''', "E_ASYNC")

    def test_scoped_runtime_preserves_selector_error(self):
        self.check_reject('int32 main(){lock(missing){}return 0;}', "E_LOWER", absent="E_SCOPED_RUNTIME")


if __name__ == "__main__":
    unittest.main()
