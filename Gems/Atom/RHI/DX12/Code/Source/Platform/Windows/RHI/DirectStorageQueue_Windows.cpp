/*
 * Copyright (c) Contributors to the Open 3D Engine Project.
 * For complete copyright and license terms please see the LICENSE at the root of this distribution.
 *
 * SPDX-License-Identifier: Apache-2.0 OR MIT
 *
 */

#include <RHI/DirectStorageQueue_Windows.h>
#include <RHI/Buffer.h>
#include <RHI/Device.h>
#include <RHI/Image.h>
#include <RHI/Conversions.h>

#include <Atom/RHI.Reflect/ImageSubresource.h>
#include <AzCore/Component/TickBus.h>
#include <AzCore/Console/IConsole.h>
#include <AzCore/Debug/Profiler.h>
#include <AzCore/std/algorithm.h>
#include <AzCore/std/string/conversions.h>

#if defined(AZ_DX12_USE_DIRECTSTORAGE)
#include <dstorage.h>
#endif

namespace AZ
{
    namespace DX12
    {
        AZ_CVAR(bool, r_dx12DirectStorage, true, nullptr, AZ::ConsoleFunctorFlags::Null,
            "Enable DirectStorage 1.4 file-to-GPU Zstd streaming on DX12");
        AZ_CVAR(bool, r_dx12DirectStorageGpuDecompression, true, nullptr, AZ::ConsoleFunctorFlags::Null,
            "Enable GPU compute Zstd decompression in DirectStorage 1.4 (false forces built-in CPU decompression)");
        AZ_CVAR(uint32_t, r_dx12DirectStorageStagingMB, 32, nullptr, AZ::ConsoleFunctorFlags::Null,
            "DirectStorage staging buffer size in MiB (clamped between 16 and 256)");

#if defined(AZ_DX12_USE_DIRECTSTORAGE)
        namespace
        {
            // Fixed CreatorID GUID for O3DE Atom DX12 DirectStorage 1.4 queues ("O3DEDS14").
            constexpr GUID O3deDirectStorageCreatorId =
            {
                0x4f334445, 0x4453, 0x3134, { 0x4f, 0x33, 0x44, 0x45, 0x44, 0x53, 0x31, 0x34 }
            };

            constexpr UINT16 DirectStorageQueueCapacity = 2048;

            AZStd::string FormatCompressionSupport(DSTORAGE_COMPRESSION_SUPPORT support)
            {
                if (support == DSTORAGE_COMPRESSION_SUPPORT_NONE)
                {
                    return "None";
                }
                AZStd::string flags;
                auto appendFlag = [&flags](const char* name)
                {
                    if (!flags.empty())
                    {
                        flags += "|";
                    }
                    flags += name;
                };
                if (support & DSTORAGE_COMPRESSION_SUPPORT_GPU_OPTIMIZED)
                {
                    appendFlag("GPU_OPTIMIZED");
                }
                if (support & DSTORAGE_COMPRESSION_SUPPORT_GPU_FALLBACK)
                {
                    appendFlag("GPU_FALLBACK");
                }
                if (support & DSTORAGE_COMPRESSION_SUPPORT_CPU_FALLBACK)
                {
                    appendFlag("CPU_FALLBACK");
                }
                if (support & DSTORAGE_COMPRESSION_SUPPORT_USES_COMPUTE_QUEUE)
                {
                    appendFlag("COMPUTE_QUEUE");
                }
                if (support & DSTORAGE_COMPRESSION_SUPPORT_USES_COPY_QUEUE)
                {
                    appendFlag("COPY_QUEUE");
                }
                return flags;
            }

            DSTORAGE_GACL_SHUFFLE_TRANSFORM_TYPE ToDStorageGaclTransform(RHI::StreamingImageGaclTransformType type)
            {
                switch (type)
                {
                case RHI::StreamingImageGaclTransformType::BC1:
                    return DSTORAGE_GACL_SHUFFLE_TRANSFORM_BC1;
                case RHI::StreamingImageGaclTransformType::BC3:
                    return DSTORAGE_GACL_SHUFFLE_TRANSFORM_BC3;
                case RHI::StreamingImageGaclTransformType::BC4:
                    return DSTORAGE_GACL_SHUFFLE_TRANSFORM_BC4;
                case RHI::StreamingImageGaclTransformType::BC5:
                    return DSTORAGE_GACL_SHUFFLE_TRANSFORM_BC5;
                case RHI::StreamingImageGaclTransformType::BC7:
                    return DSTORAGE_GACL_SHUFFLE_TRANSFORM_BC7;
                case RHI::StreamingImageGaclTransformType::None:
                default:
                    return DSTORAGE_GACL_SHUFFLE_TRANSFORM_NONE;
                }
            }
        } // namespace

