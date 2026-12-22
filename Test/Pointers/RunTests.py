"""Run native compiler regressions and retain compilation/execution counts and test results."""
import argparse
from collections import Counter
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import time
import unittest

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--suite', type=Path, default=HERE)
    parser.add_argument('--output', type=Path, default=HERE / 'Results.json')
    parser.add_argument('--compiler-flag', action='append', default=[])
    args = parser.parse_args()
    compiler = Path(os.environ.get('KRTC', ROOT / 'Re.KrtC/build/KrtC')).resolve()
    arm64_runner = os.environ.get('KRT_ARM64_RUNNER')
    if arm64_runner and os.path.dirname(arm64_runner):
        arm64_runner = str(Path(arm64_runner).resolve())
    arm64_programs = set()
    suite = unittest.defaultTestLoader.discover(str(args.suite.resolve()), pattern='test_*.py')
    counts = {'compiler_exits': Counter(), 'program_exits': Counter()}
    original_run = subprocess.run

    def recorded_run(command, *positional, **kwargs):
        cwd = Path(kwargs.get('cwd') or '.')
        executable = (cwd / command[0]).resolve()
        if executable == compiler:
            command = [command[0], *args.compiler_flag, *command[1:]]
            # Project builds and explicit backend checks retain their own targets.
            index = next((i for i, flag in enumerate(command[:-1]) if flag in ('output', '-o', '--output')), None)
            if arm64_runner and index is not None and not {'target', '--target', 'build'}.intersection(command):
                binary = (cwd / command[index + 1]).resolve()
                arm64_programs.update((binary, Path(str(binary) + '.exe')))
                command[index:index] = ['target', 'arm64']
        elif executable in arm64_programs:
            command = [arm64_runner, *command]
        result = original_run(command, *positional, **kwargs)
        category = 'compiler_exits' if executable == compiler else 'program_exits'
        counts[category][str(result.returncode)] += 1
        return result

    subprocess.run = recorded_run
    started = time.monotonic()
    try:
        result = unittest.TextTestRunner(verbosity=1).run(suite)
    finally:
        subprocess.run = original_run
    report = {
        'suite_directory': str(args.suite.resolve()),
        'date_utc': datetime.now(timezone.utc).isoformat(),
        'compiler': str(compiler), 'compiler_sha256': hashlib.sha256(compiler.read_bytes()).hexdigest(),
        'compiler_flags': args.compiler_flag,
        'arm64_runner': arm64_runner,
        'asan_options': os.environ.get('ASAN_OPTIONS'), 'ubsan_options': os.environ.get('UBSAN_OPTIONS'),
        'test_methods': result.testsRun, 'passed': result.wasSuccessful(),
        'failures': [str(test) for test, _ in result.failures],
        'errors': [str(test) for test, _ in result.errors],
        'skipped': [str(test) for test, _ in result.skipped],
        'duration_seconds': time.monotonic() - started, **counts,
        'notes': 'Negative compiler exits are crashes; expected runtime -4/-11 cases run in isolated children with core dumps disabled.',
    }
    args.output.write_text(json.dumps(report, indent=2) + '\n')
    print(f'Saved {args.output}; {dict(counts)}', flush=True)
    return 0 if result.wasSuccessful() else 1


if __name__ == '__main__':
    sys.exit(main())
