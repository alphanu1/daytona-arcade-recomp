cmake_minimum_required(VERSION 3.20)
project(daytona_ios9 LANGUAGES C CXX)
# iOS 9.3 / armv7 (iPad 2) build of the native Daytona runtime, CPU-rendered, SDL2 frontend.
get_filename_component(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(VITA "${ROOT}/platform/vita")
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)
add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-D_LIBCPP_HAS_NO_C11_ALIGNED_ALLOC> $<$<COMPILE_LANGUAGE:CXX>:-D_LIBCPP_HAS_NO_VENDOR_AVAILABILITY_ANNOTATIONS> -O3 -fno-fast-math -ffp-contract=off -ffunction-sections -fdata-sections -w)

set(DAYTONA_GEN_ROOT "${ROOT}/build/gen" CACHE PATH "Host-generated i960/TGP/68000 C++ root")
set(DAYTONA_ROMSET "daytona" CACHE STRING "daytona93 or daytona (Revision A)")
set(DAYTONA_SDL2_PREFIX "" CACHE PATH "SDL2 built for iOS (static)")
set(DAYTONA_LIBCXX_PREFIX "" CACHE PATH "libc++/libc++abi built for armv7-apple-ios9 (static)")
foreach(p ${DAYTONA_ROMSET}/gen_table.cpp ${DAYTONA_ROMSET}_tgp/tgp_gen.cpp ${DAYTONA_ROMSET}_snd/snd_gen.cpp)
    if(NOT EXISTS "${DAYTONA_GEN_ROOT}/${p}")
        message(FATAL_ERROR "Missing ${DAYTONA_GEN_ROOT}/${p}: recompile on the host first (setup.sh)")
    endif()
endforeach()
if(DAYTONA_LIBCXX_PREFIX)  # modern libc++ headers + static runtime: iOS 9's own libc++ is C++11-era
    add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-nostdinc++> $<$<COMPILE_LANGUAGE:CXX>:-isystem${DAYTONA_LIBCXX_PREFIX}/include/c++/v1>)
    set(CXXLIBS "${DAYTONA_LIBCXX_PREFIX}/lib/libc++.a" "${DAYTONA_LIBCXX_PREFIX}/lib/libc++abi.a")
    add_link_options(-nostdlib++)
else()
    set(CXXLIBS c++)
endif()

# SoftFloat
set(SOFTFLOAT_DIR "${ROOT}/extern/softfloat")
include("${ROOT}/cmake/softfloat_sources.cmake")
add_library(sf STATIC ${SOFTFLOAT_SOURCES})
target_include_directories(sf PUBLIC "${SOFTFLOAT_DIR}/source/include"
    PRIVATE "${VITA}/softfloat" "${SOFTFLOAT_DIR}/source/8086-SSE")
target_compile_definitions(sf PUBLIC SOFTFLOAT_FAST_INT64 LITTLEENDIAN=1 THREAD_LOCAL=
    PRIVATE SOFTFLOAT_ROUND_ODD INLINE_LEVEL=5 SOFTFLOAT_FAST_DIV32TO16 SOFTFLOAT_FAST_DIV64TO32)

add_library(i960 STATIC ${ROOT}/src/i960/isa.cpp ${ROOT}/src/i960/decode.cpp ${ROOT}/src/i960/reach.cpp ${ROOT}/src/i960/fp.cpp)
target_include_directories(i960 PUBLIC ${ROOT}/src)
target_link_libraries(i960 PUBLIC sf)
add_library(trace STATIC ${ROOT}/src/trace/trace.cpp)
target_include_directories(trace PUBLIC ${ROOT}/src)
set(YMFM "${ROOT}/extern/ymfm/src")
add_library(ymfm STATIC ${YMFM}/ymfm_opn.cpp ${YMFM}/ymfm_adpcm.cpp ${YMFM}/ymfm_ssg.cpp)
target_include_directories(ymfm SYSTEM PUBLIC ${YMFM})

# Same runtime files as the Vita build, but the ORIGINAL single-threaded geo.cpp
set(RT enhance cpu tgp m2_tgp_board raster video m2_board game_loop zip rom_import archive
    m2_replay_bus lockstep snd_cpu multipcm sound_board native_sample_mixer native_sound_sequencer
    native_sound_engine comm_board geo)