        static DirectStorageQueue* s_activeDirectStorageQueue = nullptr;

        static void ConsoleDirectStorageStats(const AZ::ConsoleCommandContainer&)
        {
            if (s_activeDirectStorageQueue && s_activeDirectStorageQueue->IsInitialized())
            {
                AZ_Printf(
                    "DX12::DirectStorage",
                    "Stats: completedRequests=%llu (textureRequests=%llu, bufferRequests=%llu, gaclShuffledRequests=%llu), compressedBytesRead=%llu, uncompressedBytesWritten=%llu, ZstdSupport=%s, gaclShuffle=%s, gpuDecomp=%s, staging=%u MiB",
                    static_cast<unsigned long long>(s_activeDirectStorageQueue->GetCompletedRequestCount()),
                    static_cast<unsigned long long>(s_activeDirectStorageQueue->GetTextureRequestCount()),
                    static_cast<unsigned long long>(s_activeDirectStorageQueue->GetBufferRequestCount()),
                    static_cast<unsigned long long>(s_activeDirectStorageQueue->GetGaclShuffledRequestCount()),
                    static_cast<unsigned long long>(s_activeDirectStorageQueue->GetCompressedBytesRead()),
                    static_cast<unsigned long long>(s_activeDirectStorageQueue->GetUncompressedBytesWritten()),
                    s_activeDirectStorageQueue->GetZstdSupportString().c_str(),
                    s_activeDirectStorageQueue->IsGaclShuffleSupported() ? "enabled" : "disabled",
                    r_dx12DirectStorageGpuDecompression ? "enabled" : "disabled",
                    static_cast<unsigned int>(r_dx12DirectStorageStagingMB));
            }
            else
            {
                AZ_Printf("DX12::DirectStorage", "Stats: DirectStorageQueue is not initialized (disabled or unsupported).");
            }
        }

        AZ_CONSOLEFREEFUNC("r_dx12DirectStorageStats", ConsoleDirectStorageStats, AZ::ConsoleFunctorFlags::Null,
            "Prints DirectStorage 1.4 queue telemetry counters");

        DirectStorageQueue::DirectStorageQueue()
            : m_uploadFenceEvent("DirectStorageUploadFence")
        {
        }

        DirectStorageQueue::~DirectStorageQueue()
        {
            Shutdown();
        }

