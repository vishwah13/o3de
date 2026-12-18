/*
 * Copyright (c) Contributors to the Open 3D Engine Project.
 * For complete copyright and license terms please see the LICENSE at the root of this distribution.
 *
 * SPDX-License-Identifier: Apache-2.0 OR MIT
 *
 */

#include <Atom/RPI.Reflect/Image/ImageMipChainAsset.h>
#include <Atom/RPI.Reflect/Allocators.h>

#include <AzCore/Asset/AssetManagerBus.h>
#include <AzCore/IO/FileIO.h>
#include <AzCore/IO/Path/Path.h>
#include <AzCore/Serialization/SerializeContext.h>

#include <zstd.h>

#if defined(AZ_USE_GACL_SHUFFLE)
#include <GaclShuffleApi.h>
#endif

namespace AZ
{
    namespace RPI
    {

        AZ_CLASS_ALLOCATOR_IMPL(ImageMipChainAsset, ImageMipChainAssetAllocator)

        static bool ConvertOldVersions(AZ::SerializeContext& context, AZ::SerializeContext::DataElementNode& classElement)
        {
            if (classElement.GetVersion() < 1)
            {
                // We need to convert the vectors because we added a custom allocator
                // and the serialization system doens't automatically convert between two different classes
                {
                    auto crc32 = AZ::Crc32("m_imageData");
                    auto* vectorElement = classElement.FindSubElement(crc32);
                    if (vectorElement)
                    {
                        // Get the old data
                        AZStd::vector<uint8_t> oldData;
                        if (vectorElement->GetData(oldData))
                        {
                            // Convert the vector with the new allocator
                            vectorElement->Convert(context, AZ::AzTypeInfo<AZStd::vector<uint8_t, ImageMipChainAsset::Allocator>>::Uuid());
                            // Copy old data to new data
                            AZStd::vector<uint8_t, ImageMipChainAsset::Allocator> newData(oldData.size());
                            ::memcpy(newData.data(), oldData.data(), newData.size());
                            // Set the new data
                            vectorElement->SetData(context, newData);
                        }
                    }
                }
                {
                    auto crc32 = AZ::Crc32("m_subImageDataOffsets");
                    auto* vectorElement = classElement.FindSubElement(crc32);
                    if (vectorElement)
                    {
                        AZStd::vector<AZ::u64> oldData;
                        if (classElement.GetChildData(crc32, oldData))
                        {
                            // Convert the vector with the new allocator
                            vectorElement->Convert(context, AZ::AzTypeInfo<AZStd::vector<AZ::u64, ImageMipChainAsset::Allocator>>::Uuid());
                            for (const auto& element : oldData)
                            {
                                // Convert each vector and re add it. During convertion all sub elements were removed.
                                vectorElement->AddElementWithData<AZ::u64>(context, "element", element);
                            }
                        }
                    }
                }
            }
            return true;
        }

        void DirectStorageChunkDesc::Reflect(ReflectContext* context)
        {
            if (auto* serializeContext = azrtti_cast<SerializeContext*>(context))
            {
                serializeContext->Class<DirectStorageChunkDesc>()
                    ->Version(2)
                    ->Field("m_mipSlice", &DirectStorageChunkDesc::m_mipSlice)
                    ->Field("m_arraySlice", &DirectStorageChunkDesc::m_arraySlice)
                    ->Field("m_depthSlice", &DirectStorageChunkDesc::m_depthSlice)
                    ->Field("m_topTexel", &DirectStorageChunkDesc::m_topTexel)
                    ->Field("m_bottomTexel", &DirectStorageChunkDesc::m_bottomTexel)
                    ->Field("m_startRow", &DirectStorageChunkDesc::m_startRow)
                    ->Field("m_rowCount", &DirectStorageChunkDesc::m_rowCount)
                    ->Field("m_fileOffset", &DirectStorageChunkDesc::m_fileOffset)
                    ->Field("m_compressedSize", &DirectStorageChunkDesc::m_compressedSize)
                    ->Field("m_uncompressedSize", &DirectStorageChunkDesc::m_uncompressedSize)
                    ->Field("m_rowPitch", &DirectStorageChunkDesc::m_rowPitch)
                    ->Field("m_compressionFormat", &DirectStorageChunkDesc::m_compressionFormat)
                    ->Field("m_gaclTransformType", &DirectStorageChunkDesc::m_gaclTransformType)
                    ;
            }
        }

