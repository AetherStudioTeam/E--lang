# MiniOS native x86-64 target

Use `--platform minios-x64` to cross-compile from Linux. The build host still supplies file and
process services. A compiler running inside MiniOS defaults to the MiniOS target and searches
for `/bin/ArkLink`, falling back to `/bin/arklink`. The guest driver also accepts `--linker`.

MiniOS ELF startup receives the command block and environment in registers. The runtime
captures them before module initialization. Three entry signatures are available.

- `int32 main()` ignores both parameters.
- `int32 main(int32 argc, string* argv)` receives a count and a null-terminated vector.
  Packed ARG1 input retains empty tokens, spaces and UTF-8. The runtime tokenizes legacy
  command lines on a private copy.
- `int32 main(int64 arguments, int64 environment)` is specific to MiniOS. Both signed
  64-bit values refer to the original blocks. Linux and Windows reject this signature.

The compiler launches programs through `SPAWN_ARGS` (76) with up to 512 arguments and
65536 bytes of string data. Lowercase `syscall()` takes MiniOS numbers directly. The
backend emits `int 0x80` with argument four in RCX, including calls to EXIT (0), MMAP (49)
and MUNMAP (50). `__krt_target_minios()` is a compile-time boolean.

`System.Sys.Syscall` translates supported Linux service numbers and mapping flags.
Unsupported extensions return ENOSYS. MiniOS rejects anonymous shared mappings with EINVAL.
Both stack and SSA emitters allocate through the platform mapping services.

## Reproducible isolated build

Run the commands from the repository root in Bash. Point `MINIOS` at the MiniOS source
checkout. The host build, source snapshot, SDK, temporary files and QEMU images all live
under a fresh directory in `build/`. Only the guest uses `/home/krt` in RAM. The
`--guest-source-root` option makes the cross-compiler embed that identity with
`--source-prefix-map`. Pass it to the guest test too. The test compares the original
output bytes including source metadata.

```bash
mkdir -p build
V=$(mktemp -d "$PWD/build/minios-XXXXXX")
export V MINIOS="${MINIOS:-$HOME/minios-m}"
export SNAP="$V/snapshot" TMPDIR="$V/tmp" XDG_CACHE_HOME="$V/cache"
mkdir -p "$SNAP/SelfHost" "$TMPDIR" "$XDG_CACHE_HOME"
cp -R SelfHost/{Compiler,Bootstrap,Runtime,Main.krt} "$SNAP/SelfHost/"
cmake -S . -B "$V/host-build" -DCMAKE_BUILD_TYPE=Release
cmake --build "$V/host-build" --target KrtC ArkLink -j2
export KAIROTE_ROOT="$PWD" KRTC="$V/host-build/Re.KrtC/KrtC"
export SELFHOST_COMPILER="$V/target/host-native" ARKLINK="$V/host-build/ArkLink/ArkLink"
python3 Test/SelfHost/build_minios_target.py \
  --seed "$KRTC" --linker "$ARKLINK" --source-root "$SNAP" \
  --guest-source-root /home/krt --work "$V/target"
MINIOS_SDK_BUILD="$V/sdk" bash ArkLink/build_minios.sh "$V/guest/ArkLink"
make -C "$MINIOS" -j2 BUILD="$V/kernel" CXX='g++ -DMINIOS_KHEAP_MIB=128' "$V/kernel/minios.elf"
python3 -m unittest -v Test.SelfHost.test_minios_target Test.SelfHost.test_minios_stage0
```

The builder records tool hashes, source hashes and exact commands. Only the C seed takes
the concatenated input. Each native compiler consumes the original individual modules.
Run all three guest checks in new work directories. The commands below use software
emulation. Hosts with KVM can use `--accel kvm` instead.

```bash
COMMON=(--kernel "$V/kernel/minios.elf" --mkinitrd "$MINIOS/tools/mkinitrd.py"
  --arklink "$V/guest/ArkLink" --minios "$MINIOS" --sdk-build "$V/sdk"
  --memory 4G --accel tcg --timeout 1800)
python3 Test/SelfHost/run_minios_acceptance.py "${COMMON[@]}" --mode smoke \
  --krtc "$V/target/krtc" --work "$V/smoke"
python3 Test/SelfHost/run_minios_acceptance.py "${COMMON[@]}" --mode bootstrap \
  --krtc "$V/target/krtc" --source-root "$SNAP" --guest-source-root /home/krt \
  --stage2-kro "$V/target/minios.kro" --work "$V/bootstrap"
"$SELFHOST_COMPILER" --platform minios-x64 --linker "$ARKLINK" -I libs \
  Test/SelfHost/minios/runtime.krt -o "$V/runtime"
python3 Test/SelfHost/run_minios_acceptance.py "${COMMON[@]}" --mode runtime \
  --krtc "$V/runtime" --work "$V/runtime-test"
```

Each QEMU run uses serial output with no attached disks or network. Each `result.json`
records the input hashes, QEMU debug-exit result and required serial markers.

- Smoke tests cover the guest compiler, explicit and default linking, file I/O,
  both entry conventions, 512 arguments and rejection of invalid source.
- Bootstrap requires identical KRO and ELF bytes for stages 2, 3 and 4.
  All three compilers must emit identical nonempty diagnostics on unknown names,
  type mismatches and syntax errors.
- Runtime tests verify string formatting, fork/exec arguments, fixed mappings and
  visibility of shared file mappings across fork.

Guest RAMFS contents disappear on shutdown. Paths have at most eight components of
31 bytes each, with no whitespace. These limits do not apply to the host build directory
when a short guest source root is used. RAMFS lacks chmod and readlink.

## Historical controls at 81447f6

The following baseline predates the removal of the VM and the current native test suite.
See the [native compiler guide](NativeCompiler.md) for current verification commands.

### C Stage0 standard-library control

An additional probe runs the 59 standard-library tests directly through C
Stage0, rather than through the native compiler they normally validate. It has
48 failing optimization subcases. An isolated, completely unmodified 81447f6
source/compiler/library control produces the same failed test IDs and assertion
results (temporary directory names aside). These are retained as failures, not
skipped, and are not a claim that the C standard library is fully supported.
The native compiler's standard-library suite passes. The directly relevant C
Stage0 class-reference, target-query, pointer rejection and scalar-width probes
are separate executable tests. Keep the C control logs when assessing release
readiness; a zero-new-regression comparison is not a zero-failure certificate.

### Host VM lifecycle baseline comparison

The final host suite ran 463 test methods, with two failing VM subcases of the
same 25,000-iteration generator lifecycle test (O0/O2): DONE was not received
within the unchanged 120-second deadline. Native subcases passed their memory
bounds. Serial, isolated reruns reproduced exactly the same two failures.

An 81447f6 source control reproduced the same failed subcases and assertion
results under the same deadline. The entirely untouched baseline compiler
cannot build natively because ParserCommit references three nonexistent lexer
cache fields. The buildable control removes only that single stale parser line
(the same prerequisite fix in this port); every VM runtime source file and the
lifecycle test itself remain byte-identical to 81447f6. This distinction matters:
it is not a claim that an entirely untouched full baseline compiler built.

These are baseline-equivalent failures, not a green 463-test certificate or a
claim that the slow lifecycle case was fixed. No runtime deadline, iteration
count, memory bound, or behavior assertion was relaxed. Other exercised gates
include the passing 59-method native standard library, 32 directly related C
Stage0 regressions, real guest compilation/IO/argv/VM services, and raw stage2/3/4
KRO+ELF equality with nine repeated error diagnostics. Windows execution remains
outside this validation coverage.
