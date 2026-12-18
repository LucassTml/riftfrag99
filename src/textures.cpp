#include "textures.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace rf {

namespace {

inline uint32_t hashU32(uint32_t x) {
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

inline uint32_t hash2i(int x, int y, uint32_t seed) {
    uint32_t h = static_cast<uint32_t>(x) * 374761393u +
                 static_cast<uint32_t>(y) * 668265263u +
                 seed * 2246822519u;
    return hashU32(h);
}

inline float hash01(int x, int y, uint32_t seed) {
    return static_cast<float>(hash2i(x, y, seed) & 0x00FFFFFFu) / 16777216.0f;
}

inline int wrapMod(int v, int m) {
    int r = v % m;
    return r < 0 ? r + m : r;
}

inline float smoothstepf(float t) {
    t = clampf(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

inline float lerpf(float a, float b, float t) {
    return a + (b - a) * t;
}

// Seamlessly tileable bilinear value noise over [0, period)
float tileNoise(float x, float y, int period, uint32_t seed) {
    int ix = static_cast<int>(std::floor(x));
    int iy = static_cast<int>(std::floor(y));
    float fx = smoothstepf(x - static_cast<float>(ix));
    float fy = smoothstepf(y - static_cast<float>(iy));

    int x0 = wrapMod(ix, period);
    int y0 = wrapMod(iy, period);
    int x1 = wrapMod(ix + 1, period);
    int y1 = wrapMod(iy + 1, period);

    float v00 = hash01(x0, y0, seed);
    float v10 = hash01(x1, y0, seed);
    float v01 = hash01(x0, y1, seed);
    float v11 = hash01(x1, y1, seed);

    return lerpf(lerpf(v00, v10, fx), lerpf(v01, v11, fx), fy);
}

float tileFbm(float u, float v, int basePeriod, int octaves, uint32_t seed) {
    float sum = 0.0f;
    float amp = 0.5f;
    float norm = 0.0f;
    int period = basePeriod;
    for (int i = 0; i < octaves; ++i) {
        sum += amp * tileNoise(u * static_cast<float>(period),
                               v * static_cast<float>(period),
                               period,
                               seed + static_cast<uint32_t>(i) * 97u);
        norm += amp;
        amp *= 0.5f;
        period *= 2;
    }
    return norm > 0.0f ? (sum / norm) : 0.0f;
}

inline uint8_t toByte(float v) {
    int iv = static_cast<int>(std::round(clampf(v, 0.0f, 255.0f)));
    return static_cast<uint8_t>(std::clamp(iv, 0, 255));
}

// Gentle PS1 4x4 Bayer micro-dither to give authentic late-90s texture tactility
inline float bayer4x4(int x, int y) {
    static constexpr int M[16] = {
         0,  8,  2, 10,
        12,  4, 14,  6,
         3, 11,  1,  9,
        15,  7, 13,  5
    };
    return (static_cast<float>(M[(y & 3) * 4 + (x & 3)]) / 15.0f - 0.5f);
}

inline void setPx(TextureImage& img, int x, int y, float r, float g, float b, float a = 255.0f) {
    size_t idx = static_cast<size_t>((y * img.width + x) * 4);
    float d = bayer4x4(x, y) * 3.5f;
    img.rgba[idx + 0] = toByte(r + d);
    img.rgba[idx + 1] = toByte(g + d);
    img.rgba[idx + 2] = toByte(b + d);
    img.rgba[idx + 3] = toByte(a);
}

inline float distToSegment(float px, float py, float ax, float ay, float bx, float by) {
    float vx = bx - ax;
    float vy = by - ay;
    float wx = px - ax;
    float wy = py - ay;
    float lenSq = vx * vx + vy * vy;
    float t = lenSq > 1e-6f ? clampf((wx * vx + wy * vy) / lenSq, 0.0f, 1.0f) : 0.0f;
    float dx = px - (ax + vx * t);
    float dy = py - (ay + vy * t);
    return std::sqrt(dx * dx + dy * dy);
}

// ----------------------------------------------------------------------------
// Procedural 64x64 Texture Generators
// ----------------------------------------------------------------------------

void genConcreteDark(TextureImage& img) {
    for (int y = 0; y < 64; ++y) {
        for (int x = 0; x < 64; ++x) {
            float u = static_cast<float>(x) / 64.0f;
            float v = static_cast<float>(y) / 64.0f;

            // 2-course staggered concrete slabs
            int row = y / 32;
            int localY = y % 32;
            int bx = wrapMod(x + row * 16, 64);
            int localX = bx % 32;
            int blockId = row * 2 + (bx / 32);

            float fbm = tileFbm(u, v, 8, 4, 101u);
            float grit = hash01(x, y, 109u);
            float blockTint = (hash01(blockId, 3, 113u) - 0.5f) * 14.0f;

            float base = 66.0f + (fbm - 0.5f) * 34.0f + (grit - 0.5f) * 16.0f + blockTint;

            // Vertical soot & rain-streak grime pooling near seams
            float streak = tileNoise(u * 16.0f, v * 4.0f, 16, 127u);
            float grime = (1.0f - static_cast<float>(localY) / 31.0f);
            base -= streak * grime * 22.0f;

            // Chiseled mortar seams & bevels
            bool mortar = (localY <= 1 || localX <= 1);
            if (mortar) {
                base *= 0.36f;
            } else if (localY == 2 || localX == 2) {
                base += 15.0f; // top-left highlight
            } else if (localY == 31 || localX == 31) {
                base -= 14.0f; // bottom-right shadow
            }

            // Brutalist formwork tie-rod holes
            float hx = static_cast<float>(localX) - 16.0f;
            float hy = static_cast<float>(localY) - 16.0f;
            float hdist = std::sqrt(hx * hx + hy * hy);
            if (hdist < 2.2f) {
                base *= 0.32f;
            } else if (hdist < 3.4f && hy > 0.0f) {
                base += 10.0f;
            }

            // Hairline weathered crack across upper-left block
            float crackWobble = (tileNoise(u * 16.0f, v * 16.0f, 16, 139u) - 0.5f) * 3.0f;
            float dCrack = distToSegment(static_cast<float>(x) + crackWobble,
                                         static_cast<float>(y),
                                         10.0f, 6.0f, 26.0f, 29.0f);
            if (dCrack < 0.85f) {
                base *= 0.42f;
            }

            // Pitting speckles
            if (grit > 0.965f) {
                base -= 22.0f;
            }

            setPx(img, x, y, base * 0.97f, base * 0.99f, base * 1.04f);
        }
    }
}

void genMetalGrate(TextureImage& img) {
    for (int y = 0; y < 64; ++y) {
        for (int x = 0; x < 64; ++x) {
            float u = static_cast<float>(x) / 64.0f;
            float v = static_cast<float>(y) / 64.0f;
            float grain = tileFbm(u, v, 8, 3, 201u);
            float micro = hash01(x, y, 211u);

            // Outer steel frame + crossbeams dividing 4 grate quadrants
            bool outerFrame = (x < 5 || x >= 59 || y < 5 || y >= 59);
            bool crossBeam = (std::abs(x - 32) <= 2 || std::abs(y - 32) <= 2);

            float r = 0.0f, g = 0.0f, b = 0.0f;

            if (outerFrame || crossBeam) {
                float metal = 74.0f + (grain - 0.5f) * 26.0f + (micro - 0.5f) * 10.0f;

                // Bevel edges on beams
                bool hiEdge = (x == 0 || y == 0 || x == 30 || y == 30 || x == 59 || y == 59);
                bool loEdge = (x == 4 || y == 4 || x == 34 || y == 34 || x == 63 || y == 63);
                if (hiEdge) metal += 32.0f;
                if (loEdge) metal -= 26.0f;

                // Diamond-plate tread nubs on beams
                int tx = (x + y) & 7;
                int ty = wrapMod(x - y, 8);
                if ((tx == 3 && ty >= 2 && ty <= 5) || (ty == 3 && tx >= 2 && tx <= 5)) {
                    metal += 18.0f;
                }

                // Corner & center rivets
                const int rivets[9][2] = {
                    {3, 3}, {60, 3}, {3, 60}, {60, 60},
                    {32, 3}, {32, 60}, {3, 32}, {60, 32}, {32, 32}
                };
                for (int i = 0; i < 9; ++i) {
                    float dx = static_cast<float>(x - rivets[i][0]);
                    float dy = static_cast<float>(y - rivets[i][1]);
                    float d = std::sqrt(dx * dx + dy * dy);
                    if (d < 2.3f) {
                        metal = 115.0f - d * 18.0f + ((dx + dy < 0.0f) ? 28.0f : -18.0f);
                    }
                }

                r = metal * 0.94f;
                g = metal * 0.99f;
                b = metal * 1.08f;
            } else {
                // Grate mesh cells (8x8 pitch)
                int cx = x % 8;
                int cy = y % 8;
                bool bar = (cx <= 1 || cy <= 1);
                bool innerBevelHi = (cx == 2 || cy == 2);
                bool innerBevelLo = (cx == 7 || cy == 7);

                if (bar) {
                    float metal = 86.0f + (grain - 0.5f) * 24.0f;
                    if (cx == 0 || cy == 0) metal += 26.0f;
                    if (cx == 1 && cy == 1) metal += 14.0f;
                    r = metal * 0.92f;
                    g = metal * 0.98f;
                    b = metal * 1.07f;
                } else {
                    // Deep dark recessed under-grate pit with faint diagonal sub-strut
                    float sub = (((x + y) % 16) <= 1) ? 26.0f : 14.0f;
                    sub += (micro - 0.5f) * 6.0f;
                    if (innerBevelHi) sub -= 6.0f;
                    if (innerBevelLo) sub += 24.0f; // metallic specular lip catchlight
                    r = sub * 0.90f;
                    g = sub * 0.95f;
                    b = sub * 1.05f;
                }
            }

            // Subtle rust flecks near joints
            if (grain > 0.72f && (outerFrame || crossBeam)) {
                float rust = clampf((grain - 0.72f) * 3.5f, 0.0f, 0.7f);
                r = lerpf(r, 132.0f, rust);
                g = lerpf(g, 62.0f, rust);
                b = lerpf(b, 30.0f, rust);
            }

            setPx(img, x, y, r, g, b);
        }
    }
}

void genRustPlate(TextureImage& img) {
    for (int y = 0; y < 64; ++y) {
        for (int x = 0; x < 64; ++x) {
            float u = static_cast<float>(x) / 64.0f;
            float v = static_cast<float>(y) / 64.0f;

            // Vertical corrugation ribs
            float rib = std::sin(u * TWO_PI * 8.0f);
            float fbm = tileFbm(u, v, 8, 4, 307u);
            float fine = hash01(x, y, 313u);

            // Base weathered gunmetal-brown steel
            float steel = 78.0f + rib * 15.0f + (fbm - 0.5f) * 24.0f + (fine - 0.5f) * 12.0f;
            float r = steel * 0.96f;
            float g = steel * 0.94f;
            float b = steel * 0.92f;

            // Panel seams (horizontal mid seam + vertical seam)
            bool seam = (y == 0 || y == 32 || x == 0 || x == 32);
            bool hiBevel = (y == 1 || y == 33 || x == 1 || x == 33);
            bool loBevel = (y == 31 || y == 63 || x == 31 || x == 63);
            if (seam) { r *= 0.3f; g *= 0.3f; b *= 0.3f; }
            else if (hiBevel) { r += 22.0f; g += 20.0f; b += 18.0f; }
            else if (loBevel) { r -= 18.0f; g -= 18.0f; b -= 18.0f; }

            // Oxidized rust patches + downward gravity drip streaks
            float drip = tileNoise(u * 32.0f, v * 4.0f, 32, 331u);
            float rustField = fbm * 0.72f + drip * 0.38f;
            if (y % 32 < 14) {
                rustField += (1.0f - static_cast<float>(y % 32) / 14.0f) * 0.22f * drip;
            }

            if (rustField > 0.50f) {
                float t = clampf((rustField - 0.50f) * 3.2f, 0.0f, 1.0f);
                float deep = clampf((rustField - 0.68f) * 4.0f, 0.0f, 1.0f);
                float rr = lerpf(136.0f, 198.0f, deep) + (fine - 0.5f) * 22.0f;
                float rg = lerpf(56.0f, 92.0f, deep) + (fine - 0.5f) * 14.0f;
                float rb = lerpf(24.0f, 28.0f, deep);
                r = lerpf(r, rr, t);
                g = lerpf(g, rg, t);
                b = lerpf(b, rb, t);
            }

            // Bolt heads near panel seams + rust stain trailing below each bolt
            for (int py = 4; py < 64; py += 32) {
                for (int px = 5; px < 64; px += 14) {
                    float dx = static_cast<float>(x - px);
                    float dy = static_cast<float>(y - py);
                    float d = std::sqrt(dx * dx + dy * dy);
                    if (d < 2.2f) {
                        float sh = 122.0f - d * 20.0f + ((dx + dy < 0.0f) ? 24.0f : -22.0f);
                        r = sh * 1.05f;
                        g = sh * 0.92f;
                        b = sh * 0.80f;
                    } else if (std::abs(dx) < 2.0f && dy > 1.5f && dy < 15.0f) {
                        float fade = (1.0f - dy / 15.0f) * (1.0f - std::abs(dx) / 2.0f);
                        r = lerpf(r, 152.0f, fade * 0.65f);
                        g = lerpf(g, 58.0f, fade * 0.65f);
                        b = lerpf(b, 20.0f, fade * 0.65f);
                    }
                }
            }

            setPx(img, x, y, r, g, b);
        }
    }
}

void genHazardStripe(TextureImage& img) {
    for (int y = 0; y < 64; ++y) {
        for (int x = 0; x < 64; ++x) {
            float u = static_cast<float>(x) / 64.0f;
            float v = static_cast<float>(y) / 64.0f;

            float wear = tileFbm(u, v, 8, 4, 401u);
            float scratch = hash01(x, y, 409u);

            int diag = wrapMod(x + y, 16);
            bool isYellow = (diag < 8);
            bool stripeEdge = (diag == 0 || diag == 7 || diag == 8 || diag == 15);

            float r, g, b;
            if (isYellow) {
                r = 228.0f + (wear - 0.5f) * 30.0f;
                g = 176.0f + (wear - 0.5f) * 28.0f;
                b = 22.0f + (wear - 0.5f) * 14.0f;
            } else {
                r = 30.0f + (wear - 0.5f) * 16.0f;
                g = 32.0f + (wear - 0.5f) * 16.0f;
                b = 36.0f + (wear - 0.5f) * 18.0f;
            }

            // Subtle dark industrial steel trim bands at top & bottom
            if (y < 4 || y >= 60) {
                float m = 54.0f + (wear - 0.5f) * 20.0f;
                if (y == 3 || y == 60) m += 24.0f;
                if (y == 0 || y == 63) m -= 18.0f;
                r = m; g = m * 1.02f; b = m * 1.06f;
            } else {
                // Chipped paint exposing raw steel along stripe borders and high-wear patches
                float chipScore = wear + (stripeEdge ? 0.14f : 0.0f) + (scratch > 0.92f ? 0.18f : 0.0f);
                if (chipScore > 0.77f) {
                    float steel = 88.0f + (scratch - 0.5f) * 32.0f;
                    r = steel;
                    g = steel * 0.99f;
                    b = steel * 1.03f;
                } else if (wear < 0.30f) {
                    // Oil grime smudge
                    r *= 0.68f;
                    g *= 0.68f;
                    b *= 0.70f;
                }
            }

            setPx(img, x, y, r, g, b);
        }
    }
}

void genObsidianRune(TextureImage& img) {
    for (int y = 0; y < 64; ++y) {
        for (int x = 0; x < 64; ++x) {
            float u = static_cast<float>(x) / 64.0f;
            float v = static_cast<float>(y) / 64.0f;

            float fbm = tileFbm(u, v, 8, 4, 503u);
            float grit = hash01(x, y, 509u);

            // Gothic volcanic stone blocks (border masonry + central carved tablet)
            bool outerMortar = (x <= 1 || y <= 1 || x == 63 || y == 63);
            bool tabletBorder = (x >= 8 && x <= 55 && y >= 8 && y <= 55) &&
                                (x <= 10 || x >= 53 || y <= 10 || y >= 53);

            float stone = 34.0f + (fbm - 0.5f) * 24.0f + (grit - 0.5f) * 10.0f;
            float r = stone * 1.08f;
            float g = stone * 0.88f;
            float b = stone * 1.28f;

            if (outerMortar) {
                r *= 0.35f; g *= 0.35f; b *= 0.40f;
            } else if (x == 2 || y == 2) {
                r += 16.0f; g += 12.0f; b += 22.0f;
            } else if (x == 62 || y == 62) {
                r -= 12.0f; g -= 10.0f; b -= 14.0f;
            }

            if (tabletBorder) {
                if (x == 8 || y == 8 || x == 55 || y == 55) {
                    r *= 0.45f; g *= 0.40f; b *= 0.50f;
                } else {
                    r += 14.0f; g += 10.0f; b += 18.0f;
                }
            }

            // Quake-style geometric occult rune carved in the center (32,32)
            float fx = static_cast<float>(x);
            float fy = static_cast<float>(y);
            float d = 999.0f;
            // Central vertical spine
            d = std::min(d, distToSegment(fx, fy, 32.0f, 14.0f, 32.0f, 50.0f));
            // Upper diamond crown
            d = std::min(d, distToSegment(fx, fy, 32.0f, 14.0f, 44.0f, 26.0f));
            d = std::min(d, distToSegment(fx, fy, 32.0f, 14.0f, 20.0f, 26.0f));
            d = std::min(d, distToSegment(fx, fy, 44.0f, 26.0f, 32.0f, 38.0f));
            d = std::min(d, distToSegment(fx, fy, 20.0f, 26.0f, 32.0f, 38.0f));
            // Flanking angular horns / barbs
            d = std::min(d, distToSegment(fx, fy, 20.0f, 26.0f, 16.0f, 44.0f));
            d = std::min(d, distToSegment(fx, fy, 44.0f, 26.0f, 48.0f, 44.0f));
            // Lower cross-bar
            d = std::min(d, distToSegment(fx, fy, 22.0f, 44.0f, 42.0f, 44.0f));

            // Glowing crimson-amber emissive etch
            if (d < 5.5f) {
                float glow = std::exp(-d * 0.58f);
                float core = smoothstepf(1.0f - d / 1.85f);
                r += glow * 175.0f + core * 95.0f;
                g += glow * 42.0f  + core * 140.0f;
                b += glow * 16.0f  + core * 25.0f;
            }

            setPx(img, x, y, r, g, b);
        }
    }
}

void genMagmaGlow(TextureImage& img) {
    for (int y = 0; y < 64; ++y) {
        for (int x = 0; x < 64; ++x) {
            float u = static_cast<float>(x) / 64.0f;
            float v = static_cast<float>(y) / 64.0f;

            // Domain-warped seamless ridged cracks for molten lava rivers
            float wx = (tileFbm(u, v, 4, 3, 601u) - 0.5f) * 0.14f;
            float wy = (tileFbm(u, v, 4, 3, 613u) - 0.5f) * 0.14f;
            float n1 = tileFbm(u + wx, v + wy, 4, 4, 619u);
            float n2 = tileFbm(u - wy * 0.7f, v + wx * 0.7f, 8, 3, 631u);

            float ridge1 = 1.0f - std::abs(n1 * 2.0f - 1.0f);
            float ridge2 = 1.0f - std::abs(n2 * 2.0f - 1.0f);
            float heat = std::pow(clampf(ridge1, 0.0f, 1.0f), 2.3f) * 0.78f +
                         std::pow(clampf(ridge2, 0.0f, 1.0f), 3.0f) * 0.42f;
            heat = clampf(heat, 0.0f, 1.0f);

            float grit = hash01(x, y, 641u);
            float r, g, b;
            if (heat < 0.34f) {
                // Dark cooling basalt crust
                float crust = 24.0f + heat * 65.0f + (grit - 0.5f) * 14.0f;
                r = crust * 1.15f;
                g = crust * 0.85f;
                b = crust * 0.82f;
            } else if (heat < 0.65f) {
                // Deep crimson to blazing orange
                float t = (heat - 0.34f) / 0.31f;
                r = lerpf(110.0f, 245.0f, t);
                g = lerpf(24.0f, 108.0f, t);
                b = lerpf(10.0f, 14.0f, t);
            } else {
                // Incandescent orange-yellow to white-hot core
                float t = (heat - 0.65f) / 0.35f;
                r = lerpf(245.0f, 255.0f, t);
                g = lerpf(108.0f, 244.0f, t);
                b = lerpf(14.0f, 140.0f, t * t);
            }

            setPx(img, x, y, r, g, b);
        }
    }
}

void genJumpPadChevron(TextureImage& img) {
    for (int y = 0; y < 64; ++y) {
        for (int x = 0; x < 64; ++x) {
            float u = static_cast<float>(x) / 64.0f;
            float v = static_cast<float>(y) / 64.0f;
            float grit = hash01(x, y, 701u);
            float fbm = tileFbm(u, v, 8, 3, 709u);

            bool border = (x < 6 || x >= 58 || y < 6 || y >= 58);
            float r = 0.0f, g = 0.0f, b = 0.0f;

            if (border) {
                float m = 58.0f + (fbm - 0.5f) * 20.0f + (grit - 0.5f) * 10.0f;
                if (x == 0 || y == 0 || x == 58 || y == 58) m += 28.0f;
                if (x == 5 || y == 5 || x == 63 || y == 63) m -= 22.0f;
                r = m * 0.90f;
                g = m * 0.98f;
                b = m * 1.12f;

                // Hazard caution ticks on left/right metallic frame
                if (((x >= 1 && x <= 4) || (x >= 59 && x <= 62)) && (y >= 10 && y <= 53)) {
                    if (((y / 6) & 1) == 0) {
                        r = 225.0f; g = 185.0f; b = 28.0f;
                    }
                }
                // Corner rivets
                const int corners[4][2] = {{3, 3}, {60, 3}, {3, 60}, {60, 60}};
                for (int i = 0; i < 4; ++i) {
                    float d = std::hypot(static_cast<float>(x - corners[i][0]),
                                         static_cast<float>(y - corners[i][1]));
                    if (d < 2.1f) { r = 140.0f; g = 150.0f; b = 165.0f; }
                }
            } else {
                // Recessed dark energy pad with subtle scanlines
                float scan = ((y & 1) == 0) ? 1.0f : 0.78f;
                r = 16.0f * scan;
                g = 24.0f * scan;
                b = 34.0f * scan;

                // Two bold upward-pointing chevrons (apex toward y=0)
                float fx = static_cast<float>(x);
                float fy = static_cast<float>(y);
                float d1 = std::min(distToSegment(fx, fy, 13.0f, 30.0f, 32.0f, 13.0f),
                                    distToSegment(fx, fy, 32.0f, 13.0f, 51.0f, 30.0f));
                float d2 = std::min(distToSegment(fx, fy, 13.0f, 49.0f, 32.0f, 32.0f),
                                    distToSegment(fx, fy, 32.0f, 32.0f, 51.0f, 49.0f));
                float dChev = std::min(d1, d2);

                // Electric cyan glow field + neon yellow-white rim accent
                float glow = std::exp(-dChev * 0.28f);
                r += glow * 35.0f;
                g += glow * 170.0f;
                b += glow * 215.0f;

                if (dChev < 3.6f) {
                    // Neon cyan body with crisp yellow outer edge & white core
                    if (dChev < 1.5f) {
                        r = 215.0f; g = 255.0f; b = 255.0f;
                    } else if (dChev < 2.7f) {
                        r = 36.0f;  g = 242.0f; b = 255.0f;
                    } else {
                        r = 245.0f; g = 228.0f; b = 52.0f;
                    }
                }
            }

            setPx(img, x, y, r, g, b);
        }
    }
}

void genPortalVortex(TextureImage& img) {
    for (int y = 0; y < 64; ++y) {
        for (int x = 0; x < 64; ++x) {
            float dx = (static_cast<float>(x) - 31.5f) / 31.5f;
            float dy = (static_cast<float>(y) - 31.5f) / 31.5f;
            float rad = std::sqrt(dx * dx + dy * dy);
            float ang = std::atan2(dy, dx);

            // Swirling multi-arm spiral energy
            float spiralA = std::sin(ang * 4.0f + rad * 11.5f);
            float spiralB = std::sin(ang * 2.0f - rad * 7.0f + 1.1f);
            float energy = 0.5f + 0.35f * spiralA + 0.15f * spiralB;

            // Bright hot energy core
            float core = std::exp(-rad * rad * 6.5f);
            float ring = std::exp(-std::pow((rad - 0.62f) * 5.2f, 2.0f)) * 0.45f;
            float spark = (hash01(x, y, 809u) > 0.965f && rad < 0.88f) ? 0.55f : 0.0f;

            float intensity = clampf(energy * (1.0f - rad * 0.45f) + core * 0.95f + ring + spark, 0.0f, 1.35f);

            float r = clampf(intensity * 55.0f + core * 210.0f + spark * 180.0f, 0.0f, 255.0f);
            float g = clampf(intensity * 215.0f + core * 120.0f, 0.0f, 255.0f);
            float b = clampf(intensity * 168.0f + core * 145.0f, 0.0f, 255.0f);

            // Darken outer portal rim into gothic tech frame
            if (rad > 0.92f) {
                float rim = clampf((rad - 0.92f) * 6.0f, 0.0f, 1.0f);
                r = lerpf(r, 22.0f, rim);
                g = lerpf(g, 38.0f, rim);
                b = lerpf(b, 36.0f, rim);
            }

            setPx(img, x, y, r, g, b);
        }
    }
}

void genCyberArmorBot(TextureImage& img) {
    for (int y = 0; y < 64; ++y) {
        for (int x = 0; x < 64; ++x) {
            float u = static_cast<float>(x) / 64.0f;
            float v = static_cast<float>(y) / 64.0f;

            // Brushed titanium grain (diagonal-horizontal)
            float brush = tileNoise(u * 4.0f, v * 32.0f, 32, 907u);
            float fbm = tileFbm(u, v, 8, 3, 911u);
            float micro = hash01(x, y, 919u);

            float metal = 62.0f + (brush - 0.5f) * 20.0f + (fbm - 0.5f) * 18.0f + (micro - 0.5f) * 8.0f;

            // Angled armor plate seams
            bool panelSeam = (y == 0 || y == 22 || y == 46 || x == 0 || x == 32);
            bool bevelHi = (y == 1 || y == 23 || y == 47 || x == 1 || x == 33);
            bool bevelLo = (y == 21 || y == 45 || y == 63 || x == 31 || x == 63);

            if (panelSeam) metal *= 0.35f;
            else if (bevelHi) metal += 26.0f;
            else if (bevelLo) metal -= 18.0f;

            float r = metal * 0.94f;
            float g = metal * 0.98f;
            float b = metal * 1.12f;

            // Red/orange hazard energy seam across upper chest plate
            if (y >= 17 && y <= 20) {
                float pulse = (y == 18 || y == 19) ? 1.0f : 0.65f;
                r = 248.0f * pulse;
                g = 68.0f * pulse;
                b = 24.0f * pulse;
            }
            // Diagonal shoulder hazard chevron ticks
            if (y >= 4 && y <= 12 && (x >= 4 && x <= 18)) {
                if (((x + y) & 7) < 4) {
                    r = 215.0f; g = 75.0f; b = 22.0f;
                } else {
                    r = 24.0f; g = 24.0f; b = 28.0f;
                }
            }

            // Brushed dark radiator vent slats in lower-right & lower-left panels
            if (y >= 49 && y <= 60 && ((x >= 6 && x <= 26) || (x >= 38 && x <= 58))) {
                int slat = (y - 49) % 3;
                if (slat == 0) {
                    r = 16.0f; g = 18.0f; b = 22.0f;
                } else if (slat == 1) {
                    r = 96.0f; g = 104.0f; b = 116.0f;
                } else {
                    r = 46.0f; g = 50.0f; b = 58.0f;
                }
            }

            // Armor hex bolts
            const int bolts[4][2] = {{27, 6}, {58, 6}, {27, 40}, {58, 40}};
            for (int i = 0; i < 4; ++i) {
                float d = std::hypot(static_cast<float>(x - bolts[i][0]),
                                     static_cast<float>(y - bolts[i][1]));
                if (d < 2.0f) {
                    r = 148.0f; g = 152.0f; b = 162.0f;
                }
            }

            setPx(img, x, y, r, g, b);
        }
    }
}

void genWeaponMetal(TextureImage& img) {
    for (int y = 0; y < 64; ++y) {
        for (int x = 0; x < 64; ++x) {
            float u = static_cast<float>(x) / 64.0f;
            float v = static_cast<float>(y) / 64.0f;

            // Fine horizontal machined-steel brush strokes
            float brush = tileNoise(u * 4.0f, v * 64.0f, 64, 1009u);
            float fbm = tileFbm(u, v, 8, 3, 1013u);
            float micro = hash01(x, y, 1019u);

            float m = 78.0f + (brush - 0.5f) * 26.0f + (fbm - 0.5f) * 18.0f + (micro - 0.5f) * 8.0f;

            // Receiver upper/lower chamfered rails
            if (y == 10 || y == 53) m -= 34.0f;
            else if (y == 11 || y == 54) m += 36.0f; // bright edge wear highlight
            else if (y == 9 || y == 52) m += 18.0f;

            // Subtle metallic edge wear scratches along ridges
            if ((y == 11 || y == 12 || y == 54) && micro > 0.72f) {
                m += 38.0f;
            }

            // Cooling vent slots in center receiver
            if (y >= 24 && y <= 39 && x >= 10 && x <= 53) {
                int slot = (x - 10) % 7;
                if (slot < 4) {
                    m = 18.0f + static_cast<float>(y - 24) * 0.8f;
                    if (y == 39) m += 34.0f; // lower lip specular
                } else if (slot == 4) {
                    m += 22.0f;
                }
            }

            // Recessed screws
            const int screws[4][2] = {{6, 6}, {57, 6}, {6, 58}, {57, 58}};
            for (int i = 0; i < 4; ++i) {
                float dx = static_cast<float>(x - screws[i][0]);
                float dy = static_cast<float>(y - screws[i][1]);
                float d = std::sqrt(dx * dx + dy * dy);
                if (d < 2.6f) {
                    m = (std::abs(dx - dy) < 0.75f) ? 24.0f : (128.0f - d * 16.0f);
                }
            }

            setPx(img, x, y, m * 0.94f, m * 0.98f, m * 1.06f);
        }
    }
}

void genTrimStrip(TextureImage& img, float coreR, float coreG, float coreB,
                  float glowR, float glowG, float glowB, uint32_t seed) {
    for (int y = 0; y < 64; ++y) {
        for (int x = 0; x < 64; ++x) {
            float u = static_cast<float>(x) / 64.0f;
            float v = static_cast<float>(y) / 64.0f;
            float brush = tileNoise(u * 8.0f, v * 32.0f, 32, seed);
            float grit = hash01(x, y, seed + 17u);

            float dy = std::abs(static_cast<float>(y) - 31.5f);

            if (dy <= 9.5f) {
                // Bright glowing emissive light strip with dark cage ribs every 16px
                int ribPos = x % 16;
                if (ribPos == 0 || ribPos == 15) {
                    float metal = 34.0f + (grit - 0.5f) * 10.0f;
                    setPx(img, x, y, metal + glowR * 0.12f, metal + glowG * 0.12f, metal + glowB * 0.12f);
                } else {
                    float center = clampf(1.0f - dy / 9.5f, 0.0f, 1.0f);
                    float hot = std::pow(center, 1.8f);
                    float shimmer = 0.95f + 0.05f * std::sin(u * TWO_PI * 4.0f);
                    float r = lerpf(glowR, coreR, hot) * shimmer;
                    float g = lerpf(glowG, coreG, hot) * shimmer;
                    float b = lerpf(glowB, coreB, hot) * shimmer;
                    setPx(img, x, y, r, g, b);
                }
            } else {
                // Industrial dark steel structural housing with inner light spill
                float m = 48.0f + (brush - 0.5f) * 18.0f + (grit - 0.5f) * 10.0f;
                if (y == 0 || y == 63) m -= 18.0f;
                if (y == 1 || y == 20 || y == 43) m += 24.0f;
                if (y == 21 || y == 42) m -= 22.0f;

                // Rivets along top/bottom frame
                if ((y == 10 || y == 53) && (x % 16 == 8)) {
                    m += 40.0f;
                }

                float spill = std::exp(-(dy - 9.5f) * 0.22f) * 0.42f;
                float r = m * 0.94f + glowR * spill;
                float g = m * 0.98f + glowG * spill;
                float b = m * 1.05f + glowB * spill;
                setPx(img, x, y, r, g, b);
            }
        }
    }
}

void genFloorTile(TextureImage& img) {
    for (int y = 0; y < 64; ++y) {
        for (int x = 0; x < 64; ++x) {
            float u = static_cast<float>(x) / 64.0f;
            float v = static_cast<float>(y) / 64.0f;
            float fbm = tileFbm(u, v, 8, 4, 1201u);
            float grit = hash01(x, y, 1213u);

            // 2x2 grid of heavy 32x32 chamfered octagonal stone-metal tiles
            int lx = x % 32;
            int ly = y % 32;
            int tx = x / 32;
            int ty = y / 32;
            int cx = std::min(lx, 31 - lx);
            int cy = std::min(ly, 31 - ly);
            int cornerDist = cx + cy;

            float tileTone = (hash01(tx, ty, 1217u) - 0.5f) * 12.0f;
            float base = 84.0f + (fbm - 0.5f) * 28.0f + (grit - 0.5f) * 14.0f + tileTone;

            // Corner diamond steel inset plates at intersections
            if (cornerDist < 6) {
                base = 56.0f + (grit - 0.5f) * 10.0f;
                if (cornerDist == 5) base *= 0.45f; // seam around diamond inset
                else if (cornerDist <= 2) base += 22.0f; // raised center stud
            } else if (lx == 0 || ly == 0) {
                base *= 0.35f; // deep grout seam
            } else if (lx == 1 || ly == 1 || (cornerDist == 6 && lx < 16 && ly < 16)) {
                base += 18.0f; // top-left bevel
            } else if (lx == 31 || ly == 31 || (cornerDist == 6 && lx >= 16 && ly >= 16)) {
                base -= 16.0f; // bottom-right bevel
            }

            // Boot scuff & grime near tile edges
            float edgeProx = 1.0f - clampf(static_cast<float>(std::min(cx, cy)) / 8.0f, 0.0f, 1.0f);
            base -= edgeProx * fbm * 18.0f;

            setPx(img, x, y, base * 0.96f, base * 0.98f, base * 1.02f);
        }
    }
}

void genCeilingPanel(TextureImage& img) {
    for (int y = 0; y < 64; ++y) {
        for (int x = 0; x < 64; ++x) {
            float u = static_cast<float>(x) / 64.0f;
            float v = static_cast<float>(y) / 64.0f;
            float fbm = tileFbm(u, v, 8, 3, 1301u);
            float grit = hash01(x, y, 1307u);

            // 2x2 deep recessed steel coffers
            int lx = x % 32;
            int ly = y % 32;
            int edge = std::min({lx, 31 - lx, ly, 31 - ly});

            float m = 50.0f + (fbm - 0.5f) * 18.0f + (grit - 0.5f) * 8.0f;

            if (edge == 0) {
                m = 20.0f;
            } else if (edge < 4) {
                // Raised outer structural rib
                m = 66.0f + (fbm - 0.5f) * 16.0f;
                if (lx == 1 || ly == 1) m += 16.0f;
                if (lx == 30 || ly == 30) m -= 14.0f;
            } else if (edge == 4) {
                // Step-down shadow into coffer recess
                m = 24.0f;
            } else {
                // Deep recessed coffer with industrial vent slats
                m = 34.0f + (fbm - 0.5f) * 12.0f;
                if (lx >= 8 && lx <= 23 && ly >= 8 && ly <= 23) {
                    int slat = ly % 4;
                    if (slat == 0 || slat == 1) m = 16.0f;
                    else if (slat == 2) m = 48.0f;
                }
            }

            setPx(img, x, y, m * 0.92f, m * 0.97f, m * 1.08f);
        }
    }
}

void genCrateAmmo(TextureImage& img) {
    for (int y = 0; y < 64; ++y) {
        for (int x = 0; x < 64; ++x) {
            float u = static_cast<float>(x) / 64.0f;
            float v = static_cast<float>(y) / 64.0f;
            float fbm = tileFbm(u, v, 8, 3, 1409u);
            float grit = hash01(x, y, 1423u);

            // Military olive-drab steel crate base
            float olive = 78.0f + (fbm - 0.5f) * 24.0f + (grit - 0.5f) * 12.0f;
            float r = olive * 0.88f;
            float g = olive * 0.98f;
            float b = olive * 0.62f;

            int edge = std::min({x, 63 - x, y, 63 - y});
            bool cornerBracket = ((x < 12 || x >= 52) && (y < 12 || y >= 52)) && edge < 8;

            if (cornerBracket) {
                // Heavy dark riveted steel corner brackets with metallic edge wear
                float m = 52.0f + (grit - 0.5f) * 14.0f;
                if (edge <= 1) m += 46.0f; // worn bare metal edge
                r = m * 0.95f; g = m * 0.98f; b = m * 1.02f;
            } else if (edge < 6) {
                // Outer raised crate frame
                r *= 0.82f; g *= 0.82f; b *= 0.82f;
                if (x == 0 || y == 0 || x == 58 || y == 58) { r += 26.0f; g += 26.0f; b += 18.0f; }
                if (x == 5 || y == 5 || x == 63 || y == 63) { r -= 22.0f; g -= 22.0f; b -= 16.0f; }
            } else {
                // Recessed inner crate face with horizontal rib grooves
                if (y == 6 || x == 6) { r *= 0.45f; g *= 0.45f; b *= 0.45f; }
                if ((y % 12) == 0) { r *= 0.72f; g *= 0.72f; b *= 0.72f; }

                // Bold stenciled yellow X cross-bars + center ammo bar emblem
                float fx = static_cast<float>(x);
                float fy = static_cast<float>(y);
                float dCross = std::min(distToSegment(fx, fy, 14.0f, 14.0f, 50.0f, 50.0f),
                                        distToSegment(fx, fy, 50.0f, 14.0f, 14.0f, 50.0f));
                bool stencilStrip = (y >= 28 && y <= 35 && x >= 14 && x <= 49);
                bool stencilMask = (dCross < 3.4f || stencilStrip);

                // Subtle stenciled break gaps for authentic spray-paint look
                if (stencilMask && std::abs(x - 32) > 1 && fbm > 0.25f) {
                    r = 232.0f + (grit - 0.5f) * 18.0f;
                    g = 192.0f + (grit - 0.5f) * 16.0f;
                    b = 34.0f;
                }
            }

            setPx(img, x, y, r, g, b);
        }
    }
}

void genCrateHealth(TextureImage& img) {
    for (int y = 0; y < 64; ++y) {
        for (int x = 0; x < 64; ++x) {
            float u = static_cast<float>(x) / 64.0f;
            float v = static_cast<float>(y) / 64.0f;
            float fbm = tileFbm(u, v, 8, 3, 1511u);
            float grit = hash01(x, y, 1523u);

            int edge = std::min({x, 63 - x, y, 63 - y});

            // Clean weathered white-grey clinical med-panel
            float panel = 204.0f + (fbm - 0.5f) * 26.0f + (grit - 0.5f) * 10.0f;
            float r = panel * 0.96f;
            float g = panel * 1.00f;
            float b = panel * 1.03f;

            if (edge < 5) {
                // Dark reinforced metallic border
                float m = 74.0f + (fbm - 0.5f) * 18.0f;
                if (x == 0 || y == 0) m += 30.0f;
                if (x == 63 || y == 63) m -= 22.0f;
                r = m * 0.92f; g = m * 0.99f; b = m * 1.04f;
            } else if (edge == 5 || edge == 6) {
                // Subtle clinical green accent pinstripe inside the frame
                r = 46.0f; g = 188.0f; b = 112.0f;
            } else {
                // Glowing medical cross emblem in the center (green outer glow + crisp crimson-red cross core)
                int dx = std::abs(x - 32);
                int dy = std::abs(y - 32);

                bool inCross = (dx <= 5 && dy <= 16) || (dy <= 5 && dx <= 16);
                bool inCrossRim = (dx <= 7 && dy <= 18) || (dy <= 7 && dx <= 18);

                // Soft emerald glow behind cross
                float distCross = std::min(
                    std::hypot(static_cast<float>(std::max(0, dx - 5)), static_cast<float>(std::max(0, dy - 16))),
                    std::hypot(static_cast<float>(std::max(0, dx - 16)), static_cast<float>(std::max(0, dy - 5)))
                );
                float halo = std::exp(-distCross * 0.25f) * 0.45f;
                r = lerpf(r, 40.0f, halo);
                g = lerpf(g, 245.0f, halo);
                b = lerpf(b, 130.0f, halo);

                if (inCross) {
                    float bevel = (x < 32 || y < 32) ? 20.0f : -18.0f;
                    r = 235.0f + bevel;
                    g = 38.0f + std::max(0.0f, bevel * 0.6f);
                    b = 46.0f + std::max(0.0f, bevel * 0.6f);
                    // Hot white-pink specular cross center
                    if (dx <= 2 && dy <= 2) {
                        r = 255.0f; g = 140.0f; b = 140.0f;
                    }
                } else if (inCrossRim) {
                    // Crisp glowing emerald trim framing the red cross
                    r = 42.0f;
                    g = 238.0f;
                    b = 118.0f;
                }
            }

            // Corner bolts
            const int bolts[4][2] = {{3, 3}, {60, 3}, {3, 60}, {60, 60}};
            for (int i = 0; i < 4; ++i) {
                if (std::hypot(static_cast<float>(x - bolts[i][0]),
                               static_cast<float>(y - bolts[i][1])) < 1.9f) {
                    r = 160.0f; g = 168.0f; b = 175.0f;
                }
            }

            setPx(img, x, y, r, g, b);
        }
    }
}

// ----------------------------------------------------------------------------
// Crisp 8x8 Bitmap Font Table for ASCII 32..126 (Bit 7 = left, Bit 0 = right)
// ----------------------------------------------------------------------------

constexpr uint8_t FONT_8X8[95][8] = {
    // 32 ' '
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    // 33 '!'
    {0x18, 0x3C, 0x3C, 0x18, 0x18, 0x00, 0x18, 0x00},
    // 34 '"'
    {0x66, 0x66, 0x24, 0x00, 0x00, 0x00, 0x00, 0x00},
    // 35 '#'
    {0x36, 0x36, 0x7F, 0x36, 0x7F, 0x36, 0x36, 0x00},
    // 36 '$'
    {0x18, 0x3E, 0x60, 0x3C, 0x06, 0x7C, 0x18, 0x00},
    // 37 '%'
    {0x62, 0x64, 0x08, 0x10, 0x26, 0x46, 0x00, 0x00},
    // 38 '&'
    {0x38, 0x6C, 0x38, 0x76, 0xDC, 0xCC, 0x76, 0x00},
    // 39 '\''
    {0x18, 0x18, 0x30, 0x00, 0x00, 0x00, 0x00, 0x00},
    // 40 '('
    {0x0C, 0x18, 0x30, 0x30, 0x30, 0x18, 0x0C, 0x00},
    // 41 ')'
    {0x30, 0x18, 0x0C, 0x0C, 0x0C, 0x18, 0x30, 0x00},
    // 42 '*'
    {0x00, 0x66, 0x3C, 0xFF, 0x3C, 0x66, 0x00, 0x00},
    // 43 '+'
    {0x00, 0x18, 0x18, 0x7E, 0x18, 0x18, 0x00, 0x00},
    // 44 ','
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0x18, 0x30},
    // 45 '-'
    {0x00, 0x00, 0x00, 0x7E, 0x00, 0x00, 0x00, 0x00},
    // 46 '.'
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0x18, 0x00},
    // 47 '/'
    {0x02, 0x06, 0x0C, 0x18, 0x30, 0x60, 0x40, 0x00},
    // 48 '0'
    {0x3C, 0x66, 0x6E, 0x76, 0x66, 0x66, 0x3C, 0x00},
    // 49 '1'
    {0x18, 0x38, 0x18, 0x18, 0x18, 0x18, 0x7E, 0x00},
    // 50 '2'
    {0x3C, 0x66, 0x06, 0x1C, 0x30, 0x60, 0x7E, 0x00},
    // 51 '3'
    {0x3C, 0x66, 0x06, 0x1C, 0x06, 0x66, 0x3C, 0x00},
    // 52 '4'
    {0x0C, 0x1C, 0x3C, 0x6C, 0x7E, 0x0C, 0x0C, 0x00},
    // 53 '5'
    {0x7E, 0x60, 0x7C, 0x06, 0x06, 0x66, 0x3C, 0x00},
    // 54 '6'
    {0x3C, 0x60, 0x7C, 0x66, 0x66, 0x66, 0x3C, 0x00},
    // 55 '7'
    {0x7E, 0x06, 0x0C, 0x18, 0x30, 0x30, 0x30, 0x00},
    // 56 '8'
    {0x3C, 0x66, 0x66, 0x3C, 0x66, 0x66, 0x3C, 0x00},
    // 57 '9'
    {0x3C, 0x66, 0x66, 0x3E, 0x06, 0x0C, 0x38, 0x00},
    // 58 ':'
    {0x00, 0x18, 0x18, 0x00, 0x18, 0x18, 0x00, 0x00},
    // 59 ';'
    {0x00, 0x18, 0x18, 0x00, 0x18, 0x18, 0x30, 0x00},
    // 60 '<'
    {0x06, 0x0C, 0x18, 0x30, 0x18, 0x0C, 0x06, 0x00},
    // 61 '='
    {0x00, 0x00, 0x7E, 0x00, 0x7E, 0x00, 0x00, 0x00},
    // 62 '>'
    {0x60, 0x30, 0x18, 0x0C, 0x18, 0x30, 0x60, 0x00},
    // 63 '?'
    {0x3C, 0x66, 0x06, 0x1C, 0x18, 0x00, 0x18, 0x00},
    // 64 '@'
    {0x3C, 0x66, 0x6E, 0x6A, 0x6E, 0x60, 0x3C, 0x00},
    // 65 'A'
    {0x18, 0x3C, 0x66, 0x66, 0x7E, 0x66, 0x66, 0x00},
    // 66 'B'
    {0x7C, 0x66, 0x66, 0x7C, 0x66, 0x66, 0x7C, 0x00},
    // 67 'C'
    {0x3C, 0x66, 0x60, 0x60, 0x60, 0x66, 0x3C, 0x00},
    // 68 'D'
    {0x78, 0x6C, 0x66, 0x66, 0x66, 0x6C, 0x78, 0x00},
    // 69 'E'
    {0x7E, 0x60, 0x60, 0x7C, 0x60, 0x60, 0x7E, 0x00},
    // 70 'F'
    {0x7E, 0x60, 0x60, 0x7C, 0x60, 0x60, 0x60, 0x00},
    // 71 'G'
    {0x3C, 0x66, 0x60, 0x6E, 0x66, 0x66, 0x3E, 0x00},
    // 72 'H'
    {0x66, 0x66, 0x66, 0x7E, 0x66, 0x66, 0x66, 0x00},
    // 73 'I'
    {0x3C, 0x18, 0x18, 0x18, 0x18, 0x18, 0x3C, 0x00},
    // 74 'J'
    {0x1E, 0x0C, 0x0C, 0x0C, 0x6C, 0x6C, 0x38, 0x00},
    // 75 'K'
    {0x66, 0x6C, 0x78, 0x70, 0x78, 0x6C, 0x66, 0x00},
    // 76 'L'
    {0x60, 0x60, 0x60, 0x60, 0x60, 0x60, 0x7E, 0x00},
    // 77 'M'
    {0x63, 0x77, 0x7F, 0x6B, 0x63, 0x63, 0x63, 0x00},
    // 78 'N'
    {0x66, 0x76, 0x7E, 0x7E, 0x6E, 0x66, 0x66, 0x00},
    // 79 'O'
    {0x3C, 0x66, 0x66, 0x66, 0x66, 0x66, 0x3C, 0x00},
    // 80 'P'
    {0x7C, 0x66, 0x66, 0x7C, 0x60, 0x60, 0x60, 0x00},
    // 81 'Q'
    {0x3C, 0x66, 0x66, 0x66, 0x6A, 0x6C, 0x36, 0x00},
    // 82 'R'
    {0x7C, 0x66, 0x66, 0x7C, 0x6C, 0x66, 0x66, 0x00},
    // 83 'S'
    {0x3C, 0x66, 0x60, 0x3C, 0x06, 0x66, 0x3C, 0x00},
    // 84 'T'
    {0x7E, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x00},
    // 85 'U'
    {0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x3C, 0x00},
    // 86 'V'
    {0x66, 0x66, 0x66, 0x66, 0x66, 0x3C, 0x18, 0x00},
    // 87 'W'
    {0x63, 0x63, 0x63, 0x6B, 0x7F, 0x77, 0x63, 0x00},
    // 88 'X'
    {0x66, 0x66, 0x3C, 0x18, 0x3C, 0x66, 0x66, 0x00},
    // 89 'Y'
    {0x66, 0x66, 0x66, 0x3C, 0x18, 0x18, 0x18, 0x00},
    // 90 'Z'
    {0x7E, 0x06, 0x0C, 0x18, 0x30, 0x60, 0x7E, 0x00},
    // 91 '['
    {0x3C, 0x30, 0x30, 0x30, 0x30, 0x30, 0x3C, 0x00},
    // 92 '\\'
    {0x40, 0x60, 0x30, 0x18, 0x0C, 0x06, 0x02, 0x00},
    // 93 ']'
    {0x3C, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x3C, 0x00},
    // 94 '^'
    {0x18, 0x3C, 0x66, 0x00, 0x00, 0x00, 0x00, 0x00},
    // 95 '_'
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7E, 0x00},
    // 96 '`'
    {0x30, 0x18, 0x0C, 0x00, 0x00, 0x00, 0x00, 0x00},
    // 97 'a'
    {0x00, 0x00, 0x3C, 0x06, 0x3E, 0x66, 0x3E, 0x00},
    // 98 'b'
    {0x60, 0x60, 0x7C, 0x66, 0x66, 0x66, 0x7C, 0x00},
    // 99 'c'
    {0x00, 0x00, 0x3C, 0x66, 0x60, 0x66, 0x3C, 0x00},
    // 100 'd'
    {0x06, 0x06, 0x3E, 0x66, 0x66, 0x66, 0x3E, 0x00},
    // 101 'e'
    {0x00, 0x00, 0x3C, 0x66, 0x7E, 0x60, 0x3C, 0x00},
    // 102 'f'
    {0x1C, 0x30, 0x7C, 0x30, 0x30, 0x30, 0x30, 0x00},
    // 103 'g'
    {0x00, 0x00, 0x3E, 0x66, 0x66, 0x3E, 0x06, 0x3C},
    // 104 'h'
    {0x60, 0x60, 0x7C, 0x66, 0x66, 0x66, 0x66, 0x00},
    // 105 'i'
    {0x18, 0x00, 0x38, 0x18, 0x18, 0x18, 0x3C, 0x00},
    // 106 'j'
    {0x0C, 0x00, 0x1C, 0x0C, 0x0C, 0x0C, 0x6C, 0x38},
    // 107 'k'
    {0x60, 0x60, 0x66, 0x6C, 0x78, 0x6C, 0x66, 0x00},
    // 108 'l'
    {0x38, 0x18, 0x18, 0x18, 0x18, 0x18, 0x3C, 0x00},
    // 109 'm'
    {0x00, 0x00, 0x76, 0x7F, 0x6B, 0x6B, 0x63, 0x00},
    // 110 'n'
    {0x00, 0x00, 0x7C, 0x66, 0x66, 0x66, 0x66, 0x00},
    // 111 'o'
    {0x00, 0x00, 0x3C, 0x66, 0x66, 0x66, 0x3C, 0x00},
    // 112 'p'
    {0x00, 0x00, 0x7C, 0x66, 0x66, 0x7C, 0x60, 0x60},
    // 113 'q'
    {0x00, 0x00, 0x3E, 0x66, 0x66, 0x3E, 0x06, 0x06},
    // 114 'r'
    {0x00, 0x00, 0x76, 0x6C, 0x60, 0x60, 0x60, 0x00},
    // 115 's'
    {0x00, 0x00, 0x3E, 0x60, 0x3C, 0x06, 0x7C, 0x00},
    // 116 't'
    {0x30, 0x30, 0x7C, 0x30, 0x30, 0x36, 0x1C, 0x00},
    // 117 'u'
    {0x00, 0x00, 0x66, 0x66, 0x66, 0x66, 0x3E, 0x00},
    // 118 'v'
    {0x00, 0x00, 0x66, 0x66, 0x66, 0x3C, 0x18, 0x00},
    // 119 'w'
    {0x00, 0x00, 0x63, 0x6B, 0x6B, 0x7F, 0x36, 0x00},
    // 120 'x'
    {0x00, 0x00, 0x66, 0x3C, 0x18, 0x3C, 0x66, 0x00},
    // 121 'y'
    {0x00, 0x00, 0x66, 0x66, 0x66, 0x3E, 0x06, 0x3C},
    // 122 'z'
    {0x00, 0x00, 0x7E, 0x0C, 0x18, 0x30, 0x7E, 0x00},
    // 123 '{'
    {0x0E, 0x18, 0x18, 0x70, 0x18, 0x18, 0x0E, 0x00},
    // 124 '|'
    {0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x00},
    // 125 '}'
    {0x70, 0x18, 0x18, 0x0E, 0x18, 0x18, 0x70, 0x00},
    // 126 '~'
    {0x36, 0x6C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}
};

} // namespace

