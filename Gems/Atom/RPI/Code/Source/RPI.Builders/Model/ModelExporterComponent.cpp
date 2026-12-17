/*
 * Copyright (c) Contributors to the Open 3D Engine Project.
 * For complete copyright and license terms please see the LICENSE at the root of this distribution.
 *
 * SPDX-License-Identifier: Apache-2.0 OR MIT
 *
 */

#include <Model/ModelExporterComponent.h>

#include <AzCore/Asset/AssetCommon.h>

#include <AssetBuilderSDK/AssetBuilderSDK.h>
#include <AssetBuilderSDK/SerializationDependencies.h>

#include <AzToolsFramework/API/EditorAssetSystemAPI.h>
#include <AzToolsFramework/Debug/TraceContext.h>

#include <SceneAPI/SceneCore/Containers/Scene.h>
#include <SceneAPI/SceneCore/Containers/SceneManifest.h>
#include <SceneAPI/SceneCore/Containers/Utilities/Filters.h>
#include <SceneAPI/SceneCore/DataTypes/Groups/IMeshGroup.h>
#include <SceneAPI/SceneCore/Events/ExportEventContext.h>
#include <SceneAPI/SceneCore/Events/ExportProductList.h>
#include <SceneAPI/SceneCore/Utilities/FileUtilities.h>

#include <SceneAPI/SceneData/Rules/CoordinateSystemRule.h>
#include <SceneAPI/SceneCore/Containers/Scene.h>

#include <cinttypes>

#include <Atom/RPI.Builders/Model/ModelExporterContexts.h>
#include <Atom/RPI.Reflect/Buffer/BufferAsset.h>
#include <Atom/RPI.Reflect/Buffer/BufferAssetCreator.h>
#include <Atom/RPI.Reflect/Material/MaterialAsset.h>
#include <Atom/RHI/Buffer.h>
#include <AzCore/IO/SystemFile.h>
#include <AzCore/Settings/SettingsRegistry.h>

#include <zstd.h>

#if defined(AZ_DX12_USE_DIRECTSTORAGE)
#include <AzCore/PlatformIncl.h>
#include <dstorage.h>
#include <wrl/client.h>
#endif

namespace AZ
{
    namespace RPI
    {
        [[maybe_unused]] static const char* s_exporterName = "Atom Model Builder";

        ModelExporterComponent::ModelExporterComponent()
        {
            // This setting disables model output (for automated testing purposes) to allow an FBX file to be processed without including
            // all the dependencies required to process a model.  
            auto settingsRegistry = AZ::SettingsRegistry::Get();
            bool skipAtomOutput = false;
            if (settingsRegistry && settingsRegistry->Get(skipAtomOutput, "/O3DE/SceneAPI/AssetImporter/SkipAtomOutput") && skipAtomOutput)
            {
                return;
            }

            BindToCall(&ModelExporterComponent::ExportModel);
        }

