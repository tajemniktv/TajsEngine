# TajsEngine roadmap

Author a Scene in the editor, try unsaved changes in Play and trace a
surprising result back to its cause. The same tools should work on a
single triangle and a busy street.

[Design](DESIGN.md) defines the destination. Start with the
[current objective](#now) to choose work and decide when to move on.
Keep the editor usable, protect authored data and measure complete
operations throughout. A problem in any of those areas can take priority
immediately.

## Starting point

The engine already has several ways to exercise the design.

- [Import and saving](ARCHITECTURE.md#import-ownership-and-persistence)
  support reviewed edits and frozen saves. [Play](ARCHITECTURE.md#play-and-simulation)
  can run from unsaved content while Edit advances independently.
  [Frozen Edit comparisons](ARCHITECTURE.md#matched-edit-captures) can
  replay headlessly using full source meshes and mip chains.
- [Terrain edits](ARCHITECTURE.md#terrain-and-residency) already feed
  render chunks and collision. [Physics and navigation](ARCHITECTURE.md#physics-and-navigation)
  have different update rules. Walking over a changed surface cannot
  establish that a previously baked route is still valid.
- [GPU detail](ARCHITECTURE.md#surface-publication-limits) is opt-in.
  Camera pages can coexist with exact caster and ray inputs. Compact
  ray slots refer back to the shared surface rows. Some
  [material readers](ARCHITECTURE.md#material-bindings-and-mip-demand)
  still require full products. The [static trials](https://github.com/tajemniktv/TajsEngine/issues/306#issuecomment-7803233151)
  leave adoption under motion and memory pressure open.
- [Frame planning](ARCHITECTURE.md#supported-rendering-combinations)
  supports raster and software camera hits. One evaluator owns the full
  lighting set per view. Partial path integration and temporal upscaling
  of interactive paths remain unsupported.

## M0 review — Architectural alignment

The [integrated review](https://github.com/tajemniktv/TajsEngine/issues/310#issuecomment-8256576467)
verified three operations on the RX 5700 XT. Repacking camera rows
preserved the tested ray hits and selection. Changing the resident mip
range preserved the selected product level when available. Undo during
a pending detail upload preserved Play’s launch content and the restored
Edit content through Save and reopen.

The combined check exposed why [work and output](DESIGN.md#what-should-change)
need separate checks. A binding can survive a row move while texture
demand still needs the new row. With a deliberately stale reference,
the sampled color stayed correct even as detail stopped returning.

These are short regressions. Picking is synchronous. The Undo case
starts after the coarse preview. The odd-width check covers one streaming
reader with an uncompressed product. Qualification under motion, multiple
readers and memory pressure remains open.

**M0 is complete for this scope.** The [quieter rerun](https://github.com/tajemniktv/TajsEngine/issues/310#issuecomment-8258059106)
passed the isolated primary modes check and all 294 selected regressions.
The earlier texture allocation failure did not recur. Its cause remains
open in the [resource-pressure investigation](https://github.com/tajemniktv/TajsEngine/issues/315).

## M1 review — Trustworthy foundations

The [integrated review](https://github.com/tajemniktv/TajsEngine/issues/321#issuecomment-8273454557)
established when the editor can select and place on the surface a camera
sees. The checks followed the imported
[panel](../tests/fixtures/rendering/Sources/Textured.gltf) through reopen,
product recovery, changes of detail and displacement. Keep source identity,
geometric intersection, material coverage and the contribution behind a
boundary distinct.

### From source to surface

- [M1.1](https://github.com/tajemniktv/TajsEngine/issues/314#issuecomment-8258960890)
  preserved the material side under reflection even when projected
  winding reversed. The odd-width panel recovered its filtered values
  after eviction and camera repacking.
- [M1.2](https://github.com/tajemniktv/TajsEngine/issues/316#issuecomment-8259957607)
  verified the posed chart under shear, nonuniform scale and reflection.
  Compare hits in World metres. Preserve the mirrored tangent frame
  and continue through cutouts.
- [M1.3](https://github.com/tajemniktv/TajsEngine/issues/317#issuecomment-8260501924)
  separated positive-Z reconstruction, block encoding and filtering.
  Incompatible compressed extents can pin finer levels. The catalog
  estimate alone cannot justify changing the allocator.
- [M1.3b](https://github.com/tajemniktv/TajsEngine/issues/318#issuecomment-8263996758)
  showed that averaging directions can erase highlights. On Facade019A
  some source XY pairs already reconstruct a tangent. [Changing the
  frame](https://github.com/tajemniktv/TajsEngine/issues/318#issuecomment-8264701167)
  reduced some errors and increased others in motion.
- [M1.3c](https://github.com/tajemniktv/TajsEngine/issues/319#issuecomment-8266679179)
  keeps signed XYZ as a control. BC7 reduced the worst base-level error
  on Facade019A but lost a nearly flat [Hidden Alley normal](https://github.com/tajemniktv/TajsEngine/issues/319#issuecomment-8265142012).
  The opt-in 5° limit checks sampled directions and Z signs. It cannot
  bound highlight error or resolve author intent.

### Material and geometry limits

[M1.4](https://github.com/tajemniktv/TajsEngine/issues/320#issuecomment-8272818614)
verified the tested roughness producers against GGX after quantization
and checked combined coat, sheen and diffuse sampling at normal incidence.
Account for software guide precision on tilted surfaces. Keep the
[exchanged-direction](https://github.com/tajemniktv/TajsEngine/issues/320#issuecomment-8266861535)
and [view-independent](https://github.com/tajemniktv/TajsEngine/issues/320#issuecomment-8267170411)
controls. Current and Tilt can lose reciprocity. View-independent can
go dark both ways. All three exceeded unit outgoing power on the
[tilted control](https://github.com/tajemniktv/TajsEngine/issues/320#issuecomment-8267386642).
[Facet areas](https://github.com/tajemniktv/TajsEngine/issues/320#issuecomment-8268688068)
and [averaged visibility](https://github.com/tajemniktv/TajsEngine/issues/320#issuecomment-8269033901)
cannot identify where light, view and roughness coincide. General layered energy
conservation and glossy interreflection remain open.

The [height experiment](https://github.com/tajemniktv/TajsEngine/issues/320#issuecomment-8270901838)
missed the 5% error target in 13 of 36 views. The [light connection](https://github.com/tajemniktv/TajsEngine/issues/320#issuecomment-8271060388)
and [receiver replay](https://github.com/tajemniktv/TajsEngine/issues/320#issuecomment-8271271315)
isolated the receiver position. [Connected relief](https://github.com/tajemniktv/TajsEngine/issues/320#issuecomment-8271660552)
met that target in all 36 original views. Keep it opt-in for continuous
raster charts with software shadows or shadows off. A hard map lost a
blocker and a mirrored chart falsely shadowed a lit recess. Keep the
current [contact bias](https://github.com/tajemniktv/TajsEngine/issues/320#issuecomment-8272638920).
Motion at those boundaries remains unqualified.

### Reader agreement and handoff

[M1.5](https://github.com/tajemniktv/TajsEngine/issues/321#issuecomment-8273454557)
corrected editor picks on displaced static meshes. Use actual geometry for changed hits,
silhouettes, mirrored chart crossings and shadows on other surfaces.
The synchronous picker and renderer share the displacement decision,
even when hidden casters consume the view budget.
The current World still owns the placement and material slot. Source
alpha can differ from a capped or compressed view. Picking a previous
displayed frame, arbitrary detail cuts and collision remain separate.

[M1.6](https://github.com/tajemniktv/TajsEngine/issues/321#issuecomment-8273454557)
retains the independent references and the named
comparison modes. Use matched frames, footprints and effective providers
for the next lighting comparison. Keep [resource pressure](https://github.com/tajemniktv/TajsEngine/issues/315)
open independently. The review selects no new rendering defaults.

## Now

### M2 — Coherent rendering

**When an author changes one rendering choice, can we explain which
surface the camera saw, where its light came from and why the work
changed?** Follow one operation from the editor through a matched capture.
Keep the [plan, controls and evidence on #322](https://github.com/tajemniktv/TajsEngine/issues/322).

Reopen the [M1 panel](https://github.com/tajemniktv/TajsEngine/issues/321#issuecomment-8273454557)
with an opaque backing visible through the mask. Change lighting with the
camera hit held fixed. Then change primary visibility with lighting held
fixed. Inspect a contribution, deny a resource, restore it and return to
Final. Preserve the author's settings throughout.

#### M2.1 — Match the camera observation

Start with four [Final requests](DESIGN.md#what-a-view-requests) on the
same World revision, camera, sample grid and resident inputs.

| First hit | Composable Lighting | Path Transport |
|---|---|---|
| Raster visibility buffer | Shade the resolved surface | Start TajsPT at the raster hit |
| Software camera ray | Shade the ray hit | Trace the primary and continue in TajsPT |

Check a covered sample, a hole exposing the backing and a camera miss.
Verify identity, side, depth, sampled material and light connection before
comparing radiance. Use a flat dielectric and a known directional light
to predict diffuse and specular separately. Restore the authored maps
to expose differences in footprint and filtering. Record what actually
ran for every cell. A fallback supplies evidence for its own method only.

#### M2.2–M2.5 — Follow the light and the work

| Investigation | Decision and distinguishing check |
|---|---|
| **M2.2 · Contribution accounting** | Can the [declared terms](DESIGN.md#light-transport) reconstruct the raw scene-linear result at matched samples? Count unlit color once. Hide an emitter from the camera while retaining its reflection. Keep the lamp's contribution at a later bounce when disabling first-hit direct light. Catch a duplicated environment share and an omitted lobe. |
| **M2.3 · Visibility and indirect coverage** | Which connections are blocked, covered or missing? Move an off-camera shutter, then place it beyond the light. Compare the segment, shadow factor and direct response. Move a reflected wall off screen, turn it black and remove it. A covered black hit must suppress the corresponding environment share. [Ambient visibility](DESIGN.md#tajsgi) applies only to unresolved diffuse environment light. |
| **M2.4 · Fallback and recovery** | What survives when a ray scene is pending or a work budget is cut? Record the first affected frame and the substitute. Compare the settled result with a fresh run. Preserve recovery requests and shared inputs. Use counters to verify that exclusive work stops after its last reader leaves. Report the missing requirement for rejected combinations. |
| **M2.5 · Views and history** | Can the author reproduce the result? Inspect a diagnostic and Path Reference in a second view, then return to Final. Preserve the first view and saved intent. Edit the shared mask and lighting separately. Check [history validity](DESIGN.md#history-acceptance-and-publication) for each affected reader and compare the editor's effective choices with a [matched capture](DESIGN.md#snapshots-and-captures). |

[Path Reference](DESIGN.md#reference-hierarchy) requests the full supported
set and shares TajsPT. Compare only matching terms and use independent
controls for shared code. The [current planner](ARCHITECTURE.md#supported-rendering-combinations)
assigns the enabled set to one evaluator. Keep a partial assignment
unsupported until it has disjoint ownership and a working composition.

#### M2.6 — Integrated review

**Finish M2** when each supported pair has reproducible evidence on one
revision for the observed surface, effective providers, raw sum, executed
work and recovery. Repeat the operation in a representative authored Scene
with an offscreen contributor. Set [error and uncertainty limits](DESIGN.md#conformance-and-uncertainty)
before measuring. Require negative controls to fail at the intended stage.
Report missing terms and unsupported inputs explicitly. Keep unexplained
differences open and rerun affected readers after each fix.

Use the review to decide which combinations can support later work and
which paths can be retired. Controlled denial leaves the [GPU allocation
investigation](https://github.com/tajemniktv/TajsEngine/issues/315) open.
Broader dynamic lighting and performance targets remain in M4 and M6.

## Later

These milestones can overlap. Authoring and simulation work can proceed
alongside rendering as soon as the relevant inputs are ready.

| Milestone | What would demonstrate it |
|---|---|
| **M3 — Scalable worlds** | Traverse a dense, [streamed World](DESIGN.md#streaming) with a second view. Show GPU selection and indirect work, independent camera, caster and ray detail, bounded peak memory and recovery after denied pages. Keep player collision available or stop motion safely. |
| **M4 — Dynamic lighting** | Move an occluder and an emissive surface through fog and out of view. Check direct shadows, diffuse bounce, reflections, transmission and [history](DESIGN.md#history-acceptance-and-publication) during fallback and recovery. Bound error against matching references and measure time to settle. |
| **M5 — Authoring and interaction** | Edit a linked Scene and paint terrain through detached TajsUI tools. Preview animation, Simulate and Play. Cross a cell boundary with an independent observer. Check input, listener, collision and route validity. Stop, undo one edit, save and reopen. Only the remaining authored changes should persist. |
| **M6 — Integrated performance** | Meet predeclared quality, responsiveness, frame-time and memory limits on [authored workloads](DESIGN.md#workloads-on-the-target-pc) on the 5800X and 8 GB RX 5700 XT. Include concurrent import, motion, edits and presentation. The [earlier 1080p trial](https://github.com/tajemniktv/TajsEngine/issues/274#issuecomment-7677691747) missed 16.67 ms offscreen. Remeasure the current build and report displayed cadence separately. |

**Research tools can advance alongside all milestones.** Grow the existing
comparison workflow toward [authored Fixtures and Experiments](DESIGN.md#fixtures-and-experiments).
Reproduce a saved run headlessly with the same inputs and effective
providers. Surface any mismatch before interpreting the results.

## Changing priorities

Keep one primary objective under **Now**. When it finishes or a blocker
changes the order, link the result, state what remains open and promote
the next useful outcome. Experiments can run ahead. Name the decision
they could change and leave [open choices](DESIGN.md#open-and-deferred-work)
unsettled until the evidence warrants a decision.

For each claim distinguish **implemented** (available), **verified** (passed
a named check), **qualified** (met declared limits on a workload) and
**adopted** (chosen as the default for that scope). For **deferred** or
**rejected** approaches, keep the reason and what would justify revisiting
them. Link the [evidence](DESIGN.md#evidence-for-a-decision) when changing
an outcome. Keep individual tasks and measurements in issues and PRs.