        void DirectStorageQueue::Init(Device& device)
        {
            if (m_initialized)
            {
                return;
            }

            if (!r_dx12DirectStorage)
            {
                AZ_Printf("DX12::DirectStorage", "DirectStorage 1.4 disabled via r_dx12DirectStorage=0.");
                return;
            }

            m_device = &device;

            DSTORAGE_CONFIGURATION2 config2 = {};
            config2.DisableGpuDecompression = !static_cast<bool>(r_dx12DirectStorageGpuDecompression);
            config2.CreatorID = O3deDirectStorageCreatorId;
            HRESULT hr = DStorageSetConfiguration2(&config2);
            if (FAILED(hr) && hr != E_DSTORAGE_STAGING_BUFFER_LOCKED)
            {
                AZ_Warning("DX12::DirectStorage", false, "DStorageSetConfiguration2 failed with HRESULT 0x%08X.", static_cast<unsigned int>(hr));
            }

            hr = DStorageGetFactory(IID_PPV_ARGS(m_factory.ReleaseAndGetAddressOf()));
            if (FAILED(hr) || !m_factory)
            {
                AZ_Warning("DX12::DirectStorage", false, "DStorageGetFactory(IDStorageFactory1) failed (0x%08X). Falling back to CPU streaming.", static_cast<unsigned int>(hr));
                m_device = nullptr;
                return;
            }

            if (RHI::Validation::IsEnabled())
            {
                m_factory->SetDebugFlags(DSTORAGE_DEBUG_SHOW_ERRORS | DSTORAGE_DEBUG_RECORD_OBJECT_NAMES);
            }

            const uint32_t stagingMB = AZStd::clamp(static_cast<uint32_t>(r_dx12DirectStorageStagingMB), 16u, 256u);
            hr = m_factory->SetStagingBufferSize(stagingMB * 1024u * 1024u);
            if (FAILED(hr) && hr != E_DSTORAGE_STAGING_BUFFER_LOCKED)
            {
                AZ_Warning("DX12::DirectStorage", false, "SetStagingBufferSize(%u MiB) returned 0x%08X.", stagingMB, static_cast<unsigned int>(hr));
            }

            DSTORAGE_QUEUE_DESC1 queueDesc = {};
            queueDesc.SourceType = DSTORAGE_REQUEST_SOURCE_FILE;
            queueDesc.Capacity = DirectStorageQueueCapacity;
            queueDesc.Priority = DSTORAGE_PRIORITY_NORMAL;
            queueDesc.Name = "O3DE_Atom_DX12_DirectStorage_Zstd";
            queueDesc.Device = device.GetDevice();
            queueDesc.CompressionFormat = DSTORAGE_COMPRESSION_FORMAT_ZSTD;
            queueDesc.UsesGaclShuffleTransform = TRUE;

            hr = m_factory->CreateQueue1(&queueDesc, IID_PPV_ARGS(m_queue.ReleaseAndGetAddressOf()));
            if (FAILED(hr) || !m_queue)
            {
                AZ_Warning(
                    "DX12::DirectStorage",
                    false,
                    "IDStorageFactory1::CreateQueue1(Zstd+GACL) failed (0x%08X). Retrying without GACL shuffle transforms.",
                    static_cast<unsigned int>(hr));
                queueDesc.UsesGaclShuffleTransform = FALSE;
                hr = m_factory->CreateQueue1(&queueDesc, IID_PPV_ARGS(m_queue.ReleaseAndGetAddressOf()));
            }
            if (FAILED(hr) || !m_queue)
            {
                AZ_Warning("DX12::DirectStorage", false, "IDStorageFactory1::CreateQueue1(Zstd) failed (0x%08X). Falling back to CPU streaming.", static_cast<unsigned int>(hr));
                m_factory.Reset();
                m_device = nullptr;
                return;
            }

            if (m_uploadFence.Init(device.GetDevice(), RHI::FenceState::Signaled) != RHI::ResultCode::Success)
            {
                AZ_Warning("DX12::DirectStorage", false, "Failed to initialize DirectStorage upload fence. Falling back to CPU streaming.");
                m_queue.Reset();
                m_factory.Reset();
                m_device = nullptr;
                return;
            }

            const DSTORAGE_COMPRESSION_SUPPORT zstdSupport = m_queue->GetCompressionSupport(DSTORAGE_COMPRESSION_FORMAT_ZSTD);
            DSTORAGE_QUEUE_INFO1 queueInfo = {};
            m_queue->Query1(&queueInfo);

            m_zstdSupportString = FormatCompressionSupport(zstdSupport);
            m_gaclShuffleSupported = (queueInfo.Desc.UsesGaclShuffleTransform != FALSE);
            m_initialized = true;
            s_activeDirectStorageQueue = this;

            AZ_Printf(
                "DX12::DirectStorage",
                "Initialized DirectStorage 1.4 (SDK=%d, capacity=%u, staging=%u MiB, gpuDecomp=%s, gaclShuffle=%s, ZstdSupport=%s, compressionFmt=%u)",
                DSTORAGE_SDK_VERSION,
                static_cast<unsigned int>(queueInfo.Desc.Capacity),
                stagingMB,
                r_dx12DirectStorageGpuDecompression ? "enabled" : "disabled",
                m_gaclShuffleSupported ? "enabled" : "disabled",
                m_zstdSupportString.c_str(),
                static_cast<unsigned int>(queueInfo.Desc.CompressionFormat));
        }

        void DirectStorageQueue::Shutdown()
        {
            if (!m_initialized)
            {
                return;
            }

            if (s_activeDirectStorageQueue == this)
            {
                s_activeDirectStorageQueue = nullptr;
            }

            const uint64_t pendingFence = m_uploadFence.GetPendingValue();
            if (pendingFence > 0)
            {
                WaitForUpload(pendingFence);
            }
            ProcessCallbacks(uint64_t(-1));

            {
                AZStd::lock_guard<AZStd::mutex> lock(m_callbackMutex);
                while (!m_pendingUploads.empty())
                {
                    m_pendingUploads.pop();
                }
            }

            m_queue.Reset();
            m_factory.Reset();
            m_uploadFence.Shutdown();
            m_device = nullptr;
            m_gaclShuffleSupported = false;
            m_initialized = false;
        }

        bool DirectStorageQueue::IsInitialized() const
        {
            return m_initialized && static_cast<bool>(r_dx12DirectStorage);
        }

        bool DirectStorageQueue::IsUploadFinished(uint64_t fenceValue) const
        {
            if (!m_initialized || fenceValue == 0)
            {
                return true;
            }
            const uint64_t completedValue = m_uploadFence.GetCompletedValue();
            if (completedValue == UINT64_MAX)
            {
                return true;
            }
            return completedValue >= fenceValue;
        }

