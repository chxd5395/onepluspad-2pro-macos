// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

namespace adreno {

// The rows of a surface that hold colours of an extended range as codes, and a texture of the colours themselves to draw to in their place:
// blending codes would blend the 384 that black is, too.
struct CodedRows {
    uint64_t colors, alpha;                            // addresses of the first texels; alpha is a byte each in a plane of its own, or none
    uint32_t bytesPerRow, alphaBytesPerRow;
    uint32_t words;                                    // blue, green, red and alpha in the high bits of 16 each, not packed in 32
    uint32_t srgb;                                     // the codes are of colours encoded with sRGB's curve, see shader::TextureCodes
    uint32_t texture;                                  // its slot, with one level to write
};
// Rows of words to copy to other rows.
struct CopiedRows {
    uint64_t from, to;                                 // addresses of the first words
    uint32_t bytesPerRowFrom, bytesPerRowTo;           // zero to copy one row over and over
};
constexpr uint32_t conversionThreads = 8;              // in a row and in a column of a threadgroup

}  // namespace adreno
