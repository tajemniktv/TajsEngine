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

## Now

### M1 — Trustworthy foundations

**Which surface representations can their readers trust, and within what limits?**
[M1.1 — Imported reference surface](https://github.com/tajemniktv/TajsEngine/issues/314#issuecomment-8258960890)
established a baseline for [Textured.gltf](../tests/fixtures/rendering/Sources/Textured.gltf)
and its controlled variants. The tested placements retained their source
identity and material side under reflection even though projected winding
reversed. The odd-width texture recovered its filtered values after eviction
and camera repacking. Those results cover the measured inputs and readers.

[M1.2 — Geometry and coordinates](https://github.com/tajemniktv/TajsEngine/issues/316#issuecomment-8259957607)
followed the reopened, posed chart through shear, nonuniform scale and
reflection. Raster visibility and software rays retained the expected
tangent frame across the mirrored seam. The cutout separated geometric
intersection from visibility. Finite queries and picking distinguished
the closest placement in World metres from the closest local hit.

[M1.3 — Texture representation](https://github.com/tajemniktv/TajsEngine/issues/317#issuecomment-8260501924)
separated loss from reconstructing positive Z, block coding and filtering.
A nonnegative Z alone did not establish that XY preserved direction. The
compressed residency comparison found that an incompatible intermediate
extent can also pin finer levels. The catalog estimate leaves the benefit
of changing allocation policy unverified.

[M1.3b — Normal representation and filtering](https://github.com/tajemniktv/TajsEngine/issues/318#issuecomment-8263996758)
showed how averaging normals can lose a highlight. On Facade019A some
original XY pairs already reconstruct a tangent. The [hemisphere comparison](https://github.com/tajemniktv/TajsEngine/issues/318#issuecomment-8264701167)
traced an abrupt highlight to geometric replacement. Tilting rejected
normals reduced some errors but increased others under motion.

[M1.3c — Normal representation and automatic product selection](https://github.com/tajemniktv/TajsEngine/issues/319#issuecomment-8266679179)
compared signed XYZ and positive-Z XY under matched filtering. BC7 reduced
the worst base-level direction error on Facade019A but lost a nearly flat
[Hidden Alley normal](https://github.com/tajemniktv/TajsEngine/issues/319#issuecomment-8265142012).
The opt-in 5° comparison rejects Z sign changes. Its sampled angle limit
cannot bound highlight error. Keep signed XYZ as a control and check the
actual sampled direction before attributing a difference to scattering.

**[M1.4 — Material evaluation and scattering](https://github.com/tajemniktv/TajsEngine/issues/320)**
asks whether parameter interpretation and scattering match the declared
mathematical and physical models. In the [mapped horizon comparison](https://github.com/tajemniktv/TajsEngine/issues/320#issuecomment-8266861535),
a fixed frame preserved reciprocity. When Current or Tilt selected the
frame again after exchanging view and light, reflection could vanish in
one direction. The [view-independent comparison](https://github.com/tajemniktv/TajsEngine/issues/320#issuecomment-8267170411)
restored symmetric reflection in the tested cases. Sampling matched
integration for a white GGX metal, but a visible facet could go dark
and the tangent fallback still caused a jump.

The [explicit groove comparison](https://github.com/tajemniktv/TajsEngine/issues/320#issuecomment-8267386642)
found excess outgoing power at grazing incidence in all three mapped
modes, even when the fixed-view white environment response stayed below
one. A [GPU probe with measured facets](https://github.com/tajemniktv/TajsEngine/issues/320#issuecomment-8268688068)
matched single-reflection power and sampling for the groove. Moving a
flat strip from valley to crest changed explicit visibility while leaving
the normals and areas unchanged. The probe could not distinguish them.

The [relief comparison](https://github.com/tajemniktv/TajsEngine/issues/320#issuecomment-8269033901)
found that the same visible and lit fractions can cover different points.
Which roughness those points carry and where they project also changed
the result. The [raster height experiment](https://github.com/tajemniktv/TajsEngine/issues/320#issuecomment-8270901838)
needed a light query at the camera crossing to recover the tested
openings within two columns per boundary. It still missed the 5% error
screen in 13 of 36 benchmark comparisons. Keep it opt-in.

The [light connection comparison](https://github.com/tajemniktv/TajsEngine/issues/320#issuecomment-8271060388)
found an error under a spot light even with shadows off on a flat recess.
The shadow rays matched the supplied points, but the planar and displaced
receivers saw different blockers. In the [independent replay](https://github.com/tajemniktv/TajsEngine/issues/320#issuecomment-8271271315),
changing the position alone brought all twelve unshadowed views below
5% error. The inferred point still missed a displaced hit by 24.6 mm,
and the original plane could block the connection.

[Connected relief](https://github.com/tajemniktv/TajsEngine/issues/320#issuecomment-8271660552)
kept real blockers on both sides of the plane and met the 5% screen in
all 36 original views. The oblique opening still needed a separate check
to catch a mismatch between the ray origin and the projected UV. Two
external visibility decisions differed from ideal segment math. The
[contact checks](https://github.com/tajemniktv/TajsEngine/issues/320#issuecomment-8272638920)
localized them to the ray start exclusion and a triangle edge. Keep
the existing bias. Motion near those contacts remains unqualified.

Use Connected relief only as an opt-in raster comparison on continuous
charts with software shadows or shadows off. A hard map lost the blocker
behind the plane. A mirrored chart falsely shadowed a lit recess. Use
actual displacement when hits, silhouettes, chart crossings or shadows
on other surfaces depend on the height. The aligned subdivided panels
matched the analytic triangles in these checks.

The tested roughness producers reached the predicted GGX peak after
accounting for quantization. A combined coat, sheen and diffuse base
matched independent sampling and integration at normal incidence.
M1.5 can use these inputs with their declared frames, footprints and
precision. Keep the mapped energy and reciprocity failures visible.
Software primary rays still miss the ideal radiance target on tilted
surfaces after guide quantization. General layered energy conservation
and glossy interreflection remain unverified.

Reuse [independent controls](DESIGN.md#reference-hierarchy) for transfer,
geometry and shading. Review the first unexplained difference with the
responsible owner before changing a representation or selecting a default.

| Provisional investigation | Decision |
| --- | --- |
| M1.5 Consumer agreement | Which surfaces can raster visibility, rays, shadows and picking consume together? |
| M1.6 Integrated review | Which representations can be trusted, simplified, replaced or removed, and what remains unsupported? |

**Finish M1** after the integrated review establishes the supported
scope across these areas. Each supported step needs a tolerance or exact
invariant. Known bad inputs must fail at the expected step and clearing
derived data must leave the asset recoverable. When replacing a path,
move its callers and retire it. M1.1 alone cannot advance M2.

## Next

### M2 — Coherent rendering

On a verified M1 surface, hold primary visibility fixed while changing
lighting, then reverse the comparison. Exercise [contribution switches](DESIGN.md#light-transport),
fallbacks and a limited resource budget. Finish when each supported pair
explains its actual providers, accounts for light once and preserves the
work other readers need. Check the raw sum against matching terms.
Demonstrate that unsupported combinations report the missing requirement.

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