        void DirectStorageQueue::WaitForUpload(uint64_t fenceValue)
        {
            AZ_PROFILE_SCOPE(RHI, "DirectStorageQueue: WaitForUpload");
            if (!m_initialized || fenceValue == 0)
            {
                return;
            }

            if (!IsUploadFinished(fenceValue))
            {
                m_uploadFence.Wait(m_uploadFenceEvent, fenceValue);
            }
            ProcessCallbacks(fenceValue);
        }

        uint64_t DirectStorageQueue::QueueUpload(
            const RHI::DeviceStreamingImageExpandRequest& request,
            uint32_t residentMipBefore,
            ID3D12Fence* tileMappingFence,
            uint64_t tileMappingFenceValue)
        {
            AZ_PROFILE_SCOPE(RHI, "DirectStorageQueue: QueueUpload");

            if (!IsInitialized() || !request.m_image || !request.m_directStorageSource.IsValid())
            {
                return 0;
            }

            const RHI::StreamingImageDirectStorageSource& source = request.m_directStorageSource;
            Image& image = static_cast<Image&>(*request.m_image);
            ID3D12Resource* imageResource = image.GetMemoryView().GetMemory();
            if (!imageResource)
            {
                return 0;
            }

            AZStd::wstring wideFilePath;
            AZStd::to_wstring(wideFilePath, source.m_filePath);
            if (wideFilePath.empty())
            {
                return 0;
            }

            DX12Ptr<IDStorageFile> dsFile;
            const HRESULT openHr = m_factory->OpenFile(wideFilePath.c_str(), IID_PPV_ARGS(dsFile.GetAddressOf()));
            if (FAILED(openHr) || !dsFile)
            {
                AZ_Warning(
                    "DX12::DirectStorage",
                    false,
                    "IDStorageFactory1::OpenFile failed for '%s' (0x%08X). Falling back to CPU streaming.",
                    source.m_filePath.c_str(),
                    static_cast<unsigned int>(openHr));
                return 0;
            }

            const RHI::ImageDescriptor& imageDesc = image.GetDescriptor();
            const uint32_t arraySize = imageDesc.m_arraySize;
            const uint16_t imageMipLevels = imageDesc.m_mipLevels;
            const D3D12_RESOURCE_DESC resourceDesc = imageResource->GetDesc();

            AZStd::vector<DSTORAGE_REQUEST> dsRequests;
            dsRequests.reserve(source.m_chunks.size());

            uint64_t totalCompressedBytes = 0;
            uint64_t totalUncompressedBytes = 0;
            uint32_t totalGaclShuffledRequests = 0;

            for (const RHI::StreamingImageDirectStorageChunk& chunk : source.m_chunks)
            {
                if (chunk.m_mipSlice >= source.m_mipSliceCount || chunk.m_compressedSize == 0 || chunk.m_uncompressedSize == 0)
                {
                    AZ_Warning("DX12::DirectStorage", false, "Invalid DirectStorage chunk metadata for '%s'.", source.m_filePath.c_str());
                    return 0;
                }

                const uint32_t curMip = residentMipBefore - source.m_mipSliceCount + chunk.m_mipSlice;
                if (curMip >= imageMipLevels || chunk.m_arraySlice >= arraySize)
                {
                    return 0;
                }

                const RHI::DeviceImageSubresourceLayout blockLayout =
                    RHI::GetImageSubresourceLayout(imageDesc, RHI::ImageSubresource(static_cast<uint16_t>(curMip), chunk.m_arraySlice));
                const uint32_t mipWidth = AZStd::max(1u, imageDesc.m_size.m_width >> curMip);
                const uint32_t mipHeight = AZStd::max(1u, imageDesc.m_size.m_height >> curMip);
                const uint32_t blockWidth = AZStd::max(1u, blockLayout.m_blockElementWidth);
                const uint32_t blockHeight = AZStd::max(1u, blockLayout.m_blockElementHeight);

                const uint32_t clampedBottom = AZStd::min(chunk.m_bottomTexel, mipHeight);
                if (clampedBottom <= chunk.m_topTexel)
                {
                    return 0;
                }

                D3D12_RESOURCE_DESC stripDesc = resourceDesc;
                stripDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
                stripDesc.Width = mipWidth;
                stripDesc.Height = clampedBottom - chunk.m_topTexel;
                stripDesc.DepthOrArraySize = 1;
                stripDesc.MipLevels = 1;
                stripDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;

                D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint = {};
                UINT numRows = 0;
                UINT64 rowSizeInBytes = 0;
                UINT64 expectedTotalBytes = 0;
                m_device->GetDevice()->GetCopyableFootprints(&stripDesc, 0, 1, 0, &footprint, &numRows, &rowSizeInBytes, &expectedTotalBytes);

                if (footprint.Footprint.RowPitch != chunk.m_rowPitch || expectedTotalBytes != chunk.m_uncompressedSize)
                {
                    AZ_Warning(
                        "DX12::DirectStorage",
                        false,
                        "Footprint mismatch for '%s' mip=%u (expected rowPitch=%u/bytes=%llu, got %u/%u).",
                        source.m_filePath.c_str(),
                        curMip,
                        footprint.Footprint.RowPitch,
                        static_cast<unsigned long long>(expectedTotalBytes),
                        chunk.m_rowPitch,
                        chunk.m_uncompressedSize);
                    return 0;
                }

                DSTORAGE_REQUEST dsReq = {};
                dsReq.Options.SourceType = DSTORAGE_REQUEST_SOURCE_FILE;
                dsReq.Options.DestinationType = DSTORAGE_REQUEST_DESTINATION_TEXTURE_REGION;
                dsReq.Options.CompressionFormat =
                    (chunk.m_compressionFormat == RHI::StreamingImageCompressionFormat::Zstd)
                    ? DSTORAGE_COMPRESSION_FORMAT_ZSTD
                    : DSTORAGE_COMPRESSION_FORMAT_NONE;
                const DSTORAGE_GACL_SHUFFLE_TRANSFORM_TYPE gaclTransform =
                    (dsReq.Options.CompressionFormat == DSTORAGE_COMPRESSION_FORMAT_ZSTD)
                    ? ToDStorageGaclTransform(chunk.m_gaclTransformType)
                    : DSTORAGE_GACL_SHUFFLE_TRANSFORM_NONE;
                if (gaclTransform != DSTORAGE_GACL_SHUFFLE_TRANSFORM_NONE && !m_gaclShuffleSupported)
                {
                    AZ_Warning(
                        "DX12::DirectStorage",
                        false,
                        "Texture '%s' requires GACL transform %u, which is unsupported on this DirectStorage queue; falling back to CPU.",
                        source.m_filePath.c_str(),
                        static_cast<unsigned int>(gaclTransform));
                    return 0;
                }
                dsReq.Options.GaclTransformType = gaclTransform;
                if (gaclTransform != DSTORAGE_GACL_SHUFFLE_TRANSFORM_NONE)
                {
                    ++totalGaclShuffledRequests;
                }

                dsReq.Source.File.Source = dsFile.Get();
                dsReq.Source.File.Offset = chunk.m_fileOffset;
                dsReq.Source.File.Size = chunk.m_compressedSize;

                dsReq.Destination.Texture.Resource = imageResource;
                dsReq.Destination.Texture.SubresourceIndex =
                    D3D12CalcSubresource(curMip, chunk.m_arraySlice, 0, imageMipLevels, arraySize);
                dsReq.Destination.Texture.Region.left = 0;
                dsReq.Destination.Texture.Region.top = chunk.m_topTexel;
                dsReq.Destination.Texture.Region.front = chunk.m_depthSlice;
                dsReq.Destination.Texture.Region.right = RHI::AlignUp(mipWidth, blockWidth);
                dsReq.Destination.Texture.Region.bottom = RHI::AlignUp(clampedBottom, blockHeight);
                dsReq.Destination.Texture.Region.back = chunk.m_depthSlice + 1u;

                dsReq.UncompressedSize = chunk.m_uncompressedSize;
                dsReq.Name = image.GetName().GetCStr();

                dsRequests.push_back(dsReq);
                totalCompressedBytes += chunk.m_compressedSize;
                totalUncompressedBytes += chunk.m_uncompressedSize;
            }

            if (dsRequests.empty())
            {
                return 0;
            }

            uint64_t fenceValue = 0;
            {
                AZStd::lock_guard<AZStd::mutex> submitLock(m_submitMutex);

                constexpr uint32_t maxBatch = DirectStorageQueueCapacity - 2u;
                const uint32_t totalRequests = static_cast<uint32_t>(dsRequests.size());
                uint32_t cursor = 0;

                while (cursor < totalRequests)
                {
                    const uint32_t batchCount = AZStd::min(maxBatch, totalRequests - cursor);
                    ID3D12Fence* waitFence = (cursor == 0) ? tileMappingFence : nullptr;
                    const uint64_t waitVal = (cursor == 0) ? tileMappingFenceValue : 0;

                    m_queue->EnqueueRequests(
                        dsRequests.data() + cursor,
                        batchCount,
                        waitFence,
                        waitVal,
                        DSTORAGE_ENQUEUE_REQUEST_FLAG_NONE);

                    cursor += batchCount;
                    if (cursor < totalRequests)
                    {
                        m_queue->Submit();
                    }
                }

                fenceValue = m_uploadFence.Increment();
                m_queue->EnqueueSignal(m_uploadFence.Get(), fenceValue);
                m_queue->Submit();

                if (!request.m_waitForUpload || dsFile)
                {
                    AZStd::lock_guard<AZStd::mutex> cbLock(m_callbackMutex);
                    PendingUpload entry;
                    entry.m_file = dsFile;
                    entry.m_completeCallback = request.m_waitForUpload ? RHI::CompleteCallback{} : request.m_completeCallback;
                    entry.m_fenceValue = fenceValue;
                    entry.m_requestCount = totalRequests;
                    entry.m_gaclShuffledCount = totalGaclShuffledRequests;
                    entry.m_isBufferUpload = false;
                    entry.m_compressedBytes = totalCompressedBytes;
                    entry.m_uncompressedBytes = totalUncompressedBytes;
                    m_pendingUploads.push(AZStd::move(entry));
                }
            }

            if (request.m_waitForUpload)
            {
                WaitForUpload(fenceValue);
                if (request.m_completeCallback)
                {
                    request.m_completeCallback();
                }
            }
            else
            {
                AZ::SystemTickBus::QueueFunction([this] { ProcessCallbacks(uint64_t(-1)); });
            }

            return fenceValue;
        }

