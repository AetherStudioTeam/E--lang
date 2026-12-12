"""Keep the readable runtime sources and the compiler's embedded strings in sync."""

import argparse
import json
from pathlib import Path
import re
import sys


RUNTIME = Path(__file__).resolve().parent
PLATFORM = RUNTIME.parent / "Compiler" / "Platform"

# Each file contains one or two runtime fragments in target selection order.
# The C seed includes HostLinux directly, without the namespace reset used
# when the native compiler appends the same text to a user's compilation.
SOURCES = {
    "ForeignSource": [("ForeignProgram", "\n")],
    "HostMiniOSSource": [("HostMiniOS", "")],
    "ManagedSource": [("ManagedProgram", "\n")],
    "ManagedGcSource": [("ManagedGcProgram", "\n")],
    "ManagedGcWindowsSource": [("ManagedGcWindowsProgram", "\n"), ("ManagedGcPortable", "\n")],
    "PlatformMiniOSSource": [("PlatformMiniOS", "")],
    "PlatformServices": [("../Bootstrap/HostLinux", "\nnamespace;\n"), ("HostWindows", "\n")],
    "PlatformSource": [("PlatformWindows", "\n"), ("PlatformLinux", "\nnamespace;\n")],
}
LITERAL = re.compile(r'(?<=return )"(?:\\.|[^"\\\n])*"')


def render(path, parts):
    original = path.read_text(encoding="utf-8")
    literals = list(LITERAL.finditer(original))
    if len(parts) != len(literals):
        raise ValueError(f"{path} has {len(literals)} embedded strings, expected {len(parts)}")
    result = []
    start = 0
    for match, (name, prefix) in zip(literals, parts):
        source = (RUNTIME / f"{name}.krt.inc").read_text(encoding="utf-8")
        result.append(original[start:match.start()])
        result.append(json.dumps(prefix + source, ensure_ascii=False))
        start = match.end()
    result.append(original[start:])
    return original, "".join(result)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--write", action="store_true", help="regenerate changed compiler files")
    args = parser.parse_args()
    stale = []
    for module, parts in SOURCES.items():
        path = PLATFORM / f"{module}.krt"
        actual, expected = render(path, parts)
        if actual != expected:
            stale.append((path, expected))
    for path, expected in stale:
        if args.write:
            path.write_text(expected, encoding="utf-8")
        print(path)
    if stale and not args.write:
        print("Regenerate with python3 SelfHost/Runtime/Embed.py --write", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
