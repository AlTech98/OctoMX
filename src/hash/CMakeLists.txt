# SPDX-License-Identifier: GPL-3.0-or-later
# mxhash: MD4/eD2k/AICH/SHA/Tiger-tree/BT piece hashing + magnet/ed2k links. Qt Core only.
add_library(mxhash STATIC
    mxhash/hasher.h
    mxhash/ed2k.h
    mxhash/aich.h
    mxhash/tiger_tree.h
    mxhash/bt_pieces.h
    mxhash/multi_hasher.h
    mxhash/encoding.h
    mxhash/links.h
    md4.cpp
    tiger.cpp
    ed2k.cpp
    aich.cpp
    tiger_tree.cpp
    bt_pieces.cpp
    multi_hasher.cpp
    encoding.cpp
    links.cpp
    mxhash/blake3.h
    blake3.cpp
    blake3/blake3.c
    blake3/blake3_dispatch.c
    blake3/blake3_portable.c
)
# [ed3k-1] BLAKE3: the portable C code only, the same on every platform
target_compile_definitions(mxhash PRIVATE BLAKE3_NO_SSE2 BLAKE3_NO_SSE41 BLAKE3_NO_AVX2 BLAKE3_NO_AVX512
                                          BLAKE3_USE_NEON=0)
# [ed3k-pkg] The upstream files stay unmodified. Outside x86 (macOS arm64) the portable build leaves two
# things unused, and -Wall warns (an error with MX_WERROR):
# - blake3.c: num_cvs is only read by an assert (gone with NDEBUG) when MAX_SIMD_DEGREE is 1;
# - blake3_dispatch.c: get_cpu_features() is only called on x86.
# x86 (Linux, Windows, macOS x86_64) uses both and gives no warning.
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    set_source_files_properties(blake3/blake3.c blake3/blake3_dispatch.c
        PROPERTIES COMPILE_OPTIONS "-Wno-unused-variable;-Wno-unused-function")
endif()
target_include_directories(mxhash PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(mxhash PUBLIC mxapi Qt6::Core)
