#pragma once

#include "game_types.h"
#include <cstdint>
#include <vector>

namespace rf {

struct TextureImage {
    int width = 64;
    int height = 64;
    std::vector<uint8_t> rgba; // width * height * 4
};

// Generates gritty 64x64 PS1/PS2-era procedural pixel-art textures for every TexId.
TextureImage generateProceduralTexture(TexId id);

// Generates a 128x64 monochrome (white RGBA with alpha) bitmap font atlas
// containing 16x8 grid of 8x8 ASCII glyphs (codes 0..127, printable 32..126).
TextureImage generateBitmapFontAtlas();

} // namespace rf
