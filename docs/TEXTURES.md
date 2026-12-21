# Texture specification

This specification covers sampled 2D textures, from decoded texels through
material lookup and residency. [Design](DESIGN.md#texture-and-material-ownership)
defines ownership, [Import conversion](DESIGN.md#conversion-contract) defines source translation, and
[Materials](MATERIALS.md) defines what sampled values mean at a surface.
[Architecture](ARCHITECTURE.md#geometry-and-texture-processing) records current
implementation choices.

## Source, product and binding

The texture asset preserves the original payload, source identity and authored
defaults. Decode into a declared extent, orientation, channel layout, transfer,
range and alpha association. Native 2D texel addresses increase right and down
from the top left. Apply source orientation and swizzles once during translation.
Check sizes, offsets, overflow and decode bounds before allocating or reading.

A cooked product is immutable. Its identity includes input content and
dependencies, effective interpretation, channel layout, extent, mip generation
and filter, codec and quality, and builder version. Include a cutoff, sampler
setting or other binding input in the cook key when changing it changes the
product. Two bindings can share bytes while choosing different UV mappings, or
can need separate products when one reads RGB as color and the other as data.
Keep source packaging, project compression and GPU encoding identifiable.

A runtime binding selects a product, UV chart, transform, U and V address
modes, minification, magnification and mip filters, and channel interpretation.
Resolve inherited values and overrides before checking compatibility. Texture
reimport changes derived products as required and preserves explicit overrides.
Native defaults select UV0, identity transform, repeat on both axes and linear
minification, magnification and mip filtering.

## Addressing and reconstruction

Reconstruct the selected UV chart at the hit. With offset `o`, rotation `R`
about the UV origin and diagonal scale `S`, sample `q = o + R S uv`. For
angle `t` in radians the rows of `R` are `(cos(t),-sin(t))` and `(sin(t),cos(t))`.
Transform derivatives with `R S` and leave them unwrapped. For a level with
extent `(W,H)`, texel `(i,j)` is centered at `((i+0.5)/W, (j+0.5)/H)`.

Address each integer tap independently on each axis. For positive extent `N`,
use `mod(i,n) = i - n floor(i/n)` for negative as well as positive indices.

| Address mode | Index used for a tap at `i` |
| --- | --- |
| Repeat | `mod(i,N)` |
| Clamp | `clamp(i,0,N-1)` |
| Mirror | Let `r = mod(i,2N)`. Use `r` if `r < N`, otherwise `2N-1-r`. |

- **Nearest** fetches `(floor(q.x W), floor(q.y H))` before addressing.
  For shader parity, multiply in binary32 before taking the floor.
  For example, `0.7f × 10` rounds to 7. Promoting the coordinate to binary64
  before multiplying would select row 6.
- **Linear** sets `p = q * (W,H) - (0.5,0.5)`, `i = floor(p)` and `f = p-i`.
  Fetch `T00`, `T10`, `T01` and `T11` at offsets `(0,0)`, `(1,0)`, `(0,1)`
  and `(1,1)` from `i`. The value is
  `lerp(lerp(T00,T10,f.x), lerp(T01,T11,f.x), f.y)`, where
  `lerp(a,b,t) = (1-t)a + tb`. Apply transfer decoding to taps before filtering.

For isotropic gradient sampling, let `D = (W,H)` at view level zero and let
`dx,dy` be the transformed UV gradients. The material sampler uses
`rho² = max(dot(D*dx,D*dx), dot(D*dy,D*dy))` and
`lambda = 0.5 log2(max(rho²,1e-20))`. Use magnification at level zero when
`lambda <= 0`, except when magnification is linear, minification is nearest
and a mip filter is enabled, in which case the crossover is `0.5`.
Otherwise use minification and the selected mip filter. With no mip filter,
sample level zero. For nearest mip selection, clamp `lambda` to the view's
level range and choose `floor(lambda + 0.5)`. For linear mip selection,
clamp first, sample the enclosing levels and blend by the fractional part.
Resolve texel coordinates at each level's extent, including when both mip
samples use nearest texels.

An explicit base-level lookup uses the magnification filter on the named
representation. Record the footprint source and actual level or levels.
Raster derivatives, visibility reconstruction and ray estimates can describe
different footprints. A reader without a valid gradient must declare its
fallback and report the resulting approximation. Current trace material reads
use base-level lookups. Terrain heightfields with endpoint grids have their
own sampling domain.

## Value interpretation and coverage

For UNORM8, divide codes by 255. For an sRGB color channel with normalized code
`s`, decode to linear light as `s/12.92` for `s <= 0.04045` and
`((s+0.055)/1.055)^2.4` otherwise. Alpha and scalar data are linear. Decode
color transfer once per stored value before weighting. Compare colors in the
[working space](DESIGN.md#light-and-color) of scene-linear Rec.709 RGB with D65 white.
Preserve finite signed and HDR values in float inputs where the signal permits.

- **Cutout.** For the native deterministic mask, read base-color alpha with
  the binding's UV chart, transform, address modes and magnification filter at
  cooked product level zero. Apply the [material coverage rules](MATERIALS.md#coverage-before-shading).
  The required cooked level must be available to participating raster, shadow
  and ray queries.
- **Editor source picking.** For an RGBA8 source lookup use the same address
  and reconstruction rules at decoded source level zero. With a `2×1` alpha
  row `[0,1]`, `u = 0.49`, unit opacity and cutoff `0.4`, nearest reads `0`
  and rejects, while linear reads `0.48` and accepts. Source-space picking can
  differ from cooked coverage after encoding or a resolution cap. Compare
  each reader with the product it actually sampled.
- **Normals.** For a UNORM tangent map, map stored components by `2s-1`.
  Keep signed Z in the three-component representation. A declared positive-Z
  XY product reconstructs `z = sqrt(max(0,1-x²-y²))` after texture filtering.
  Apply normal strength to XY, then transform with the tangent frame and
  normalize. Derive frame handedness from the chart and its transform. Fall
  back to the unperturbed shading normal if the mapped length squared is
  nonfinite or at most `1e-12`. Use the original hit and geometric normal for
  geometric queries.
- **Controls.** Sample scalar channels in their declared encoding and order.
  Roughness and metallic read G and B from the combined product, occlusion
  reads R, and a gloss-to-roughness recipe uses `1-gloss`. A material applies
  its field factors and ranges to these values. Compare the scattering
  response against a separate footprint-integrated shading control.

## Mip products and packing

Generate a chain by replacing each dimension `N` with `max(1,floor(N/2))`
until `1×1`. A dimension cap drops leading levels after filtering to the
desired extent. With mip generation disabled, keep only the first level that
meets the cap. A dimension cap changes the cooked base extent and leaves
original pixels available. Preserve compatible authored chains or report the
replacement. The current material 2D cook generates from the decoded base
level of sources such as DDS and KTX2.

For the area-box control from width `W` to `w` and height `H` to `h`, destination
texel `(x,y)` covers `[x W/w,(x+1) W/w) × [y H/h,(y+1) H/h)` in source texel
edge coordinates. Weight source texels by intersection area and divide by
`(W/w)(H/h)`. This includes fractional overlaps at odd edges. Build each next
level from the previous uncompressed level. Filter color in linear light and
for sRGB storage encode linear value `l` as `12.92 l` if `l <= 0.0031308` and
`1.055 l^(1/2.4) - 0.055` otherwise. Filter linear data componentwise. Account
for per-level UNORM rounding and compare against a float control to isolate
quantization. Record the source, filter, precision and encoder used.

Declare alpha association in the filter. When the intended signal is
alpha-weighted color, average `(aC,a)` and divide RGB by the averaged alpha
only if storing straight color with nonzero averaged alpha. Declare RGB for
the zero-alpha case. The current RGBA8 component box averages straight RGB
and alpha independently. A `2×1` alpha row `[0,1]` with cutoff `0.4` has one
covered texel, while its `1×1` box mip averages to `0.5` before rounding and
covers its whole footprint. A future coverage-specific mip product must
specify its cutoff, reference footprint and error criterion.

Pack fields only when UV chart, transform, sampler, available levels and
filtering and precision requirements are compatible. Evaluate the channel
recipe on the decoded inputs and preserve their authored references. The
current combined metallic-roughness recipe accepts equal extents and matching
mip and dimension settings, selects RGBA channels or constant one with optional
roughness inversion, and stores `(1,roughness,metallic,1)` in linear RGBA8
before optional block encoding. A distinct recipe or dependency revision must
invalidate the derived data. Compare packed samples with separate channel reads.

Choose storage that retains the required range, sign and channels. BC4 stores
linear R. BC5 stores two linear channels and has separate bindings for normal
XY and for the roughness/metallic pair remapped to G/B. BC3 supplies a separate
alpha block for coverage color. BC7 can hold RGBA. Automatic selection and
dimension restrictions are described in [Architecture](ARCHITECTURE.md#geometry-and-texture-processing).
4×4 block formats use `ceil(W/4)` blocks per row and `ceil(H/4)` block rows,
including levels smaller than one block. Record payload and physical residency
independently when padding, mapping granularity or shared backing affects cost.
Decode and measure the chosen block format against the same levels without
block encoding. An uncompressed normal control needs XYZ and, to isolate
compression from reconstruction, a second uncompressed control with XY and
the same Z reconstruction. XY discards original Z and cannot recover the
length of a filtered XYZ mean. Codec selection does not establish a loss bound.

## Residency

A resident whole-mip view publishes a contiguous suffix `[b,L]` of a named
cooked product revision. View level zero refers to product level `b`.
Constrain both samples of a mip blend to the published range. Record desired,
admitted, initialized and sampled levels separately. A cap, a coarse resident
view, the sampler's footprint and a failed lookup are distinct results.

Merge compatible demand at the finest required level across readers. A view
leaving releases its claim. Publish a replacement only after its complete
initialization, transfer completion and current-generation check. Keep old
backing through its last reader and GPU use. Charge the peak with both
generations in flight, counting shared backing once. A pending upload cannot
advance the sampled range. A reader that needs exact coverage or pinned detail
uses the required level or reports the unmet requirement. An allowed coarser
substitute must be identified. Sparse backing for whole levels still obeys
this contract. [Virtual texturing](DESIGN.md#streaming-virtual-texturing)
extends demand and validity to tiles.

## Qualification

Use independent texel and footprint controls with named source revisions,
layouts, bindings, sampled levels, output space and tolerances. Include exact
texel centers, boundaries and negative UVs under all three address modes.
Use independent channel ramps and an odd-edge impulse. Measure threshold
flips and lost or gained samples alongside alpha error. Test depth, shadow,
ray and picker masks with matched inputs and known exposed geometry behind the
cutout. Exercise negative-Z and opposing normals, mirrored charts, moving
subpixel highlights and signed HDR. For lossy formats report worst cases and
error distributions together with decoded and resident bytes. Run residency
checks with two views, blocked promotion and replacement during a reader's
use. Capture the old and new ranges and every attachment's observed revision.

The repository includes [mip and transfer controls](../tests/native/assets/l0_texture.cpp),
[texture sampling probes](../tests/native/renderer/texture_sampling.cpp),
[coverage checks](../tests/native/renderer/material_coverage.cpp),
[viewport picking checks](../tests/native/editor/viewport_picking.cpp) and
[streaming checks](../tests/native/renderer/textured_scene.cpp). Compare
sampling of identical data before measuring encoding, then measure the
shaded result separately. Use the same geometry and footprint for that
comparison. General ray footprints, coverage mip policy, alpha-weighted
cooking, and normal filtering that models subpixel shading remain open. No
single error limit is established for every signal, device and reader.