        uint64_t DirectStorageQueue::QueueBufferUpload(const RHI::DeviceBufferStreamRequest& request)
        {
            AZ_PROFILE_SCOPE(RHI, "DirectStorageQueue: QueueBufferUpload");

            if (!IsInitialized() || !request.m_buffer || !request.m_directStorageSource.IsValid())
            {
                return 0;
            }

            const RHI::BufferDirectStorageSource& source = request.m_directStorageSource;
            Buffer& buffer = static_cast<Buffer&>(*request.m_buffer);
            const MemoryView& memoryView = buffer.GetMemoryView();
            ID3D12Resource* dx12Buffer = memoryView.GetMemory();
            if (!dx12Buffer)
            {
                return 0;
            }

            AZStd::wstring wideFilePath;
            AZStd::to_wstring(wideFilePath, source.m_filePath);
            if (wideFilePath.empty())
            {
                return 0;
            }

            DX12Ptr<IDStorageFile> dsFile;
            const HRESULT openHr = m_factory->OpenFile(wideFilePath.c_str(), IID_PPV_ARGS(dsFile.GetAddressOf()));
            if (FAILED(openHr) || !dsFile)
            {
                AZ_Warning(
                    "DX12::DirectStorage",
                    false,
                    "IDStorageFactory1::OpenFile failed for buffer sidecar '%s' (0x%08X). Falling back to CPU streaming.",
                    source.m_filePath.c_str(),
                    static_cast<unsigned int>(openHr));
                return 0;
            }

            const uint64_t baseGpuOffset = memoryView.GetOffset() + request.m_byteOffset;
            AZStd::vector<DSTORAGE_REQUEST> dsRequests;
            dsRequests.reserve(source.m_chunks.size());

            uint64_t totalCompressedBytes = 0;
            uint64_t totalUncompressedBytes = 0;

            for (const RHI::BufferDirectStorageChunk& chunk : source.m_chunks)
            {
                if (chunk.m_compressedSize == 0 ||
                    chunk.m_uncompressedSize == 0 ||
                    chunk.m_bufferOffset + chunk.m_uncompressedSize > request.m_byteCount)
                {
                    AZ_Warning(
                        "DX12::DirectStorage",
                        false,
                        "Invalid DirectStorage buffer chunk range for '%s' (offset=%llu size=%u byteCount=%zu).",
                        source.m_filePath.c_str(),
                        static_cast<unsigned long long>(chunk.m_bufferOffset),
                        chunk.m_uncompressedSize,
                        request.m_byteCount);
                    return 0;
                }

                DSTORAGE_REQUEST dsReq = {};
                dsReq.Options.SourceType = DSTORAGE_REQUEST_SOURCE_FILE;
                dsReq.Options.DestinationType = DSTORAGE_REQUEST_DESTINATION_BUFFER;
                dsReq.Options.CompressionFormat =
                    (chunk.m_compressionFormat == RHI::BufferCompressionFormat::Zstd)
                    ? DSTORAGE_COMPRESSION_FORMAT_ZSTD
                    : DSTORAGE_COMPRESSION_FORMAT_NONE;
                dsReq.Options.GaclTransformType = DSTORAGE_GACL_SHUFFLE_TRANSFORM_NONE;

                dsReq.Source.File.Source = dsFile.Get();
                dsReq.Source.File.Offset = chunk.m_fileOffset;
                dsReq.Source.File.Size = chunk.m_compressedSize;

                dsReq.Destination.Buffer.Resource = dx12Buffer;
                dsReq.Destination.Buffer.Offset = baseGpuOffset + chunk.m_bufferOffset;
                dsReq.Destination.Buffer.Size = chunk.m_uncompressedSize;

                dsReq.UncompressedSize = chunk.m_uncompressedSize;
                dsReq.Name = buffer.GetName().GetCStr();

                dsRequests.push_back(dsReq);
                totalCompressedBytes += chunk.m_compressedSize;
                totalUncompressedBytes += chunk.m_uncompressedSize;
            }

            if (dsRequests.empty())
            {
                return 0;
            }

            ID3D12Fence* dx12FenceToSignal = nullptr;
            uint64_t dx12FenceToSignalValue = 0;
            if (request.m_fenceToSignal)
            {
                Fence& fence = static_cast<FenceImpl&>(*request.m_fenceToSignal).Get();
                dx12FenceToSignal = fence.Get();
                dx12FenceToSignalValue = fence.GetPendingValue();
            }

            uint64_t fenceValue = 0;
            {
                AZStd::lock_guard<AZStd::mutex> submitLock(m_submitMutex);

                constexpr uint32_t maxBatch = DirectStorageQueueCapacity - 2u;
                const uint32_t totalRequests = static_cast<uint32_t>(dsRequests.size());
                uint32_t cursor = 0;

                while (cursor < totalRequests)
                {
                    const uint32_t batchCount = AZStd::min(maxBatch, totalRequests - cursor);
                    m_queue->EnqueueRequests(
                        dsRequests.data() + cursor,
                        batchCount,
                        nullptr,
                        0,
                        DSTORAGE_ENQUEUE_REQUEST_FLAG_NONE);

                    cursor += batchCount;
                    if (cursor < totalRequests)
                    {
                        m_queue->Submit();
                    }
                }

                if (dx12FenceToSignal)
                {
                    m_queue->EnqueueSignal(dx12FenceToSignal, dx12FenceToSignalValue);
                }

                fenceValue = m_uploadFence.Increment();
                m_queue->EnqueueSignal(m_uploadFence.Get(), fenceValue);
                m_queue->Submit();

                {
                    AZStd::lock_guard<AZStd::mutex> cbLock(m_callbackMutex);
                    PendingUpload entry;
                    entry.m_file = dsFile;
                    entry.m_fenceValue = fenceValue;
                    entry.m_requestCount = totalRequests;
                    entry.m_isBufferUpload = true;
                    entry.m_compressedBytes = totalCompressedBytes;
                    entry.m_uncompressedBytes = totalUncompressedBytes;
                    m_pendingUploads.push(AZStd::move(entry));
                }
            }

            AZ::SystemTickBus::QueueFunction([this] { ProcessCallbacks(uint64_t(-1)); });
            return fenceValue;
        }

