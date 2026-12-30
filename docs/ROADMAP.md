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

At [083ca9c](https://github.com/tajemniktv/TajsEngine/commit/083ca9c5cf09b6c61739a341cfde8ef97c3ba12b)
the engine already has several ways to exercise the design.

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
  Camera pages can coexist with exact caster and ray inputs. Physical
  row indices still couple raster changes to ray updates. Some
  [material readers](ARCHITECTURE.md#material-bindings-and-mip-demand)
  still require full products. The [static trials](https://github.com/tajemniktv/TajsEngine/issues/306#issuecomment-7803233151)
  leave adoption under motion and memory pressure open.
- [Frame planning](ARCHITECTURE.md#supported-rendering-combinations)
  supports raster and software camera hits. One evaluator owns the full
  lighting set per view. Partial path integration and temporal upscaling
  of interactive paths remain unsupported.

## Now

### M0 — Architectural alignment

**Which readers actually need to change when a surface changes?**
Use the [execution plan and review](https://github.com/tajemniktv/TajsEngine/issues/310)
to track evidence. Trace [what changes](DESIGN.md#working-across-systems)
from storage to the result and identify unnecessary work. Start with geometry.
Extend the [existing checks](DEVELOPMENT.md#check-surface-contracts) on the
RX 5700 XT. Verify the intended provider ran. A full-detail replay can
hide a streaming failure.

1. **[Repack geometry](https://github.com/tajemniktv/TajsEngine/issues/311).**
   Insert and remove raster-only rows before a live
   ray record with an earlier pick in flight. Show which indices move
   while the placement stays fixed. Bracket a known off-screen hit with
   two finite segments, then move the blocker so the longer one misses.
   Resolve the pick against its original publication. Count remaps,
   rebuilds and uploads throughout. A correct hit can hide wasted work.
2. **[Change residency](https://github.com/tajemniktv/TajsEngine/issues/312).**
   Repeat the [odd-width lookup](DESIGN.md#addressing-and-reconstruction)
   with distinct colors per mip. Compare the full chain with only mip 0
   removed. Both should select product mip 2. Change the gradient to force
   a different level. Check the [current sampler](ARCHITECTURE.md#lighting-contributions)
   on hardware before treating the predicted mismatch as a GPU failure.
3. **[Edit shared content](https://github.com/tajemniktv/TajsEngine/issues/313).**
   Start Play with an unsaved material change.
   Accept an image reimport in Edit, then undo it while GPU work is pending.
   Play keeps its launch revision. Edit returns to the pre-import state
   even after the upload finishes. Stop must preserve the current document.
   Save and reopen to check identities and values. Extend the
   [document view cases](../tests/native/editor/document_views.cpp).

**Finish M0** when each case has a repeatable result, a control that can
expose a wrong answer and an explanation of the work that ran. Identify
the first responsible owner for each discrepancy. Fix it there or record
the affected scope, a safe restriction and a focused follow-up. Missing
observations stay open. Carry the useful short checks into regression
and keep broader qualification and timing runs separate. Review the
combined result on the integrated revision and identify the first M1
decision it supports before moving on.

## Next

### M1 — Trustworthy foundations

Use M0 findings to choose which representations to change first. Follow a
small imported asset through source conversion, storage, cooking, streaming
and shading. Check coordinates, topology, mask coverage, normal direction,
texture filtering, finite hits and scattering against [independent controls](DESIGN.md#reference-hierarchy).
Finish when each supported step has a stated tolerance or exact invariant,
known bad inputs fail at the expected step and clearing derived data leaves
the asset recoverable. When replacing a path, move its callers and retire it.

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