        SceneAPI::Events::ProcessingResult
            ModelExporterComponent::ExportModel(SceneAPI::Events::ExportEventContext& exportEventContext) const
        {
            const SceneAPI::Containers::SceneManifest& manifest =
                exportEventContext.GetScene().GetManifest();

            const Uuid sourceSceneUuid = exportEventContext.GetScene().GetSourceGuid();

            auto valueStorage = manifest.GetValueStorage();
            auto view = SceneAPI::Containers::MakeDerivedFilterView<
                SceneAPI::DataTypes::IMeshGroup>(valueStorage);
            
            SceneAPI::Events::ProcessingResultCombiner combinerResult;

            MaterialAssetsByUid materialsByUid;
            MaterialAssetBuilderContext materialContext(exportEventContext.GetScene(), materialsByUid);
            combinerResult = SceneAPI::Events::Process<MaterialAssetBuilderContext>(materialContext);
            if (combinerResult.GetResult() == SceneAPI::Events::ProcessingResult::Failure)
            {
                return SceneAPI::Events::ProcessingResult::Failure;
            }

            //Export MaterialAssets
            for (auto& materialPair : materialsByUid)
            {
                const Data::Asset<MaterialAsset>& asset = materialPair.second.m_asset;
                
                // MaterialAssetBuilderContext could attach an independent material asset rather than
                // generate one using the scene data, so we must skip the export step in that case.
                if (asset.GetId().m_guid != exportEventContext.GetScene().GetSourceGuid())
                {
                    continue;
                }

                uint64_t materialUid = materialPair.first;
                const AZStd::string& sceneName = exportEventContext.GetScene().GetName();

                // escape the material name acceptable for a filename
                AZStd::string materialName = materialPair.second.m_name;
                for (char& item : materialName)
                {
                    if (!isalpha(item) && !isdigit(item))
                    {
                        item = '_';
                    }
                }

                const AZStd::string relativeMaterialFileName = AZStd::string::format("%s_%s_%" PRIu64, sceneName.c_str(), materialName.data(), materialUid);

                AssetExportContext materialExportContext =
                {
                    relativeMaterialFileName,
                    MaterialAsset::Extension,
                    sourceSceneUuid,
                    DataStream::ST_BINARY
                };

                if (!ExportAsset(asset, materialExportContext, exportEventContext, "Material"))
                {
                    return SceneAPI::Events::ProcessingResult::Failure;
                }
            }

            AZStd::set<AZStd::string> groupNames;

            for (const SceneAPI::DataTypes::IMeshGroup& meshGroup : view)
            {
                const AZStd::string& meshGroupName = meshGroup.GetName();

                //Check for duplicate group names
                if(groupNames.find(meshGroupName) != groupNames.end())
                {
                    AZ_Warning(s_exporterName, false, "Multiple mesh groups with duplicate name: \"%s\". Skipping export...", meshGroupName.c_str());
                    continue;
                }

                groupNames.insert(meshGroupName);

                AZ_TraceContext("Mesh group", meshGroupName.c_str());

                // Get the coordinate system conversion rule.
                AZ::SceneAPI::CoordinateSystemConverter coordSysConverter;
                AZStd::shared_ptr<AZ::SceneAPI::SceneData::CoordinateSystemRule> coordinateSystemRule = meshGroup.GetRuleContainerConst().FindFirstByType<AZ::SceneAPI::SceneData::CoordinateSystemRule>();
                if (coordinateSystemRule)
                {
                    coordinateSystemRule->UpdateCoordinateSystemConverter();
                    coordSysConverter = coordinateSystemRule->GetCoordinateSystemConverter();
                }

                Data::Asset<ModelAsset> modelAsset;
                Data::Asset<SkinMetaAsset> skinMetaAsset;
                Data::Asset<MorphTargetMetaAsset> morphTargetMetaAsset;
                ModelAssetBuilderContext modelContext(exportEventContext.GetScene(), meshGroup, coordSysConverter, materialsByUid, modelAsset, skinMetaAsset, morphTargetMetaAsset);
                combinerResult = SceneAPI::Events::Process<ModelAssetBuilderContext>(modelContext);
                if (combinerResult.GetResult() != SceneAPI::Events::ProcessingResult::Success)
                {
                    return combinerResult.GetResult();
                }
                ModelAssetPostBuildContext modelAssetPostBuildContext(
                    exportEventContext.GetScene(),
                    exportEventContext.GetOutputDirectory(),
                    exportEventContext.GetProductList(),
                    meshGroup,
                    modelAsset);
                combinerResult = SceneAPI::Events::Process<ModelAssetPostBuildContext>(modelAssetPostBuildContext);
                if (combinerResult.GetResult() != SceneAPI::Events::ProcessingResult::Success)
                {
                    return combinerResult.GetResult();
                }

                //Retrieve source asset info so we can get a string with the relative path to the asset
                bool assetInfoResult;
                Data::AssetInfo info;
                AZStd::string watchFolder;
                AzToolsFramework::AssetSystemRequestBus::BroadcastResult(assetInfoResult, &AzToolsFramework::AssetSystemRequestBus::Events::GetSourceInfoBySourcePath, exportEventContext.GetScene().GetSourceFilename().c_str(), info, watchFolder);

                AZ_Assert(assetInfoResult, "Failed to retrieve source asset info. Can't reason about product asset paths");

                for (const Data::Asset<ModelLodAsset>& lodAsset : modelAsset->GetLodAssets())
                {
                    AZStd::set<uint32_t> exportedSubAssets;

                    for (const ModelLodAsset::Mesh& mesh : lodAsset->GetMeshes())
                    {
                        //Export all BufferAssets for this Lod

                        //Export Index Buffer
                        {
                            const Data::Asset<BufferAsset>& indexBufferAsset = mesh.GetIndexBufferAssetView().GetBufferAsset();
                            if (exportedSubAssets.find(indexBufferAsset.GetId().m_subId) == exportedSubAssets.end())
                            {
                                AssetExportContext bufferExportContext =
                                {
                                    indexBufferAsset.GetHint(),
                                    BufferAsset::Extension,
                                    sourceSceneUuid,
                                    DataStream::ST_BINARY
                                };

                                if (!ExportBufferAsset(indexBufferAsset, bufferExportContext, exportEventContext))
                                {
                                    return SceneAPI::Events::ProcessingResult::Failure;
                                }

                                exportedSubAssets.insert(indexBufferAsset.GetId().m_subId);
                            }
                        }

                        //Export Stream Buffers
                        for (const ModelLodAsset::Mesh::StreamBufferInfo& streamBufferInfo : mesh.GetStreamBufferInfoList())
                        {
                            const Data::Asset<BufferAsset>& bufferAsset = streamBufferInfo.m_bufferAssetView.GetBufferAsset();
                            if (exportedSubAssets.find(bufferAsset.GetId().m_subId) == exportedSubAssets.end())
                            {
                                AssetExportContext bufferExportContext =
                                {
                                    bufferAsset.GetHint(),
                                    BufferAsset::Extension,
                                    sourceSceneUuid,
                                    DataStream::ST_BINARY
                                };

                                if (!ExportBufferAsset(bufferAsset, bufferExportContext, exportEventContext))
                                {
                                    return SceneAPI::Events::ProcessingResult::Failure;
                                }

                                exportedSubAssets.insert(bufferAsset.GetId().m_subId);
                            }
                        }
                    }

                    //Export ModelLodAsset
                    AssetExportContext lodExportContext =
                    {
                        lodAsset.GetHint(),
                        ModelLodAsset::Extension,
                        sourceSceneUuid,
                        DataStream::ST_BINARY
                    };

                    if (!ExportAsset(lodAsset, lodExportContext, exportEventContext, "Model LOD"))
                    {
                        return SceneAPI::Events::ProcessingResult::Failure;
                    }

                } //foreach lodAsset                

                //Export ModelAsset
                AssetExportContext modelExportContext =
                {
                    modelAsset.GetHint(),
                    ModelAsset::Extension,
                    sourceSceneUuid,
                    DataStream::ST_BINARY
                };

                if (!ExportAsset(modelAsset, modelExportContext, exportEventContext, "Model"))
                {
                    return SceneAPI::Events::ProcessingResult::Failure;
                }

                // Export skin meta data
                if (skinMetaAsset.IsReady())
                {
                    AssetExportContext skinMetaExportContext =
                    {
                        /*relativeFilename=*/meshGroupName,
                        SkinMetaAsset::Extension,
                        sourceSceneUuid,
                        DataStream::ST_JSON
                    };

                    if (!ExportAsset(skinMetaAsset, skinMetaExportContext, exportEventContext, "SkinMeta"))
                    {
                        return SceneAPI::Events::ProcessingResult::Failure;
                    }
                }

                // Export morph target meta data
                if (morphTargetMetaAsset.IsReady())
                {
                    AssetExportContext morphTargetMetaExportContext =
                    {
                        /*relativeFilename=*/meshGroupName,
                        MorphTargetMetaAsset::Extension,
                        sourceSceneUuid,
                        DataStream::ST_JSON
                    };

                    if (!ExportAsset(morphTargetMetaAsset, morphTargetMetaExportContext, exportEventContext, "MorphTargetMeta"))
                    {
                        return SceneAPI::Events::ProcessingResult::Failure;
                    }
                }
            } //foreach meshGroup

            return SceneAPI::Events::ProcessingResult::Success;
        }

