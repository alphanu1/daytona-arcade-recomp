# Daytona USA for Dreamcast, native

A Dreamcast port of Daytona USA (`daytona93`, Deluxe '93) in which the game is
written again in C for the SH-4, rather than running the recompiled arcade
program.

## How it differs from `platform/dreamcast`

`platform/dreamcast` runs this repository's recompiled i960/TGP code on the
Dreamcast, built from the Revision A set. It reaches about 32 frames/s in
Flycast. This directory takes a different route:

- **Gameplay is reimplemented in C and bit-exact to the arcade.** It covers car
  physics, the 39 opponents, collisions, damage, the race rules, the front end,
  records and the attract mode. Every routine cites the original code it
  reproduces. The recompiled game in this repository (`tools/m2segment.cpp`) is
  the reference. The native game is checked against it tick for tick, through
  lockstep traces on the host and checkpoint rows on the console. All three
  circuits match the reference on hardware with 0 differing rows: Beginner 259
  rows, Advanced 320, Expert 345.
- **Rendering is PVR-native.** The arcade decides what the picture contains,
  and PVR techniques decide how it is drawn: prebuilt strip streams, 4-bit
  palette textures, bilinear filtering, super-sampling on the far road and the
  signs, and modifier-volume shadows. The renderer's math goes through SH4ZAM.
  Gameplay arithmetic stays exact.
- **Assets are converted from your own ROM set at build time.** Nothing
  derived from the ROM is in the repository. Only the converters and the
  sha256 of every output are committed.
- **Music and effects run on the AICA through AICAflow.** The soundtrack is
  converted from vgmrips' MultiPCM logs. The effects and the announcer are
  rendered from the ROM set's sound program.
- **It runs at 60 frames/s on a console**: one simulation tick per displayed
  frame at 59.94 Hz.

## Status

Works on hardware:

- all three circuits (Beginner, Advanced, Expert), automatic and manual
  transmission, the views VR1 to VR4 and the HUD;
- the attract mode over all three circuits (cinematic, V.R. demo, title);
- the finish, podium, results and name entry;
- one game after another from the same power-on, with credits taken in the
  attract, the title and after a game (8 games by a scripted pad).

Implemented, but HANDOFF.md records no hardware run yet: operator settings
(difficulty, advertise sound) and the VMU save of records and settings.
`make check` tests the save against a fake VMU.

Results on hardware, from [recipes/FULL_COURSE_BENCHMARKS.md](recipes/FULL_COURSE_BENCHMARKS.md)
(31 October 2026, scripted runs, one tick per frame):

| Run | Frames | Late frames | Checkpoints differing | Registration mean/max |
| --- | --- | --- | --- | --- |
| Beginner, 8 laps, podium, results | 12,472 | 2 | 0 of 259 | 7.30 / 14.1 ms |
| Advanced, 3rd place, podium, results | 15,402 | 0 | 0 of 320 | 6.31 / 12.7 ms |
| Expert, 3rd place, podium, results | 16,657 | 0 | 0 of 345 | 6.44 / 14.2 ms |
| Attract, three loops | 8,265 | 0 | – | 6.91 / 13.5 ms |

Known limits:

- The title stalls while the attract loads the next circuit. The longest
  stalls measured, on 23 October, were 79 and 228 ms. They are not counted as
  late frames.
- Beginner's two late frames come at ticks 4593 and 4618, where registration
  takes 13–14 ms.
- Not native yet:
  - the transmission screen's two turning cars and the ranking overlay;
  - time attack;
  - the COUNTRY and CABINET settings.

  [HANDOFF.md](HANDOFF.md) lists each item in its "Not done" notes.
- A second game's sound commands are not compared with the original (HANDOFF.md,
  "30 October: games one after another").
- `make cdi` builds a disc image (recipes/README.md, "Disc image"), and the game
  has run from an ISO through dcload, every asset from `/cd/`. It has not been
  tried on a burned disc or a drive emulator, so a real drive's seeks and booting
  from IP.BIN are not proven.
