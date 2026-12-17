#
# Copyright (c) Contributors to the Open 3D Engine Project.
# For complete copyright and license terms please see the LICENSE at the root of this distribution.
#
# SPDX-License-Identifier: Apache-2.0 OR MIT
#

if(TARGET 3rdParty::DirectStorage)
    set(DirectStorage_FOUND TRUE)
    return()
endif()

set(_ds_candidates)
if(DEFINED LY_PACKAGE_UNPACK_LOCATION AND NOT LY_PACKAGE_UNPACK_LOCATION STREQUAL "" AND NOT LY_PACKAGE_UNPACK_LOCATION MATCHES "^@")
    list(APPEND _ds_candidates "${LY_PACKAGE_UNPACK_LOCATION}/directstorage-1.4.0-windows")
endif()
if(DEFINED LY_3RDPARTY_PATH AND NOT LY_3RDPARTY_PATH STREQUAL "")
    list(APPEND _ds_candidates "${LY_3RDPARTY_PATH}/packages/directstorage-1.4.0-windows")
endif()
list(APPEND _ds_candidates "D:/Dev/O3DE/o3de-packages/packages/directstorage-1.4.0-windows")

set(DirectStorage_FOUND FALSE)
foreach(_ds_dir IN LISTS _ds_candidates)
    if(EXISTS "${_ds_dir}/FindDirectStorage.cmake")
        include("${_ds_dir}/FindDirectStorage.cmake")
        if(DirectStorage_FOUND)
            break()
        endif()
    endif()
endforeach()