set(RT_SRC)
foreach(n ${RT})
    list(APPEND RT_SRC ${ROOT}/src/runtime/${n}.cpp)
endforeach()
add_library(rt STATIC ${RT_SRC})
target_include_directories(rt PUBLIC ${ROOT}/src)
target_link_libraries(rt PUBLIC trace i960 ymfm)
target_compile_definitions(rt PUBLIC M2_ROMSET="${DAYTONA_ROMSET}" M2_FAST_GEN=1
    M2_FAST_BUS=1 M2_FAST_TGP=1 M2_FAST_CPU=1 M2_FAST_GEO=1 M2_VITA_RENDER_OPT=1)

file(GLOB GEN CONFIGURE_DEPENDS "${DAYTONA_GEN_ROOT}/${DAYTONA_ROMSET}/*.cpp")
list(APPEND GEN "${DAYTONA_GEN_ROOT}/${DAYTONA_ROMSET}_tgp/tgp_gen.cpp" "${DAYTONA_GEN_ROOT}/${DAYTONA_ROMSET}_snd/snd_gen.cpp")
set_source_files_properties(${GEN} PROPERTIES COMPILE_OPTIONS "-Wno-unused-label;-O2")

option(DAYTONA_GPU "Build the GPU (OpenGL ES 2.0) variant instead of the CPU-rendered one" OFF)
set(GPU_SRC "")
set(DAYTONA_VARIANT_SUFFIX "")
if(DAYTONA_GPU)
    set(GPU_SRC gpu_gl.cpp)
    set(DAYTONA_VARIANT_SUFFIX "gpu")
endif()
add_executable(daytona main.cpp ios_main.c fstream_inst.cpp ${ROOT}/src/app/link_socket.cpp ${GPU_SRC} ${GEN})
if(DAYTONA_GPU)
    target_compile_definitions(daytona PRIVATE DAYTONA_GPU=1 DAYTONA_GL_GPU_TIMING=0 DAYTONA_VITA_DIAGNOSTICS=0
        DAYTONA_GL_VGL_DRAW_SPEEDHACK=0)
endif()
target_include_directories(daytona PRIVATE ${VITA} ${DAYTONA_SDL2_PREFIX}/include/SDL2)
if(DAYTONA_ROMSET STREQUAL "daytona")
    set(DAYTONA_SAVE_PREFIX "")
    set(DAYTONA_TITLE "DAYTONA USA")
else()
    set(DAYTONA_SAVE_PREFIX "${DAYTONA_ROMSET}_")   # each ROM set keeps its own saves
    set(DAYTONA_TITLE "DAYTONA USA 93")
endif()
target_compile_definitions(daytona PRIVATE DAYTONA_ROM_NAME="${DAYTONA_ROMSET}.zip"
    "DAYTONA_SAVE_PREFIX=\"${DAYTONA_SAVE_PREFIX}\"" "DAYTONA_TITLE=\"${DAYTONA_TITLE}\"")
set_target_properties(daytona PROPERTIES OUTPUT_NAME ${DAYTONA_ROMSET}${DAYTONA_VARIANT_SUFFIX})
target_link_libraries(daytona PRIVATE rt ${DAYTONA_SDL2_PREFIX}/lib/libSDL2.a ${CXXLIBS}
    "-framework UIKit" "-framework Foundation" "-framework OpenGLES" "-framework QuartzCore"
    "-framework CoreGraphics" "-framework AudioToolbox" "-framework CoreAudio" "-framework CoreMotion"
    "-framework GameController" "-framework AVFoundation" "-framework CoreFoundation" "-framework Metal")
# these libsystem_platform routines are missing from this SDK's .tbd stubs; bind them at launch
target_link_options(daytona PRIVATE -Wl,-dead_strip -Wl,-ObjC -Wl,-U,_memchr -Wl,-U,_memcmp -Wl,-U,_memcpy -Wl,-U,_memmove -Wl,-U,_memset -Wl,-U,_memset_pattern4 -Wl,-U,_memset_pattern8 -Wl,-U,_memset_pattern16 -Wl,-U,_strchr -Wl,-U,_strcmp -Wl,-U,_strncmp)
