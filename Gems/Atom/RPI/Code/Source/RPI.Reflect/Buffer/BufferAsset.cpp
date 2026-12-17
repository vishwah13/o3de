/*
 * Copyright (c) Contributors to the Open 3D Engine Project.
 * For complete copyright and license terms please see the LICENSE at the root of this distribution.
 *
 * SPDX-License-Identifier: Apache-2.0 OR MIT
 *
 */

#include <Atom/RPI.Reflect/Buffer/BufferAsset.h>

#include <AzCore/Asset/AssetManagerBus.h>
#include <AzCore/Asset/AssetSerializer.h>
#include <AzCore/IO/FileIO.h>
#include <AzCore/IO/Path/Path.h>
#include <AzCore/RTTI/ReflectContext.h>
#include <AzCore/Serialization/Json/ByteStreamSerializer.h>
#include <AzCore/Serialization/Json/RegistrationContext.h>
#include <AzCore/Serialization/SerializeContext.h>
#include <meshoptimizer.h>
#include <zstd.h>

namespace AZ
{
    AZ_TYPE_INFO_SPECIALIZE(RPI::CommonBufferPoolType, "{E3FD19DF-4395-46FD-8092-D27BC73A3688}");
    AZ_TYPE_INFO_SPECIALIZE(RPI::BufferAsset::CompressionFormat, "{D6624140-8972-4356-9A88-56BA8DD24D0A}");

    namespace RPI
    {
        AZ_CLASS_ALLOCATOR_IMPL(BufferAsset, BufferAssetAllocator)

        void DirectStorageBufferChunkDesc::Reflect(ReflectContext* context)
        {
            if (auto* serializeContext = azrtti_cast<SerializeContext*>(context))
            {
                serializeContext->Class<DirectStorageBufferChunkDesc>()
                    ->Version(1)
                    ->Field("m_bufferOffset", &DirectStorageBufferChunkDesc::m_bufferOffset)
                    ->Field("m_fileOffset", &DirectStorageBufferChunkDesc::m_fileOffset)
                    ->Field("m_compressedSize", &DirectStorageBufferChunkDesc::m_compressedSize)
                    ->Field("m_uncompressedSize", &DirectStorageBufferChunkDesc::m_uncompressedSize)
                    ->Field("m_compressionFormat", &DirectStorageBufferChunkDesc::m_compressionFormat)
                    ;
            }
        }

        void DirectStorageBufferPayloadDesc::Reflect(ReflectContext* context)
        {
            if (auto* serializeContext = azrtti_cast<SerializeContext*>(context))
            {
                serializeContext->RegisterGenericType<AZStd::vector<DirectStorageBufferChunkDesc>>();

                serializeContext->Class<DirectStorageBufferPayloadDesc>()
                    ->Version(1)
                    ->Field("m_sidecarSubId", &DirectStorageBufferPayloadDesc::m_sidecarSubId)
                    ->Field("m_chunks", &DirectStorageBufferPayloadDesc::m_chunks)
                    ;
            }
        }

        void BufferAsset::Reflect(ReflectContext* context)
        {
            DirectStorageBufferChunkDesc::Reflect(context);
            DirectStorageBufferPayloadDesc::Reflect(context);

            if (auto* serializeContext = azrtti_cast<SerializeContext*>(context))
            {
                serializeContext->Class<BufferAsset>()
                    ->Version(5)
                    ->Field("Name", &BufferAsset::m_name)
                    ->Field("Buffer", &BufferAsset::m_buffer)
                    ->Field("BufferDescriptor", &BufferAsset::m_bufferDescriptor)
                    ->Field("BufferViewDescriptor", &BufferAsset::m_bufferViewDescriptor)
                    ->Field("BufferPoolAsset", &BufferAsset::m_poolAsset)
                    ->Field("CommonBufferPoolType", &BufferAsset::m_poolType)
                    ->Field("CompressionFormat", &BufferAsset::m_compressionFormat)
                    ->Field("DirectStoragePayload", &BufferAsset::m_directStoragePayload)
                    ;

                // register enum strings
                serializeContext->Enum<CommonBufferPoolType>()
                    ->Value("Constant", CommonBufferPoolType::Constant)
                    ->Value("StaticInputAssembly", CommonBufferPoolType::StaticInputAssembly)
                    ->Value("DynamicInputAssembly", CommonBufferPoolType::DynamicInputAssembly)
                    ->Value("ReadBack", CommonBufferPoolType::ReadBack)
                    ->Value("ReadWrite", CommonBufferPoolType::ReadWrite)
                    ->Value("ReadOnly", CommonBufferPoolType::ReadOnly)
                    ->Value("Indirect", CommonBufferPoolType::Indirect)
                    ->Value("Invalid", CommonBufferPoolType::Invalid)
                    ;
                serializeContext->Enum<BufferAsset::CompressionFormat>()
                    ->Value("Uncompressed", BufferAsset::CompressionFormat::Uncompressed)
                    ->Value("Index", BufferAsset::CompressionFormat::Index)
                    ->Value("Vertex", BufferAsset::CompressionFormat::Vertex)
                    ;
            }
            if (JsonRegistrationContext* jsonContext = azrtti_cast<JsonRegistrationContext*>(context))
            {
                jsonContext->Serializer<JsonByteStreamSerializer<Allocator>>()->HandlesType<AZStd::vector<uint8_t, Allocator>>();
            }
        }

