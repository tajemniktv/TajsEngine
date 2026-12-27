# This runs after GoogleTest discovery. Suite names carry the owning subsystem
# and execution environment so a new case inherits scheduling automatically.
# Ordinary correctness checks default to regression. Keep the experiments that
# measure cost and the fixtures that assess a reference or candidate explicit.
string(JOIN "|" benchmark_tests
    "AudioSpatial[.]SilentWaveStreamBudget"
    "PhysicsWorld[.]RigidWorkloadScaling"
    "RendererBenchmark(Hardware|Desktop)[.].+"
    "RendererDirectLightHardware[.]MatchedGpuBudget"
    "RendererGeometryComparisonGpu[.](FoliageImpostorQualification|IndexedLodClustersAndPages|ResidentHierarchyCutTiming|ScalarAndWaveFrustumMasks)"
    "RendererGeometryHierarchyCpu[.]DetailHierarchyBudgetComparison"
    "RendererL4CostGpu[.]EnvironmentResponse"
    "RendererL4VisibilityGpu[.]ApertureCost"
    "RendererLightingFrameHardware[.](Interior|Exterior|FusionComparison)"
    "RendererMaterialTrialHardware[.]DiffuseDetailNormals"
    "RendererRayLayoutHardware[.]GodotBallControl"
    "RendererRayTraversalGpu[.]MatchedQueryCost"
    "RendererRayUpdateComparisonGpu[.]MatchedDeformation"
    "RendererSecondaryLightingHardware[.]MatchRayAndTimeBudgets"
    "RendererTexturedSceneGpu[.]OcclusionQueryCostAndCoverage"
    "RendererVisibilityPipelineGpu[.](MaterialResolveComparison|PreviousDepthCompleteFrameCost)"
    "SceneCloth[.]DirectXMathProjection"
    "SceneNavigation[.]RecastMovingDoorAndStreamingWindowCosts"
)
string(JOIN "|" qualification_tests
    "AssetsL0Texture[.].+"
    "AssetsL1Texture[.](ImportStoreReopenAndDecode16Bit|LinearCapAndBc5PreservePerLevelHalfCodes|MetallicRoughnessRecipeUsesLinearEightBitChannels)"
    "AssetsL1Texture[.]NormalFilteringSeparatesReconstructionFromBlockEncoding"
    "AssetsOfflineGeometry[.].+"
    "RendererAtmosphereViewGpu[.](HomogeneousFogAttenuatesOnlyUpToItsRange|MetricOpticalDepth)"
    "RendererCausticComparisonGpu[.]ClosedSlab"
    "RendererDirectLightHardware[.](AllHitProposalsUseReceiverSpaceAndFreshVisibility|MovingProposalReprojection)"
    "RendererDirectReservoirGpu[.]FreshAndReusedProposalsMatchExhaustiveVisibility"
    "RendererGeometryComparisonGpu[.](GeometryQualitySweep|MovingCameraConsumesBoundedFeedback|MovingCameraTransfersDemandBetweenSurfaces|SharedDemandPreservesOffscreenCaster|SharedDemandFourWayReplacement)"
    "RendererIndirectRouteGpu[.]IndirectProvidersAndCoverage"
    "RendererL[0-3][A-Za-z]+[.].+"
    "RendererL4(Aperture|Direct|Environment|Incident|Layers|Sky)(Gpu)?[.].+"
    "RendererL4VisibilityGpu[.](ConvexReceiver|GrazingThinBlocker|IndependentSources|MovingBlockerAndLight)"
    "RendererL4VisibilityGpu[.](OpaqueBlocker|PartialAperture|TexturedMask)"
    "RendererLightingFrameHardware[.]ReferenceLighting"
    "RendererMaterialCoordinates[.].+"
    "RendererMaterialCoverageGpu[.]FilteredReliefUnderCutoutShadow"
    "RendererOutdoorSkyGpu[.](ClearSkyAgainstDoublePrecisionReference|LunarScatteringUsesSourceIlluminance|MatchedRasterAndSoftwarePath)"
    "RendererPbrtTransportGpu[.].+"
    "RendererPixelReference(Cpu|Gpu)[.].+"
    "RendererReferencePathGpu[.]Contracts"
    "RendererScatteringTransportGpu[.]Contracts"
    "RendererTextureSamplingGpu[.](L0NormalDecodeAndFiltering|L1ProductsAtEveryMip|L1IndependentBC5Selectors)"
    "RendererTextureSamplingGpu[.](MetricBumpRamp|MovingNormalFootprint|NormalXYHardwareControl|PerspectiveRoughnessAcrossMipPromotions|SignedDirectionAndTraceFootprint)"
)
# Label the slow tail from the Development suite and opt-in studies whose full
# workloads the ordinary run did not time. This is a scheduling hint.
string(JOIN "|" long_tests
    "RendererBenchmarkHardware[.](DirectScaling1080|LightScaling)"
    "RendererDirectLightHardware[.](AllHitProposalsUseReceiverSpaceAndFreshVisibility|MatchedGpuBudget|MovingProposalReprojection)"
    "RendererGeometryComparisonGpu[.]GeometryQualitySweep"
    "RendererIndirectRouteGpu[.]IndirectProvidersAndCoverage"
    "RendererLightingFrameHardware[.](Exterior|FusionComparison|Interior|ReferenceLighting)"
    "RendererOutdoorSkyGpu[.]MatchedRasterAndSoftwarePath"
    "RendererPbrtTransportGpu[.]Contracts"
    "RendererRayLayoutHardware[.]GodotBallControl"
    "RendererScatteringTransportGpu[.]Contracts"
)

