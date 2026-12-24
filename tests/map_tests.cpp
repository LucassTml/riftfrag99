// Checks every arena, as it is drawn, for surfaces that flicker ("z-fighting"): two faces that point the same
// way, lie in the same plane (or almost) and overlap, but look different. No SDL or window needed.
//
//   map_tests         summary
//   map_tests -v      list every clash
//   map_tests --raw   check the brushes before brushesForDrawing() separates them

#include "map_arena.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

using namespace rf;

namespace {

constexpr float MIN_GAP = 0.009f;     // closer than this and a distant camera cannot tell the faces apart
constexpr float MIN_OVERLAP = 0.02f;  // ignore hairline overlaps at edges

float axis(const Vec3& v, int a) { return a == 0 ? v.x : a == 1 ? v.y : v.z; }

TexId faceTex(const BoxBrush& b, int a, bool positive) {
    if (a != 1) return b.texSide;
    return positive ? b.texTop : b.texBottom;
}

bool sameLook(const BoxBrush& a, const BoxBrush& b, int ax, bool positive) {
    return faceTex(a, ax, positive) == faceTex(b, ax, positive) && length(a.tint - b.tint) < 0.01f &&
           a.uvScale == b.uvScale && a.emissive == b.emissive && a.isHazardLava == b.isHazardLava;
}

int checkMap(MapId id, bool verbose, bool raw) {
    const ArenaMap map = buildArenaMap(id);
    const std::vector<BoxBrush> brushes = raw ? map.brushes : brushesForDrawing(map);
    int found = 0;
    float area = 0.0f;
    for (size_t i = 0; i < brushes.size(); ++i) {
        for (size_t j = i + 1; j < brushes.size(); ++j) {
            const BoxBrush &a = brushes[i], &b = brushes[j];
            for (int ax = 0; ax < 3; ++ax) {
                for (bool positive : {false, true}) {
                    const float pa = axis(positive ? a.max : a.min, ax), pb = axis(positive ? b.max : b.min, ax);
                    if (std::fabs(pa - pb) >= MIN_GAP || sameLook(a, b, ax, positive)) continue;
                    float lo[3], hi[3], size = 1.0f;
                    bool overlap = true;
                    for (int o = 0; o < 3; ++o) {
                        if (o == ax) continue;
                        lo[o] = std::max(axis(a.min, o), axis(b.min, o));
                        hi[o] = std::min(axis(a.max, o), axis(b.max, o));
                        overlap = overlap && hi[o] - lo[o] > MIN_OVERLAP;
                        size *= hi[o] - lo[o];
                    }
                    if (!overlap) continue;
                    ++found;
                    area += size;
                    if (verbose) {
                        lo[ax] = hi[ax] = pa;
                        std::printf("[MAPS]      %c%c face, %.2f m2, gap %.4f, from (%.2f %.2f %.2f) to (%.2f %.2f %.2f), boxes %zu/%zu tex %d/%d\n",
                                    positive ? '+' : '-', "xyz"[ax], size, std::fabs(pa - pb), lo[0], lo[1], lo[2], hi[0], hi[1], hi[2],
                                    i, j, static_cast<int>(faceTex(a, ax, positive)), static_cast<int>(faceTex(b, ax, positive)));
                    }
                }
            }
        }
    }
    // Drawing must not change the map itself: same boxes, moved by no more than a few centimetres
    for (size_t i = 0; i < brushes.size(); ++i) {
        const BoxBrush &a = map.brushes[i], &b = brushes[i];
        if (length(a.min - b.min) > 0.08f || length(a.max - b.max) > 0.08f) { ++found; std::printf("[MAPS]      box %zu moved too far\n", i); }
    }
    std::printf("[MAPS] %s %-26s %d flickering surfaces, %.1f m2\n", found ? "FAIL" : "ok  ", map.name.c_str(), found, area);
    return found;
}

} // namespace

int main(int argc, char** argv) {
    bool verbose = false, raw = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "-v") == 0) verbose = true;
        if (std::strcmp(argv[i], "--raw") == 0) raw = true;
    }
    int bad = 0;
    for (int m = 0; m < static_cast<int>(MapId::COUNT); ++m) bad += checkMap(static_cast<MapId>(m), verbose, raw);
    std::printf("[MAPS] %s\n", bad ? "FAILED" : "PASS");
    return bad ? 1 : 0;
}
