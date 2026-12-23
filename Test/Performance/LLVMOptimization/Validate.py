"""Validate both native optimization levels; optionally use a sanitizer build."""
import argparse
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]


def write_report(source, destination, label, level, compiler, sanitized, study=HERE.name):
    header = [
        f"# SyntaxAudit 验证报告 — {study} {label}O{level}",
        "",
        f"- 研究: {study}",
        f"- 配置: {label} O{level}",
        f"- 优化级别: -O{level}",
        f"- Sanitizer: {'是' if sanitized else '否'}",
        f"- 生成时间 (UTC): {datetime.now(timezone.utc).isoformat()}",
        f"- 编译器: {compiler}",
        f"- 编译器 SHA-256: {hashlib.sha256(compiler.read_bytes()).hexdigest()}",
        "",
    ]
    destination.write_text("\n".join(header) + "\n" + source.read_text())


def run_logged(command, cwd, environment, log_path, timeout=300):
    with log_path.open("w") as log:
        try:
            result = subprocess.run(command, cwd=cwd, env=environment, stdout=log,
                                    stderr=subprocess.STDOUT, timeout=timeout)
            return result.returncode, None
        except subprocess.TimeoutExpired:
            log.write(f"\nTIMEOUT after {timeout}s\n")
            return None, f"timeout after {timeout}s"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", type=Path, default=ROOT/"Re.KrtC/build/KrtC")
    parser.add_argument("--sanitized", action="store_true")
    parser.add_argument("--output-dir", type=Path, default=HERE/"Validation")
    args = parser.parse_args()
    compiler = args.compiler.resolve()
    label = "Sanitizer" if args.sanitized else "Native"
    output = args.output_dir.resolve()
    output.mkdir(parents=True, exist_ok=True)
    environment = dict(os.environ, KRTC=str(compiler))
    if args.sanitized:
        environment.update(ASAN_OPTIONS="detect_leaks=0:halt_on_error=1", UBSAN_OPTIONS="halt_on_error=1")
    results = []
    for level in (2, 3):
        for suite, name in (("Pointers", "Pointers"), ("IntegerWidths", "Integers"),
                            ("Performance", "Performance"), ("SyntaxAudit", "Language")):
            stem = f"{label}O{level}{name}"
            command = [sys.executable, str(ROOT/"Test/Pointers/RunTests.py"),
                       "--suite", str(ROOT/"Test"/suite), f"--compiler-flag=-O{level}",
                       "--output", str(output/(stem+".json"))]
            returncode, failure = run_logged(command, ROOT, environment, output/(stem+".log"))
            row = {"name": stem, "command": command, "returncode": returncode}
            if failure:
                row["failure"] = failure
            results.append(row)
            print(stem, "PASS" if returncode == 0 else "FAIL", flush=True)
        # This older shell suite expects one compiler executable, so give it a
        # temporary wrapper while retaining the actual compiler hash below.
        with tempfile.TemporaryDirectory(prefix="kairote-syntax-level-") as directory:
            isolated = Path(directory)
            syntax = isolated/"Test/SyntaxAudit"
            syntax.mkdir(parents=True)
            shutil.copytree(ROOT/"Test/SyntaxAudit/cases", syntax/"cases",
                            ignore=shutil.ignore_patterns("*.kro", "*.o"))
            shutil.copy2(ROOT/"Test/SyntaxAudit/run.sh", syntax/"run.sh")
            shutil.copytree(ROOT/"libs", isolated/"libs",
                            ignore=shutil.ignore_patterns("*.kro", "*.o"))
            wrapper = isolated/"KrtC"
            wrapper.write_text(f'#!/bin/sh\nexec {shlex.quote(str(compiler))} -O{level} "$@"\n')
            wrapper.chmod(0o755)
            stem = f"{label}O{level}Syntax"
            command = ["bash", str(syntax/"run.sh")]
            returncode, failure = run_logged(command, ROOT, dict(environment, KRTC=str(wrapper)),
                                             output/(stem+".log"))
            row = {"name": stem, "command": command, "returncode": returncode}
            report_path = syntax/"RESULTS.md"
            if returncode == 0 and report_path.is_file():
                write_report(report_path, output/(stem+".md"), label, level, compiler, args.sanitized)
            else:
                row["failure"] = failure or ("missing RESULTS.md" if returncode == 0 else "run.sh failed")
            results.append(row)
            print(stem, "PASS" if returncode == 0 else "FAIL", flush=True)
    report = {"date_utc": datetime.now(timezone.utc).isoformat(), "compiler": str(compiler),
              "compiler_sha256": hashlib.sha256(compiler.read_bytes()).hexdigest(),
              "sanitized": args.sanitized, "leak_sanitizer": False, "results": results,
              "passed": all(row["returncode"] == 0 for row in results)}
    (output/(label+".json")).write_text(json.dumps(report, indent=2)+"\n")
    raise SystemExit(not report["passed"])


if __name__ == "__main__":
    main()