foreach(test IN LISTS tajs_discovered_tests)
    if(test MATCHES "^Asset")
        set(subsystem assets)
    elseif(test MATCHES "^Ecs")
        set(subsystem ecs)
    elseif(test MATCHES "^Ui")
        set(subsystem ui)
    elseif(test MATCHES "^Settings")
        set(subsystem editor)
    elseif(test MATCHES "^Platform")
        set(subsystem core)
    else()
        string(REGEX MATCH "^[A-Z][a-z]+" subsystem "${test}")
        string(TOLOWER "${subsystem}" subsystem)
    endif()
    set(labels native ${subsystem})
    if(test MATCHES "^(${benchmark_tests})$")
        list(APPEND labels benchmark)
    elseif(test MATCHES "^(${qualification_tests})$")
        list(APPEND labels qualification)
    else()
        list(APPEND labels regression)
    endif()
    if(test MATCHES "^(${long_tests})$")
        list(APPEND labels long)
    endif()
    set(timeout 120)
    if(test MATCHES "Desktop[.]")
        list(APPEND labels gpu hardware desktop expensive)
        set_tests_properties("${test}" PROPERTIES RUN_SERIAL TRUE RESOURCE_LOCK graphics_device)
        set(timeout 300)
    elseif(test MATCHES "(Gpu|Hardware)[.]")
        list(APPEND labels gpu hardware offscreen expensive)
        set_tests_properties("${test}" PROPERTIES RESOURCE_LOCK graphics_device)
        set(timeout 900)
    else()
        list(APPEND labels cpu small)
    endif()
    if(test MATCHES "^RendererFsr|^GraphicsFrameGeneration")
        list(APPEND labels fsr capability)
    elseif(test MATCHES "Tier4Copies$")
        list(APPEND labels tier4 capability)
    elseif(test MATCHES "DirectHeapIndexing$")
        list(APPEND labels direct_heap_indexing capability)
    endif()
    set_tests_properties("${test}" PROPERTIES LABELS "${labels}" TIMEOUT "${timeout}")
    if(DEFINED ENV{TAJS_COVERAGE_PROFILE_DIR})
        string(SHA256 test_id "${test}")
        set_tests_properties("${test}" PROPERTIES
            ENVIRONMENT "LLVM_PROFILE_FILE=$ENV{TAJS_COVERAGE_PROFILE_DIR}/${test_id}-%m-%p.profraw")
    endif()
endforeach()
