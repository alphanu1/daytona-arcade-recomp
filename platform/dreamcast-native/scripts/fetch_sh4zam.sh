#!/usr/bin/env sh
# Fetch SH4ZAM (SH4 math library) at the pinned commit into extern/sh4zam (git-ignored) and build its static
# library there with KOS's toolchain (environ.sh; extern/sh4zam/lib/libsh4zam.a), so the build does not depend on the copy installed in KOS's addons.
# master 1565dfd (v0.11.0-40, 20 December 2026): shz_memset8 is inline code since v0.11.0, so the fills share one
# out-of-line copy (code/nm_mem.c nm_set8_); the inline SH4 routines assert FPSCR.PR/SZ on entry unless NDEBUG, which
# include/nm_mem.h takes out (NATIVE_SHZ_FPSCR_ASSERT=1 keeps them); shz_memmove exists now and takes nm_memmove's
# backward overlaps; shz_memcpy/shz_memset pick size-optimised paths in -Os units (not called here: the dispatcher
# uses the sized forms). Its copies are inline code now, which changed GCC's inlining: nm_race_movement_step,
# nm_player_active_step and nm_pose_compose are noinline, the shape config/hot_layout*.tsv was fitted to.
# v0.10.0 (70dbb17): the apply_* matrix names are deprecated (rotate_*, add_translation, scale_3x3), the vector and
# quaternion magnitude forms check for zero (the *_fsrra forms are the unchecked ones), shz_memcpy sends short or
# source-misaligned copies to the C library, and the SH4 dot products use scalar FPU code unless SHZ_SH4_DOT_FIPR
# is defined (platform/dreamcast-native/local.cfg.mk defines it: the renderer's bounds and face checks mirror FIPR).
# v0.9.0 (0fd3a1e) was the release the renderer was written and measured with.
set -eu
SH4ZAM_COMMIT=1565dfdeee62c1999898acccf22dd95545ce77bc
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/../../.." && pwd -P)"
DEST="$ROOT/extern/sh4zam"
[ -d "$DEST/.git" ] || git clone https://github.com/gyrovorbis/sh4zam.git "$DEST"
git -C "$DEST" fetch --depth 1 origin "$SH4ZAM_COMMIT" 2>/dev/null || true
git -C "$DEST" checkout --detach "$SH4ZAM_COMMIT"
# kos-cmake comes with KOS's environment: sourced here when it is not on PATH yet.
if ! command -v kos-cmake >/dev/null 2>&1; then
  KOS_ENV="${KOS_BASE:-/opt/toolchains/dc/kos}/environ.sh"
  [ -r "$KOS_ENV" ] || { echo "fetch_sh4zam.sh: kos-cmake not on PATH and no $KOS_ENV (KallistiOS)" >&2; exit 2; }
  set +u; . "$KOS_ENV"; set -u
fi
kos-cmake -S "$DEST" -B "$DEST/build" -DSHZ_ENABLE_TESTS=off -DSHZ_SAVE_TEMPS=off >/dev/null
cmake --build "$DEST/build" --target sh4zam
mkdir -p "$DEST/lib"
cp "$DEST/build/libsh4zam.a" "$DEST/lib/libsh4zam.a"
