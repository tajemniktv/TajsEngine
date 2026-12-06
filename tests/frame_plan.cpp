#include "engine/renderer/frame/frame_plan.h"

#include <iostream>
#include <stdexcept>

namespace {
using namespace tajs::renderer;
using Product = FrameProduct;
using Provider = FrameProvider;

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void verify_dependencies(const FramePlan& plan) {
    auto produced = plan.published;
    for (unsigned index = 0; index < static_cast<unsigned>(Stage::Count); ++index) {
        const auto& pass = plan.pass(static_cast<Stage>(index));
        if (pass.execute) {
            require(pass.required, "Every recorded pass must be required by the frame.");
            require(includes(produced, pass.reads), "A recorded pass requires a product without a producer.");
            produced = produced | pass.writes;
        }
    }
    require(includes(produced, Product::DisplayImage), "Every frame must produce a presentable display image.");
    if (plan.available()) {
        require(includes(produced, plan.output_product), "The available selected output must be produced.");
    }
}

void verify_unknown_shadow_technique() {
    FrameOptions options;
    options.technique = static_cast<Technique>(-1);
    for (auto output : {Output::Lighting, Output::Visibility, Output::Reflections}) {
        options.output = output;
        const auto plan = make_frame_plan(options, {});
        verify_dependencies(plan);
        require(!plan.available() && !plan.executes(Stage::Visibility) && !plan.executes(Stage::Lighting),
                "A visibility-dependent output with an unknown technique must report unavailable and produce a preview.");
    }
    options.output = Output::Depth;
    require(make_frame_plan(options, {}).available(), "A depth preview should ignore the shadow technique.");
}

void verify_minimal_views() {
    FrameOptions            options;
    const FrameAvailability world{.ray_scene = RaySceneStatus::Populated, .has_instances = true, .has_local_shadow_views = true};
    options.output = Output::ShadowMap;
    auto plan = make_frame_plan(options, world);
    require(plan.executes(Stage::Shadow) && plan.update_directional_shadow && !plan.update_local_shadows,
            "Shadow depth should update only the selected directional map.");
    require(!plan.executes(Stage::Surface) && !plan.executes(Stage::Culling) && !plan.executes(Stage::Visibility),
            "A shadow depth preview should not run any camera passes.");
    auto cached = world;
    cached.directional_shadow_cached = true;
    plan = make_frame_plan(options, cached);
    require(!plan.executes(Stage::Shadow) && includes(plan.published, Product::DirectionalShadow),
            "A cached directional shadow must satisfy the preview without an update.");

    options.output = Output::BaseColor;
    plan = make_frame_plan(options, world);
    require(plan.executes(Stage::Culling) && plan.executes(Stage::Surface) && plan.executes(Stage::Materials) &&
                !plan.executes(Stage::Lighting) && !plan.executes(Stage::Shadow),
            "A material preview needs camera depth and geometry, with no lighting dependencies.");

    options.output = Output::ProbeDiffuse;
    plan = make_frame_plan(options, world);
    require(plan.uses_probes && plan.executes(Stage::Probes) && plan.executes(Stage::Lighting) && !plan.executes(Stage::Occlusion) &&
                !plan.executes(Stage::Shadow) && !plan.executes(Stage::Visibility),
            "The diffuse-probe diagnostic should be an isolated lighting product.");
    plan.set_probes_cached(true);
    require(!plan.executes(Stage::Probes) && includes(plan.published, Product::ProbeAtlas),
            "Probe preparation must expose a valid cached atlas.");
    plan.set_probes_cached(false);
    require(plan.executes(Stage::Probes) && !includes(plan.published, Product::ProbeAtlas), "A stale probe atlas must be produced again.");

    options.output = Output::Reflections;
    options.screen_reflections = false;
    plan = make_frame_plan(options, world);
    require(plan.executes(Stage::Lighting) && plan.executes(Stage::Reflections) &&
                includes(plan.pass(Stage::Reflections).reads, Product::Lighting) && !plan.composite_reflections,
            "Reflections-only preview needs scene lighting but should not composite reflections twice.");
    options.output = Output::Lighting;
    options.screen_reflections = true;
    options.temporal_antialiasing = true;
    plan = make_frame_plan(options, world);
    require(plan.composite_reflections && plan.output_producer.effective == Provider::TemporalLighting &&
                includes(plan.pass(Stage::Preview).reads, Product::ReconstructedLighting | Product::Reflections),
            "The display pass must read the resolved lighting and separate reflection output.");
}

void verify_ray_availability() {
    FrameOptions options;
    options.technique = Technique::RayTraced;
    options.ray_ambient_occlusion = true;
    options.screen_reflections = true;
    options.hybrid_reflections = true;
    options.diffuse_probes = true;
    const FrameAvailability missing{.has_instances = true, .has_local_shadow_views = true};
    auto                    plan = make_frame_plan(options, missing);
    require(plan.available() && plan.effective.technique == Technique::Hard &&
                plan.visibility == ProviderChoice{Provider::RayTracedShadows, Provider::HardShadows, FrameFallback::RaySceneUnavailable},
            "Raster shadows must declare why they were selected for missing ray data.");
    require(plan.occlusion.effective == Provider::ScreenSpaceOcclusion && plan.reflections.effective == Provider::ScreenSpaceReflections &&
                plan.diffuse.effective == Provider::EnvironmentDiffuse && !plan.effective.diffuse_probes && !plan.uses_probes &&
                !plan.executes(Stage::Probes),
            "All unavailable ray consumers must use their effective fallbacks.");
    require(plan.update_directional_shadow && plan.update_local_shadows, "The visibility fallback must produce both raster shadow inputs.");
    options.output = Output::Visibility;
    const FrameAvailability populated{.ray_scene = RaySceneStatus::Populated, .has_instances = true};
    plan = make_frame_plan(options, populated);
    require(includes(plan.pass(Stage::Visibility).reads, Product::RayScene | Product::CameraDepth | Product::GeometricNormals) &&
                !plan.executes(Stage::Shadow),
            "Software ray visibility reconstructs positions and offsets rays using the geometric normals.");
    options.output = Output::ProbeDiffuse;
    plan = make_frame_plan(options, missing);
    require(!plan.available() && plan.output_producer.fallback == FrameFallback::RaySceneUnavailable && !plan.executes(Stage::Probes) &&
                plan.executes(Stage::Preview),
            "The isolated probe view must report unavailable rather than presenting an approximation.");
    options.output = Output::PathReference;
    plan = make_frame_plan(options, missing);
    require(!plan.available() && plan.output_producer.requested == Provider::SoftwarePath && !plan.executes(Stage::Reference) &&
                plan.pass(Stage::Preview).reads == Product::None,
            "The reference display cannot read stale ray scene data.");
    const FrameAvailability empty{.ray_scene = RaySceneStatus::Empty};
    plan = make_frame_plan(options, empty);
    require(plan.available() && plan.executes(Stage::Reference) && !plan.executes(Stage::Surface) && !plan.executes(Stage::Lighting),
            "The empty ray scene should still trace the environment.");
    plan.set_reference_saturated(true);
    require(!plan.executes(Stage::Reference) && includes(plan.published, Product::ReferenceRadiance),
            "A saturated reference must publish the latest accumulated image.");
    plan.set_reference_saturated(false);
    require(plan.executes(Stage::Reference) && !includes(plan.published, Product::ReferenceRadiance),
            "An invalidated reference must resume recording samples.");
}

void verify_temporal_inputs() {
    FrameOptions current;
    current.ambient_occlusion = false;
    const auto previous = current;
    current.exposure_ev = 2;
    current.reflection_strength = 1;
    current.hybrid_reflections = true;
    current.ao_radius = 2;
    current.probe_strength = 0.6f;
    require(same_temporal_lighting_inputs(current, previous), "Display edits and disabled providers must keep the accumulated lighting.");
    current.diffuse_probes = true;
    require(!same_temporal_lighting_inputs(current, previous), "Changing a diffuse provider must invalidate lighting history.");
}

void verify_combinations() {
    for (unsigned option = 0; option < 32; ++option) {
        for (const auto output : viewport_outputs) {
            FrameOptions options;
            options.output = output;
            options.ambient_occlusion = (option & 1) != 0;
            options.ray_ambient_occlusion = (option & 2) != 0;
            options.screen_reflections = (option & 4) != 0;
            options.hybrid_reflections = options.screen_reflections;
            options.temporal_antialiasing = (option & 8) != 0;
            options.diffuse_probes = (option & 16) != 0;
            for (unsigned technique = 0; technique < techniques.size(); ++technique) {
                options.technique = static_cast<Technique>(technique);
                for (const auto ray_scene : {RaySceneStatus::Unavailable, RaySceneStatus::Empty, RaySceneStatus::Populated}) {
                    const FrameAvailability world{.ray_scene = ray_scene,
                                                  .has_instances = ray_scene != RaySceneStatus::Empty,
                                                  .has_local_shadow_views = true,
                                                  .directional_shadow_cached = option % 2 == 0,
                                                  .local_shadows_cached = option % 3 == 0,
                                                  .probes_cached = option % 5 == 0,
                                                  .reference_saturated = option % 7 == 0};
                    const auto              plan = make_frame_plan(options, world);
                    verify_dependencies(plan);
                    if (ray_scene != RaySceneStatus::Unavailable) {
                        bool reads_ray_scene = false;
                        for (const auto& pass : plan.passes) {
                            reads_ray_scene |= pass.required && includes(pass.reads, Product::RayScene);
                        }
                        require(frame_needs_ray_scene(options) == reads_ray_scene,
                                "Hosts must request the ray scene when any planned producer needs it.");
                    }
                }
            }
        }
    }
}
} // namespace

int main() {
    try {
        verify_unknown_shadow_technique();
        verify_minimal_views();
        verify_ray_availability();
        verify_temporal_inputs();
        verify_combinations();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
