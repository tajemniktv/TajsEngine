#pragma once
#include <intrin.h>

// The JPH decoder uses GCC bit scans inside its MSVC SIMD paths.
// _BitScan* also works on baseline x64 without BMI or LZCNT.
static inline int tajs_leading_zeroes(unsigned value) {
    unsigned long index;
    return _BitScanReverse(&index, value) ? 31 - (int)index : 32;
}
static inline int tajs_trailing_zeroes(unsigned value) {
    unsigned long index;
    return _BitScanForward(&index, value) ? (int)index : 32;
}
#define __builtin_clz tajs_leading_zeroes
#define __builtin_ctz tajs_trailing_zeroes
