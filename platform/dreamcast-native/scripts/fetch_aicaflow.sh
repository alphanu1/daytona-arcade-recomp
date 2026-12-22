#!/usr/bin/env sh
# Fetch AICAflow (Dreamcast AICA audio runtime) and its authoring toolchain
# AICAforge at the pinned commits into extern/aicaflow (git-ignored). MIT.
# AICAforge is AICAflow's own pinned submodule (dependencies/AICAforge);
# AICAflow's authoring-dependencies target initialises it and AICAforge's
# pinned AICAflow SDK non-recursively, as AICAflow's docs/dependencies.md asks.
# AICAflow c88e445 (firmware ABI 16, format API 6; firmware sha256 ddd5197d) is origin main, 20 December 2026, the
# merge of AICAflow #68 (afx_init and afx_shutdown leave the DSP stopped and its outputs off). Since 0366de7 (the
# splash library, driver/splash, NATIVE_SPLASH, include/boot_splash.h, on e47ae76, the merge of #35): the splash's
# fanfare (#47) and its word fade (#48), commands as long as what they say (ABI 15, then 16), instance and asset
# slots on 32-byte lines, a DSP scene's disable that keeps its ring, afx_dsp_scene_coefficient, streams and ADX
# decoding (unused here). The file formats are unchanged (format API 6): the music and effects of an ABI 14 build
# load as they are. AFS scenes with streamed slots, flows over up to four banks, AFM songs (sections in
# an order: AICAflow #26), songs find their bank table (#27), a NOTE on a voice still keyed on starts the note again
# (#28; t03's B has 20 such notes), calls wait for the driver lock unless an upload holds it (#31), and
# afx_asset_reserve (#35; code/audio/sound.c sizes the asset table once, so it never moves in the heap).
# The race pieces t03-t05 are songs. AICAforge b644895 is origin main, the merge of AICAforge #17 (AFBM coding lines;
# #16 before it: song structure and trimming in bank maps). The host library (driver/sh4, built by the
# platform/dreamcast-native Makefile) and firmware/aicaflow.drv come from the same checkout and must match: ABI 16
# firmware and an older host library (or the reverse) do not work together.
set -eu
AICAFLOW_COMMIT=c88e4457390f86d1b55ee4cc1b2903c77b975c85
AICAFORGE_COMMIT=b644895ffde06407cb7e402f22335321a877abef
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/../../.." && pwd -P)"
DEST="$ROOT/extern/aicaflow"
[ -d "$DEST/.git" ] || git clone https://github.com/dfchil/aicaflow.git "$DEST"
git -C "$DEST" fetch --depth 1 origin "$AICAFLOW_COMMIT" 2>/dev/null || true
git -C "$DEST" checkout --detach "$AICAFLOW_COMMIT"
make -C "$DEST" authoring-dependencies
FORGE="$DEST/dependencies/AICAforge"
if [ "$(git -C "$FORGE" rev-parse HEAD)" != "$AICAFORGE_COMMIT" ]; then
    git -C "$FORGE" fetch origin "$AICAFORGE_COMMIT"
    git -C "$FORGE" checkout --detach "$AICAFORGE_COMMIT"
    make -C "$FORGE" dependencies
fi
