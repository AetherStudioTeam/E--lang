"""Run the real link-name helper as a fresh process with both compiler generations."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[3]
SOURCE = ROOT / 'SelfHost/Compiler/Frontend/Semantic/SemanticRuntime.krt'
BODY = """
int32 main() {
    KrtLinkName name = KrtLinkNameNew();
    int32 index = 0;
    while (index < 8191) {
        KrtLinkByte(name, (index * 13 + 7) % 256);
        if (!name.valid || name.length != index + 1) { return 1; }
        index = index + 1;
    }
    index = 0;
    while (index < 8191) {
        if (name.bytes[index] != (byte)((index * 13 + 7) % 256)) { return 2; }
        index = index + 1;
    }
    KrtLinkByte(name, 66);
    if (name.valid || name.length != 8191) { return 3; }
    KrtLinkName low = KrtLinkNameNew();
    KrtLinkByte(low, -1);
    if (low.valid || low.length != 0) { return 4; }
    KrtLinkName high = KrtLinkNameNew();
    KrtLinkByte(high, 256);
    if (high.valid || high.length != 0) { return 5; }
    return 0;
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--seed', type=Path, default=ROOT / 'build/bin/KrtC')
    parser.add_argument('--native', type=Path, default=ROOT / 'build/selfhost/stage2/program')
    parser.add_argument('--linker', type=Path, default=ROOT / 'build/bin/ArkLink')
    parser.add_argument('--rounds', type=int, default=32)
    args = parser.parse_args()
    if args.rounds < 1:
        parser.error('rounds must be positive')
    text = SOURCE.read_text()
    begin = text.index('class KrtLinkName {')
    end = text.index('void KrtLinkText(', begin)
    with tempfile.TemporaryDirectory(prefix='kairote-link-name-') as tmp:
        work = Path(tmp)
        source = work / 'linkname.krt'
        source.write_text(text[begin:end] + BODY)
        env = dict(os.environ, KAIROTE_ROOT=str(ROOT), ARKLINK=str(args.linker.resolve()))
        for label, compiler in [('C seed', args.seed.resolve()), ('native', args.native.resolve())]:
            binary = work / ('seed' if label == 'C seed' else 'native')
            cmd = ([compiler, '-O2', source, 'output', binary] if label == 'C seed'
                   else [compiler, '-O2', '--linker', args.linker.resolve(), source, '-o', binary])
            subprocess.run(cmd, cwd=work, env=env, check=True, timeout=60)
            for _ in range(args.rounds):
                subprocess.run([binary], cwd=work, env=env, check=True, timeout=5)
            print(f'{label}: {args.rounds}/{args.rounds} runs passed')


if __name__ == '__main__':
    main()
