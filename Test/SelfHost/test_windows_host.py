"""Execute a Windows SelfHost compiler and Windows ArkLink as real host tools."""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile
import time
import unittest

ROOT = Path(__file__).resolve().parents[2]
WINE = os.environ.get("SELFHOST_WINE")
COMPILER = os.environ.get("SELFHOST_WINDOWS_COMPILER")
LINKER = os.environ.get("SELFHOST_WINDOWS_LINKER")


@unittest.skipUnless(WINE and COMPILER and LINKER,
                     "set SELFHOST_WINE, SELFHOST_WINDOWS_COMPILER and SELFHOST_WINDOWS_LINKER")
class WindowsHostTests(unittest.TestCase):
    def setUp(self):
        artifacts = os.environ.get("SELFHOST_TEST_ARTIFACT_DIR")
        if artifacts:
            self.work = Path(artifacts).resolve() / self.id()
            self.work.mkdir(parents=True, exist_ok=True)
        else:
            directory = tempfile.TemporaryDirectory(prefix="kairote Windows host 星绒 ")
            self.addCleanup(directory.cleanup)
            self.work = Path(directory.name)
        tools = {key: {"path": str(Path(path).resolve()),
                       "sha256": hashlib.sha256(Path(path).read_bytes()).hexdigest()}
                 for key, path in (("compiler", COMPILER), ("linker", LINKER), ("wine", WINE))}
        (self.work / "tools.json").write_text(json.dumps(tools, indent=2) + "\n")

    def command(self, arguments, ok=True, timeout=120):
        argv = list(map(str, arguments))
        started = time.monotonic()
        try:
            result = subprocess.run(argv, cwd=self.work, env=os.environ, capture_output=True,
                                    text=True, timeout=timeout)
            record = {"argv": argv, "cwd": str(self.work), "returncode": result.returncode,
                      "stdout": result.stdout, "stderr": result.stderr}
        except subprocess.TimeoutExpired as error:
            record = {"argv": argv, "cwd": str(self.work), "timeout": timeout,
                      "stdout": (error.stdout or b"").decode(errors="replace"),
                      "stderr": (error.stderr or b"").decode(errors="replace")}
            self.record(record, started)
            raise
        self.record(record, started)
        if ok:
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        else:
            self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        return result

    def record(self, record, started):
        record["seconds"] = time.monotonic() - started
        record["source_sha256"] = {str(path): hashlib.sha256(path.read_bytes()).hexdigest()
                                    for path in self.work.rglob("*.krt")}
        with (self.work / "commands.jsonl").open("a", encoding="utf-8") as trace:
            trace.write(json.dumps(record, ensure_ascii=False) + "\n")

    def compiler(self, *arguments, **kwargs):
        return self.command([WINE, COMPILER, *arguments], **kwargs)

    def test_compile_struct_class_closure_and_cross_linux(self):
        source = self.work / "结构体 类闭包.krt"
        source.write_text('''class Box{public int64 value;}
struct Packet{public int64 a;public int32 b[3];}
int32 main(){Box box=new Box();box.value=40;Packet packet;packet.a=1;packet.b[2]=1;
fn(int64)->int64 add=function(int64 n)=>{return box.value+n;};
if(add(packet.a+packet.b[2])!=42){return 1;}delete box;return 0;}
''')
        self.compiler(source, "--check")
        output = self.work / "Windows 产物.exe"
        self.compiler(source, "-O2", "--linker", LINKER, "-o", output)
        self.assertTrue(output.read_bytes().startswith(b"MZ"))
        self.command([WINE, output])
        obj = self.work / "Linux 模块.kro"
        self.compiler(source, "-O2", "--platform", "linux-x64", "-c", "-o", obj)
        linux = self.work / "Linux 产物"
        self.command([WINE, LINKER, obj, "--target", "elf", "-o", linux])
        self.assertTrue(linux.read_bytes().startswith(b"\x7fELF"))
        linux.chmod(0o755)
        self.command([linux])

    def test_project_workers_cache_and_failed_output_transaction(self):
        folder = self.work / "项目 星绒"
        folder.mkdir(exist_ok=True)
        sources = folder / "src"
        sources.mkdir(exist_ok=True)
        (sources / "Model.krt").write_text("public struct Request{public int64 value;public int32 data[3];}")
        provider = sources / "Provider.krt"
        provider.write_text("public Request Make(){Request value;value.value=37;value.data[2]=5;return value;}")
        (sources / "Main.krt").write_text("int32 main(){Request value=Make();return value.value+value.data[2]==42?0:1;}")
        config = folder / "project.krt"
        config.write_text('function Configure(Project p){p.Sources("src/*.krt");p.Output("bin/程序.exe");}', encoding="utf-8")
        result = self.compiler("build", config, "--linker", LINKER, "-j", "2")
        self.assertIn("compiling units:", result.stdout)
        output = folder / "bin/程序.exe"
        self.command([WINE, output])
        original = output.read_bytes()
        manifests = list(folder.rglob("manifest.krtcache"))
        self.assertEqual(len(manifests), 1)
        manifest = manifests[0]
        original_manifest = manifest.read_bytes()
        self.compiler("build", config, "--linker", LINKER, "-j", "2")
        self.assertEqual(output.read_bytes(), original)
        provider.write_text("public Request Make(){return Missing();}")
        self.compiler("build", config, "--linker", LINKER, "-j", "2", ok=False)
        self.assertEqual(output.read_bytes(), original)
        self.assertEqual(manifest.read_bytes(), original_manifest)
        self.command([WINE, output])

    def test_package_pack_restore_locked_repair_and_compile(self):
        registry = self.work / "registry 星绒"
        registry.mkdir(exist_ok=True)
        package = self.work / "math"
        (package / "src").mkdir(parents=True, exist_ok=True)
        (package / "package.json").write_text(json.dumps({"name": "math", "version": "1.0.0"}))
        (package / "src/math.krt").write_text("int32 PackageValue(){return 42;}")
        (registry / "math").mkdir(exist_ok=True)
        archive = registry / "math/1.0.0.krpkg"
        self.compiler("pkg", "pack", package, "-o", archive)
        project = self.work / "package project"
        project.mkdir(exist_ok=True)
        (project / "package.json").write_text(json.dumps({"name": "application", "version": "1.0.0",
                                                           "dependencies": {"math": "1.0.0"}}))
        self.compiler("pkg", "restore", project, "--registry", registry)
        lock = project / "kairote.lock"
        original_lock = lock.read_bytes()
        generation = json.loads(original_lock)["generation"]
        cache = project / ".krtpackages"
        pointer = cache / (".generation-" + generation)
        first = cache / pointer.read_text()
        (first / "math/src/math.krt").write_text("modified")
        self.compiler("pkg", "restore", project, "--registry", registry, "--locked")
        self.assertEqual(lock.read_bytes(), original_lock)
        second = cache / pointer.read_text()
        self.assertNotEqual(first, second)
        self.assertEqual((first / "math/src/math.krt").read_text(), "modified")
        source = project / "main.krt"
        source.write_text("using math;int32 main(){return PackageValue()-42;}")
        output = project / "package program.exe"
        self.compiler(source, "--linker", LINKER, "-o", output)
        self.command([WINE, output])

    def test_windows_compiler_self_bootstrap(self):
        source_root = os.environ.get("SELFHOST_WINDOWS_COMPILER_SOURCES")
        if not source_root:
            self.skipTest("set SELFHOST_WINDOWS_COMPILER_SOURCES to an immutable compiler source snapshot")
        source_root = Path(source_root).resolve()
        sources = sorted(path for path in source_root.rglob("*.krt") if path.name != "project.krt")
        self.assertTrue(sources)
        hashes = {str(path): hashlib.sha256(path.read_bytes()).hexdigest() for path in sources}
        (self.work / "bootstrap-inputs.json").write_text(json.dumps(hashes, indent=2))
        # The platform paths of a source differ by the Wine drive prefix.
        # Set the identity before generation so the entire artifacts can be compared.
        arguments = ["--source-prefix-map", source_root, "Kairote/SelfHost", *sources, "-O2", "-c"]
        obj = self.work / "Bootstrapped-Compiler.kro"
        self.compiler(*arguments, "-o", obj, timeout=900)
        output = self.work / "Bootstrapped-Compiler.exe"
        self.command([WINE, LINKER, obj, "--target", "pe", "-o", output], timeout=180)
        host, linker = os.environ.get("SELFHOST_COMPILER"), os.environ.get("ARKLINK")
        if host and linker:
            cross_obj = self.work / "Cross-Compiler.kro"
            cross_exe = self.work / "Cross-Compiler.exe"
            self.command([host, "--platform", "windows-x64", *arguments, "-o", cross_obj], timeout=900)
            self.command([linker, cross_obj, "--target", "pe", "-o", cross_exe], timeout=180)
            for native, cross in ((obj, cross_obj), (output, cross_exe)):
                self.assertEqual(hashlib.sha256(native.read_bytes()).hexdigest(),
                                 hashlib.sha256(cross.read_bytes()).hexdigest(), native.name)
        self.assertEqual(hashes, {str(path): hashlib.sha256(path.read_bytes()).hexdigest() for path in sources})
        result = self.command([WINE, output, "--version"])
        self.assertIn("SelfHost native", result.stdout)
        source = self.work / "bootstrapped-program.krt"
        source.write_text("struct Packet{public int64 value;public int32 data[3];}"
                          "int32 main(){Packet p;p.value=39;p.data[1]=3;return p.value+p.data[1]==42?0:1;}")
        program = self.work / "bootstrapped-program.exe"
        self.command([WINE, output, source, "--linker", LINKER, "-o", program])
        self.command([WINE, program])

    def test_runtime_registry_protocol_mismatch_is_rejected_without_replacing_output(self):
        version = 8 if os.environ.get("SELFHOST_RUNTIME8_COMPILER") else 5
        old = os.environ.get(f"SELFHOST_RUNTIME{version}_COMPILER")
        if not old:
            self.skipTest("set SELFHOST_RUNTIME8_COMPILER or SELFHOST_RUNTIME5_COMPILER for the older runtime")
        old = Path(old).resolve()
        (self.work / f"runtime{version}-tool.json").write_text(json.dumps(
            {"path": str(old), "sha256": hashlib.sha256(old.read_bytes()).hexdigest()}, indent=2))
        provider = self.work / f"Provider{version}.krt"
        provider.write_text("public int32 OldValue(){byte[] b=new byte[3];b[0]=42;int32 n=b[0];delete b;return n;}")
        old_object = provider.with_suffix(".kro")
        self.command([old, provider, "--platform", "windows-x64", "-O2", "-c", "-o", old_object])
        self.assertIn(f"_KRT_MANAGED{version}_FN_".encode(), old_object.read_bytes())
        consumer = self.work / "Consumer9.krt"
        consumer.write_text("int32 main(){byte[] b=new byte[3];b[0]=42;int32 n=b[0];delete b;return n-42;}")
        new_object = consumer.with_suffix(".kro")
        self.compiler(consumer, "-O2", "-c", "-o", new_object)
        self.assertIn(b"_KRT_MANAGED9_FN_", new_object.read_bytes())
        for index, objects in enumerate(((old_object, new_object), (new_object, old_object))):
            output = self.work / f"preserved-{index}.exe"
            previous = b"previous executable"
            output.write_bytes(previous)
            result = self.command([WINE, LINKER, *objects, "--target", "pe", "-o", output], ok=False)
            self.assertIn("E_RUNTIME_ABI", result.stdout + result.stderr)
            self.assertEqual(output.read_bytes(), previous)
        output = self.work / "preserved.kro"
        output.write_bytes(b"previous object")
        result = self.compiler(consumer, old_object, "-O2", "-c", "-o", output, ok=False)
        self.assertIn("E_RUNTIME_ABI", result.stdout + result.stderr)
        self.assertEqual(output.read_bytes(), b"previous object")
        program = self.work / "Runtime9.exe"
        self.command([WINE, LINKER, new_object, "--target", "pe", "-o", program])
        self.command([WINE, program])