        void DirectStoragePayloadDesc::Reflect(ReflectContext* context)
        {
            if (auto* serializeContext = azrtti_cast<SerializeContext*>(context))
            {
                serializeContext->RegisterGenericType<AZStd::vector<DirectStorageChunkDesc>>();

                serializeContext->Class<DirectStoragePayloadDesc>()
                    ->Version(1)
                    ->Field("m_sidecarSubId", &DirectStoragePayloadDesc::m_sidecarSubId)
                    ->Field("m_chunks", &DirectStoragePayloadDesc::m_chunks)
                    ;
            }
        }

        void ImageMipChainAsset::Reflect(ReflectContext* context)
        {
            DirectStorageChunkDesc::Reflect(context);
            DirectStoragePayloadDesc::Reflect(context);

            if (auto* serializeContext = azrtti_cast<SerializeContext*>(context))
            {
                // Need to register the old type with the Serializer so we can read it in order to convert it
                serializeContext->RegisterGenericType<AZStd::vector<uint8_t>>();
                serializeContext->RegisterGenericType<AZStd::vector<u64>>();

                serializeContext->Class<ImageMipChainAsset, Data::AssetData>()
                    ->Version(2, &ConvertOldVersions)
                    ->Field("m_mipLevels", &ImageMipChainAsset::m_mipLevels)
                    ->Field("m_arraySize", &ImageMipChainAsset::m_arraySize)
                    ->Field("m_mipToSubImageOffset", &ImageMipChainAsset::m_mipToSubImageOffset)
                    ->Field("m_subImageLayouts", &ImageMipChainAsset::m_subImageLayouts)
                    ->Field("m_subImageDataOffsets", &ImageMipChainAsset::m_subImageDataOffsets)
                    ->Field("m_imageData", &ImageMipChainAsset::m_imageData)
                    ->Field("m_directStoragePayload", &ImageMipChainAsset::m_directStoragePayload)
                    ;
            }
        }

        uint16_t ImageMipChainAsset::GetMipLevelCount() const
        {
            return m_mipLevels;
        }

        uint16_t ImageMipChainAsset::GetArraySize() const
        {
            return m_arraySize;
        }

        size_t ImageMipChainAsset::GetSubImageCount() const
        {
            return m_subImageDatas.size();
        }

        AZStd::span<const uint8_t> ImageMipChainAsset::GetSubImageData(uint32_t mipSlice, uint32_t arraySlice) const
        {
            return GetSubImageData(mipSlice * m_arraySize + arraySlice);
        }

        AZStd::span<const uint8_t> ImageMipChainAsset::GetSubImageData(uint32_t subImageIndex) const
        {
            EnsureCpuImageDataLoaded();
            AZ_Assert(subImageIndex < m_subImageDataOffsets.size() && subImageIndex < m_subImageDatas.size(), "subImageIndex is out of range");

            // The offset vector contains an extra sentinel value.
            const size_t dataSize = m_subImageDataOffsets[subImageIndex + 1] - m_subImageDataOffsets[subImageIndex];

            return AZStd::span<const uint8_t>(reinterpret_cast<const uint8_t*>(m_subImageDatas[subImageIndex].m_data), dataSize);
        }

        const RHI::DeviceImageSubresourceLayout& ImageMipChainAsset::GetSubImageLayout(uint32_t mipSlice) const
        {
            return m_subImageLayouts[mipSlice];
        }

        const ImageMipChainAsset::MipSliceList& ImageMipChainAsset::GetMipSlices() const
        {
            EnsureCpuImageDataLoaded();
            return m_mipSlices;
        }

