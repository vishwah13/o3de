#
# Copyright (c) Contributors to the Open 3D Engine Project.
# For complete copyright and license terms please see the LICENSE at the root of this distribution.
#
# SPDX-License-Identifier: Apache-2.0 OR MIT
#
#

set(LY_BUILD_DEPENDENCIES)
set(LY_COMPILE_DEFINITIONS)

find_package(DirectStorage QUIET)
if(DirectStorage_FOUND)
    list(APPEND LY_BUILD_DEPENDENCIES
        PRIVATE
            3rdParty::DirectStorage
    )
    list(APPEND LY_COMPILE_DEFINITIONS
        PRIVATE
            AZ_DX12_USE_DIRECTSTORAGE=1
    )
endif()

find_package(GaclShuffle QUIET)
if(GaclShuffle_FOUND)
    list(APPEND LY_BUILD_DEPENDENCIES
        PRIVATE
            3rdParty::GaclShuffle
    )
    list(APPEND LY_COMPILE_DEFINITIONS
        PRIVATE
            AZ_USE_GACL_SHUFFLE=1
    )
endif()