        AZStd::span<const uint8_t> BufferAsset::GetBuffer() const
        {
            EnsureCpuBufferLoaded();
            return AZStd::span<const uint8_t>(m_buffer);
        }

        const RHI::BufferDescriptor& BufferAsset::GetBufferDescriptor() const
        {
            return m_bufferDescriptor;
        }

        const RHI::BufferViewDescriptor& BufferAsset::GetBufferViewDescriptor() const
        {
            return m_bufferViewDescriptor;
        }

        void BufferAsset::SetReady()
        {
            m_status = AssetStatus::Ready;
        }

        const Data::Asset<ResourcePoolAsset>& BufferAsset::GetPoolAsset() const
        {
            return m_poolAsset;
        }

        CommonBufferPoolType BufferAsset::GetCommonPoolType() const
        {
            return m_poolType;
        }

        const AZStd::string& BufferAsset::GetName() const
        {
            return m_name;
        }

        const BufferAsset::CompressionFormat BufferAsset::GetCompressionFormat() const
        {
            return m_compressionFormat;
        }

        bool BufferAsset::HasDirectStoragePayload() const
        {
            return m_directStoragePayload.IsValid();
        }

        const DirectStorageBufferPayloadDesc& BufferAsset::GetDirectStoragePayload() const
        {
            return m_directStoragePayload;
        }

        bool BufferAsset::EnsureCpuBufferLoaded() const
        {
            AZStd::lock_guard<AZStd::mutex> lock(m_cpuLoadMutex);
            if (!m_buffer.empty())
            {
                return true;
            }

            if (!m_directStoragePayload.IsValid() || m_bufferDescriptor.m_byteCount == 0)
            {
                return false;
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
                AZ_Error("BufferAsset", false, "Unable to locate DirectStorage buffer sidecar for '%s'.", m_name.c_str());
                return false;
            }

            const AZ::IO::FixedMaxPath productsPath = AZ::IO::FixedMaxPath("@products@") / sidecarRelPath;
            AZ::IO::HandleType handle = AZ::IO::InvalidHandle;
            if (!fileIO->Open(productsPath.c_str(), AZ::IO::OpenMode::ModeRead | AZ::IO::OpenMode::ModeBinary, handle))
            {
                AZ_Error("BufferAsset", false, "Failed to open DirectStorage buffer sidecar '%s' for CPU fallback.", productsPath.c_str());
                return false;
            }

            auto* mutableThis = const_cast<BufferAsset*>(this);
            mutableThis->m_buffer.resize_no_construct(m_bufferDescriptor.m_byteCount);
            AZStd::vector<uint8_t> compressedScratch;

            bool success = true;
            for (const DirectStorageBufferChunkDesc& chunk : m_directStoragePayload.m_chunks)
            {
                if (chunk.m_compressedSize == 0 ||
                    chunk.m_uncompressedSize == 0 ||
                    chunk.m_bufferOffset + chunk.m_uncompressedSize > mutableThis->m_buffer.size())
                {
                    success = false;
                    break;
                }

                if (!fileIO->Seek(handle, static_cast<AZ::IO::SizeType>(chunk.m_fileOffset), AZ::IO::SeekType::SeekFromStart))
                {
                    success = false;
                    break;
                }

                uint8_t* dstPtr = mutableThis->m_buffer.data() + chunk.m_bufferOffset;
                if (chunk.m_compressionFormat == static_cast<uint8_t>(RHI::BufferCompressionFormat::Zstd))
                {
                    compressedScratch.resize(chunk.m_compressedSize);
                    AZ::u64 bytesRead = 0;
                    if (!fileIO->Read(handle, compressedScratch.data(), chunk.m_compressedSize, true, &bytesRead) ||
                        bytesRead != chunk.m_compressedSize)
                    {
                        success = false;
                        break;
                    }

                    const size_t decodedSize = ZSTD_decompress(
                        dstPtr,
                        chunk.m_uncompressedSize,
                        compressedScratch.data(),
                        compressedScratch.size());
                    if (ZSTD_isError(decodedSize) || decodedSize != chunk.m_uncompressedSize)
                    {
                        AZ_Error("BufferAsset", false, "ZSTD_decompress failed for '%s': %s", sidecarRelPath.c_str(), ZSTD_getErrorName(decodedSize));
                        success = false;
                        break;
                    }
                }
                else
                {
                    AZ::u64 bytesRead = 0;
                    if (!fileIO->Read(handle, dstPtr, chunk.m_uncompressedSize, true, &bytesRead) ||
                        bytesRead != chunk.m_uncompressedSize)
                    {
                        success = false;
                        break;
                    }
                }
            }

            fileIO->Close(handle);

            if (!success)
            {
                mutableThis->m_buffer.clear();
                mutableThis->m_buffer.shrink_to_fit();
                return false;
            }

            return true;
        }