        size_t ImageMipChainAsset::GetImageDataSize() const
        {
            if (!m_imageData.empty())
            {
                return m_imageData.size();
            }
            return !m_subImageDataOffsets.empty() ? m_subImageDataOffsets.back() : 0;
        }

        bool ImageMipChainAsset::HasDirectStoragePayload() const
        {
            return m_directStoragePayload.IsValid();
        }

        const DirectStoragePayloadDesc& ImageMipChainAsset::GetDirectStoragePayload() const
        {
            return m_directStoragePayload;
        }

        bool ImageMipChainAsset::EnsureCpuImageDataLoaded() const
        {
            AZStd::lock_guard<AZStd::mutex> lock(m_cpuLoadMutex);
            if (!m_imageData.empty() && !m_mipSlices.empty())
            {
                return true;
            }

            if (!m_directStoragePayload.IsValid() || m_subImageDataOffsets.size() != static_cast<size_t>(m_mipLevels * m_arraySize) + 1)
            {
                return !m_imageData.empty();
            }

            AZStd::string sidecarRelPath;
            const Data::AssetId sidecarAssetId(GetId().m_guid, m_directStoragePayload.m_sidecarSubId);
            Data::AssetCatalogRequestBus::BroadcastResult(sidecarRelPath, &Data::AssetCatalogRequests::GetAssetPathById, sidecarAssetId);

            if (sidecarRelPath.empty())
            {
                Data::AssetCatalogRequestBus::BroadcastResult(sidecarRelPath, &Data::AssetCatalogRequests::GetAssetPathById, GetId());
                if (!sidecarRelPath.empty())
                {
                    AZ::IO::Path path(sidecarRelPath);
                    path.ReplaceExtension(DirectStorageExtension);
                    sidecarRelPath = path.Native();
                }
            }

            auto* fileIO = AZ::IO::FileIOBase::GetInstance();
            if (!fileIO || sidecarRelPath.empty())
            {
                AZ_Error("ImageMipChainAsset", false, "Unable to locate DirectStorage sidecar file for mipchain asset %s.", GetId().ToString<AZStd::string>().c_str());
                return false;
            }

            const AZ::IO::FixedMaxPath productsPath = AZ::IO::FixedMaxPath("@products@") / sidecarRelPath;
            AZ::IO::HandleType handle = AZ::IO::InvalidHandle;
            if (!fileIO->Open(productsPath.c_str(), AZ::IO::OpenMode::ModeRead | AZ::IO::OpenMode::ModeBinary, handle))
            {
                AZ_Error("ImageMipChainAsset", false, "Failed to open DirectStorage sidecar file '%s' for CPU fallback.", productsPath.c_str());
                return false;
            }

            auto* mutableThis = const_cast<ImageMipChainAsset*>(this);
            const size_t totalImageBytes = m_subImageDataOffsets.back();
            mutableThis->m_imageData.resize(totalImageBytes);

            AZStd::vector<uint8_t> compressedScratch;
            AZStd::vector<uint8_t> uncompressedScratch;

            bool success = true;
            for (const DirectStorageChunkDesc& chunk : m_directStoragePayload.m_chunks)
            {
                if (chunk.m_mipSlice >= m_mipLevels || chunk.m_arraySlice >= m_arraySize || chunk.m_rowCount == 0)
                {
                    success = false;
                    break;
                }

                const RHI::DeviceImageSubresourceLayout& layout = m_subImageLayouts[chunk.m_mipSlice];
                const size_t subImageIndex = static_cast<size_t>(chunk.m_mipSlice) * m_arraySize + chunk.m_arraySlice;
                const size_t subImageBase = m_subImageDataOffsets[subImageIndex];
                const size_t sliceOffset = static_cast<size_t>(chunk.m_depthSlice) * layout.m_bytesPerImage;

                if (!fileIO->Seek(handle, static_cast<AZ::IO::SizeType>(chunk.m_fileOffset), AZ::IO::SeekType::SeekFromStart))
                {
                    success = false;
                    break;
                }

                uncompressedScratch.resize(chunk.m_uncompressedSize);
                if (chunk.m_compressionFormat == static_cast<uint8_t>(RHI::StreamingImageCompressionFormat::Zstd))
                {
                    compressedScratch.resize(chunk.m_compressedSize);
                    AZ::u64 bytesRead = 0;
                    if (!fileIO->Read(handle, compressedScratch.data(), chunk.m_compressedSize, true, &bytesRead) || bytesRead != chunk.m_compressedSize)
                    {
                        success = false;
                        break;
                    }

                    const size_t decodedSize = ZSTD_decompress(
                        uncompressedScratch.data(),
                        uncompressedScratch.size(),
                        compressedScratch.data(),
                        compressedScratch.size());
                    const auto gaclType = static_cast<RHI::StreamingImageGaclTransformType>(chunk.m_gaclTransformType);
                    const bool validZstdSize =
                        !ZSTD_isError(decodedSize) &&
                        decodedSize > 0 &&
                        (gaclType == RHI::StreamingImageGaclTransformType::BC7
                            ? decodedSize <= chunk.m_uncompressedSize
                            : decodedSize == chunk.m_uncompressedSize);
                    if (!validZstdSize)
                    {
                        AZ_Error("ImageMipChainAsset", false, "ZSTD_decompress failed for '%s': %s", sidecarRelPath.c_str(), ZSTD_getErrorName(decodedSize));
                        success = false;
                        break;
                    }

                    if (gaclType != RHI::StreamingImageGaclTransformType::None)
                    {
#if defined(AZ_USE_GACL_SHUFFLE)
                        AZStd::vector<uint8_t> unshuffledScratch(chunk.m_uncompressedSize);
                        const bool unshuffleOk = GaclShuffle_UnshuffleBCn(
                            uncompressedScratch.data(),
                            decodedSize,
                            chunk.m_gaclTransformType,
                            unshuffledScratch.data(),
                            unshuffledScratch.size());
                        if (!unshuffleOk)
                        {
                            AZ_Error(
                                "ImageMipChainAsset",
                                false,
                                "GACL CPU unshuffle failed for '%s' (transform=%u).",
                                sidecarRelPath.c_str(),
                                static_cast<unsigned>(chunk.m_gaclTransformType));
                            success = false;
                            break;
                        }
                        uncompressedScratch.swap(unshuffledScratch);
#else
                        AZ_Error(
                            "ImageMipChainAsset",
                            false,
                            "Chunk requires GACL unshuffle (%u) but AZ_USE_GACL_SHUFFLE is not enabled.",
                            static_cast<unsigned>(chunk.m_gaclTransformType));
                        success = false;
                        break;
#endif
                    }
                }
                else
                {
                    AZ::u64 bytesRead = 0;
                    if (!fileIO->Read(handle, uncompressedScratch.data(), chunk.m_uncompressedSize, true, &bytesRead) || bytesRead != chunk.m_uncompressedSize)
                    {
                        success = false;
                        break;
                    }
                }

                for (uint32_t row = 0; row < chunk.m_rowCount; ++row)
                {
                    const size_t srcOffset = static_cast<size_t>(row) * chunk.m_rowPitch;
                    const size_t dstOffset = subImageBase + sliceOffset + static_cast<size_t>(chunk.m_startRow + row) * layout.m_bytesPerRow;
                    if (srcOffset + layout.m_bytesPerRow > uncompressedScratch.size() || dstOffset + layout.m_bytesPerRow > mutableThis->m_imageData.size())
                    {
                        success = false;
                        break;
                    }
                    ::memcpy(mutableThis->m_imageData.data() + dstOffset, uncompressedScratch.data() + srcOffset, layout.m_bytesPerRow);
                }

                if (!success)
                {
                    break;
                }
            }

            fileIO->Close(handle);

            if (!success)
            {
                mutableThis->m_imageData.clear();
                return false;
            }

            const size_t subImageCount = static_cast<size_t>(m_mipLevels) * m_arraySize;
            mutableThis->m_subImageDatas.resize(subImageCount);
            for (size_t subImageIndex = 0; subImageIndex < subImageCount; ++subImageIndex)
            {
                const uintptr_t ptrOffset = m_subImageDataOffsets[subImageIndex];
                const uintptr_t ptrBase = reinterpret_cast<uintptr_t>(mutableThis->m_imageData.data());
                mutableThis->m_subImageDatas[subImageIndex].m_data = reinterpret_cast<const void*>(ptrBase + ptrOffset);
            }

            mutableThis->m_mipSlices.clear();
            for (uint16_t mipSliceIndex = 0; mipSliceIndex < m_mipLevels; ++mipSliceIndex)
            {
                RHI::StreamingImageMipSlice mipSlice;
                mipSlice.m_subresources = AZStd::span<const RHI::StreamingImageSubresourceData>(&mutableThis->m_subImageDatas[m_arraySize * mipSliceIndex], m_arraySize);
                mipSlice.m_subresourceLayout = m_subImageLayouts[mipSliceIndex];
                mutableThis->m_mipSlices.push_back(mipSlice);
            }

            return true;
        }