TextureImage generateProceduralTexture(TexId id) {
    TextureImage img;
    img.width = 64;
    img.height = 64;
    img.rgba.assign(64u * 64u * 4u, 255u);

    switch (id) {
        case TexId::ConcreteDark:   genConcreteDark(img); break;
        case TexId::MetalGrate:     genMetalGrate(img); break;
        case TexId::RustPlate:      genRustPlate(img); break;
        case TexId::HazardStripe:   genHazardStripe(img); break;
        case TexId::ObsidianRune:   genObsidianRune(img); break;
        case TexId::MagmaGlow:      genMagmaGlow(img); break;
        case TexId::JumpPadChevron: genJumpPadChevron(img); break;
        case TexId::PortalVortex:   genPortalVortex(img); break;
        case TexId::CyberArmorBot:  genCyberArmorBot(img); break;
        case TexId::WeaponMetal:    genWeaponMetal(img); break;
        case TexId::TrimOrange:
            genTrimStrip(img, 255.0f, 245.0f, 185.0f, 255.0f, 130.0f, 20.0f, 1103u);
            break;
        case TexId::TrimCyan:
            genTrimStrip(img, 225.0f, 255.0f, 255.0f, 24.0f, 220.0f, 255.0f, 1117u);
            break;
        case TexId::FloorTile:      genFloorTile(img); break;
        case TexId::CeilingPanel:   genCeilingPanel(img); break;
        case TexId::CrateAmmo:      genCrateAmmo(img); break;
        case TexId::CrateHealth:    genCrateHealth(img); break;
        case TexId::COUNT:
        default:
            genConcreteDark(img);
            break;
    }
    return img;
}

TextureImage generateBitmapFontAtlas() {
    TextureImage img;
    img.width = 128;
    img.height = 64;
    img.rgba.assign(128u * 64u * 4u, 0u);

    for (int c = 32; c <= 126; ++c) {
        int col = c % 16;
        int row = c / 16;
        const uint8_t* glyph = FONT_8X8[c - 32];

        for (int y = 0; y < 8; ++y) {
            uint8_t bits = glyph[y];
            for (int x = 0; x < 8; ++x) {
                if ((bits & (0x80u >> x)) != 0u) {
                    int px = col * 8 + x;
                    int py = row * 8 + y;
                    size_t idx = static_cast<size_t>((py * 128 + px) * 4);
                    img.rgba[idx + 0] = 255u;
                    img.rgba[idx + 1] = 255u;
                    img.rgba[idx + 2] = 255u;
                    img.rgba[idx + 3] = 255u;
                }
            }
        }
    }

    return img;
}

} // namespace rf
