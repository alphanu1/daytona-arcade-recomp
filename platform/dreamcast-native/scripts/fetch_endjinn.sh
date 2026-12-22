#!/usr/bin/env sh
# Fetch enDjinn (Dreamcast game framework on KOS: base_link.mk, environ.sh, the deferred render queue) at the
# pinned commit into extern/endjinn (git-ignored). MIT. platform/dreamcast-native's Makefile and recipes/build_assets.sh
# use this checkout when ENDJINN_ROOT is unset; an explicit ENDJINN_ROOT still wins.
# 92535e3 is origin main, 22 December 2026: the merge of enDjinn #61 (the debug menu's combo L+R+Down+X+Y, so
# PixelFX's L+R+Up+Y stays free), on f04eac3's splash screen (enj_splash, NATIVE_SPLASH) and its AICAflow add-on.
# 725f8b1 (28 October 2026) was the pin before.
set -eu
ENDJINN_COMMIT=92535e3ba0799a777832137bd84d6fdafb453246
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/../../.." && pwd -P)"
DEST="$ROOT/extern/endjinn"
[ -d "$DEST/.git" ] || git clone https://github.com/dfchil/enDjinn.git "$DEST"
git -C "$DEST" fetch origin 2>/dev/null || true
git -C "$DEST" checkout --detach "$ENDJINN_COMMIT"
