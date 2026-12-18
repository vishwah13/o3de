/*
 * Copyright (c) Contributors to the Open 3D Engine Project.
 * For complete copyright and license terms please see the LICENSE at the root of this distribution.
 *
 * SPDX-License-Identifier: Apache-2.0 OR MIT
 *
 */
#pragma once

#include <cstddef>
#include <cstdint>

#if defined(_WIN32)
#if defined(GACL_SHUFFLE_API_EXPORTS)
#define GACL_SHUFFLE_API __declspec(dllexport)
#else
#define GACL_SHUFFLE_API __declspec(dllimport)
#endif
#else
#define GACL_SHUFFLE_API
#endif

extern "C"
{
    //! Shuffles and Zstd-compresses a tightly packed BCn texture strip using GACL DirectStorage 1.4 GA transforms.
    //! Returns true only when compression succeeded and shrunk the data below srcSize.
    //! outRhiGaclTransformType maps to RHI::StreamingImageGaclTransformType (0=None, 1=BC1, 2=BC3, 3=BC4, 4=BC5, 5=BC7).
    GACL_SHUFFLE_API bool GaclShuffle_CompressBCn(
        const uint8_t* srcData,
        size_t srcSize,
        uint32_t dxgiFormat,
        int zstdLevel,
        uint8_t* dstData,
        size_t dstCapacity,
        size_t* outCompressedSize,
        uint8_t* outRhiGaclTransformType);

    //! Reverses a GACL BCn shuffle transform (BC1/3/4/5/7) on an already Zstd-decompressed buffer.
    GACL_SHUFFLE_API bool GaclShuffle_UnshuffleBCn(
        const uint8_t* shuffledData,
        size_t shuffledSize,
        uint8_t rhiGaclTransformType,
        uint8_t* dstData,
        size_t dstSize);
}
