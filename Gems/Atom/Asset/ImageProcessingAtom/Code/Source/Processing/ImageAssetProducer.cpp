/*
 * Copyright (c) Contributors to the Open 3D Engine Project.
 * For complete copyright and license terms please see the LICENSE at the root of this distribution.
 *
 * SPDX-License-Identifier: Apache-2.0 OR MIT
 *
 */


#include <Processing/ImageAssetProducer.h>
#include <Processing/ImageObjectImpl.h>
#include <Processing/PixelFormatInfo.h>
#include <Processing/Utils.h>
#include <Processing/ImageFlags.h>

#include <Atom/RHI.Reflect/Format.h>
#include <Atom/RHI.Reflect/ImageSubresource.h>

#include <Atom/RPI.Reflect/Image/StreamingImageAssetCreator.h>
#include <Atom/RPI.Reflect/Image/ImageMipChainAssetCreator.h>
#include <Atom/RPI.Reflect/Image/ImageAsset.h>

#include <AzCore/Asset/AssetManager.h>
#include <AzCore/IO/Path/Path.h>
#include <AzCore/IO/SystemFile.h>
#include <AzCore/Serialization/Json/JsonUtils.h>

#include <zstd.h>

#if defined(AZ_DX12_USE_DIRECTSTORAGE)
#include <AzCore/PlatformIncl.h>
#include <dstorage.h>
#include <wrl/client.h>
#endif

#if defined(AZ_USE_GACL_SHUFFLE)
#include <GaclShuffleApi.h>
#endif

#include <AzToolsFramework/API/EditorAssetSystemAPI.h>

namespace ImageProcessingAtom
{
    using namespace AZ;

    namespace
    {
        // Trying to fit as many as mips to 64k memory for one mip chain
        const uint32_t s_mininumMipBlockSize = 64 * 1024;

#if defined(AZ_USE_GACL_SHUFFLE)
        uint32_t RHIFormatToGaclDxgiFormat(RHI::Format format)
        {
            switch (format)
            {
            case RHI::Format::BC1_UNORM:
                return 71u; // DXGI_FORMAT_BC1_UNORM
            case RHI::Format::BC1_UNORM_SRGB:
                return 72u; // DXGI_FORMAT_BC1_UNORM_SRGB
            case RHI::Format::BC3_UNORM:
                return 77u; // DXGI_FORMAT_BC3_UNORM
            case RHI::Format::BC3_UNORM_SRGB:
                return 78u; // DXGI_FORMAT_BC3_UNORM_SRGB
            case RHI::Format::BC4_UNORM:
                return 80u; // DXGI_FORMAT_BC4_UNORM
            case RHI::Format::BC4_SNORM:
                return 81u; // DXGI_FORMAT_BC4_SNORM
            case RHI::Format::BC5_UNORM:
                return 83u; // DXGI_FORMAT_BC5_UNORM
            case RHI::Format::BC5_SNORM:
                return 84u; // DXGI_FORMAT_BC5_SNORM
            case RHI::Format::BC7_UNORM:
                return 98u; // DXGI_FORMAT_BC7_UNORM
            case RHI::Format::BC7_UNORM_SRGB:
                return 99u; // DXGI_FORMAT_BC7_UNORM_SRGB
            default:
                return 0u;  // DXGI_FORMAT_UNKNOWN
            }
        }
#endif
    }

    ImageAssetProducer::ImageAssetProducer(
        const IImageObjectPtr imageObject,
        AZStd::string_view saveFolder,
        const Data::AssetId& sourceAssetId,
        AZStd::string_view fileName,
        uint8_t numResidentMips,
        uint32_t subId,
        AZStd::set<AZStd::string> tags)
        : m_imageObject(imageObject)
        , m_productFolder(saveFolder)
        , m_sourceAssetId(sourceAssetId)
        , m_fileName(fileName)
        , m_numResidentMips(numResidentMips)
        , m_subId(subId)
        , m_tags(AZStd::move(tags))
    {
        AZ_Assert(imageObject, "Input imageObject can't be empty");
        AZ_Assert(sourceAssetId.IsValid(), "The source asset Id is not valid");
        AZ_Assert(saveFolder.size() != 0, "saveFolder shouldn't be empty");
        AZ_Assert(fileName.size() != 0, "fileName shouldn't be empty");
    }

