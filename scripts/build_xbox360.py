#!/usr/bin/env python3
"""Cross-compile the Xbox 360 build (.xex) from already generated host game code.

  python3 scripts/build_xbox360.py [--set auto|daytona93|daytona] [--fast-inaccuracy | --fast-gen]
                                   [--compile-check] [--package] [--version 1.2.3.4]

Like scripts/build_vita.py, whose game-code step it uses: first run setup
(or scripts/recompile.py) on the PC with your own ROM set, and
scripts/setup_xsdk.py once for xsdk and its toolchain. By default every set
found in roms/ is built, each into its own folder with its own default.xex:

  build/xbox360/daytona93/default.xex   Daytona USA Deluxe '93 (host code in build/)
  build/xbox360/daytona/default.xex     Revision A (host code in build-daytona/)

--package also lays each out as it goes on the console, with its notices, in
build/xbox360/package/, and zips it there. It never copies a ROM set: put your
own <set>.zip beside default.xex on the console (platform/xbox360/README.md).
--compile-check compiles the runtime and the frontend without ROM-derived
code and makes no .xex (what CI runs).
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import zipfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import build_vita  # noqa: E402  (vita_code: the console's own game code, made from the host tools)
import setup_xsdk  # noqa: E402

SETS = ("daytona93", "daytona")
REQUIRED = ("{set}/gen_table.cpp", "{set}_tgp/tgp_gen.cpp", "{set}_snd/snd_gen.cpp")
# The folder each set's package puts on the console, and the name the dashboard shows (CMakeLists.txt).
FOLDERS = {"daytona93": "DaytonaUSA", "daytona": "DaytonaUSA-RevA"}
NOTICES = [("THIRD_PARTY.md", "licenses/THIRD_PARTY.md"), ("LICENSE", "licenses/LICENSE.txt"),
           ("platform/xbox360/THIRD_PARTY.md", "licenses/XBOX360.md")]


def run(command, env=None):
    print("+ " + " ".join(map(str, command)), flush=True)
    subprocess.run(list(map(str, command)), cwd=ROOT, env=env, check=True)


def has_rom(game):
    return any((ROOT / "roms" / f"{game}.{ext}").is_file() for ext in ("zip", "7z"))


def host_dir(args, game):
    """setup.py's host build of each set: build/ for daytona93, build-daytona/ for Revision A."""
    if args.host_build_dir:
        return (ROOT / args.host_build_dir).resolve()
    return (ROOT / ("build" if game == "daytona93" else "build-daytona")).resolve()


