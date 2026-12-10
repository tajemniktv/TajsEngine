# Project render settings

Project Settings owns the project's concrete rendering choices. Open **Settings → Project** to edit them. Valid edits
update the project draft and its views; Undo/Redo and Save use the same document workflow as other authored content.
The project stores one value for each setting. There are no quality profiles or inherited render-setting layers.

Each row shows a reset icon on its left only when its value differs from the shipped default. Reset assigns that default
to the project value; it does not remove an override or establish inheritance. Disabling an effect preserves its selected
method and parameters, so it can be enabled again without reconstructing the previous choice.

Editor preferences and machine cache configuration remain outside Project Settings. Cameras, lights, environments, sky
and terrain remain authored scene or asset content. A view's camera, diagnostic output and Reference selection are view
state; they do not change the project's rendering choices.

## Categories and supported methods

| Category | Choices and controls |
| --- | --- |
| Geometry | Primary visibility: Raster, Visibility buffer or Software rays. GPU frustum and occlusion culling have separate controls. |
| Shadows | Hard maps, Filtered maps, Contact-hardening maps or Software rays. Filter scale controls the filtered map methods. |
| Global illumination | Environment diffuse or Diffuse probes. Probe spacing, trace radius, strength and updates per frame remain independently editable. |
| Reflections | Enable the reflection supplement and select Screen space or Screen space with ray fallback. Trace distance and strength control the supplement. |
| Ambient occlusion | Enable AO and select Screen space or Software rays. Radius and strength control the approximation. |
| Path transport | Composable lighting or Path lighting; sample limit, maximum bounces, samples per frame, denoising and continuous accumulation. |
| Reconstruction | None, TAA or FSR. FSR has Native AA, Quality, Balanced, Performance and Ultra performance modes, a None/TAA fallback, and sharpness. |
| Presentation | Frame generation request. The renderer reports availability for the current view and presentation provider. |
| Display | Exposure in EV, applied after scene-linear accumulation. |
| Implementation | Automatic or Bounded descriptors. This selects the renderer's material binding implementation. |

The software-ray choices use the engine's current software ray traversal. They do not select a hardware DXR implementation.
The UI exposes only implemented methods; separate path-traced GI, reflection or shadow providers are not implied by these
selectors.

Primary visibility chooses how the first visible surface is found. Lighting transport chooses how the Lighting output is
computed. Ordinary Path lighting uses the selected primary visibility where that combination is supported; participating
media require independent camera rays. Composable lighting uses its shadow, diffuse-indirect, AO and reflection-supplement
choices. Path lighting bypasses those composable effects and estimates transport itself. Their saved choices remain intact.

Disabling the reflection supplement does not disable material specular reflection. Similarly, AO is a composable contact
occlusion approximation, not a switch that removes physical occlusion from path transport.

FSR fallback is explicit. Selecting FSR and TAA fallback requests TAA when FSR cannot run for that view; selecting None
requests no alternative reconstruction. Progressive path accumulation has its own reconstruction and bypasses both FSR
and ordinary TAA. Frame generation is available only through a compatible non-path Lighting presentation route. Requested
values are retained even when the frame plan reports that an effect is unavailable or bypassed.

## Reference is a view override

The viewport's **Reference** command temporarily displays the raw path reference. Selecting it again restores the prior
ordinary output. Selecting another output leaves Reference and selects that output. Neither action edits Project Settings.

Reference requests independent camera rays and full authored terrain resolution. It bypasses composable lighting, path
denoising, TAA, FSR and frame generation, even if those choices are enabled for ordinary rendering. Exposure still controls
display of the accumulated result. The finite path budget is shared with ordinary Path lighting:

| Setting | Shipped default | Accepted range |
| --- | --- | --- |
| `path_sample_limit` | 32 samples per pixel | 1–1,048,576, integer |
| `path_max_bounces` | 3 scattering events | 1–64, integer |
| `path_samples_per_frame` | 1 sample per pixel per rendered frame | 0.01–32, fractional values supported |

These are typed settings. The sample target controls convergence. The rate controls work per rendered frame. At 0.25
SPP/frame, the viewport traces an immediate sample and then one sample every four rendered frames. It reuses the latest
image between batches and counts only samples actually traced. Generated presentation frames do not advance this cadence.

The renderer caps each batch at 32 SPP and at 256 requested bounce slots per pixel. For example, 64 bounces allow at most
4 SPP/frame. The project keeps the requested rate. Frame diagnostics record requested and effective options alongside
the number of generated and accumulated samples. The cap bounds one dimension of work. GPU time still depends on
resolution, scene complexity and transport.

`path_continuous` allows interactive path views to continue past the finite target up to 1,048,576 SPP. The hard ceiling
keeps sample indices and FP32 accumulation counts in range. Denoising is an ordinary Path lighting display choice.
Reference always presents the unfiltered estimator.

