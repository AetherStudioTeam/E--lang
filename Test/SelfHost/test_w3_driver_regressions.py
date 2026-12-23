"""W3 driver, platform and runtime regressions for the self-hosted compiler."""
import json
import struct
import subprocess
import unittest
from pathlib import Path

from Test.SelfHost.test_native_optimizer import COMPILER, LINKER, NativeCompilerFixture, ROOT


def harness_source(body):
    parts = [path.read_text() for path in sorted((ROOT / "SelfHost").rglob("*.krt"))
             if path.name not in {"Main.krt", "project.krt"}]
    return "using System;\nusing System.GC;\n" + "\n".join(parts) + "\n" + body


def corrupt_kro():
    header = bytearray(64)
    struct.pack_into("<I", header, 0, 5198411)
    struct.pack_into("<I", header, 4, 2)
    struct.pack_into("<I", header, 48, 1)
    struct.pack_into("<I", header, 52, 1)
    symbol = bytearray(32)
    struct.pack_into("<I", symbol, 0, 1)
    return bytes(header) + bytes(symbol) + b"\0"


class W3DriverHarnessTests(NativeCompilerFixture):
    def test_driver_memory_diagnostics_and_probe_regressions(self):
        data = self.work / "hash-data.bin"
        data.write_bytes(b"w3 package hash payload\n" * 100)
        corrupt = self.work / "corrupt.kro"
        corrupt.write_bytes(corrupt_kro())
        directory = self.work / "hash-dir"
        directory.mkdir()
        body = f'''int32 main(){{
    GC.Enable(false);
    if(!KrtDriverStringEqual(KrtDriverPlatform(),(int64)"linux")){{return 1;}}
    KrtDriverQuiet = true;
    KrtCompilerDiagnostics sentinel = new KrtCompilerDiagnostics();
    KrtCurrentDiagnostics = sentinel;
    KrtKroObject output = new KrtKroObject();
    int64 source_text = (int64)"}}";
    int32 source_length = (int32)KrtDriverStringLength(source_text);
    if(KrtCompileNativeSourceMode((string)source_text,source_length,output,false)){{return 2;}}
    if(KrtCurrentDiagnostics != sentinel){{return 3;}}
    int64 before = GC.LiveObjects();
    if(KrtCompileNativeSourceMode((string)source_text,source_length,output,false)){{return 4;}}
    int64 after = GC.LiveObjects();
    if(KrtCurrentDiagnostics != sentinel){{return 5;}}
    if(after != before){{return 6;}}
    KrtCurrentDiagnostics = null;
    delete output; delete sentinel;
    before = GC.LiveObjects();
    KrtDriverAbiState state = new KrtDriverAbiState();
    if(KrtDriverAbiRead((int64){json.dumps(str(corrupt))},state)){{return 7;}}
    KrtDriverAbiDispose(state);
    after = GC.LiveObjects();
    if(after != before){{return 8;}}
    int64 hash = KrtPackageHashFile((int64){json.dumps(str(data))});
    if(hash == 0 || KrtDriverStringLength(hash) != 64){{return 9;}}
    int64 pool_after_first = KrtDriverPool;
    int64 hash2 = KrtPackageHashFile((int64){json.dumps(str(data))});
    if(hash2 == 0 || !KrtDriverStringEqual(hash,hash2)){{return 10;}}
    if(KrtDriverPool - pool_after_first != 72){{return 11;}}
    int64 live_before = GC.LiveObjects();
    int64 pool_before_error = KrtDriverPool;
    int64 bad = KrtPackageHashFile((int64){json.dumps(str(directory))});
    if(bad != 0){{return 12;}}
    if(GC.LiveObjects() != live_before){{return 13;}}
    if(KrtDriverPool != pool_before_error){{return 14;}}
    int64 fn_text = (int64)"fn Foo(int32 value) {{ return value; }}";
    KrtLexer lexer = new KrtLexer();
    KrtToken token = new KrtToken();
    unsafe(using krt.mem;){{ KrtLexerInit(lexer,(byte*)fn_text,KrtDriverStringLength(fn_text)); }}
    KrtLexerNext(lexer,token);
    before = GC.LiveObjects();
    KrtAstNode parameters = KrtSourcesFunctionParameters(lexer,token);
    after = GC.LiveObjects();
    if(parameters != null){{return 15;}}
    if(after != before){{return 16;}}
    delete token; delete lexer;
    KrtSourceBundle bundle = new KrtSourceBundle();
    KrtSourceFile file = new KrtSourceFile();
    int64 class_text = (int64)"class Box;";
    file.original = class_text; file.transformed = class_text; file.length = KrtDriverStringLength(class_text);
    KrtSourceName known = new KrtSourceName(); known.value = (int64)"Box"; bundle.names = known;
    before = GC.LiveObjects();
    bool scanned = KrtSourcesScan(bundle,file);
    after = GC.LiveObjects();
    if(!scanned){{return 17;}}
    if(after - before > 2){{return 18;}}
    if(KrtDriverStringLength(KrtDriverGetEnv("KRT_W3_ENV")) == 0){{return 19;}}
    return 0;
}}
'''
        source = self.work / "w3-harness.krt"
        source.write_text(harness_source(body))
        emitter = self.work / "w3-harness"
        built = subprocess.run([str(COMPILER), "-O2", "--linker", str(LINKER), str(source), "-o", str(emitter)],
                               cwd=self.work, env=self.env, capture_output=True, text=True, timeout=300)
        self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
        env = dict(self.env, KRT_W3_ENV="w3-value")
        executed = subprocess.run([str(emitter)], cwd=self.work, env=env, capture_output=True, text=True, timeout=60)
        self.assertEqual(executed.returncode, 0,
                         f"status {executed.returncode}: {executed.stdout}{executed.stderr}")