        void DirectStorageQueue::ProcessCallbacks(uint64_t fenceValue)
        {
            AZ_PROFILE_SCOPE(RHI, "DirectStorageQueue: ProcessCallbacks");
            if (!m_initialized)
            {
                return;
            }

            if (m_queue)
            {
                DSTORAGE_ERROR_RECORD errorRecord = {};
                m_queue->RetrieveErrorRecord(&errorRecord);
                if (errorRecord.FailureCount > 0)
                {
                    AZ_Error(
                        "DX12::DirectStorage",
                        false,
                        "DirectStorage reported %u failed request(s); first failure HRESULT=0x%08X commandType=%d request='%s'",
                        errorRecord.FailureCount,
                        static_cast<unsigned int>(errorRecord.FirstFailure.HResult),
                        static_cast<int>(errorRecord.FirstFailure.CommandType),
                        errorRecord.FirstFailure.CommandType == DSTORAGE_COMMAND_TYPE_REQUEST
                            ? errorRecord.FirstFailure.Request.RequestName
                            : "");
                }
            }

            AZStd::vector<PendingUpload> completed;
            bool hasRemaining = false;
            bool deviceRemoved = false;
            {
                AZStd::lock_guard<AZStd::mutex> lock(m_callbackMutex);
                const uint64_t completedValue = m_uploadFence.GetCompletedValue();
                if (completedValue == UINT64_MAX)
                {
                    deviceRemoved = true;
                }
                else
                {
                    const uint64_t limit = AZStd::min(completedValue, fenceValue);

                    while (!m_pendingUploads.empty() && m_pendingUploads.front().m_fenceValue <= limit)
                    {
                        completed.push_back(AZStd::move(m_pendingUploads.front()));
                        m_pendingUploads.pop();
                    }
                    hasRemaining = !m_pendingUploads.empty();
                }
            }

            if (deviceRemoved)
            {
                AZ_Error(
                    "DX12::DirectStorage",
                    false,
                    "DirectStorage upload fence reported DEVICE_REMOVED (UINT64_MAX); retaining in-flight file handles.");
                return;
            }

            for (PendingUpload& item : completed)
            {
                m_completedRequests.fetch_add(item.m_requestCount, AZStd::memory_order_relaxed);
                if (item.m_isBufferUpload)
                {
                    m_bufferRequests.fetch_add(item.m_requestCount, AZStd::memory_order_relaxed);
                }
                else
                {
                    m_textureRequests.fetch_add(item.m_requestCount, AZStd::memory_order_relaxed);
                    if (item.m_gaclShuffledCount > 0)
                    {
                        m_gaclShuffledRequests.fetch_add(item.m_gaclShuffledCount, AZStd::memory_order_relaxed);
                    }
                }
                m_compressedBytesRead.fetch_add(item.m_compressedBytes, AZStd::memory_order_relaxed);
                m_uncompressedBytesWritten.fetch_add(item.m_uncompressedBytes, AZStd::memory_order_relaxed);
                if (item.m_completeCallback)
                {
                    item.m_completeCallback();
                }
                item.m_file.Reset();
            }

            if (hasRemaining)
            {
                AZ::SystemTickBus::QueueFunction([this] { ProcessCallbacks(uint64_t(-1)); });
            }
        }

