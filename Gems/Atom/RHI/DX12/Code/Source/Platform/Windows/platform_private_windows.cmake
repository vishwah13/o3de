#
# Copyright (c) Contributors to the Open 3D Engine Project.
# For complete copyright and license terms please see the LICENSE at the root of this distribution.
#
# SPDX-License-Identifier: Apache-2.0 OR MIT
#
#

find_package(DirectStorage QUIET)

set(LY_BUILD_DEPENDENCIES
    PRIVATE
        d3d12
        dxgi
        dxguid
        version.lib
)

if(DirectStorage_FOUND)
    list(APPEND LY_BUILD_DEPENDENCIES
        PUBLIC
            3rdParty::DirectStorage
    )
    set(LY_COMPILE_DEFINITIONS
        PUBLIC
            AZ_DX12_USE_DIRECTSTORAGE=1
    )
endif()
