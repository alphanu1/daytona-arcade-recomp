# Xbox 360

A `.xex` for a homebrew-enabled Xbox 360 (RGH/JTAG, or a softmod such as
BadUpdate with its unsigned-code patches), built with
[xsdk](https://github.com/xenosworks/xsdk), an open homebrew SDK for the
retail kernel. It is the Vita's CPU-renderer frontend's design on xsdk: the
shared runtime and the game code generated from your ROM set, the exact CPU
renderer, and a small frontend.

| Piece | File | What it does |
| --- | --- | --- |
| Main loop and menu | `main.cpp` | ROM set, saves, pacing to 57.52 Hz, the menu, threads |
| Display | `video_xenos.c`, `shaders/` | the CPU renderer's 496x384 screen as one textured quad, square pixels, centred on 720p; text through `xsdk_text` |
| Controls | `pad_controls.h` | controller 1 (`XamInputGetState`) to the cabinet's controls |
| Sound | `audio_mixer.h` | the YM3438's and MultiPCMs' output resampled to 48 kHz for xsdk's audio driver, paced as the Vita's (`platform/vita/audio_rate.h`) |
| Build | `CMakeLists.txt`, `../../scripts/build_xbox360.py`, `../../scripts/setup_xsdk.py` | |

The only shader is that quad's (a texture copy); the game's own rendering is
the shared CPU renderer, so the "one shader path" rule is untouched.

Threads: the i960 and TGP code and the GPU on hardware thread 0; the sound
board, a frame behind (`GameLoop::SoundPacket`, as the Vita's), on thread 2,
another core; resampling and the audio driver on thread 4. The 3D layer, the
bulk of a frame (about 75% on a PC in a race), is drawn on several hardware
threads at once (`rt::RasterPool`, the menu's 3D THREADS, 5 by default): each
draws every 8-row strip of its share of the screen, interleaved so the sky's
cheap rows and the road's dear ones spread evenly, and each row is drawn
exactly as one thread draws it (`tests/test_raster_pool.cpp`; `m2run
--raster-threads N` against 1: 60 of 60 race frames identical).

The log (`daytona.log` beside the `.xex`) has a line every two seconds with
where a game frame's time goes: i960 and TGP code, geometry, video (tiles,
the 3D layer and its thread count, compositing), waiting for the sound
board, and per shown frame the screen's upload and the wait for the display.

**Status.** Compiles; the runtime it runs is checked big-endian (below). Not
yet run on a console: frame rate on the Xenon is unmeasured. The menu shows
game frames per second and sound gaps, and the log (`xsdk_log_write`, beside
the `.xex`) records them every two seconds.

## The byte order

The Xbox 360's PowerPC is big-endian; every other target is little-endian.
Guest memory stays the little-endian bytes MAME and the i960 see, and
`src/runtime/byte_order.h` reads and writes its words: on a little-endian host
each helper is the plain `memcpy` that was there before (the same code), on a
big-endian one the same load with its bytes swapped (`lwbrx`, one instruction).
Word arrays the runtime makes from ROM bytes (the TGP's tables, the
geometrizer's polygon and texture ROM) are converted once, at load.

`tests/test_endian_parity.cpp` drives the board without a ROM set from a fixed
pseudo-random sequence (bus traffic of every width over every region, register
frames through work RAM, the generated code's direct work-RAM accesses, ROM
word decoding, three frames from the CPU renderer over random tile, character,
palette, translation, luma and texture RAM) and prints a hash. CI runs it on
the PC and as big-endian PowerPC under qemu and requires the same line, in the
desktop runtime's build and in the console's (fast paths, optimized renderer).
Against the runtime before `byte_order.h` the big-endian run fails 352,595 of
its checks; with it, the hashes match. The other ROM-free tests (SoftFloat FP,
i960 and 68000 decoding, geometrizer clipping, MultiPCM, the native sound
code) pass big-endian too.

The game itself, with a ROM set (Revision A): the console's own game code
(`--fast-inaccuracy`, built as `build_xbox360.py` makes it) and the console's
defines, compiled into `m2run` for the PC and for big-endian PowerPC, and run
headless from the same settings through `scripts/inputs/race_basic.txt`
(coin, start, 6,000 frames into the race). Both ran 909,312,002 i960 and
195,261,176 TGP instructions and 10,809 interrupts; all 60 frames dumped
(every 100th) were the same pixels, and the 104 s of sound the same bytes.
Attract mode (3,600 frames) matched the same way. A console run is still the
proof for the frontend, the GPU and the speed.

## You need

- Linux (Debian, Ubuntu, or WSL) for the toolchain: `build-essential ninja-build cmake python3 curl xz-utils bzip2
  texinfo bison flex libgmp-dev libmpfr-dev libmpc-dev glslang-tools`.
- The desktop pipeline run once with your ROM set (`scripts/setup.py`, or `scripts/recompile.py`), which makes the
  host tools and the generated code. Revision A in `build-daytona/`, as setup does.

## Build

```sh
python3 scripts/setup_xsdk.py            # once: xsdk (pinned) and its GCC 15 toolchain into ~/xsdk-gcc (~1 hour)
python3 scripts/build_xbox360.py --fast-inaccuracy --package
```

`build/xbox360/<set>/default.xex` for each set found in `roms/`, and with
`--package` the folder to copy, zipped, in `build/xbox360/package/`.
`--fast-inaccuracy` makes the console's own game code as the Vita release does
(i960 lockstep checks once per block, direct work-RAM accesses, TGP fast mode);
`--fast-gen` is the exact rewrite; neither uses the host's code as it is.
`--compile-check` builds without ROM-derived code and makes no `.xex`.

## On the console

Copy `DaytonaUSA/` (or `DaytonaUSA-RevA/`) to a USB drive or the hard disk and
put your own ROM set beside `default.xex`, named `daytona93.zip` (Revision A:
`daytona.zip`), or in a `roms` folder beside it.

Revision A's factory settings are a linked twin cabinet: it stops at NETWORK
CHECKING, waiting for the other one. Set it once to a single cabinet, as on
the PC: Back + Y (or TEST SWITCH in the menu) for test mode, then in the
cabinet's buttons A = red (cursor down), B = green (up), X = yellow (value
up), Y = blue (value down), Start = select. GAME SYSTEM > LINK ID: SINGLE,
then EXIT twice. It is kept in the EEPROM in `save/daytona/`. ZIP only: 7z's solid archives
need too much memory beside the game. Start `default.xex` from Aurora or any
dashboard.

| Controller | Cabinet |
| --- | --- |
| left stick (or D-pad left/right) | steering |
| right / left trigger | accelerator / brake |
| RB / LB, D-pad up / down | shift up / down (four gears) |
| A B X Y | view buttons VR1-VR4 |
| Start | start |
| Back (on release) | coin |
| Back + Y / Back + X | test / service |
| Back + Start | menu |

The menu: resume, reset, test switch, service coin, sound and volume, picture
smooth or sharp, 3D threads (1 to 6), draw every frame or every 2nd or 3rd
(the game and its sound still run every frame; only the picture is drawn less
often, as the other ports' frame skip), steering inverted, stick dead zone,
save and quit. Settings,
the I/O board's EEPROM and backup RAM are saved in `save/<set>/` beside the
`.xex`, every five seconds while they change and on leaving. With a
`dashboard.txt` beside `default.xex` holding a `.xex` path (for example
`usb:\Aurora\Aurora.xex`), SAVE AND QUIT starts it; without one it goes to
the default dashboard. The Guide pauses the game.

## CI

`.github/workflows/xbox360.yml`, on changes to the runtime or this port, with
no ROM data:

- **big-endian**: the runtime, tools and ROM-free tests built for the PC and
  for 32-bit big-endian PowerPC Linux (`cmake/ppc-linux-qemu.cmake`: Ubuntu's
  `powerpc-linux-gnu` cross compiler, static, run by `qemu-ppc-static`); the
  parity hashes compared; every ROM-free test run on both.
- **xex-compile**: `scripts/setup_xsdk.py` (the toolchain cached per xsdk pin),
  then `build_xbox360.py --compile-check`: the runtime, the frontend and its
  shaders compiled with xsdk's toolchain.

## Releases

`.github/workflows/xbox360-release.yml` builds the playable `.xex` of each set
you supply and publishes it as a release of a **private** repository of yours.
The `.xex` is code recompiled from the ROM set, so it never goes to this
repository, its releases or its artifacts (rules.md, rule 6), and the job
refuses a public target. Set up once, in this repository's settings
(Secrets and variables, Actions):

| Name | Kind | What |
| --- | --- | --- |
| `DAYTONA_ROMS_REPO` | variable | private repository with `daytona93.zip` and/or `daytona.zip` at its root |
| `DAYTONA_RELEASE_REPO` | variable | private repository the releases go to |
| `DAYTONA_ROMS_TOKEN` | secret | fine-grained token, Contents: read, on the ROM repository |
| `DAYTONA_RELEASE_TOKEN` | secret | fine-grained token, Contents: read and write, on the release repository |

Then push a tag `xbox360-v1.2.3`, or run the workflow by hand with a version.
It runs the checks above first, recompiles each set, builds with
`--fast-inaccuracy --package`, and attaches one zip per set to the release.

## Not done yet

- A console run: frame rate, the GPU path and the audio driver on hardware.
- Widescreen and the other enhancements (the screen texture is the native 496x384).
- Rebindable controls, a wheel, force feedback, link play.
- The GPU renderer (the Vita's vitaGL path has no Xenos counterpart).
