/*
 * Copyright (c) Contributors to the Open 3D Engine Project.
 * For complete copyright and license terms please see the LICENSE at the root of this distribution.
 *
 * SPDX-License-Identifier: Apache-2.0 OR MIT
 *
 */

#include "GaclShuffleApi.h"

#include <dxgiformat.h>
#include <gacl.h>
#include <shuffle.h>
#include <shuffle/bcnex.h>
#include <shuffle/bc7.h>

#include <cstring>
#include <vector>

namespace
{
    uint8_t MapGaclTransformToRhi(GACL_SHUFFLE_TRANSFORM transform)
    {
        switch (transform)
        {
        case GACL_SHUFFLE_TRANSFORM_ZSTD_BC1_224:
            return 1; // RHI::StreamingImageGaclTransformType::BC1
        case GACL_SHUFFLE_TRANSFORM_ZSTD_BC3_116224:
            return 2; // RHI::StreamingImageGaclTransformType::BC3
        case GACL_SHUFFLE_TRANSFORM_ZSTD_BC4_116:
            return 3; // RHI::StreamingImageGaclTransformType::BC4
        case GACL_SHUFFLE_TRANSFORM_ZSTD_BC5_116116:
            return 4; // RHI::StreamingImageGaclTransformType::BC5
        case GACL_SHUFFLE_TRANSFORM_ZSTD_BC7_SPLIT:
            return 5; // RHI::StreamingImageGaclTransformType::BC7
        default:
            return 0; // RHI::StreamingImageGaclTransformType::None
        }
    }
} // namespace

extern "C"
{
    GACL_SHUFFLE_API bool GaclShuffle_CompressBCn(
        const uint8_t* srcData,
        size_t srcSize,
        uint32_t dxgiFormat,
        int zstdLevel,
        uint8_t* dstData,
        size_t dstCapacity,
        size_t* outCompressedSize,
        uint8_t* outRhiGaclTransformType)
    {
        if (!srcData || !dstData || !outCompressedSize || !outRhiGaclTransformType || srcSize == 0 || dstCapacity < srcSize)
        {
            return false;
        }

        *outCompressedSize = 0;
        *outRhiGaclTransformType = 0;

        SHUFFLE_COMPRESS_PARAMETERS params = {};
        params.Format = static_cast<DXGI_FORMAT>(dxgiFormat);
        params.TextureData = srcData;
        params.SizeInBytes = srcSize;
        params.CompressSettings.Default.ZstdCompressionLevel = zstdLevel;
        params.CompressSettings.Default.TargetBlockSize = 0;

        GACL_SHUFFLE_TRANSFORM transformId = GACL_SHUFFLE_TRANSFORM_GROUP_DS_1_4_GA;
        size_t bytesWritten = 0;
        const HRESULT hr = GACL_ShuffleCompress_BCn(dstData, &transformId, &bytesWritten, params);
        if (hr != S_OK || bytesWritten == 0 || bytesWritten >= srcSize)
        {
            return false;
        }

        *outCompressedSize = bytesWritten;
        *outRhiGaclTransformType = MapGaclTransformToRhi(transformId);
        return true;
    }

    GACL_SHUFFLE_API bool GaclShuffle_UnshuffleBCn(
        const uint8_t* shuffledData,
        size_t shuffledSize,
        uint8_t rhiGaclTransformType,
        uint8_t* dstData,
        size_t dstSize)
    {
        if (!shuffledData || !dstData || shuffledSize == 0 || dstSize == 0)
        {
            return false;
        }

        if (rhiGaclTransformType == 5) // BC7
        {
            std::vector<uint8_t> unshuffled(dstSize);
            BC7_ModeSplit_Reverse(shuffledData, shuffledSize, unshuffled, unshuffled.size(), nullptr);
            if (unshuffled.size() != dstSize)
            {
                return false;
            }
            std::memcpy(dstData, unshuffled.data(), dstSize);
            return true;
        }

        uint8_t gaclTransformId = 0;
        switch (rhiGaclTransformType)
        {
        case 1:
            gaclTransformId = GACL_SHUFFLE_TRANSFORM_ZSTD_BC1_224;
            break;
        case 2:
            gaclTransformId = GACL_SHUFFLE_TRANSFORM_ZSTD_BC3_116224;
            break;
        case 3:
            gaclTransformId = GACL_SHUFFLE_TRANSFORM_ZSTD_BC4_116;
            break;
        case 4:
            gaclTransformId = GACL_SHUFFLE_TRANSFORM_ZSTD_BC5_116116;
            break;
        default:
            return false;
        }

        std::vector<uint8_t> unshuffled;
        if (!BCn_Unshuffle(shuffledData, shuffledSize, gaclTransformId, unshuffled) || unshuffled.size() != dstSize)
        {
            return false;
        }

        std::memcpy(dstData, unshuffled.data(), dstSize);
        return true;
    }
}
