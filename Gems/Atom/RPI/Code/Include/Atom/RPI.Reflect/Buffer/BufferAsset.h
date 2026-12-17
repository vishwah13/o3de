/*
 * Copyright (c) Contributors to the Open 3D Engine Project.
 * For complete copyright and license terms please see the LICENSE at the root of this distribution.
 *
 * SPDX-License-Identifier: Apache-2.0 OR MIT
 *
 */

#pragma once

#include <Atom/RHI.Reflect/BufferDescriptor.h>
#include <Atom/RHI.Reflect/BufferViewDescriptor.h>

#include <Atom/RPI.Public/Buffer/BufferSystemInterface.h>

#include <Atom/RPI.Reflect/Allocators.h>
#include <Atom/RPI.Reflect/Asset/AssetHandler.h>
#include <Atom/RPI.Reflect/Configuration.h>
#include <Atom/RPI.Reflect/ResourcePoolAsset.h>

#include <AzCore/std/containers/span.h>
#include <AzCore/std/containers/vector.h>
#include <AzCore/std/parallel/mutex.h>

#include <AzCore/Asset/AssetCommon.h>

namespace AZ
{
    class ReflectContext;

    namespace RPI
    {
        //! Describes one contiguous chunk inside a DirectStorage .dsbuf sidecar file.
        struct ATOM_RPI_REFLECT_API DirectStorageBufferChunkDesc
        {
            AZ_TYPE_INFO(DirectStorageBufferChunkDesc, "{74B8D410-12D3-41B5-A021-4E56E18F0C01}");
            static void Reflect(AZ::ReflectContext* context);

            uint64_t m_bufferOffset = 0;
            uint64_t m_fileOffset = 0;
            uint32_t m_compressedSize = 0;
            uint32_t m_uncompressedSize = 0;
            uint8_t m_compressionFormat = 0; // Maps to RHI::BufferCompressionFormat
        };

        //! Metadata referencing an external DirectStorage 1.4 (.dsbuf) sidecar payload.
        struct ATOM_RPI_REFLECT_API DirectStorageBufferPayloadDesc
        {
            AZ_TYPE_INFO(DirectStorageBufferPayloadDesc, "{3D76F14E-6E8F-4A98-8A61-65D5A3E7F202}");
            static void Reflect(AZ::ReflectContext* context);

            uint32_t m_sidecarSubId = 0;
            AZStd::vector<DirectStorageBufferChunkDesc> m_chunks;

            bool IsValid() const
            {
                return m_sidecarSubId != 0 && !m_chunks.empty();
            }
        };

        //! An asset representation of a buffer meant to be uploaded to the GPU.
        //! For example: vertex buffer, index buffer, etc
        class ATOM_RPI_REFLECT_API BufferAsset final
            : public Data::AssetData
        {
            friend class BufferAssetCreator;
            friend class BufferAssetHandler;

        public:
            static constexpr const char* DisplayName{ "BufferAsset" };
            static constexpr const char* Group{ "Buffer" };
            static constexpr const char* Extension{ "azbuffer" };
            static constexpr const char* DirectStorageExtension{ "dsbuf" };
            static constexpr uint32_t DirectStorageSubIdFlag{ 0x02000000u };

            static constexpr uint32_t MakeDirectStorageSubId(uint32_t bufferSubId)
            {
                return bufferSubId | DirectStorageSubIdFlag;
            }

            static AZ::Data::AssetType GetDirectStorageBlobAssetType()
            {
                return AZ::Data::AssetType("{5C9D7B22-8E11-4E49-9B3C-2F7A14D6B802}");
            }

            // The compression format on disk, should be decompressed upon loading
            enum class CompressionFormat : uint8_t
            {
                Uncompressed,
                Index,
                Vertex,
            };

            AZ_RTTI(BufferAsset, "{F6C5EA8A-1DB3-456E-B970-B6E2AB262AED}", Data::AssetData);
            AZ_CLASS_ALLOCATOR_DECL;

            static void Reflect(AZ::ReflectContext* context);

            BufferAsset() = default;
            ~BufferAsset() = default;

            AZStd::span<const uint8_t> GetBuffer() const;

            const RHI::BufferDescriptor& GetBufferDescriptor() const;

            //! Returns the descriptor for a view of the entire buffer
            const RHI::BufferViewDescriptor& GetBufferViewDescriptor() const;

            const Data::Asset<ResourcePoolAsset>& GetPoolAsset() const;

            CommonBufferPoolType GetCommonPoolType() const;
            
            const AZStd::string& GetName() const;

            const CompressionFormat GetCompressionFormat() const;

            //! Returns true if buffer bytes live in an external DirectStorage .dsbuf sidecar file.
            bool HasDirectStoragePayload() const;

            //! Returns the DirectStorage sidecar payload descriptor.
            const DirectStorageBufferPayloadDesc& GetDirectStoragePayload() const;

            //! Ensures CPU-side m_buffer is populated (decompressing from .dsbuf via Zstd if needed).
            bool EnsureCpuBufferLoaded() const;

        private:
            using Allocator = BufferAssetAllocator_for_std_t;

            // AssetData overrides...
            bool HandleAutoReload() override
            {
                // Automatic asset reloads via the AssetManager are disabled for Atom models and their dependent assets because reloads
                // need to happen in a specific order to refresh correctly. They require more complex code than what the default
                // AssetManager reloading provides. See ModelReloader() for the actual handling of asset reloads.
                // Models need to be loaded via the MeshFeatureProcessor to reload correctly, and reloads can be listened
                // to by using MeshFeatureProcessor::ConnectModelChangeEventHandler().
                return false;
            }

            // Called by asset creators to assign the asset to a ready state.
            void SetReady();

            AZStd::string m_name;

            AZStd::vector<uint8_t, Allocator> m_buffer;

            RHI::BufferDescriptor m_bufferDescriptor;

            RHI::BufferViewDescriptor m_bufferViewDescriptor;

            Data::Asset<ResourcePoolAsset> m_poolAsset{ Data::AssetLoadBehavior::PreLoad };

            CommonBufferPoolType m_poolType = CommonBufferPoolType::Invalid;

            CompressionFormat m_compressionFormat = CompressionFormat::Uncompressed;

            DirectStorageBufferPayloadDesc m_directStoragePayload;

            mutable AZStd::mutex m_cpuLoadMutex;
        };

        class ATOM_RPI_REFLECT_API BufferAssetHandler
            : public AssetHandler<BufferAsset>
        {
        public:
            AZ_CLASS_ALLOCATOR(BufferAssetHandler, AZ::SystemAllocator);

            Data::AssetHandler::LoadResult LoadAssetData(
                const AZ::Data::Asset<AZ::Data::AssetData>& asset,
                AZStd::shared_ptr<AZ::Data::AssetDataStream> stream,
                const AZ::Data::AssetFilterCB& assetLoadFilterCB) override;
        };
    } // namespace RPI
} // namespace AZ
