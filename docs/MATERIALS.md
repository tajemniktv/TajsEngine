# TajsMaterials specification

This specification defines native material values, surface evaluation and the
reference quantities used to qualify implementations. A reader claiming support
for a combination must supply the required inputs and honor the corresponding
rules below. [Design](DESIGN.md#tajsmaterials) owns the cross-system contracts.
[Textures](TEXTURES.md) defines image interpretation, sampling and products.
[Import conversion](DESIGN.md#conversion-contract) defines source mappings and conversion limits.
[Architecture](ARCHITECTURE.md#materials-and-curves) describes current execution.

## Definition and resolution

A material definition has a scattering model, typed parameters and signal
producers. A property declares its identity, meaning, type, range, units,
default, allowed producers and combining rule. A scalar factor and its texture
binding are individually editable. An image is reusable content. Its binding
selects channels, encoding, coordinates, transform and sampler for a use.

1. Select the mesh section's material slot and apply any authored selection or
   placement replacement for that slot. Follow the selected material asset.
2. Resolve a material instance from the root to the leaf. An explicit override
   wins on that property, binding or model. Reset resumes inheritance. Preserve
   inactive values across model switches. Reject cycles and report missing
   parents, incompatible bindings and unresolved parameter identities.
3. Apply any supported local parameter overrides and evaluated animation at
   the declared observation. Expose the source of each effective value.
   A producer reads Scene or time inputs through declared connections.
4. Evaluate the requested outputs for the chosen surface, pose, time and
   footprint. Record the effective model, inputs and any substitutions. A
   missing dependency can invalidate one output while others remain evaluable.
   Publish resolved bindings and dependencies coherently at the selected
   revision. An older evaluation cannot replace a newer authored edit.

Stable exposed parameter identities survive renaming and reordering. A texture
binding override carries all mapping and sampling data it replaces. Clearing
an inherited binding is distinct from resetting its override. Treat a missing
required image or coordinate chart as an evaluation failure unless the reader
allows a declared substitute. An intentionally unbound slot has the neutral
value specified by its combining rule.

## Native properties

Defaults below describe a newly authored surface. Imports apply source defaults
and preserve the authored source meaning. The base is a two-sided, opaque,
non-emitting metallic-roughness dielectric. Numeric values are finite except
where an explicit representation describes infinity. RGB is scene-linear
Rec.709 with D65 white. Ranges for RGB apply per channel. Consult the reader's
support for a particular model and parameter combination.

The map notation describes the conventional native slot's logical input
channels, with R/G/B/A denoting red, green, blue and alpha. Multiply factors
by their decoded and filtered samples unless a different rule is listed.
An unbound multiplicative map contributes one. Color inputs use their declared
color encoding. Alpha, masks, gloss, normals and other data follow their own
linear or signed data encoding. Physical packing may change without changing
these inputs. An explicit producer supplying the final typed value has no
implicit second factor or color transform.

### Substrate and visibility

| Property | Type, range and default | Meaning and combination |
| --- | --- | --- |
| Base color | RGB [0,1], (0.5, 0.5, 0.5) | Diffuse reflectance for the dielectric share and normal-incidence reflection color for the metallic share. Multiply by base-color RGB and the interpolated vertex tint once. In specular-glossiness it is diffuse color. |
| Roughness | Scalar [0,1], 0.5 | Perceptual roughness. The metallic-roughness binding convention is G. Map the evaluated value to the model width once. |
| Metallic | Scalar [0,1], 0 | Metallic share of the substrate response. The metallic-roughness binding convention is B. At one the ordinary dielectric diffuse and transmission shares vanish. |
| Opacity | Scalar [0,1], 1 | Weight for mask or blend coverage. Multiply by straight base-color A and interpolated vertex alpha once. |
| Alpha cutoff | Scalar ≥0, 0 | Zero disables masking. A positive value thresholds effective opacity. Values above one reject all valid samples in mask mode. |
| Alpha blend | Boolean, false | Request compositing with effective opacity or an explicitly stochastic coverage estimate. Scope is per reader. |
| Double-sided | Boolean, true | Admit both sides for ordinary surface coverage. Preserve the geometric side and orient the shading frame for the accepted side. Optical boundary crossing uses the oriented interface rules. |
| Normal | Unit tangent-space direction, (0,0,1) | Decode the bound normal map with its declared chart, sign convention and component reconstruction. Use the base shading normal when deliberately unbound. |
| Normal scale | Signed scalar, 1 | Multiply decoded tangent X and Y, transform through the selected frame and normalize. Zero suppresses a valid positive-hemisphere tangent perturbation. |
| Occlusion strength | Scalar [0,1], 1 | Weight in `lerp(1, occlusion.R, strength)`. Applies to a declared unresolved ambient term. Integrated visibility already accounts for blockers. |
| Emission | RGB ≥0, (0,0,0) cd/m² | Scene-linear photometric emission with amplitude. Multiply by emissive RGB and emission strength. Luminance uses the working space's Y coefficients. Exposure is downstream. |
| Emission strength | Scalar ≥0, 1 | Independent dimensionless gain on emission. Zero emission is a valid result. |
| Unlit | Boolean, false | Display the evaluated base color without a lit surface response. An emissive contribution to lighting needs explicit, supported emission semantics. Coverage is evaluated independently. |

### Surface lobes and optical controls

| Property | Type, range and default | Meaning and combination |
| --- | --- | --- |
| Index of refraction | Scalar ≥1, 1.5 | Ordinary dielectric index relative to air. The stored compatibility value 0 denotes the imported unit-F₀ reflection convention and is distinct from an optical ratio. |
| Specular strength | Scalar [0,1], 1 | Weight the dielectric reflection contribution. The strength map uses A. |
| Specular color | RGB ≥0, (1,1,1) | Dielectric reflection tint, multiplied by specular RGB. Apply the tint to dielectric F₀ before bounding reflectance and applying strength. In specular-glossiness it supplies F₀ directly. |
| Specular-glossiness | Boolean, false | Select the diffuse plus RGB F₀ workflow. The specular-glossiness map carries specular RGB and gloss in A. Metalness is inactive. |
| Glossiness | Scalar [0,1], 1 | In specular-glossiness, evaluated perceptual roughness is `1 − glossiness × map.A`. Preserve the source expression when converting a gloss texture for another workflow. |
| Coat | Scalar [0,1], 0 | Weight of a separate upper dielectric lobe. The coat map uses R. A physical layer accounts for light crossing the coat to reach the substrate. |
| Coat roughness | Scalar [0,1], 0 | Perceptual roughness of the coat alone. The coat roughness map uses G. |
| Coat normal and scale | Tangent direction, (0,0,1). Signed scalar, 1 | Independently mapped coat shading direction with the same XY scaling rule. A missing coat map uses the unperturbed coat frame. |
| Sheen color | RGB [0,1], (0,0,0) | Color and weight of the grazing sheen lobe. Multiply by sheen RGB. |
| Sheen roughness | Scalar [0,1], 0 | Width control for sheen. The sheen roughness map uses A. |
| Anisotropy | Scalar [0,1], 0 | Amount of elongated microfacet response. Map B modulates amount. Decode map RG from [0,1] to [-1,1] and normalize in the mapped tangent/bitangent plane. With no valid direction use +T and diagnose invalid bound input. With no map use +T and unit modulation. |
| Anisotropy rotation | Angle in radians, 0 | Rotate the direction from +T toward +B for positive angles in its signed chart. A rotated or mirrored binding uses the effective chart. |
| Iridescence | Scalar [0,1], 0 | Blend weight between ordinary interface response and thin-film response. The iridescence map uses R. |
| Film IOR | Scalar ≥1, 1.3 | Refractive index of the film. |
| Film thickness at black and white | Two scalars ≥0 nm, 100 and 400 | Interpolate between endpoints by the film-thickness map's G. An unbound map uses the white endpoint. Zero physical thickness recovers the uncoated interface for this effect. |
| Transmission | Scalar [0,1], 0 | Weight of the dielectric specular transmission branch. The transmission map uses R. Fresnel governs interface reflection and transmission independently of coverage. |
| Diffuse transmission and color | Scalar [0,1], 0. RGB [0,1], (1,1,1) | Redistribute the eligible diffuse share through the opposite hemisphere. Weight uses A and tint uses RGB. |
| Thickness | Scalar ≥0 mesh-space m, 0 | Material thickness for the slab approximation, multiplied by thickness G. Declare how placement maps that thickness to a world distance. In the implicit volume convention a positive authored factor identifies a closed boundary. A traced volume uses distance along the actual ray segment. |
| Attenuation distance and color | Scalar ≥0 world m, 0. RGB [0,1], (1,1,1) | RGB transmittance after the named distance. Zero distance encodes no absorption. Apply Beer attenuation for actual or explicitly approximated traversal distance. |
| Dispersion | Scalar ≥0, 0 | Controls wavelength-dependent refraction. Zero disables dispersion. Identify the wavelength model or RGB approximation used by the reader. |
| Retroreflection | Scalar [0,1], 0 | Weight for response concentrated back toward the source. The retroreflection map uses R. |
| Scatter strength and color | Scalar [0,1], 0. RGB [0,1], (1,1,1) | Weight and albedo of the optional scattering extension. Strength uses A and color uses RGB. The reader declares the applicable thin-surface or volume model. |
| Scatter anisotropy | Scalar (-1,1), 0 | Phase asymmetry for the scattering extension. Positive g is forward and zero is isotropic for the Henyey–Greenstein phase function. |

### Geometry, media and fibers

| Property | Type, range and default | Meaning and combination |
| --- | --- | --- |
| Height and bump scale | Scalar height sample and signed metres per unit, 1 m per unit | Height is the linear height map's R. Zero sample is the reference height. Use the transformed chart and the world-space surface metric to evaluate the perturbation. An unbound height map contributes zero. |
| Displacement steps | Integer [0,6], 0 | Zero selects shading-only bump. For supported subdivided triangles each step splits a triangle into four. Displace in world metres along the declared displacement direction. |
| Interface IOR | Scalar ≥0, 0 | A positive value explicitly sets η_inside/η_outside. Zero selects the implicit IOR convention. |
| Thin interface | Boolean, false | An optical sheet uses a declared thin-interface law. It has no persistent interior segment. |
| Null interface | Boolean, false | Continue across the oriented boundary and update medium state without a surface scattering event. |
| Explicit boundary media | Boolean, false | Enable independent inside and outside medium definitions. Preserve the side indicated by the outward geometric normal. |
| Inside and outside absorption | Independent RGB coefficients ≥0 m⁻¹, both zero | Absorption per unit world distance. |
| Inside and outside scattering | Independent RGB coefficients ≥0 m⁻¹, both zero | Out-scattering per unit world distance. Their sum with the corresponding absorption must be finite. |
| Inside and outside phase g | Independent scalars (-1,1), both zero | Phase asymmetry in each medium, with positive g forward under the declared phase law. |
| Boundary density and absorption spectrum | Optional typed references, unbound | A nonnegative dimensionless local density scales coefficients along the world-distance integral. Spectral absorption has coefficients per metre with a declared wavelength basis and RGB conversion. Readers declare supported combinations. |
| Hair | Boolean, false | Select fiber scattering on eligible strand geometry. The hair model requires a strand frame and fiber IOR in [1,3]. Longitudinal angles use the plane perpendicular to the strand tangent. Azimuth rotates around the tangent. |
| Hair absorption | RGB ≥0 per strand radius, (0.5447, 0.9061, 1.781) | Absorption by the fiber interior. |
| Hair βₘ and βₙ | Two scalars [0.01,1], 0.3 each | Longitudinal and azimuthal fiber roughness respectively. |
| Hair cuticle tilt | Angle [-90°,90°], 2° | Fiber scale orientation. Convert to radians for evaluation. |

Bump changes the shading differential. For an oriented surface `P(u,v)`
with height `h` and unit normal `N`, differentiate `P + hN` in the
metric chart and orient the resulting normal consistently with `N`. Actual
displacement publishes changed geometry, conservative bounds, correspondence
and the applicable current and previous positions. Invalid charts and
unsupported displacement report the affected output and effective substitute.
Changing a shading-only input preserves geometric hit locations.

### Layered paint and decals

Native masked paint evaluates bottom to top. Each linear red mask
interpolates substrate color, perceptual roughness and metallic in their
typed spaces. Apply vertex tint once per substrate, form each mapped normal
in a common frame and normalize after interpolating it. Weight zero preserves
the previous value, one selects the overlay. A degenerate normal mix keeps
the previous valid normal and exposes the substitution. Apply any paint tint
and roughness modifiers after the ordered blends. Coverage, coat, emission
and the optical boundary continue to come from the substrate. A decal has
separate receiver eligibility and stable layer order.
[Design](DESIGN.md#decals) defines the decal boundary.

## Coverage before shading

- Evaluate the candidate's actual posed or displaced geometry, section and
  oriented side. Reject a disallowed back face. Preserve the original
  geometric orientation for medium transitions. A null optical interface can
  be invisible to camera shading while remaining a required transport event.
- Effective alpha is `opacity × vertexAlpha × mapAlpha`, with valid inputs
  in [0,1]. For a positive cutoff accept exactly when `alpha ≥ cutoff`.
  Rejected coverage lets the search continue. An opaque material with mask
  and blend disabled accepts independently of alpha.
- The deterministic mask control uses the agreed base-level texture, selected
  UV set and authored **magnification** filter. Apply the
  [texture sampling rules](TEXTURES.md#addressing-and-reconstruction).
  Readers claiming the control must agree on the sampled representation,
  alpha inputs and filter.
- Blend uses straight alpha on the accepted surface. Over a resolved
  background, the scene-linear color is
  `alpha × surfaceColor + (1 − alpha) × backgroundColor`.
  Ordered compositing resolves overlapping layers in a declared order.
  For stochastic coverage over a uniform sample `u ∈ [0,1)`, accept when
  `u < alpha`. Report the generator, seed, sample dimensions and policy.
  Optical transmission is evaluated by transport after geometric acceptance.
- Texture mips that preserve projected coverage can change individual
  decisions. Quantify ambiguity or refine near exact decision boundaries.
  Missing coverage data is incomplete unless a declared substitute can meet
  the reader's requirement. A match between two consumers of one shader
  cannot establish correctness.

## Procedural signals and evaluation domains

An expression port carries meaning as well as storage type. Linear RGB
reflectance, RGB luminance, RGB absorption, a position, a tangent direction,
a scalar and a discrete ID remain distinct even at equal channel counts.
Connections require compatible types, spaces, units and frequency or an
explicit conversion. Range validation applies to the evaluated output.
The Inspector presents exposed parameters and computed connections on one
definition. Replacing a connection is an explicit edit.

| Domain | Declared inputs and constraints |
| --- | --- |
| Asset or instance | Constants, exposed parameters, inherited bindings and explicit overrides. May fold independent expressions into a stored value. |
| Observation | Explicit time in seconds, weather or other named Scene values, stable identity and seeds. Freeze a coherent snapshot for a replay or accumulation. |
| Surface point | The requested pose, position space, chart, geometric or upstream shading frame, facing and interpolated attributes. UV-independent producers can evaluate without a UV set. |
| Footprint | Derivatives or a declared alternative over the same signal domain. For an affine map `q = Ap + b`, transform derivatives with `A` only. Unknown footprint and zero footprint are distinct. |
| Direction or view | Only the explicitly supplied ray, light direction or view projection. A secondary query with no screen projection cannot evaluate an implicit screen-space read. |
| Displacement | Inputs available before visibility, conservative amplitude or bounds, and an evaluation rule for motion. Disallow dependencies on the final displaced hit or a later screen pass. |

A material signal graph has acyclic dependencies among its outputs. Validate
type, unit, space, required context and stage before publication. Keep failed
edits atomic. Report unavailable inputs and keep independently evaluable
outputs. A nonlinear map needs local derivatives or a declared approximation.
For noise, seams or other discontinuities declare the filter's support and
the seed scope. For triplanar projections declare axes, signs, normalized
blend weights and the common frame used for normals. Derive weights from
an upstream normal so a mapped normal cannot depend on itself.

The existing author-time graph reads the resolved pre-edit material, combines
constants and parameters, and writes one validated value. It makes no
persistent procedural connection. Graph interchange, compiled execution,
node inventory and live Scene bindings remain open. A baked output's revision
depends on the producer, inputs, mapping, time and seed where relevant, and
the filtering and precision of the bake.

## Scattering and transport boundary

Use unit directions `v` and `l` pointing away from the hit toward the
previous and next vertices. The geometric normal defines the side and
separates reflection from transmission. The oriented shading frame
parameterizes the lobes. Compare a bare BSDF with a bare BSDF, in sr⁻¹ for
continuous scattering. Label cosine-weighted values and apply the projected
cosine only once. Visibility, self-intersection handling, emission and
exposure have separate contracts.

- **Diffuse control.** The Lambertian reference is `f = ρ/π` in its
  hemisphere. The cosine sampling density is `|n·l|/π` per steradian.
  With the other lobes disabled its projected integral is `ρ`.
  [PBRT diffuse reflection](https://pbr-book.org/4ed/Reflection_Models/Diffuse_Reflection)
- **GGX control.** Perceptual roughness `r` maps to slope width
  `α = r²`. For `r > 0` and `h = normalize(v + l)`,
  `D = α² / (π [1 + (n·h)²(α² − 1)]²)`. For height-correlated Smith
  masking use `G₂ = 1/(1 + Λ(v) + Λ(l))`, where
  `Λ(w) = (sqrt(1 + α² tan² θ_w) − 1)/2`.
  Reflection is `F D G₂ / (4 |n·v| |n·l|)` on its valid hemisphere.
  Check sharp lobes without cancellation near `n·h = 1`. The ideal
  zero-width limit is a delta. A finite width floor is explicit regularization.
  [PBRT microfacet theory](https://pbr-book.org/4ed/Reflection_Models/Roughness_Using_Microfacet_Theory)
- **Fresnel and transmission.** An untinted dielectric has normal-incidence
  `F₀ = ((η_t − η_i)/(η_t + η_i))²`. The reflected fraction is zero
  for matched indices and one under total internal reflection. Snell's law
  gives `sin θ_t = (η_i/η_t) sin θ_i`. For real transmitted cosine
  `c_t` and incident cosine `c_i`, the unpolarized reference is
  `F = (r_s² + r_p²)/2`, with
  `r_s = (η_i c_i − η_t c_t)/(η_i c_i + η_t c_t)` and
  `r_p = (η_t c_i − η_i c_t)/(η_t c_i + η_i c_t)`.
  A Schlick reflection fit with
  declared `F₀` and `F₉₀` uses `F₀ + (F₉₀ − F₀)(1 − cos θ)⁵`.
  Rough dielectric refraction needs its own half-vector and solid-angle
  Jacobian. In the radiance convention of the cited control, crossing from
  `η_i` to `η_t` in sampling adds the factor `(η_i/η_t)²` relative
  to the corresponding importance weight. Track the entered or exited
  medium even for a two-sided material.
  [Walter et al.](https://www.cs.cornell.edu/~srm/publications/EGSR07-btdf.html)
  · [PBRT dielectric BSDF](https://pbr-book.org/4ed/Reflection_Models/Dielectric_BSDF)
- **Attenuation.** Given color `C` at positive distance `d₀`, Beer
  transmittance over `d > 0` is `C^(d/d₀)` per channel. Zero travel or
  disabled absorption returns one. A black channel transmits zero at any
  positive travel with absorption enabled. Homogeneous participating media
  use `exp(−(σ_a + σ_s)d)` for the unscattered contribution. Add
  in-scattering and emission through their own terms.
  [PBRT transmittance](https://pbr-book.org/4ed/Volume_Scattering/Transmittance)

For an anisotropic GGX control with positive slope widths `α_x, α_y`,
use `D = 1/(πα_xα_y [(h_x/α_x)² + (h_y/α_y)² + h_z²]²)` in its
oriented frame. Equal widths recover the isotropic response. A reader
reports the width mapping it applies to the authored anisotropy amount.
Test a ninety-degree turn by swapping its principal axes. For fibers,
resolve the strand frame before testing longitudinal and azimuthal
scattering. [PBRT microfacet theory](https://pbr-book.org/4ed/Reflection_Models/Roughness_Using_Microfacet_Theory)
· [PBRT hair scattering](https://pbr-book.org/4ed/Reflection_Models/Scattering_from_Hair)

For sampling, return event type, direction, weight and the appropriate
measure. For continuous mixtures the total density at a direction is the
sum of each proposal density times its selection probability. A sampled
reflection half-vector converts to directional density by division by
`4 |v·h|`. Delta events keep their probability mass separate. Test sampling
against evaluation with independent integration. Test energy balance,
reciprocity in the declared measure and hemisphere leakage. A single-lobe
limit cannot qualify the energy behavior of the whole layered model.

## Qualification and open choices

| Reference control | Required comparison |
| --- | --- |
| Typed producers | Compare a constant 0.25, a resolved override, 0.5 × 0.5 and a linear float image filled with 0.25. An 8-bit code 64 yields 64/255 and carries its own quantization error. |
| Coverage | Compute addressed integer texels and filtered alpha independently. With a two-texel ramp (0, 1), clamp and nearest, an offset of 0.25 moves UV 0.25 to the exact boundary at 0.5 and selects alpha 1. An effective alpha of 0.5 passes cutoff 0.5. Include values on both sides of cutoff, cutoff zero, clockwise and mirrored placement, missing UV, and a visible-surface pick through a hole. Compare coverage and winning identity before color. |
| Frame and height | Use a mirrored chart and the signed directions `(0.6,0,±0.8)`. Test a metric ramp `h = 0.25x` with expected planar normal proportional to `(-0.25,0,1)`. Check actual displacement, bounds and hits separately. |
| Surface scattering | Integrate the bare reference lobes with independent high-precision quadrature. Test roughness limits, grazing, anisotropy directions, IOR 1, equal media, normal incidence and total internal reflection. Verify simulated samples against the same integrals and masses. |
| Emission and media | Compare scene-linear Y before exposure, Beer at zero and the attenuation distance, multiplicativity over adjacent segments and oriented boundary crossings. |

Pin source and pose, material revision, seed, views, effective channels,
footprints, sampled representation and approximation status. Set units,
tolerances and stochastic confidence before comparison. Use analytic or
independently implemented controls before using imported scenes as stress
cases. Agreement of consumers that share an evaluator establishes consistency.
[Design qualification](DESIGN.md#qualification) defines evidence scope.

Finite roughness floors, single-scattering energy loss, the RGB thin-film fit,
table-based sheen, slab thickness, spectral-to-RGB conversion and directional
environment lookups need error claims scoped to the path and configuration.
Full layered energy compensation, advanced lobe laws, runtime graph format,
ray footprints and coverage policies beyond the baseline remain open until
qualified for their intended readers.