class W3DriverCliTests(NativeCompilerFixture):
    def test_cli_object_extension_is_case_insensitive(self):
        source = self.work / "main.krt"
        source.write_text("int32 main(){return 42;}")
        for suffix in ("KRO", "O"):
            with self.subTest(suffix=suffix):
                obj = self.work / ("Main." + suffix)
                result = self.run_process([str(COMPILER), str(source), "-c", "-o", str(obj)],
                                          cwd=self.work, env=self.env, capture_output=True, text=True, timeout=60)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                listed = self.run_process([str(COMPILER), str(obj), "--list-sources"],
                                          cwd=self.work, env=self.env, capture_output=True, text=True, timeout=60)
                self.assertEqual(listed.returncode, 0, listed.stdout + listed.stderr)
                self.assertEqual(listed.stdout, "")
                rejected = self.run_process([str(COMPILER), str(obj), "-c"],
                                            cwd=self.work, env=self.env, capture_output=True, text=True, timeout=60)
                self.assertEqual(rejected.returncode, 1, rejected.stdout + rejected.stderr)
                self.assertIn("E_OPTION", rejected.stdout + rejected.stderr)
                self.assertIn("KRO inputs supply declaration references", rejected.stdout + rejected.stderr)

    def test_project_object_output_keeps_leading_dot_names(self):
        folder = self.work / "dots"
        (folder / "src").mkdir(parents=True)
        (folder / "dir").mkdir()
        (folder / "src" / "main.krt").write_text("int32 main(){return hidden()+nested()-3;}")
        (folder / ".hidden").write_text("int32 hidden(){return 1;}")
        (folder / "dir" / ".hidden").write_text("int32 nested(){return 2;}")
        config = folder / "project.krt"
        config.write_text('function Configure(Project p){ p.Name("dots"); p.Type("console"); p.CompileTogether(false); '
                          'p.Sources("src/main.krt", ".hidden", "dir/.hidden"); p.Output("bin/program"); }')
        result = self.run_process([str(COMPILER), "build", str(config), "--rebuild", "--linker", str(LINKER), "-j", "1"],
                                  cwd=folder, env=self.env, capture_output=True, text=True, timeout=120)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertTrue((folder / "obj" / ".hidden.kro").is_file())
        self.assertTrue((folder / "obj" / "dir" / ".hidden.kro").is_file())
        self.assertFalse((folder / "obj" / ".kro").exists())
        self.assertFalse((folder / "obj" / "dir" / ".kro").exists())
        executed = self.run_process([str(folder / "bin" / "program")], cwd=folder, env=self.env, capture_output=True, timeout=15)
        self.assertEqual(executed.returncode, 0)

    def test_unresolvable_library_root_does_not_add_zero_search_path(self):
        root = self.work / "root"
        root.mkdir()
        (root / "libs").symlink_to("libs")
        (self.work / "Helper.krt").write_text("int32 helper(){return 7;}")
        (self.work / "src").mkdir()
        (self.work / "src" / "main.krt").write_text("using Helper; int32 main(){return helper();}")
        env = dict(self.env, KAIROTE_ROOT=str(root))
        result = self.run_process([str(COMPILER), "src/main.krt", "--linker", str(LINKER), "-o", "program"],
                                  cwd=self.work, env=env, capture_output=True, text=True, timeout=60)
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("E_IMPORT", result.stdout + result.stderr)

    def test_minios_host_process_and_rename_compile(self):
        source = self.work / "minios-host.krt"
        source.write_text('''int32 main(){
    int64 first=(int64)"first"; int64 second=(int64)"second";
    int32 renamed=__KrtHostRename(first,second,false);
    int64 process=__KrtHostProcessStart((int64)"/bin/true",0,0,true);
    return renamed==0&&process>0?0:1;
}''')
        obj = self.work / "minios-host.kro"
        result = self.run_process([str(COMPILER), "--platform", "minios-x64", "-O2", "-c", str(source), "-o", str(obj)],
                                  cwd=self.work, env=self.env, capture_output=True, text=True, timeout=90)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        binary = self.work / "minios-host"
        linked = self.run_process([str(LINKER), str(obj), "--target", "elf", "-o", str(binary)],
                                  cwd=self.work, env=self.env, capture_output=True, text=True, timeout=30)
        self.assertEqual(linked.returncode, 0, linked.stdout + linked.stderr)
        assembly = subprocess.check_output(["objdump", "-d", str(binary)], text=True)
        self.assertNotRegex(assembly, r"\bsyscall\b")
        self.assertRegex(assembly, r"int\s+\$0x80")


if __name__ == "__main__":
    unittest.main()