        uint64_t DirectStorageQueue::GetCompletedRequestCount() const
        {
            return m_completedRequests.load(AZStd::memory_order_relaxed);
        }

        uint64_t DirectStorageQueue::GetTextureRequestCount() const
        {
            return m_textureRequests.load(AZStd::memory_order_relaxed);
        }

        uint64_t DirectStorageQueue::GetBufferRequestCount() const
        {
            return m_bufferRequests.load(AZStd::memory_order_relaxed);
        }

        uint64_t DirectStorageQueue::GetGaclShuffledRequestCount() const
        {
            return m_gaclShuffledRequests.load(AZStd::memory_order_relaxed);
        }

        uint64_t DirectStorageQueue::GetCompressedBytesRead() const
        {
            return m_compressedBytesRead.load(AZStd::memory_order_relaxed);
        }

        uint64_t DirectStorageQueue::GetUncompressedBytesWritten() const
        {
            return m_uncompressedBytesWritten.load(AZStd::memory_order_relaxed);
        }

        bool DirectStorageQueue::IsGaclShuffleSupported() const
        {
            return m_gaclShuffleSupported;
        }

        const AZStd::string& DirectStorageQueue::GetZstdSupportString() const
        {
            return m_zstdSupportString;
        }

#else // !AZ_DX12_USE_DIRECTSTORAGE

