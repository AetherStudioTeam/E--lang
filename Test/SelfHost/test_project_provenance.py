"""Worker interfaces can grow or shrink without changing owned source maps."""
import json
from Test.SelfHost.test_native_optimizer import NativeCompilerFixture, COMPILER, LINKER


class ProjectProvenanceTests(NativeCompilerFixture):
    def project(self, name, sources, level):
        folder = self.work / name
        folder.mkdir()
        for filename, contents in sources.items():
            (folder / filename).write_text(contents)
            (folder / (filename + ".initial")).write_text(contents)
        config = folder / "project.json"
        config.write_text(json.dumps({"name": name, "type": "console", "sources": list(sources),
                                      "optimization": level, "output": str(folder / "program")}))
        return folder, config

    def build_and_execute(self, folder, config, level):
        self.command("build", config, "--jobs", "2", f"-O{level}")
        result = self.run_process([str(folder / "program")], cwd=folder, env=self.env,
                                  metadata={"target": "native", "optimization": level, "jobs": 2},
                                  capture_output=True, timeout=15)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_empty_public_class_constructor_projection_can_exceed_owned_source_length(self):
        for level in (0, 2):
            with self.subTest(optimization=level):
                folder, config = self.project(f"empty-{level}", {
                    "Empty.krt": "public class Empty{}",
                    "Main.krt": "int32 main(){Empty value=new Empty();return value!=null?0:1;}",
                }, level)
                self.build_and_execute(folder, config, level)

    def test_empty_generic_class_constructor_and_factory_survive_worker_projection(self):
        for level in (0, 2):
            with self.subTest(optimization=level):
                folder, config = self.project(f"generic-{level}", {
                    "Empty.krt": "public class Empty<T>{}",
                    "Factory.krt": "Empty<T> Make<T>(){return new Empty<T>();}",
                    "Main.krt": "int32 main(){Empty<int32> value=Make<int32>();return value!=null?0:1;}",
                }, level)
                self.build_and_execute(folder, config, level)

    def test_owned_worker_diagnostic_uses_original_body_position(self):
        folder, config = self.project("diagnostic", {
            "Main.krt": "int32 main(){\n    int32 original=17;\n    int32 result=original+25;\n    return result==42?0:1;\n}\n",
        }, 2)
        self.build_and_execute(folder, config, 2)
        context = folder / "obj/Main.kro"
        self.assertTrue(context.is_file())
        source = folder / "Main.krt"
        lines = ["int32 main(){", "    // 原始函数体仍用于诊断", "    int32 original=17;",
                 "    int32 result=original+25;", "    return result + missing_name;", "}"]
        source.write_text("\n".join(lines) + "\n", encoding="utf-8")
        output = folder / "invalid.kro"
        result = self.run_process([str(COMPILER), "--linker", str(LINKER), "--compile-worker", "-c",
                                   "--project-context", str(context), "--project-authority", str(config),
                                   str(source), "-O2", "-o", str(output)],
                                  cwd=folder, env=self.env, capture_output=True, text=True, timeout=60)
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse(output.exists())
        column = lines[4].index("missing_name") + 1
        self.assertIn(f"{source}:5:{column}:", result.stdout + result.stderr)
