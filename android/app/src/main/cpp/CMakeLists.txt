cmake_minimum_required(VERSION 3.22.1)
project(fmspc_android LANGUAGES C CXX)

# Resolve FMSPC repository root from android/app/src/main/cpp
get_filename_component(FMSPC_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../../.." ABSOLUTE)

set(MDXMINI_DIR "${FMSPC_ROOT}/third_party/mdxmini/src" CACHE PATH "Path to mdxmini/src directory")

if(NOT EXISTS "${MDXMINI_DIR}/mdxmini.c")
    message(FATAL_ERROR
        "mdxmini sources not found at: ${MDXMINI_DIR}\n"
        "Please ensure third_party/mdxmini/src exists "
        "or pass -DMDXMINI_DIR=/path/to/mdxmini/src."
    )
endif()

set(MDXMINI_C_SOURCES
    "${MDXMINI_DIR}/mdxmini.c"
    "${MDXMINI_DIR}/mdx2151.c"
    "${MDXMINI_DIR}/mdxmml_ym2151.c"
    "${MDXMINI_DIR}/pdxfile.c"
    "${MDXMINI_DIR}/mdxfile.c"
    "${MDXMINI_DIR}/pcm8.c"
    "${MDXMINI_DIR}/ym2151.c"
    "${FMSPC_ROOT}/player/mdx_mem.c"
)

set(FMSPC_CPP_SOURCES
    "${FMSPC_ROOT}/src/opm_fit.cpp"
    "${FMSPC_ROOT}/third_party/ymfm/ymfm_opm.cpp"
    "${FMSPC_ROOT}/src/spc.cpp"
    "${FMSPC_ROOT}/src/timbre.cpp"
    "${FMSPC_ROOT}/src/hit.cpp"
    "${FMSPC_ROOT}/src/mdx.cpp"
    "${FMSPC_ROOT}/src/pcm.cpp"
    "${FMSPC_ROOT}/third_party/gme/Snes_Spc.cpp"
    "${FMSPC_ROOT}/third_party/gme/Spc_Cpu.cpp"
    "${FMSPC_ROOT}/third_party/gme/Spc_Dsp.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/android_bridge.cpp"
)

add_library(fmspc_android SHARED
    ${MDXMINI_C_SOURCES}
    ${FMSPC_CPP_SOURCES}
)

target_include_directories(fmspc_android PRIVATE
    "${FMSPC_ROOT}/third_party/ymfm"
    "${FMSPC_ROOT}/src"
    "${FMSPC_ROOT}/player"
    "${FMSPC_ROOT}/third_party/gme"
    "${MDXMINI_DIR}"
)

target_compile_definitions(fmspc_android PRIVATE
    BLARGG_LITTLE_ENDIAN
)

set_source_files_properties(${MDXMINI_C_SOURCES} PROPERTIES
    COMPILE_OPTIONS "-std=gnu11;-O2;-Wno-implicit-function-declaration;-Wno-int-conversion"
)

set_source_files_properties(${FMSPC_CPP_SOURCES} PROPERTIES
    COMPILE_OPTIONS "-std=c++17;-O3;-DNDEBUG;-fwrapv"
)

find_library(log-lib log)

target_link_libraries(fmspc_android
    ${log-lib}
    m
)