    AZStd::string ImageAssetProducer::GenerateAssetFullPath(ImageAssetType assetType, uint32_t assetSubId)
    {
        // Note: m_fileName is the filename contains original extension to avoid file name collision if there are files with same name but with different extension.
        // For example, test.jpg's image asset full path will be outputFolder/test.jpg.streamingimage.
        // And test.png's image asset full path will be outputFolder/test.png.streamingimage.
        AZStd::string fileName;
        if (assetType == ImageAssetType::MipChain)
        {
            fileName = AZStd::string::format("%s.%d.%s", m_fileName.c_str(), assetSubId, RPI::ImageMipChainAsset::Extension);
        }
        else if (assetType == ImageAssetType::Image)
        {
            fileName = AZStd::string::format("%s.%s", m_fileName.c_str(), RPI::StreamingImageAsset::Extension);
        }
        else
        {
            AZ_Assert(false, "Unknown image asset type");
        }
        AZStd::string outPath;
        AzFramework::StringFunc::Path::Join(m_productFolder.c_str(), fileName.c_str(), outPath, true, true);
        return outPath;
    }

    const AZStd::vector<AssetBuilderSDK::JobProduct>& ImageAssetProducer::GetJobProducts() const
    {
        return m_jobProducts;
    }

    bool ImageAssetProducer::BuildImageAssets()
    {
        Data::AssetId imageAssetId(m_sourceAssetId.m_guid, m_subId);

        AssetBuilderSDK::JobProduct product;
        RPI::StreamingImageAssetCreator builder;
        builder.Begin(imageAssetId);

        uint32_t imageDepth = m_imageObject->GetDepth(0);
        const bool isVolumeTexture = m_imageObject->HasImageFlags(EIF_Volumetexture) || (imageDepth > 1);
        if (m_imageObject->HasImageFlags(EIF_Cubemap) && isVolumeTexture)
        {
            AZ_Assert(false, "An image can not be a cubemap and a volume texture at the same time!");
            return false;
        }

        int32_t arraySize = m_imageObject->HasImageFlags(EIF_Cubemap) ? 6 : 1;
        uint32_t imageWidth = m_imageObject->GetWidth(0);
        // The current cubemap faces are vertically aligned in the same buffer of image object. So the height should be divided by the array size.
        uint32_t imageHeight = m_imageObject->GetHeight(0) / arraySize;
        RHI::Format format = Utils::PixelFormatToRHIFormat(m_imageObject->GetPixelFormat(), m_imageObject->HasImageFlags(EIF_SRGBRead));
        RHI::ImageBindFlags bindFlag = RHI::ImageBindFlags::ShaderRead;

        RHI::ImageDescriptor imageDesc = isVolumeTexture
            ? RHI::ImageDescriptor::Create3D(bindFlag, imageWidth, imageHeight, imageDepth, format)
            : RHI::ImageDescriptor::Create2DArray(bindFlag, imageWidth, imageHeight, static_cast<uint16_t>(arraySize), format);
        imageDesc.m_mipLevels = static_cast<uint16_t>(m_imageObject->GetMipCount());
        if (m_imageObject->HasImageFlags(EIF_Cubemap))
        {
            imageDesc.m_isCubemap = true;
        }

        builder.SetImageDescriptor(imageDesc);

        // Set ImageViewDescriptor for cubemap. The regular 2d images can use the default one.
        if (m_imageObject->HasImageFlags(EIF_Cubemap))
        {
            builder.SetImageViewDescriptor(RHI::ImageViewDescriptor::CreateCubemap());
        }

        // Build mip chain assets.
        // Start from smallest mips so the mip chain asset for the lowest resolutions may contain more high level mips
        uint32_t lastMip = imageDesc.m_mipLevels;
        uint32_t totalSize = 0;
        AZStd::vector<Data::Asset<RPI::ImageMipChainAsset>> mipChains;
        uint32_t subid = m_subId + 1;
        bool saveProduct = false; // used to skip exporting the tail mip chain to job product

        // Merge m_residentMipCount amount of mips into a single mip chain, and add it to the StreamingImageAsset's tail mip chain
        if (m_numResidentMips != 0)
        {
            const uint32_t boundedResidentMipCount = AZStd::min(static_cast<uint32_t>(m_numResidentMips), lastMip);
            const uint32_t residentStartMip = lastMip - boundedResidentMipCount;

            // Build the StreamingImageAsset's tail mip chain
            Data::Asset<RPI::ImageMipChainAsset> chainAsset;
            const bool isSuccess = BuildMipChainAsset(Data::AssetId(m_sourceAssetId.m_guid, subid), residentStartMip, boundedResidentMipCount, chainAsset, saveProduct);
            if (!isSuccess)
            {
                AZ_Warning("Image Processing", false, "Failed to build the StreamingImageAsset's m_tailMipChain");
                return false;
            }

            mipChains.emplace_back(chainAsset);

            // Set the state for the remaining mips
            saveProduct = true;
            lastMip = residentStartMip;
            subid++;
        }

        // Create MipChainAssets for the remaining mips
        for (int32_t mip = lastMip - 1; mip >= 0; mip--)
        {
            totalSize += m_imageObject->GetMipBufSize(mip);

            // Trying to fit as many as mips to 64k memory for one mip chain
            if (mip == 0 || totalSize + m_imageObject->GetMipBufSize(mip - 1) > s_mininumMipBlockSize)
            {
                // Build a chain
                Data::Asset<RPI::ImageMipChainAsset> chainAsset;
                bool isSuccess = BuildMipChainAsset(Data::AssetId(m_sourceAssetId.m_guid, subid), mip, lastMip - mip, chainAsset, saveProduct);
                saveProduct = true;
                if (!isSuccess)
                {
                    AZ_Warning("Image Processing", false, "Failed to build mip chain asset");
                    return false;
                }

                mipChains.emplace_back(chainAsset);

                subid++;
                lastMip = mip;
                totalSize = 0;
            }
        }

        // Set the builder's state to non-streaming if it only has a single mip chain, which will be stored in the
        // StreamingImage's tail mip chain
        if (mipChains.size() == 1)
        {
            builder.SetFlags(AZ::RPI::StreamingImageFlags::NotStreamable);
        }

        // Add mip chains to the builder from mip level 0 to highest
        for (auto it = mipChains.rbegin(); it != mipChains.rend(); it++)
        {
            builder.AddMipChainAsset(*it->GetAs<RPI::ImageMipChainAsset>());

            // Add all the mip chain assets as dependencies except the tail mip chain since its embedded in the StreamingImageAsset
            if (it->Get() != mipChains.begin()->Get())
            {
                // Note: we don't want to preload the mipchain assets here to reduce loading time and memory footprint.
                // The mipchain assets will be loaded by StreamingImage automatically or loaded when user is accessing the mipmap data via
                // StreamingImageAsset::GetSubImageData() function
                product.m_dependencies.push_back(AssetBuilderSDK::ProductDependency(it->GetId(), AZ::Data::ProductDependencyInfo::CreateFlags(AZ::Data::AssetLoadBehavior::NoLoad)));
            }
        }

        builder.SetAverageColor(m_imageObject->GetAverageColor());

        for (const AZStd::string& tag : m_tags)
        {
            builder.AddTag(AZ::Name{ tag });
        }

        product.m_dependenciesHandled = true; // We've output the dependencies immediately above so it's OK to tell the AP we've handled dependencies

        bool result = false;

        Data::Asset<RPI::StreamingImageAsset> imageAsset;
        if (builder.End(imageAsset))
        {
            AZStd::string destPath = GenerateAssetFullPath(ImageAssetType::Image, imageAsset.GetId().m_subId);
            result = AZ::Utils::SaveObjectToFile(destPath, AZ::DataStream::ST_BINARY, imageAsset.GetData(), imageAsset.GetData()->GetType(), nullptr);
            if (!result)
            {
                AZ_Warning("Image Processing", false, "Failed to save image asset to file %s", destPath.c_str());
            }
            else
            {
                product.m_productAssetType = imageAsset.GetData()->GetType();
                product.m_productSubID = imageAsset.GetId().m_subId;
                product.m_productFileName = destPath;

                auto& imageDescriptor = imageAsset->GetImageDescriptor();
                AZStd::string folder;
                AZStd::string jsonName;
                folder = AZStd::string::format("%s/%s.abdata.json", m_productFolder.c_str(), m_fileName.c_str());

                AssetBuilderSDK::CreateABDataFile(folder,
                    [imageDescriptor](rapidjson::PrettyWriter<rapidjson::StringBuffer>& writer)
                {
                    writer.Key("dimension");
                    writer.StartArray();
                    writer.Double(imageDescriptor.m_size.m_width);
                    writer.Double(imageDescriptor.m_size.m_height);
                    writer.Double(imageDescriptor.m_size.m_depth);
                    writer.EndArray();
                });

                AssetBuilderSDK::JobProduct jsonProduct(folder);
                jsonProduct.m_productSubID |= product.m_productSubID;
                m_jobProducts.emplace_back(AZStd::move(jsonProduct));

                // The StreamingImageAsset is added to end of product list on purpose.
                // This is in case a new mip chain file is generated, for example when updating the original image's resolution,
                // the mip chain asset hasn't be registered by the AssetCatalog when processing the asset change notification for
                // StreamingImageAsset reload and it leads to an unknown asset error.
                // The Asset system can be modified to solve the problem so the order doesn't matter.
                // The task is tracked in ATOM-242
                m_jobProducts.emplace_back(AZStd::move(product));
            }
        }

        return result;
    }

