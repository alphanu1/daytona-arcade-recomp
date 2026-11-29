/* SoftFloat 3e platform header for compilers without GCC's extensions
 * (MSVC, clang-cl). SoftFloat's build/Linux-x86_64-GCC/platform.h turns on
 * __int128, __builtin_clz and GNU inline rules through opts-GCC.h; MSVC
 * rejects them. Here SoftFloat uses its portable C paths instead: no
 * INLINE_LEVEL (the primitives are ordinary functions), no builtins, no
 * 128-bit integer type. Results are identical; only speed differs.
 * Selected in CMakeLists.txt. */

/* Little-endian unless the compiler says otherwise (the Xbox 360's PowerPC);
 * CMakeLists.txt passes LITTLEENDIAN=1 to little-endian builds as well. */
#if !defined(LITTLEENDIAN) && !(defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)
#define LITTLEENDIAN 1
#endif
#define INLINE static inline
