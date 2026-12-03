# Xbox 360

A `.xex` for a homebrew-enabled Xbox 360 (RGH/JTAG, or a softmod such as
BadUpdate with its unsigned-code patches), built with
[xsdk](https://github.com/xenosworks/xsdk), an open homebrew SDK for the
retail kernel. It is the Vita's CPU-renderer frontend's design on xsdk: the
shared runtime and the game code generated from your ROM set, the exact CPU
renderer, and a small frontend; and, chosen in the menu, a GPU renderer for
the polygons, the Vita's GPU renderer's design on Xenos.

| Piece | File | What it does |
| --- | --- | --- |
| Main loop and menu | `main.cpp` | ROM set, saves, pacing to 57.52 Hz, the menu, threads |
| Display | `video_xenos.c`, `shaders/blit.*`, `shaders/layer.frag` | the CPU renderer's 496x384 screen as one textured quad, square pixels, centred on 720p (with the GPU renderer: the System 24 layers behind and in front of the polygons); text through `xsdk_text` |
| GPU renderer | `gpu/model2_frame.*`, `gpu/model2_xenos.*`, `shaders/model2*` | RENDERER: GPU, below |
| Controls | `pad_controls.h` | controller 1 (`XamInputGetState`) to the cabinet's controls |
| Sound | `audio_mixer.h` | the YM3438's and MultiPCMs' output resampled to 48 kHz for xsdk's audio driver, paced as the Vita's (`platform/vita/audio_rate.h`) |
| Build | `CMakeLists.txt`, `../../scripts/build_xbox360.py`, `../../scripts/setup_xsdk.py` | |

With RENDERER: CPU (EXACT), the default, the only shaders are that quad's (a
texture copy) and the game's rendering is the shared CPU renderer.

## RENDERER: GPU

The 3D layer is most of a frame on the CPU (about 75% on a PC in a race), so
the menu can hand the polygons to Xenos instead. Video's external-3D mode
(the Vita's GPU path) skips the CPU rasterizer and the CPU's tile-layer
bitmaps; the System 24 tile layers (sky, clouds, HUD, menus) go to the GPU
too, as the Vita's vitaGL renderer draws them (`gpu/system24_frame.*`,
`gpu/system24_xenos.*`, `shaders/system24.frag`): each layer is a 512x512
texture of pen numbers, behind and in front of the polygons, rewritten only
where tiles change; scrolling, line scroll, windows and split modes are
rectangles drawn from it; a 128x64 texture holds the 8192 pens. (If those
textures can't be made, `Video::set_cpu_layers` brings back the CPU's
bitmaps.) `x360gpucheck --composite` compares them with the CPU's layers:
every pixel the same in 217 frames of attract, race, time attack and expert
course. The polygons: `gpu/model2_frame.cpp` turns the
frame's polygons into a draw list and `gpu/model2_xenos.cpp` draws it between
the two layers. The design is the Vita's (`platform/vita/gpu_gl.cpp`):

* Textures are the board's 4-bit texel indices (R8G8: index x 16, alpha 0 for
  a see-through texel), filtered as indices, then looked up in the polygon's
  128-entry palette row (luma RAM, colour table and gamma, as the CPU
  renderer computes them), so filtering and luma ramps behave as on the board.
* Each texture has the board's mip levels, which are not made from the base:
  level L is its own region of texture RAM (on the other sheet for odd L).
  The shader samples them at the board's level, 2 log2(z) less the polygon's
  bias, blending two levels, with `textureLod`.
* The board's priority order is a depth per polygon (the CPU renderer's
  order, `platform/vita/polygon_order.h`), tested GREATER_EQUAL.
* Positions are clip space times w, so u and v are perspective-correct.
* Palettes are made each frame (the game fades them), textures kept until
  texture RAM is written (`VideoMem::tex_generation`).

Where it differs from the exact renderer: polygon edges (the GPU's fill rule
at 720p), microtextures (the close-up detail texture the board blends in
below level 0; not drawn), and textures that don't wrap (repeated rather than
clamped at their seam). The checker pattern is in native pixels, so it is as
coarse as the arcade's.