The existing geometry limits still apply. Points and lines use explicit raster primary coverage with surface-based
secondary rays. Combining point/line geometry with participating-medium interfaces is reported unavailable. Missing ray
scene data is also reported unavailable; it is not presented as a successful reference render.

## Descriptor implementation

`descriptor_binding=automatic` chooses the supported binding route: direct descriptor-heap indexing when available, an
extended descriptor table on supported adapters without direct indexing, or the bounded route on lower binding tiers.
`descriptor_binding=bounded` forces the bounded shaders and descriptor-table root signature even on a capable adapter.
It does not alter the adapter's reported capabilities.

The bounded material table contains **93 slots**, including the default white texture at slot zero. A scene can therefore
use **92 unique material texture views** on that route. Multiple bindings can share one view; distinct view requirements
can consume separate slots for the same source image. Exceeding the selected route's capacity produces an error rather
than silently dropping material textures. This is an implementation limit, not a claim that the hardware has only 92
texture slots.

The renderer's binding policy is fixed when its resources and pipelines are constructed. Editor views, previews,
thumbnails and capture hosts rebuild the affected renderer when the project choice changes. This also resets that
renderer's accumulated history. Direct renderer callers must construct a renderer with the requested binding policy;
prepare and record reject a mismatch. The switch provides a real compatibility/testing route, with no implied performance
advantage for either choice.

## Persistence and migration

Schema version 2 project files contain a `render_settings` object with every concrete value, including values equal to
defaults. Consequently, changing a shipped default later does not change a project's stored selection. Opening a Level
uses the owning project's render settings; the Level file retains its scene selections rather than a render-settings copy.
Hand-authored partial objects are accepted and initialize omitted fields from shipped defaults. Engine saves always write
the complete snapshot, so those saved values are explicit rather than inherited.

Schema version 1 projects are read using frozen legacy defaults. Their old project defaults and selected quality profile
are resolved once into concrete values. Explicit `false` and zero values are preserved. Old software-primary precedence,
FSR quality and TAA fallback behavior are retained. Legacy `reference_*` budget and display fields map to the corresponding
`path_*` fields. Inactive profiles do not become additional runtime choices.

Opening a legacy project does not rewrite its files. An explicit Project Settings save writes schema version 2 and removes
the legacy render-default/profile keys. Unknown settings, unsupported method names, wrong JSON types and out-of-range
values are rejected. Mixed legacy and version-2 render payloads are rejected rather than assigned ambiguous precedence.

## Command line

Enum values use stable names instead of numeric UI indices. For example:

```text
TajsEngine --project Scene.tproject --set-render-setting primary_visibility visibility_buffer
TajsEngine --project Scene.tproject --set-render-setting lighting_transport path
TajsEngine --project Scene.tproject --set-render-setting descriptor_binding bounded
TajsEngine --project Scene.tproject --set-render-setting ao_radius_m "25 cm"
TajsEngine --project Scene.tproject --set-render-setting path_samples_per_frame 0.25
TajsEngine --project Scene.tproject --reset-render-setting ao_radius_m
TajsEngine --open Scene.tproject --list-render-settings
```

The list has `setting`, `value`, `default` and `modified` columns. `modified` compares the stored value with its shipped
default. Distance controls accept supported unit text and store meters. Multiple edits in one command are validated
before the project is saved. The old profile/scope edit arguments are not part of the new interface.

`--path-samples` overrides the finite target and selects Reference for that capture. `--path-bounces` can override its
bounce depth. CLI captures ignore continuous mode and raise authored rates below 1 to 1 SPP/frame to avoid idle batches.
They run until the exact sample target, with the same per-frame workload cap. The capture report records the requested
and completed sample counts and the requested and effective frame rates. These overrides leave the saved settings intact.

## Implementation and test ownership

The model and schema live in `engine/scene/render_settings.*`; the versioned codec is in
`engine/scene/render_settings_codec.cpp`. `engine/project/native_project.*` owns project persistence and migration.
`engine/renderer/frame/renderer.cpp` maps authored choices into frame requests; `frame_plan.cpp` resolves actual providers
and the Reference override.

`tests/settings.cpp` covers concrete settings, enum choices, resets, strict decoding and legacy migration.
`tests/native/scene/project_authoring_session.cpp`, `tests/native/scene/scene_units.cpp` and `tests/workflows/native_storage.cmake` cover transactional edits,
save/reopen behavior, units and command-line storage. `tests/frame_plan.cpp` covers Reference canonicalization and restoration
of ordinary requests. These contracts are separate from GPU correctness and performance measurements.
See [settings and path verification](../validation/settings-path-validation.md) for the measured build, hardware gates and Cornell comparison.