        bool ModelExporterComponent::ExportBufferAsset(
            const Data::Asset<BufferAsset>& bufferAsset,
            const AssetExportContext& assetContext,
            SceneAPI::Events::ExportEventContext& context) const
        {
            constexpr uint64_t DirectStorageMinBufferBytes = 64u * 1024u;
            constexpr size_t DirectStorageChunkBytes = 256u * 1024u;

            if (!bufferAsset ||
                bufferAsset->GetBufferDescriptor().m_byteCount < DirectStorageMinBufferBytes ||
                bufferAsset->GetCompressionFormat() != BufferAsset::CompressionFormat::Uncompressed ||
                bufferAsset->GetBuffer().empty())
            {
                return ExportAsset(bufferAsset, assetContext, context, "Buffer");
            }

            const Uuid assetUuid = bufferAsset.GetId().m_guid;
            if (assetUuid != assetContext.m_sourceUuid)
            {
                AZ_Assert(false, "All product UUIDs should be the same as the scene source UUID");
                return false;
            }

            const AZStd::span<const uint8_t> rawBytes = bufferAsset->GetBuffer();
            const uint32_t sidecarSubId = BufferAsset::MakeDirectStorageSubId(bufferAsset.GetId().m_subId);
            const AZStd::string dsbufFileName = SceneAPI::Utilities::FileUtilities::CreateOutputFileName(
                assetContext.m_relativeFileName,
                context.GetOutputDirectory(),
                BufferAsset::DirectStorageExtension,
                context.GetScene().GetSourceExtension());

#if defined(AZ_DX12_USE_DIRECTSTORAGE)
            Microsoft::WRL::ComPtr<IDStorageCompressionCodec> dsCodec;
            if (FAILED(DStorageCreateCompressionCodec(DSTORAGE_COMPRESSION_FORMAT_ZSTD, 0, IID_PPV_ARGS(&dsCodec))))
            {
                dsCodec.Reset();
            }
#endif

            DirectStorageBufferPayloadDesc dsPayload;
            dsPayload.m_sidecarSubId = sidecarSubId;

            AZStd::vector<uint8_t> dsbufBlob;
            dsbufBlob.reserve(rawBytes.size() / 2);
            AZStd::vector<uint8_t> compressedScratch;

            for (size_t offset = 0; offset < rawBytes.size(); offset += DirectStorageChunkBytes)
            {
                const size_t uncompressedSize = AZStd::min(DirectStorageChunkBytes, rawBytes.size() - offset);
                const uint8_t* srcPtr = rawBytes.data() + offset;

                size_t compressedSize = 0;
                bool useZstd = false;

#if defined(AZ_DX12_USE_DIRECTSTORAGE)
                if (dsCodec)
                {
                    const size_t maxBound = dsCodec->CompressBufferBound(uncompressedSize);
                    compressedScratch.resize(maxBound);
                    if (SUCCEEDED(dsCodec->CompressBuffer(
                        srcPtr,
                        uncompressedSize,
                        DSTORAGE_COMPRESSION_DEFAULT,
                        compressedScratch.data(),
                        compressedScratch.size(),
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
                    compressedScratch.resize(maxBound);
                    const size_t zstdRes = ZSTD_compress(
                        compressedScratch.data(),
                        compressedScratch.size(),
                        srcPtr,
                        uncompressedSize,
                        ZSTD_CLEVEL_DEFAULT);
                    if (!ZSTD_isError(zstdRes) && zstdRes > 0 && zstdRes < uncompressedSize)
                    {
                        compressedSize = zstdRes;
                        useZstd = true;
                    }
                }

                DirectStorageBufferChunkDesc chunk;
                chunk.m_bufferOffset = offset;
                chunk.m_fileOffset = dsbufBlob.size();
                chunk.m_uncompressedSize = static_cast<uint32_t>(uncompressedSize);

                if (useZstd)
                {
                    chunk.m_compressedSize = static_cast<uint32_t>(compressedSize);
                    chunk.m_compressionFormat = static_cast<uint8_t>(RHI::BufferCompressionFormat::Zstd);
                    dsbufBlob.insert(dsbufBlob.end(), compressedScratch.begin(), compressedScratch.begin() + compressedSize);
                }
                else
                {
                    chunk.m_compressedSize = static_cast<uint32_t>(uncompressedSize);
                    chunk.m_compressionFormat = static_cast<uint8_t>(RHI::BufferCompressionFormat::None);
                    dsbufBlob.insert(dsbufBlob.end(), srcPtr, srcPtr + uncompressedSize);
                }

                dsPayload.m_chunks.push_back(chunk);
            }

            if (!dsPayload.IsValid() || dsbufBlob.empty())
            {
                return ExportAsset(bufferAsset, assetContext, context, "Buffer");
            }

            AZ::IO::SystemFile dsbufFile;
            if (!dsbufFile.Open(dsbufFileName.c_str(),
                AZ::IO::SystemFile::SF_OPEN_CREATE | AZ::IO::SystemFile::SF_OPEN_CREATE_PATH | AZ::IO::SystemFile::SF_OPEN_WRITE_ONLY))
            {
                return ExportAsset(bufferAsset, assetContext, context, "Buffer");
            }

            const AZ::IO::SystemFile::SizeType written = dsbufFile.Write(dsbufBlob.data(), dsbufBlob.size());
            dsbufFile.Close();
            if (written != static_cast<AZ::IO::SystemFile::SizeType>(dsbufBlob.size()))
            {
                return ExportAsset(bufferAsset, assetContext, context, "Buffer");
            }

            BufferAssetCreator creator;
            creator.Begin(bufferAsset.GetId());
            creator.SetBufferName(bufferAsset->GetName());
            if (bufferAsset->GetPoolAsset().GetId().IsValid())
            {
                creator.SetPoolAsset(bufferAsset->GetPoolAsset());
            }
            if (bufferAsset->GetCommonPoolType() != CommonBufferPoolType::Invalid)
            {
                creator.SetUseCommonPool(bufferAsset->GetCommonPoolType());
            }
            creator.SetBufferViewDescriptor(bufferAsset->GetBufferViewDescriptor());
            creator.SetBuffer(nullptr, 0, bufferAsset->GetBufferDescriptor());
            creator.SetDirectStoragePayload(AZStd::move(dsPayload));

            Data::Asset<BufferAsset> slimBufferAsset;
            if (!creator.End(slimBufferAsset))
            {
                return ExportAsset(bufferAsset, assetContext, context, "Buffer");
            }
            slimBufferAsset.SetHint(bufferAsset.GetHint());

            context.GetProductList().AddProduct(
                dsbufFileName, assetUuid, BufferAsset::GetDirectStorageBlobAssetType(), AZStd::nullopt, sidecarSubId);

            const AZStd::string assetFileName = SceneAPI::Utilities::FileUtilities::CreateOutputFileName(
                assetContext.m_relativeFileName, context.GetOutputDirectory(), assetContext.m_extension,
                context.GetScene().GetSourceExtension());

            if (!Utils::SaveObjectToFile(assetFileName, assetContext.m_dataStreamType, slimBufferAsset.Get()))
            {
                AZ_Error(s_exporterName, false, "Failed to save Buffer to file %s", assetFileName.c_str());
                return false;
            }

            const uint32_t assetSubId = slimBufferAsset.GetId().m_subId;
            SceneAPI::Events::ExportProduct& product = context.GetProductList().AddProduct(
                assetFileName, assetUuid, slimBufferAsset->GetType(), AZStd::nullopt, assetSubId);

            product.m_productDependencies.push_back(SceneAPI::Events::ExportProduct{
                {},
                assetUuid,
                BufferAsset::GetDirectStorageBlobAssetType(),
                AZStd::nullopt,
                sidecarSubId,
                AZ::Data::ProductDependencyInfo::CreateFlags(AZ::Data::AssetLoadBehavior::NoLoad)
                });

            AssetBuilderSDK::JobProduct jobProduct;
            if (!AssetBuilderSDK::OutputObject(slimBufferAsset.Get(), assetFileName, slimBufferAsset->GetType(), assetSubId, jobProduct))
            {
                AZ_Assert(false, "Failed to output product dependencies.");
                return false;
            }
            for (auto& dependency : jobProduct.m_dependencies)
            {
                product.m_productDependencies.push_back(SceneAPI::Events::ExportProduct{
                    {},
                    dependency.m_dependencyId.m_guid,
                    {},
                    AZStd::nullopt,
                    dependency.m_dependencyId.m_subId,
                    dependency.m_flags
                    });
            }
            return true;
        }

        template<class T>
        bool ModelExporterComponent::ExportAsset(
            const Data::Asset<T>& asset,
            const AssetExportContext& assetContext,
            SceneAPI::Events::ExportEventContext& context,
            [[maybe_unused]] const char* assetTypeDebugName) const
        {
            const AZStd::string assetFileName = SceneAPI::Utilities::FileUtilities::CreateOutputFileName(
                assetContext.m_relativeFileName, context.GetOutputDirectory(), assetContext.m_extension,
                context.GetScene().GetSourceExtension());

            if (!Utils::SaveObjectToFile(assetFileName, assetContext.m_dataStreamType, asset.Get()))
            {
                AZ_Error(s_exporterName, false, "Failed to save %s to file %s", assetTypeDebugName, assetFileName.c_str());
                return false;
            }

            const Uuid assetUuid = asset.GetId().m_guid;
            if (assetUuid != assetContext.m_sourceUuid)
            {
                AZ_Assert(false, "All product UUIDs should be the same as the scene source UUID");
                return false;
            }

            const uint32_t assetSubId = asset.GetId().m_subId;

            // Add product to output list
            // Otherwise the asset won't be copied from temp folders to cache
            SceneAPI::Events::ExportProduct& product = context.GetProductList().AddProduct(
                assetFileName, assetUuid, asset->GetType(), AZStd::nullopt, assetSubId);

            AssetBuilderSDK::JobProduct jobProduct;
            if (!AssetBuilderSDK::OutputObject(asset.Get(), assetFileName, asset->GetType(), assetSubId, jobProduct))
            {
                AZ_Assert(false, "Failed to output product dependencies.");
                return false;
            }
            for (auto& dependency : jobProduct.m_dependencies)
            {
                product.m_productDependencies.push_back(SceneAPI::Events::ExportProduct{
                    {},
                    dependency.m_dependencyId.m_guid,
                    {},
                    AZStd::nullopt,
                    dependency.m_dependencyId.m_subId,
                    dependency.m_flags
                    });
            }
            return true;
        }

        void ModelExporterComponent::Reflect(ReflectContext* context)
        {
            if (auto* serialize = azrtti_cast<SerializeContext*>(context))
            {
                serialize->Class<ModelExporterComponent, SceneAPI::SceneCore::ExportingComponent>()
                    ->Version(4);
            }
        }

        ModelExporterComponent::AssetExportContext::AssetExportContext(
            AZStd::string_view relativeFileName,
            AZStd::string_view extension,
            Uuid sourceUuid,
            DataStream::StreamType dataStreamType)
            : m_relativeFileName{relativeFileName}
            , m_extension{extension}
            , m_sourceUuid{sourceUuid}
            , m_dataStreamType{dataStreamType}
        {}
    } // namespace RPI
} // namespace AZ
