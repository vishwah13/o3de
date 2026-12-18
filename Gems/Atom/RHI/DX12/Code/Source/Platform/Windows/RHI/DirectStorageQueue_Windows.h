/*
 * Copyright (c) Contributors to the Open 3D Engine Project.
 * For complete copyright and license terms please see the LICENSE at the root of this distribution.
 *
 * SPDX-License-Identifier: Apache-2.0 OR MIT
 *
 */
#pragma once

#include <RHI/DX12.h>
#include <RHI/Fence.h>
#include <Atom/RHI/DeviceBufferPool.h>
#include <Atom/RHI/DeviceStreamingImagePool.h>

#include <AzCore/std/parallel/atomic.h>
#include <AzCore/std/parallel/mutex.h>
#include <AzCore/std/containers/queue.h>
#include <AzCore/std/containers/vector.h>

#if defined(AZ_DX12_USE_DIRECTSTORAGE)
struct IDStorageFactory1;
struct IDStorageQueue4;
struct IDStorageFile;
#endif

namespace AZ
{
    namespace DX12
    {
        class Device;

        //! Manages a Windows DirectStorage 1.4 queue for file-to-GPU streaming (including native Zstd decompression).
        class DirectStorageQueue final
        {
        public:
            DirectStorageQueue();
            ~DirectStorageQueue();

            AZ_DISABLE_COPY_MOVE(DirectStorageQueue);

            void Init(Device& device);
            void Shutdown();

            bool IsInitialized() const;
            bool IsUploadFinished(uint64_t fenceValue) const;
            void WaitForUpload(uint64_t fenceValue);

            //! Queues all strips/chunks described in request.m_directStorageSource directly from disk/archive to GPU texture memory.
            //! If tileMappingFence is non-null, waits on tileMappingFence >= tileMappingFenceValue before copying.
            //! Returns a monotonically increasing fence value (> 0) on success, or 0 if the request cannot be handled via DirectStorage.
            uint64_t QueueUpload(
                const RHI::DeviceStreamingImageExpandRequest& request,
                uint32_t residentMipBefore,
                ID3D12Fence* tileMappingFence,
                uint64_t tileMappingFenceValue);

            //! Queues all Zstd/raw buffer chunks described in request.m_directStorageSource directly into a DX12 buffer resource.
            //! Signals request.m_fenceToSignal (if set) as well as internal upload fence; returns fence value > 0 on success or 0 on fallback.
            uint64_t QueueBufferUpload(const RHI::DeviceBufferStreamRequest& request);

            void ProcessCallbacks(uint64_t fenceValue);

            uint64_t GetCompletedRequestCount() const;
            uint64_t GetTextureRequestCount() const;
            uint64_t GetBufferRequestCount() const;
            uint64_t GetGaclShuffledRequestCount() const;
            uint64_t GetCompressedBytesRead() const;
            uint64_t GetUncompressedBytesWritten() const;
            bool IsGaclShuffleSupported() const;
            const AZStd::string& GetZstdSupportString() const;

        private:
#if defined(AZ_DX12_USE_DIRECTSTORAGE)
            struct PendingUpload
            {
                DX12Ptr<IDStorageFile> m_file;
                RHI::CompleteCallback m_completeCallback;
                uint64_t m_fenceValue = 0;
                uint32_t m_requestCount = 0;
                uint32_t m_gaclShuffledCount = 0;
                bool m_isBufferUpload = false;
                uint64_t m_compressedBytes = 0;
                uint64_t m_uncompressedBytes = 0;
            };

            Device* m_device = nullptr;
            DX12Ptr<IDStorageFactory1> m_factory;
            DX12Ptr<IDStorageQueue4> m_queue;
            Fence m_uploadFence;
            FenceEvent m_uploadFenceEvent;

            AZStd::mutex m_submitMutex;
            AZStd::mutex m_callbackMutex;
            AZStd::queue<PendingUpload> m_pendingUploads;
#endif
            bool m_initialized = false;
            bool m_gaclShuffleSupported = false;
            AZStd::string m_zstdSupportString;
            AZStd::atomic<uint64_t> m_completedRequests{ 0 };
            AZStd::atomic<uint64_t> m_textureRequests{ 0 };
            AZStd::atomic<uint64_t> m_bufferRequests{ 0 };
            AZStd::atomic<uint64_t> m_gaclShuffledRequests{ 0 };
            AZStd::atomic<uint64_t> m_compressedBytesRead{ 0 };
            AZStd::atomic<uint64_t> m_uncompressedBytesWritten{ 0 };
        };
    } // namespace DX12
} // namespace AZ
