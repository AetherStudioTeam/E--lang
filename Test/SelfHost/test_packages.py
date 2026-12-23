"""Exercise the native package manager and its restored compiler inputs."""
import hashlib
import functools
import http.server
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import ssl
import tempfile
import unittest
import threading
import time

ROOT = Path(__file__).resolve().parents[2]
COMPILER = Path(os.environ.get("SELFHOST_COMPILER", ROOT / "build/selfhost/stage2/program")).resolve()
LINKER = Path(os.environ.get("ARKLINK", ROOT / "build/ArkLink/ArkLink")).resolve()


@unittest.skipUnless(COMPILER.is_file() and LINKER.is_file(), "build the native compiler and ArkLink first")
class PackageTests(unittest.TestCase):
    def setUp(self):
        artifacts = os.environ.get("SELFHOST_TEST_ARTIFACT_DIR")
        self.directory = None
        if artifacts:
            folder = Path(artifacts).resolve() / self.id()
            folder.mkdir(parents=True, exist_ok=True)
            self.work = Path(tempfile.mkdtemp(prefix="run-", dir=folder))
            tools = {name: {"path": str(path.resolve()),
                            "sha256": hashlib.sha256(path.read_bytes()).hexdigest() if path.is_file() else None}
                     for name, path in (("compiler", COMPILER), ("linker", LINKER))}
            (self.work / "tools.json").write_text(json.dumps(tools, indent=2))
        else:
            self.directory = tempfile.TemporaryDirectory(prefix="kairote-packages-")
            self.work = Path(self.directory.name)
        self.registry = self.work / "registry"
        self.registry.mkdir()
        self.project = self.work / "project"
        self.project.mkdir()
        self.environment = dict(os.environ)

    def tearDown(self):
        if self.directory is not None:
            self.directory.cleanup()

    def run_native(self, *arguments, ok=True):
        invocation = [str(COMPILER), *map(str, arguments)]
        capture = self.directory is None
        record = {"argv": invocation, "cwd": str(ROOT)}
        if capture:
            inputs = {}
            previous = None
            # The subcommand "build" can also name the repository's entire
            # build tree. Only collect directory inputs from this test run.
            for word in invocation[1:]:
                path = Path(word)
                if not path.is_absolute():
                    path = ROOT / path
                if previous != "-o":
                    files = [path] if path.is_file() else []
                    if path.is_relative_to(self.work) and path.is_dir():
                        files = [item for item in path.rglob("*") if item.is_file() and
                                 (item.suffix in (".krt", ".krpkg", ".json") or item.name == "kairote.lock")]
                    for item in files:
                        inputs[str(item)] = hashlib.sha256(item.read_bytes()).hexdigest()
                previous = word
            record["input_sha256"] = inputs
            certificate = self.environment.get("KAIROTE_PACKAGE_CA_FILE")
            if certificate and Path(certificate).is_file():
                inputs[str(Path(certificate).resolve())] = hashlib.sha256(Path(certificate).read_bytes()).hexdigest()
        started = time.monotonic()
        result = subprocess.run([str(COMPILER), *map(str, arguments)], cwd=ROOT,
                                capture_output=True, text=True, timeout=45, env=self.environment)
        if capture:
            record.update(returncode=result.returncode, stdout=result.stdout, stderr=result.stderr,
                          seconds=time.monotonic() - started)
            with (self.work / "commands.jsonl").open("a") as trace:
                trace.write(json.dumps(record, ensure_ascii=False) + "\n")
        if ok:
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        else:
            self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        return result

    def package(self, name, version, dependencies=None, source="int32 PackageValue(){return 41;}"):
        source_dir = self.work / (name + "-" + version)
        source_dir.mkdir()
        (source_dir / "package.json").write_text(json.dumps({"name": name, "version": version,
                                                           "dependencies": dependencies or {}}))
        (source_dir / "src").mkdir()
        (source_dir / "src" / (name + ".krt")).write_text(source)
        output_dir = self.registry / name
        output_dir.mkdir(exist_ok=True)
        output = output_dir / (version + ".krpkg")
        self.run_native("pkg", "pack", source_dir, "-o", output)
        self.assertTrue(output.is_file())
        return source_dir, output

    def write_archive(self, output, name, version, dependencies=None, source="int32 PackageValue(){return 41;}"):
        files = {
            "package.json": json.dumps({"name": name, "version": version,
                                        "dependencies": dependencies or {}}).encode(),
            f"src/{name}.krt": source.encode(),
        }
        archive = bytearray(struct.pack("<QII", 0x31474B5054524B, 1, len(files)))
        for relative in sorted(files):
            data = files[relative]
            encoded = relative.encode()
            archive += struct.pack("<IQI", len(encoded), len(data), 420)
            archive += encoded + data
        output.parent.mkdir(parents=True, exist_ok=True)
        output.write_bytes(bytes(archive))
        return output

    def manifest(self, dependencies):
        (self.project / "package.json").write_text(json.dumps({"name": "application", "version": "1.0.0",
                                                              "dependencies": dependencies}))

    def restore(self, *flags, ok=True):
        return self.run_native("pkg", "restore", self.project, "--registry", self.registry, *flags, ok=ok)

    def test_pack_is_deterministic_and_sha256_matches(self):
        source, output = self.package("math", "1.2.3")
        again = self.work / "again.krpkg"
        result = self.run_native("pkg", "pack", source, "-o", again)
        self.assertEqual(output.read_bytes(), again.read_bytes())
        self.assertIn(hashlib.sha256(again.read_bytes()).hexdigest(), result.stdout)

    def test_cache_repair_keeps_private_type_and_binary_source_identity(self):
        self.package("math", "1.0.0", source='''private struct Secret{public int64 value;}
int32 PackageValue(){Secret value;value.value=42;object boxed=value;
Secret restored=(Secret)boxed;return (int32)restored.value;}
''')
        self.manifest({"math": "1.0.0"})
        self.restore()
        lock = json.loads((self.project / "kairote.lock").read_text())
        cache = self.project / ".krtpackages"
        pointer = cache / (".generation-" + lock["generation"])
        first = cache / pointer.read_text()
        source = self.project / "main.krt"
        source.write_text("using math;int32 main(){return PackageValue()-42;}")
        before = self.project / "before.kro"
        self.run_native(source, "-O2", "-c", "-o", before)
        self.assertIn(b"krtpkg://math/1.0.0/", before.read_bytes())
        self.assertNotIn(str(first).encode(), before.read_bytes())
        (first / "math/src/math.krt").write_text("corrupted")
        self.restore("--locked")
        second = cache / pointer.read_text()
        self.assertNotEqual(first, second)
        after = self.project / "after.kro"
        self.run_native(source, "-O2", "-c", "-o", after)
        self.assertEqual(before.read_bytes(), after.read_bytes())
        config = self.project / "project.krt"
        config.write_text('function Configure(Project p){p.Sources("main.krt");p.Output("bin/program");}')
        self.run_native("build", config, "--linker", LINKER, "-j", "2")
        result = subprocess.run([str(self.project / "bin/program")], capture_output=True, timeout=10)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_semver_transitive_restore_and_compile_using_package(self):
        self.package("math", "1.1.0")
        self.package("math", "1.9.0")
        self.package("math", "2.0.0")
        self.package("web", "1.0.0", {"math": "^1.0.0"}, "int32 WebValue(){return 1;}")
        self.manifest({"web": "1.0.0", "math": ">=1.2.0 <2.0.0"})
        self.restore()
        lock = json.loads((self.project / "kairote.lock").read_text())
        self.assertEqual({p["name"]: p["version"] for p in lock["packages"]}, {"math": "1.9.0", "web": "1.0.0"})
        main = self.project / "main.krt"
        main.write_text("using math; int32 main(){return PackageValue()-41;}")
        program = self.project / "program"
        self.run_native(main, "--linker", LINKER, "-o", program)
        result = subprocess.run([str(program)], capture_output=True, timeout=10)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_locked_rejects_changed_archive_and_preserves_lock(self):
        _, archive = self.package("math", "1.0.0")
        self.manifest({"math": "^1.0.0"})
        self.restore()
        lock = self.project / "kairote.lock"
        original = lock.read_bytes()
        archive.write_bytes(archive.read_bytes() + b"invalid")
        self.restore("--locked", ok=False)
        self.assertEqual(lock.read_bytes(), original)

    def test_restore_backtracks_when_latest_conflicts(self):
        self.package("math", "1.0.0")
        self.package("math", "2.0.0")
        self.package("web", "1.0.0", {"math": "1.0.0"})
        self.package("web", "1.1.0", {"math": "2.0.0"})
        self.manifest({"web": "^1.0.0", "math": "1.0.0"})
        self.restore()
        lock = json.loads((self.project / "kairote.lock").read_text())
        self.assertEqual({p["name"]: p["version"] for p in lock["packages"]}, {"math": "1.0.0", "web": "1.0.0"})

    def test_dependency_graph_exceeds_old_depth_limit_and_keeps_locked_identity(self):
        count = 1050
        generated = {}
        for index in range(count):
            dependencies = {f"node{index+1:04}": "1.0.0"} if index + 1 < count else {}
            output = self.write_archive(self.registry / f"node{index:04}" / "1.0.0.krpkg",
                                        f"node{index:04}", "1.0.0", dependencies, "")
            if index in (0, count - 1):
                generated[index] = output.read_bytes()
        for index in (0, count - 1):
            dependencies = {f"node{index+1:04}": "1.0.0"} if index + 1 < count else {}
            _, output = self.package(f"node{index:04}", "1.0.0", dependencies, "")
            self.assertEqual(output.read_bytes(), generated[index])
        self.manifest({"node0000": "1.0.0"})
        self.restore()
        lock = self.project / "kairote.lock"
        original = lock.read_bytes()
        packages = json.loads(original)["packages"]
        self.assertEqual(len(packages), count)
        self.assertEqual(packages[0]["name"], "node0000")
        self.assertEqual(packages[-1]["name"], "node1049")
        self.restore("--locked")
        self.assertEqual(lock.read_bytes(), original)

    def test_pack_rejects_symlinks(self):
        source, _ = self.package("math", "1.0.0")
        (source / "symlink").symlink_to(source / "package.json")
        result = self.run_native("pkg", "pack", source, "-o", self.work / "bad.krpkg", ok=False)
        self.assertIn("E_PACKAGE_PATH", result.stdout + result.stderr)

    def installed_program(self):
        self.package("math", "1.0.0")
        self.manifest({"math": "1.0.0"})
        self.restore()
        lock = json.loads((self.project / "kairote.lock").read_text())
        source = self.project / "main.krt"
        source.write_text("using math; int32 main(){return PackageValue()-41;}")
        cache = self.project / ".krtpackages"
        physical = (cache / (".generation-" + lock["generation"])).read_text()
        self.assertRegex(physical, "^" + lock["generation"] + r"(?:-[0-9]+-[0-9]+)?$")
        return source, cache / physical / "math"

    def test_compile_rejects_extra_restored_source(self):
        source, package = self.installed_program()
        (package / "src" / "injected.krt").write_text("int32 Surprise(){return 9;}")
        result = self.run_native(source, "--check", ok=False)
        self.assertIn("E_PACKAGE_HASH", result.stdout + result.stderr)

    def test_compile_rejects_modified_dependency_constraints(self):
        source, _ = self.installed_program()
        self.manifest({"math": "2.0.0"})
        result = self.run_native(source, "--check", ok=False)
        self.assertIn("E_PACKAGE_LOCK", result.stdout + result.stderr)

    def test_compile_rejects_lock_generation_change(self):
        source, _ = self.installed_program()
        path = self.project / "kairote.lock"
        lock = json.loads(path.read_text())
        lock["generation"] = "0" * 64
        path.write_text(json.dumps(lock))
        result = self.run_native(source, "--check", ok=False)
        self.assertIn("E_PACKAGE_LOCK", result.stdout + result.stderr)

    def test_restore_repairs_modified_generation_atomically(self):
        source, package = self.installed_program()
        (package / "src" / "math.krt").write_text("modified")
        self.restore("--locked")
        self.run_native(source, "--check")

    def test_repair_switches_an_immutable_generation_without_mutating_previous(self):
        source, package = self.installed_program()
        lock_path = self.project / "kairote.lock"
        original_lock = lock_path.read_bytes()
        generation = json.loads(original_lock)["generation"]
        previous_source = package / "src" / "math.krt"
        previous_source.write_text("modified")
        self.restore("--locked")
        self.assertEqual(previous_source.read_text(), "modified")
        self.assertEqual(lock_path.read_bytes(), original_lock)
        parent = self.project / ".krtpackages"
        pointer = parent / (".generation-" + generation)
        physical = pointer.read_text()
        self.assertTrue(physical.startswith(generation + "-"))
        self.assertEqual((parent / physical / "math/src/math.krt").read_text(),
                         "int32 PackageValue(){return 41;}")
        self.run_native(source, "--check")
        pointer.write_text("../outside-cache")
        rejected = self.restore("--locked", ok=False)
        self.assertIn("E_PACKAGE_CACHE", rejected.stdout + rejected.stderr)
        self.assertEqual(lock_path.read_bytes(), original_lock)

    def test_https_registry_validates_artifacts_and_locked_cache_works_offline(self):
        openssl = shutil.which("openssl")
        if openssl is None:
            self.skipTest("openssl is required to generate the test certificate")
        _, accepted = self.package("math", "1.0.0")
        _, newer = self.package("math", "2.0.0")
        versions = [{"version": "1.0.0", "sha256": hashlib.sha256(accepted.read_bytes()).hexdigest()},
                    {"version": "2.0.0", "sha256": hashlib.sha256(newer.read_bytes()).hexdigest()}]
        (self.registry / "math" / "index.json").write_text(json.dumps({"versions": versions}))
        certificate, key = self.work / "certificate.pem", self.work / "key.pem"
        generated = subprocess.run([openssl, "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
                                    "-subj", "/CN=localhost", "-addext", "subjectAltName=DNS:localhost,IP:127.0.0.1",
                                    "-keyout", str(key), "-out", str(certificate)], capture_output=True, timeout=30)
        if generated.returncode != 0 and b"addext" in generated.stderr:
            self.skipTest(f"openssl does not support -addext: {generated.stderr.decode(errors='replace').strip()}")
        self.assertEqual(generated.returncode, 0, generated.stderr)
        requests = []

        class Handler(http.server.SimpleHTTPRequestHandler):
            def do_GET(self):
                requests.append(self.path)
                super().do_GET()

            def log_message(self, *args):
                pass

        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), functools.partial(Handler, directory=str(self.registry)))
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(certificate, key)
        server.socket = context.wrap_socket(server.socket, server_side=True)
        worker = threading.Thread(target=server.serve_forever, daemon=True)
        worker.start()
        self.environment["KAIROTE_PACKAGE_CA_FILE"] = str(certificate)
        uri = f"https://localhost:{server.server_port}"
        try:
            self.manifest({"math": "1.0.0"})
            self.run_native("pkg", "restore", self.project, "--registry", uri)
            self.assertIn("/math/index.json", requests)
            self.assertIn("/math/1.0.0.krpkg", requests)
            self.assertNotIn("/math/2.0.0.krpkg", requests)
        finally:
            server.shutdown()
            server.server_close()
            worker.join(timeout=5)
        self.run_native("pkg", "restore", self.project, "--registry", uri, "--locked")


if __name__ == "__main__":
    unittest.main()