Checked without a console: `tests/test_xbox360_model2.cpp` draws random
frames (random texture, palette and luma RAM, levels 0 to 6, windows,
viewports, see-through, mirrored and checkered textures) with the exact CPU
renderer and with a software model of what the GPU does with the frame
(`gpu/model2_reference.cpp`: Direct3D's fill rule, perspective-correct
attributes, trilinear filtering at an explicit level, the depth test); on
average 2.4% of drawn pixels differ by more than 24 of 255 in a channel
(edges and level boundaries), 5.1% at worst, the same on big-endian PowerPC
under qemu. On the game, `tools/x360gpucheck` (the same comparison every N
frames of a run, as m2run runs it; `--dump` writes the pairs): 14 frames of
`race_basic.txt`, 0.41% of pixels differ on average, 1.27% at worst. Not
covered: the shaders themselves (xost compiles them in CI; their arithmetic is
the model's) and the console's speed.

A note on the rules' "one shader path": the desktop's SDL_GPU shaders
(`src/app/gpu/m2.hlsl`) read texture RAM as integer buffers, which Xenos's
shader model doesn't have, so this renderer follows the Vita's, as the Vita's
own GPU renderer does.

Threads: the i960 and TGP code and the GPU on hardware thread 0; the sound
board, a frame behind (`GameLoop::SoundPacket`, as the Vita's), on thread 2,
another core; resampling and the audio driver on thread 4. The 3D layer, the
bulk of a frame (about 75% on a PC in a race), is drawn on several hardware
threads at once (`rt::RasterPool`, the menu's 3D THREADS, 5 by default): each
draws every 8-row strip of its share of the screen, interleaved so the sky's
cheap rows and the road's dear ones spread evenly, and each row is drawn
exactly as one thread draws it (`tests/test_raster_pool.cpp`; `m2run
--raster-threads N` against 1: 60 of 60 race frames identical).

Pacing: the game runs at the arcade's 57.52 Hz by the clock. After a slow
frame the frontend runs up to three game frames before the next shown one,
the ones in between not drawn (`M2Board::skip_next_draw`), so the game and its
music keep their pace and only the picture drops frames (not in the attract
mode, Revision A's mode byte at 0x5010a0 below 0x10, or the high-score name
entry, 0x1e: there a slow frame slows the picture, and the name entry's
countdown, a little instead, while the sound
board still runs each frame of real time with no new commands,
`GameLoop::silent_sound_packet`, counted on its own clock so even a stall
longer than the catch-up's three frames, up to a quarter second, costs the
music nothing: the music stays at 57.52 Hz); before, a slow frame
was time lost, and the music slowed with it. Those undrawn frames skip the
geometrizer's polygon work too (`Geo::skip_objects`, the Dreamcast's draw
mode), about a quarter of a race frame on the console. (`x360gpucheck
--skip-draws 1` and `2`: the same picture at frames 2999 and 6002 of
`race_basic.txt` as drawing every frame.)

The log (`daytona.log` beside the `.xex`) has a line every two seconds with
where a game frame's time goes: i960 and TGP code, geometry, video (tiles,
the 3D layer and its thread count, compositing), waiting for the sound
board, and per shown frame the screen's upload and the wait for the display.

**Status.** Compiles; the runtime it runs is checked big-endian (below). Not
yet run on a console: frame rate on the Xenon is unmeasured. With DEBUG
INFO on, the bottom of the screen shows game frames per second and sound
gaps, and the log (`xsdk_log_write`, beside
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

Steering: the arcade's wheel is heavy, so on the cabinet a hand rarely turns
it far, and the game turns the car from the wheel's position as it is
(`docs/gamepad-steering.md`). STEERING FEEL: SMOOTH, the default, is the
desktop's gamepad steering fix: most of the stick's travel reaches only
60% of the lock on a curve, so small
pushes turn little; the last 15% opens up to full lock; the lock shrinks a
little with speed (Revision A's speed word); and the wheel eases toward the
stick over a few frames. The D-pad ramps to full lock over about a quarter of
a second. FULL LOCK: HALF FIRST (the default, smooth only): a push to the end
of the stick's travel first takes the wheel to half lock, and only held there
0.2 s does it open on to full lock, over 0.5 s more; leaving the end of the
travel starts it again. 3/4 FIRST: the same from three quarters of the lock.
AT ONCE: the end of the travel is full lock.
DIRECT is the stick as the wheel, as before.

Name entry (Revision A, after a ranked race): the game picks one of 29
symbols (A-Z, '.', the back arrow, END) from the wheel's position, about 5
ADC steps each, too fine to hold with a stick. While it shows name entry (its
mode byte at 0x5010a0 is 0x1e) a push left or right, with the stick or the
D-pad, moves exactly one symbol (held, it repeats after 0.3 s, about 10 a
second): the frontend moves the wheel that way until the game shows another
symbol (0x501394), a little into its range, and stops there; if nothing comes
that way it puts the wheel back. So it follows the game, whatever the steering
calibration, and after the third letter, when the game jumps to END and offers
only the back arrow (wheel below about 0x72) and END, left is the arrow and
right is END. The accelerator enters the symbol: END ends the entry, the arrow
takes the last letter back.

CONTRAST (100% to 150%, 115% by default): every colour channel stretched
around the middle grey, `out = 128 + (in - 128) * percent / 100`, in both
renderers (the GPU renderer's palettes, the CPU renderer's screen), so the
arcade's light, low-contrast picture looks firmer; 100% is the arcade's. Settings files from
older builds keep their values; new settings take their defaults.

The menu: resume, reset, test switch, service coin, sound and volume, picture
smooth or sharp, contrast, renderer (CPU, exact, or GPU), 3D threads (1 to 6, the CPU
renderer's), draw every frame or every 2nd or 3rd
(the game and its sound still run every frame; only the picture is drawn less
often, as the other ports' frame skip), debug info (off by default: the
frame rate and timings on a line at the bottom of the screen; the log has
them either way), steering inverted, steering feel
and full lock (below), stick dead zone,
save and quit. Settings,
the I/O board's EEPROM and backup RAM are saved in `save/<set>/` beside the
`.xex`, every five seconds while they change and on leaving. Revision A with no saved
EEPROM starts as one cabinet on its own (GAME SYSTEM > LINK ID: SINGLE,
CABINET: UPLIGHT, COUNTRY: USA; `cabinet_defaults.h`) instead of the factory's linked
MASTER, which waits at NETWORK CHECKING; test mode still changes it. With a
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
