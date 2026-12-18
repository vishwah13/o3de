#
# Copyright (c) Contributors to the Open 3D Engine Project.
# For complete copyright and license terms please see the LICENSE at the root of this distribution.
#
# SPDX-License-Identifier: Apache-2.0 OR MIT
#

get_directory_property(_gacl_dir_opts COMPILE_OPTIONS)
if(_gacl_dir_opts)
    string(REPLACE "/we4777" "" _gacl_dir_opts "${_gacl_dir_opts}")
    string(REPLACE "-we4777" "" _gacl_dir_opts "${_gacl_dir_opts}")
    set_directory_properties(PROPERTIES COMPILE_OPTIONS "${_gacl_dir_opts}")
endif()
string(REPLACE "/we4777" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
string(REPLACE "/we4777" "" CMAKE_C_FLAGS "${CMAKE_C_FLAGS}")

file(GLOB _zstd15_common CONFIGURE_DEPENDS "${GACL_ZSTD15_DIR}/lib/common/*.c")
file(GLOB _zstd15_compress CONFIGURE_DEPENDS "${GACL_ZSTD15_DIR}/lib/compress/*.c")
file(GLOB _zstd15_decompress CONFIGURE_DEPENDS "${GACL_ZSTD15_DIR}/lib/decompress/*.c")

add_library(GaclShuffle SHARED
    "${CMAKE_CURRENT_LIST_DIR}/GaclShuffleApi.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/GaclShuffleApi.h"
    "${GACL_SRC_DIR}/Helpers/FileUtility.cpp"
    "${GACL_SRC_DIR}/Helpers/FormatHelper.cpp"
    "${GACL_SRC_DIR}/Helpers/Utility.cpp"
    "${GACL_SRC_DIR}/Lib/shuffle/bc1.cpp"
    "${GACL_SRC_DIR}/Lib/shuffle/bc3.cpp"
    "${GACL_SRC_DIR}/Lib/shuffle/bc4.cpp"
    "${GACL_SRC_DIR}/Lib/shuffle/bc5.cpp"
    "${GACL_SRC_DIR}/Lib/shuffle/bc7.cpp"
    "${GACL_SRC_DIR}/Lib/shuffle/bc7modejoin.cpp"
    "${GACL_SRC_DIR}/Lib/shuffle/bc7modejoinlayout.cpp"
    "${GACL_SRC_DIR}/Lib/shuffle/bc7modejoinreverse.cpp"
    "${GACL_SRC_DIR}/Lib/shuffle/bc7modesplit.cpp"
    "${GACL_SRC_DIR}/Lib/shuffle/bcnex.cpp"
    "${GACL_SRC_DIR}/Lib/shuffle/shuffle.cpp"
    "${GACL_SRC_DIR}/Lib/shuffle/streamheader.cpp"
    ${_zstd15_common}
    ${_zstd15_compress}
    ${_zstd15_decompress}
)

target_compile_features(GaclShuffle PUBLIC cxx_std_17)
target_include_directories(GaclShuffle
    PUBLIC
        "${CMAKE_CURRENT_LIST_DIR}"
    PRIVATE
        "${GACL_SRC_DIR}/Api/includes"
        "${GACL_SRC_DIR}/Lib"
        "${GACL_SRC_DIR}/Helpers"
        "${GACL_ZSTD15_DIR}/lib"
        "${GACL_ZSTD15_DIR}/lib/common"
        "${GACL_ZSTD15_DIR}/lib/compress"
        "${GACL_ZSTD15_DIR}/lib/decompress"
)
target_compile_definitions(GaclShuffle PRIVATE
    GACL_SHUFFLE_API_EXPORTS=1
    UNICODE
    _UNICODE
    ZSTD_STATIC_LINKING_ONLY=1
    ZSTD_DISABLE_ASM=1
    GACL_SPLIT_SECTION_LAYOUT=0
    GACL_SPLIT_SECTION_REMAP=0
    GACL_SPLIT_SECTION_TRANSPOSE=0
    GACL_SPLIT_ROTATE_ALL_MODES=0
)
target_compile_options(GaclShuffle PRIVATE
    $<$<AND:$<CXX_COMPILER_ID:MSVC>,$<COMPILE_LANGUAGE:CXX>>:/U_HAS_EXCEPTIONS /D_HAS_EXCEPTIONS=1 /EHsc /W0 /WX- /wd4777 /sdl->
    $<$<AND:$<C_COMPILER_ID:MSVC>,$<COMPILE_LANGUAGE:C>>:/W0 /WX- /sdl->
)
set_target_properties(GaclShuffle PROPERTIES
    FOLDER "3rdParty"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/$<CONFIG>"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/$<CONFIG>"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib/$<CONFIG>"
)
add_library(3rdParty::GaclShuffle ALIAS GaclShuffle)