        DirectStorageQueue::DirectStorageQueue() = default;
        DirectStorageQueue::~DirectStorageQueue() = default;
        void DirectStorageQueue::Init(Device&) {}
        void DirectStorageQueue::Shutdown() {}
        bool DirectStorageQueue::IsInitialized() const { return false; }
        bool DirectStorageQueue::IsUploadFinished(uint64_t) const { return true; }
        void DirectStorageQueue::WaitForUpload(uint64_t) {}
        uint64_t DirectStorageQueue::QueueUpload(const RHI::DeviceStreamingImageExpandRequest&, uint32_t, ID3D12Fence*, uint64_t) { return 0; }
        uint64_t DirectStorageQueue::QueueBufferUpload(const RHI::DeviceBufferStreamRequest&) { return 0; }
        void DirectStorageQueue::ProcessCallbacks(uint64_t) {}
        uint64_t DirectStorageQueue::GetCompletedRequestCount() const { return 0; }
        uint64_t DirectStorageQueue::GetTextureRequestCount() const { return 0; }
        uint64_t DirectStorageQueue::GetBufferRequestCount() const { return 0; }
        uint64_t DirectStorageQueue::GetGaclShuffledRequestCount() const { return 0; }
        uint64_t DirectStorageQueue::GetCompressedBytesRead() const { return 0; }
        uint64_t DirectStorageQueue::GetUncompressedBytesWritten() const { return 0; }
        bool DirectStorageQueue::IsGaclShuffleSupported() const { return false; }
        const AZStd::string& DirectStorageQueue::GetZstdSupportString() const { return m_zstdSupportString; }

#endif // AZ_DX12_USE_DIRECTSTORAGE
    } // namespace DX12
} // namespace AZ
