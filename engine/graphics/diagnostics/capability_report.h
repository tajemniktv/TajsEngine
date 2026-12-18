#pragma once

#include <d3d12.h>
#include <format>
#include <string>
#include <string_view>

namespace tajs::graphics {
// Explicit diagnostics only. Renderer admission still uses DeviceCapabilities.
// Use native values so flags, tier encodings and tri-state results survive.
template <class Query> std::string capability_report(Query query) {
    std::string report = "\nD3D12 feature queries (native values, node 0)\n";
    auto        probe = [&](std::string_view name, D3D12_FEATURE feature, auto& data) {
        auto const hr = query(feature, &data, static_cast<UINT>(sizeof(data)));
        report += std::format("[{}]\n", name);
        if (FAILED(hr)) {
            report += std::format("  unavailable (HRESULT 0x{:08X})\n", static_cast<unsigned>(hr));
            return false;
        }
        return true;
    };
    auto field = [&](std::string_view name, auto value) { report += std::format("  {} = {}\n", name, static_cast<long long>(value)); };
#define TAJS_PROBE(group, ...) { D3D12_FEATURE_DATA_##group data{}; if (probe(#group, D3D12_FEATURE_##group, data)) { __VA_ARGS__ } }
#define TAJS_CAP(member) field(#member, data.member);
    TAJS_PROBE(
        D3D12_OPTIONS,
        TAJS_CAP(DoublePrecisionFloatShaderOps) TAJS_CAP(OutputMergerLogicOp) TAJS_CAP(MinPrecisionSupport) TAJS_CAP(TiledResourcesTier)
            TAJS_CAP(ResourceBindingTier) TAJS_CAP(PSSpecifiedStencilRefSupported) TAJS_CAP(TypedUAVLoadAdditionalFormats)
                TAJS_CAP(ROVsSupported) TAJS_CAP(ConservativeRasterizationTier) TAJS_CAP(MaxGPUVirtualAddressBitsPerResource)
                    TAJS_CAP(StandardSwizzle64KBSupported) TAJS_CAP(CrossNodeSharingTier) TAJS_CAP(CrossAdapterRowMajorTextureSupported)
                        TAJS_CAP(VPAndRTArrayIndexFromAnyShaderFeedingRasterizerSupportedWithoutGSEmulation) TAJS_CAP(ResourceHeapTier))
    TAJS_PROBE(D3D12_OPTIONS1, TAJS_CAP(WaveOps) TAJS_CAP(WaveLaneCountMin) TAJS_CAP(WaveLaneCountMax) TAJS_CAP(TotalLaneCount)
                                   TAJS_CAP(ExpandedComputeResourceStates) TAJS_CAP(Int64ShaderOps))
    TAJS_PROBE(D3D12_OPTIONS2, TAJS_CAP(DepthBoundsTestSupported) TAJS_CAP(ProgrammableSamplePositionsTier))
    TAJS_PROBE(ARCHITECTURE1, TAJS_CAP(TileBasedRenderer) TAJS_CAP(UMA) TAJS_CAP(CacheCoherentUMA) TAJS_CAP(IsolatedMMU))
    TAJS_PROBE(GPU_VIRTUAL_ADDRESS_SUPPORT, TAJS_CAP(MaxGPUVirtualAddressBitsPerResource) TAJS_CAP(MaxGPUVirtualAddressBitsPerProcess))
    TAJS_PROBE(SHADER_CACHE, TAJS_CAP(SupportFlags))
    TAJS_PROBE(D3D12_OPTIONS3, TAJS_CAP(CopyQueueTimestampQueriesSupported) TAJS_CAP(CastingFullyTypedFormatSupported)
                                   TAJS_CAP(WriteBufferImmediateSupportFlags) TAJS_CAP(ViewInstancingTier) TAJS_CAP(BarycentricsSupported))
    TAJS_PROBE(EXISTING_HEAPS, TAJS_CAP(Supported))
    TAJS_PROBE(DISPLAYABLE, TAJS_CAP(DisplayableTexture) TAJS_CAP(SharedResourceCompatibilityTier))
    TAJS_PROBE(D3D12_OPTIONS4,
               TAJS_CAP(MSAA64KBAlignedTextureSupported) TAJS_CAP(SharedResourceCompatibilityTier) TAJS_CAP(Native16BitShaderOpsSupported))
    TAJS_PROBE(SERIALIZATION, TAJS_CAP(HeapSerializationTier))
    TAJS_PROBE(CROSS_NODE, TAJS_CAP(SharingTier) TAJS_CAP(AtomicShaderInstructions))
    TAJS_PROBE(D3D12_OPTIONS5, TAJS_CAP(SRVOnlyTiledResourceTier3) TAJS_CAP(RenderPassesTier) TAJS_CAP(RaytracingTier))
    TAJS_PROBE(D3D12_OPTIONS6,
               TAJS_CAP(AdditionalShadingRatesSupported) TAJS_CAP(PerPrimitiveShadingRateSupportedWithViewportIndexing)
                   TAJS_CAP(VariableShadingRateTier) TAJS_CAP(ShadingRateImageTileSize) TAJS_CAP(BackgroundProcessingSupported))
    TAJS_PROBE(D3D12_OPTIONS7, TAJS_CAP(MeshShaderTier) TAJS_CAP(SamplerFeedbackTier))
    TAJS_PROBE(D3D12_OPTIONS8, TAJS_CAP(UnalignedBlockTexturesSupported))
    TAJS_PROBE(D3D12_OPTIONS9, TAJS_CAP(MeshShaderPipelineStatsSupported) TAJS_CAP(MeshShaderSupportsFullRangeRenderTargetArrayIndex)
                                   TAJS_CAP(AtomicInt64OnTypedResourceSupported) TAJS_CAP(AtomicInt64OnGroupSharedSupported)
                                       TAJS_CAP(DerivativesInMeshAndAmplificationShadersSupported) TAJS_CAP(WaveMMATier))
    TAJS_PROBE(D3D12_OPTIONS10, TAJS_CAP(VariableRateShadingSumCombinerSupported) TAJS_CAP(MeshShaderPerPrimitiveShadingRateSupported))
    TAJS_PROBE(D3D12_OPTIONS11, TAJS_CAP(AtomicInt64OnDescriptorHeapResourceSupported))
    TAJS_PROBE(D3D12_OPTIONS12, TAJS_CAP(MSPrimitivesPipelineStatisticIncludesCulledPrimitives) TAJS_CAP(EnhancedBarriersSupported)
                                    TAJS_CAP(RelaxedFormatCastingSupported))
    TAJS_PROBE(D3D12_OPTIONS13, TAJS_CAP(UnrestrictedBufferTextureCopyPitchSupported) TAJS_CAP(UnrestrictedVertexElementAlignmentSupported)
                                    TAJS_CAP(InvertedViewportHeightFlipsYSupported) TAJS_CAP(InvertedViewportDepthFlipsZSupported)
                                        TAJS_CAP(TextureCopyBetweenDimensionsSupported) TAJS_CAP(AlphaBlendFactorSupported))
    TAJS_PROBE(D3D12_OPTIONS14, TAJS_CAP(AdvancedTextureOpsSupported) TAJS_CAP(WriteableMSAATexturesSupported)
                                    TAJS_CAP(IndependentFrontAndBackStencilRefMaskSupported))
    TAJS_PROBE(D3D12_OPTIONS15, TAJS_CAP(TriangleFanSupported) TAJS_CAP(DynamicIndexBufferStripCutSupported))
    TAJS_PROBE(D3D12_OPTIONS16, TAJS_CAP(DynamicDepthBiasSupported) TAJS_CAP(GPUUploadHeapSupported))
    TAJS_PROBE(D3D12_OPTIONS17, TAJS_CAP(NonNormalizedCoordinateSamplersSupported) TAJS_CAP(ManualWriteTrackingResourceSupported))
    TAJS_PROBE(D3D12_OPTIONS18, TAJS_CAP(RenderPassesValid))
    TAJS_PROBE(D3D12_OPTIONS19, TAJS_CAP(MismatchingOutputDimensionsSupported) TAJS_CAP(SupportedSampleCountsWithNoOutputs)
                                    TAJS_CAP(PointSamplingAddressesNeverRoundUp) TAJS_CAP(RasterizerDesc2Supported)
                                        TAJS_CAP(NarrowQuadrilateralLinesSupported) TAJS_CAP(AnisoFilterWithPointMipSupported)
                                            TAJS_CAP(MaxSamplerDescriptorHeapSize) TAJS_CAP(MaxSamplerDescriptorHeapSizeWithStaticSamplers)
                                                TAJS_CAP(MaxViewDescriptorHeapSize) TAJS_CAP(ComputeOnlyCustomHeapSupported))
    TAJS_PROBE(D3D12_OPTIONS20, TAJS_CAP(ComputeOnlyWriteWatchSupported) TAJS_CAP(RecreateAtTier))
    TAJS_PROBE(D3D12_OPTIONS21, TAJS_CAP(WorkGraphsTier) TAJS_CAP(ExecuteIndirectTier) TAJS_CAP(SampleCmpGradientAndBiasSupported)
                                    TAJS_CAP(ExtendedCommandInfoSupported))
    TAJS_PROBE(D3D12_OPTIONS22, TAJS_CAP(ShaderExecutionReorderingActuallyReorders) TAJS_CAP(CreateByteOffsetViewsSupported)
                                    TAJS_CAP(Max1DDispatchSize) TAJS_CAP(Max1DDispatchMeshSize))
    TAJS_PROBE(EXPLICIT_PSDBS, TAJS_CAP(ExplicitPsdbsSupported))
    TAJS_PROBE(PREDICATION, TAJS_CAP(Supported))
    TAJS_PROBE(HARDWARE_COPY, TAJS_CAP(Supported))
    TAJS_PROBE(APPLICATION_SPECIFIC_DRIVER_STATE, TAJS_CAP(Supported))
    TAJS_PROBE(BYTECODE_BYPASS_HASH_SUPPORTED, TAJS_CAP(Supported))
    TAJS_PROBE(HARDWARE_SCHEDULING_QUEUE_GROUPINGS, TAJS_CAP(ComputeQueuesPer3DQueue))
    TAJS_PROBE(PROTECTED_RESOURCE_SESSION_SUPPORT, TAJS_CAP(Support))
    TAJS_PROBE(PROTECTED_RESOURCE_SESSION_TYPE_COUNT, TAJS_CAP(Count))
    TAJS_PROBE(ASYNC_COMMANDS, TAJS_CAP(Impl))
    TAJS_PROBE(MLIR_COMPUTE_GRAPH_SUPPORT, TAJS_CAP(MultisubgraphPartitionsSupported) TAJS_CAP(CpuBindingSupported))
    TAJS_PROBE(USER_DEFINED_ANNOTATION, TAJS_CAP(Supported))
    TAJS_PROBE(LINEAR_ALGEBRA_SUPPORT, TAJS_CAP(LinearAlgebraTier))
    TAJS_PROBE(D3D12_OPTIONS_RAYTRACING2, TAJS_CAP(ClustersAndPTLASSupported) TAJS_CAP(TemplateInstancePrefersCOMPRESSED1))
    TAJS_PROBE(D3D12_OPTIONS_PREVIEW, TAJS_CAP(MaxGroupSharedMemoryPerGroupCS) TAJS_CAP(MaxGroupSharedMemoryPerGroupAS) TAJS_CAP(
                                          MaxGroupSharedMemoryPerGroupMS) TAJS_CAP(UAVOfDepthStencilSupported) TAJS_CAP(D32S8Interleaved))
    TAJS_PROBE(DUMP_FILE, TAJS_CAP(SupportedByOS) TAJS_CAP(DumpFileDriverTier) TAJS_CAP(DumpFileDriverOptionsMask))
    TAJS_PROBE(DEBUG_BREAK, TAJS_CAP(HaltSupported) TAJS_CAP(LiveDebuggingSupported) TAJS_CAP(CpuSupported))
    TAJS_PROBE(PARTIAL_GRAPHICS_PROGRAMS, TAJS_CAP(PartialGraphicsProgramsTier))
#undef TAJS_CAP
#undef TAJS_PROBE
    D3D12_FEATURE_DATA_TIGHT_ALIGNMENT tight{};
    if (probe("TIGHT_ALIGNMENT", D3D12_FEATURE_D3D12_TIGHT_ALIGNMENT, tight))
        field("SupportTier", tight.SupportTier);
    D3D12_FEATURE_DATA_SHADERCACHE_ABI_SUPPORT abi{};
    if (probe("SHADER_CACHE_ABI_SUPPORT", D3D12_FEATURE_SHADER_CACHE_ABI_SUPPORT, abi)) {
        report += std::format("  MinimumABISupportVersion = {}\n  MaximumABISupportVersion = {}\n", abi.MinimumABISupportVersion,
                              abi.MaximumABISupportVersion);
    }
    D3D12_FEATURE_DATA_ROOT_SIGNATURE root{D3D_ROOT_SIGNATURE_VERSION_1_2};
    if (probe("ROOT_SIGNATURE", D3D12_FEATURE_ROOT_SIGNATURE, root))
        field("HighestVersion", root.HighestVersion);
    D3D_FEATURE_LEVEL const levels[]{D3D_FEATURE_LEVEL_12_2, D3D_FEATURE_LEVEL_12_1, D3D_FEATURE_LEVEL_12_0, D3D_FEATURE_LEVEL_11_1,
                                     D3D_FEATURE_LEVEL_11_0};
    D3D12_FEATURE_DATA_FEATURE_LEVELS level{};
    level.NumFeatureLevels = static_cast<UINT>(sizeof(levels) / sizeof(levels[0]));
    level.pFeatureLevelsRequested = levels;
    if (probe("FEATURE_LEVELS", D3D12_FEATURE_FEATURE_LEVELS, level))
        field("MaxSupportedFeatureLevel", level.MaxSupportedFeatureLevel);
    D3D12_FEATURE_DATA_MLIR_COMPUTE_GRAPH_VERSION mlir{};
    mlir.HighestVersion.Version = UINT64_MAX;
    if (probe("MLIR_COMPUTE_GRAPH_VERSION", D3D12_FEATURE_MLIR_COMPUTE_GRAPH_VERSION, mlir))
        report += std::format("  HighestVersion = {}\n", mlir.HighestVersion.Version);
    struct Layout {
        D3D12_BARRIER_LAYOUT value;
        std::string_view     name;
    };
    constexpr Layout layouts[]{
        {D3D12_BARRIER_LAYOUT_COMMON, "COMMON"},
        {D3D12_BARRIER_LAYOUT_GENERIC_READ, "GENERIC_READ"},
        {D3D12_BARRIER_LAYOUT_RENDER_TARGET, "RENDER_TARGET"},
        {D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS, "UNORDERED_ACCESS"},
        {D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_WRITE, "DEPTH_STENCIL_WRITE"},
        {D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_READ, "DEPTH_STENCIL_READ"},
        {D3D12_BARRIER_LAYOUT_SHADER_RESOURCE, "SHADER_RESOURCE"},
        {D3D12_BARRIER_LAYOUT_COPY_SOURCE, "COPY_SOURCE"},
        {D3D12_BARRIER_LAYOUT_COPY_DEST, "COPY_DEST"},
        {D3D12_BARRIER_LAYOUT_RESOLVE_SOURCE, "RESOLVE_SOURCE"},
        {D3D12_BARRIER_LAYOUT_RESOLVE_DEST, "RESOLVE_DEST"},
        {D3D12_BARRIER_LAYOUT_SHADING_RATE_SOURCE, "SHADING_RATE_SOURCE"},
        {D3D12_BARRIER_LAYOUT_VIDEO_DECODE_READ, "VIDEO_DECODE_READ"},
        {D3D12_BARRIER_LAYOUT_VIDEO_DECODE_WRITE, "VIDEO_DECODE_WRITE"},
        {D3D12_BARRIER_LAYOUT_VIDEO_PROCESS_READ, "VIDEO_PROCESS_READ"},
        {D3D12_BARRIER_LAYOUT_VIDEO_PROCESS_WRITE, "VIDEO_PROCESS_WRITE"},
        {D3D12_BARRIER_LAYOUT_VIDEO_ENCODE_READ, "VIDEO_ENCODE_READ"},
        {D3D12_BARRIER_LAYOUT_VIDEO_ENCODE_WRITE, "VIDEO_ENCODE_WRITE"},
        {D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_COMMON, "DIRECT_QUEUE_COMMON"},
        {D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_GENERIC_READ, "DIRECT_QUEUE_GENERIC_READ"},
        {D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_UNORDERED_ACCESS, "DIRECT_QUEUE_UNORDERED_ACCESS"},
        {D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_SHADER_RESOURCE, "DIRECT_QUEUE_SHADER_RESOURCE"},
        {D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_COPY_SOURCE, "DIRECT_QUEUE_COPY_SOURCE"},
        {D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_COPY_DEST, "DIRECT_QUEUE_COPY_DEST"},
        {D3D12_BARRIER_LAYOUT_COMPUTE_QUEUE_COMMON, "COMPUTE_QUEUE_COMMON"},
        {D3D12_BARRIER_LAYOUT_COMPUTE_QUEUE_GENERIC_READ, "COMPUTE_QUEUE_GENERIC_READ"},
        {D3D12_BARRIER_LAYOUT_COMPUTE_QUEUE_UNORDERED_ACCESS, "COMPUTE_QUEUE_UNORDERED_ACCESS"},
        {D3D12_BARRIER_LAYOUT_COMPUTE_QUEUE_SHADER_RESOURCE, "COMPUTE_QUEUE_SHADER_RESOURCE"},
        {D3D12_BARRIER_LAYOUT_COMPUTE_QUEUE_COPY_SOURCE, "COMPUTE_QUEUE_COPY_SOURCE"},
        {D3D12_BARRIER_LAYOUT_COMPUTE_QUEUE_COPY_DEST, "COMPUTE_QUEUE_COPY_DEST"},
        {D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_GENERIC_READ_COMPUTE_QUEUE_ACCESSIBLE, "DIRECT_QUEUE_GENERIC_READ_COMPUTE_QUEUE_ACCESSIBLE"}};
    struct Queue {
        D3D12_COMMAND_LIST_TYPE type;
        std::string_view        name;
    };
    constexpr Queue queues[]{{D3D12_COMMAND_LIST_TYPE_DIRECT, "DIRECT"},
                             {D3D12_COMMAND_LIST_TYPE_COMPUTE, "COMPUTE"},
                             {D3D12_COMMAND_LIST_TYPE_COPY, "COPY"},
                             {D3D12_COMMAND_LIST_TYPE_VIDEO_DECODE, "VIDEO_DECODE"},
                             {D3D12_COMMAND_LIST_TYPE_VIDEO_ENCODE, "VIDEO_ENCODE"},
                             {D3D12_COMMAND_LIST_TYPE_VIDEO_PROCESS, "VIDEO_PROCESS"}};
    for (auto [type, queue] : queues) {
        for (auto layout : layouts) {
            D3D12_FEATURE_DATA_BARRIER_LAYOUT support{};
            support.CommandListType = type;
            support.Layout = layout.value;
            if (probe(std::format("BARRIER_LAYOUT {} {}", queue, layout.name), D3D12_FEATURE_BARRIER_LAYOUT, support))
                field("Supported", support.Supported);
        }
        D3D12_FEATURE_DATA_FENCE_BARRIERS barriers{};
        barriers.CommandListType = type;
        if (probe(std::format("FENCE_BARRIERS {}", queue), D3D12_FEATURE_FENCE_BARRIERS, barriers)) {
            field("FenceBarriersTier", barriers.FenceBarriersTier);
            field("SupportFlags", barriers.SupportFlags);
        }
        for (auto priority :
             {D3D12_COMMAND_QUEUE_PRIORITY_NORMAL, D3D12_COMMAND_QUEUE_PRIORITY_HIGH, D3D12_COMMAND_QUEUE_PRIORITY_GLOBAL_REALTIME}) {
            D3D12_FEATURE_DATA_COMMAND_QUEUE_PRIORITY q{};
            q.CommandListType = type;
            q.Priority = static_cast<UINT>(priority);
            if (probe(std::format("COMMAND_QUEUE_PRIORITY {} {}", queue, q.Priority), D3D12_FEATURE_COMMAND_QUEUE_PRIORITY, q))
                field("PriorityForTypeIsSupported", q.PriorityForTypeIsSupported);
        }
    }
    // Geometry index/attribute streams, visibility IDs, depth, Hi-Z and
    // reconstruction targets. Query only typed formats with defined usage.
    struct Format {
        DXGI_FORMAT      value;
        std::string_view name;
    };
    constexpr Format formats[]{{DXGI_FORMAT_R16_UINT, "R16_UINT"},
                               {DXGI_FORMAT_R32_UINT, "R32_UINT"},
                               {DXGI_FORMAT_R32G32_UINT, "R32G32_UINT"},
                               {DXGI_FORMAT_D32_FLOAT, "D32_FLOAT"},
                               {DXGI_FORMAT_R32_FLOAT, "R32_FLOAT"},
                               {DXGI_FORMAT_R32G32_FLOAT, "R32G32_FLOAT"},
                               {DXGI_FORMAT_R32G32B32_FLOAT, "R32G32B32_FLOAT"},
                               {DXGI_FORMAT_R16G16_FLOAT, "R16G16_FLOAT"},
                               {DXGI_FORMAT_R16G16B16A16_FLOAT, "R16G16B16A16_FLOAT"},
                               {DXGI_FORMAT_R8G8B8A8_UNORM, "R8G8B8A8_UNORM"}};
    for (auto format : formats) {
        D3D12_FEATURE_DATA_FORMAT_SUPPORT support{};
        support.Format = format.value;
        if (!probe(std::format("FORMAT_SUPPORT {}", format.name), D3D12_FEATURE_FORMAT_SUPPORT, support))
            continue;
        field("Support1", support.Support1);
        field("Support2", support.Support2);
        field("TypedUAVLoad", (support.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD) != 0);
        field("TypedUAVStore", (support.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE) != 0);
        field("Tiled", (support.Support2 & D3D12_FORMAT_SUPPORT2_TILED) != 0);
        D3D12_FEATURE_DATA_FORMAT_INFO info{};
        info.Format = format.value;
        if (probe(std::format("FORMAT_INFO {}", format.name), D3D12_FEATURE_FORMAT_INFO, info))
            field("PlaneCount", info.PlaneCount);
        if (!(support.Support1 & (D3D12_FORMAT_SUPPORT1_RENDER_TARGET | D3D12_FORMAT_SUPPORT1_DEPTH_STENCIL)))
            continue;
        for (auto samples : {2U, 4U, 8U, 16U, 32U}) {
            D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS levels_data{};
            levels_data.Format = format.value;
            levels_data.SampleCount = samples;
            if (probe(std::format("MULTISAMPLE_QUALITY_LEVELS {} {}x", format.name, samples), D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS,
                      levels_data))
                field("NumQualityLevels", levels_data.NumQualityLevels);
        }
    }
    return report;
}
} // namespace tajs::graphics
