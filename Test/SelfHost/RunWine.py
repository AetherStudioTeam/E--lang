"""Run the Windows execution tests on a disposable X display and Wine prefix."""
import argparse
import os
from pathlib import Path
import shutil
import signal
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[2]
SUITES = ("Test.SelfHost.test_windows_native", "Test.SelfHost.test_native_common",
          "Test.SelfHost.test_windows_host")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--work", type=Path, default=ROOT / "build" / "wine",
                        help="temporary C: drive and build directory")
    parser.add_argument("--timeout", type=int, default=3600,
                        help="seconds before the test process group is terminated")
    parser.add_argument("tests", nargs="*", help="optional fully qualified unittest names")
    args = parser.parse_args()
    env = os.environ.copy()
    for key in ("DISPLAY", "WAYLAND_DISPLAY", "XAUTHORITY", "DBUS_SESSION_BUS_ADDRESS",
                "WINEPREFIX", "WINEARCH", "WINESERVER", "WINELOADER"):
        env.pop(key, None)
    for name in ("xvfb-run", "xauth", "wineserver", "timeout"):
        if not shutil.which(name):
            parser.error(f"missing {name}")
    wine = shutil.which(env.get("SELFHOST_WINE", "wine"))
    if not wine:
        parser.error("install wine or set SELFHOST_WINE")
    for key in ("SELFHOST_WINDOWS_LINKER", "SELFHOST_WINDOWS_COMPILER", "SELFHOST_COMPILER",
                "SELFHOST_WINDOWS_COMPILER_SOURCES",
                "ARKLINK", "SELFHOST_RUNTIME5_COMPILER", "SELFHOST_RUNTIME8_COMPILER",
                "SELFHOST_TEST_ARTIFACT_DIR"):
        if env.get(key):
            env[key] = str(Path(env[key]).resolve())
    env.setdefault("SELFHOST_WINDOWS_COMPILER_SOURCES", str(ROOT / "SelfHost"))
    env["SELFHOST_WINE"] = os.path.abspath(wine)
    env["KAIROTE_ROOT"] = str(ROOT)
    work = args.work.resolve()
    work.mkdir(exist_ok=True, parents=True)
    # Wine requires a prefix owned by the current Unix user. A project on an
    # NTFS volume can hold the large files but cannot guarantee Unix ownership.
    with tempfile.TemporaryDirectory(dir=work) as data, \
            tempfile.TemporaryDirectory(prefix="krt-wine-", dir="/tmp") as private:
        drive = Path(data) / "drive_c"
        drive.mkdir()
        prefix = Path(private) / "prefix"
        prefix.mkdir(mode=0o700)
        (prefix / "drive_c").symlink_to(drive, target_is_directory=True)
        authority = Path(private) / "Xauthority"
        authority.touch(mode=0o600)
        env.update(HOME=data, TMPDIR=data, TMP=data, TEMP=data, XDG_RUNTIME_DIR=private,
                   XDG_CACHE_HOME=data, XDG_CONFIG_HOME=data, XDG_DATA_HOME=data,
                   WINEPREFIX=str(prefix), WINEDEBUG="-all,err+seh", LIBGL_ALWAYS_SOFTWARE="1",
                   WINEDLLOVERRIDES="winemenubuilder.exe,winedbg.exe,mscoree,mshtml=")
        # Start the server before Wine starts one implicitly. Starting a
        # second server can return 1 even if the existing server is healthy.
        # Stop clients while their X server is still available.
        start = """
            trap 'wineserver -k || true; timeout 30s wineserver -w || true' EXIT
            wineserver -p120 </dev/null
            timeout 120s "$SELFHOST_WINE" cmd.exe /c echo "Wine ready" </dev/null
            "$@"
        """
        command = ["xvfb-run", "-a", "-f", str(authority),
                   "-s", "-screen 0 1024x768x24 -nolisten tcp",
                   "bash", "-eu", "-c", start, "wine-tests",
                   sys.executable, "-m", "unittest", "-v", *(args.tests or SUITES)]
        try:
            process = subprocess.Popen(command, cwd=ROOT, env=env, start_new_session=True)
            try:
                return process.wait(timeout=args.timeout)
            except subprocess.TimeoutExpired:
                print(f"wine tests timed out after {args.timeout}s", file=sys.stderr)
                try:
                    os.killpg(process.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
                process.wait()
                return 124
        finally:
            # This freshly created prefix never belongs to an interactive session.
            for cleanup in (["wineserver", "-k"], ["wineserver", "-w"]):
                try:
                    subprocess.run(cleanup, env=env, timeout=30, check=False)
                except subprocess.TimeoutExpired:
                    pass


if __name__ == "__main__":
    sys.exit(main())
