# PBRT spectral data

`spectrum_data.h` contains spectral tables and alias metadata extracted from
[`mmp/pbrt-v4` at `20e41fd83789f12550e2c31b2047898c9e20e46c`](https://github.com/mmp/pbrt-v4/blob/20e41fd83789f12550e2c31b2047898c9e20e46c/src/pbrt/util/spectrum.cpp).
`UPSTREAM.json` records the original source SHA-256, generated table SHA-256,
revision, scope and integration method. The original Apache-2.0 license is
included and copied into the distributed asset notices by CMake.

Only numeric data and the full 88-entry alias/normalization registry are used.
The PBRT library, renderer, parser and build system are not dependencies.
The modified header retains the original copyright notices, extracts 92 tables,
changes `Float` to `constexpr double` and preserves the decimal table values.

## Integration in TajsEngine

`engine/assets/pbrt_spectrum.cpp` evaluates spectra at each integer wavelength
from 360 through 830 nm, inclusive, matching PBRT's 1 nm CIE integration domain.
Interpolation is linear. Authored sampled/file spectra are zero outside their
sample interval; built-in tables extend their endpoints over the visible domain.
Named illuminants use PBRT's CIE-Y normalization (`106.856895`).

Reflectance is integrated against the D65 spectral distribution and CIE 1931
two-degree XYZ matching functions. The XYZ-to-linear-sRGB matrix is derived
from the standard sRGB chromaticities and that same integrated D65 white.
This preserves a neutral reflector without correcting channels after conversion.
Emitted spectra are integrated directly against CIE XYZ, with PBRT's Y-integral
normalization, so the light's separate scale is not normalized away.

Conductor F0 is computed independently at every wavelength as
`((eta - 1)^2 + k^2) / ((eta + 1)^2 + k^2)`, then integrated as reflectance.
Converting eta and k independently to RGB before evaluating Fresnel is not used.
Normalized blackbody spectra evaluate Planck's law relative to the Wien peak,
using PBRT-v4's physical constants and a logarithmic form for numerical stability.

The renderer consumes RGB approximations. Import diagnostics identify spectral
transport reduction, out-of-gamut clipping and photopically averaged dielectric
IOR. The original scene and spectral-file dependencies remain in the managed
source data for reimport.

`tests/pbrt_import.cpp` verifies named Ag and Cu F0 against independent NumPy
integration of the pinned data, neutral reflectance, normalized D65, blackbody
intensity/color, general aliases, sampled endpoint behavior, managed spectral
file observation, native material values and invalid input diagnostics.