        void ImageMipChainAsset::CopyFrom(const ImageMipChainAsset& source)
        {
            m_mipLevels = source.m_mipLevels;
            m_arraySize = source.m_arraySize;
            m_mipToSubImageOffset = source.m_mipToSubImageOffset;
            m_subImageLayouts = source.m_subImageLayouts;
            m_subImageDataOffsets = source.m_subImageDataOffsets;
            m_imageData = source.m_imageData;
            m_directStoragePayload = source.m_directStoragePayload;

            Init();
        }

        void ImageMipChainAsset::Init()
        {
            const size_t subImageCount = m_mipLevels * m_arraySize;

            AZ_Assert(m_status != AssetStatus::Ready, "ImageMipChainAsset has already been initialized!");
            AZ_Assert(m_subImageDataOffsets.size() == subImageCount + 1, "Expected image data offsets vector to be subImageCount + 1");
            AZ_Assert(m_subImageDatas.empty(), "Expected sub-image data to be empty");

            // Sidecar DirectStorage assets keep CPU pixel storage empty until explicitly requested for fallback/inspection.
            if (m_imageData.empty() && m_directStoragePayload.IsValid())
            {
                return;
            }

            m_subImageDatas.resize(subImageCount);

            for (size_t subImageIndex = 0; subImageIndex < subImageCount; ++subImageIndex)
            {
                const uintptr_t ptrOffset = m_subImageDataOffsets[subImageIndex];
                const uintptr_t ptrBase = reinterpret_cast<uintptr_t>(m_imageData.data());
                m_subImageDatas[subImageIndex].m_data = reinterpret_cast<const void*>(ptrBase + ptrOffset);
            }

            for (uint16_t mipSliceIndex = 0; mipSliceIndex < m_mipLevels; ++mipSliceIndex)
            {
                RHI::StreamingImageMipSlice mipSlice;
                mipSlice.m_subresources = AZStd::span<const RHI::StreamingImageSubresourceData>(&m_subImageDatas[m_arraySize * mipSliceIndex], m_arraySize);
                mipSlice.m_subresourceLayout = m_subImageLayouts[mipSliceIndex];
                m_mipSlices.push_back(mipSlice);
            }
        }

        void ImageMipChainAsset::SetReady()
        {
            m_status = AssetStatus::Ready;
        }

        Data::AssetHandler::LoadResult ImageMipChainAssetHandler::LoadAssetData(
            const Data::Asset<Data::AssetData>& asset,
            AZStd::shared_ptr<Data::AssetDataStream> stream,
            const Data::AssetFilterCB& assetLoadFilterCB)
        {
            Data::AssetHandler::LoadResult result = Base::LoadAssetData(asset, stream, assetLoadFilterCB);
            if (result == Data::AssetHandler::LoadResult::LoadComplete)
            {
                asset.GetAs<ImageMipChainAsset>()->Init();
            }
            return result;
        }
    }
}