    bool ImageAssetProducer::BuildMipChainAsset(const Data::AssetId& chainAssetId, uint32_t startMip, uint32_t mipLevels,
        Data::Asset<RPI::ImageMipChainAsset>& outAsset, bool saveAsProduct)
    {
        RPI::ImageMipChainAssetCreator builder;
        uint32_t arraySize = m_imageObject->HasImageFlags(EIF_Cubemap) ? 6 : 1;
        builder.Begin(chainAssetId, static_cast<uint16_t>(mipLevels), static_cast<uint16_t>(arraySize));

        const RHI::Format format = Utils::PixelFormatToRHIFormat(m_imageObject->GetPixelFormat(), m_imageObject->HasImageFlags(EIF_SRGBRead));
        size_t totalUncompressedMipBytes = 0;

        for (uint32_t mip = startMip; mip < startMip + mipLevels; mip++)
        {
            uint8_t* mipBuffer;
            uint32_t pitch;
            m_imageObject->GetImagePointer(mip, mipBuffer, pitch);

            const auto mipSize = (m_imageObject->GetDepth(0) == 1)
                ? RHI::Size(m_imageObject->GetWidth(mip), m_imageObject->GetHeight(mip) / arraySize, 1)
                : RHI::Size(m_imageObject->GetWidth(mip), m_imageObject->GetHeight(mip), m_imageObject->GetDepth(mip));
            RHI::DeviceImageSubresourceLayout layout = RHI::GetImageSubresourceLayout(mipSize, format);
            const auto mipSizeInBytes = layout.m_bytesPerImage * mipSize.m_depth;
            totalUncompressedMipBytes += mipSizeInBytes * arraySize;
            builder.BeginMip(layout);

            for (uint32_t arrayIndex = 0; arrayIndex < arraySize; ++arrayIndex)
            {
                builder.AddSubImage(mipBuffer + arrayIndex * mipSizeInBytes, mipSizeInBytes);
            }

            builder.EndMip();
        }

        const AZStd::string destPath = GenerateAssetFullPath(ImageAssetType::MipChain, chainAssetId.m_subId);
        bool hasDirectStorageSidecar = false;
        AZStd::string dsmipPath;
        uint32_t sidecarSubId = 0;

        constexpr size_t DirectStorageMinMipChainBytes = 16u * 1024u;
        constexpr uint32_t DirectStorageStripTargetBytes = 256u * 1024u;
        constexpr uint32_t DirectStorageRowPitchAlignment = 256u;

        if (saveAsProduct && totalUncompressedMipBytes >= DirectStorageMinMipChainBytes)
        {
            AZ::IO::Path sidecarPathObj(destPath);
            sidecarPathObj.ReplaceExtension(RPI::ImageMipChainAsset::DirectStorageExtension);
            dsmipPath = sidecarPathObj.Native();
            sidecarSubId = RPI::ImageMipChainAsset::MakeDirectStorageSubId(chainAssetId.m_subId);

#if defined(AZ_DX12_USE_DIRECTSTORAGE)
            Microsoft::WRL::ComPtr<IDStorageCompressionCodec> dsCodec;
            if (FAILED(DStorageCreateCompressionCodec(DSTORAGE_COMPRESSION_FORMAT_ZSTD, 0, IID_PPV_ARGS(&dsCodec))))
            {
                dsCodec.Reset();
            }
#endif

            RPI::DirectStoragePayloadDesc dsPayload;
            dsPayload.m_sidecarSubId = sidecarSubId;

            AZStd::vector<uint8_t> dsmipBlob;
            dsmipBlob.reserve(totalUncompressedMipBytes / 2);

            AZStd::vector<uint8_t> uncompressedStrip;
            AZStd::vector<uint8_t> compressedStrip;

            bool packOk = true;
            for (uint32_t localMip = 0; localMip < mipLevels && packOk; ++localMip)
            {
                const uint32_t mip = startMip + localMip;
                uint8_t* mipBuffer = nullptr;
                uint32_t pitch = 0;
                m_imageObject->GetImagePointer(mip, mipBuffer, pitch);

                const auto mipSize = (m_imageObject->GetDepth(0) == 1)
                    ? RHI::Size(m_imageObject->GetWidth(mip), m_imageObject->GetHeight(mip) / arraySize, 1)
                    : RHI::Size(m_imageObject->GetWidth(mip), m_imageObject->GetHeight(mip), m_imageObject->GetDepth(mip));
                const RHI::DeviceImageSubresourceLayout layout = RHI::GetImageSubresourceLayout(mipSize, format);
                const uint32_t rowPitch = RHI::AlignUp(layout.m_bytesPerRow, DirectStorageRowPitchAlignment);
                const uint32_t rowsPerStrip = AZStd::max(1u, DirectStorageStripTargetBytes / rowPitch);
                const uint32_t blockHeight = AZStd::max(1u, layout.m_blockElementHeight);

                for (uint32_t arrayIndex = 0; arrayIndex < arraySize && packOk; ++arrayIndex)
                {
                    for (uint32_t depth = 0; depth < mipSize.m_depth && packOk; ++depth)
                    {
                        const uint8_t* slicePtr =
                            mipBuffer + (static_cast<size_t>(arrayIndex) * mipSize.m_depth + depth) * layout.m_bytesPerImage;

                        for (uint32_t startRow = 0; startRow < layout.m_rowCount; startRow += rowsPerStrip)
                        {
                            const uint32_t stripRows = AZStd::min(rowsPerStrip, layout.m_rowCount - startRow);
                            const size_t uncompressedSize =
                                (static_cast<size_t>(stripRows) - 1u) * rowPitch + layout.m_bytesPerRow;

                            uncompressedStrip.assign(uncompressedSize, 0);
                            for (uint32_t r = 0; r < stripRows; ++r)
                            {
                                ::memcpy(
                                    uncompressedStrip.data() + static_cast<size_t>(r) * rowPitch,
                                    slicePtr + static_cast<size_t>(startRow + r) * layout.m_bytesPerRow,
                                    layout.m_bytesPerRow);
                            }

                            size_t compressedSize = 0;
                            bool useZstd = false;
                            RHI::StreamingImageGaclTransformType gaclTransform = RHI::StreamingImageGaclTransformType::None;

#if defined(AZ_USE_GACL_SHUFFLE)
                            const uint32_t gaclDxgiFormat = RHIFormatToGaclDxgiFormat(format);
                            const bool canUseGacl =
                                (gaclDxgiFormat != 0u) &&
                                (rowPitch == layout.m_bytesPerRow) &&
                                (uncompressedSize >= 4096u);
                            if (canUseGacl)
                            {
                                compressedStrip.resize(uncompressedSize);
                                size_t gaclBytes = 0;
                                uint8_t gaclTransformRaw = 0;
                                if (GaclShuffle_CompressBCn(
                                    uncompressedStrip.data(),
                                    uncompressedSize,
                                    gaclDxgiFormat,
                                    6,
                                    compressedStrip.data(),
                                    compressedStrip.size(),
                                    &gaclBytes,
                                    &gaclTransformRaw) &&
                                    gaclBytes > 0 && gaclBytes < uncompressedSize)
                                {
                                    compressedSize = gaclBytes;
                                    useZstd = true;
                                    gaclTransform = static_cast<RHI::StreamingImageGaclTransformType>(gaclTransformRaw);
                                }
                            }
#endif

#if defined(AZ_DX12_USE_DIRECTSTORAGE)
                            if (!useZstd && dsCodec)
                            {
                                const size_t maxBound = dsCodec->CompressBufferBound(uncompressedSize);
                                compressedStrip.resize(maxBound);
                                if (SUCCEEDED(dsCodec->CompressBuffer(
                                    uncompressedStrip.data(),
                                    uncompressedSize,
                                    DSTORAGE_COMPRESSION_DEFAULT,
                                    compressedStrip.data(),
                                    compressedStrip.size(),
                                    &compressedSize)) &&
                                    compressedSize > 0 && compressedSize < uncompressedSize)
                                {
                                    useZstd = true;
                                }
                            }
#endif
                            if (!useZstd)
                            {
                                const size_t maxBound = ZSTD_compressBound(uncompressedSize);
                                compressedStrip.resize(maxBound);
                                const size_t zstdRes = ZSTD_compress(
                                    compressedStrip.data(),
                                    compressedStrip.size(),
                                    uncompressedStrip.data(),
                                    uncompressedSize,
                                    ZSTD_CLEVEL_DEFAULT);
                                if (!ZSTD_isError(zstdRes) && zstdRes > 0 && zstdRes < uncompressedSize)
                                {
                                    compressedSize = zstdRes;
                                    useZstd = true;
                                }
                            }

                            RPI::DirectStorageChunkDesc chunk;
                            chunk.m_mipSlice = static_cast<uint16_t>(localMip);
                            chunk.m_arraySlice = static_cast<uint16_t>(arrayIndex);
                            chunk.m_depthSlice = static_cast<uint16_t>(depth);
                            chunk.m_topTexel = startRow * blockHeight;
                            chunk.m_bottomTexel = AZStd::min(mipSize.m_height, (startRow + stripRows) * blockHeight);
                            chunk.m_startRow = startRow;
                            chunk.m_rowCount = stripRows;
                            chunk.m_fileOffset = dsmipBlob.size();
                            chunk.m_uncompressedSize = static_cast<uint32_t>(uncompressedSize);
                            chunk.m_rowPitch = rowPitch;

                            if (useZstd)
                            {
                                chunk.m_compressedSize = static_cast<uint32_t>(compressedSize);
                                chunk.m_compressionFormat = static_cast<uint8_t>(RHI::StreamingImageCompressionFormat::Zstd);
                                chunk.m_gaclTransformType = static_cast<uint8_t>(gaclTransform);
                                dsmipBlob.insert(dsmipBlob.end(), compressedStrip.begin(), compressedStrip.begin() + compressedSize);
                            }
                            else
                            {
                                chunk.m_compressedSize = static_cast<uint32_t>(uncompressedSize);
                                chunk.m_compressionFormat = static_cast<uint8_t>(RHI::StreamingImageCompressionFormat::None);
                                chunk.m_gaclTransformType = static_cast<uint8_t>(RHI::StreamingImageGaclTransformType::None);
                                dsmipBlob.insert(dsmipBlob.end(), uncompressedStrip.begin(), uncompressedStrip.end());
                            }

                            dsPayload.m_chunks.push_back(chunk);
                        }
                    }
                }
            }

            if (packOk && dsPayload.IsValid() && !dsmipBlob.empty())
            {
                AZ::IO::SystemFile dsmipFile;
                if (dsmipFile.Open(dsmipPath.c_str(),
                    AZ::IO::SystemFile::SF_OPEN_CREATE | AZ::IO::SystemFile::SF_OPEN_CREATE_PATH | AZ::IO::SystemFile::SF_OPEN_WRITE_ONLY))
                {
                    const AZ::IO::SystemFile::SizeType written = dsmipFile.Write(dsmipBlob.data(), dsmipBlob.size());
                    dsmipFile.Close();
                    if (written == static_cast<AZ::IO::SystemFile::SizeType>(dsmipBlob.size()))
                    {
                        builder.SetDirectStoragePayload(AZStd::move(dsPayload));
                        hasDirectStorageSidecar = true;
                    }
                }
            }
        }

        bool result = false;
        if (builder.End(outAsset))
        {
            if (saveAsProduct)
            {
                result = AZ::Utils::SaveObjectToFile(destPath, AZ::DataStream::ST_BINARY, outAsset.GetData(), outAsset.GetData()->GetType(), nullptr);

                if (result)
                {
                    if (hasDirectStorageSidecar)
                    {
                        AssetBuilderSDK::JobProduct sidecarProduct;
                        sidecarProduct.m_productAssetType = RPI::ImageMipChainAsset::GetDirectStorageBlobAssetType();
                        sidecarProduct.m_productSubID = sidecarSubId;
                        sidecarProduct.m_productFileName = dsmipPath;
                        sidecarProduct.m_dependenciesHandled = true;
                        m_jobProducts.emplace_back(AZStd::move(sidecarProduct));
                    }

                    // Save job product
                    AssetBuilderSDK::JobProduct product;
                    product.m_productAssetType = outAsset.GetData()->GetType();
                    product.m_productSubID = outAsset.GetId().m_subId;
                    product.m_productFileName = destPath;
                    if (hasDirectStorageSidecar)
                    {
                        product.m_dependencies.push_back(AssetBuilderSDK::ProductDependency(
                            Data::AssetId(outAsset.GetId().m_guid, sidecarSubId),
                            AZ::Data::ProductDependencyInfo::CreateFlags(AZ::Data::AssetLoadBehavior::NoLoad)));
                        product.m_dependenciesHandled = true;
                    }
                    m_jobProducts.emplace_back(AZStd::move(product));
                }
            }
            else
            {
                result = true;
            }
        }

        return result;
    }
} // namespace ImageProcessingAtom
