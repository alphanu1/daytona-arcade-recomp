# Xbox 360 target dependency record

The root [THIRD_PARTY.md](../../THIRD_PARTY.md) remains authoritative for
SoftFloat, ymfm and the shared runtime. This target uses those same pinned
sources fetched by `scripts/setup.py`, without copying or modifying them.
No third-party source is vendored by the port.

## xsdk

Upstream: https://github.com/xenosworks/xsdk, commit
`9e6de98f6b5d737bce0fecd2864edae94bdd2637` (MIT, copyright 2026 Mena).
Fetched by `scripts/setup_xsdk.py` into git-ignored `extern/xsdk` and built
there unmodified: `libxsdk.a` is linked into `default.xex`; its CMake toolchain
file, `xsdk_add_shaders` and `xsdk_add_xex` build it. A few of xsdk's files carry
BSD-3-Clause code from libxenon and Xenia; its `THIRD_PARTY_NOTICES.md` has
their notices and what a game built with it ships, and both that file and
xsdk's `LICENSE` go into each package's `licenses/`.

The toolchain (GCC 15.3.0, binutils 2.47, newlib 4.6.0.20260123 for
`powerpc-xsdk-elf`) is built by xsdk's own `tools/toolchain/build.sh` from
GNU's release archives, which that script checks by SHA-256, with xsdk's
patches, which are under the licences of GCC, binutils and newlib; GCC's
runtime libraries linked into the game are under the GCC Runtime Library
Exception (xsdk's notices, "The toolchain").

## Test-only

Ubuntu's `g++-powerpc-linux-gnu` cross compiler and `qemu-user-static` build
and run the big-endian tests in CI. Neither is part of the game.
