#
# Copyright (c) Contributors to the Open 3D Engine Project.
# For complete copyright and license terms please see the LICENSE at the root of this distribution.
#
# SPDX-License-Identifier: Apache-2.0 OR MIT
#

if(TARGET 3rdParty::GaclShuffle)
    set(GaclShuffle_FOUND TRUE)
    return()
endif()

set(_gacl_candidates)
set(_zstd15_candidates)
if(DEFINED LY_PACKAGE_UNPACK_LOCATION AND NOT LY_PACKAGE_UNPACK_LOCATION STREQUAL "" AND NOT LY_PACKAGE_UNPACK_LOCATION MATCHES "^@")
    list(APPEND _gacl_candidates "${LY_PACKAGE_UNPACK_LOCATION}/gacl-src")
    list(APPEND _zstd15_candidates "${LY_PACKAGE_UNPACK_LOCATION}/zstd-1.5.7")
endif()
if(DEFINED LY_3RDPARTY_PATH AND NOT LY_3RDPARTY_PATH STREQUAL "")
    list(APPEND _gacl_candidates "${LY_3RDPARTY_PATH}/packages/gacl-src")
    list(APPEND _zstd15_candidates "${LY_3RDPARTY_PATH}/packages/zstd-1.5.7")
endif()
list(APPEND _gacl_candidates "D:/Dev/O3DE/o3de-packages/packages/gacl-src")
list(APPEND _zstd15_candidates "D:/Dev/O3DE/o3de-packages/packages/zstd-1.5.7")

set(GaclShuffle_FOUND FALSE)
if(NOT WIN32)
    return()
endif()

set(GACL_SRC_DIR "")
foreach(_cand IN LISTS _gacl_candidates)
    if(EXISTS "${_cand}/Api/includes/shuffle.h")
        set(GACL_SRC_DIR "${_cand}")
        break()
    endif()
endforeach()

set(GACL_ZSTD15_DIR "")
foreach(_cand IN LISTS _zstd15_candidates)
    if(EXISTS "${_cand}/lib/zstd.h")
        set(GACL_ZSTD15_DIR "${_cand}")
        break()
    endif()
endforeach()

if(GACL_SRC_DIR STREQUAL "" OR GACL_ZSTD15_DIR STREQUAL "")
    return()
endif()

add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/GaclShuffleBridge" "${CMAKE_BINARY_DIR}/GaclShuffleBridge")
set(GaclShuffle_FOUND TRUE)
