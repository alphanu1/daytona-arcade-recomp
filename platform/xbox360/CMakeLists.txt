cmake_minimum_required(VERSION 3.25)
# The Xbox 360 build: a separate cross-build with xsdk's toolchain
# (scripts/build_xbox360.py configures it). Like platform/vita, it compiles
# the main tree's runtime and the game code the host generated from your ROM
# set; nothing here runs on the PC but the shader compiler.
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
    set(DAYTONA_XSDK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../extern/xsdk" CACHE PATH "xsdk checkout")
    set(CMAKE_TOOLCHAIN_FILE "${DAYTONA_XSDK_DIR}/cmake/xsdk.cmake" CACHE FILEPATH "xsdk toolchain")
endif()
project(daytona_xbox360 LANGUAGES C CXX)
if(NOT XSDK)
    message(FATAL_ERROR "This directory needs xsdk's toolchain file (cmake/xsdk.cmake), not a desktop compiler: "
            "python3 scripts/build_xbox360.py")
endif()
get_filename_component(DAYTONA_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(CMAKE_C_STANDARD 17)
set(CMAKE_C_EXTENSIONS ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()
# No -ffast-math and no contraction, as every build (rules.md): exact rounding is the point.
add_compile_options(-Wall -Wextra -fno-fast-math -ffp-contract=off -ffunction-sections -fdata-sections)

option(DAYTONA_X360_COMPILE_CHECK "Compile the runtime and the frontend without ROM-derived code; makes no .xex" OFF)
option(DAYTONA_X360_FAST_PATHS "Shared runtime fast paths (M2_FAST_BUS/TGP/CPU/GEO), as the Vita's" ON)
option(DAYTONA_X360_RENDER_OPT "Exact tile/layer caching and the optimized CPU rasterizer (M2_VITA_RENDER_OPT)" ON)
set(DAYTONA_GEN_ROOT "${DAYTONA_ROOT}/build/gen" CACHE PATH "Host-generated i960, TGP and 68000 C++ root")
set(DAYTONA_X360_ROMSET "daytona93" CACHE STRING "The ROM set the game code was generated from: daytona93 or daytona")
set_property(CACHE DAYTONA_X360_ROMSET PROPERTY STRINGS daytona93 daytona)
if(NOT DAYTONA_X360_ROMSET MATCHES "^(daytona93|daytona)$")
    message(FATAL_ERROR "Unsupported ROM set ${DAYTONA_X360_ROMSET}")
endif()
# Title IDs of our own, so each set's XAM saves and Aurora entry are apart (xsdk docs/GUIDE.md, "Saves, the
# user and XAM's dialogs"); 0x4459 is "DY".
if(DAYTONA_X360_ROMSET STREQUAL "daytona93")
    set(DAYTONA_X360_TITLE_ID 0x44590093)
    set(DAYTONA_X360_NAME "Daytona USA")
else()
    set(DAYTONA_X360_TITLE_ID 0x44590094)
    set(DAYTONA_X360_NAME "Daytona USA Rev. A")
endif()
set(DAYTONA_X360_VERSION "1.0.0.0" CACHE STRING "The .xex's version")
if(NOT DAYTONA_X360_COMPILE_CHECK)
    foreach(path ${DAYTONA_X360_ROMSET}/gen_table.cpp ${DAYTONA_X360_ROMSET}_tgp/tgp_gen.cpp
                 ${DAYTONA_X360_ROMSET}_snd/snd_gen.cpp)
        if(NOT EXISTS "${DAYTONA_GEN_ROOT}/${path}")
            message(FATAL_ERROR "Missing ${DAYTONA_GEN_ROOT}/${path}. Run scripts/recompile.py with the HOST "
                    "compiler first; no game code ships in the repository.")
        endif()
    endforeach()
endif()

set(SOFTFLOAT_DIR "${DAYTONA_ROOT}/extern/softfloat")
set(YMFM_DIR "${DAYTONA_ROOT}/extern/ymfm/src")
foreach(path "${SOFTFLOAT_DIR}/source/softfloat_state.c" "${YMFM_DIR}/ymfm_opn.cpp")
    if(NOT EXISTS "${path}")
        message(FATAL_ERROR "Missing dependency ${path}. Run python3 scripts/setup.py --no-build on the host first.")
    endif()
endforeach()
# SoftFloat's portable platform (32-bit PowerPC has no __int128), big-endian: no LITTLEENDIAN, as the desktop's
# CMakeLists.txt leaves it out on big-endian hosts too. The board runs on one thread at a time (the sound board's
# 68000 code uses no SoftFloat), so its globals need no thread-local storage.
include("${DAYTONA_ROOT}/cmake/softfloat_sources.cmake")
add_library(x360_softfloat STATIC ${SOFTFLOAT_SOURCES})
target_include_directories(x360_softfloat PUBLIC "${SOFTFLOAT_DIR}/source/include"
    PRIVATE "${DAYTONA_ROOT}/cmake/softfloat-portable" "${SOFTFLOAT_DIR}/source/8086-SSE")
target_compile_definitions(x360_softfloat PUBLIC SOFTFLOAT_FAST_INT64 THREAD_LOCAL=
    PRIVATE SOFTFLOAT_ROUND_ODD SOFTFLOAT_FAST_DIV32TO16 SOFTFLOAT_FAST_DIV64TO32)
target_compile_options(x360_softfloat PRIVATE -w)

add_library(x360_i960 STATIC
    "${DAYTONA_ROOT}/src/i960/isa.cpp" "${DAYTONA_ROOT}/src/i960/decode.cpp"
    "${DAYTONA_ROOT}/src/i960/reach.cpp" "${DAYTONA_ROOT}/src/i960/fp.cpp")
target_include_directories(x360_i960 PUBLIC "${DAYTONA_ROOT}/src")
target_link_libraries(x360_i960 PUBLIC x360_softfloat)
add_library(x360_trace STATIC "${DAYTONA_ROOT}/src/trace/trace.cpp")
target_include_directories(x360_trace PUBLIC "${DAYTONA_ROOT}/src")
add_library(x360_ymfm STATIC "${YMFM_DIR}/ymfm_opn.cpp" "${YMFM_DIR}/ymfm_adpcm.cpp" "${YMFM_DIR}/ymfm_ssg.cpp")
target_include_directories(x360_ymfm SYSTEM PUBLIC "${YMFM_DIR}")
target_compile_options(x360_ymfm PRIVATE -w)

# The desktop's native runtime, unchanged (src/runtime/byte_order.h makes it big-endian safe; the test
# endian_parity checks it). ZIP ROM sets only: 7z's solid archives need too much memory beside the game.
set(RUNTIME_FILES enhance cpu tgp m2_tgp_board geo raster raster_pool video m2_board game_loop zip rom_import archive
    m2_replay_bus lockstep snd_cpu multipcm sound_board native_sample_mixer native_sound_sequencer
    native_sound_engine comm_board)
set(RUNTIME_SOURCES)
foreach(name IN LISTS RUNTIME_FILES)
    list(APPEND RUNTIME_SOURCES "${DAYTONA_ROOT}/src/runtime/${name}.cpp")
endforeach()
add_library(x360_runtime STATIC ${RUNTIME_SOURCES})
target_compile_options(x360_runtime PRIVATE -fno-math-errno -Wno-unused-parameter -Wno-sign-compare
    -Wno-unused-but-set-variable -Wno-attributes)
target_include_directories(x360_runtime PUBLIC "${DAYTONA_ROOT}/src")
target_link_libraries(x360_runtime PUBLIC x360_trace x360_i960 x360_ymfm)
target_compile_definitions(x360_runtime PUBLIC M2_ROMSET="${DAYTONA_X360_ROMSET}"
    # The generated code's direct work-RAM accesses (scripts/build_xbox360.py --fast-inaccuracy), as the Vita's;
    # it runs code that wasn't rewritten unchanged. PUBLIC: generated code and runtime share the layouts.
    M2_FAST_GEN=1
    # The 3D layer in bands on several hardware threads (main.cpp: Video::set_raster_threads).
    M2_RASTER_THREADS=1)
if(DAYTONA_X360_FAST_PATHS)
    target_compile_definitions(x360_runtime PUBLIC M2_FAST_BUS=1 M2_FAST_TGP=1 M2_FAST_CPU=1 M2_FAST_GEO=1)
endif()
if(DAYTONA_X360_RENDER_OPT)
    target_compile_definitions(x360_runtime PUBLIC M2_VITA_RENDER_OPT=1) # changes Video/Raster layouts: PUBLIC
endif()

# The frontend: the C++ main loop, the display in C, and the GPU renderer (gpu/: the frame, ROM-free and
# host-tested, then its xsdk side).
set(FRONTEND_SOURCES main.cpp video_xenos.c gpu/model2_frame.cpp gpu/model2_xenos.cpp gpu/system24_frame.cpp
    gpu/system24_xenos.cpp)
set(FRONTEND_SHADERS shaders/blit.vert shaders/blit.frag shaders/layer.frag shaders/model2.vert
    shaders/model2_flat.frag shaders/model2_flat_checker.frag shaders/model2_model.frag shaders/model2_alpha.frag
    shaders/model2_checker.frag shaders/system24.frag)
set(FRONTEND_INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}" "${DAYTONA_ROOT}/platform/vita")
if(DAYTONA_X360_COMPILE_CHECK)
    add_library(daytona_x360_frontend OBJECT ${FRONTEND_SOURCES})
    target_include_directories(daytona_x360_frontend PRIVATE ${FRONTEND_INCLUDES})
    target_link_libraries(daytona_x360_frontend PRIVATE x360_runtime)
    xsdk_add_shaders(daytona_x360_frontend ${FRONTEND_SHADERS})
    # The shaders' header is named after the target.
    target_compile_definitions(daytona_x360_frontend PRIVATE DAYTONA_SHADERS_HEADER="daytona_x360_frontend_shaders.h")
    message(STATUS "ROM-free COMPILE CHECK only: no linked game or .xex will be produced")
else()
    file(GLOB GEN_SOURCES CONFIGURE_DEPENDS "${DAYTONA_GEN_ROOT}/${DAYTONA_X360_ROMSET}/*.cpp")
    list(APPEND GEN_SOURCES "${DAYTONA_GEN_ROOT}/${DAYTONA_X360_ROMSET}_tgp/tgp_gen.cpp"
         "${DAYTONA_GEN_ROOT}/${DAYTONA_X360_ROMSET}_snd/snd_gen.cpp")
    set_source_files_properties(${GEN_SOURCES} PROPERTIES COMPILE_OPTIONS
        "-Wno-unused-label;-Wno-unused-parameter;-Wno-unused-variable;-Wno-unused-but-set-variable")
    # "default": the .xex the dashboard and Aurora start from a folder.
    add_executable(default ${FRONTEND_SOURCES} ${GEN_SOURCES})
    target_include_directories(default PRIVATE ${FRONTEND_INCLUDES})
    target_link_libraries(default PRIVATE x360_runtime)
    target_link_options(default PRIVATE -Wl,--gc-sections)
    xsdk_add_shaders(default ${FRONTEND_SHADERS})
    target_compile_definitions(default PRIVATE DAYTONA_SHADERS_HEADER="default_shaders.h")
    xsdk_add_xex(default TITLE_ID ${DAYTONA_X360_TITLE_ID} NAME "${DAYTONA_X360_NAME}" VERSION ${DAYTONA_X360_VERSION})
endif()
