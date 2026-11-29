# The runtime and its ROM-free tests built for 32-bit big-endian PowerPC Linux
# (Debian/Ubuntu's powerpc-linux-gnu cross compiler) and run under qemu-ppc:
# the Xbox 360's byte order on a PC. platform/xbox360/README.md, "Big-endian
# tests". Not the console's toolchain: that is xsdk's (cmake/xsdk.cmake).
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR powerpc)
set(CMAKE_C_COMPILER powerpc-linux-gnu-gcc)
set(CMAKE_CXX_COMPILER powerpc-linux-gnu-g++)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
# Static, so qemu-ppc runs the tests without a PowerPC sysroot.
set(CMAKE_EXE_LINKER_FLAGS_INIT "-static")
set(CMAKE_CROSSCOMPILING_EMULATOR qemu-ppc-static)
# 64-bit atomics (test_fp's counters) are library calls on 32-bit PowerPC Linux.
set(CMAKE_C_STANDARD_LIBRARIES "-latomic")
set(CMAKE_CXX_STANDARD_LIBRARIES "-latomic")