- The soundtrack is about 8 cents flat of MAME's MultiPCM clock, because of
  the clock the vgmrips logs give (recipes/README.md, "Music").

## Prerequisites

- **This repository's host build** (CMake, a C++20 compiler; `./setup.sh`).
  The recipe builds its own `m2import_silent`, `m2recomp` and `m2segment`
  from it, with `-DM2_DREAMCAST_NATIVE=ON` (see "Host side").
- **KallistiOS** with its SH-4 toolchain at `/opt/toolchains/dc` (`sh-elf`,
  `kos-cc`, `kos-cmake`, `pvrtex`). The port was built and measured with KOS
  `368a2eb9`; the build of 22 December 2026 used KOS `5b404a5c` with
  `sh-elf-gcc` 16.2.0.
- **enDjinn**, the frontend framework: `platform/dreamcast-native/scripts/fetch_endjinn.sh` (pinned,
  into `extern/endjinn`). `ENDJINN_ROOT` overrides it.
- **SH4ZAM**: `platform/dreamcast-native/scripts/fetch_sh4zam.sh` (pinned master `1565dfd`,
  v0.11.0-40, built into `extern/sh4zam/lib` with KOS's `kos-cmake`).
- **AICAflow and AICAforge**: `platform/dreamcast-native/scripts/fetch_aicaflow.sh` (pinned, into
  `extern/aicaflow`).
- **Your ROM set**: MAME's `daytona93` (`.zip` or `.7z`). The sound ROMs are
  not needed.
- **The soundtrack**: vgmrips' [Daytona USA (Sega Model 2)](https://vgmrips.net/packs/pack/daytona-usa-sega-model-2)
  pack. Download it in a browser, because the site has a bot check. Only the
  archive with the sha256 recorded in `recipes/build_music.sh` is accepted.
- `python3` with numpy and Pillow; zlib headers; `unzip`; `zsh`. The recorded
  hashes are of Python 3.13.5 with numpy 2.4.2 and Pillow 12.2.0 (see "Known
  issues of the build" below for other numpy and BLAS builds).

Versions, licences and pins: [THIRD_PARTY.md](THIRD_PARTY.md).

## Build from scratch

From the repository root, with KOS installed and the ROM set at
`roms/daytona93.zip`:

```sh
python3 scripts/setup.py --no-build   # extern/: SoftFloat, SDL 3, ymfm, LZMA SDK, Dear ImGui
                                      # (./setup.sh also installs packages and builds the PC game)
sh platform/dreamcast-native/scripts/fetch_endjinn.sh    # enDjinn 92535e3 -> extern/endjinn
sh platform/dreamcast-native/scripts/fetch_sh4zam.sh     # SH4ZAM 1565dfd -> extern/sh4zam (sources KOS's environ.sh)
sh platform/dreamcast-native/scripts/fetch_aicaflow.sh   # AICAflow c88e445, AICAforge b644895 -> extern/aicaflow
zsh platform/dreamcast-native/recipes/build_assets.sh roms/daytona93.zip build/my-assets \
    --music ~/Downloads/Daytona_USA_\(Sega_Model_2\).zip --elf
```

`build_assets.sh` rebuilds everything from the ROM set and the music pack. That
covers the asset sets, the generated headers, the soundtrack, the effects, the
render-only world spans and far direct files, the scripted benchmark races with
their expected checkpoint rows, and, with `--elf`, the ELFs. It compares every
output with `recipes/expected.sha256` and should end with "0 different". A full
run from a fresh clone took 66 minutes on an M-series Mac (22 December 2026:
"2743 identical, 0 different"). The recommended asset set is
`build/my-assets/assets-ssfar4f`; the ELFs are in `build/my-assets/elf/`:
`elf/play` is the game (attract, splashes, every course), `elf/stats` the
scripted Beginner race with checkpoints (259 rows). `--music-from-rom` makes
the music from the ROM set instead of the pack.
[recipes/README.md](recipes/README.md) documents each step, its options and its
outputs.

Other ELF variants are built against the recipe's outputs. The game build as
tested on the console:

```sh
source extern/endjinn/environ.sh
make -C platform/dreamcast-native $(grep -v '^#' build/my-assets/make-vars.txt) \
  NATIVE_RESIDENT_CAR=1 NATIVE_FRAME_PROFILE=1 NATIVE_HANDOPT=1 RACE_TICK_LIMIT=0 AUTO_START=attract \
  NATIVE_WORLD_SPANS=1 NATIVE_FAR_DIRECT=1 NATIVE_WORLD_STREAM_POOL=131072 NATIVE_TA_KIB=768 \
  NATIVE_FAR_DIRECT_TA=16384 NATIVE_FAR_DIRECT_FRAME=0u,12000u,0u \
  ENJ_BUILDDIR=$PWD/build/play/obj ENJ_BINDIR=$PWD/build/play/bin -j8
make -C platform/dreamcast-native $(grep -v '^#' build/my-assets/make-vars.txt) -j8 check    # + host and ELF checks
```

`NATIVE_ATTRACT_LOOPS=1 NATIVE_SPLASH=1` on top makes a play build that ends by
itself after one attract loop, with the splashes (for unattended runs; the
splashes are off by default in such a build). The build options are documented in
`local.cfg.mk`; the ELF's name carries every option that is on. The debug menu
opens in the race, the attract and the V.R. demo with L+R+Down+X+Y.

### Known issues of the build

- numpy and BLAS: with a numpy that does not use Apple's Accelerate (for
  example Homebrew's, or OpenBLAS on Linux), the three `.dws` files can differ
  from `expected.sha256` (eigenvector signs in `np.linalg.eigh`); every other
  output is identical. The result is still valid render data (verified on the
  console for Beginner). The reference setup is Python 3.13 with numpy 2.4.x
  on macOS.
- After a soft reset, KOS stops on a maple assert at enDjinn's
  `code/enj_state.c:341` at shutdown. Not fixed yet.
- `make check` has known failures that are not new: the hot layout check
  (a few entries just over their room, also on upstream main), the
  `practice_scenery` fingerprint, `test_practice_assets_reload` and
  `test_heap_budget`'s small pack case.

## Host side

The repository's default build reads nothing here. `-DM2_DREAMCAST_NATIVE=ON`
includes `host.cmake`, which adds the port's reference tools and host tests:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DM2_DREAMCAST_NATIVE=ON
cmake --build build --parallel
ctest --test-dir build -R '^native_'
```

`m2segment` is the recompiled game under the port's exports and checks. It runs
silent and needs the generated i960 and TGP code, which the recipe makes in
`OUTDIR/host`; without that code the target is left out and the tests still
build. `check_native_material_pack` and `test_native_practice` need zlib; without
it they are left out, with `native_material_pack` and
`native_material_residency`, and the recipe cannot run.

The tools observe the shared runtime through hooks behind `M2_DC_NATIVE_HOST`,
off by default: call and return observers on the CPU, an object observer and an
inspection instance on the geometrizer, read-only TGP and System 24 accessors,
the MultiPCM register values of the native sequencer, and a ROM import that
skips the sound ROMs. `host.cmake` compiles the runtime a second time with the
define (`native_runtime`, `native_refcore`), so `runtime` and the tests that use
it are the same with the option on or off.

Developed on macOS with Clang; the recipes need `zsh`, and the tests call `cc`
with GCC-style flags. GCC builds and passes everything but `m2segment`: as C++ it
refuses the out-of-order designated initializer at `include/pit.h:327`, so the
recipe needs Clang. MSVC is not a host for this: `include/geometry.h` and the
tests use GCC and Clang attributes.

## Running

On a console with dcload-ip or dcload-serial, use `kos-tool`. enDjinn's
`environ.sh` puts it on `PATH`.

```sh
kos-tool -t CONSOLE_IP -m build/my-assets/assets-ssfar4f -x platform/dreamcast-native/bin/<name>.elf
kos-tool -t /dev/<serial-device> -m build/my-assets/assets-ssfar4f -x platform/dreamcast-native/bin/<name>.elf
```

`-m` maps `/pc/` to the asset set, where the game reads all its files. Pad in
port A. START+A+B+X+Y returns to the loader.

Flycast has not been tested with this port. The default ELF needs dcload's
`/pc/` for its assets. `NATIVE_DISC=1` reads from `/cd/` instead, and `make cdi`
packages that build as a disc image. AICAflow also needs the AICA's SH-4 interrupt,
and whether Flycast delivers it has not been checked.

## How it is verified

- **Host lockstep.** The gameplay sources compile on the host with
  `-fno-fast-math -ffp-contract=off`. Harnesses in `tests/` (`trace_race_native.c`,
  `test_*_lockstep.py`) run the native race, front end, attract, damage, clock
  and sound commands against traces that `m2segment` writes from the recompiled
  game. `tools/compare_race_trace.py` reports the first differing tick and
  field.
- **Console checkpoints.** ELFs built with `NATIVE_RACE_SCRIPT=1` replay a
  recorded input script without a pad and print `CHECKPOINT` rows. A run counts
  when every row equals the host's expected file. The scripts are the
  benchmark runs above.
- **Assets.** Every converter output has its sha256 in `recipes/*.sha256`.
  Some recipe steps also compare the native picture with the original's
  frames from `m2segment`.
- **`make check`.** It runs host tests (renderer, packs, heap budget, save,
  front end), checks the ELF's code generation (`tests/check_build.sh`) and
  checks the hot-code layout (`tools/hot_layout.py`).
- **Frame time.** The drop log and render statistics ELFs
  (`NATIVE_DIAG_DROP_LOG`, `NATIVE_DIAG_RENDER_STATS`) report each late frame
  with its cause: update, registration, PVR or load. Read them with
  `tools/drop_log_report.py`.

## Source layout

| Path | What |
| --- | --- |
| `code/` | Race, contact, road, path and visibility updates, the scene loader, the practice/race loop (`practice.c`), `main.c` |
| `code/gameplay/` | Front-end modes: title, select, settings, results, name entry |
| `code/render/` | PVR renderer: `materials/`, `models/`, `scene/` (world, sky, road surface, shadows), `ui/` (HUD, results, podium, title, select) |
| `code/audio/` | AICAflow host side: music, effects, the gameplay-driven sound commands |
| `code/save/` | VMU save format, store and game state |
| `include/` | Headers. Much of the gameplay is header-only (`drive.h`, `force_math.h`, `tires.h`, `race*.h`, `collision*.h`, ...). |
| `tools/` | Host-side asset converters (`prepare_*.py`, `export_*.hpp` for `m2segment`), checkers, profiling and layout tools |
| `tests/` | Host tests, lockstep harnesses, the PVR stream simulator (`stream_sim/`), the SH-4 simulator harness (`sh4sim/`) |
| `recipes/` | `build_assets.sh` and its parameters, inputs and expected hashes; the benchmark runs |
| `scripts/` | Pinned fetches of enDjinn, SH4ZAM and AICAflow |
| `host.cmake` | The host tools and tests (`-DM2_DREAMCAST_NATIVE=ON`) |
| `config/` | Fixed placement of hot code (`hot_layout.tsv`) |
| `Makefile`, `local.cfg.mk` | enDjinn build and every build option |
| `HANDOFF.md` | Engineering state, findings (including the ones that turned out wrong) and source facts |
| `docs/` | Design notes, the render profile and the task list of the early work |
| `THIRD_PARTY.md` | Pins and licences of what the port builds with |