def package(game, build, xsdk, version):
    folder = FOLDERS[game]
    out = build.parent / "package"
    stage = out / game / folder
    shutil.rmtree(out / game, ignore_errors=True)
    (stage / "licenses").mkdir(parents=True)
    shutil.copy2(build / "default.xex", stage / "default.xex")
    for source, name in NOTICES:
        shutil.copy2(ROOT / source, stage / name)
    # What a game built with xsdk ships for xsdk's own notices (xsdk README.md, "Licence").
    shutil.copy2(xsdk / "LICENSE", stage / "licenses/xsdk-LICENSE.txt")
    shutil.copy2(xsdk / "THIRD_PARTY_NOTICES.md", stage / "licenses/xsdk-THIRD_PARTY_NOTICES.md")
    (stage / "README.txt").write_text(
        f"Daytona USA static recompilation for the Xbox 360, {game} ROM set, version {version}.\n\n"
        f"Copy this {folder} folder to the console (a USB drive or the hard disk) and start default.xex\n"
        "from your dashboard (Aurora, XeXMenu, ...). The game is not included: put your own MAME ROM set\n"
        f"beside default.xex, named exactly {game}.zip (or in a roms folder beside it).\n\n"
        f"Saves go to {folder}/save/{game}/. Optional: a file dashboard.txt beside default.xex holding the\n"
        "path of a .xex (for example usb:\\Aurora\\Aurora.xex) makes SAVE AND QUIT start it.\n\n"
        "Controls: right/left trigger gas/brake, left stick steer, RB/LB (or D-pad up/down) gears,\n"
        "A B X Y view buttons, Start start, Back coin, Back+Y test, Back+X service, Back+Start menu.\n",
        newline="\r\n")
    archive = out / f"daytona-xbox360-{game}.zip"
    with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED) as z:
        for path in sorted(stage.rglob("*")):
            if path.is_file():
                z.write(path, path.relative_to(stage.parent))
    return archive


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--set", choices=("auto",) + SETS, default="auto")
    ap.add_argument("--host-build-dir", type=Path, help="host build with the generated code (default: setup.py's)")
    ap.add_argument("--build-dir", type=Path, default=Path("build/xbox360"))
    ap.add_argument("--xsdk", type=Path, default=Path("extern/xsdk"), help="xsdk, as scripts/setup_xsdk.py built it")
    ap.add_argument("--toolchain", type=Path, default=setup_xsdk.default_toolchain())
    ap.add_argument("--jobs", type=int, default=min(os.cpu_count() or 2, 8))
    ap.add_argument("--compile-check", action="store_true")
    ap.add_argument("--package", action="store_true", help="also lay out and zip each set's folder for the console")
    ap.add_argument("--version", default="1.0.0.0", help="the .xex's version, four numbers")
    ap.add_argument("--no-fast-paths", action="store_true", help="the shared runtime without its fast paths")
    ap.add_argument("--reference-renderer", action="store_true", help="the CPU renderer without M2_VITA_RENDER_OPT")
    code = ap.add_mutually_exclusive_group()
    code.add_argument("--fast-inaccuracy", dest="code", action="store_const", const="fast_inaccuracy",
                      help="the console's game code made here, as build_vita.py's: i960 --fast_inaccuracy with "
                           "direct work-RAM accesses, TGP fast mode")
    code.add_argument("--fast-gen", dest="code", action="store_const", const="fast_gen",
                      help="i960 default output rewritten by fast_gen.py (exact), TGP fast mode. Without either: "
                           "the host-generated code as it is")
    args = ap.parse_args(argv)
    if args.jobs < 1:
        ap.error("--jobs must be positive")
    if len(args.version.split(".")) != 4 or not all(p.isdigit() for p in args.version.split(".")):
        ap.error("--version takes four numbers, as 1.2.3.4")
    xsdk = (ROOT / args.xsdk).resolve()
    toolchain = args.toolchain.expanduser().resolve()
    for need, fix in ((xsdk / "cmake/xsdk.cmake", "python3 scripts/setup_xsdk.py"),
                      (xsdk / "build/libxsdk.a", "python3 scripts/setup_xsdk.py"),
                      (setup_xsdk.compiler(toolchain), "python3 scripts/setup_xsdk.py (or --toolchain DIR)")):
        if not need.is_file():
            ap.error(f"missing {need}: run {fix}")
    if args.set != "auto":
        games = [args.set]
    elif args.compile_check:
        games = ["daytona93"]
    else:
        games = [g for g in SETS if has_rom(g)] or ["daytona93"]

    base = (ROOT / args.build_dir).resolve()
    results = []
    for game in games:
        host = host_dir(args, game)
        gen = host / "gen"
        build = base / ("compile-check" if args.compile_check else game)
        code = "none (compile check)"
        if not args.compile_check:
            missing = [str(gen / r.format(set=game)) for r in REQUIRED if not (gen / r.format(set=game)).is_file()]
            if missing:
                ap.error(f"missing host-generated code for {game}:\n" + "\n".join(missing) +
                         f"\nRun python3 scripts/recompile.py --set {game} --build-dir {host.relative_to(ROOT)} "
                         "(or scripts/setup.py) with your ROM set first.")
            code = "host-generated (scripts/recompile.py output as is)"
            if args.code:
                build.mkdir(parents=True, exist_ok=True)
                gen, code = build_vita.vita_code(host, gen, build, args.code, game)
        env = os.environ.copy()
        env["PATH"] = str(toolchain / "bin") + os.pathsep + env.get("PATH", "")
        run(["cmake", "-S", ROOT / "platform/xbox360", "-B", build, "-G", "Ninja",
             f"-DCMAKE_TOOLCHAIN_FILE={xsdk / 'cmake/xsdk.cmake'}", f"-DXSDK_TOOLCHAIN={toolchain}",
             "-DCMAKE_BUILD_TYPE=Release", f"-DDAYTONA_GEN_ROOT={gen}", f"-DDAYTONA_X360_ROMSET={game}",
             f"-DDAYTONA_X360_VERSION={args.version}",
             f"-DDAYTONA_X360_FAST_PATHS={'OFF' if args.no_fast_paths else 'ON'}",
             f"-DDAYTONA_X360_RENDER_OPT={'OFF' if args.reference_renderer else 'ON'}",
             f"-DDAYTONA_X360_COMPILE_CHECK={'ON' if args.compile_check else 'OFF'}"], env)
        run(["cmake", "--build", build, "--parallel", str(args.jobs)], env)
        if args.compile_check:
            results.append(f"{game}: compile check complete, no .xex built")
            continue
        xex = build / "default.xex"
        if not xex.is_file():
            raise RuntimeError(f"the build made no {xex}")
        line = f"{game}: {xex} ({xex.stat().st_size // 1024} KB), game code: {code}"
        if args.package:
            line += f"\n  package: {package(game, build, xsdk, args.version)}"
        results.append(line)
    print("\n" + "\n".join(results))
    if not args.compile_check:
        print("\nOn the console: copy the folder, then put your own ROM set beside default.xex "
              "(daytona93.zip or daytona.zip).")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, subprocess.CalledProcessError, RuntimeError) as error:
        print(f"build_xbox360: {error}", file=sys.stderr)
        sys.exit(1)