        Data::AssetHandler::LoadResult BufferAssetHandler::LoadAssetData(
                const AZ::Data::Asset<AZ::Data::AssetData>& asset,
                AZStd::shared_ptr<AZ::Data::AssetDataStream> stream,
                const AZ::Data::AssetFilterCB& assetLoadFilterCB)
        {
            // Decompress the buffer data upon loading
            if (Data::AssetHandler::LoadResult::LoadComplete == AssetHandler<BufferAsset>::LoadAssetData(asset, stream,
            assetLoadFilterCB))
            {
                BufferAsset* bufferAsset = asset.GetAs<BufferAsset>();
                if (bufferAsset->HasDirectStoragePayload() ||
                    bufferAsset->m_compressionFormat == BufferAsset::CompressionFormat::Uncompressed)
                {
                    return AZ::Data::AssetHandler::LoadResult::LoadComplete;
                }

                AZStd::vector<uint8_t, BufferAsset::Allocator>& buffer = bufferAsset->m_buffer;
                AZStd::vector<uint8_t, BufferAsset::Allocator> uncompressed(bufferAsset->m_bufferDescriptor.m_byteCount);

                size_t elementSize = bufferAsset->m_bufferViewDescriptor.m_elementSize;
                size_t elementCount = bufferAsset->m_bufferDescriptor.m_byteCount / elementSize;
                switch (bufferAsset->m_compressionFormat)
                {
                case BufferAsset::CompressionFormat::Index:
                {
                    if (0 == meshopt_decodeIndexBuffer(uncompressed.data(), elementCount, elementSize, buffer.data(), buffer.size()))
                    {
                        buffer = AZStd::move(uncompressed);
                        return AZ::Data::AssetHandler::LoadResult::LoadComplete;
                    }
                    AZ_Error("BufferAssetHandler", false, "Failure decompressing index buffer");
                    break;
                }
                case BufferAsset::CompressionFormat::Vertex:
                {
                    if (0 == meshopt_decodeVertexBuffer(uncompressed.data(), elementCount, elementSize, buffer.data(), buffer.size()))
                    {
                        buffer = AZStd::move(uncompressed);
                        return AZ::Data::AssetHandler::LoadResult::LoadComplete;
                    }
                    AZ_Error("BufferAssetHandler", false, "Failure decompressing vertex buffer");
                    break;
                }
                default: // Uncompressed
                    return AZ::Data::AssetHandler::LoadResult::LoadComplete;
                }
            }
            return AZ::Data::AssetHandler::LoadResult::Error;
        }
    } //namespace RPI
} // namespace AZ
