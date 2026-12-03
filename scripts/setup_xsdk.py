#!/usr/bin/env python3
"""Fetch and build xsdk for the Xbox 360 build: pinned, inside the project.

  python3 scripts/setup_xsdk.py [--toolchain DIR] [--no-toolchain] [--jobs N]

xsdk (github.com/xenosworks/xsdk, MIT) is cloned at the commit pinned below
into extern/xsdk/, which is git-ignored, and built there: libxsdk.a, the SDK a
title links, and build/host/libxsc.so, xost's shader compiler for the PC.

Its cross toolchain (GCC 15, binutils and newlib for powerpc-xsdk-elf) is
xsdk's own tools/toolchain/build.sh, run once into --toolchain (default
$XSDK_TOOLCHAIN, else ~/xsdk-gcc, where xsdk's CMake toolchain file looks).
It downloads GNU's sources and takes about an hour on four cores; once the
compiler is there it is not built again. --no-toolchain only checks for it.

Linux only (Debian or Ubuntu, or WSL): what the toolchain needs is in
platform/xbox360/README.md, "You need". Shaders also need glslang on PATH
(Debian/Ubuntu: glslang-tools).
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import setup  # noqa: E402  (setup.fetch: the pinned clone every dependency uses)

# THIRD_PARTY.md, "xsdk".
XSDK = ("https://github.com/xenosworks/xsdk.git", "9e6de98f6b5d737bce0fecd2864edae94bdd2637")
TARGET = "powerpc-xsdk-elf"


def default_toolchain():
    return Path(os.environ.get("XSDK_TOOLCHAIN") or Path.home() / "xsdk-gcc")


def compiler(prefix):
    return Path(prefix) / "bin" / f"{TARGET}-gcc"


def run(command, **kwargs):
    print("+ " + " ".join(map(str, command)), flush=True)
    subprocess.run(list(map(str, command)), check=True, **kwargs)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--toolchain", type=Path, default=default_toolchain(),
                    help="where the powerpc-xsdk-elf toolchain is, or goes (default $XSDK_TOOLCHAIN or ~/xsdk-gcc)")
    ap.add_argument("--no-toolchain", action="store_true", help="never build the toolchain; fail if it is missing")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 2)
    args = ap.parse_args(argv)
    if os.name == "nt":
        sys.exit("setup_xsdk: xsdk builds on Linux (or WSL): run this there")
    prefix = args.toolchain.expanduser().resolve()

    os.makedirs(setup.EXTERN, exist_ok=True)
    setup.say(f"Fetching xsdk {XSDK[1][:10]} (the Xbox 360 SDK)")
    setup.fetch(*XSDK, "xsdk")
    xsdk = Path(setup.EXTERN) / "xsdk"

    if not compiler(prefix).is_file():
        if args.no_toolchain:
            sys.exit(f"setup_xsdk: no {compiler(prefix)}; run without --no-toolchain to build it")
        setup.say(f"Building the {TARGET} toolchain into {prefix} (once; about an hour)")
        env = dict(os.environ, PREFIX=str(prefix), JOBS=str(args.jobs))
        run(["bash", xsdk / "tools/toolchain/build.sh"], env=env)
    if not compiler(prefix).is_file():
        sys.exit(f"setup_xsdk: the toolchain build left no {compiler(prefix)}")

    setup.say("Building libxsdk.a and xost's shader compiler for the PC")
    run(["make", "-C", xsdk, f"-j{args.jobs}", f"TOOLCHAIN={prefix}/bin/{TARGET}-",
         "build/libxsdk.a", "build/host/libxsc.so"])

    if not shutil.which("glslang"):
        print("setup_xsdk: warning: no glslang on PATH; the shaders need it (Debian/Ubuntu: apt install glslang-tools)")
    print(f"\nxsdk is ready: {xsdk}\ntoolchain: {prefix}\nNext: python3 scripts/build_xbox360.py")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, subprocess.CalledProcessError) as error:
        print(f"setup_xsdk: {error}", file=sys.stderr)
        sys.exit(1)
