#include "map_arena.h"

#include <cmath>
#include <limits>

namespace rf {

namespace {

// Helper to append an axis-aligned brush with normalized min/max
void addBrush(ArenaMap& map,
              const Vec3& minP,
              const Vec3& maxP,
              TexId texTop,
              TexId texSide,
              TexId texBottom,
              const Vec3& tint = {1.0f, 1.0f, 1.0f},
              float uvScale = 0.35f,
              bool emissive = false,
              bool solid = true,
              bool isHazardLava = false) {
    BoxBrush b;
    b.min = {std::min(minP.x, maxP.x), std::min(minP.y, maxP.y), std::min(minP.z, maxP.z)};
    b.max = {std::max(minP.x, maxP.x), std::max(minP.y, maxP.y), std::max(minP.z, maxP.z)};
    b.texTop = texTop;
    b.texSide = texSide;
    b.texBottom = texBottom;
    b.tint = tint;
    b.uvScale = uvScale;
    b.emissive = emissive;
    b.solid = solid;
    b.isHazardLava = isHazardLava;
    map.brushes.push_back(b);
}

// Helper for uniform-texture brush
void addBox(ArenaMap& map,
            const Vec3& minP,
            const Vec3& maxP,
            TexId tex,
            const Vec3& tint = {1.0f, 1.0f, 1.0f},
            float uvScale = 0.35f,
            bool emissive = false,
            bool solid = true,
            bool isHazardLava = false) {
    addBrush(map, minP, maxP, tex, tex, tex, tint, uvScale, emissive, solid, isHazardLava);
}

// Yaw facing from (x, z) toward (targetX, targetZ) under convention: yaw=0 -> -Z, +yaw -> +X
float yawToward(float fromX, float fromZ, float targetX, float targetZ) {
    float dx = targetX - fromX;
    float dz = targetZ - fromZ;
    return std::atan2(dx, -dz);
}

// Exact ballistic jump-pad launch velocity using BASE_GRAVITY
Vec3 computeJumpPadVel(const Vec3& padTop, const Vec3& targetPos, float apexClearance) {
    float y0 = padTop.y;
    float y1 = targetPos.y;
    float yApex = std::max(y0, y1) + apexClearance;
    float vy = std::sqrt(2.0f * BASE_GRAVITY * (yApex - y0));
    float tUp = vy / BASE_GRAVITY;
    float tDown = std::sqrt(2.0f * (yApex - y1) / BASE_GRAVITY);
    float totalT = std::max(0.25f, tUp + tDown);
    float vx = (targetPos.x - padTop.x) / totalT;
    float vz = (targetPos.z - padTop.z) / totalT;
    return {vx, vy, vz};
}

// Add decorative non-solid glowing trim strip
void addGlowTrim(ArenaMap& map, const Vec3& minP, const Vec3& maxP, TexId tex, const Vec3& tint = {1.0f, 1.0f, 1.0f}) {
    addBox(map, minP, maxP, tex, tint, 0.5f, true, false, false);
}

// Build a climbable staircase / stepped ramp along Z from zStart (low) to zEnd (high)
void addStairZ(ArenaMap& map,
               float xMin,
               float xMax,
               float zStart,
               float zEnd,
               float yStart,
               float yEnd,
               int steps,
               bool solidToFloor,
               float stepThickness,
               TexId texTop,
               TexId texSide,
               const Vec3& tint = {0.94f, 0.94f, 0.98f}) {
    float dz = (zEnd - zStart) / static_cast<float>(steps);
    float dy = (yEnd - yStart) / static_cast<float>(steps);
    map.stairs.push_back({{(xMin + xMax) * 0.5f, yStart, zStart - (dz > 0 ? 1.2f : -1.2f)},
                          {(xMin + xMax) * 0.5f, yEnd, zEnd - dz * 0.5f}});
    for (int i = 0; i < steps; ++i) {
        float z0 = zStart + dz * static_cast<float>(i);
        float z1 = z0 + dz;
        float yTop = yStart + dy * static_cast<float>(i + 1);
        float yBot = solidToFloor ? yStart : (yTop - stepThickness);
        addBrush(map,
                 {xMin, yBot, std::min(z0, z1)},
                 {xMax, yTop, std::max(z0, z1)},
                 texTop, texSide, TexId::CeilingPanel,
                 tint, 0.42f);
    }
}

// Build a climbable staircase / stepped ramp along X from xStart (low) to xEnd (high)
void addStairX(ArenaMap& map,
               float xStart,
               float xEnd,
               float zMin,
               float zMax,
               float yStart,
               float yEnd,
               int steps,
               bool solidToFloor,
               float stepThickness,
               TexId texTop,
               TexId texSide,
               const Vec3& tint = {0.94f, 0.96f, 1.0f}) {
    float dx = (xEnd - xStart) / static_cast<float>(steps);
    float dy = (yEnd - yStart) / static_cast<float>(steps);
    map.stairs.push_back({{xStart - (dx > 0 ? 1.2f : -1.2f), yStart, (zMin + zMax) * 0.5f},
                          {xEnd - dx * 0.5f, yEnd, (zMin + zMax) * 0.5f}});
    for (int i = 0; i < steps; ++i) {
        float x0 = xStart + dx * static_cast<float>(i);
        float x1 = x0 + dx;
        float yTop = yStart + dy * static_cast<float>(i + 1);
        float yBot = solidToFloor ? yStart : (yTop - stepThickness);
        addBrush(map,
                 {std::min(x0, x1), yBot, zMin},
                 {std::max(x0, x1), yTop, zMax},
                 texTop, texSide, TexId::CeilingPanel,
                 tint, 0.42f);
    }
}

// Build a glowing rift teleporter portal arch (non-solid vortex sheet + solid side pillars/lintel)
void addTeleporterArch(ArenaMap& map, const Vec3& entryPos, const Vec3& exitPos, const Vec3& color, bool orientAlongZ = false) {
    const float px = entryPos.x;
    const float py = entryPos.y;
    const float pz = entryPos.z;

    if (!orientAlongZ) {
        // Facing along X (fighters walk along X into the 2.4m wide portal frame)
        addBrush(map, {px - 0.55f, py, pz - 1.75f}, {px + 0.55f, py + 3.25f, pz - 1.22f},
                 TexId::ObsidianRune, TexId::ObsidianRune, TexId::ObsidianRune, {0.85f, 0.88f, 0.95f}, 0.45f);
        addBrush(map, {px - 0.55f, py, pz + 1.22f}, {px + 0.55f, py + 3.25f, pz + 1.75f},
                 TexId::ObsidianRune, TexId::ObsidianRune, TexId::ObsidianRune, {0.85f, 0.88f, 0.95f}, 0.45f);
        addBrush(map, {px - 0.60f, py + 2.95f, pz - 1.85f}, {px + 0.60f, py + 3.55f, pz + 1.85f},
                 TexId::ObsidianRune, TexId::HazardStripe, TexId::ObsidianRune, {0.9f, 0.9f, 0.95f}, 0.45f);
        addBox(map, {px - 1.15f, py + 0.01f, pz - 1.25f}, {px + 1.15f, py + 0.07f, pz + 1.25f},
               TexId::PortalVortex, color, 0.5f, true, false, false);
        addBox(map, {px - 0.14f, py + 0.07f, pz - 1.20f}, {px + 0.14f, py + 2.95f, pz + 1.20f},
               TexId::PortalVortex, color, 0.45f, true, false, false);
    } else {
        // Facing along Z (fighters walk along Z into the 2.4m wide portal frame)
        addBrush(map, {px - 1.75f, py, pz - 0.55f}, {px - 1.22f, py + 3.25f, pz + 0.55f},
                 TexId::ObsidianRune, TexId::ObsidianRune, TexId::ObsidianRune, {0.85f, 0.88f, 0.95f}, 0.45f);
        addBrush(map, {px + 1.22f, py, pz - 0.55f}, {px + 1.75f, py + 3.25f, pz + 0.55f},
                 TexId::ObsidianRune, TexId::ObsidianRune, TexId::ObsidianRune, {0.85f, 0.88f, 0.95f}, 0.45f);
        addBrush(map, {px - 1.85f, py + 2.95f, pz - 0.60f}, {px + 1.85f, py + 3.55f, pz + 0.60f},
                 TexId::ObsidianRune, TexId::HazardStripe, TexId::ObsidianRune, {0.9f, 0.9f, 0.95f}, 0.45f);
        addBox(map, {px - 1.25f, py + 0.01f, pz - 1.15f}, {px + 1.25f, py + 0.07f, pz + 1.15f},
               TexId::PortalVortex, color, 0.5f, true, false, false);
        addBox(map, {px - 1.20f, py + 0.07f, pz - 0.14f}, {px + 1.20f, py + 2.95f, pz + 0.14f},
               TexId::PortalVortex, color, 0.45f, true, false, false);
    }

    // Exit destination pad marker (non-solid glowing plate)
    addBox(map, {exitPos.x - 1.10f, exitPos.y + 0.01f, exitPos.z - 1.10f},
           {exitPos.x + 1.10f, exitPos.y + 0.06f, exitPos.z + 1.10f},
           TexId::PortalVortex, color, 0.5f, true, false, false);
}

// Build a visual jump pad housing + emissive chevron brush
void addJumpPadVisual(ArenaMap& map, const Vec3& pos, const Vec3& accentTint) {
    // Low beveled industrial base (0.10m tall, effortless to step on)
    addBrush(map,
             {pos.x - 1.45f, pos.y, pos.z - 1.45f},
             {pos.x + 1.45f, pos.y + 0.10f, pos.z + 1.45f},
             TexId::RustPlate, TexId::HazardStripe, TexId::ConcreteDark,
             {0.92f, 0.92f, 0.96f}, 0.5f);
    // Emissive JumpPadChevron core right on top (non-solid)
    addBox(map,
           {pos.x - 1.20f, pos.y + 0.10f, pos.z - 1.20f},
           {pos.x + 1.20f, pos.y + 0.16f, pos.z + 1.20f},
           TexId::JumpPadChevron, accentTint, 0.42f, true, false, false);
}

void addVerifiedJumpPad(ArenaMap& map,
                        const Vec3& basePos,
                        const Vec3& targetLanding,
                        float apexClearance,
                        const Vec3& tint) {
    addJumpPadVisual(map, basePos, tint);
    Vec3 padTop = {basePos.x, basePos.y + 0.12f, basePos.z};
    Vec3 vel = computeJumpPadVel(padTop, targetLanding, apexClearance);
    map.jumpPads.push_back({padTop, 1.45f, vel});
}

int addNavNode(ArenaMap& map, const Vec3& pos) {
    NavNode n;
    n.pos = pos;
    map.navNodes.push_back(n);
    return static_cast<int>(map.navNodes.size()) - 1;
}

void addNavLink(ArenaMap& map,
                int from,
                int to,
                bool viaJumpPad = false,
                bool viaTeleporter = false,
                bool requiresJump = false,
                float costScale = 1.0f) {
    float dist = length(map.navNodes[to].pos - map.navNodes[from].pos);
    float cost = std::max(0.5f, dist * costScale);
    if (viaJumpPad) cost = std::max(2.5f, dist * 0.55f);
    if (viaTeleporter) cost = 2.0f;
    map.navNodes[from].links.push_back({to, cost, viaJumpPad, viaTeleporter, requiresJump});
}

void addBiLink(ArenaMap& map, int a, int b, float costScale = 1.0f) {
    addNavLink(map, a, b, false, false, false, costScale);
    addNavLink(map, b, a, false, false, false, costScale);
}

void addPickupItem(ArenaMap& map, PickupType type, const Vec3& pos, float respawnDur, bool surgeOnly = false) {
    Pickup p;
    p.type = type;
    p.pos = pos;
    p.active = !surgeOnly;
    p.respawnTimer = 0.0f;
    p.respawnDuration = respawnDur;
    p.isSurgeOnly = surgeOnly;
    map.pickups.push_back(p);
}

// Helper for a colorful industrial shipping container (Neon Dockyard)
void addShippingContainer(ArenaMap& map,
                          const Vec3& minP,
                          const Vec3& maxP,
                          TexId sideTex,
                          const Vec3& tint,
                          TexId trimTex) {
    addBrush(map, minP, maxP, TexId::MetalGrate, sideTex, TexId::ConcreteDark, tint, 0.34f);
    // Decorative neon stripe along top edge of container
    float y0 = maxP.y - 0.32f;
    float y1 = maxP.y - 0.08f;
    addGlowTrim(map, {minP.x - 0.04f, y0, minP.z - 0.04f}, {maxP.x + 0.04f, y1, minP.z + 0.02f}, trimTex, tint);
    addGlowTrim(map, {minP.x - 0.04f, y0, maxP.z - 0.02f}, {maxP.x + 0.04f, y1, maxP.z + 0.04f}, trimTex, tint);
}

} // namespace

// ============================================================================
// MAP DISPATCHER (9 V6 Arenas: 5 Classic + 2 CTF + 1v1 Duel + Outdoor Canyon!)
// ============================================================================

ArenaMap buildArenaMap(MapId id) {
    switch (id) {
        case MapId::Foundry:        return buildFoundryArena();
        case MapId::Skyline:        return buildSkylineArena();
        case MapId::CryoLab:        return buildCryoLabArena();
        case MapId::ObsidianTemple: return buildObsidianTempleArena();
        case MapId::NeonDockyard:   return buildNeonDockyardArena();
        case MapId::TwinBastions:   return buildTwinBastionsArena();
        case MapId::ReactorRiftCTF: return buildReactorRiftCTFArena();
        case MapId::CrucibleDuel:   return buildCrucibleDuelArena();
        case MapId::SolarCanyon:    return buildSolarCanyonArena();
        case MapId::TitanForge:     return buildTitanForgeArena();
        case MapId::GlacierOutpost: return buildGlacierOutpostArena();
        default:                    return buildFoundryArena();
    }
}

// ============================================================================
// MAP 1: SHATTERED FOUNDRY (Colossal 68m x 68m Magma Foundry & Grand Overpass)
// ============================================================================

ArenaMap buildFoundryArena() {
    ArenaMap map;
    map.id = MapId::Foundry;
    map.name = "SHATTERED FOUNDRY";
    map.ambientColor = {0.33f, 0.31f, 0.38f};
    map.fogColor = {0.065f, 0.055f, 0.095f};
    map.fogStart = 32.0f;
    map.fogEnd = 114.0f;
    map.mapMin = {-35.5f, -3.0f, -35.5f};
    map.mapMax = {35.5f, 19.0f, 35.5f};
    map.voidKillY = -12.0f;
    map.openSky = false;
    map.isCtfMap = false;
    map.redFlagPos = {0.0f, 0.0f, -25.5f};
    map.blueFlagPos = {0.0f, 0.0f, 25.0f};

    map.brushes.reserve(240);

    // ------------------------------------------------------------------------
    // 1. OUTER ENCLOSURE WALLS (x = ±34, z = ±34, y = -2.4..18.2) + TRIM
    // ------------------------------------------------------------------------
    const Vec3 wallTintN = {0.96f, 0.90f, 0.88f};
    const Vec3 wallTintS = {0.88f, 0.94f, 0.98f};

    addBrush(map, {-35.0f, -2.4f, -35.0f}, {35.0f, 18.2f, -34.0f},
             TexId::ConcreteDark, TexId::ConcreteDark, TexId::ConcreteDark, wallTintN, 0.26f);
    addBrush(map, {-35.0f, -2.4f, 34.0f}, {35.0f, 18.2f, 35.0f},
             TexId::ConcreteDark, TexId::ConcreteDark, TexId::ConcreteDark, wallTintS, 0.26f);
    addBrush(map, {-35.0f, -2.4f, -34.0f}, {-34.0f, 18.2f, 34.0f},
             TexId::ObsidianRune, TexId::ObsidianRune, TexId::ObsidianRune, wallTintN, 0.26f);
    addBrush(map, {34.0f, -2.4f, -34.0f}, {35.0f, 18.2f, 34.0f},
             TexId::ObsidianRune, TexId::ObsidianRune, TexId::ObsidianRune, wallTintS, 0.26f);

    // Corner structural pilasters
    const float cMin = 32.5f;
    addBox(map, {-34.0f, 0.0f, -34.0f}, {-cMin, 17.5f, -cMin}, TexId::ObsidianRune, {0.86f, 0.82f, 0.84f}, 0.34f);
    addBox(map, {cMin, 0.0f, -34.0f}, {34.0f, 17.5f, -cMin}, TexId::ObsidianRune, {0.86f, 0.82f, 0.84f}, 0.34f);
    addBox(map, {-34.0f, 0.0f, cMin}, {-cMin, 17.5f, 34.0f}, TexId::ObsidianRune, {0.82f, 0.86f, 0.92f}, 0.34f);
    addBox(map, {cMin, 0.0f, cMin}, {34.0f, 17.5f, 34.0f}, TexId::ObsidianRune, {0.82f, 0.86f, 0.92f}, 0.34f);

    // Spatial orientation trim bands (Orange North/West, Cyan South/East)
    addGlowTrim(map, {-32.4f, 2.4f, -34.00f}, {32.4f, 3.00f, -33.92f}, TexId::TrimOrange);
    addGlowTrim(map, {-32.4f, 10.2f, -34.00f}, {32.4f, 10.85f, -33.92f}, TexId::TrimOrange);
    addGlowTrim(map, {-34.00f, 2.4f, -32.4f}, {-33.92f, 3.00f, 32.4f}, TexId::TrimOrange);
    addGlowTrim(map, {-34.00f, 10.2f, -32.4f}, {-33.92f, 10.85f, 32.4f}, TexId::TrimOrange);

    addGlowTrim(map, {-32.4f, 2.4f, 33.92f}, {32.4f, 3.00f, 34.00f}, TexId::TrimCyan);
    addGlowTrim(map, {-32.4f, 10.2f, 33.92f}, {32.4f, 10.85f, 34.00f}, TexId::TrimCyan);
    addGlowTrim(map, {33.92f, 2.4f, -32.4f}, {34.00f, 3.00f, 32.4f}, TexId::TrimCyan);
    addGlowTrim(map, {33.92f, 10.2f, -32.4f}, {34.00f, 10.85f, 32.4f}, TexId::TrimCyan);

    // ------------------------------------------------------------------------
    // 2. HIGH INDUSTRIAL CEILING (y = 17.5..18.2) + ARCHITECTURAL BEAMS
    // ------------------------------------------------------------------------
    addBrush(map, {-35.0f, 17.5f, -35.0f}, {35.0f, 18.2f, 35.0f},
             TexId::ConcreteDark, TexId::ConcreteDark, TexId::CeilingPanel,
             {0.84f, 0.84f, 0.90f}, 0.22f);

    for (float bz : {-22.0f, -8.0f, 8.0f, 22.0f}) {
        addBox(map, {-34.0f, 16.3f, bz - 0.75f}, {34.0f, 17.5f, bz + 0.75f},
               TexId::RustPlate, {0.84f, 0.82f, 0.86f}, 0.34f);
    }
    for (float bx : {-20.0f, 0.0f, 20.0f}) {
        addBox(map, {bx - 0.65f, 16.7f, -34.0f}, {bx + 0.65f, 17.5f, 34.0f},
               TexId::ConcreteDark, {0.80f, 0.80f, 0.86f}, 0.34f);
    }
    addGlowTrim(map, {-15.0f, 17.42f, -15.5f}, {15.0f, 17.49f, -14.5f}, TexId::TrimOrange, {1.0f, 0.78f, 0.48f});
    addGlowTrim(map, {-15.0f, 17.42f, 14.5f}, {15.0f, 17.49f, 15.5f}, TexId::TrimCyan, {0.58f, 0.92f, 1.0f});
    addGlowTrim(map, {-5.5f, 17.42f, -5.5f}, {5.5f, 17.49f, 5.5f}, TexId::MagmaGlow, {1.0f, 0.70f, 0.38f});

    // ------------------------------------------------------------------------
    // 3. MAIN FLOOR DECK (y = 0.0) WITH EXPANDED CENTRAL MAGMA PIT [-7.5, 7.5]
    // ------------------------------------------------------------------------
    addBrush(map, {-34.0f, -2.4f, -34.0f}, {34.0f, 0.0f, -7.5f},
             TexId::FloorTile, TexId::ObsidianRune, TexId::ConcreteDark, {0.96f, 0.94f, 0.96f}, 0.32f);
    addBrush(map, {-34.0f, -2.4f, 7.5f}, {34.0f, 0.0f, 34.0f},
             TexId::FloorTile, TexId::ObsidianRune, TexId::ConcreteDark, {0.94f, 0.96f, 0.98f}, 0.32f);
    addBrush(map, {-34.0f, -2.4f, -7.5f}, {-7.5f, 0.0f, 7.5f},
             TexId::FloorTile, TexId::ObsidianRune, TexId::ConcreteDark, {0.96f, 0.94f, 0.96f}, 0.32f);
    addBrush(map, {7.5f, -2.4f, -7.5f}, {34.0f, 0.0f, 7.5f},
             TexId::FloorTile, TexId::ObsidianRune, TexId::ConcreteDark, {0.94f, 0.96f, 0.98f}, 0.32f);

    // Central Magma Pit lava floor (recessed at y = -1.8)
    addBrush(map, {-7.5f, -2.4f, -7.5f}, {7.5f, -1.8f, 7.5f},
             TexId::MagmaGlow, TexId::MagmaGlow, TexId::MagmaGlow,
             {1.0f, 0.92f, 0.78f}, 0.30f, true, true, true);

    // Central Island inside the magma pit (y = 0.0) — holds SINGULARITY BFG!
    addBrush(map, {-2.6f, -1.8f, -2.6f}, {2.6f, 0.0f, 2.6f},
             TexId::MetalGrate, TexId::ObsidianRune, TexId::ObsidianRune,
             {0.98f, 0.95f, 0.98f}, 0.44f);
    addGlowTrim(map, {-2.68f, -1.72f, -2.68f}, {2.68f, -1.48f, 2.68f}, TexId::TrimOrange, {1.0f, 0.45f, 0.25f});
    addGlowTrim(map, {-2.64f, -0.14f, -2.64f}, {2.64f, -0.02f, 2.64f}, TexId::TrimOrange, {1.0f, 0.22f, 0.62f});

    // Short industrial launching abutments on N/S pit rim (makes center-island jump crisp & readable!)
    addBrush(map, {-1.6f, -1.8f, -7.5f}, {1.6f, 0.0f, -6.2f},
             TexId::MetalGrate, TexId::HazardStripe, TexId::ConcreteDark, {0.96f, 0.94f, 0.94f}, 0.48f);
    addBrush(map, {-1.6f, -1.8f, 6.2f}, {1.6f, 0.0f, 7.5f},
             TexId::MetalGrate, TexId::HazardStripe, TexId::ConcreteDark, {0.94f, 0.96f, 0.98f}, 0.48f);

    // Magma Pit Safety Rim Curbs
    const float curbH = 0.14f;
    addBox(map, {-8.0f, 0.0f, -8.0f}, {-2.2f, curbH, -7.5f}, TexId::HazardStripe, {1.0f, 0.95f, 0.85f}, 0.55f);
    addBox(map, {2.2f, 0.0f, -8.0f}, {8.0f, curbH, -7.5f}, TexId::HazardStripe, {1.0f, 0.95f, 0.85f}, 0.55f);
    addBox(map, {-8.0f, 0.0f, 7.5f}, {-2.2f, curbH, 8.0f}, TexId::HazardStripe, {1.0f, 0.95f, 0.85f}, 0.55f);
    addBox(map, {2.2f, 0.0f, 7.5f}, {8.0f, curbH, 8.0f}, TexId::HazardStripe, {1.0f, 0.95f, 0.85f}, 0.55f);
    addBox(map, {-8.0f, 0.0f, -7.5f}, {-7.5f, curbH, -2.2f}, TexId::HazardStripe, {1.0f, 0.95f, 0.85f}, 0.55f);
    addBox(map, {-8.0f, 0.0f, 2.2f}, {-7.5f, curbH, 7.5f}, TexId::HazardStripe, {1.0f, 0.95f, 0.85f}, 0.55f);
    addBox(map, {7.5f, 0.0f, -7.5f}, {8.0f, curbH, -2.2f}, TexId::HazardStripe, {1.0f, 0.95f, 0.85f}, 0.55f);
    addBox(map, {7.5f, 0.0f, 2.2f}, {8.0f, curbH, 7.5f}, TexId::HazardStripe, {1.0f, 0.95f, 0.85f}, 0.55f);

    for (float sx : {-1.0f, 1.0f}) {
        for (float sz : {-1.0f, 1.0f}) {
            float cx = sx * 7.85f;
            float cz = sz * 7.85f;
            addBrush(map, {cx - 0.40f, curbH, cz - 0.40f}, {cx + 0.40f, 0.95f, cz + 0.40f},
                     TexId::RustPlate, TexId::HazardStripe, TexId::RustPlate, {0.95f, 0.92f, 0.88f}, 0.6f);
            addGlowTrim(map, {cx - 0.32f, 0.95f, cz - 0.32f}, {cx + 0.32f, 1.08f, cz + 0.32f},
                        (sz < 0.0f) ? TexId::TrimOrange : TexId::TrimCyan);
        }
    }

    // ------------------------------------------------------------------------
    // 4. GRAND SUSPENDED OVERPASS BRIDGE & EAST/WEST UPPER CATWALKS (y = 6.8)
    // ------------------------------------------------------------------------
    // Central Overpass Span
    addBrush(map, {-15.5f, 6.2f, -3.0f}, {15.5f, 6.8f, 3.0f},
             TexId::MetalGrate, TexId::HazardStripe, TexId::RustPlate,
             {0.96f, 0.95f, 0.98f}, 0.40f);
    // Widened Center Arena Dais on Overpass (MegaArmor + Surge Quad)
    addBrush(map, {-4.8f, 6.2f, -4.2f}, {4.8f, 6.8f, -3.0f},
             TexId::MetalGrate, TexId::TrimOrange, TexId::RustPlate, {0.96f, 0.94f, 0.96f}, 0.40f);
    addBrush(map, {-4.8f, 6.2f, 3.0f}, {4.8f, 6.8f, 4.2f},
             TexId::MetalGrate, TexId::TrimCyan, TexId::RustPlate, {0.94f, 0.96f, 0.98f}, 0.40f);

    // Flared Bridge-Heads joining East & West Catwalks
    addBrush(map, {-18.5f, 6.2f, -4.4f}, {-15.5f, 6.8f, 4.4f},
             TexId::MetalGrate, TexId::RustPlate, TexId::CeilingPanel, {0.95f, 0.93f, 0.95f}, 0.38f);
    addBrush(map, {15.5f, 6.2f, -4.4f}, {18.5f, 6.8f, 4.4f},
             TexId::MetalGrate, TexId::RustPlate, TexId::CeilingPanel, {0.93f, 0.95f, 0.98f}, 0.38f);

    // West & East Upper Catwalks (x ∈ [±18.5, ±34.0], z ∈ [-15.0, 15.0])
    addBrush(map, {-34.0f, 6.2f, -15.0f}, {-18.5f, 6.8f, 15.0f},
             TexId::MetalGrate, TexId::RustPlate, TexId::CeilingPanel, {0.95f, 0.92f, 0.94f}, 0.34f);
    addGlowTrim(map, {-18.56f, 6.26f, -14.8f}, {-18.46f, 6.58f, -4.45f}, TexId::TrimOrange);
    addGlowTrim(map, {-18.56f, 6.26f, 4.45f}, {-18.46f, 6.58f, 14.8f}, TexId::TrimOrange);

    addBrush(map, {18.5f, 6.2f, -15.0f}, {34.0f, 6.8f, 15.0f},
             TexId::MetalGrate, TexId::RustPlate, TexId::CeilingPanel, {0.92f, 0.95f, 0.98f}, 0.34f);
    addGlowTrim(map, {18.46f, 6.26f, -14.8f}, {18.56f, 6.58f, -4.45f}, TexId::TrimCyan);
    addGlowTrim(map, {18.46f, 6.26f, 4.45f}, {18.56f, 6.58f, 14.8f}, TexId::TrimCyan);

    // Tactical cover pillars on West & East Catwalks (clear of mid lanes & teleporter exits)
    addBrush(map, {-23.2f, 6.8f, -14.0f}, {-21.4f, 17.5f, -12.2f},
             TexId::ObsidianRune, TexId::ObsidianRune, TexId::ObsidianRune, {0.90f, 0.86f, 0.88f}, 0.36f);
    addBrush(map, {-23.2f, 6.8f, 12.2f}, {-21.4f, 17.5f, 14.0f},
             TexId::ObsidianRune, TexId::ObsidianRune, TexId::ObsidianRune, {0.90f, 0.86f, 0.88f}, 0.36f);
    addBrush(map, {21.4f, 6.8f, -14.0f}, {23.2f, 17.5f, -12.2f},
             TexId::ObsidianRune, TexId::ObsidianRune, TexId::ObsidianRune, {0.86f, 0.90f, 0.94f}, 0.36f);
    addBrush(map, {21.4f, 6.8f, 12.2f}, {23.2f, 17.5f, 14.0f},
             TexId::ObsidianRune, TexId::ObsidianRune, TexId::ObsidianRune, {0.86f, 0.90f, 0.94f}, 0.36f);

    // Low peek-shooting parapets along catwalk inner rims
    addBox(map, {-19.0f, 6.8f, -11.5f}, {-18.5f, 7.85f, -6.0f}, TexId::RustPlate, {0.92f, 0.90f, 0.92f}, 0.5f);
    addBox(map, {-19.0f, 6.8f, 6.0f}, {-18.5f, 7.85f, 11.5f}, TexId::RustPlate, {0.92f, 0.90f, 0.92f}, 0.5f);
    addBox(map, {18.5f, 6.8f, -11.5f}, {19.0f, 7.85f, -6.0f}, TexId::RustPlate, {0.90f, 0.92f, 0.95f}, 0.5f);
    addBox(map, {18.5f, 6.8f, 6.0f}, {19.0f, 7.85f, 11.5f}, TexId::RustPlate, {0.90f, 0.92f, 0.95f}, 0.5f);

    // Ground-level structural columns supporting overpass & catwalks
    for (float sx : {-1.0f, 1.0f}) {
        for (float sz : {-1.0f, 1.0f}) {
            addBrush(map,
                     {sx * 16.0f - 0.8f, 0.0f, sz * 4.8f - 0.8f},
                     {sx * 16.0f + 0.8f, 6.2f, sz * 4.8f + 0.8f},
                     TexId::ConcreteDark, TexId::ObsidianRune, TexId::ConcreteDark,
                     {0.88f, 0.86f, 0.90f}, 0.38f);
            addBrush(map,
                     {sx * 19.5f - 0.8f, 0.0f, sz * 13.8f - 0.8f},
                     {sx * 19.5f + 0.8f, 6.2f, sz * 13.8f + 0.8f},
                     TexId::ConcreteDark, TexId::RustPlate, TexId::ConcreteDark,
                     {0.88f, 0.88f, 0.92f}, 0.38f);
        }
    }

    // ------------------------------------------------------------------------
    // 5. NORTH FOUNDRY BALCONY (z ∈ [-34, -23.5], y = 4.6, Orange Trim)
    // ------------------------------------------------------------------------
    addBrush(map, {-34.0f, 4.0f, -34.0f}, {34.0f, 4.6f, -23.5f},
             TexId::FloorTile, TexId::RustPlate, TexId::CeilingPanel, {0.96f, 0.92f, 0.90f}, 0.34f);
    addGlowTrim(map, {-22.0f, 4.08f, -23.50f}, {22.0f, 4.40f, -23.42f}, TexId::TrimOrange);

    // Twin Grand Staircases (y = 0.0 -> 4.6, 14 steps: rise 0.329m, depth 0.786m)
    addStairZ(map, -8.5f, -4.5f, -12.5f, -23.5f, 0.0f, 4.6f, 14, true, 0.55f, TexId::MetalGrate, TexId::ConcreteDark);
    addStairZ(map, 4.5f, 8.5f, -12.5f, -23.5f, 0.0f, 4.6f, 14, true, 0.55f, TexId::MetalGrate, TexId::ConcreteDark);

    // Outer Sky-Bridge Connector Stairs (North Balcony y=4.6 -> West/East Catwalks y=6.8, 8 steps)
    addStairZ(map, -34.0f, -29.0f, -23.5f, -15.0f, 4.6f, 6.8f, 8, false, 0.65f, TexId::MetalGrate, TexId::RustPlate);
    addStairZ(map, 29.0f, 34.0f, -23.5f, -15.0f, 4.6f, 6.8f, 8, false, 0.65f, TexId::MetalGrate, TexId::RustPlate);

    // North Balcony Cover Monoliths & Parapet
    addBrush(map, {-10.5f, 4.6f, -31.5f}, {-8.7f, 17.5f, -29.7f},
             TexId::ObsidianRune, TexId::ObsidianRune, TexId::ObsidianRune, {0.92f, 0.86f, 0.84f}, 0.36f);
    addBrush(map, {8.7f, 4.6f, -31.5f}, {10.5f, 17.5f, -29.7f},
             TexId::ObsidianRune, TexId::ObsidianRune, TexId::ObsidianRune, {0.92f, 0.86f, 0.84f}, 0.36f);
    addBox(map, {-3.5f, 4.6f, -24.0f}, {3.5f, 5.60f, -23.5f}, TexId::RustPlate, {0.95f, 0.90f, 0.88f}, 0.5f);

    // North Underpass Support Columns & Glowing Furnace Vents
    addBox(map, {-19.5f, 0.0f, -24.8f}, {-18.0f, 4.0f, -23.3f}, TexId::ConcreteDark, {0.86f, 0.84f, 0.86f}, 0.4f);
    addBox(map, {18.0f, 0.0f, -24.8f}, {19.5f, 4.0f, -23.3f}, TexId::ConcreteDark, {0.86f, 0.84f, 0.86f}, 0.4f);
    addGlowTrim(map, {-9.0f, 0.6f, -34.00f}, {-4.2f, 3.2f, -33.88f}, TexId::MagmaGlow, {1.0f, 0.65f, 0.30f});
    addGlowTrim(map, {4.2f, 0.6f, -34.00f}, {9.0f, 3.2f, -33.88f}, TexId::MagmaGlow, {1.0f, 0.65f, 0.30f});

    // ------------------------------------------------------------------------
    // 6. SOUTH REACTOR VAULT (z ∈ [23.5, 34], y = 4.6, Cyan Trim)
    // ------------------------------------------------------------------------
    addBrush(map, {-34.0f, 4.0f, 23.5f}, {34.0f, 4.6f, 34.0f},
             TexId::FloorTile, TexId::ConcreteDark, TexId::CeilingPanel, {0.90f, 0.94f, 0.98f}, 0.34f);
    addGlowTrim(map, {-22.0f, 4.08f, 23.42f}, {22.0f, 4.40f, 23.50f}, TexId::TrimCyan);

    // Twin Grand Staircases (y = 0.0 -> 4.6)
    addStairZ(map, -8.5f, -4.5f, 12.5f, 23.5f, 0.0f, 4.6f, 14, true, 0.55f, TexId::MetalGrate, TexId::ConcreteDark);
    addStairZ(map, 4.5f, 8.5f, 12.5f, 23.5f, 0.0f, 4.6f, 14, true, 0.55f, TexId::MetalGrate, TexId::ConcreteDark);

    // Outer Sky-Bridge Connector Stairs (South Balcony y=4.6 -> West/East Catwalks y=6.8)
    addStairZ(map, -34.0f, -29.0f, 23.5f, 15.0f, 4.6f, 6.8f, 8, false, 0.65f, TexId::MetalGrate, TexId::RustPlate);
    addStairZ(map, 29.0f, 34.0f, 23.5f, 15.0f, 4.6f, 6.8f, 8, false, 0.65f, TexId::MetalGrate, TexId::RustPlate);

    // South Balcony Cover Monoliths & Parapet
    addBrush(map, {-10.5f, 4.6f, 29.7f}, {-8.7f, 17.5f, 31.5f},
             TexId::ObsidianRune, TexId::ObsidianRune, TexId::ObsidianRune, {0.84f, 0.90f, 0.96f}, 0.36f);
    addBrush(map, {8.7f, 4.6f, 29.7f}, {10.5f, 17.5f, 31.5f},
             TexId::ObsidianRune, TexId::ObsidianRune, TexId::ObsidianRune, {0.84f, 0.90f, 0.96f}, 0.36f);
    addBox(map, {-3.5f, 4.6f, 23.5f}, {3.5f, 5.60f, 24.0f}, TexId::ConcreteDark, {0.88f, 0.93f, 0.98f}, 0.5f);

    // South Reactor Vault Pedestal (MegaHealth)
    addBrush(map, {-2.1f, 0.0f, 27.0f}, {2.1f, 0.35f, 31.0f},
             TexId::MetalGrate, TexId::TrimCyan, TexId::ConcreteDark, {0.90f, 0.98f, 1.0f}, 0.46f);
    addGlowTrim(map, {-2.16f, 0.10f, 26.94f}, {2.16f, 0.25f, 31.06f}, TexId::TrimCyan, {0.35f, 0.95f, 1.0f});

    // South Reactor Core Pylon
    addBrush(map, {-2.2f, 0.0f, 33.0f}, {2.2f, 17.5f, 34.0f},
             TexId::ObsidianRune, TexId::ObsidianRune, TexId::ObsidianRune, {0.82f, 0.90f, 0.98f}, 0.35f);
    addGlowTrim(map, {-1.0f, 0.4f, 32.92f}, {1.0f, 17.0f, 33.02f}, TexId::TrimCyan, {0.30f, 0.95f, 1.0f});

    addBox(map, {-19.5f, 0.0f, 23.3f}, {-18.0f, 4.0f, 24.8f}, TexId::ConcreteDark, {0.84f, 0.88f, 0.92f}, 0.4f);
    addBox(map, {18.0f, 0.0f, 23.3f}, {19.5f, 4.0f, 24.8f}, TexId::ConcreteDark, {0.84f, 0.88f, 0.92f}, 0.4f);

    // Lower flank tactical crate cover (clear of lanes & pickups)
    addBox(map, {-26.5f, 0.0f, -8.5f}, {-24.8f, 1.45f, -6.8f}, TexId::CrateAmmo, {0.96f, 0.94f, 0.90f}, 0.68f);
    addBox(map, {24.8f, 0.0f, 6.8f}, {26.5f, 1.45f, 8.5f}, TexId::CrateHealth, {0.90f, 0.96f, 0.96f}, 0.68f);

    // ------------------------------------------------------------------------
    // 7. 4 BALLISTICALLY VERIFIED JUMP PADS
    // ------------------------------------------------------------------------
    // NW Lower -> West Catwalk North
    addVerifiedJumpPad(map, {-13.5f, 0.0f, -17.5f}, {-22.0f, 6.8f, -6.5f}, 3.2f, {1.0f, 0.78f, 0.25f});
    // SE Lower -> East Catwalk South
    addVerifiedJumpPad(map, {13.5f, 0.0f, 17.5f}, {22.0f, 6.8f, 6.5f}, 3.2f, {0.25f, 0.92f, 1.0f});
    // NE Lower -> Overpass East-Mid
    addVerifiedJumpPad(map, {13.5f, 0.0f, -17.5f}, {5.5f, 6.8f, 0.0f}, 3.2f, {1.0f, 0.52f, 0.20f});
    // SW Lower -> Overpass West-Mid
    addVerifiedJumpPad(map, {-13.5f, 0.0f, 17.5f}, {-5.5f, 6.8f, 0.0f}, 3.2f, {0.30f, 0.95f, 0.85f});

    // ------------------------------------------------------------------------
    // 8. TWIN RIFT TELEPORTERS
    // ------------------------------------------------------------------------
    {
        Teleporter tWest;
        tWest.entryPos = {-30.5f, 0.0f, 0.0f};
        tWest.radius = 1.30f;
        tWest.exitPos = {26.0f, 6.8f, -8.5f};
        tWest.exitYaw = yawToward(tWest.exitPos.x, tWest.exitPos.z, 0.0f, 0.0f);
        tWest.color = {0.15f, 1.0f, 0.58f};
        addTeleporterArch(map, tWest.entryPos, tWest.exitPos, tWest.color, false);
        map.teleporters.push_back(tWest);

        Teleporter tEast;
        tEast.entryPos = {30.5f, 0.0f, 0.0f};
        tEast.radius = 1.30f;
        tEast.exitPos = {-26.0f, 6.8f, 8.5f};
        tEast.exitYaw = yawToward(tEast.exitPos.x, tEast.exitPos.z, 0.0f, 0.0f);
        tEast.color = {1.0f, 0.58f, 0.18f};
        addTeleporterArch(map, tEast.entryPos, tEast.exitPos, tEast.color, false);
        map.teleporters.push_back(tEast);
    }

    // ------------------------------------------------------------------------
    // 9. CLEAN, SPREAD-OUT V6 PICKUPS (All 11 Weapons + Grapple & Double-Jump!)
    // ------------------------------------------------------------------------
    // 11 Spread-Out Weapons (Shotgun, Desert Eagle & Rift Katana are ALL pickups!)
    addPickupItem(map, PickupType::WeaponShotgun,     {0.0f, 5.45f, 28.0f},   14.0f); // South Reactor Balcony Center
    addPickupItem(map, PickupType::WeaponDesertEagle, {0.0f, 0.85f, -14.5f},  14.0f); // North Courtyard Approach
    addPickupItem(map, PickupType::WeaponSword,       {0.0f, 0.85f, 14.5f},   14.0f); // South Courtyard Approach
    addPickupItem(map, PickupType::WeaponNova,        {0.0f, 0.90f, 0.0f},    28.0f); // Center Magma Island!
    addPickupItem(map, PickupType::WeaponRailgun,     {0.0f, 5.45f, -28.0f},  14.0f); // North Foundry Balcony
    addPickupItem(map, PickupType::WeaponRocket,      {-18.0f, 5.45f, 28.5f}, 14.0f); // SW Reactor Balcony Wing
    addPickupItem(map, PickupType::WeaponPlasma,      {24.5f, 7.65f, 0.0f},   14.0f); // East Upper Catwalk
    addPickupItem(map, PickupType::WeaponLightning,   {-24.5f, 7.65f, 0.0f},  14.0f); // West Upper Catwalk
    addPickupItem(map, PickupType::WeaponFlak,        {-25.0f, 0.85f, 19.0f}, 14.0f); // SW Lower Flank Hall
    addPickupItem(map, PickupType::WeaponGrenade,     {25.0f, 0.85f, -19.0f}, 14.0f); // NE Lower Flank Hall
    addPickupItem(map, PickupType::WeaponIonLance,    {-25.0f, 0.85f, -19.0f},14.0f); // NW Lower Flank Hall

    // 3 Spread-Out Active Ability Pickups (Grapple + Double-Jump + Repulsor)
    addPickupItem(map, PickupType::ActiveRepulsor,    {25.0f, 0.85f, 19.0f},  22.0f); // SE Lower Flank Hall
    addPickupItem(map, PickupType::ActiveGrapple,     {-18.0f, 5.45f, -28.5f},22.0f); // NW Balcony Wing
    addPickupItem(map, PickupType::ActiveDoubleJump,  {18.0f, 5.45f, 28.5f},  22.0f); // SE Balcony Wing

    // 7 Sparse Essential Sustains & Major Powerups
    addPickupItem(map, PickupType::MegaHealth,      {0.0f, 1.20f, 29.0f},   30.0f); // South Reactor Vault Pedestal
    addPickupItem(map, PickupType::MegaArmor,       {0.0f, 7.65f, -2.8f},   28.0f); // Central Overpass Bridge
    addPickupItem(map, PickupType::QuadDamage,      {0.0f, 7.80f, 0.0f},    30.0f, true); // Overpass Surge Center
    addPickupItem(map, PickupType::HealthSmall,     {0.0f, 0.85f, -29.0f},  16.0f); // North Furnace Underpass
    addPickupItem(map, PickupType::HealthSmall,     {-12.5f, 0.85f, 0.0f},  16.0f); // West Pit Perimeter
    addPickupItem(map, PickupType::AmmoPack,        {12.5f, 0.85f, 0.0f},   14.0f); // East Pit Perimeter
    addPickupItem(map, PickupType::AmmoPack,        {18.0f, 5.45f, -28.5f}, 14.0f); // NE Balcony Wing

    // ------------------------------------------------------------------------
    // 10. 12 WELL-SPACED UNOBSTRUCTED TEAM-TAGGED SPAWN POINTS
    // ------------------------------------------------------------------------
    auto addSpawn = [&](float x, float y, float z, int team) {
        map.spawns.push_back({{x, y, z}, yawToward(x, z, 0.0f, 0.0f), team});
    };

    // 6 Lower floor spawns (RED team=1 North/West, BLUE team=2 South/East)
    addSpawn(-28.0f, 0.05f, -28.5f, 1);
    addSpawn(28.0f, 0.05f, -28.5f, 1);
    addSpawn(-28.0f, 0.05f, 28.5f, 2);
    addSpawn(28.0f, 0.05f, 28.5f, 2);
    addSpawn(-22.0f, 0.05f, 0.0f, 1);
    addSpawn(22.0f, 0.05f, 0.0f, 2);

    // 6 Upper tier spawns (balconies & catwalks)
    addSpawn(-14.0f, 4.65f, -28.5f, 1);
    addSpawn(14.0f, 4.65f, 28.5f, 2);
    addSpawn(-24.0f, 4.65f, -28.5f, 1);
    addSpawn(24.0f, 4.65f, 28.5f, 2);
    addSpawn(-30.0f, 6.85f, 0.0f, 1);
    addSpawn(30.0f, 6.85f, 0.0f, 2);

    // ------------------------------------------------------------------------
    // 11. STRONGLY CONNECTED, LOS-VERIFIED 3D NAV GRAPH (64 nodes!)
    // ------------------------------------------------------------------------
    int nJP_NW     = addNavNode(map, {-13.5f, 0.10f, -17.5f});
    int nJP_NE     = addNavNode(map, {13.5f, 0.10f, -17.5f});
    int nJP_SW     = addNavNode(map, {-13.5f, 0.10f, 17.5f});
    int nJP_SE     = addNavNode(map, {13.5f, 0.10f, 17.5f});

    int nPitN      = addNavNode(map, {0.0f, 0.0f, -10.5f});
    int nPitS      = addNavNode(map, {0.0f, 0.0f, 10.5f});
    int nPitW      = addNavNode(map, {-12.5f, 0.0f, 0.0f});    // HealthSmall
    int nPitE      = addNavNode(map, {12.5f, 0.0f, 0.0f});     // AmmoPack
    int nPitNW     = addNavNode(map, {-11.0f, 0.0f, -10.5f});
    int nPitNE     = addNavNode(map, {11.0f, 0.0f, -10.5f});
    int nPitSW     = addNavNode(map, {-11.0f, 0.0f, 10.5f});
    int nPitSE     = addNavNode(map, {11.0f, 0.0f, 10.5f});

    int nHallW     = addNavNode(map, {-22.5f, 0.0f, 0.0f});
    int nHallE     = addNavNode(map, {22.5f, 0.0f, 0.0f});
    int nTeleW     = addNavNode(map, {-30.5f, 0.0f, 0.0f});
    int nTeleE     = addNavNode(map, {30.5f, 0.0f, 0.0f});
    int nCornerNW  = addNavNode(map, {-28.0f, 0.0f, -28.5f});
    int nCornerNE  = addNavNode(map, {28.0f, 0.0f, -28.5f});
    int nCornerSW  = addNavNode(map, {-28.0f, 0.0f, 28.5f});
    int nCornerSE  = addNavNode(map, {28.0f, 0.0f, 28.5f});
    int nUnderN    = addNavNode(map, {0.0f, 0.0f, -29.0f});    // HealthSmall
    int nMegaHP    = addNavNode(map, {0.0f, 0.35f, 29.0f});    // MegaHealth
    int nFlankNW   = addNavNode(map, {-25.0f, 0.0f, -19.0f});  // WeaponIonLance
    int nFlankNE   = addNavNode(map, {25.0f, 0.0f, -19.0f});   // WeaponGrenade
    int nFlankSW   = addNavNode(map, {-25.0f, 0.0f, 19.0f});   // WeaponFlak
    int nFlankSE   = addNavNode(map, {25.0f, 0.0f, 19.0f});    // ActiveRepulsor
    int nNovaIsle  = addNavNode(map, {0.0f, 0.0f, 0.0f});      // WeaponNova

    int nStairBaseNW = addNavNode(map, {-6.5f, 0.0f, -11.2f});
    int nStairMidNW  = addNavNode(map, {-6.5f, 2.70f, -18.0f});
    int nStairBaseNE = addNavNode(map, {6.5f, 0.0f, -11.2f});
    int nStairMidNE  = addNavNode(map, {6.5f, 2.70f, -18.0f});
    int nStairBaseSW = addNavNode(map, {-6.5f, 0.0f, 11.2f});
    int nStairMidSW  = addNavNode(map, {-6.5f, 2.70f, 18.0f});
    int nStairBaseSE = addNavNode(map, {6.5f, 0.0f, 11.2f});
    int nStairMidSE  = addNavNode(map, {6.5f, 2.70f, 18.0f});

    int nBalcNW    = addNavNode(map, {-6.5f, 4.6f, -26.2f});
    int nBalcNE    = addNavNode(map, {6.5f, 4.6f, -26.2f});
    int nBalcNC    = addNavNode(map, {0.0f, 4.6f, -28.0f});    // WeaponRailgun
    int nBalcNWing = addNavNode(map, {-18.0f, 4.6f, -28.5f});  // ActiveGravSlam
    int nBalcNEing = addNavNode(map, {18.0f, 4.6f, -28.5f});   // AmmoPack
    int nConnNW    = addNavNode(map, {-31.5f, 4.6f, -25.2f});
    int nConnNE    = addNavNode(map, {31.5f, 4.6f, -25.2f});

    int nBalcSW    = addNavNode(map, {-6.5f, 4.6f, 26.2f});
    int nBalcSE    = addNavNode(map, {6.5f, 4.6f, 26.2f});
    int nBalcSC    = addNavNode(map, {0.0f, 4.6f, 28.0f});     // WeaponRocket
    int nBalcSWing = addNavNode(map, {-18.0f, 4.6f, 28.5f});
    int nBalcSEing = addNavNode(map, {18.0f, 4.6f, 28.5f});    // ActiveShield
    int nConnSW    = addNavNode(map, {-31.5f, 4.6f, 25.2f});
    int nConnSE    = addNavNode(map, {31.5f, 4.6f, 25.2f});

    int nConnTopNW = addNavNode(map, {-31.5f, 6.8f, -13.5f});
    int nConnTopSW = addNavNode(map, {-31.5f, 6.8f, 13.5f});
    int nConnTopNE = addNavNode(map, {31.5f, 6.8f, -13.5f});
    int nConnTopSE = addNavNode(map, {31.5f, 6.8f, 13.5f});

    int nCatWN     = addNavNode(map, {-22.0f, 6.8f, -6.5f});   // NW JP landing
    int nCatWC     = addNavNode(map, {-24.5f, 6.8f, 0.0f});    // WeaponLightning
    int nCatWS     = addNavNode(map, {-26.0f, 6.8f, 8.5f});    // East Teleporter exit
    int nCatEN     = addNavNode(map, {26.0f, 6.8f, -8.5f});    // West Teleporter exit
    int nCatEC     = addNavNode(map, {24.5f, 6.8f, 0.0f});     // WeaponPlasma
    int nCatES     = addNavNode(map, {22.0f, 6.8f, 6.5f});     // SE JP landing
    int nBridgeW   = addNavNode(map, {-16.5f, 6.8f, 0.0f});
    int nBridgeE   = addNavNode(map, {16.5f, 6.8f, 0.0f});
    int nBridgeMW  = addNavNode(map, {-5.5f, 6.8f, 0.0f});     // SW JP landing
    int nBridgeME  = addNavNode(map, {5.5f, 6.8f, 0.0f});      // NE JP landing
    int nBridgeMid = addNavNode(map, {0.0f, 6.8f, 0.0f});      // Quad / MegaArmor

    // Lower Floor Links (routed cleanly around pit, pillars, and flank crates)
    addBiLink(map, nPitN, nStairBaseNW);
    addBiLink(map, nPitN, nStairBaseNE);
    addBiLink(map, nPitN, nUnderN);
    addBiLink(map, nStairBaseNW, nPitNW);
    addBiLink(map, nStairBaseNE, nPitNE);

    addBiLink(map, nPitS, nStairBaseSW);
    addBiLink(map, nPitS, nStairBaseSE);
    addBiLink(map, nPitS, nMegaHP);
    addBiLink(map, nStairBaseSW, nPitSW);
    addBiLink(map, nStairBaseSE, nPitSE);

    // Jump links to/from Center Magma Island (WeaponNova)
    addNavLink(map, nPitN, nNovaIsle, false, false, true, 1.4f);
    addNavLink(map, nNovaIsle, nPitN, false, false, true, 1.2f);
    addNavLink(map, nPitS, nNovaIsle, false, false, true, 1.4f);
    addNavLink(map, nNovaIsle, nPitS, false, false, true, 1.2f);

    addBiLink(map, nPitNW, nJP_NW);
    addBiLink(map, nPitNE, nJP_NE);
    addBiLink(map, nPitSW, nJP_SW);
    addBiLink(map, nPitSE, nJP_SE);

    addBiLink(map, nPitW, nPitNW);
    addBiLink(map, nPitW, nPitSW);
    addBiLink(map, nPitW, nHallW);
    addBiLink(map, nPitE, nPitNE);
    addBiLink(map, nPitE, nPitSE);
    addBiLink(map, nPitE, nHallE);

    addBiLink(map, nHallW, nTeleW);
    addBiLink(map, nHallW, nFlankNW);
    addBiLink(map, nHallW, nFlankSW);
    addBiLink(map, nHallE, nTeleE);
    addBiLink(map, nHallE, nFlankNE);
    addBiLink(map, nHallE, nFlankSE);

    addBiLink(map, nFlankNW, nJP_NW);
    addBiLink(map, nFlankNW, nCornerNW);
    addBiLink(map, nFlankNE, nJP_NE);
    addBiLink(map, nFlankNE, nCornerNE);
    addBiLink(map, nFlankSW, nJP_SW);
    addBiLink(map, nFlankSW, nCornerSW);
    addBiLink(map, nFlankSE, nJP_SE);
    addBiLink(map, nFlankSE, nCornerSE);

    addBiLink(map, nUnderN, nCornerNW);
    addBiLink(map, nUnderN, nCornerNE);
    addBiLink(map, nMegaHP, nCornerSW);
    addBiLink(map, nMegaHP, nCornerSE);

    // Main Grand Stairs
    addBiLink(map, nStairBaseNW, nStairMidNW);
    addBiLink(map, nStairMidNW, nBalcNW);
    addBiLink(map, nStairBaseNE, nStairMidNE);
    addBiLink(map, nStairMidNE, nBalcNE);

    addBiLink(map, nStairBaseSW, nStairMidSW);
    addBiLink(map, nStairMidSW, nBalcSW);
    addBiLink(map, nStairBaseSE, nStairMidSE);
    addBiLink(map, nStairMidSE, nBalcSE);

    // North & South Balconies (routed cleanly in front of monoliths at x=±9.6, z=±30.6)
    addBiLink(map, nBalcNW, nBalcNC);
    addBiLink(map, nBalcNE, nBalcNC);
    addBiLink(map, nBalcNW, nBalcNWing);
    addBiLink(map, nBalcNE, nBalcNEing);
    addBiLink(map, nBalcNWing, nConnNW);
    addBiLink(map, nBalcNEing, nConnNE);

    addBiLink(map, nBalcSW, nBalcSC);
    addBiLink(map, nBalcSE, nBalcSC);
    addBiLink(map, nBalcSW, nBalcSWing);
    addBiLink(map, nBalcSE, nBalcSEing);
    addBiLink(map, nBalcSWing, nConnSW);
    addBiLink(map, nBalcSEing, nConnSE);

    // Outer Sky-Bridge Connector Stairs
    addBiLink(map, nConnNW, nConnTopNW);
    addBiLink(map, nConnSW, nConnTopSW);
    addBiLink(map, nConnNE, nConnTopNE);
    addBiLink(map, nConnSE, nConnTopSE);

    // Upper Catwalks & Overpass Bridge
    addBiLink(map, nConnTopNW, nCatWN);
    addBiLink(map, nConnTopNW, nCatWC);
    addBiLink(map, nConnTopSW, nCatWS);
    addBiLink(map, nConnTopSW, nCatWC);
    addBiLink(map, nCatWN, nCatWC);
    addBiLink(map, nCatWC, nCatWS);
    addBiLink(map, nCatWC, nBridgeW);
    addBiLink(map, nCatWN, nBridgeW);
    addBiLink(map, nCatWS, nBridgeW);

    addBiLink(map, nConnTopNE, nCatEN);
    addBiLink(map, nConnTopNE, nCatEC);
    addBiLink(map, nConnTopSE, nCatES);
    addBiLink(map, nConnTopSE, nCatEC);
    addBiLink(map, nCatEN, nCatEC);
    addBiLink(map, nCatEC, nCatES);
    addBiLink(map, nCatEC, nBridgeE);
    addBiLink(map, nCatEN, nBridgeE);
    addBiLink(map, nCatES, nBridgeE);

    addBiLink(map, nBridgeW, nBridgeMW);
    addBiLink(map, nBridgeMW, nBridgeMid);
    addBiLink(map, nBridgeMid, nBridgeME);
    addBiLink(map, nBridgeME, nBridgeE);

    // Jump Pad Arcs
    addNavLink(map, nJP_NW, nCatWN, true, false, false);
    addNavLink(map, nJP_SE, nCatES, true, false, false);
    addNavLink(map, nJP_NE, nBridgeME, true, false, false);
    addNavLink(map, nJP_SW, nBridgeMW, true, false, false);

    // Teleporter Warps
    addNavLink(map, nTeleW, nCatEN, false, true, false);
    addNavLink(map, nTeleE, nCatWS, false, true, false);

    // Tactical Drop-Downs
    addNavLink(map, nBalcNWing, nJP_NW, false, false, false, 0.85f);
    addNavLink(map, nBalcNEing, nJP_NE, false, false, false, 0.85f);
    addNavLink(map, nBalcSWing, nJP_SW, false, false, false, 0.85f);
    addNavLink(map, nBalcSEing, nJP_SE, false, false, false, 0.85f);
    addNavLink(map, nBridgeW, nPitNW, false, false, false, 0.90f);
    addNavLink(map, nBridgeW, nPitSW, false, false, false, 0.90f);
    addNavLink(map, nBridgeE, nPitNE, false, false, false, 0.90f);
    addNavLink(map, nBridgeE, nPitSE, false, false, false, 0.90f);

    return map;
}

// ============================================================================
// MAP 2: SKYLINE CITADEL (Expanded 72m x 72m Floating Neon Megatowers!)
// ============================================================================

ArenaMap buildSkylineArena() {
    ArenaMap map;
    map.id = MapId::Skyline;
    map.name = "SKYLINE CITADEL";
    map.openSky = true;
    map.voidKillY = -12.0f;
    map.skyHorizonColor = {0.10f, 0.10f, 0.28f};
    map.skyZenithColor = {0.02f, 0.02f, 0.08f};
    map.ambientColor = {0.35f, 0.37f, 0.48f};
    map.fogColor = {0.05f, 0.06f, 0.15f};
    map.fogStart = 36.0f;
    map.fogEnd = 132.0f;
    map.mapMin = {-37.5f, -12.0f, -37.5f};
    map.mapMax = {37.5f, 26.0f, 37.5f};
    map.isCtfMap = false;
    map.redFlagPos = {0.0f, 4.8f, -31.8f};
    map.blueFlagPos = {0.0f, 2.0f, 26.8f};

    map.brushes.reserve(220);

    // ------------------------------------------------------------------------
    // 1. GRAND CENTRAL CITADEL PLATFORM (x ∈ [-13.5, 13.5], z ∈ [-12.0, 12.0], y = 0.0)
    // ------------------------------------------------------------------------
    addBrush(map, {-13.5f, -1.4f, -12.0f}, {13.5f, 0.0f, 12.0f},
             TexId::FloorTile, TexId::ObsidianRune, TexId::CeilingPanel,
             {0.92f, 0.95f, 1.0f}, 0.32f);
    // Anti-grav keel & neon thruster underside
    addBrush(map, {-9.5f, -3.2f, -8.2f}, {9.5f, -1.4f, 8.2f},
             TexId::ConcreteDark, TexId::RustPlate, TexId::CeilingPanel,
             {0.78f, 0.84f, 0.94f}, 0.34f);
    addGlowTrim(map, {-6.8f, -3.40f, -5.6f}, {6.8f, -3.18f, 5.6f}, TexId::TrimCyan, {0.25f, 0.92f, 1.0f});

    // Perimeter glowing cyber trim strips
    addGlowTrim(map, {-13.56f, -0.40f, -12.06f}, {13.56f, -0.06f, -11.98f}, TexId::TrimOrange);
    addGlowTrim(map, {-13.56f, -0.40f, 11.98f}, {13.56f, -0.06f, 12.06f}, TexId::TrimCyan);
    addGlowTrim(map, {-13.56f, -0.40f, -12.0f}, {-13.48f, -0.06f, 12.0f}, TexId::TrimOrange);
    addGlowTrim(map, {13.48f, -0.40f, -12.0f}, {13.56f, -0.06f, 12.0f}, TexId::TrimCyan);

    // Low safety corner guards
    for (float sx : {-1.0f, 1.0f}) {
        for (float sz : {-1.0f, 1.0f}) {
            float x0 = (sx < 0) ? -13.5f : 11.5f;
            float x1 = (sx < 0) ? -11.5f : 13.5f;
            float z0 = (sz < 0) ? -12.0f : 11.5f;
            float z1 = (sz < 0) ? -11.5f : 12.0f;
            addBox(map, {x0, 0.0f, z0}, {x1, 0.50f, z1}, TexId::HazardStripe, {0.95f, 0.95f, 0.98f}, 0.55f);

            float bx0 = (sx < 0) ? -13.5f : 13.0f;
            float bx1 = (sx < 0) ? -13.0f : 13.5f;
            float bz0 = (sz < 0) ? -11.5f : 10.0f;
            float bz1 = (sz < 0) ? -10.0f : 11.5f;
            addBox(map, {bx0, 0.0f, bz0}, {bx1, 0.50f, bz1}, TexId::HazardStripe, {0.95f, 0.95f, 0.98f}, 0.55f);
        }
    }

    // Twin Monumental Cover Pillars supporting High Center Overpass
    addBrush(map, {-5.5f, 0.0f, -2.0f}, {-4.0f, 4.8f, 2.0f},
             TexId::ObsidianRune, TexId::ObsidianRune, TexId::ObsidianRune, {0.88f, 0.90f, 0.98f}, 0.34f);
    addBrush(map, {4.0f, 0.0f, -2.0f}, {5.5f, 4.8f, 2.0f},
             TexId::ObsidianRune, TexId::ObsidianRune, TexId::ObsidianRune, {0.88f, 0.90f, 0.98f}, 0.34f);
    addGlowTrim(map, {-5.56f, 0.6f, -0.45f}, {-5.48f, 4.4f, 0.45f}, TexId::TrimOrange);
    addGlowTrim(map, {5.48f, 0.6f, -0.45f}, {5.56f, 4.4f, 0.45f}, TexId::TrimCyan);

    // High Center Overpass Deck (x ∈ [-5.8, 5.8], z ∈ [-4.8, 4.8], y = 5.4)
    addBrush(map, {-5.8f, 4.8f, -4.8f}, {5.8f, 5.4f, 4.8f},
             TexId::MetalGrate, TexId::HazardStripe, TexId::CeilingPanel,
             {0.96f, 0.96f, 1.0f}, 0.40f);
    addGlowTrim(map, {-5.86f, 4.94f, -4.86f}, {5.86f, 5.26f, -4.78f}, TexId::TrimOrange);
    addGlowTrim(map, {-5.86f, 4.94f, 4.78f}, {5.86f, 5.26f, 4.86f}, TexId::TrimCyan);

    // ------------------------------------------------------------------------
    // 2. NORTH RAILGUN TOWER (x ∈ [-10.5, 10.5], z ∈ [-34.5, -20.5], y = 4.8)
    // ------------------------------------------------------------------------
    addBrush(map, {-10.5f, 3.6f, -34.5f}, {10.5f, 4.8f, -20.5f},
             TexId::FloorTile, TexId::ObsidianRune, TexId::CeilingPanel,
             {0.96f, 0.92f, 0.96f}, 0.32f);
    // Deep megatower pylon plunging into the void
    addBrush(map, {-5.2f, -7.5f, -30.5f}, {5.2f, 3.6f, -24.5f},
             TexId::ObsidianRune, TexId::ObsidianRune, TexId::ConcreteDark,
             {0.82f, 0.80f, 0.90f}, 0.30f);
    addGlowTrim(map, {-10.56f, 3.90f, -20.58f}, {10.56f, 4.26f, -20.44f}, TexId::TrimOrange);
    addGlowTrim(map, {-1.6f, -6.5f, -24.52f}, {1.6f, 3.3f, -24.42f}, TexId::TrimOrange, {1.0f, 0.45f, 0.18f});

    // Twin cyber-sniper spires on back corners of North Tower
    addBrush(map, {-10.3f, 4.8f, -34.3f}, {-8.7f, 11.2f, -32.7f},
             TexId::ObsidianRune, TexId::ObsidianRune, TexId::ObsidianRune, {0.90f, 0.86f, 0.94f}, 0.36f);
    addBrush(map, {8.7f, 4.8f, -34.3f}, {10.3f, 11.2f, -32.7f},
             TexId::ObsidianRune, TexId::ObsidianRune, TexId::ObsidianRune, {0.90f, 0.86f, 0.94f}, 0.36f);
    addGlowTrim(map, {-9.7f, 5.2f, -32.72f}, {-9.0f, 10.8f, -32.62f}, TexId::TrimOrange);
    addGlowTrim(map, {9.0f, 5.2f, -32.72f}, {9.7f, 10.8f, -32.62f}, TexId::TrimOrange);
    addBox(map, {-8.7f, 4.8f, -34.5f}, {8.7f, 5.45f, -33.95f}, TexId::RustPlate, {0.92f, 0.90f, 0.96f}, 0.5f);

    // Central Stepped Slide-Bridge (Central z=-12.0, y=0.0 -> North Tower z=-20.5, y=4.8, 16 steps: rise 0.30m)
    addStairZ(map, -2.8f, 2.8f, -12.0f, -20.5f, 0.0f, 4.8f, 16, false, 0.60f,
              TexId::MetalGrate, TexId::HazardStripe, {0.95f, 0.95f, 1.0f});

    // ------------------------------------------------------------------------
    // 3. SOUTH REACTOR PLATFORM (x ∈ [-13.0, 13.0], z ∈ [20.0, 34.0], y = 2.0)
    // ------------------------------------------------------------------------
    addBrush(map, {-13.0f, 0.8f, 20.0f}, {13.0f, 2.0f, 34.0f},
             TexId::FloorTile, TexId::ConcreteDark, TexId::CeilingPanel,
             {0.90f, 0.96f, 1.0f}, 0.32f);
    addBrush(map, {-8.2f, -2.2f, 23.0f}, {8.2f, 0.8f, 31.2f},
             TexId::ObsidianRune, TexId::RustPlate, TexId::CeilingPanel,
             {0.80f, 0.88f, 0.96f}, 0.34f);
    addGlowTrim(map, {-13.06f, 1.10f, 19.94f}, {13.06f, 1.48f, 20.04f}, TexId::TrimCyan);
    addGlowTrim(map, {-5.8f, -2.38f, 24.2f}, {5.8f, -2.18f, 30.0f}, TexId::TrimCyan, {0.25f, 0.92f, 1.0f});

    // Twin Wide Stepped Slide-Bridges (Central z=12.0, y=0.0 -> South Platform z=20.0, y=2.0, 8 steps: rise 0.25m, depth 1.0m!)
    addStairZ(map, -8.2f, -3.4f, 12.0f, 20.0f, 0.0f, 2.0f, 8, false, 0.60f,
              TexId::MetalGrate, TexId::ConcreteDark, {0.94f, 0.98f, 1.0f});
    addStairZ(map, 3.4f, 8.2f, 12.0f, 20.0f, 0.0f, 2.0f, 8, false, 0.60f,
              TexId::MetalGrate, TexId::ConcreteDark, {0.94f, 0.98f, 1.0f});

    // Twin support pylons holding the High Sovereign Spire above South Platform
    addBrush(map, {-5.4f, 2.0f, 27.6f}, {-4.2f, 7.4f, 28.8f},
             TexId::ObsidianRune, TexId::ObsidianRune, TexId::ObsidianRune, {0.86f, 0.92f, 0.98f}, 0.38f);
    addBrush(map, {4.2f, 2.0f, 27.6f}, {5.4f, 7.4f, 28.8f},
             TexId::ObsidianRune, TexId::ObsidianRune, TexId::ObsidianRune, {0.86f, 0.92f, 0.98f}, 0.38f);
    addGlowTrim(map, {-5.46f, 2.4f, 27.9f}, {-5.38f, 7.1f, 28.5f}, TexId::TrimCyan);
    addGlowTrim(map, {5.38f, 2.4f, 27.9f}, {5.46f, 7.1f, 28.5f}, TexId::TrimCyan);

    // Low back safety curb on South Platform
    addBox(map, {-13.0f, 2.0f, 33.45f}, {13.0f, 2.60f, 34.0f}, TexId::ConcreteDark, {0.90f, 0.95f, 1.0f}, 0.5f);

    // ------------------------------------------------------------------------
    // 4. HIGH SOVEREIGN SPIRE (Singularity BFG Island, x ∈ [-5.2, 5.2], z ∈ [26.0, 34.5], y = 8.0)
    // ------------------------------------------------------------------------
    addBrush(map, {-5.2f, 7.4f, 26.0f}, {5.2f, 8.0f, 34.5f},
             TexId::MetalGrate, TexId::HazardStripe, TexId::CeilingPanel,
             {0.98f, 0.92f, 0.98f}, 0.40f);
    addGlowTrim(map, {-5.26f, 7.52f, 25.94f}, {5.26f, 7.84f, 26.04f}, TexId::TrimOrange, {1.0f, 0.22f, 0.65f});
    addGlowTrim(map, {-5.26f, 7.52f, 34.46f}, {5.26f, 7.84f, 34.56f}, TexId::TrimOrange, {1.0f, 0.22f, 0.65f});

    // ------------------------------------------------------------------------
    // 5. WEST & EAST OUTER FLOATING WINGS (x ∈ [±21.5, ±35.5], z ∈ [-13.0, 13.0], y = 3.0)
    // ------------------------------------------------------------------------
    // West Wing (Orange Cyber Trim)
    addBrush(map, {-35.5f, 1.8f, -13.0f}, {-21.5f, 3.0f, 13.0f},
             TexId::FloorTile, TexId::ObsidianRune, TexId::CeilingPanel,
             {0.96f, 0.92f, 0.95f}, 0.32f);
    addBrush(map, {-32.0f, -1.6f, -8.5f}, {-24.5f, 1.8f, 8.5f},
             TexId::ConcreteDark, TexId::RustPlate, TexId::CeilingPanel,
             {0.82f, 0.80f, 0.88f}, 0.34f);
    addGlowTrim(map, {-21.56f, 2.15f, -13.0f}, {-21.46f, 2.55f, 13.0f}, TexId::TrimOrange);
    addBrush(map, {-35.3f, 3.0f, -12.8f}, {-33.7f, 8.6f, -11.2f},
             TexId::ObsidianRune, TexId::ObsidianRune, TexId::ObsidianRune, {0.92f, 0.88f, 0.94f}, 0.38f);
    addBrush(map, {-35.3f, 3.0f, 11.2f}, {-33.7f, 8.6f, 12.8f},
             TexId::ObsidianRune, TexId::ObsidianRune, TexId::ObsidianRune, {0.92f, 0.88f, 0.94f}, 0.38f);

    // East Wing (Cyan Cyber Trim)
    addBrush(map, {21.5f, 1.8f, -13.0f}, {35.5f, 3.0f, 13.0f},
             TexId::FloorTile, TexId::ObsidianRune, TexId::CeilingPanel,
             {0.90f, 0.96f, 1.0f}, 0.32f);
    addBrush(map, {24.5f, -1.6f, -8.5f}, {32.0f, 1.8f, 8.5f},
             TexId::ConcreteDark, TexId::RustPlate, TexId::CeilingPanel,
             {0.80f, 0.86f, 0.94f}, 0.34f);
    addGlowTrim(map, {21.46f, 2.15f, -13.0f}, {21.56f, 2.55f, 13.0f}, TexId::TrimCyan);
    addBrush(map, {33.7f, 3.0f, -12.8f}, {35.3f, 8.6f, -11.2f},
             TexId::ObsidianRune, TexId::ObsidianRune, TexId::ObsidianRune, {0.86f, 0.92f, 0.98f}, 0.38f);
    addBrush(map, {33.7f, 3.0f, 11.2f}, {35.3f, 8.6f, 12.8f},
             TexId::ObsidianRune, TexId::ObsidianRune, TexId::ObsidianRune, {0.86f, 0.92f, 0.98f}, 0.38f);

    // ------------------------------------------------------------------------
    // 6. 9 BALLISTICALLY VERIFIED CROSS-VOID JUMP PADS!
    // ------------------------------------------------------------------------
    // 2x Central Citadel -> North Railgun Tower
    addVerifiedJumpPad(map, {-9.5f, 0.0f, -9.0f}, {-6.5f, 4.8f, -24.5f}, 3.5f, {1.0f, 0.62f, 0.20f});
    addVerifiedJumpPad(map, {9.5f, 0.0f, -9.0f},  {6.5f, 4.8f, -24.5f},  3.5f, {1.0f, 0.62f, 0.20f});

    // 2x South Reactor Platform -> High Center Overpass Deck
    addVerifiedJumpPad(map, {-9.5f, 2.0f, 24.0f}, {-2.6f, 5.4f, 1.8f}, 4.2f, {0.25f, 0.94f, 1.0f});
    addVerifiedJumpPad(map, {9.5f, 2.0f, 24.0f},  {2.6f, 5.4f, 1.8f},  4.2f, {0.25f, 0.94f, 1.0f});

    // 1x South Reactor Platform -> High Sovereign Spire!
    addVerifiedJumpPad(map, {0.0f, 2.0f, 22.5f}, {0.0f, 8.0f, 29.2f}, 3.2f, {1.0f, 0.22f, 0.65f});

    // 4x Cross-Void Wing Pads (Central <-> West & East Wings)
    addVerifiedJumpPad(map, {-10.8f, 0.0f, 5.5f},   {-25.5f, 3.0f, 5.5f}, 3.6f, {1.0f, 0.78f, 0.25f}); // Central -> West
    addVerifiedJumpPad(map, {-24.0f, 3.0f, -6.5f},  {-8.5f, 0.0f, -2.5f}, 3.2f, {1.0f, 0.78f, 0.25f}); // West -> Central
    addVerifiedJumpPad(map, {10.8f, 0.0f, 5.5f},    {25.5f, 3.0f, 5.5f},  3.6f, {0.25f, 0.92f, 1.0f}); // Central -> East
    addVerifiedJumpPad(map, {24.0f, 3.0f, -6.5f},   {8.5f, 0.0f, -2.5f},  3.2f, {0.25f, 0.92f, 1.0f}); // East -> Central

    // ------------------------------------------------------------------------
    // 7. TWIN CROSS-VOID RIFT TELEPORTERS (West Wing <-> East Wing)
    // ------------------------------------------------------------------------
    {
        Teleporter tWest;
        tWest.entryPos = {-32.5f, 3.0f, 0.0f};
        tWest.radius = 1.30f;
        tWest.exitPos = {27.5f, 3.0f, -1.5f};
        tWest.exitYaw = yawToward(tWest.exitPos.x, tWest.exitPos.z, 0.0f, 0.0f);
        tWest.color = {0.18f, 1.0f, 0.65f};
        addTeleporterArch(map, tWest.entryPos, tWest.exitPos, tWest.color, false);
        map.teleporters.push_back(tWest);

        Teleporter tEast;
        tEast.entryPos = {32.5f, 3.0f, 0.0f};
        tEast.radius = 1.30f;
        tEast.exitPos = {-27.5f, 3.0f, -1.5f};
        tEast.exitYaw = yawToward(tEast.exitPos.x, tEast.exitPos.z, 0.0f, 0.0f);
        tEast.color = {1.0f, 0.55f, 0.20f};
        addTeleporterArch(map, tEast.entryPos, tEast.exitPos, tEast.color, false);
        map.teleporters.push_back(tEast);
    }

    // ------------------------------------------------------------------------
    // 8. CLEAN, SPREAD-OUT V6 PICKUPS (All 11 Weapons + Grapple & Double-Jump!)
    // ------------------------------------------------------------------------
    // 11 Spread-Out Weapons (Shotgun, Desert Eagle & Rift Katana are ALL pickups!)
    addPickupItem(map, PickupType::WeaponShotgun,     {-8.5f, 0.85f, 1.2f},   14.0f); // Central Citadel West Flank
    addPickupItem(map, PickupType::WeaponDesertEagle, {8.5f, 0.85f, 1.2f},    14.0f); // Central Citadel East Flank
    addPickupItem(map, PickupType::WeaponSword,       {0.0f, 6.25f, 2.8f},    14.0f); // Center Overpass South Deck
    addPickupItem(map, PickupType::WeaponNova,        {0.0f, 8.90f, 32.0f},   28.0f); // High Sovereign Spire!
    addPickupItem(map, PickupType::WeaponRailgun,     {0.0f, 5.65f, -28.0f},  14.0f); // North Railgun Tower
    addPickupItem(map, PickupType::WeaponRocket,      {0.0f, 0.85f, 0.0f},    14.0f); // Central Citadel Ground Hub
    addPickupItem(map, PickupType::WeaponPlasma,      {-29.0f, 3.85f, 9.5f},  14.0f); // West Wing South
    addPickupItem(map, PickupType::WeaponIonLance,    {29.0f, 3.85f, 9.5f},   14.0f); // East Wing South
    addPickupItem(map, PickupType::WeaponLightning,   {9.5f, 2.85f, 30.5f},   14.0f); // South Platform SE
    addPickupItem(map, PickupType::WeaponFlak,        {-9.5f, 2.85f, 30.5f},  14.0f); // South Platform SW
    addPickupItem(map, PickupType::WeaponGrenade,     {-29.0f, 3.85f, -9.5f}, 14.0f); // West Wing North

    // 3 Spread-Out Active Ability Pickups (Grapple + Double-Jump + Chrono)
    addPickupItem(map, PickupType::ActiveGrapple,     {29.0f, 3.85f, -9.5f},  22.0f); // East Wing North
    addPickupItem(map, PickupType::ActiveChrono,      {-7.5f, 5.65f, -31.0f}, 26.0f); // North Tower NW
    addPickupItem(map, PickupType::ActiveDoubleJump,  {7.5f, 5.65f, -31.0f},  22.0f); // North Tower NE

    // 7 Sparse Essential Sustains & Major Powerups
    addPickupItem(map, PickupType::MegaArmor,       {0.0f, 6.25f, -2.4f},   28.0f); // Center Overpass Deck
    addPickupItem(map, PickupType::QuadDamage,      {0.0f, 6.40f, 0.0f},    30.0f, true); // Center Overpass Surge
    addPickupItem(map, PickupType::MegaHealth,      {0.0f, 2.85f, 30.5f},   30.0f); // South Reactor Platform
    addPickupItem(map, PickupType::HealthSmall,     {0.0f, 0.85f, -7.8f},   16.0f); // Central Citadel North
    addPickupItem(map, PickupType::HealthSmall,     {0.0f, 0.85f, 8.8f},    16.0f); // Central Citadel South
    addPickupItem(map, PickupType::AmmoPack,        {-24.5f, 3.85f, 1.0f},  14.0f); // West Wing Mid
    addPickupItem(map, PickupType::AmmoPack,        {24.5f, 3.85f, 1.0f},   14.0f); // East Wing Mid

    // ------------------------------------------------------------------------
    // 9. 12 UNOBSTRUCTED FLOATING-TOWER TEAM-TAGGED SPAWN POINTS
    // ------------------------------------------------------------------------
    auto addSpawn = [&](float x, float y, float z, int team) {
        map.spawns.push_back({{x, y, z}, yawToward(x, z, 0.0f, 0.0f), team});
    };

    addSpawn(-6.5f, 0.05f, 9.0f, 2);    // Central SW (BLUE)
    addSpawn(6.5f, 0.05f, 9.0f, 2);     // Central SE (BLUE)
    addSpawn(-5.0f, 0.05f, -7.5f, 1);   // Central NW (RED)
    addSpawn(5.0f, 0.05f, -7.5f, 1);    // Central NE (RED)
    addSpawn(-5.0f, 4.85f, -31.5f, 1);  // North Tower W (RED)
    addSpawn(5.0f, 4.85f, -31.5f, 1);   // North Tower E (RED)
    addSpawn(-31.5f, 3.05f, 5.5f, 1);   // West Wing S (RED)
    addSpawn(31.5f, 3.05f, 5.5f, 2);    // East Wing S (BLUE)
    addSpawn(-31.5f, 3.05f, -5.5f, 1);  // West Wing N (RED)
    addSpawn(31.5f, 3.05f, -5.5f, 2);   // East Wing N (BLUE)
    addSpawn(-5.5f, 2.05f, 23.0f, 2);   // South Platform W (BLUE)
    addSpawn(5.5f, 2.05f, 23.0f, 2);    // South Platform E (BLUE)

    // ------------------------------------------------------------------------
    // 10. 100% VOID-SAFE, STRONGLY CONNECTED 3D NAV GRAPH (50 nodes!)
    // ------------------------------------------------------------------------
    // Central Citadel (y = 0.0)
    int nC_Center  = addNavNode(map, {0.0f, 0.0f, 0.0f});      // WeaponRocket
    int nC_N       = addNavNode(map, {0.0f, 0.0f, -7.8f});     // HealthSmall
    int nC_S       = addNavNode(map, {0.0f, 0.0f, 8.8f});      // HealthSmall
    int nC_NW      = addNavNode(map, {-7.6f, 0.0f, -5.8f});
    int nC_NE      = addNavNode(map, {7.6f, 0.0f, -5.8f});
    int nC_W       = addNavNode(map, {-8.5f, 0.0f, -2.5f});    // West Wing pad landing
    int nC_E       = addNavNode(map, {8.5f, 0.0f, -2.5f});     // East Wing pad landing
    int nC_SW      = addNavNode(map, {-5.8f, 0.0f, 9.2f});     // South Ramp W base
    int nC_SE      = addNavNode(map, {5.8f, 0.0f, 9.2f});      // South Ramp E base
    int nC_JP_NW   = addNavNode(map, {-9.5f, 0.10f, -9.0f});   // JP -> North Tower W
    int nC_JP_NE   = addNavNode(map, {9.5f, 0.10f, -9.0f});    // JP -> North Tower E
    int nC_JP_W    = addNavNode(map, {-10.8f, 0.10f, 5.5f});   // JP -> West Wing
    int nC_JP_E    = addNavNode(map, {10.8f, 0.10f, 5.5f});    // JP -> East Wing

    // High Center Overpass Deck (y = 5.4)
    int nOver_C    = addNavNode(map, {0.0f, 5.4f, 0.0f});      // QuadDamage
    int nOver_N    = addNavNode(map, {0.0f, 5.4f, -2.4f});     // MegaArmor
    int nOver_SW   = addNavNode(map, {-2.6f, 5.4f, 1.8f});     // South JP W landing
    int nOver_SE   = addNavNode(map, {2.6f, 5.4f, 1.8f});      // South JP E landing

    // North Slide-Bridge & Railgun Tower (y = 0 -> 4.8)
    int nN_BrMid   = addNavNode(map, {0.0f, 2.70f, -16.25f});
    int nN_BrTop   = addNavNode(map, {0.0f, 4.8f, -22.2f});
    int nN_Rail    = addNavNode(map, {0.0f, 4.8f, -28.0f});    // WeaponRailgun
    int nN_W       = addNavNode(map, {-6.5f, 4.8f, -24.5f});   // JP landing W
    int nN_E       = addNavNode(map, {6.5f, 4.8f, -24.5f});    // JP landing E
    int nN_BackW   = addNavNode(map, {-7.5f, 4.8f, -31.0f});   // ActiveChrono
    int nN_BackE   = addNavNode(map, {7.5f, 4.8f, -31.0f});    // ActiveRepulsor

    // South Twin Slide-Bridges & Reactor Platform (y = 0 -> 2.0)
    int nS_RampW   = addNavNode(map, {-5.8f, 1.25f, 16.0f});
    int nS_RampE   = addNavNode(map, {5.8f, 1.25f, 16.0f});
    int nS_TopW    = addNavNode(map, {-5.8f, 2.0f, 22.5f});
    int nS_TopE    = addNavNode(map, {5.8f, 2.0f, 22.5f});
    int nS_JP_Nova = addNavNode(map, {0.0f, 2.10f, 22.5f});    // JP -> High Sovereign Spire
    int nS_JP_OW   = addNavNode(map, {-9.5f, 2.10f, 24.0f});   // JP -> Center Overpass W
    int nS_JP_OE   = addNavNode(map, {9.5f, 2.10f, 24.0f});    // JP -> Center Overpass E
    int nS_MegaHP  = addNavNode(map, {0.0f, 2.0f, 30.5f});     // MegaHealth
    int nS_Flak    = addNavNode(map, {-9.5f, 2.0f, 30.5f});    // WeaponFlak
    int nS_Arc     = addNavNode(map, {9.5f, 2.0f, 30.5f});     // WeaponLightning

    // High Sovereign Spire (y = 8.0)
    int nNova_Land = addNavNode(map, {0.0f, 8.0f, 29.2f});
    int nNova_Gun  = addNavNode(map, {0.0f, 8.0f, 32.0f});     // WeaponNova

    // West Floating Wing (y = 3.0)
    int nW_Land    = addNavNode(map, {-25.5f, 3.0f, 5.5f});    // Central JP landing
    int nW_JP      = addNavNode(map, {-24.0f, 3.10f, -6.5f});  // JP -> Central
    int nW_Tele    = addNavNode(map, {-32.5f, 3.0f, 0.0f});    // Teleporter -> East Wing
    int nW_Exit    = addNavNode(map, {-27.5f, 3.0f, -1.5f});   // East Teleporter exit
    int nW_Ammo    = addNavNode(map, {-24.5f, 3.0f, 1.0f});    // AmmoPack
    int nW_Plasma  = addNavNode(map, {-29.0f, 3.0f, 9.5f});    // WeaponPlasma
    int nW_Gren    = addNavNode(map, {-29.0f, 3.0f, -9.5f});   // WeaponGrenade

    // East Floating Wing (y = 3.0)
    int nE_Land    = addNavNode(map, {25.5f, 3.0f, 5.5f});     // Central JP landing
    int nE_JP      = addNavNode(map, {24.0f, 3.10f, -6.5f});   // JP -> Central
    int nE_Tele    = addNavNode(map, {32.5f, 3.0f, 0.0f});     // Teleporter -> West Wing
    int nE_Exit    = addNavNode(map, {27.5f, 3.0f, -1.5f});    // West Teleporter exit
    int nE_Ammo    = addNavNode(map, {24.5f, 3.0f, 1.0f});     // AmmoPack
    int nE_Ion     = addNavNode(map, {29.0f, 3.0f, 9.5f});     // WeaponIonLance
    int nE_Slam    = addNavNode(map, {29.0f, 3.0f, -9.5f});    // ActiveGravSlam

    // Central Citadel Links (routed cleanly around Twin Monoliths at x=±4.75, z∈[-2.0,2.0])
    addBiLink(map, nC_Center, nC_N);
    addBiLink(map, nC_Center, nC_S);
    addBiLink(map, nC_N, nC_NW);
    addBiLink(map, nC_N, nC_NE);
    addBiLink(map, nC_NW, nC_JP_NW);
    addBiLink(map, nC_NE, nC_JP_NE);
    addBiLink(map, nC_NW, nC_W);
    addBiLink(map, nC_NE, nC_E);
    addBiLink(map, nC_W, nC_JP_W);
    addBiLink(map, nC_E, nC_JP_E);
    addBiLink(map, nC_JP_W, nC_SW);
    addBiLink(map, nC_JP_E, nC_SE);
    addBiLink(map, nC_SW, nC_S);
    addBiLink(map, nC_SE, nC_S);
    addBiLink(map, nC_W, nC_SW);
    addBiLink(map, nC_E, nC_SE);

    // Center Overpass Links + Safe Drop-Downs to Central Citadel
    addBiLink(map, nOver_C, nOver_N);
    addBiLink(map, nOver_C, nOver_SW);
    addBiLink(map, nOver_C, nOver_SE);
    addBiLink(map, nOver_SW, nOver_SE);
    addNavLink(map, nOver_N, nC_N, false, false, false, 0.85f);
    addNavLink(map, nOver_SW, nC_SW, false, false, false, 0.85f);
    addNavLink(map, nOver_SE, nC_SE, false, false, false, 0.85f);

    // North Stepped Slide-Bridge & Railgun Tower Links
    addBiLink(map, nC_N, nN_BrMid);
    addBiLink(map, nN_BrMid, nN_BrTop);
    addBiLink(map, nN_BrTop, nN_Rail);
    addBiLink(map, nN_BrTop, nN_W);
    addBiLink(map, nN_BrTop, nN_E);
    addBiLink(map, nN_Rail, nN_W);
    addBiLink(map, nN_Rail, nN_E);
    addBiLink(map, nN_Rail, nN_BackW);
    addBiLink(map, nN_Rail, nN_BackE);
    addBiLink(map, nN_W, nN_BackW);
    addBiLink(map, nN_E, nN_BackE);
    addBiLink(map, nN_BackW, nN_BackE);

    // South Twin Slide-Bridges & Reactor Platform Links (routed around spire pylons at x=±4.8, z=28.2)
    addBiLink(map, nC_SW, nS_RampW);
    addBiLink(map, nS_RampW, nS_TopW);
    addBiLink(map, nC_SE, nS_RampE);
    addBiLink(map, nS_RampE, nS_TopE);
    addBiLink(map, nS_TopW, nS_JP_Nova);
    addBiLink(map, nS_TopE, nS_JP_Nova);
    addBiLink(map, nS_TopW, nS_JP_OW);
    addBiLink(map, nS_TopE, nS_JP_OE);
    addBiLink(map, nS_JP_Nova, nS_MegaHP);
    addBiLink(map, nS_JP_OW, nS_Flak);
    addBiLink(map, nS_JP_OE, nS_Arc);
    addBiLink(map, nS_Flak, nS_MegaHP);
    addBiLink(map, nS_Arc, nS_MegaHP);

    // High Sovereign Spire Links + Safe Forward Drop-Down to South Platform
    addBiLink(map, nNova_Land, nNova_Gun);
    addNavLink(map, nNova_Land, nS_TopW, false, false, false, 0.85f);
    addNavLink(map, nNova_Land, nS_TopE, false, false, false, 0.85f);

    // West Floating Wing Links
    addBiLink(map, nW_Land, nW_Ammo);
    addBiLink(map, nW_Land, nW_Plasma);
    addBiLink(map, nW_Ammo, nW_Exit);
    addBiLink(map, nW_Ammo, nW_JP);
    addBiLink(map, nW_Exit, nW_Tele);
    addBiLink(map, nW_Exit, nW_JP);
    addBiLink(map, nW_Exit, nW_Gren);
    addBiLink(map, nW_JP, nW_Gren);
    addBiLink(map, nW_Land, nW_Exit);

    // East Floating Wing Links
    addBiLink(map, nE_Land, nE_Ammo);
    addBiLink(map, nE_Land, nE_Ion);
    addBiLink(map, nE_Ammo, nE_Exit);
    addBiLink(map, nE_Ammo, nE_JP);
    addBiLink(map, nE_Exit, nE_Tele);
    addBiLink(map, nE_Exit, nE_JP);
    addBiLink(map, nE_Exit, nE_Slam);
    addBiLink(map, nE_JP, nE_Slam);
    addBiLink(map, nE_Land, nE_Exit);

    // 9 Jump Pad Arcs
    addNavLink(map, nC_JP_NW, nN_W, true, false, false);
    addNavLink(map, nC_JP_NE, nN_E, true, false, false);
    addNavLink(map, nS_JP_OW, nOver_SW, true, false, false);
    addNavLink(map, nS_JP_OE, nOver_SE, true, false, false);
    addNavLink(map, nS_JP_Nova, nNova_Land, true, false, false);
    addNavLink(map, nC_JP_W, nW_Land, true, false, false);
    addNavLink(map, nW_JP, nC_W, true, false, false);
    addNavLink(map, nC_JP_E, nE_Land, true, false, false);
    addNavLink(map, nE_JP, nC_E, true, false, false);

    // 2 Cross-Void Teleporter Warps
    addNavLink(map, nW_Tele, nE_Exit, false, true, false);
    addNavLink(map, nE_Tele, nW_Exit, false, true, false);

    return map;
}

// ============================================================================
// MAP 3: CRYO-REACTOR LAB (Expanded 68m x 68m High-Speed Slide-Ramp Complex!)
// ============================================================================

ArenaMap buildCryoLabArena() {
    ArenaMap map;
    map.id = MapId::CryoLab;
    map.name = "CRYO-REACTOR LAB";
    map.openSky = false;
    map.voidKillY = -12.0f;
    map.ambientColor = {0.37f, 0.41f, 0.47f};
    map.fogColor = {0.06f, 0.11f, 0.16f};
    map.fogStart = 32.0f;
    map.fogEnd = 114.0f;
    map.mapMin = {-35.5f, -2.0f, -35.5f};
    map.mapMax = {35.5f, 17.0f, 35.5f};
    map.isCtfMap = false;
    map.redFlagPos = {0.0f, 0.0f, -29.5f};
    map.blueFlagPos = {0.0f, 0.0f, 29.5f};

    map.brushes.reserve(250);

    // ------------------------------------------------------------------------
    // 1. SLEEK SCI-FI ENCLOSURE (x ∈ [-34, 34], z ∈ [-34, 34], y ∈ [0, 15.5])
    // ------------------------------------------------------------------------
    addBrush(map, {-34.0f, -1.2f, -34.0f}, {34.0f, 0.0f, 34.0f},
             TexId::FloorTile, TexId::ConcreteDark, TexId::ConcreteDark,
             {0.94f, 0.98f, 1.0f}, 0.32f);

    const Vec3 wallCool = {0.88f, 0.95f, 1.0f};
    const Vec3 wallWarm = {0.94f, 0.94f, 0.98f};
    addBox(map, {-35.0f, -1.2f, -35.0f}, {35.0f, 16.3f, -34.0f}, TexId::ConcreteDark, wallCool, 0.26f);
    addBox(map, {-35.0f, -1.2f, 34.0f},  {35.0f, 16.3f, 35.0f},  TexId::ConcreteDark, wallWarm, 0.26f);
    addBox(map, {-35.0f, -1.2f, -34.0f}, {-34.0f, 16.3f, 34.0f}, TexId::CeilingPanel, wallCool, 0.26f);
    addBox(map, {34.0f, -1.2f, -34.0f},  {35.0f, 16.3f, 34.0f},  TexId::CeilingPanel, wallWarm, 0.26f);

    // Crisp neon wall racing-stripes (Cyan N/W, Orange S/E)
    addGlowTrim(map, {-33.0f, 2.2f, -34.00f}, {33.0f, 2.75f, -33.92f}, TexId::TrimCyan);
    addGlowTrim(map, {-33.0f, 8.6f, -34.00f}, {33.0f, 9.20f, -33.92f}, TexId::TrimCyan);
    addGlowTrim(map, {-34.00f, 2.2f, -33.0f}, {-33.92f, 2.75f, 33.0f}, TexId::TrimCyan);
    addGlowTrim(map, {-34.00f, 8.6f, -33.0f}, {-33.92f, 9.20f, 33.0f}, TexId::TrimCyan);

    addGlowTrim(map, {-33.0f, 2.2f, 33.92f}, {33.0f, 2.75f, 34.00f}, TexId::TrimOrange);
    addGlowTrim(map, {-33.0f, 8.6f, 33.92f}, {33.0f, 9.20f, 34.00f}, TexId::TrimOrange);
    addGlowTrim(map, {33.92f, 2.2f, -33.0f}, {34.00f, 2.75f, 33.0f}, TexId::TrimOrange);
    addGlowTrim(map, {33.92f, 8.6f, -33.0f}, {34.00f, 9.20f, 33.0f}, TexId::TrimOrange);

    // High Laboratory Ceiling (y = 15.5..16.3) + structural ribs + glowing skylight strips
    addBrush(map, {-35.0f, 15.5f, -35.0f}, {35.0f, 16.3f, 35.0f},
             TexId::ConcreteDark, TexId::ConcreteDark, TexId::CeilingPanel,
             {0.92f, 0.96f, 1.0f}, 0.24f);
    for (float pos : {-22.0f, 22.0f}) {
        addBox(map, {-34.0f, 14.6f, pos - 0.65f}, {34.0f, 15.5f, pos + 0.65f}, TexId::ConcreteDark, {0.86f, 0.92f, 0.98f}, 0.34f);
        addBox(map, {pos - 0.65f, 14.6f, -34.0f}, {pos + 0.65f, 15.5f, 34.0f}, TexId::ConcreteDark, {0.86f, 0.92f, 0.98f}, 0.34f);
    }
    addGlowTrim(map, {-17.0f, 15.42f, -17.5f}, {17.0f, 15.49f, -16.5f}, TexId::TrimCyan, {0.70f, 0.96f, 1.0f});
    addGlowTrim(map, {-17.0f, 15.42f, 16.5f},  {17.0f, 15.49f, 17.5f},  TexId::TrimCyan, {0.70f, 0.96f, 1.0f});
    addGlowTrim(map, {-17.5f, 15.42f, -16.5f}, {-16.5f, 15.49f, 16.5f}, TexId::TrimCyan, {0.70f, 0.96f, 1.0f});
    addGlowTrim(map, {16.5f, 15.42f, -16.5f},  {17.5f, 15.49f, 16.5f},  TexId::TrimCyan, {0.70f, 0.96f, 1.0f});

    // High-speed outer slide-ring floor guide strips
    addGlowTrim(map, {-13.0f, 0.01f, -13.25f}, {13.0f, 0.03f, -12.75f}, TexId::TrimCyan, {0.30f, 0.92f, 1.0f});
    addGlowTrim(map, {-13.0f, 0.01f, 12.75f},  {13.0f, 0.03f, 13.25f},  TexId::TrimCyan, {0.30f, 0.92f, 1.0f});
    addGlowTrim(map, {-13.25f, 0.01f, -12.75f}, {-12.75f, 0.03f, 12.75f}, TexId::TrimCyan, {0.30f, 0.92f, 1.0f});
    addGlowTrim(map, {12.75f, 0.01f, -12.75f},  {13.25f, 0.03f, 12.75f},  TexId::TrimCyan, {0.30f, 0.92f, 1.0f});

    // ------------------------------------------------------------------------
    // 2. COLOSSAL OCTAGONAL CRYO-TURBINE CORE (x, z ∈ [-5.0, 5.0])
    // ------------------------------------------------------------------------
    addBrush(map, {-5.0f, 0.0f, -2.4f}, {5.0f, 7.8f, 2.4f},
             TexId::CeilingPanel, TexId::ObsidianRune, TexId::ConcreteDark, {0.88f, 0.96f, 1.0f}, 0.36f);
    addBrush(map, {-2.4f, 0.0f, -5.0f}, {2.4f, 7.8f, 5.0f},
             TexId::CeilingPanel, TexId::ObsidianRune, TexId::ConcreteDark, {0.88f, 0.96f, 1.0f}, 0.36f);
    addBrush(map, {-3.9f, 0.0f, -3.9f}, {3.9f, 7.8f, 3.9f},
             TexId::CeilingPanel, TexId::MetalGrate, TexId::ConcreteDark, {0.85f, 0.94f, 1.0f}, 0.40f);

    // Vertical glowing Cryo-Plasma containment tubes on all 4 cardinal faces
    addGlowTrim(map, {-1.15f, 0.4f, -5.06f}, {1.15f, 7.4f, -4.96f}, TexId::TrimCyan, {0.35f, 0.96f, 1.0f});
    addGlowTrim(map, {-1.15f, 0.4f, 4.96f},  {1.15f, 7.4f, 5.06f},  TexId::TrimCyan, {0.35f, 0.96f, 1.0f});
    addGlowTrim(map, {-5.06f, 0.4f, -1.15f}, {-4.96f, 7.4f, 1.15f}, TexId::TrimCyan, {0.35f, 0.96f, 1.0f});
    addGlowTrim(map, {4.96f, 0.4f, -1.15f},  {5.06f, 7.4f, 1.15f},  TexId::TrimCyan, {0.35f, 0.96f, 1.0f});

    // Overhead Cryo-Condenser emitter (y = 13.0..15.5 -> 4.6m headroom above y=8.4 hub!)
    addBrush(map, {-3.4f, 13.0f, -3.4f}, {3.4f, 15.5f, 3.4f},
             TexId::CeilingPanel, TexId::ObsidianRune, TexId::TrimCyan, {0.88f, 0.96f, 1.0f}, 0.40f);
    addGlowTrim(map, {-2.9f, 12.92f, -2.9f}, {2.9f, 13.04f, 2.9f}, TexId::TrimCyan, {0.40f, 0.98f, 1.0f});

    // ------------------------------------------------------------------------
    // 3. CONTINUOUS 360-DEGREE UPPER CATWALK RING (y = 4.8, slab 4.2..4.8)
    // ------------------------------------------------------------------------
    addBrush(map, {-34.0f, 4.2f, -34.0f}, {34.0f, 4.8f, -24.0f},
             TexId::FloorTile, TexId::ConcreteDark, TexId::CeilingPanel, {0.92f, 0.97f, 1.0f}, 0.32f);
    addBrush(map, {-34.0f, 4.2f, 24.0f},  {34.0f, 4.8f, 34.0f},
             TexId::FloorTile, TexId::ConcreteDark, TexId::CeilingPanel, {0.94f, 0.96f, 0.98f}, 0.32f);
    addBrush(map, {-34.0f, 4.2f, -24.0f}, {-24.0f, 4.8f, 24.0f},
             TexId::FloorTile, TexId::ConcreteDark, TexId::CeilingPanel, {0.92f, 0.97f, 1.0f}, 0.32f);
    addBrush(map, {24.0f, 4.2f, -24.0f},  {34.0f, 4.8f, 24.0f},
             TexId::FloorTile, TexId::ConcreteDark, TexId::CeilingPanel, {0.94f, 0.96f, 0.98f}, 0.32f);

    addGlowTrim(map, {-24.0f, 4.30f, -24.06f}, {24.0f, 4.62f, -23.96f}, TexId::TrimCyan);
    addGlowTrim(map, {-24.0f, 4.30f, 23.96f},  {24.0f, 4.62f, 24.06f},  TexId::TrimOrange);
    addGlowTrim(map, {-24.06f, 4.30f, -24.0f}, {-23.96f, 4.62f, 24.0f}, TexId::TrimCyan);
    addGlowTrim(map, {23.96f, 4.30f, -24.0f},  {24.06f, 4.62f, 24.0f},  TexId::TrimOrange);

    // ------------------------------------------------------------------------
    // 4. 4 LONG SWEEPING SLIDE-RAMPS (rise = 0.30m <= 0.32m, depth = 1.20m >= 1.1m!)
    // ------------------------------------------------------------------------
    // North Speed-Ramp: x: -9.6 -> +9.6 (16 steps), z ∈ [-24.0, -19.5]
    addStairX(map, -9.6f, 9.6f, -24.0f, -19.5f, 0.0f, 4.8f, 16, true, 0.60f,
              TexId::MetalGrate, TexId::ConcreteDark, {0.92f, 0.98f, 1.0f});
    addBrush(map, {9.6f, 0.0f, -24.0f}, {15.5f, 4.8f, -19.5f},
             TexId::MetalGrate, TexId::ConcreteDark, TexId::CeilingPanel, {0.92f, 0.98f, 1.0f}, 0.4f);

    // East Speed-Ramp: z: -9.6 -> +9.6 (16 steps), x ∈ [19.5, 24.0]
    addStairZ(map, 19.5f, 24.0f, -9.6f, 9.6f, 0.0f, 4.8f, 16, true, 0.60f,
              TexId::MetalGrate, TexId::ConcreteDark, {0.94f, 0.96f, 1.0f});
    addBrush(map, {19.5f, 0.0f, 9.6f}, {24.0f, 4.8f, 15.5f},
             TexId::MetalGrate, TexId::ConcreteDark, TexId::CeilingPanel, {0.94f, 0.96f, 1.0f}, 0.4f);

    // South Speed-Ramp: x: +9.6 -> -9.6 (16 steps), z ∈ [19.5, 24.0]
    addStairX(map, 9.6f, -9.6f, 19.5f, 24.0f, 0.0f, 4.8f, 16, true, 0.60f,
              TexId::MetalGrate, TexId::ConcreteDark, {0.94f, 0.96f, 1.0f});
    addBrush(map, {-15.5f, 0.0f, 19.5f}, {-9.6f, 4.8f, 24.0f},
             TexId::MetalGrate, TexId::ConcreteDark, TexId::CeilingPanel, {0.94f, 0.96f, 1.0f}, 0.4f);

    // West Speed-Ramp: z: +9.6 -> -9.6 (16 steps), x ∈ [-24.0, -19.5]
    addStairZ(map, -24.0f, -19.5f, 9.6f, -9.6f, 0.0f, 4.8f, 16, true, 0.60f,
              TexId::MetalGrate, TexId::ConcreteDark, {0.92f, 0.98f, 1.0f});
    addBrush(map, {-24.0f, 0.0f, -15.5f}, {-19.5f, 4.8f, -9.6f},
             TexId::MetalGrate, TexId::ConcreteDark, TexId::CeilingPanel, {0.92f, 0.98f, 1.0f}, 0.4f);

    // ------------------------------------------------------------------------
    // 5. UPPER CROSS-BRIDGE (y = 8.4, slab 7.8..8.4) ABOVE CRYO-TURBINE!
    // ------------------------------------------------------------------------
    addBrush(map, {-5.6f, 7.8f, -5.6f}, {5.6f, 8.4f, 5.6f},
             TexId::MetalGrate, TexId::HazardStripe, TexId::CeilingPanel, {0.96f, 0.98f, 1.0f}, 0.40f);
    addBrush(map, {-2.6f, 7.8f, -24.0f}, {2.6f, 8.4f, -5.6f},
             TexId::MetalGrate, TexId::TrimCyan, TexId::CeilingPanel, {0.94f, 0.98f, 1.0f}, 0.40f);
    addBrush(map, {-2.6f, 7.8f, 5.6f},   {2.6f, 8.4f, 24.0f},
             TexId::MetalGrate, TexId::TrimOrange, TexId::CeilingPanel, {0.94f, 0.98f, 1.0f}, 0.40f);
    addBrush(map, {-24.0f, 7.8f, -2.6f}, {-5.6f, 8.4f, 2.6f},
             TexId::MetalGrate, TexId::TrimCyan, TexId::CeilingPanel, {0.94f, 0.98f, 1.0f}, 0.40f);
    addBrush(map, {5.6f, 7.8f, -2.6f},   {24.0f, 8.4f, 2.6f},
             TexId::MetalGrate, TexId::TrimOrange, TexId::CeilingPanel, {0.94f, 0.98f, 1.0f}, 0.40f);

    // ------------------------------------------------------------------------
    // 6. TACTICAL COVER PILLARS FOR BANK-SHOTS & SLIDE LANES
    // ------------------------------------------------------------------------
    // 4 cardinal inner slide-track cover monoliths
    addBrush(map, {-1.2f, 0.0f, -10.8f}, {1.2f, 3.4f, -9.4f},
             TexId::CeilingPanel, TexId::ObsidianRune, TexId::ConcreteDark, {0.90f, 0.96f, 1.0f}, 0.44f);
    addBrush(map, {-1.2f, 0.0f, 9.4f},   {1.2f, 3.4f, 10.8f},
             TexId::CeilingPanel, TexId::ObsidianRune, TexId::ConcreteDark, {0.90f, 0.96f, 1.0f}, 0.44f);
    addBrush(map, {-10.8f, 0.0f, -1.2f}, {-9.4f, 3.4f, 1.2f},
             TexId::CeilingPanel, TexId::ObsidianRune, TexId::ConcreteDark, {0.90f, 0.96f, 1.0f}, 0.44f);
    addBrush(map, {9.4f, 0.0f, -1.2f},   {10.8f, 3.4f, 1.2f},
             TexId::CeilingPanel, TexId::ObsidianRune, TexId::ConcreteDark, {0.90f, 0.96f, 1.0f}, 0.44f);

    // 4 lower perimeter support columns under Upper Catwalk Ring
    for (float sx : {-1.0f, 1.0f}) {
        for (float sz : {-1.0f, 1.0f}) {
            addBrush(map,
                     {sx * 25.0f - 0.80f, 0.0f, sz * 21.5f - 0.80f},
                     {sx * 25.0f + 0.80f, 4.2f, sz * 21.5f + 0.80f},
                     TexId::ConcreteDark, TexId::ObsidianRune, TexId::ConcreteDark,
                     {0.88f, 0.94f, 0.98f}, 0.40f);
        }
    }

    // 4 upper catwalk cover pillars
    for (float sx : {-1.0f, 1.0f}) {
        for (float sz : {-1.0f, 1.0f}) {
            addBrush(map,
                     {sx * 28.0f - 0.85f, 4.8f, sz * 11.5f - 0.85f},
                     {sx * 28.0f + 0.85f, 14.6f, sz * 11.5f + 0.85f},
                     TexId::ObsidianRune, TexId::ObsidianRune, TexId::ObsidianRune,
                     {0.88f, 0.94f, 1.0f}, 0.36f);
        }
    }

    // ------------------------------------------------------------------------
    // 7. 4 CORNER JUMP PADS -> UPPER CROSS-BRIDGE (y = 8.4)!
    // ------------------------------------------------------------------------
    // Apex = 8.4 + 2.8 = 11.2m -> head = 13.05m < ceiling beams (14.6m)!
    addVerifiedJumpPad(map, {-14.2f, 0.0f, -14.2f}, {0.0f, 8.4f, -13.5f}, 2.8f, {0.25f, 0.95f, 1.0f});
    addVerifiedJumpPad(map, {14.2f, 0.0f, -14.2f},  {13.5f, 8.4f, 0.0f},  2.8f, {1.0f, 0.65f, 0.22f});
    addVerifiedJumpPad(map, {14.2f, 0.0f, 14.2f},   {0.0f, 8.4f, 13.5f},  2.8f, {1.0f, 0.65f, 0.22f});
    addVerifiedJumpPad(map, {-14.2f, 0.0f, 14.2f},  {-13.5f, 8.4f, 0.0f}, 2.8f, {0.25f, 0.95f, 1.0f});

    // ------------------------------------------------------------------------
    // 8. TWIN TELEPORTERS (Opposite Lower Corners -> Upper Decks!)
    // ------------------------------------------------------------------------
    {
        Teleporter tNW;
        tNW.entryPos = {-30.5f, 0.0f, -29.0f};
        tNW.radius = 1.30f;
        tNW.exitPos = {29.0f, 4.8f, 28.5f};
        tNW.exitYaw = yawToward(tNW.exitPos.x, tNW.exitPos.z, 0.0f, 0.0f);
        tNW.color = {0.20f, 0.95f, 1.0f};
        addTeleporterArch(map, tNW.entryPos, tNW.exitPos, tNW.color, false);
        map.teleporters.push_back(tNW);

        Teleporter tSE;
        tSE.entryPos = {30.5f, 0.0f, 29.0f};
        tSE.radius = 1.30f;
        tSE.exitPos = {-29.0f, 4.8f, -28.5f};
        tSE.exitYaw = yawToward(tSE.exitPos.x, tSE.exitPos.z, 0.0f, 0.0f);
        tSE.color = {1.0f, 0.58f, 0.20f};
        addTeleporterArch(map, tSE.entryPos, tSE.exitPos, tSE.color, false);
        map.teleporters.push_back(tSE);
    }

    // ------------------------------------------------------------------------
    // 9. CLEAN, SPREAD-OUT V6 PICKUPS (All 11 Weapons + Grapple & Double-Jump!)
    // ------------------------------------------------------------------------
    // 11 Spread-Out Weapons (Shotgun, Desert Eagle & Rift Katana are ALL pickups!)
    addPickupItem(map, PickupType::WeaponShotgun,     {15.0f, 0.85f, 0.0f},   14.0f); // East Inner Slide-Track
    addPickupItem(map, PickupType::WeaponDesertEagle, {-15.0f, 0.85f, 0.0f},  14.0f); // West Inner Slide-Track
    addPickupItem(map, PickupType::WeaponSword,       {0.0f, 0.85f, 15.0f},   14.0f); // South Inner Slide-Track
    addPickupItem(map, PickupType::WeaponNova,        {0.0f, 9.30f, -2.5f},   28.0f); // Upper Cross-Bridge Hub!
    addPickupItem(map, PickupType::WeaponRailgun,     {0.0f, 5.65f, -29.0f},  14.0f); // North Upper Deck
    addPickupItem(map, PickupType::WeaponPlasma,      {29.0f, 5.65f, 0.0f},   14.0f); // East Upper Deck
    addPickupItem(map, PickupType::WeaponLightning,   {0.0f, 5.65f, 29.0f},   14.0f); // South Upper Deck
    addPickupItem(map, PickupType::WeaponFlak,        {-29.0f, 5.65f, 0.0f},  14.0f); // West Upper Deck
    addPickupItem(map, PickupType::WeaponRocket,      {-17.5f, 0.85f, -29.5f},14.0f); // NW Lower Perimeter Bay
    addPickupItem(map, PickupType::WeaponGrenade,     {17.5f, 0.85f, 29.5f},  14.0f); // SE Lower Perimeter Bay
    addPickupItem(map, PickupType::WeaponIonLance,    {20.5f, 9.25f, 0.0f},   14.0f); // East Cross-Bridge Tip

    // 3 Spread-Out Active Ability Pickups (Grapple + Double-Jump + Repulsor)
    addPickupItem(map, PickupType::ActiveGrapple,     {-20.5f, 9.25f, 0.0f},  22.0f); // West Cross-Bridge Tip
    addPickupItem(map, PickupType::ActiveDoubleJump,  {-29.5f, 0.85f, 17.5f}, 22.0f); // SW Lower Perimeter Bay
    addPickupItem(map, PickupType::ActiveRepulsor,    {29.5f, 0.85f, -17.5f}, 22.0f); // NE Lower Perimeter Bay

    // 7 Sparse Essential Sustains & Major Powerups
    addPickupItem(map, PickupType::QuadDamage,      {0.0f, 9.40f, 0.0f},    30.0f, true); // Cross-Bridge Surge!
    addPickupItem(map, PickupType::MegaHealth,      {29.5f, 0.85f, -29.5f}, 30.0f); // NE Lower Chamber
    addPickupItem(map, PickupType::MegaArmor,       {-29.5f, 0.85f, 29.5f}, 28.0f); // SW Lower Chamber
    addPickupItem(map, PickupType::HealthSmall,     {0.0f, 9.25f, -20.5f},  16.0f); // North Cross-Bridge Tip
    addPickupItem(map, PickupType::HealthSmall,     {0.0f, 9.25f, 20.5f},   16.0f); // South Cross-Bridge Tip
    addPickupItem(map, PickupType::AmmoPack,        {-8.0f, 0.85f, -8.0f},  14.0f); // Inner Slide-Ring NW
    addPickupItem(map, PickupType::AmmoPack,        {8.0f, 0.85f, 8.0f},    14.0f); // Inner Slide-Ring SE

    // ------------------------------------------------------------------------
    // 10. 12 UNOBSTRUCTED TEAM-TAGGED SPAWN POINTS
    // ------------------------------------------------------------------------
    auto addSpawn = [&](float x, float y, float z, int team) {
        map.spawns.push_back({{x, y, z}, yawToward(x, z, 0.0f, 0.0f), team});
    };

    // 6 Lower Track / Perimeter spawns
    addSpawn(-14.0f, 0.05f, -29.5f, 1);
    addSpawn(14.0f, 0.05f, 29.5f, 2);
    addSpawn(-29.5f, 0.05f, 15.0f, 2);
    addSpawn(29.5f, 0.05f, -15.0f, 1);
    addSpawn(-8.0f, 0.05f, 8.0f, 2);
    addSpawn(8.0f, 0.05f, -8.0f, 1);

    // 6 Upper Catwalk Ring spawns
    addSpawn(-16.0f, 4.85f, -29.5f, 1);
    addSpawn(16.0f, 4.85f, 29.5f, 2);
    addSpawn(-29.5f, 4.85f, 16.5f, 2);
    addSpawn(29.5f, 4.85f, -16.5f, 1);
    addSpawn(29.0f, 4.85f, -29.0f, 1);
    addSpawn(-29.0f, 4.85f, 29.0f, 2);

    // ------------------------------------------------------------------------
    // 11. STRONGLY CONNECTED 3D NAV GRAPH (57 nodes!)
    // ------------------------------------------------------------------------
    int nTrk_NW   = addNavNode(map, {-8.0f, 0.0f, -8.0f});    // AmmoPack
    int nTrk_NE   = addNavNode(map, {8.0f, 0.0f, -8.0f});
    int nTrk_SE   = addNavNode(map, {8.0f, 0.0f, 8.0f});      // AmmoPack
    int nTrk_SW   = addNavNode(map, {-8.0f, 0.0f, 8.0f});
    int nOut_N    = addNavNode(map, {0.0f, 0.0f, -14.8f});
    int nOut_E    = addNavNode(map, {14.8f, 0.0f, 0.0f});
    int nOut_S    = addNavNode(map, {0.0f, 0.0f, 14.8f});
    int nOut_W    = addNavNode(map, {-14.8f, 0.0f, 0.0f});

    // 4 Corner Jump Pads
    int nJP_NW    = addNavNode(map, {-14.2f, 0.10f, -14.2f});
    int nJP_NE    = addNavNode(map, {14.2f, 0.10f, -14.2f});
    int nJP_SE    = addNavNode(map, {14.2f, 0.10f, 14.2f});
    int nJP_SW    = addNavNode(map, {-14.2f, 0.10f, 14.2f});

    // Lower Perimeter Alcoves & Corners (under Upper Catwalk Ring)
    int nAlc_N    = addNavNode(map, {0.0f, 0.0f, -29.5f});    // WeaponRocket
    int nAlc_E    = addNavNode(map, {29.5f, 0.0f, 0.0f});     // ActiveRepulsor
    int nAlc_S    = addNavNode(map, {0.0f, 0.0f, 29.5f});     // WeaponGrenade
    int nAlc_W    = addNavNode(map, {-29.5f, 0.0f, 0.0f});    // ActiveShield
    int nMegaHP   = addNavNode(map, {29.5f, 0.0f, -29.5f});   // MegaHealth
    int nMegaAP   = addNavNode(map, {-29.5f, 0.0f, 29.5f});   // MegaArmor
    int nTele_NW  = addNavNode(map, {-30.5f, 0.0f, -29.0f});
    int nTele_SE  = addNavNode(map, {30.5f, 0.0f, 29.0f});
    int nPre_NW   = addNavNode(map, {-26.0f, 0.0f, -29.0f});
    int nPre_SE   = addNavNode(map, {26.0f, 0.0f, 29.0f});
    int nCor_NW   = addNavNode(map, {-29.5f, 0.0f, -18.5f});
    int nCor_SE   = addNavNode(map, {29.5f, 0.0f, 18.5f});
    int nBay_NW   = addNavNode(map, {-17.5f, 0.0f, -29.5f});
    int nBay_NE   = addNavNode(map, {29.5f, 0.0f, -17.5f});
    int nBay_SE   = addNavNode(map, {17.5f, 0.0f, 29.5f});
    int nBay_SW   = addNavNode(map, {-29.5f, 0.0f, 17.5f});

    // 4 Sweeping Speed-Ramps (Base -> Mid -> Top)
    int nRN_Base  = addNavNode(map, {-12.0f, 0.0f, -21.8f});
    int nRN_Mid   = addNavNode(map, {0.0f, 2.70f, -21.8f});
    int nRN_Top   = addNavNode(map, {12.5f, 4.8f, -21.8f});

    int nRE_Base  = addNavNode(map, {21.8f, 0.0f, -12.0f});
    int nRE_Mid   = addNavNode(map, {21.8f, 2.70f, 0.0f});
    int nRE_Top   = addNavNode(map, {21.8f, 4.8f, 12.5f});

    int nRS_Base  = addNavNode(map, {12.0f, 0.0f, 21.8f});
    int nRS_Mid   = addNavNode(map, {0.0f, 2.70f, 21.8f});
    int nRS_Top   = addNavNode(map, {-12.5f, 4.8f, 21.8f});

    int nRW_Base  = addNavNode(map, {-21.8f, 0.0f, 12.0f});
    int nRW_Mid   = addNavNode(map, {-21.8f, 2.70f, 0.0f});
    int nRW_Top   = addNavNode(map, {-21.8f, 4.8f, -12.5f});

    // Upper 360° Catwalk Ring (y = 4.8)
    int nUp_N     = addNavNode(map, {0.0f, 4.8f, -29.0f});    // WeaponRailgun
    int nUp_E     = addNavNode(map, {29.0f, 4.8f, 0.0f});     // WeaponPlasma
    int nUp_S     = addNavNode(map, {0.0f, 4.8f, 29.0f});     // WeaponLightning
    int nUp_W     = addNavNode(map, {-29.0f, 4.8f, 0.0f});    // WeaponFlak
    int nUp_NW    = addNavNode(map, {-29.0f, 4.8f, -28.5f});  // SE Teleporter exit
    int nUp_NE    = addNavNode(map, {29.0f, 4.8f, -29.0f});
    int nUp_SE    = addNavNode(map, {29.0f, 4.8f, 28.5f});    // NW Teleporter exit
    int nUp_SW    = addNavNode(map, {-29.0f, 4.8f, 29.0f});
    int nUp_WN    = addNavNode(map, {-25.5f, 4.8f, -17.0f});
    int nUp_WS    = addNavNode(map, {-25.5f, 4.8f, 17.0f});
    int nUp_EN    = addNavNode(map, {25.5f, 4.8f, -17.0f});
    int nUp_ES    = addNavNode(map, {25.5f, 4.8f, 17.0f});

    // Upper Cross-Bridge (y = 8.4)
    int nCB_Hub   = addNavNode(map, {0.0f, 8.4f, 0.0f});      // WeaponNova / QuadDamage
    int nCB_N     = addNavNode(map, {0.0f, 8.4f, -13.5f});    // NW JP landing
    int nCB_E     = addNavNode(map, {13.5f, 8.4f, 0.0f});     // NE JP landing
    int nCB_S     = addNavNode(map, {0.0f, 8.4f, 13.5f});     // SE JP landing
    int nCB_W     = addNavNode(map, {-13.5f, 8.4f, 0.0f});    // SW JP landing
    int nCB_TipN  = addNavNode(map, {0.0f, 8.4f, -20.5f});    // HealthSmall
    int nCB_TipE  = addNavNode(map, {20.5f, 8.4f, 0.0f});     // WeaponIonLance
    int nCB_TipS  = addNavNode(map, {0.0f, 8.4f, 20.5f});     // HealthSmall
    int nCB_TipW  = addNavNode(map, {-20.5f, 8.4f, 0.0f});    // ActiveChrono

    // Inner Slide Track Links
    addBiLink(map, nTrk_NW, nOut_N);
    addBiLink(map, nOut_N, nTrk_NE);
    addBiLink(map, nTrk_NE, nOut_E);
    addBiLink(map, nOut_E, nTrk_SE);
    addBiLink(map, nTrk_SE, nOut_S);
    addBiLink(map, nOut_S, nTrk_SW);
    addBiLink(map, nTrk_SW, nOut_W);
    addBiLink(map, nOut_W, nTrk_NW);

    addBiLink(map, nTrk_NW, nJP_NW);
    addBiLink(map, nOut_N, nJP_NW);
    addBiLink(map, nOut_W, nJP_NW);
    addBiLink(map, nTrk_NE, nJP_NE);
    addBiLink(map, nOut_N, nJP_NE);
    addBiLink(map, nOut_E, nJP_NE);
    addBiLink(map, nTrk_SE, nJP_SE);
    addBiLink(map, nOut_E, nJP_SE);
    addBiLink(map, nOut_S, nJP_SE);
    addBiLink(map, nTrk_SW, nJP_SW);
    addBiLink(map, nOut_S, nJP_SW);
    addBiLink(map, nOut_W, nJP_SW);

    // Jump Pads -> Ramp Bases & Perimeter Bays
    addBiLink(map, nJP_NW, nRN_Base);
    addBiLink(map, nJP_NE, nRE_Base);
    addBiLink(map, nJP_SE, nRS_Base);
    addBiLink(map, nJP_SW, nRW_Base);
    addBiLink(map, nRN_Base, nBay_NW);
    addBiLink(map, nRE_Base, nBay_NE);
    addBiLink(map, nRS_Base, nBay_SE);
    addBiLink(map, nRW_Base, nBay_SW);

    // Lower Perimeter 360° Ring
    addBiLink(map, nTele_NW, nPre_NW);
    addBiLink(map, nPre_NW, nBay_NW);
    addBiLink(map, nPre_NW, nCor_NW);
    addBiLink(map, nCor_NW, nAlc_W);
    addBiLink(map, nBay_NW, nAlc_N);
    addBiLink(map, nAlc_N, nMegaHP);
    addBiLink(map, nMegaHP, nBay_NE);
    addBiLink(map, nBay_NE, nAlc_E);
    addBiLink(map, nAlc_E, nCor_SE);
    addBiLink(map, nCor_SE, nPre_SE);
    addBiLink(map, nPre_SE, nTele_SE);
    addBiLink(map, nPre_SE, nBay_SE);
    addBiLink(map, nBay_SE, nAlc_S);
    addBiLink(map, nAlc_S, nMegaAP);
    addBiLink(map, nMegaAP, nBay_SW);
    addBiLink(map, nBay_SW, nAlc_W);

    // Sweeping Slide-Ramp Climbs
    addBiLink(map, nRN_Base, nRN_Mid);
    addBiLink(map, nRN_Mid, nRN_Top);
    addBiLink(map, nRN_Top, nUp_N);
    addBiLink(map, nRN_Top, nUp_NE);

    addBiLink(map, nRE_Base, nRE_Mid);
    addBiLink(map, nRE_Mid, nRE_Top);
    addBiLink(map, nRE_Top, nUp_E);
    addBiLink(map, nRE_Top, nUp_SE);

    addBiLink(map, nRS_Base, nRS_Mid);
    addBiLink(map, nRS_Mid, nRS_Top);
    addBiLink(map, nRS_Top, nUp_S);
    addBiLink(map, nRS_Top, nUp_SW);

    addBiLink(map, nRW_Base, nRW_Mid);
    addBiLink(map, nRW_Mid, nRW_Top);
    addBiLink(map, nRW_Top, nUp_W);
    addBiLink(map, nRW_Top, nUp_NW);

    // Upper 360° Catwalk Ring (routed cleanly inside upper pillars at x=±28, z=±11.5)
    addBiLink(map, nUp_NW, nUp_N);
    addBiLink(map, nUp_N, nUp_NE);
    addBiLink(map, nUp_NE, nUp_EN);
    addBiLink(map, nUp_EN, nUp_E);
    addBiLink(map, nUp_E, nUp_ES);
    addBiLink(map, nUp_ES, nUp_SE);
    addBiLink(map, nUp_SE, nUp_S);
    addBiLink(map, nUp_S, nUp_SW);
    addBiLink(map, nUp_SW, nUp_WS);
    addBiLink(map, nUp_WS, nUp_W);
    addBiLink(map, nUp_W, nUp_WN);
    addBiLink(map, nUp_WN, nUp_NW);
    addBiLink(map, nRW_Top, nUp_WN);
    addBiLink(map, nRE_Top, nUp_ES);

    // Upper Cross-Bridge Links
    addBiLink(map, nCB_Hub, nCB_N);
    addBiLink(map, nCB_Hub, nCB_E);
    addBiLink(map, nCB_Hub, nCB_S);
    addBiLink(map, nCB_Hub, nCB_W);
    addBiLink(map, nCB_N, nCB_TipN);
    addBiLink(map, nCB_E, nCB_TipE);
    addBiLink(map, nCB_S, nCB_TipS);
    addBiLink(map, nCB_W, nCB_TipW);

    // Jump Pad Arcs -> Cross-Bridge Arms
    addNavLink(map, nJP_NW, nCB_N, true, false, false);
    addNavLink(map, nJP_NE, nCB_E, true, false, false);
    addNavLink(map, nJP_SE, nCB_S, true, false, false);
    addNavLink(map, nJP_SW, nCB_W, true, false, false);

    // Teleporter Warps
    addNavLink(map, nTele_NW, nUp_SE, false, true, false);
    addNavLink(map, nTele_SE, nUp_NW, false, true, false);

    // Tactical Drop-Downs
    addNavLink(map, nCB_TipN, nUp_N, false, false, false, 0.85f);
    addNavLink(map, nCB_TipE, nUp_E, false, false, false, 0.85f);
    addNavLink(map, nCB_TipS, nUp_S, false, false, false, 0.85f);
    addNavLink(map, nCB_TipW, nUp_W, false, false, false, 0.85f);
    addNavLink(map, nRN_Top, nJP_NE, false, false, false, 0.90f);
    addNavLink(map, nRE_Top, nJP_SE, false, false, false, 0.90f);
    addNavLink(map, nRS_Top, nJP_SW, false, false, false, 0.90f);
    addNavLink(map, nRW_Top, nJP_NW, false, false, false, 0.90f);

    return map;
}

// ============================================================================
// MAP 4: OBSIDIAN TEMPLE (70m x 70m Gothic Stepped Ziggurat & Catacombs!)
// ============================================================================

ArenaMap buildObsidianTempleArena() {
    ArenaMap map;
    map.id = MapId::ObsidianTemple;
    map.name = "OBSIDIAN TEMPLE";
    map.openSky = true;
    map.voidKillY = -14.0f;
    map.skyHorizonColor = {0.36f, 0.14f, 0.08f};
    map.skyZenithColor = {0.09f, 0.03f, 0.05f};
    map.ambientColor = {0.36f, 0.31f, 0.28f};
    map.fogColor = {0.14f, 0.06f, 0.05f};
    map.fogStart = 36.0f;
    map.fogEnd = 128.0f;
    map.mapMin = {-36.5f, -3.0f, -36.5f};
    map.mapMax = {36.5f, 22.0f, 36.5f};
    map.isCtfMap = false;
    map.redFlagPos = {0.0f, 0.0f, -24.0f};
    map.blueFlagPos = {0.0f, 0.0f, 24.0f};

    map.brushes.reserve(260);

    const Vec3 stoneWarm  = {0.96f, 0.88f, 0.80f};
    const Vec3 stoneDark  = {0.84f, 0.76f, 0.72f};
    const Vec3 runeAccent = {1.00f, 0.78f, 0.45f};

    // ------------------------------------------------------------------------
    // 1. WALLED GOTHIC COURTYARD PERIMETER (x, z ∈ [-35, 35], Open Blood-Sky)
    // ------------------------------------------------------------------------
    // Courtyard & Catacomb continuous stone floor (y = 0.0)
    addBrush(map, {-35.0f, -1.6f, -35.0f}, {35.0f, 0.0f, 35.0f},
             TexId::FloorTile, TexId::ObsidianRune, TexId::ConcreteDark, stoneWarm, 0.30f);

    // Towering outer obsidian temple rampart walls (y = 0..13.5)
    addBox(map, {-36.2f, -1.6f, -36.2f}, {36.2f, 13.5f, -35.0f}, TexId::ObsidianRune, stoneDark, 0.24f);
    addBox(map, {-36.2f, -1.6f, 35.0f},  {36.2f, 13.5f, 36.2f},  TexId::ObsidianRune, stoneDark, 0.24f);
    addBox(map, {-36.2f, -1.6f, -35.0f}, {-35.0f, 13.5f, 35.0f}, TexId::ObsidianRune, stoneDark, 0.24f);
    addBox(map, {35.0f, -1.6f, -35.0f},  {36.2f, 13.5f, 35.0f},  TexId::ObsidianRune, stoneDark, 0.24f);

    // Crenellated gothic battlements along outer wall crest
    for (float c = -26.0f; c <= 26.0f; c += 6.5f) {
        addBox(map, {c - 1.6f, 13.5f, -36.2f}, {c + 1.6f, 15.2f, -34.8f}, TexId::ObsidianRune, stoneWarm, 0.35f);
        addBox(map, {c - 1.6f, 13.5f, 34.8f},  {c + 1.6f, 15.2f, 36.2f},  TexId::ObsidianRune, stoneWarm, 0.35f);
        addBox(map, {-36.2f, 13.5f, c - 1.6f}, {-34.8f, 15.2f, c + 1.6f}, TexId::ObsidianRune, stoneWarm, 0.35f);
        addBox(map, {34.8f, 13.5f, c - 1.6f},  {36.2f, 15.2f, c + 1.6f},  TexId::ObsidianRune, stoneWarm, 0.35f);
    }

    // Glowing runic magma friezes along the upper temple walls
    addGlowTrim(map, {-27.0f, 10.6f, -35.00f}, {27.0f, 11.25f, -34.90f}, TexId::TrimOrange, runeAccent);
    addGlowTrim(map, {-27.0f, 10.6f, 34.90f},  {27.0f, 11.25f, 35.00f},  TexId::TrimOrange, runeAccent);
    addGlowTrim(map, {-35.00f, 10.6f, -27.0f}, {-34.90f, 11.25f, 27.0f}, TexId::TrimOrange, runeAccent);
    addGlowTrim(map, {34.90f, 10.6f, -27.0f},  {35.00f, 11.25f, 27.0f},  TexId::TrimOrange, runeAccent);

    // ------------------------------------------------------------------------
    // 2. 3-TIER CENTRAL STEPPED ZIGGURAT PYRAMID (y = 0.0 -> 3.0 -> 6.0)
    // ------------------------------------------------------------------------
    // Tier 1 Base & Terrace Promenade (x, z ∈ [-14.0, 14.0], y = 0.0..3.0)
    addBrush(map, {-14.0f, 0.0f, -14.0f}, {14.0f, 3.0f, 14.0f},
             TexId::FloorTile, TexId::ObsidianRune, TexId::ConcreteDark, stoneWarm, 0.32f);
    addGlowTrim(map, {-14.08f, 2.55f, -14.08f}, {14.08f, 2.88f, -13.98f}, TexId::TrimOrange, runeAccent);
    addGlowTrim(map, {-14.08f, 2.55f, 13.98f},  {14.08f, 2.88f, 14.08f},  TexId::TrimOrange, runeAccent);
    addGlowTrim(map, {-14.08f, 2.55f, -14.0f},  {-13.98f, 2.88f, 14.0f},  TexId::TrimOrange, runeAccent);
    addGlowTrim(map, {13.98f, 2.55f, -14.0f},   {14.08f, 2.88f, 14.0f},   TexId::TrimOrange, runeAccent);

    // 4 Grand Lower Staircases (y = 0.0 -> 3.0, width 6.4m, run 6.0m, 10 steps: rise 0.30m, depth 0.60m!)
    addStairZ(map, -3.2f, 3.2f, -20.0f, -14.0f, 0.0f, 3.0f, 10, true, 0.5f, TexId::FloorTile, TexId::ObsidianRune, stoneWarm);
    addStairZ(map, -3.2f, 3.2f, 20.0f,  14.0f,  0.0f, 3.0f, 10, true, 0.5f, TexId::FloorTile, TexId::ObsidianRune, stoneWarm);
    addStairX(map, -20.0f, -14.0f, -3.2f, 3.2f, 0.0f, 3.0f, 10, true, 0.5f, TexId::FloorTile, TexId::ObsidianRune, stoneWarm);
    addStairX(map, 20.0f,  14.0f,  -3.2f, 3.2f, 0.0f, 3.0f, 10, true, 0.5f, TexId::FloorTile, TexId::ObsidianRune, stoneWarm);

    // Tier 2 Sacred Altar Core (x, z ∈ [-6.0, 6.0], y = 3.0..6.0)
    addBrush(map, {-6.0f, 3.0f, -6.0f}, {6.0f, 6.0f, 6.0f},
             TexId::MetalGrate, TexId::ObsidianRune, TexId::ConcreteDark, {0.98f, 0.90f, 0.82f}, 0.36f);
    addGlowTrim(map, {-6.08f, 5.55f, -6.08f}, {6.08f, 5.88f, -5.98f}, TexId::MagmaGlow, {1.0f, 0.55f, 0.20f});
    addGlowTrim(map, {-6.08f, 5.55f, 5.98f},  {6.08f, 5.88f, 6.08f},  TexId::MagmaGlow, {1.0f, 0.55f, 0.20f});

    // Twin Grand Upper Staircases on North & South (y = 3.0 -> 6.0, width 5.2m, run 5.5m, 10 steps: rise 0.30m)
    addStairZ(map, -2.6f, 2.6f, -11.5f, -6.0f, 3.0f, 6.0f, 10, true, 0.5f, TexId::FloorTile, TexId::ObsidianRune, stoneWarm);
    addStairZ(map, -2.6f, 2.6f, 11.5f,  6.0f,  3.0f, 6.0f, 10, true, 0.5f, TexId::FloorTile, TexId::ObsidianRune, stoneWarm);

    // 4 Gothic Altar Corner Obelisks (y = 6.0..11.2) + glowing ritual magma ring on Altar Top
    for (float sx : {-1.0f, 1.0f}) {
        for (float sz : {-1.0f, 1.0f}) {
            addBrush(map,
                     {sx * 5.25f - 0.65f, 6.0f, sz * 5.25f - 0.65f},
                     {sx * 5.25f + 0.65f, 11.2f, sz * 5.25f + 0.65f},
                     TexId::ObsidianRune, TexId::ObsidianRune, TexId::ObsidianRune, stoneDark, 0.42f);
            addGlowTrim(map,
                        {sx * 5.25f - 0.50f, 11.2f, sz * 5.25f - 0.50f},
                        {sx * 5.25f + 0.50f, 11.65f, sz * 5.25f + 0.50f},
                        TexId::MagmaGlow, {1.0f, 0.50f, 0.16f});
        }
    }
    addGlowTrim(map, {-1.6f, 6.01f, -1.6f}, {1.6f, 6.05f, 1.6f}, TexId::MagmaGlow, {1.0f, 0.42f, 0.15f});

    // ------------------------------------------------------------------------
    // 3. UPPER STONE AQUEDUCT RING (y = 6.0, slab 5.2..6.0) & CATACOMB TUNNELS
    // ------------------------------------------------------------------------
    // Continuous 360° Stone Aqueduct Ring (x, z ∈ [±28.5, ±35.0], y = 5.2..6.0)
    // Beneath y = 5.2 are the vaulted Subterranean Catacomb Tunnels!
    addBrush(map, {-35.0f, 5.2f, -35.0f}, {35.0f, 6.0f, -28.5f},
             TexId::FloorTile, TexId::ObsidianRune, TexId::CeilingPanel, stoneWarm, 0.32f);
    addBrush(map, {-35.0f, 5.2f, 28.5f},  {35.0f, 6.0f, 35.0f},
             TexId::FloorTile, TexId::ObsidianRune, TexId::CeilingPanel, stoneWarm, 0.32f);
    addBrush(map, {-35.0f, 5.2f, -28.5f}, {-28.5f, 6.0f, 28.5f},
             TexId::FloorTile, TexId::ObsidianRune, TexId::CeilingPanel, stoneWarm, 0.32f);
    addBrush(map, {28.5f, 5.2f, -28.5f},  {35.0f, 6.0f, 28.5f},
             TexId::FloorTile, TexId::ObsidianRune, TexId::CeilingPanel, stoneWarm, 0.32f);

    // Glowing aqueduct rim strips
    addGlowTrim(map, {-28.5f, 5.35f, -28.56f}, {28.5f, 5.75f, -28.46f}, TexId::TrimOrange, runeAccent);
    addGlowTrim(map, {-28.5f, 5.35f, 28.46f},  {28.5f, 5.75f, 28.56f},  TexId::TrimOrange, runeAccent);
    addGlowTrim(map, {-28.56f, 5.35f, -28.5f}, {-28.46f, 5.75f, 28.5f}, TexId::TrimOrange, runeAccent);
    addGlowTrim(map, {28.46f, 5.35f, -28.5f},  {28.56f, 5.75f, 28.5f},  TexId::TrimOrange, runeAccent);

    // East & West High Stone Aqueduct Bridges connecting Aqueducts directly to Altar Top (y = 6.0, slab 5.4..6.0)
    // Leaves 2.4m clean headroom above Tier 1 deck (y = 3.0) and lower E/W stairs!
    addBrush(map, {-28.5f, 5.4f, -2.4f}, {-6.0f, 6.0f, 2.4f},
             TexId::FloorTile, TexId::ObsidianRune, TexId::CeilingPanel, stoneWarm, 0.36f);
    addBrush(map, {6.0f, 5.4f, -2.4f},   {28.5f, 6.0f, 2.4f},
             TexId::FloorTile, TexId::ObsidianRune, TexId::CeilingPanel, stoneWarm, 0.36f);
    addGlowTrim(map, {-28.0f, 5.52f, -2.46f}, {-6.2f, 5.82f, -2.38f}, TexId::TrimOrange, runeAccent);
    addGlowTrim(map, {-28.0f, 5.52f, 2.38f},  {-6.2f, 5.82f, 2.46f},  TexId::TrimOrange, runeAccent);
    addGlowTrim(map, {6.2f, 5.52f, -2.46f},   {28.0f, 5.82f, -2.38f}, TexId::TrimOrange, runeAccent);
    addGlowTrim(map, {6.2f, 5.52f, 2.38f},    {28.0f, 5.82f, 2.46f},  TexId::TrimOrange, runeAccent);

    // 4 Tall Obsidian Monolith Corner Towers (soaring spires rising at outer corners to y = 17.5!)
    for (float sx : {-1.0f, 1.0f}) {
        for (float sz : {-1.0f, 1.0f}) {
            // Outer corner monolith spire (clear of the 31.0, 31.0 weapon platform!)
            float x0 = (sx < 0) ? -35.0f : 33.2f;
            float x1 = (sx < 0) ? -33.2f : 35.0f;
            float z0 = (sz < 0) ? -35.0f : 33.2f;
            float z1 = (sz < 0) ? -33.2f : 35.0f;
            addBrush(map, {x0, 6.0f, z0}, {x1, 17.5f, z1},
                     TexId::ObsidianRune, TexId::ObsidianRune, TexId::ObsidianRune, stoneDark, 0.34f);
            // Blazing rooftop magma brazier beacon
            addGlowTrim(map, {x0 + 0.25f, 17.5f, z0 + 0.25f}, {x1 - 0.25f, 18.4f, z1 - 0.25f},
                        TexId::MagmaGlow, {1.0f, 0.45f, 0.14f});
            // Inner corner tower arch pier (y = 0.0..12.0, framing the corner tower overlook)
            float px = sx * 27.5f;
            float pz = sz * 27.5f;
            addBrush(map, {px - 1.0f, 0.0f, pz - 1.0f}, {px + 1.0f, 12.2f, pz + 1.0f},
                     TexId::ObsidianRune, TexId::ObsidianRune, TexId::ObsidianRune, stoneDark, 0.36f);
            addGlowTrim(map, {px - 0.55f, 12.2f, pz - 0.55f}, {px + 0.55f, 12.8f, pz + 0.55f},
                        TexId::MagmaGlow, {1.0f, 0.48f, 0.16f});
        }
    }

    // Catacomb Colonnade Piers along inner rim (wide open archways between piers!)
    for (float c : {-10.0f, 10.0f}) {
        addBox(map, {c - 0.9f, 0.0f, -29.4f}, {c + 0.9f, 5.2f, -27.6f}, TexId::ObsidianRune, stoneDark, 0.40f);
        addBox(map, {c - 0.9f, 0.0f, 27.6f},  {c + 0.9f, 5.2f, 29.4f},  TexId::ObsidianRune, stoneDark, 0.40f);
        addBox(map, {-29.4f, 0.0f, c - 0.9f}, {-27.6f, 5.2f, c + 0.9f}, TexId::ObsidianRune, stoneDark, 0.40f);
        addBox(map, {27.6f, 0.0f, c - 0.9f},  {29.4f, 5.2f, c + 0.9f},  TexId::ObsidianRune, stoneDark, 0.40f);
    }

    // Glowing Catacomb Wall Magma Braziers along the subterranean perimeter
    for (float b : {-18.0f, 18.0f}) {
        addGlowTrim(map, {b - 1.8f, 0.6f, -35.00f}, {b + 1.8f, 3.0f, -34.86f}, TexId::MagmaGlow, {1.0f, 0.52f, 0.18f});
        addGlowTrim(map, {b - 1.8f, 0.6f, 34.86f},  {b + 1.8f, 3.0f, 35.00f},  TexId::MagmaGlow, {1.0f, 0.52f, 0.18f});
        addGlowTrim(map, {-35.00f, 0.6f, b - 1.8f}, {-34.86f, 3.0f, b + 1.8f}, TexId::MagmaGlow, {1.0f, 0.52f, 0.18f});
        addGlowTrim(map, {34.86f, 0.6f, b - 1.8f},  {35.00f, 3.0f, b + 1.8f},  TexId::MagmaGlow, {1.0f, 0.52f, 0.18f});
    }

    // Courtyard standing gothic cover obelisks (4 diagonal tactical pillars, clear of jump pads!)
    for (float sx : {-1.0f, 1.0f}) {
        for (float sz : {-1.0f, 1.0f}) {
            float ox = sx * 17.5f;
            float oz = sz * 17.5f;
            addBrush(map, {ox - 0.9f, 0.0f, oz - 0.9f}, {ox + 0.9f, 4.2f, oz + 0.9f},
                     TexId::ObsidianRune, TexId::ObsidianRune, TexId::ObsidianRune, stoneDark, 0.42f);
            addGlowTrim(map, {ox - 0.55f, 4.2f, oz - 0.55f}, {ox + 0.55f, 4.65f, oz + 0.55f},
                        TexId::MagmaGlow, {1.0f, 0.48f, 0.16f});
        }
    }

    // ------------------------------------------------------------------------
    // 4. 4 COURTYARD JUMP PADS -> UPPER AQUEDUCTS (y = 6.0)
    // ------------------------------------------------------------------------
    addVerifiedJumpPad(map, {-22.0f, 0.0f, -22.0f}, {-16.5f, 6.0f, -31.5f}, 3.2f, {1.0f, 0.58f, 0.18f});
    addVerifiedJumpPad(map, {22.0f, 0.0f, -22.0f},  {31.5f, 6.0f, -16.5f},  3.2f, {1.0f, 0.58f, 0.18f});
    addVerifiedJumpPad(map, {22.0f, 0.0f, 22.0f},   {16.5f, 6.0f, 31.5f},   3.2f, {1.0f, 0.42f, 0.22f});
    addVerifiedJumpPad(map, {-22.0f, 0.0f, 22.0f},  {-31.5f, 6.0f, 16.5f},  3.2f, {1.0f, 0.42f, 0.22f});

    // ------------------------------------------------------------------------
    // 5. TWIN RUNIC TELEPORTERS (Catacombs -> Opposite Upper Aqueducts!)
    // ------------------------------------------------------------------------
    {
        Teleporter tNorth;
        tNorth.entryPos = {0.0f, 0.0f, -32.0f};
        tNorth.radius = 1.30f;
        tNorth.exitPos = {0.0f, 6.0f, 31.5f};
        tNorth.exitYaw = yawToward(tNorth.exitPos.x, tNorth.exitPos.z, 0.0f, 0.0f);
        tNorth.color = {1.0f, 0.45f, 0.16f};
        addTeleporterArch(map, tNorth.entryPos, tNorth.exitPos, tNorth.color, true);
        map.teleporters.push_back(tNorth);

        Teleporter tSouth;
        tSouth.entryPos = {0.0f, 0.0f, 32.0f};
        tSouth.radius = 1.30f;
        tSouth.exitPos = {0.0f, 6.0f, -31.5f};
        tSouth.exitYaw = yawToward(tSouth.exitPos.x, tSouth.exitPos.z, 0.0f, 0.0f);
        tSouth.color = {0.88f, 0.24f, 1.0f};
        addTeleporterArch(map, tSouth.entryPos, tSouth.exitPos, tSouth.color, true);
        map.teleporters.push_back(tSouth);
    }

    // ------------------------------------------------------------------------
    // 6. CLEAN, SPREAD-OUT V6 PICKUPS (All 11 Weapons + Grapple & Double-Jump!)
    // ------------------------------------------------------------------------
    // 11 Spread-Out Weapons (Shotgun, Desert Eagle & Rift Katana are ALL pickups!)
    addPickupItem(map, PickupType::WeaponShotgun,     {-17.5f, 6.85f, 0.0f},  14.0f); // West High Stone Aqueduct Bridge
    addPickupItem(map, PickupType::WeaponDesertEagle, {17.5f, 6.85f, 0.0f},   14.0f); // East High Stone Aqueduct Bridge
    addPickupItem(map, PickupType::WeaponSword,       {0.0f, 6.85f, 3.0f},    14.0f); // Central Ziggurat Altar South
    addPickupItem(map, PickupType::WeaponNova,        {0.0f, 6.90f, -2.8f},   28.0f); // Central Ziggurat Altar North!
    addPickupItem(map, PickupType::WeaponRailgun,     {-31.0f, 6.85f, -31.0f},14.0f); // NW Monolith Tower Deck
    addPickupItem(map, PickupType::WeaponIonLance,    {31.0f, 6.85f, 31.0f},  14.0f); // SE Monolith Tower Deck
    addPickupItem(map, PickupType::WeaponRocket,      {31.0f, 6.85f, -31.0f}, 14.0f); // NE Monolith Tower Deck
    addPickupItem(map, PickupType::WeaponLightning,   {-31.0f, 6.85f, 31.0f}, 14.0f); // SW Monolith Tower Deck
    addPickupItem(map, PickupType::WeaponPlasma,      {-10.5f, 3.85f, 10.5f}, 14.0f); // Ziggurat Tier 1 SW Terrace
    addPickupItem(map, PickupType::WeaponFlak,        {10.5f, 3.85f, -10.5f}, 14.0f); // Ziggurat Tier 1 NE Terrace
    addPickupItem(map, PickupType::WeaponGrenade,     {-31.5f, 0.85f, 0.0f},  14.0f); // West Catacomb Brazier Alcove

    // 3 Spread-Out Active Ability Pickups (Grapple + Double-Jump + GravSlam)
    addPickupItem(map, PickupType::ActiveGravSlam,    {31.5f, 0.85f, 0.0f},   22.0f); // East Catacomb Brazier Alcove
    addPickupItem(map, PickupType::ActiveGrapple,     {-10.5f, 3.85f, -10.5f},22.0f); // Ziggurat Tier 1 NW Terrace
    addPickupItem(map, PickupType::ActiveDoubleJump,  {10.5f, 3.85f, 10.5f},  22.0f); // Ziggurat Tier 1 SE Terrace

    // 7 Sparse Essential Sustains & Major Powerups
    addPickupItem(map, PickupType::QuadDamage,      {0.0f, 7.00f, 0.0f},    30.0f, true); // Ziggurat Altar Center
    addPickupItem(map, PickupType::MegaHealth,      {-31.5f, 0.85f, -31.5f},30.0f); // NW Catacomb Vault
    addPickupItem(map, PickupType::MegaArmor,       {31.5f, 0.85f, 31.5f},  28.0f); // SE Catacomb Vault
    addPickupItem(map, PickupType::HealthSmall,     {-10.0f, 6.85f, -31.5f},16.0f); // North Aqueduct Overlook
    addPickupItem(map, PickupType::HealthSmall,     {10.0f, 6.85f, 31.5f},  16.0f); // South Aqueduct Overlook
    addPickupItem(map, PickupType::AmmoPack,        {-22.5f, 0.85f, 0.0f},  14.0f); // West Courtyard
    addPickupItem(map, PickupType::AmmoPack,        {22.5f, 0.85f, 0.0f},   14.0f); // East Courtyard

    // ------------------------------------------------------------------------
    // 7. 12 UNOBSTRUCTED TEMPLE TEAM-TAGGED SPAWN POINTS
    // ------------------------------------------------------------------------
    auto addSpawn = [&](float x, float y, float z, int team) {
        map.spawns.push_back({{x, y, z}, yawToward(x, z, 0.0f, 0.0f), team});
    };

    // 6 Ground Courtyard / Catacomb spawns
    addSpawn(31.5f, 0.05f, -31.5f, 1);  // NE Catacomb Corner (RED)
    addSpawn(-31.5f, 0.05f, 31.5f, 2);  // SW Catacomb Corner (BLUE)
    addSpawn(-14.0f, 0.05f, -24.0f, 1); // NW Courtyard (RED)
    addSpawn(14.0f, 0.05f, 24.0f, 2);   // SE Courtyard (BLUE)
    addSpawn(14.0f, 0.05f, -24.0f, 1);  // NE Courtyard (RED)
    addSpawn(-14.0f, 0.05f, 24.0f, 2);  // SW Courtyard (BLUE)

    // 6 Elevated Ziggurat & Aqueduct spawns
    addSpawn(-10.5f, 3.05f, 0.0f, 1);   // Tier 1 West Terrace (RED)
    addSpawn(10.5f, 3.05f, 0.0f, 2);    // Tier 1 East Terrace (BLUE)
    addSpawn(12.0f, 6.05f, -31.5f, 1);  // North Aqueduct E (RED)
    addSpawn(-12.0f, 6.05f, 31.5f, 2);  // South Aqueduct W (BLUE)
    addSpawn(-31.5f, 6.05f, -12.0f, 1); // West Aqueduct N (RED)
    addSpawn(31.5f, 6.05f, 12.0f, 2);   // East Aqueduct S (BLUE)

    // ------------------------------------------------------------------------
    // 8. STRONGLY CONNECTED 3D TEMPLE NAV GRAPH (68 nodes!)
    // ------------------------------------------------------------------------
    // Courtyard Ground Ring (y = 0.0)
    int nC_N      = addNavNode(map, {0.0f, 0.0f, -23.0f});
    int nC_S      = addNavNode(map, {0.0f, 0.0f, 23.0f});
    int nC_W      = addNavNode(map, {-22.5f, 0.0f, 0.0f});    // AmmoPack
    int nC_E      = addNavNode(map, {22.5f, 0.0f, 0.0f});     // AmmoPack
    int nC_NW_N   = addNavNode(map, {-14.0f, 0.0f, -23.5f});
    int nC_NE_N   = addNavNode(map, {14.0f, 0.0f, -23.5f});
    int nC_SW_S   = addNavNode(map, {-14.0f, 0.0f, 23.5f});
    int nC_SE_S   = addNavNode(map, {14.0f, 0.0f, 23.5f});
    int nC_NW_W   = addNavNode(map, {-23.5f, 0.0f, -14.0f});
    int nC_NE_E   = addNavNode(map, {23.5f, 0.0f, -14.0f});
    int nC_SW_W   = addNavNode(map, {-23.5f, 0.0f, 14.0f});
    int nC_SE_E   = addNavNode(map, {23.5f, 0.0f, 14.0f});

    // 4 Courtyard Jump Pads
    int nJP_NW    = addNavNode(map, {-22.0f, 0.10f, -22.0f});
    int nJP_NE    = addNavNode(map, {22.0f, 0.10f, -22.0f});
    int nJP_SE    = addNavNode(map, {22.0f, 0.10f, 22.0f});
    int nJP_SW    = addNavNode(map, {-22.0f, 0.10f, 22.0f});

    // Subterranean Catacomb Perimeter Ring (y = 0.0, under aqueducts at ±31.5)
    int nCat_NW   = addNavNode(map, {-31.5f, 0.0f, -31.5f});  // MegaHealth
    int nCat_NE   = addNavNode(map, {31.5f, 0.0f, -31.5f});
    int nCat_SE   = addNavNode(map, {31.5f, 0.0f, 31.5f});    // MegaArmor
    int nCat_SW   = addNavNode(map, {-31.5f, 0.0f, 31.5f});
    int nCat_N_W  = addNavNode(map, {-18.0f, 0.0f, -31.5f});
    int nCat_N_E  = addNavNode(map, {18.0f, 0.0f, -31.5f});
    int nCat_S_W  = addNavNode(map, {-18.0f, 0.0f, 31.5f});
    int nCat_S_E  = addNavNode(map, {18.0f, 0.0f, 31.5f});
    int nCat_W    = addNavNode(map, {-31.5f, 0.0f, 0.0f});    // WeaponGrenade
    int nCat_E    = addNavNode(map, {31.5f, 0.0f, 0.0f});     // ActiveGravSlam
    int nCat_W_N  = addNavNode(map, {-31.5f, 0.0f, -18.0f});
    int nCat_W_S  = addNavNode(map, {-31.5f, 0.0f, 18.0f});
    int nCat_E_N  = addNavNode(map, {31.5f, 0.0f, -18.0f});
    int nCat_E_S  = addNavNode(map, {31.5f, 0.0f, 18.0f});
    int nTele_N   = addNavNode(map, {0.0f, 0.0f, -32.0f});
    int nTele_S   = addNavNode(map, {0.0f, 0.0f, 32.0f});
    int nPre_TN   = addNavNode(map, {0.0f, 0.0f, -27.5f});
    int nPre_TS   = addNavNode(map, {0.0f, 0.0f, 27.5f});

    // Ziggurat Lower Stairs Mids (y = 0 -> 3.0)
    int nLS_N     = addNavNode(map, {0.0f, 1.80f, -17.0f});
    int nLS_S     = addNavNode(map, {0.0f, 1.80f, 17.0f});
    int nLS_W     = addNavNode(map, {-17.0f, 1.80f, 0.0f});
    int nLS_E     = addNavNode(map, {17.0f, 1.80f, 0.0f});

    // Ziggurat Tier 1 Terrace Promenade (y = 3.0)
    int nT1_N     = addNavNode(map, {0.0f, 3.0f, -12.6f});
    int nT1_S     = addNavNode(map, {0.0f, 3.0f, 12.6f});
    int nT1_W     = addNavNode(map, {-10.5f, 3.0f, 0.0f});
    int nT1_E     = addNavNode(map, {10.5f, 3.0f, 0.0f});
    int nT1_NW    = addNavNode(map, {-10.5f, 3.0f, -10.5f});  // ActiveShield
    int nT1_NE    = addNavNode(map, {10.5f, 3.0f, -10.5f});   // WeaponFlak
    int nT1_SW    = addNavNode(map, {-10.5f, 3.0f, 10.5f});   // WeaponPlasma
    int nT1_SE    = addNavNode(map, {10.5f, 3.0f, 10.5f});    // ActiveChrono

    // Ziggurat Upper Stairs Mids (N & S, y = 3.0 -> 6.0)
    int nUS_N     = addNavNode(map, {0.0f, 4.80f, -8.75f});
    int nUS_S     = addNavNode(map, {0.0f, 4.80f, 8.75f});

    // Ziggurat Tier 2 Altar Top & E/W Aqueduct Bridges (y = 6.0)
    int nAlt_C    = addNavNode(map, {0.0f, 6.0f, 0.0f});      // QuadDamage
    int nAlt_N    = addNavNode(map, {0.0f, 6.0f, -3.5f});     // WeaponNova
    int nAlt_S    = addNavNode(map, {0.0f, 6.0f, 3.5f});
    int nAlt_W    = addNavNode(map, {-4.0f, 6.0f, 0.0f});
    int nAlt_E    = addNavNode(map, {4.0f, 6.0f, 0.0f});
    int nAqBr_W   = addNavNode(map, {-17.5f, 6.0f, 0.0f});
    int nAqBr_E   = addNavNode(map, {17.5f, 6.0f, 0.0f});

    // Upper 360° Stone Aqueduct Ring & 4 Monolith Corner Towers (y = 6.0)
    int nAq_NW    = addNavNode(map, {-31.0f, 6.0f, -31.0f});  // WeaponRailgun
    int nAq_NE    = addNavNode(map, {31.0f, 6.0f, -31.0f});   // WeaponRocket
    int nAq_SE    = addNavNode(map, {31.0f, 6.0f, 31.0f});    // WeaponIonLance
    int nAq_SW    = addNavNode(map, {-31.0f, 6.0f, 31.0f});   // WeaponLightning
    int nAq_N     = addNavNode(map, {0.0f, 6.0f, -31.5f});    // South Teleporter exit
    int nAq_S     = addNavNode(map, {0.0f, 6.0f, 31.5f});     // North Teleporter exit
    int nAq_NW_J  = addNavNode(map, {-16.5f, 6.0f, -31.5f});  // NW JP landing
    int nAq_NE_J  = addNavNode(map, {31.5f, 6.0f, -16.5f});   // NE JP landing
    int nAq_SE_J  = addNavNode(map, {16.5f, 6.0f, 31.5f});    // SE JP landing
    int nAq_SW_J  = addNavNode(map, {-31.5f, 6.0f, 16.5f});   // SW JP landing
    int nAq_W     = addNavNode(map, {-31.5f, 6.0f, 0.0f});
    int nAq_E     = addNavNode(map, {31.5f, 6.0f, 0.0f});

    // Courtyard Ground Ring Links (cleanly bypassing diagonal obelisks at ±17.5, ±17.5)
    addBiLink(map, nC_N, nC_NW_N);
    addBiLink(map, nC_N, nC_NE_N);
    addBiLink(map, nC_S, nC_SW_S);
    addBiLink(map, nC_S, nC_SE_S);
    addBiLink(map, nC_W, nC_NW_W);
    addBiLink(map, nC_W, nC_SW_W);
    addBiLink(map, nC_E, nC_NE_E);
    addBiLink(map, nC_E, nC_SE_E);

    addBiLink(map, nC_NW_N, nJP_NW);
    addBiLink(map, nC_NW_W, nJP_NW);
    addBiLink(map, nC_NE_N, nJP_NE);
    addBiLink(map, nC_NE_E, nJP_NE);
    addBiLink(map, nC_SE_S, nJP_SE);
    addBiLink(map, nC_SE_E, nJP_SE);
    addBiLink(map, nC_SW_S, nJP_SW);
    addBiLink(map, nC_SW_W, nJP_SW);

    // Courtyard <-> Catacomb Archway Links (through wide open archways!)
    addBiLink(map, nC_N, nPre_TN);
    addBiLink(map, nPre_TN, nTele_N);
    addBiLink(map, nC_S, nPre_TS);
    addBiLink(map, nPre_TS, nTele_S);
    addBiLink(map, nC_W, nCat_W);
    addBiLink(map, nC_E, nCat_E);
    addBiLink(map, nC_NW_N, nCat_N_W);
    addBiLink(map, nC_NE_N, nCat_N_E);
    addBiLink(map, nC_SW_S, nCat_S_W);
    addBiLink(map, nC_SE_S, nCat_S_E);
    addBiLink(map, nC_NW_W, nCat_W_N);
    addBiLink(map, nC_SW_W, nCat_W_S);
    addBiLink(map, nC_NE_E, nCat_E_N);
    addBiLink(map, nC_SE_E, nCat_E_S);

    // Subterranean Catacomb 360° Tunnel Ring (routing cleanly past N/S teleporter arches)
    addBiLink(map, nCat_NW, nCat_N_W);
    addBiLink(map, nCat_N_W, nPre_TN);
    addBiLink(map, nPre_TN, nCat_N_E);
    addBiLink(map, nCat_N_E, nCat_NE);
    addBiLink(map, nCat_NE, nCat_E_N);
    addBiLink(map, nCat_E_N, nCat_E);
    addBiLink(map, nCat_E, nCat_E_S);
    addBiLink(map, nCat_E_S, nCat_SE);
    addBiLink(map, nCat_SE, nCat_S_E);
    addBiLink(map, nCat_S_E, nPre_TS);
    addBiLink(map, nPre_TS, nCat_S_W);
    addBiLink(map, nCat_S_W, nCat_SW);
    addBiLink(map, nCat_SW, nCat_W_S);
    addBiLink(map, nCat_W_S, nCat_W);
    addBiLink(map, nCat_W, nCat_W_N);
    addBiLink(map, nCat_W_N, nCat_NW);

    // Ziggurat Lower Stairs (Ground <-> Tier 1)
    addBiLink(map, nC_N, nLS_N);
    addBiLink(map, nLS_N, nT1_N);
    addBiLink(map, nC_S, nLS_S);
    addBiLink(map, nLS_S, nT1_S);
    addBiLink(map, nC_W, nLS_W);
    addBiLink(map, nLS_W, nT1_W);
    addBiLink(map, nC_E, nLS_E);
    addBiLink(map, nLS_E, nT1_E);

    // Ziggurat Tier 1 Terrace Promenade Ring
    addBiLink(map, nT1_N, nT1_NW);
    addBiLink(map, nT1_N, nT1_NE);
    addBiLink(map, nT1_NW, nT1_W);
    addBiLink(map, nT1_NE, nT1_E);
    addBiLink(map, nT1_W, nT1_SW);
    addBiLink(map, nT1_E, nT1_SE);
    addBiLink(map, nT1_SW, nT1_S);
    addBiLink(map, nT1_SE, nT1_S);

    // Ziggurat Upper Stairs (Tier 1 <-> Tier 2 Altar)
    addBiLink(map, nT1_N, nUS_N);
    addBiLink(map, nUS_N, nAlt_N);
    addBiLink(map, nT1_S, nUS_S);
    addBiLink(map, nUS_S, nAlt_S);

    // Ziggurat Altar Top & E/W High Stone Aqueduct Bridges
    addBiLink(map, nAlt_C, nAlt_N);
    addBiLink(map, nAlt_C, nAlt_S);
    addBiLink(map, nAlt_C, nAlt_W);
    addBiLink(map, nAlt_C, nAlt_E);
    addBiLink(map, nAlt_W, nAqBr_W);
    addBiLink(map, nAqBr_W, nAq_W);
    addBiLink(map, nAlt_E, nAqBr_E);
    addBiLink(map, nAqBr_E, nAq_E);

    // Upper 360° Stone Aqueduct Ring & Corner Towers
    addBiLink(map, nAq_NW, nAq_NW_J);
    addBiLink(map, nAq_NW_J, nAq_N);
    addBiLink(map, nAq_N, nAq_NE);
    addBiLink(map, nAq_NE, nAq_NE_J);
    addBiLink(map, nAq_NE_J, nAq_E);
    addBiLink(map, nAq_E, nAq_SE);
    addBiLink(map, nAq_SE, nAq_SE_J);
    addBiLink(map, nAq_SE_J, nAq_S);
    addBiLink(map, nAq_S, nAq_SW);
    addBiLink(map, nAq_SW, nAq_SW_J);
    addBiLink(map, nAq_SW_J, nAq_W);
    addBiLink(map, nAq_W, nAq_NW);

    // 4 Courtyard Jump Pad Arcs -> Upper Aqueducts
    addNavLink(map, nJP_NW, nAq_NW_J, true, false, false);
    addNavLink(map, nJP_NE, nAq_NE_J, true, false, false);
    addNavLink(map, nJP_SE, nAq_SE_J, true, false, false);
    addNavLink(map, nJP_SW, nAq_SW_J, true, false, false);

    // 2 Runic Teleporter Warps (Catacombs -> Opposite Upper Aqueducts)
    addNavLink(map, nTele_N, nAq_S, false, true, false);
    addNavLink(map, nTele_S, nAq_N, false, true, false);

    // Fast Tactical Drop-Downs from Aqueducts & Tier 1 to Courtyard
    addNavLink(map, nAq_N, nC_N, false, false, false, 0.85f);
    addNavLink(map, nAq_S, nC_S, false, false, false, 0.85f);
    addNavLink(map, nAq_SW_J, nC_SW_W, false, false, false, 0.85f);
    addNavLink(map, nAq_NE_J, nC_NE_E, false, false, false, 0.85f);
    addNavLink(map, nT1_NW, nC_NW_N, false, false, false, 0.85f);
    addNavLink(map, nT1_NE, nC_NE_N, false, false, false, 0.85f);
    addNavLink(map, nT1_SW, nC_SW_S, false, false, false, 0.85f);
    addNavLink(map, nT1_SE, nC_SE_S, false, false, false, 0.85f);

    return map;
}

// ============================================================================
// MAP 5: NEON DOCKYARD (72m x 72m Cyber-Harbor Containers & Gantry Cranes!)
// ============================================================================

ArenaMap buildNeonDockyardArena() {
    ArenaMap map;
    map.id = MapId::NeonDockyard;
    map.name = "NEON DOCKYARD";
    map.openSky = true;
    map.voidKillY = -12.0f;
    map.skyHorizonColor = {0.06f, 0.18f, 0.24f};
    map.skyZenithColor = {0.02f, 0.05f, 0.11f};
    map.ambientColor = {0.34f, 0.36f, 0.42f};
    map.fogColor = {0.04f, 0.10f, 0.14f};
    map.fogStart = 36.0f;
    map.fogEnd = 132.0f;
    map.mapMin = {-37.5f, -3.0f, -37.5f};
    map.mapMax = {37.5f, 22.0f, 37.5f};
    map.isCtfMap = false;
    map.redFlagPos = {0.0f, 0.0f, -21.2f};
    map.blueFlagPos = {0.0f, 0.0f, 21.2f};

    map.brushes.reserve(280);

    // ------------------------------------------------------------------------
    // 1. WALLED CYBER-HARBOR QUAY PERIMETER (x, z ∈ [-36, 36])
    // ------------------------------------------------------------------------
    // Harbor concrete yard floor with central recessed drydock basin cutout (x ∈ [-8, 8], z ∈ [-18, 18])
    addBrush(map, {-36.0f, -2.4f, -36.0f}, {-8.0f, 0.0f, 36.0f},
             TexId::FloorTile, TexId::ConcreteDark, TexId::ConcreteDark, {0.90f, 0.94f, 0.98f}, 0.30f);
    addBrush(map, {8.0f, -2.4f, -36.0f}, {36.0f, 0.0f, 36.0f},
             TexId::FloorTile, TexId::ConcreteDark, TexId::ConcreteDark, {0.90f, 0.94f, 0.98f}, 0.30f);
    addBrush(map, {-8.0f, -2.4f, -36.0f}, {8.0f, 0.0f, -18.0f},
             TexId::FloorTile, TexId::ConcreteDark, TexId::ConcreteDark, {0.90f, 0.94f, 0.98f}, 0.30f);
    addBrush(map, {-8.0f, -2.4f, 18.0f}, {8.0f, 0.0f, 36.0f},
             TexId::FloorTile, TexId::ConcreteDark, TexId::ConcreteDark, {0.90f, 0.94f, 0.98f}, 0.30f);

    // Outer industrial harbor sea-walls (y = 0..11.5)
    addBox(map, {-37.2f, -2.4f, -37.2f}, {37.2f, 11.5f, -36.0f}, TexId::ConcreteDark, {0.86f, 0.90f, 0.95f}, 0.24f);
    addBox(map, {-37.2f, -2.4f, 36.0f},  {37.2f, 11.5f, 37.2f},  TexId::ConcreteDark, {0.86f, 0.90f, 0.95f}, 0.24f);
    addBox(map, {-37.2f, -2.4f, -36.0f}, {-36.0f, 11.5f, 36.0f}, TexId::RustPlate,    {0.88f, 0.90f, 0.94f}, 0.24f);
    addBox(map, {36.0f, -2.4f, -36.0f},  {37.2f, 11.5f, 36.0f},  TexId::RustPlate,    {0.88f, 0.90f, 0.94f}, 0.24f);

    // Glowing harbor perimeter neon trim (Cyan West/North, Orange East/South)
    addGlowTrim(map, {-35.0f, 3.0f, -36.00f}, {35.0f, 3.55f, -35.90f}, TexId::TrimCyan);
    addGlowTrim(map, {-35.0f, 8.8f, -36.00f}, {35.0f, 9.40f, -35.90f}, TexId::TrimCyan);
    addGlowTrim(map, {-36.00f, 3.0f, -35.0f}, {-35.90f, 3.55f, 35.0f}, TexId::TrimCyan);
    addGlowTrim(map, {-36.00f, 8.8f, -35.0f}, {-35.90f, 9.40f, 35.0f}, TexId::TrimCyan);

    addGlowTrim(map, {-35.0f, 3.0f, 35.90f},  {35.0f, 3.55f, 36.00f},  TexId::TrimOrange);
    addGlowTrim(map, {-35.0f, 8.8f, 35.90f},  {35.0f, 9.40f, 36.00f},  TexId::TrimOrange);
    addGlowTrim(map, {35.90f, 3.0f, -35.0f},  {36.00f, 3.55f, 35.0f},  TexId::TrimOrange);
    addGlowTrim(map, {35.90f, 8.8f, -35.0f},  {36.00f, 9.40f, 35.0f},  TexId::TrimOrange);

    // 4 Corner Harbor Floodlight Towers
    for (float sx : {-1.0f, 1.0f}) {
        for (float sz : {-1.0f, 1.0f}) {
            float fx = sx * 34.8f;
            float fz = sz * 34.8f;
            addBox(map, {fx - 1.1f, 0.0f, fz - 1.1f}, {fx + 1.1f, 16.5f, fz + 1.1f},
                   TexId::RustPlate, {0.84f, 0.88f, 0.94f}, 0.36f);
            addGlowTrim(map, {fx - 1.35f, 15.2f, fz - 1.35f}, {fx + 1.35f, 16.4f, fz + 1.35f},
                        (sz < 0) ? TexId::TrimCyan : TexId::TrimOrange);
        }
    }

    // ------------------------------------------------------------------------
    // 2. CENTRAL RECESSED TOXIC/MAGMA DRYDOCK BASIN & 3 STEEL FREIGHT BRIDGES
    // ------------------------------------------------------------------------
    // Recessed toxic/molten chemical runoff pit (x ∈ [-8, 8], z ∈ [-18, 18], y = -1.8)
    addBrush(map, {-8.0f, -2.4f, -18.0f}, {8.0f, -1.8f, 18.0f},
             TexId::MagmaGlow, TexId::MagmaGlow, TexId::MagmaGlow,
             {0.96f, 0.86f, 0.34f}, 0.28f, true, true, true);

    // 3 Wide Steel Freight Bridges spanning East-West across the Drydock (y = 0.0)
    // North Freight Bridge
    addBrush(map, {-8.0f, -0.7f, -12.0f}, {8.0f, 0.0f, -7.5f},
             TexId::MetalGrate, TexId::HazardStripe, TexId::RustPlate, {0.94f, 0.96f, 1.0f}, 0.40f);
    // Center Freight Deck (wider central loading bay holding WeaponRocket!)
    addBrush(map, {-8.0f, -0.7f, -3.2f}, {8.0f, 0.0f, 3.2f},
             TexId::MetalGrate, TexId::HazardStripe, TexId::RustPlate, {0.96f, 0.96f, 0.98f}, 0.38f);
    // South Freight Bridge
    addBrush(map, {-8.0f, -0.7f, 7.5f}, {8.0f, 0.0f, 12.0f},
             TexId::MetalGrate, TexId::HazardStripe, TexId::RustPlate, {0.94f, 0.96f, 1.0f}, 0.40f);

    // Hazard-stripe low dock curbs framing the open drydock hazard slots
    addBox(map, {-8.45f, 0.0f, -18.0f}, {-8.0f, 0.16f, -12.0f}, TexId::HazardStripe, {1.0f, 0.96f, 0.85f}, 0.55f);
    addBox(map, {8.0f, 0.0f, -18.0f},   {8.45f, 0.16f, -12.0f}, TexId::HazardStripe, {1.0f, 0.96f, 0.85f}, 0.55f);
    addBox(map, {-8.45f, 0.0f, -7.5f},  {-8.0f, 0.16f, -3.2f},  TexId::HazardStripe, {1.0f, 0.96f, 0.85f}, 0.55f);
    addBox(map, {8.0f, 0.0f, -7.5f},    {8.45f, 0.16f, -3.2f},  TexId::HazardStripe, {1.0f, 0.96f, 0.85f}, 0.55f);
    addBox(map, {-8.45f, 0.0f, 3.2f},   {-8.0f, 0.16f, 7.5f},   TexId::HazardStripe, {1.0f, 0.96f, 0.85f}, 0.55f);
    addBox(map, {8.0f, 0.0f, 3.2f},     {8.45f, 0.16f, 7.5f},   TexId::HazardStripe, {1.0f, 0.96f, 0.85f}, 0.55f);
    addBox(map, {-8.45f, 0.0f, 12.0f},  {-8.0f, 0.16f, 18.0f},  TexId::HazardStripe, {1.0f, 0.96f, 0.85f}, 0.55f);
    addBox(map, {8.0f, 0.0f, 12.0f},    {8.45f, 0.16f, 18.0f},  TexId::HazardStripe, {1.0f, 0.96f, 0.85f}, 0.55f);
    addBox(map, {-8.45f, 0.0f, -18.45f},{8.45f, 0.16f, -18.0f}, TexId::HazardStripe, {1.0f, 0.96f, 0.85f}, 0.55f);
    addBox(map, {-8.45f, 0.0f, 18.0f},  {8.45f, 0.16f, 18.45f}, TexId::HazardStripe, {1.0f, 0.96f, 0.85f}, 0.55f);

    // ------------------------------------------------------------------------
    // 3. STACKED COLORFUL SHIPPING CONTAINERS (y = 3.2 & y = 6.4 Parkour Decks!)
    // ------------------------------------------------------------------------
    const Vec3 contCyan   = {0.58f, 0.92f, 1.00f};
    const Vec3 contOrange = {1.00f, 0.72f, 0.44f};
    const Vec3 contRust   = {0.96f, 0.62f, 0.56f};
    const Vec3 contGold   = {0.98f, 0.90f, 0.52f};

    // NW Container Complex (x ∈ [-26, -15], z ∈ [-27, -15], rooftop deck y = 3.2 + upper stack y = 6.4)
    addShippingContainer(map, {-26.0f, 0.0f, -27.0f}, {-15.0f, 3.2f, -22.5f}, TexId::RustPlate, contRust, TexId::TrimOrange);
    addShippingContainer(map, {-26.0f, 0.0f, -19.5f}, {-15.0f, 3.2f, -15.0f}, TexId::TrimCyan,  contCyan, TexId::TrimCyan);
    // Steel rooftop bridge connecting the 2 NW containers at y = 3.2 (open ground slide-tunnel underneath!)
    addBrush(map, {-25.5f, 2.85f, -22.5f}, {-15.5f, 3.2f, -19.5f},
             TexId::MetalGrate, TexId::HazardStripe, TexId::CeilingPanel, {0.94f, 0.96f, 1.0f}, 0.44f);
    // Stacked Tier-2 Container on outer edge (y = 3.2..6.4) — iconic harbor skyline silhouette & sniper cover!
    addShippingContainer(map, {-26.0f, 3.2f, -27.0f}, {-21.8f, 6.4f, -22.5f}, TexId::HazardStripe, contGold, TexId::TrimOrange);
    // Climbable Steel Ramp up to NW Container Deck (x: -15.0 -> -15.0, z: -9.5 -> -15.0, y: 0 -> 3.2? Better: from West x = -15.. -22 along Z from -15 to -10? Wait: North Gantry is at z ∈ [-11.5, -7.5], so climb from z = -27.0 to -33.0 on North side!)
    addStairZ(map, -20.5f, -16.5f, -33.5f, -27.0f, 0.0f, 3.2f, 10, true, 0.5f, TexId::MetalGrate, TexId::RustPlate);

    // NE Container Complex (mirrored X, z ∈ [-27, -15])
    addShippingContainer(map, {15.0f, 0.0f, -27.0f}, {26.0f, 3.2f, -22.5f}, TexId::TrimOrange, contOrange, TexId::TrimOrange);
    addShippingContainer(map, {15.0f, 0.0f, -19.5f}, {26.0f, 3.2f, -15.0f}, TexId::RustPlate,  contRust,   TexId::TrimCyan);
    addBrush(map, {15.5f, 2.85f, -22.5f}, {25.5f, 3.2f, -19.5f},
             TexId::MetalGrate, TexId::HazardStripe, TexId::CeilingPanel, {0.94f, 0.96f, 1.0f}, 0.44f);
    addShippingContainer(map, {21.8f, 3.2f, -27.0f}, {26.0f, 6.4f, -22.5f}, TexId::TrimCyan, contCyan, TexId::TrimCyan);
    addStairZ(map, 16.5f, 20.5f, -33.5f, -27.0f, 0.0f, 3.2f, 10, true, 0.5f, TexId::MetalGrate, TexId::RustPlate);

    // SW Container Complex (z ∈ [15, 27])
    addShippingContainer(map, {-26.0f, 0.0f, 22.5f}, {-15.0f, 3.2f, 27.0f}, TexId::TrimCyan,   contCyan,   TexId::TrimCyan);
    addShippingContainer(map, {-26.0f, 0.0f, 15.0f}, {-15.0f, 3.2f, 19.5f}, TexId::TrimOrange, contOrange, TexId::TrimOrange);
    addBrush(map, {-25.5f, 2.85f, 19.5f}, {-15.5f, 3.2f, 22.5f},
             TexId::MetalGrate, TexId::HazardStripe, TexId::CeilingPanel, {0.94f, 0.96f, 1.0f}, 0.44f);
    addShippingContainer(map, {-26.0f, 3.2f, 22.5f}, {-21.8f, 6.4f, 27.0f}, TexId::RustPlate, contRust, TexId::TrimOrange);
    addStairZ(map, -20.5f, -16.5f, 33.5f, 27.0f, 0.0f, 3.2f, 10, true, 0.5f, TexId::MetalGrate, TexId::RustPlate);

    // SE Container Complex (z ∈ [15, 27])
    addShippingContainer(map, {15.0f, 0.0f, 22.5f}, {26.0f, 3.2f, 27.0f}, TexId::HazardStripe, contGold,   TexId::TrimOrange);
    addShippingContainer(map, {15.0f, 0.0f, 15.0f}, {26.0f, 3.2f, 19.5f}, TexId::TrimCyan,     contCyan,   TexId::TrimCyan);
    addBrush(map, {15.5f, 2.85f, 19.5f}, {25.5f, 3.2f, 22.5f},
             TexId::MetalGrate, TexId::HazardStripe, TexId::CeilingPanel, {0.94f, 0.96f, 1.0f}, 0.44f);
    addShippingContainer(map, {21.8f, 3.2f, 22.5f}, {26.0f, 6.4f, 27.0f}, TexId::TrimOrange, contOrange, TexId::TrimOrange);
    addStairZ(map, 16.5f, 20.5f, 33.5f, 27.0f, 0.0f, 3.2f, 10, true, 0.5f, TexId::MetalGrate, TexId::RustPlate);

    // Mid-Flank Cargo Containers (West & East outer yards, z ∈ [-5.0, 5.0], y = 3.2)
    addShippingContainer(map, {-28.5f, 0.0f, -5.0f}, {-23.5f, 3.2f, 5.0f}, TexId::TrimOrange, contOrange, TexId::TrimOrange);
    addShippingContainer(map, {23.5f, 0.0f, -5.0f},  {28.5f, 3.2f, 5.0f},  TexId::TrimCyan,   contCyan,   TexId::TrimCyan);

    // Steel Catwalk Planks at y = 3.2 linking Mid-Flank Containers <-> North & South Container Decks!
    // (Leaves 2.85m headroom underneath for ground-level yard movement & crane pass-through!)
    addBrush(map, {-25.8f, 2.85f, -15.0f}, {-23.2f, 3.2f, -5.0f},
             TexId::MetalGrate, TexId::RustPlate, TexId::CeilingPanel, {0.92f, 0.96f, 1.0f}, 0.45f);
    addBrush(map, {-25.8f, 2.85f, 5.0f},   {-23.2f, 3.2f, 15.0f},
             TexId::MetalGrate, TexId::RustPlate, TexId::CeilingPanel, {0.92f, 0.96f, 1.0f}, 0.45f);
    addBrush(map, {23.2f, 2.85f, -15.0f},  {25.8f, 3.2f, -5.0f},
             TexId::MetalGrate, TexId::RustPlate, TexId::CeilingPanel, {0.92f, 0.96f, 1.0f}, 0.45f);
    addBrush(map, {23.2f, 2.85f, 5.0f},    {25.8f, 3.2f, 15.0f},
             TexId::MetalGrate, TexId::RustPlate, TexId::CeilingPanel, {0.92f, 0.96f, 1.0f}, 0.45f);

    // ------------------------------------------------------------------------
    // 4. 2 TOWERING OVERHEAD GANTRY CRANE WALKWAYS (y = 7.2) + STAIR-TOWERS
    // ------------------------------------------------------------------------
    // North Gantry Crane Walkway (x ∈ [-34.8, 31.0], z ∈ [-11.5, -7.5], y = 7.2, slab 6.6..7.2)
    addBrush(map, {-34.8f, 6.6f, -11.5f}, {31.0f, 7.2f, -7.5f},
             TexId::MetalGrate, TexId::HazardStripe, TexId::RustPlate, {0.96f, 0.94f, 0.92f}, 0.40f);
    addGlowTrim(map, {-30.5f, 6.72f, -11.56f}, {30.5f, 7.06f, -11.46f}, TexId::TrimCyan);
    addGlowTrim(map, {-30.5f, 6.72f, -7.54f},  {30.5f, 7.06f, -7.44f},  TexId::TrimCyan);

    // South Gantry Crane Walkway (x ∈ [-31.0, 34.8], z ∈ [7.5, 11.5], y = 7.2, slab 6.6..7.2)
    addBrush(map, {-31.0f, 6.6f, 7.5f}, {34.8f, 7.2f, 11.5f},
             TexId::MetalGrate, TexId::HazardStripe, TexId::RustPlate, {0.96f, 0.94f, 0.92f}, 0.40f);
    addGlowTrim(map, {-30.5f, 6.72f, 7.44f},  {30.5f, 7.06f, 7.54f},  TexId::TrimOrange);
    addGlowTrim(map, {-30.5f, 6.72f, 11.46f}, {30.5f, 7.06f, 11.56f}, TexId::TrimOrange);

    // Central Gantry Cross-Walk over Drydock Basin (x ∈ [-2.6, 2.6], z ∈ [-7.5, 7.5], y = 7.2)
    addBrush(map, {-2.6f, 6.6f, -7.5f}, {2.6f, 7.2f, 7.5f},
             TexId::MetalGrate, TexId::HazardStripe, TexId::RustPlate, {0.98f, 0.96f, 0.94f}, 0.40f);
    addGlowTrim(map, {-2.66f, 6.72f, -7.2f}, {-2.56f, 7.06f, 7.2f}, TexId::TrimOrange, {1.0f, 0.25f, 0.62f});
    addGlowTrim(map, {2.56f, 6.72f, -7.2f},  {2.66f, 7.06f, 7.2f},  TexId::TrimOrange, {1.0f, 0.25f, 0.62f});

    // Towering Gantry Crane Support Legs & High Overhead Portal Beams (y = 13.6..14.6 -> clears jump pad arcs!)
    for (float gz : {-9.5f, 9.5f}) {
        for (float lx : {-30.0f, -9.4f, 9.4f, 30.0f}) {
            // Front & back steel crane legs straddling the 4.0m walkway at z = gz ± 2.35
            addBox(map, {lx - 0.55f, 0.0f, gz - 2.65f}, {lx + 0.55f, 13.8f, gz - 2.05f},
                   TexId::RustPlate, {0.92f, 0.78f, 0.44f}, 0.42f);
            addBox(map, {lx - 0.55f, 0.0f, gz + 2.05f}, {lx + 0.55f, 13.8f, gz + 2.65f},
                   TexId::RustPlate, {0.92f, 0.78f, 0.44f}, 0.42f);
            // High transverse overhead crane yoke (y = 13.8..14.7)
            addBox(map, {lx - 0.65f, 13.8f, gz - 2.8f}, {lx + 0.65f, 14.7f, gz + 2.8f},
                   TexId::HazardStripe, {1.0f, 0.90f, 0.55f}, 0.45f);
        }
        // Overhead longitudinal crane trolley rails (y = 14.0..14.8)
        addBox(map, {-30.5f, 14.0f, gz - 0.55f}, {30.5f, 14.8f, gz + 0.55f},
               TexId::RustPlate, {0.88f, 0.86f, 0.88f}, 0.36f);
        addGlowTrim(map, {-29.5f, 13.92f, gz - 0.35f}, {29.5f, 14.04f, gz + 0.35f},
                    (gz < 0) ? TexId::TrimCyan : TexId::TrimOrange);
    }

    // 2 Climbable Steel Crane Stair-Towers (y = 0.0 -> 7.2, 24 steps: rise 0.30m, depth 0.667m!)
    // West Crane Stair-Tower: climbs from z = -27.5 (y=0.0) -> z = -11.5 (y=7.2) along x ∈ [-34.8, -31.0]
    addStairZ(map, -34.8f, -31.0f, -27.5f, -11.5f, 0.0f, 7.2f, 24, false, 0.65f,
              TexId::MetalGrate, TexId::HazardStripe, {0.94f, 0.96f, 1.0f});
    // East Crane Stair-Tower: climbs from z = 27.5 (y=0.0) -> z = 11.5 (y=7.2) along x ∈ [31.0, 34.8]
    addStairZ(map, 31.0f, 34.8f, 27.5f, 11.5f, 0.0f, 7.2f, 24, false, 0.65f,
              TexId::MetalGrate, TexId::HazardStripe, {0.94f, 0.96f, 1.0f});

    // ------------------------------------------------------------------------
    // 5. 4 DOCKYARD JUMP PADS -> OVERHEAD GANTRY CRANES (y = 7.2)!
    // ------------------------------------------------------------------------
    // Apex = 7.2 + 3.0 = 10.2m -> head = 12.05m << overhead crane yokes (13.8m)!
    addVerifiedJumpPad(map, {-11.5f, 0.0f, -21.0f}, {-17.0f, 7.2f, -9.5f}, 3.0f, {0.20f, 0.95f, 1.0f});
    addVerifiedJumpPad(map, {11.5f, 0.0f, -21.0f},  {17.0f, 7.2f, -9.5f},  3.0f, {0.20f, 0.95f, 1.0f});
    addVerifiedJumpPad(map, {-11.5f, 0.0f, 21.0f},  {-17.0f, 7.2f, 9.5f},  3.0f, {1.0f, 0.62f, 0.20f});
    addVerifiedJumpPad(map, {11.5f, 0.0f, 21.0f},   {17.0f, 7.2f, 9.5f},   3.0f, {1.0f, 0.62f, 0.20f});

    // ------------------------------------------------------------------------
    // 6. TWIN CARGO TELEPORTERS (North/South Quay -> Opposite Gantry Cranes!)
    // ------------------------------------------------------------------------
    {
        Teleporter tNorth;
        tNorth.entryPos = {0.0f, 0.0f, -32.0f};
        tNorth.radius = 1.30f;
        tNorth.exitPos = {-12.5f, 7.2f, 9.5f};
        tNorth.exitYaw = yawToward(tNorth.exitPos.x, tNorth.exitPos.z, 0.0f, 0.0f);
        tNorth.color = {0.15f, 1.0f, 0.72f};
        addTeleporterArch(map, tNorth.entryPos, tNorth.exitPos, tNorth.color, true);
        map.teleporters.push_back(tNorth);

        Teleporter tSouth;
        tSouth.entryPos = {0.0f, 0.0f, 32.0f};
        tSouth.radius = 1.30f;
        tSouth.exitPos = {12.5f, 7.2f, -9.5f};
        tSouth.exitYaw = yawToward(tSouth.exitPos.x, tSouth.exitPos.z, 0.0f, 0.0f);
        tSouth.color = {1.0f, 0.56f, 0.18f};
        addTeleporterArch(map, tSouth.entryPos, tSouth.exitPos, tSouth.color, true);
        map.teleporters.push_back(tSouth);
    }

    // ------------------------------------------------------------------------
    // 7. CLEAN, SPREAD-OUT V6 PICKUPS (All 11 Weapons + Grapple & Double-Jump!)
    // ------------------------------------------------------------------------
    // 11 Spread-Out Weapons (Shotgun, Desert Eagle & Rift Katana are ALL pickups!)
    addPickupItem(map, PickupType::WeaponShotgun,     {0.0f, 0.85f, 9.75f},   14.0f); // South Drydock Freight Bridge
    addPickupItem(map, PickupType::WeaponSword,       {0.0f, 0.85f, -9.75f},  14.0f); // North Drydock Freight Bridge
    addPickupItem(map, PickupType::WeaponDesertEagle, {0.0f, 8.05f, 9.5f},    14.0f); // South Gantry Crane Center
    addPickupItem(map, PickupType::WeaponNova,        {0.0f, 8.10f, -2.5f},   28.0f); // Central Gantry Cross-Walk!
    addPickupItem(map, PickupType::WeaponRailgun,     {-24.0f, 8.05f, -9.5f}, 14.0f); // North Gantry Crane West
    addPickupItem(map, PickupType::WeaponIonLance,    {24.0f, 8.05f, 9.5f},   14.0f); // South Gantry Crane East
    addPickupItem(map, PickupType::WeaponRocket,      {0.0f, 0.85f, 0.0f},    14.0f); // Central Drydock Freight Deck
    addPickupItem(map, PickupType::WeaponPlasma,      {-18.5f, 4.05f, -21.0f},14.0f); // NW Container Deck (y=3.2)
    addPickupItem(map, PickupType::WeaponLightning,   {18.5f, 4.05f, 21.0f},  14.0f); // SE Container Deck (y=3.2)
    addPickupItem(map, PickupType::WeaponFlak,        {-18.5f, 4.05f, 21.0f}, 14.0f); // SW Container Deck (y=3.2)
    addPickupItem(map, PickupType::WeaponGrenade,     {18.5f, 4.05f, -21.0f}, 14.0f); // NE Container Deck (y=3.2)

    // 3 Spread-Out Active Ability Pickups (Grapple + Double-Jump + Shield)
    addPickupItem(map, PickupType::ActiveGrapple,     {-26.0f, 4.05f, 0.0f},  22.0f); // West Mid-Flank Container Top
    addPickupItem(map, PickupType::ActiveDoubleJump,  {26.0f, 4.05f, 0.0f},   22.0f); // East Mid-Flank Container Top
    addPickupItem(map, PickupType::ActiveShield,      {0.0f, 0.85f, -25.0f},  24.0f); // North Quay Yard

    // 7 Sparse Essential Sustains & Major Powerups
    addPickupItem(map, PickupType::QuadDamage,      {0.0f, 8.20f, 0.0f},    30.0f, true); // Gantry Cross-Walk Center
    addPickupItem(map, PickupType::MegaHealth,      {0.0f, 0.85f, 25.0f},   30.0f); // South Quay Yard
    addPickupItem(map, PickupType::MegaArmor,       {0.0f, 8.05f, -9.5f},   28.0f); // North Gantry Crane Center
    addPickupItem(map, PickupType::HealthSmall,     {-15.5f, 0.85f, 0.0f},  16.0f); // West Mid-Yard Lane
    addPickupItem(map, PickupType::HealthSmall,     {15.5f, 0.85f, 0.0f},   16.0f); // East Mid-Yard Lane
    addPickupItem(map, PickupType::AmmoPack,        {-29.0f, 0.85f, -31.5f},14.0f); // NW Harbor Corner
    addPickupItem(map, PickupType::AmmoPack,        {29.0f, 0.85f, 31.5f},  14.0f); // SE Harbor Corner

    // ------------------------------------------------------------------------
    // 8. 12 UNOBSTRUCTED DOCKYARD TEAM-TAGGED SPAWN POINTS
    // ------------------------------------------------------------------------
    auto addSpawn = [&](float x, float y, float z, int team) {
        map.spawns.push_back({{x, y, z}, yawToward(x, z, 0.0f, 0.0f), team});
    };

    // 6 Ground Yard spawns
    addSpawn(-31.5f, 0.05f, 29.0f, 2);   // SW Harbor Corner (BLUE)
    addSpawn(31.5f, 0.05f, -29.0f, 1);   // NE Harbor Corner (RED)
    addSpawn(-11.5f, 0.05f, -31.5f, 1);  // North Quay W (RED)
    addSpawn(11.5f, 0.05f, 31.5f, 2);    // South Quay E (BLUE)
    addSpawn(-12.5f, 0.05f, 0.0f, 1);    // West Mid-Dock (RED)
    addSpawn(12.5f, 0.05f, 0.0f, 2);     // East Mid-Dock (BLUE)

    // 4 Container Rooftop spawns (y = 3.2)
    addSpawn(-18.0f, 3.25f, -17.2f, 1);  // NW Container Top (RED)
    addSpawn(18.0f, 3.25f, 17.2f, 2);    // SE Container Top (BLUE)
    addSpawn(-18.0f, 3.25f, 17.2f, 2);   // SW Container Top (BLUE)
    addSpawn(18.0f, 3.25f, -17.2f, 1);   // NE Container Top (RED)

    // 2 Overhead Gantry Crane spawns (y = 7.2)
    addSpawn(25.0f, 7.25f, -9.5f, 1);    // North Gantry East (RED)
    addSpawn(-25.0f, 7.25f, 9.5f, 2);    // South Gantry West (BLUE)

    // ------------------------------------------------------------------------
    // 9. STRONGLY CONNECTED 3D DOCKYARD NAV GRAPH (68 nodes!)
    // ------------------------------------------------------------------------
    // Ground Drydock Bridges & Quay Spine (y = 0.0)
    int nBr_C     = addNavNode(map, {0.0f, 0.0f, 0.0f});       // WeaponRocket
    int nBr_N     = addNavNode(map, {0.0f, 0.0f, -9.75f});
    int nBr_S     = addNavNode(map, {0.0f, 0.0f, 9.75f});
    int nQuay_N   = addNavNode(map, {0.0f, 0.0f, -25.0f});     // ActiveShield
    int nQuay_S   = addNavNode(map, {0.0f, 0.0f, 25.0f});      // MegaHealth
    int nTele_N   = addNavNode(map, {0.0f, 0.0f, -32.0f});
    int nTele_S   = addNavNode(map, {0.0f, 0.0f, 32.0f});

    // West & East Ground Yard Lanes (clear of containers & crane legs!)
    int nW_Mid    = addNavNode(map, {-15.5f, 0.0f, 0.0f});     // HealthSmall
    int nE_Mid    = addNavNode(map, {15.5f, 0.0f, 0.0f});      // HealthSmall
    int nW_BrN    = addNavNode(map, {-12.5f, 0.0f, -9.75f});
    int nW_BrS    = addNavNode(map, {-12.5f, 0.0f, 9.75f});
    int nE_BrN    = addNavNode(map, {12.5f, 0.0f, -9.75f});
    int nE_BrS    = addNavNode(map, {12.5f, 0.0f, 9.75f});
    int nW_OutN   = addNavNode(map, {-20.5f, 0.0f, -9.75f});
    int nW_OutS   = addNavNode(map, {-20.5f, 0.0f, 9.75f});
    int nE_OutN   = addNavNode(map, {20.5f, 0.0f, -9.75f});
    int nE_OutS   = addNavNode(map, {20.5f, 0.0f, 9.75f});
    int nW_CorN   = addNavNode(map, {-29.0f, 0.0f, -31.5f});   // AmmoPack
    int nW_CorS   = addNavNode(map, {-31.0f, 0.0f, 31.5f});
    int nE_CorN   = addNavNode(map, {31.0f, 0.0f, -31.5f});
    int nE_CorS   = addNavNode(map, {29.0f, 0.0f, 31.5f});     // AmmoPack
    int nW_EdgeS  = addNavNode(map, {-32.0f, 0.0f, 0.0f});
    int nE_EdgeN  = addNavNode(map, {32.0f, 0.0f, 0.0f});
    int nW_EdgeSW = addNavNode(map, {-32.0f, 0.0f, 9.75f});
    int nE_EdgeNE = addNavNode(map, {32.0f, 0.0f, -9.75f});

    // 4 Dockyard Jump Pads
    int nJP_NW    = addNavNode(map, {-11.5f, 0.10f, -21.0f});
    int nJP_NE    = addNavNode(map, {11.5f, 0.10f, -21.0f});
    int nJP_SW    = addNavNode(map, {-11.5f, 0.10f, 21.0f});
    int nJP_SE    = addNavNode(map, {11.5f, 0.10f, 21.0f});

    // 4 Container Ramp Bases & Mid-Steps (y = 0 -> 3.2)
    int nCR_NW_B  = addNavNode(map, {-18.5f, 0.0f, -34.2f});
    int nCR_NW_M  = addNavNode(map, {-18.5f, 1.90f, -30.2f});
    int nCR_NE_B  = addNavNode(map, {18.5f, 0.0f, -34.2f});
    int nCR_NE_M  = addNavNode(map, {18.5f, 1.90f, -30.2f});
    int nCR_SW_B  = addNavNode(map, {-18.5f, 0.0f, 34.2f});
    int nCR_SW_M  = addNavNode(map, {-18.5f, 1.90f, 30.2f});
    int nCR_SE_B  = addNavNode(map, {18.5f, 0.0f, 34.2f});
    int nCR_SE_M  = addNavNode(map, {18.5f, 1.90f, 30.2f});

    // Container Rooftop Network (y = 3.2)
    int nCt_NW    = addNavNode(map, {-18.5f, 3.2f, -24.5f});
    int nCt_NW_C  = addNavNode(map, {-18.5f, 3.2f, -21.0f});   // WeaponPlasma
    int nCt_NW_S  = addNavNode(map, {-24.5f, 3.2f, -17.0f});
    int nCt_NE    = addNavNode(map, {18.5f, 3.2f, -24.5f});
    int nCt_NE_C  = addNavNode(map, {18.5f, 3.2f, -21.0f});    // WeaponGrenade
    int nCt_NE_S  = addNavNode(map, {24.5f, 3.2f, -17.0f});
    int nCt_SW    = addNavNode(map, {-18.5f, 3.2f, 24.5f});
    int nCt_SW_C  = addNavNode(map, {-18.5f, 3.2f, 21.0f});    // WeaponFlak
    int nCt_SW_N  = addNavNode(map, {-24.5f, 3.2f, 17.0f});
    int nCt_SE    = addNavNode(map, {18.5f, 3.2f, 24.5f});
    int nCt_SE_C  = addNavNode(map, {18.5f, 3.2f, 21.0f});     // WeaponLightning
    int nCt_SE_N  = addNavNode(map, {24.5f, 3.2f, 17.0f});
    int nCt_W     = addNavNode(map, {-26.0f, 3.2f, 0.0f});     // ActiveRepulsor
    int nCt_E     = addNavNode(map, {26.0f, 3.2f, 0.0f});      // ActiveGravSlam
    int nCt_W_N   = addNavNode(map, {-24.5f, 3.2f, -5.0f});
    int nCt_W_S   = addNavNode(map, {-24.5f, 3.2f, 5.0f});
    int nCt_E_N   = addNavNode(map, {24.5f, 3.2f, -5.0f});
    int nCt_E_S   = addNavNode(map, {24.5f, 3.2f, 5.0f});

    // 2 Crane Stair-Towers (y = 0 -> 7.2)
    int nCS_W_B   = addNavNode(map, {-32.9f, 0.0f, -29.2f});
    int nCS_W_M   = addNavNode(map, {-32.9f, 3.90f, -19.5f});
    int nCS_W_T   = addNavNode(map, {-32.9f, 7.2f, -9.5f});
    int nCS_E_B   = addNavNode(map, {32.9f, 0.0f, 29.2f});
    int nCS_E_M   = addNavNode(map, {32.9f, 3.90f, 19.5f});
    int nCS_E_T   = addNavNode(map, {32.9f, 7.2f, 9.5f});

    // Overhead Gantry Cranes & Cross-Walk (y = 7.2)
    int nGn_NW    = addNavNode(map, {-24.0f, 7.2f, -9.5f});    // WeaponRailgun
    int nGn_N_JW  = addNavNode(map, {-17.0f, 7.2f, -9.5f});    // NW JP landing
    int nGn_NC    = addNavNode(map, {0.0f, 7.2f, -9.5f});      // MegaArmor
    int nGn_N_EX  = addNavNode(map, {12.5f, 7.2f, -9.5f});     // South Teleporter exit
    int nGn_N_JE  = addNavNode(map, {17.0f, 7.2f, -9.5f});     // NE JP landing
    int nGn_NE    = addNavNode(map, {25.0f, 7.2f, -9.5f});
    int nGn_SW    = addNavNode(map, {-25.0f, 7.2f, 9.5f});
    int nGn_S_JW  = addNavNode(map, {-17.0f, 7.2f, 9.5f});     // SW JP landing
    int nGn_S_EX  = addNavNode(map, {-12.5f, 7.2f, 9.5f});     // North Teleporter exit
    int nGn_SC    = addNavNode(map, {0.0f, 7.2f, 9.5f});
    int nGn_S_JE  = addNavNode(map, {17.0f, 7.2f, 9.5f});      // SE JP landing
    int nGn_SE    = addNavNode(map, {24.0f, 7.2f, 9.5f});      // WeaponIonLance
    int nGn_Mid   = addNavNode(map, {0.0f, 7.2f, 0.0f});       // QuadDamage / WeaponNova

    // Ground Drydock Bridges & Yard Lane Links
    addBiLink(map, nBr_C, nW_Mid);
    addBiLink(map, nBr_C, nE_Mid);
    addBiLink(map, nBr_N, nW_BrN);
    addBiLink(map, nBr_N, nE_BrN);
    addBiLink(map, nBr_S, nW_BrS);
    addBiLink(map, nBr_S, nE_BrS);

    addBiLink(map, nW_Mid, nW_BrN);
    addBiLink(map, nW_Mid, nW_BrS);
    addBiLink(map, nW_Mid, nW_OutN);
    addBiLink(map, nW_Mid, nW_OutS);
    addBiLink(map, nW_BrN, nW_OutN);
    addBiLink(map, nW_BrS, nW_OutS);

    addBiLink(map, nE_Mid, nE_BrN);
    addBiLink(map, nE_Mid, nE_BrS);
    addBiLink(map, nE_Mid, nE_OutN);
    addBiLink(map, nE_Mid, nE_OutS);
    addBiLink(map, nE_BrN, nE_OutN);
    addBiLink(map, nE_BrS, nE_OutS);

    // Yard <-> Jump Pads <-> North & South Quays
    addBiLink(map, nW_BrN, nJP_NW);
    addBiLink(map, nE_BrN, nJP_NE);
    addBiLink(map, nW_BrS, nJP_SW);
    addBiLink(map, nE_BrS, nJP_SE);
    addBiLink(map, nJP_NW, nQuay_N);
    addBiLink(map, nJP_NE, nQuay_N);
    addBiLink(map, nJP_SW, nQuay_S);
    addBiLink(map, nJP_SE, nQuay_S);
    addBiLink(map, nQuay_N, nTele_N);
    addBiLink(map, nQuay_S, nTele_S);

    // North & South Quay <-> Container Ramp Bases & Harbor Corners
    addBiLink(map, nQuay_N, nCR_NW_B);
    addBiLink(map, nQuay_N, nCR_NE_B);
    addBiLink(map, nCR_NW_B, nW_CorN);
    addBiLink(map, nCR_NE_B, nE_CorN);
    addBiLink(map, nW_CorN, nCS_W_B);

    addBiLink(map, nQuay_S, nCR_SW_B);
    addBiLink(map, nQuay_S, nCR_SE_B);
    addBiLink(map, nCR_SW_B, nW_CorS);
    addBiLink(map, nCR_SE_B, nE_CorS);
    addBiLink(map, nE_CorS, nCS_E_B);

    // Outer West & East Harbor Perimeter Lanes (cleanly routing around mid-flank containers!)
    addBiLink(map, nW_CorS, nW_EdgeSW);
    addBiLink(map, nW_EdgeSW, nW_EdgeS);
    addBiLink(map, nW_EdgeSW, nW_OutS);
    addBiLink(map, nE_CorN, nE_EdgeNE);
    addBiLink(map, nE_EdgeNE, nE_EdgeN);
    addBiLink(map, nE_EdgeNE, nE_OutN);

    // 4 Container Loading Ramps (Ground <-> Container Rooftops y = 3.2)
    addBiLink(map, nCR_NW_B, nCR_NW_M);
    addBiLink(map, nCR_NW_M, nCt_NW);
    addBiLink(map, nCR_NE_B, nCR_NE_M);
    addBiLink(map, nCR_NE_M, nCt_NE);
    addBiLink(map, nCR_SW_B, nCR_SW_M);
    addBiLink(map, nCR_SW_M, nCt_SW);
    addBiLink(map, nCR_SE_B, nCR_SE_M);
    addBiLink(map, nCR_SE_M, nCt_SE);

    // Container Rooftop & Catwalk Network (y = 3.2)
    addBiLink(map, nCt_NW, nCt_NW_C);
    addBiLink(map, nCt_NW_C, nCt_NW_S);
    addBiLink(map, nCt_NW_S, nCt_W_N);
    addBiLink(map, nCt_W_N, nCt_W);
    addBiLink(map, nCt_W, nCt_W_S);
    addBiLink(map, nCt_W_S, nCt_SW_N);
    addBiLink(map, nCt_SW_N, nCt_SW_C);
    addBiLink(map, nCt_SW_C, nCt_SW);

    addBiLink(map, nCt_NE, nCt_NE_C);
    addBiLink(map, nCt_NE_C, nCt_NE_S);
    addBiLink(map, nCt_NE_S, nCt_E_N);
    addBiLink(map, nCt_E_N, nCt_E);
    addBiLink(map, nCt_E, nCt_E_S);
    addBiLink(map, nCt_E_S, nCt_SE_N);
    addBiLink(map, nCt_SE_N, nCt_SE_C);
    addBiLink(map, nCt_SE_C, nCt_SE);

    // 2 Crane Stair-Towers (Ground <-> Overhead Gantry Cranes y = 7.2)
    addBiLink(map, nCS_W_B, nCS_W_M);
    addBiLink(map, nCS_W_M, nCS_W_T);
    addBiLink(map, nCS_W_T, nGn_NW);
    addBiLink(map, nCS_E_B, nCS_E_M);
    addBiLink(map, nCS_E_M, nCS_E_T);
    addBiLink(map, nCS_E_T, nGn_SE);

    // Overhead Gantry Crane Walkways & Cross-Walk (y = 7.2)
    addBiLink(map, nGn_NW, nGn_N_JW);
    addBiLink(map, nGn_N_JW, nGn_NC);
    addBiLink(map, nGn_NC, nGn_N_EX);
    addBiLink(map, nGn_N_EX, nGn_N_JE);
    addBiLink(map, nGn_N_JE, nGn_NE);

    addBiLink(map, nGn_SW, nGn_S_JW);
    addBiLink(map, nGn_S_JW, nGn_S_EX);
    addBiLink(map, nGn_S_EX, nGn_SC);
    addBiLink(map, nGn_SC, nGn_S_JE);
    addBiLink(map, nGn_S_JE, nGn_SE);

    addBiLink(map, nGn_NC, nGn_Mid);
    addBiLink(map, nGn_Mid, nGn_SC);

    // 4 Dockyard Jump Pad Arcs -> Overhead Gantry Cranes
    addNavLink(map, nJP_NW, nGn_N_JW, true, false, false);
    addNavLink(map, nJP_NE, nGn_N_JE, true, false, false);
    addNavLink(map, nJP_SW, nGn_S_JW, true, false, false);
    addNavLink(map, nJP_SE, nGn_S_JE, true, false, false);

    // 2 Cargo Teleporter Warps (Quays -> Opposite Gantry Cranes)
    addNavLink(map, nTele_N, nGn_S_EX, false, true, false);
    addNavLink(map, nTele_S, nGn_N_EX, false, true, false);

    // Fast Tactical Drop-Downs (Gantry -> Containers/Yard, Containers -> Yard)
    addNavLink(map, nGn_NE, nCt_E_N, false, false, false, 0.85f);
    addNavLink(map, nGn_SW, nCt_W_S, false, false, false, 0.85f);
    addNavLink(map, nGn_N_JW, nW_Mid, false, false, false, 0.85f);
    addNavLink(map, nGn_N_JE, nE_Mid, false, false, false, 0.85f);
    addNavLink(map, nGn_S_JW, nW_Mid, false, false, false, 0.85f);
    addNavLink(map, nGn_S_JE, nE_Mid, false, false, false, 0.85f);
    addNavLink(map, nCt_NW_C, nJP_NW, false, false, false, 0.85f);
    addNavLink(map, nCt_NE_C, nJP_NE, false, false, false, 0.85f);
    addNavLink(map, nCt_SW_C, nJP_SW, false, false, false, 0.85f);
    addNavLink(map, nCt_SE_C, nJP_SE, false, false, false, 0.85f);
    addNavLink(map, nCt_W, nW_Mid, false, false, false, 0.85f);
    addNavLink(map, nCt_E, nE_Mid, false, false, false, 0.85f);

    return map;
}

// ============================================================================
// MAP 6: TWIN BASTIONS [CTF] (Mirrored Space-Fortresses & Dual Sky-Bridges!)
// ============================================================================

ArenaMap buildTwinBastionsArena() {
    ArenaMap map;
    map.id = MapId::TwinBastions;
    map.name = "TWIN BASTIONS [CTF]";
    map.openSky = true;
    map.voidKillY = -12.0f;
    map.isCtfMap = true;
    map.redFlagPos = {0.0f, 0.0f, -34.0f};
    map.blueFlagPos = {0.0f, 0.0f, 34.0f};
    map.skyHorizonColor = {0.14f, 0.10f, 0.30f};
    map.skyZenithColor = {0.02f, 0.02f, 0.07f};
    map.ambientColor = {0.36f, 0.36f, 0.48f};
    map.fogColor = {0.07f, 0.05f, 0.16f};
    map.fogStart = 42.0f;
    map.fogEnd = 152.0f;
    map.mapMin = {-30.0f, -12.0f, -44.0f};
    map.mapMax = {30.0f, 26.0f, 44.0f};

    map.brushes.reserve(280);

    // ------------------------------------------------------------------------
    // 1. MIRRORED RED (-Z) & BLUE (+Z) SPACE FORTRESSES (z ∈ [±18, ±40])
    // ------------------------------------------------------------------------
    for (int side : {-1, 1}) {
        const float s = static_cast<float>(side);
        const bool isRed = (side < 0);
        const TexId teamTrim = isRed ? TexId::TrimOrange : TexId::TrimCyan;
        const Vec3 trimTint  = isRed ? Vec3{1.0f, 0.32f, 0.18f} : Vec3{0.20f, 0.94f, 1.0f};
        const Vec3 baseTint  = isRed ? Vec3{0.96f, 0.90f, 0.92f} : Vec3{0.88f, 0.94f, 1.00f};
        const Vec3 darkTint  = isRed ? Vec3{0.86f, 0.78f, 0.82f} : Vec3{0.78f, 0.86f, 0.94f};

        auto zSpan = [s](float a, float b) -> std::pair<float, float> {
            float za = s * a;
            float zb = s * b;
            return {std::min(za, zb), std::max(za, zb)};
        };

        // Main Fortress Floating Deck (x ∈ [-18.5, 18.5], z ∈ [±18.0, ±40.0], y = 0.0)
        auto [dZ0, dZ1] = zSpan(18.0f, 40.0f);
        addBrush(map, {-18.5f, -1.6f, dZ0}, {18.5f, 0.0f, dZ1},
                 TexId::FloorTile, TexId::ObsidianRune, TexId::CeilingPanel, baseTint, 0.30f);

        // Deep Space-Citadel Anti-Grav Keel plunging into the starlit void
        auto [kZ0, kZ1] = zSpan(22.0f, 37.0f);
        addBrush(map, {-11.5f, -7.8f, kZ0}, {11.5f, -1.6f, kZ1},
                 TexId::ObsidianRune, TexId::ObsidianRune, TexId::ConcreteDark, darkTint, 0.28f);
        addGlowTrim(map, {-7.5f, -8.0f, kZ0 + 1.5f}, {7.5f, -7.76f, kZ1 - 1.5f}, teamTrim, trimTint);

        // Perimeter glowing deck trim
        auto [frZ0, frZ1] = zSpan(17.94f, 18.06f);
        addGlowTrim(map, {-18.5f, -0.45f, frZ0}, {18.5f, -0.10f, frZ1}, teamTrim, trimTint);
        addGlowTrim(map, {-18.56f, -0.45f, dZ0}, {-18.46f, -0.10f, dZ1}, teamTrim, trimTint);
        addGlowTrim(map, {18.46f, -0.45f, dZ0}, {18.56f, -0.10f, dZ1}, teamTrim, trimTint);

        // Flag Dais visual marker pad at (0, 0, s*34.0)
        addGlowTrim(map, {-2.1f, 0.01f, s * 34.0f - 2.1f}, {2.1f, 0.05f, s * 34.0f + 2.1f}, teamTrim, trimTint);

        // Back Citadel Wall (z ∈ [±39.0, ±40.0], y = 0..9.6) + Glowing Team Beacon Stripe
        auto [bwZ0, bwZ1] = zSpan(39.0f, 40.0f);
        addBrush(map, {-18.5f, 0.0f, bwZ0}, {18.5f, 9.6f, bwZ1},
                 TexId::ObsidianRune, TexId::ObsidianRune, TexId::ConcreteDark, darkTint, 0.26f);
        auto [emZ0, emZ1] = zSpan(38.90f, 39.02f);
        addGlowTrim(map, {-2.2f, 0.5f, emZ0}, {2.2f, 8.2f, emZ1}, teamTrim, trimTint);
        addGlowTrim(map, {-17.0f, 3.2f, emZ0}, {17.0f, 3.70f, emZ1}, teamTrim, trimTint);

        // Side Bastion Walls with wide 6.0m Side Overlook Windows (z ∈ [±23.5, ±29.5])
        auto [srZ0, srZ1] = zSpan(29.5f, 39.0f);
        auto [sfZ0, sfZ1] = zSpan(18.0f, 23.5f);
        auto [swZ0, swZ1] = zSpan(23.5f, 29.5f);
        for (float sx : {-1.0f, 1.0f}) {
            float x0 = (sx < 0) ? -18.5f : 17.5f;
            float x1 = (sx < 0) ? -17.5f : 18.5f;
            addBox(map, {x0, 0.0f, srZ0}, {x1, 6.4f, srZ1}, TexId::ObsidianRune, darkTint, 0.30f);
            addBox(map, {x0, 0.0f, sfZ0}, {x1, 6.4f, sfZ1}, TexId::ObsidianRune, darkTint, 0.30f);
            // Low void-safety side curb across the 6m side exit window
            float cx0 = (sx < 0) ? -18.5f : 17.95f;
            float cx1 = (sx < 0) ? -17.95f : 18.5f;
            addBox(map, {cx0, 0.0f, swZ0}, {cx1, 0.85f, swZ1}, TexId::RustPlate, baseTint, 0.50f);
        }

        // Front Gatehouse Pillars flanking the Main Lower Bridge entrance (x ∈ [±5.8, ±8.0])
        auto [gpZ0, gpZ1] = zSpan(18.2f, 20.2f);
        for (float sx : {-1.0f, 1.0f}) {
            float gx0 = (sx < 0) ? -8.0f : 5.8f;
            float gx1 = (sx < 0) ? -5.8f : 8.0f;
            addBrush(map, {gx0, 0.0f, gpZ0}, {gx1, 6.6f, gpZ1},
                     TexId::ObsidianRune, TexId::ObsidianRune, TexId::ObsidianRune, darkTint, 0.34f);
            addGlowTrim(map, {gx0 + 0.45f, 6.6f, gpZ0 + 0.45f}, {gx1 - 0.45f, 7.15f, gpZ1 - 0.45f}, teamTrim, trimTint);
        }
        // Front deck safety curbs between gatehouse and flank ramp mouth
        auto [fcZ0, fcZ1] = zSpan(18.0f, 18.55f);
        addBox(map, {-12.1f, 0.0f, fcZ0}, {-8.0f, 0.55f, fcZ1}, TexId::HazardStripe, baseTint, 0.55f);
        addBox(map, {8.0f, 0.0f, fcZ0}, {12.1f, 0.55f, fcZ1}, TexId::HazardStripe, baseTint, 0.55f);

        // Twin Defensive Cover Pillars inside Flag Courtyard (x ∈ [±3.6, ±5.2], z ∈ [±29.2, ±30.8])
        auto [cpZ0, cpZ1] = zSpan(29.2f, 30.8f);
        for (float sx : {-1.0f, 1.0f}) {
            float px0 = (sx < 0) ? -5.2f : 3.6f;
            float px1 = (sx < 0) ? -3.6f : 5.2f;
            addBrush(map, {px0, 0.0f, cpZ0}, {px1, 4.0f, cpZ1},
                     TexId::ObsidianRune, TexId::ObsidianRune, TexId::ConcreteDark, darkTint, 0.36f);
            addGlowTrim(map, {px0 + 0.45f, 0.5f, cpZ0 - 0.05f}, {px1 - 0.45f, 3.6f, cpZ1 + 0.05f}, teamTrim, trimTint);
        }

        // Mid Battlement Deck (y = 4.6, slab 4.0..4.6)
        auto [mbZ0, mbZ1] = zSpan(32.5f, 39.0f);
        addBrush(map, {-17.5f, 4.0f, mbZ0}, {17.5f, 4.6f, mbZ1},
                 TexId::FloorTile, TexId::RustPlate, TexId::CeilingPanel, baseTint, 0.34f);

        // Forward Left & Right Battlement Wings (x ∈ [±10.0, ±17.5], z ∈ [±19.5, ±32.5])
        auto [mwZ0, mwZ1] = zSpan(19.5f, 32.5f);
        addBrush(map, {-17.5f, 4.0f, mwZ0}, {-10.0f, 4.6f, mwZ1},
                 TexId::MetalGrate, TexId::RustPlate, TexId::CeilingPanel, baseTint, 0.36f);
        addBrush(map, {10.0f, 4.0f, mwZ0}, {17.5f, 4.6f, mwZ1},
                 TexId::MetalGrate, TexId::RustPlate, TexId::CeilingPanel, baseTint, 0.36f);

        // Mid Battlement glow strips & low forward peek parapets
        auto [mtZ0, mtZ1] = zSpan(32.44f, 32.56f);
        addGlowTrim(map, {-10.0f, 4.10f, mtZ0}, {10.0f, 4.44f, mtZ1}, teamTrim, trimTint);
        auto [wpZ0, wpZ1] = zSpan(19.5f, 20.0f);
        addBox(map, {-16.0f, 4.6f, wpZ0}, {-11.5f, 5.55f, wpZ1}, TexId::RustPlate, baseTint, 0.50f);
        addBox(map, {11.5f, 4.6f, wpZ0}, {16.0f, 5.55f, wpZ1}, TexId::RustPlate, baseTint, 0.50f);

        // Climbable Twin Interior Stairs (y = 0.0 -> 4.6, 13 steps: rise 0.354m <= 0.38m, depth 0.808m!)
        addStairZ(map, -10.0f, -7.2f, s * 22.0f, s * 32.5f, 0.0f, 4.6f, 13, true, 0.55f,
                  TexId::MetalGrate, TexId::ConcreteDark, baseTint);
        addStairZ(map, 7.2f, 10.0f, s * 22.0f, s * 32.5f, 0.0f, 4.6f, 13, true, 0.55f,
                  TexId::MetalGrate, TexId::ConcreteDark, baseTint);

        // Upper Sniper Spire (y = 9.0, slab 8.4..9.0, x ∈ [-5.5, 5.5], z ∈ [±33.0, ±39.0])
        auto [spZ0, spZ1] = zSpan(33.0f, 39.0f);
        addBrush(map, {-5.5f, 8.4f, spZ0}, {5.5f, 9.0f, spZ1},
                 TexId::MetalGrate, TexId::HazardStripe, TexId::CeilingPanel, baseTint, 0.38f);
        auto [stZ0, stZ1] = zSpan(32.94f, 33.06f);
        addGlowTrim(map, {-5.5f, 8.52f, stZ0}, {5.5f, 8.86f, stZ1}, teamTrim, trimTint);

        // Twin Spire Support Columns (y = 4.6..8.4)
        auto [scZ0, scZ1] = zSpan(34.0f, 35.2f);
        addBox(map, {-5.4f, 4.6f, scZ0}, {-4.2f, 8.4f, scZ1}, TexId::ObsidianRune, darkTint, 0.38f);
        addBox(map, {4.2f, 4.6f, scZ0}, {5.4f, 8.4f, scZ1}, TexId::ObsidianRune, darkTint, 0.38f);

        // Towering Iconic Twin Sniper Spire Finials (y = 9.0..16.8) with glowing beacon tips!
        auto [fnZ0, fnZ1] = zSpan(38.0f, 39.0f);
        for (float sx : {-1.0f, 1.0f}) {
            float fx0 = (sx < 0) ? -5.6f : 4.4f;
            float fx1 = (sx < 0) ? -4.4f : 5.6f;
            addBrush(map, {fx0, 9.0f, fnZ0}, {fx1, 16.5f, fnZ1},
                     TexId::ObsidianRune, TexId::ObsidianRune, TexId::ObsidianRune, darkTint, 0.34f);
            addGlowTrim(map, {fx0 + 0.25f, 16.5f, fnZ0 + 0.15f}, {fx1 - 0.25f, 17.5f, fnZ1 - 0.15f}, teamTrim, trimTint);
        }

        // Front Sniper Spire Parapet (with center drop-down gap x ∈ [-1.6, 1.6])
        auto [ppZ0, ppZ1] = zSpan(33.0f, 33.45f);
        addBox(map, {-5.5f, 9.0f, ppZ0}, {-1.6f, 9.85f, ppZ1}, TexId::RustPlate, baseTint, 0.50f);
        addBox(map, {1.6f, 9.0f, ppZ0}, {5.5f, 9.85f, ppZ1}, TexId::RustPlate, baseTint, 0.50f);
    }

    // ------------------------------------------------------------------------
    // 2. SWEEPING DUAL-LEVEL CENTRAL SKY-BRIDGES (z ∈ [-18, 18])
    // ------------------------------------------------------------------------
    // Wide Main Lower Bridge (x ∈ [-5.5, 5.5], z ∈ [-18.0, 18.0], y = 0.0)
    addBrush(map, {-5.5f, -1.2f, -18.0f}, {5.5f, 0.0f, 18.0f},
             TexId::FloorTile, TexId::ObsidianRune, TexId::CeilingPanel, {0.93f, 0.94f, 0.98f}, 0.34f);
    addGlowTrim(map, {-5.56f, -0.35f, -18.0f}, {-5.46f, -0.05f, 0.0f}, TexId::TrimOrange, {1.0f, 0.35f, 0.18f});
    addGlowTrim(map, {5.46f, -0.35f, -18.0f},  {5.56f, -0.05f, 0.0f},  TexId::TrimOrange, {1.0f, 0.35f, 0.18f});
    addGlowTrim(map, {-5.56f, -0.35f, 0.0f},   {-5.46f, -0.05f, 18.0f},TexId::TrimCyan,   {0.20f, 0.94f, 1.0f});
    addGlowTrim(map, {5.46f, -0.35f, 0.0f},    {5.56f, -0.05f, 18.0f}, TexId::TrimCyan,   {0.20f, 0.94f, 1.0f});

    // Offset Tactical Bridge Cover Monoliths (break up cross-map spawn snipes, keep wide lane!)
    addBrush(map, {-3.2f, 0.0f, -6.5f}, {-1.6f, 3.0f, -4.7f},
             TexId::ObsidianRune, TexId::ObsidianRune, TexId::ConcreteDark, {0.90f, 0.86f, 0.92f}, 0.40f);
    addGlowTrim(map, {-2.75f, 0.4f, -6.56f}, {-2.05f, 2.7f, -6.46f}, TexId::TrimOrange, {1.0f, 0.38f, 0.20f});
    addBrush(map, {1.6f, 0.0f, 4.7f}, {3.2f, 3.0f, 6.5f},
             TexId::ObsidianRune, TexId::ObsidianRune, TexId::ConcreteDark, {0.86f, 0.90f, 0.96f}, 0.40f);
    addGlowTrim(map, {2.05f, 0.4f, 6.46f}, {2.75f, 2.7f, 6.56f}, TexId::TrimCyan, {0.20f, 0.94f, 1.0f});

    // Upper Center Overpass (x ∈ [-4.2, 4.2], z ∈ [-10.0, 10.0], y = 5.2, slab 4.6..5.2)
    addBrush(map, {-4.2f, 4.6f, -10.0f}, {4.2f, 5.2f, 10.0f},
             TexId::MetalGrate, TexId::HazardStripe, TexId::CeilingPanel, {0.96f, 0.95f, 1.0f}, 0.38f);
    addGlowTrim(map, {-4.26f, 4.74f, -10.0f}, {-4.18f, 5.06f, 0.0f},  TexId::TrimOrange, {1.0f, 0.36f, 0.20f});
    addGlowTrim(map, {4.18f, 4.74f, -10.0f},  {4.26f, 5.06f, 0.0f},   TexId::TrimOrange, {1.0f, 0.36f, 0.20f});
    addGlowTrim(map, {-4.26f, 4.74f, 0.0f},   {-4.18f, 5.06f, 10.0f}, TexId::TrimCyan,   {0.20f, 0.94f, 1.0f});
    addGlowTrim(map, {4.18f, 4.74f, 0.0f},    {4.26f, 5.06f, 10.0f},  TexId::TrimCyan,   {0.20f, 0.94f, 1.0f});

    // 4 Sleek Outer Overpass Support Piers (sitting on bridge rims, keeping center 8.4m clear!)
    for (float sx : {-1.0f, 1.0f}) {
        for (float sz : {-1.0f, 1.0f}) {
            float px0 = (sx < 0) ? -5.4f : 4.2f;
            float px1 = (sx < 0) ? -4.2f : 5.4f;
            float pz0 = (sz < 0) ? -9.4f : 8.0f;
            float pz1 = (sz < 0) ? -8.0f : 9.4f;
            addBrush(map, {px0, 0.0f, pz0}, {px1, 4.6f, pz1},
                     TexId::ConcreteDark, TexId::ObsidianRune, TexId::ConcreteDark, {0.86f, 0.86f, 0.94f}, 0.38f);
        }
    }
    // Overpass side cover curbs (with open center landing zone z ∈ [-2.5, 2.5] for flank jump pads!)
    addBox(map, {-4.2f, 5.2f, -7.5f}, {-3.85f, 5.95f, -2.5f}, TexId::RustPlate, {0.94f, 0.92f, 0.96f}, 0.50f);
    addBox(map, {-4.2f, 5.2f, 2.5f},  {-3.85f, 5.95f, 7.5f},  TexId::RustPlate, {0.92f, 0.94f, 0.98f}, 0.50f);
    addBox(map, {3.85f, 5.2f, -7.5f}, {4.2f, 5.95f, -2.5f},   TexId::RustPlate, {0.94f, 0.92f, 0.96f}, 0.50f);
    addBox(map, {3.85f, 5.2f, 2.5f},  {4.2f, 5.95f, 7.5f},    TexId::RustPlate, {0.92f, 0.94f, 0.98f}, 0.50f);

    // ------------------------------------------------------------------------
    // 3. TWO SLEEK FLANK CATWALK LANES (x = ±14.5, y = 2.4) + STEPPED RAMPS
    // ------------------------------------------------------------------------
    for (float sx : {-1.0f, 1.0f}) {
        float x0 = sx * 14.5f - 2.3f;
        float x1 = sx * 14.5f + 2.3f;
        // Elevated Flank Catwalk Deck (z ∈ [-12.5, 12.5], y = 2.4)
        addBrush(map, {x0, 1.8f, -12.5f}, {x1, 2.4f, 12.5f},
                 TexId::MetalGrate, TexId::ObsidianRune, TexId::CeilingPanel, {0.92f, 0.94f, 0.98f}, 0.38f);
        addGlowTrim(map, {x0 - 0.04f, 1.94f, -12.5f}, {x1 + 0.04f, 2.24f, 0.0f},  TexId::TrimOrange, {1.0f, 0.36f, 0.20f});
        addGlowTrim(map, {x0 - 0.04f, 1.94f, 0.0f},   {x1 + 0.04f, 2.24f, 12.5f}, TexId::TrimCyan,   {0.20f, 0.94f, 1.0f});

        // Stepped Flank Ramps seamlessly connecting each Fortress Deck (z=±18.5, y=0) -> Catwalk (z=±12.5, y=2.4)
        // 8 steps: rise = 0.30m, depth = 0.75m!
        addStairZ(map, x0, x1, -18.5f, -12.5f, 0.0f, 2.4f, 8, false, 0.60f,
                  TexId::MetalGrate, TexId::RustPlate, {0.94f, 0.92f, 0.96f});
        addStairZ(map, x0, x1, 18.5f, 12.5f, 0.0f, 2.4f, 8, false, 0.60f,
                  TexId::MetalGrate, TexId::RustPlate, {0.92f, 0.94f, 0.98f});

        // Sleek outer sniper-cover shields along outer catwalk rim (leaves 3.9m running lane!)
        float sx0 = (sx < 0) ? x0 : (x1 - 0.65f);
        float sx1 = (sx < 0) ? (x0 + 0.65f) : x1;
        addBox(map, {sx0, 2.4f, -7.5f}, {sx1, 4.35f, -5.5f}, TexId::ObsidianRune, {0.90f, 0.88f, 0.95f}, 0.45f);
        addBox(map, {sx0, 2.4f, 5.5f},  {sx1, 4.35f, 7.5f},  TexId::ObsidianRune, {0.88f, 0.92f, 0.96f}, 0.45f);
    }

    // ------------------------------------------------------------------------
    // 4. 6 BALLISTICALLY VERIFIED SPACE-FORTRESS JUMP PADS
    // ------------------------------------------------------------------------
    // 2x Base Mid Battlement -> Upper Sniper Spires
    addVerifiedJumpPad(map, {-13.5f, 4.6f, -28.0f}, {-1.8f, 9.0f, -35.8f}, 2.6f, {1.0f, 0.42f, 0.20f});
    addVerifiedJumpPad(map, {13.5f, 4.6f, 28.0f},   {1.8f, 9.0f, 35.8f},   2.6f, {0.20f, 0.94f, 1.0f});

    // 2x Main Lower Bridge -> Upper Center Overpass
    addVerifiedJumpPad(map, {0.0f, 0.0f, -13.0f}, {0.0f, 5.2f, -6.2f}, 2.6f, {1.0f, 0.55f, 0.20f});
    addVerifiedJumpPad(map, {0.0f, 0.0f, 13.0f},  {0.0f, 5.2f, 6.2f},  2.6f, {0.20f, 0.94f, 1.0f});

    // 2x Flank Catwalk Mids -> Upper Center Overpass
    addVerifiedJumpPad(map, {-14.5f, 2.4f, 0.0f}, {-2.2f, 5.2f, 0.0f}, 3.0f, {1.0f, 0.48f, 0.85f});
    addVerifiedJumpPad(map, {14.5f, 2.4f, 0.0f},  {2.2f, 5.2f, 0.0f},  3.0f, {0.30f, 0.95f, 0.88f});

    // ------------------------------------------------------------------------
    // 5. TWIN CROSS-FIELD PORTALS (Base Rear Corner -> Opposite Flank Catwalk)
    // ------------------------------------------------------------------------
    {
        Teleporter tRed;
        tRed.entryPos = {-14.5f, 0.0f, -36.5f};
        tRed.radius = 1.30f;
        tRed.exitPos = {14.5f, 2.4f, 9.2f};
        tRed.exitYaw = yawToward(tRed.exitPos.x, tRed.exitPos.z, 0.0f, 18.0f);
        tRed.color = {1.0f, 0.36f, 0.20f};
        addTeleporterArch(map, tRed.entryPos, tRed.exitPos, tRed.color, true);
        map.teleporters.push_back(tRed);

        Teleporter tBlue;
        tBlue.entryPos = {14.5f, 0.0f, 36.5f};
        tBlue.radius = 1.30f;
        tBlue.exitPos = {-14.5f, 2.4f, -9.2f};
        tBlue.exitYaw = yawToward(tBlue.exitPos.x, tBlue.exitPos.z, 0.0f, -18.0f);
        tBlue.color = {0.20f, 0.94f, 1.0f};
        addTeleporterArch(map, tBlue.entryPos, tBlue.exitPos, tBlue.color, true);
        map.teleporters.push_back(tBlue);
    }

    // ------------------------------------------------------------------------
    // 6. CLEAN, SPREAD-OUT V6 PICKUPS (All 11 Weapons + Grapple & Double-Jump!)
    // ------------------------------------------------------------------------
    // 11 Spread-Out Weapons (Shotgun, Desert Eagle & Rift Katana are ALL pickups!)
    addPickupItem(map, PickupType::WeaponNova,        {0.0f, 6.10f, 4.5f},    28.0f); // Upper Overpass South
    addPickupItem(map, PickupType::WeaponRailgun,     {0.0f, 9.85f, -36.0f},  14.0f); // RED Upper Sniper Spire
    addPickupItem(map, PickupType::WeaponIonLance,    {0.0f, 9.85f, 36.0f},   14.0f); // BLUE Upper Sniper Spire
    addPickupItem(map, PickupType::WeaponShotgun,     {-13.5f, 5.45f, -23.5f},14.0f); // RED West Battlement Wing
    addPickupItem(map, PickupType::WeaponDesertEagle, {13.5f, 5.45f, -23.5f}, 14.0f); // RED East Battlement Wing
    addPickupItem(map, PickupType::WeaponSword,       {0.0f, 0.85f, 8.8f},    14.0f); // Main Lower Bridge South-Mid
    addPickupItem(map, PickupType::WeaponGrenade,     {13.5f, 5.45f, 23.5f},  14.0f); // BLUE East Battlement Wing
    addPickupItem(map, PickupType::WeaponRocket,      {-14.5f, 3.25f, -4.5f}, 14.0f); // West Flank Catwalk North
    addPickupItem(map, PickupType::WeaponPlasma,      {14.5f, 3.25f, 4.5f},   14.0f); // East Flank Catwalk South
    addPickupItem(map, PickupType::WeaponLightning,   {0.0f, 5.45f, -36.0f},  14.0f); // RED Rear Mid Battlement
    addPickupItem(map, PickupType::WeaponFlak,        {0.0f, 5.45f, 36.0f},   14.0f); // BLUE Rear Mid Battlement

    // 3 Spread-Out Active Ability Pickups (Grapple + Double-Jump + Repulsor)
    addPickupItem(map, PickupType::ActiveRepulsor,    {-13.5f, 5.45f, 24.0f}, 22.0f); // BLUE West Battlement Wing
    addPickupItem(map, PickupType::ActiveGrapple,     {-14.5f, 3.25f, 4.5f},  22.0f); // West Flank Catwalk South
    addPickupItem(map, PickupType::ActiveDoubleJump,  {14.5f, 3.25f, -4.5f},  22.0f); // East Flank Catwalk North

    // 7 Sparse Essential Sustains & Major Powerups
    addPickupItem(map, PickupType::MegaArmor,       {0.0f, 6.05f, -4.5f},   28.0f); // Upper Overpass North
    addPickupItem(map, PickupType::QuadDamage,      {0.0f, 6.20f, 0.0f},    30.0f, true); // Upper Overpass Surge
    addPickupItem(map, PickupType::MegaHealth,      {0.0f, 0.85f, 0.0f},    30.0f); // Main Lower Bridge Center!
    addPickupItem(map, PickupType::HealthSmall,     {13.5f, 0.85f, -35.5f}, 16.0f); // RED Base East Vault
    addPickupItem(map, PickupType::HealthSmall,     {-13.5f, 0.85f, 35.5f}, 16.0f); // BLUE Base West Vault
    addPickupItem(map, PickupType::AmmoPack,        {13.5f, 0.85f, -26.5f}, 14.0f); // RED East Lower Hall
    addPickupItem(map, PickupType::AmmoPack,        {-13.5f, 0.85f, 26.5f}, 14.0f); // BLUE West Lower Hall

    // ------------------------------------------------------------------------
    // 7. 12 TEAM-TAGGED FORTRESS SPAWNS (6 RED team=1, 6 BLUE team=2)
    // ------------------------------------------------------------------------
    auto addSpawn = [&](float x, float y, float z, int team) {
        map.spawns.push_back({{x, y, z}, yawToward(x, z, 0.0f, 0.0f), team});
    };

    // 6 RED Fortress Spawns (team = 1)
    addSpawn(-3.2f, 0.05f, -36.8f, 1);
    addSpawn(3.2f, 0.05f, -36.8f, 1);
    addSpawn(-13.5f, 0.05f, -26.5f, 1);
    addSpawn(0.0f, 0.05f, -24.5f, 1);
    addSpawn(-8.5f, 4.65f, -36.0f, 1);
    addSpawn(8.5f, 4.65f, -36.0f, 1);

    // 6 BLUE Fortress Spawns (team = 2)
    addSpawn(-3.2f, 0.05f, 36.8f, 2);
    addSpawn(3.2f, 0.05f, 36.8f, 2);
    addSpawn(13.5f, 0.05f, 26.5f, 2);
    addSpawn(0.0f, 0.05f, 24.5f, 2);
    addSpawn(-8.5f, 4.65f, 36.0f, 2);
    addSpawn(8.5f, 4.65f, 36.0f, 2);

    // ------------------------------------------------------------------------
    // 8. 100% VOID-SAFE, STRONGLY CONNECTED 3D CTF NAV GRAPH (68 nodes!)
    // ------------------------------------------------------------------------
    // RED Fortress Ground (y = 0.0)
    int nR_Flag    = addNavNode(map, {0.0f, 0.0f, -34.0f});
    int nR_RearW   = addNavNode(map, {-6.0f, 0.0f, -35.8f});
    int nR_RearE   = addNavNode(map, {6.0f, 0.0f, -35.8f});
    int nR_PreTele = addNavNode(map, {-14.5f, 0.0f, -33.2f});  // Portal approach along Z
    int nR_Tele    = addNavNode(map, {-14.5f, 0.0f, -36.5f});  // Portal -> East Flank
    int nR_VaultE  = addNavNode(map, {13.5f, 0.0f, -35.5f});   // HealthSmall
    int nR_HallW   = addNavNode(map, {-13.8f, 0.0f, -26.5f});
    int nR_HallE   = addNavNode(map, {13.8f, 0.0f, -26.5f});   // AmmoPack
    int nR_CourtC  = addNavNode(map, {0.0f, 0.0f, -24.5f});
    int nR_Gate    = addNavNode(map, {0.0f, 0.0f, -19.2f});
    int nR_FlkW    = addNavNode(map, {-14.5f, 0.0f, -19.2f});
    int nR_FlkE    = addNavNode(map, {14.5f, 0.0f, -19.2f});
    int nR_StBW    = addNavNode(map, {-8.6f, 0.0f, -20.8f});
    int nR_StMW    = addNavNode(map, {-8.6f, 2.85f, -27.2f});
    int nR_StBE    = addNavNode(map, {8.6f, 0.0f, -20.8f});
    int nR_StME    = addNavNode(map, {8.6f, 2.85f, -27.2f});

    // RED Mid Battlement (y = 4.6) & Upper Sniper Spire (y = 9.0)
    int nR_MidC    = addNavNode(map, {0.0f, 4.6f, -36.0f});    // WeaponLightning
    int nR_MidW    = addNavNode(map, {-8.6f, 4.6f, -35.5f});
    int nR_MidE    = addNavNode(map, {8.6f, 4.6f, -35.5f});
    int nR_WingW   = addNavNode(map, {-13.5f, 4.6f, -23.5f});  // WeaponShotgun
    int nR_WingE   = addNavNode(map, {13.5f, 4.6f, -24.0f});
    int nR_JP_Sp   = addNavNode(map, {-13.5f, 4.70f, -28.0f}); // JP -> RED Spire
    int nR_SpireL  = addNavNode(map, {-1.8f, 9.0f, -35.8f});
    int nR_SpireC  = addNavNode(map, {0.0f, 9.0f, -36.0f});    // WeaponRailgun

    // BLUE Fortress Ground (y = 0.0)
    int nB_Flag    = addNavNode(map, {0.0f, 0.0f, 34.0f});
    int nB_RearW   = addNavNode(map, {-6.0f, 0.0f, 35.8f});
    int nB_RearE   = addNavNode(map, {6.0f, 0.0f, 35.8f});
    int nB_PreTele = addNavNode(map, {14.5f, 0.0f, 33.2f});    // Portal approach along Z
    int nB_Tele    = addNavNode(map, {14.5f, 0.0f, 36.5f});    // Portal -> West Flank
    int nB_VaultW  = addNavNode(map, {-13.5f, 0.0f, 35.5f});   // HealthSmall
    int nB_HallW   = addNavNode(map, {-13.8f, 0.0f, 26.5f});   // AmmoPack
    int nB_HallE   = addNavNode(map, {13.8f, 0.0f, 26.5f});
    int nB_CourtC  = addNavNode(map, {0.0f, 0.0f, 24.5f});
    int nB_Gate    = addNavNode(map, {0.0f, 0.0f, 19.2f});
    int nB_FlkW    = addNavNode(map, {-14.5f, 0.0f, 19.2f});
    int nB_FlkE    = addNavNode(map, {14.5f, 0.0f, 19.2f});
    int nB_StBW    = addNavNode(map, {-8.6f, 0.0f, 20.8f});
    int nB_StMW    = addNavNode(map, {-8.6f, 2.85f, 27.2f});
    int nB_StBE    = addNavNode(map, {8.6f, 0.0f, 20.8f});
    int nB_StME    = addNavNode(map, {8.6f, 2.85f, 27.2f});

    // BLUE Mid Battlement (y = 4.6) & Upper Sniper Spire (y = 9.0)
    int nB_MidC    = addNavNode(map, {0.0f, 4.6f, 36.0f});     // WeaponFlak
    int nB_MidW    = addNavNode(map, {-8.6f, 4.6f, 35.5f});
    int nB_MidE    = addNavNode(map, {8.6f, 4.6f, 35.5f});
    int nB_WingW   = addNavNode(map, {-13.5f, 4.6f, 24.0f});   // ActiveRepulsor
    int nB_WingE   = addNavNode(map, {13.5f, 4.6f, 23.5f});    // WeaponGrenade
    int nB_JP_Sp   = addNavNode(map, {13.5f, 4.70f, 28.0f});   // JP -> BLUE Spire
    int nB_SpireL  = addNavNode(map, {1.8f, 9.0f, 35.8f});
    int nB_SpireC  = addNavNode(map, {0.0f, 9.0f, 36.0f});     // WeaponIonLance

    // Main Lower Bridge (y = 0.0)
    int nBr_JP_N   = addNavNode(map, {0.0f, 0.10f, -13.0f});   // JP -> Overpass N
    int nBr_MidN   = addNavNode(map, {1.4f, 0.0f, -5.6f});     // Clear East of NW bridge monolith
    int nBr_Center = addNavNode(map, {0.0f, 0.0f, 0.0f});      // MegaHealth
    int nBr_MidS   = addNavNode(map, {-1.4f, 0.0f, 5.6f});     // Clear West of SE bridge monolith
    int nBr_JP_S   = addNavNode(map, {0.0f, 0.10f, 13.0f});    // JP -> Overpass S

    // Upper Center Overpass (y = 5.2)
    int nOv_N      = addNavNode(map, {0.0f, 5.2f, -6.2f});     // Bridge N JP landing / MegaArmor
    int nOv_W      = addNavNode(map, {-2.2f, 5.2f, 0.0f});     // West Flank JP landing
    int nOv_C      = addNavNode(map, {0.0f, 5.2f, 0.0f});      // QuadDamage
    int nOv_E      = addNavNode(map, {2.2f, 5.2f, 0.0f});      // East Flank JP landing
    int nOv_S      = addNavNode(map, {0.0f, 5.2f, 6.2f});      // Bridge S JP landing / WeaponNova

    // West & East Flank Catwalks & Ramps (y = 0 -> 2.4)
    int nFW_RN     = addNavNode(map, {-14.5f, 1.55f, -15.5f});
    int nFW_N      = addNavNode(map, {-14.5f, 2.4f, -9.2f});   // BLUE Portal exit
    int nFW_Rkt    = addNavNode(map, {-14.5f, 2.4f, -4.5f});   // WeaponRocket
    int nFW_JP     = addNavNode(map, {-14.5f, 2.50f, 0.0f});   // JP -> Overpass W
    int nFW_Chr    = addNavNode(map, {-14.5f, 2.4f, 4.5f});    // ActiveChrono
    int nFW_S      = addNavNode(map, {-14.5f, 2.4f, 9.2f});
    int nFW_RS     = addNavNode(map, {-14.5f, 1.55f, 15.5f});

    int nFE_RN     = addNavNode(map, {14.5f, 1.55f, -15.5f});
    int nFE_N      = addNavNode(map, {14.5f, 2.4f, -9.2f});
    int nFE_Shd    = addNavNode(map, {14.5f, 2.4f, -4.5f});    // ActiveShield
    int nFE_JP     = addNavNode(map, {14.5f, 2.50f, 0.0f});    // JP -> Overpass E
    int nFE_Pls    = addNavNode(map, {14.5f, 2.4f, 4.5f});     // WeaponPlasma
    int nFE_S      = addNavNode(map, {14.5f, 2.4f, 9.2f});     // RED Portal exit
    int nFE_RS     = addNavNode(map, {14.5f, 1.55f, 15.5f});

    // RED Fortress Links
    addBiLink(map, nR_Flag, nR_CourtC);
    addBiLink(map, nR_Flag, nR_RearW);
    addBiLink(map, nR_Flag, nR_RearE);
    addBiLink(map, nR_RearW, nR_PreTele);
    addBiLink(map, nR_PreTele, nR_Tele);
    addBiLink(map, nR_RearE, nR_VaultE);
    addBiLink(map, nR_PreTele, nR_HallW);
    addBiLink(map, nR_VaultE, nR_HallE);
    addBiLink(map, nR_HallW, nR_FlkW);
    addBiLink(map, nR_HallE, nR_FlkE);
    addBiLink(map, nR_CourtC, nR_Gate);
    addBiLink(map, nR_CourtC, nR_StBW);
    addBiLink(map, nR_CourtC, nR_StBE);
    addBiLink(map, nR_StBW, nR_FlkW);
    addBiLink(map, nR_StBE, nR_FlkE);
    addBiLink(map, nR_StBW, nR_StMW);
    addBiLink(map, nR_StMW, nR_MidW);
    addBiLink(map, nR_StBE, nR_StME);
    addBiLink(map, nR_StME, nR_MidE);
    addBiLink(map, nR_MidW, nR_MidC);
    addBiLink(map, nR_MidE, nR_MidC);
    addBiLink(map, nR_MidW, nR_JP_Sp);
    addBiLink(map, nR_JP_Sp, nR_WingW);
    addBiLink(map, nR_MidE, nR_WingE);
    addBiLink(map, nR_SpireL, nR_SpireC);

    // BLUE Fortress Links
    addBiLink(map, nB_Flag, nB_CourtC);
    addBiLink(map, nB_Flag, nB_RearW);
    addBiLink(map, nB_Flag, nB_RearE);
    addBiLink(map, nB_RearW, nB_VaultW);
    addBiLink(map, nB_RearE, nB_PreTele);
    addBiLink(map, nB_PreTele, nB_Tele);
    addBiLink(map, nB_VaultW, nB_HallW);
    addBiLink(map, nB_PreTele, nB_HallE);
    addBiLink(map, nB_HallW, nB_FlkW);
    addBiLink(map, nB_HallE, nB_FlkE);
    addBiLink(map, nB_CourtC, nB_Gate);
    addBiLink(map, nB_CourtC, nB_StBW);
    addBiLink(map, nB_CourtC, nB_StBE);
    addBiLink(map, nB_StBW, nB_FlkW);
    addBiLink(map, nB_StBE, nB_FlkE);
    addBiLink(map, nB_StBW, nB_StMW);
    addBiLink(map, nB_StMW, nB_MidW);
    addBiLink(map, nB_StBE, nB_StME);
    addBiLink(map, nB_StME, nB_MidE);
    addBiLink(map, nB_MidW, nB_MidC);
    addBiLink(map, nB_MidE, nB_MidC);
    addBiLink(map, nB_MidE, nB_JP_Sp);
    addBiLink(map, nB_JP_Sp, nB_WingE);
    addBiLink(map, nB_MidW, nB_WingW);
    addBiLink(map, nB_SpireL, nB_SpireC);

    // Main Lower Bridge Spine
    addBiLink(map, nR_Gate, nBr_JP_N);
    addBiLink(map, nBr_JP_N, nBr_MidN);
    addBiLink(map, nBr_MidN, nBr_Center);
    addBiLink(map, nBr_Center, nBr_MidS);
    addBiLink(map, nBr_MidS, nBr_JP_S);
    addBiLink(map, nBr_JP_S, nB_Gate);

    // Upper Center Overpass Links
    addBiLink(map, nOv_N, nOv_C);
    addBiLink(map, nOv_S, nOv_C);
    addBiLink(map, nOv_W, nOv_C);
    addBiLink(map, nOv_E, nOv_C);
    addBiLink(map, nOv_N, nOv_W);
    addBiLink(map, nOv_N, nOv_E);
    addBiLink(map, nOv_S, nOv_W);
    addBiLink(map, nOv_S, nOv_E);

    // West & East Flank Catwalk & Ramp Links
    addBiLink(map, nR_FlkW, nFW_RN);
    addBiLink(map, nFW_RN, nFW_N);
    addBiLink(map, nFW_N, nFW_Rkt);
    addBiLink(map, nFW_Rkt, nFW_JP);
    addBiLink(map, nFW_JP, nFW_Chr);
    addBiLink(map, nFW_Chr, nFW_S);
    addBiLink(map, nFW_S, nFW_RS);
    addBiLink(map, nFW_RS, nB_FlkW);

    addBiLink(map, nR_FlkE, nFE_RN);
    addBiLink(map, nFE_RN, nFE_N);
    addBiLink(map, nFE_N, nFE_Shd);
    addBiLink(map, nFE_Shd, nFE_JP);
    addBiLink(map, nFE_JP, nFE_Pls);
    addBiLink(map, nFE_Pls, nFE_S);
    addBiLink(map, nFE_S, nFE_RS);
    addBiLink(map, nFE_RS, nB_FlkE);

    // 6 Jump Pad Arcs
    addNavLink(map, nR_JP_Sp, nR_SpireL, true, false, false);
    addNavLink(map, nB_JP_Sp, nB_SpireL, true, false, false);
    addNavLink(map, nBr_JP_N, nOv_N, true, false, false);
    addNavLink(map, nBr_JP_S, nOv_S, true, false, false);
    addNavLink(map, nFW_JP, nOv_W, true, false, false);
    addNavLink(map, nFE_JP, nOv_E, true, false, false);

    // 2 Cross-Field Portal Warps
    addNavLink(map, nR_Tele, nFE_S, false, true, false);
    addNavLink(map, nB_Tele, nFW_N, false, true, false);

    // 100% Void-Safe Tactical Drop-Downs (directly onto solid decks below!)
    addNavLink(map, nR_SpireC, nR_MidC, false, false, false, 0.85f);
    addNavLink(map, nB_SpireC, nB_MidC, false, false, false, 0.85f);
    addNavLink(map, nOv_N, nBr_JP_N, false, false, false, 0.85f);
    addNavLink(map, nOv_S, nBr_JP_S, false, false, false, 0.85f);
    addNavLink(map, nR_WingW, nR_CourtC, false, false, false, 0.85f);
    addNavLink(map, nR_WingE, nR_CourtC, false, false, false, 0.85f);
    addNavLink(map, nB_WingW, nB_CourtC, false, false, false, 0.85f);
    addNavLink(map, nB_WingE, nB_CourtC, false, false, false, 0.85f);

    return map;
}

// ============================================================================
// MAP 7: REACTOR RIFT [CTF] (Mirrored High-Speed PS2 Industrial Coolant CTF!)
// ============================================================================

ArenaMap buildReactorRiftCTFArena() {
    ArenaMap map;
    map.id = MapId::ReactorRiftCTF;
    map.name = "REACTOR RIFT [CTF]";
    map.openSky = false;
    map.voidKillY = -12.0f;
    map.isCtfMap = true;
    map.redFlagPos = {0.0f, 0.0f, -32.0f};
    map.blueFlagPos = {0.0f, 0.0f, 32.0f};
    map.ambientColor = {0.35f, 0.38f, 0.44f};
    map.fogColor = {0.06f, 0.09f, 0.14f};
    map.fogStart = 38.0f;
    map.fogEnd = 136.0f;
    map.mapMin = {-33.5f, -2.0f, -40.5f};
    map.mapMax = {33.5f, 17.0f, 40.5f};

    map.brushes.reserve(280);

    // ------------------------------------------------------------------------
    // 1. ENCLOSED BRIGHT INDUSTRIAL COOLANT FACILITY (x ∈ [-32,32], z ∈ [-38,38], y ∈ [0,15.2])
    // ------------------------------------------------------------------------
    // Continuous industrial tiled floor deck (y = 0.0)
    addBrush(map, {-32.0f, -1.2f, -38.0f}, {32.0f, 0.0f, 38.0f},
             TexId::FloorTile, TexId::ConcreteDark, TexId::ConcreteDark, {0.94f, 0.96f, 0.98f}, 0.30f);

    // Outer Facility Walls (RED North -Z, BLUE South +Z, Industrial East/West)
    addBox(map, {-33.2f, -1.2f, -39.2f}, {33.2f, 16.0f, -38.0f}, TexId::ConcreteDark, {0.94f, 0.88f, 0.88f}, 0.24f);
    addBox(map, {-33.2f, -1.2f, 38.0f},  {33.2f, 16.0f, 39.2f},  TexId::ConcreteDark, {0.88f, 0.93f, 0.98f}, 0.24f);
    addBox(map, {-33.2f, -1.2f, -38.0f}, {-32.0f, 16.0f, 38.0f}, TexId::RustPlate,    {0.90f, 0.92f, 0.96f}, 0.24f);
    addBox(map, {32.0f, -1.2f, -38.0f},  {33.2f, 16.0f, 38.0f},  TexId::RustPlate,    {0.90f, 0.92f, 0.96f}, 0.24f);

    // Bright Industrial Ceiling (y = 15.2..16.0) + Overhead Structural Beams (y = 14.4..15.2)
    addBrush(map, {-33.2f, 15.2f, -39.2f}, {33.2f, 16.0f, 39.2f},
             TexId::ConcreteDark, TexId::ConcreteDark, TexId::CeilingPanel, {0.92f, 0.95f, 1.0f}, 0.22f);
    for (float bz : {-28.0f, -16.0f, 0.0f, 16.0f, 28.0f}) {
        addBox(map, {-32.0f, 14.4f, bz - 0.65f}, {32.0f, 15.2f, bz + 0.65f},
               TexId::ConcreteDark, {0.86f, 0.90f, 0.96f}, 0.34f);
    }
    // Overhead Bright Industrial Skylight Strips
    addGlowTrim(map, {-14.0f, 15.12f, -24.0f}, {-12.8f, 15.20f, 24.0f}, TexId::TrimCyan, {0.78f, 0.94f, 1.0f});
    addGlowTrim(map, {12.8f, 15.12f, -24.0f},  {14.0f, 15.20f, 24.0f},  TexId::TrimCyan, {0.78f, 0.94f, 1.0f});
    addGlowTrim(map, {-26.8f, 15.12f, -32.0f}, {-25.6f, 15.20f, 32.0f}, TexId::TrimOrange, {1.0f, 0.78f, 0.45f});
    addGlowTrim(map, {25.6f, 15.12f, -32.0f},  {26.8f, 15.20f, 32.0f},  TexId::TrimCyan,   {0.48f, 0.95f, 1.0f});

    // Team-Coded Perimeter Trim Strips (RED -Z half, BLUE +Z half)
    addGlowTrim(map, {-31.5f, 2.4f, -38.00f}, {31.5f, 2.95f, -37.90f}, TexId::TrimOrange, {1.0f, 0.34f, 0.18f});
    addGlowTrim(map, {-31.5f, 9.6f, -38.00f}, {31.5f, 10.20f, -37.90f}, TexId::TrimOrange, {1.0f, 0.34f, 0.18f});
    addGlowTrim(map, {-31.5f, 2.4f, 37.90f},  {31.5f, 2.95f, 38.00f},  TexId::TrimCyan,   {0.20f, 0.94f, 1.0f});
    addGlowTrim(map, {-31.5f, 9.6f, 37.90f},  {31.5f, 10.20f, 38.00f}, TexId::TrimCyan,   {0.20f, 0.94f, 1.0f});

    addGlowTrim(map, {-32.00f, 2.4f, -37.5f}, {-31.90f, 2.95f, 0.0f},  TexId::TrimOrange, {1.0f, 0.34f, 0.18f});
    addGlowTrim(map, {31.90f, 2.4f, -37.5f},  {32.00f, 2.95f, 0.0f},   TexId::TrimOrange, {1.0f, 0.34f, 0.18f});
    addGlowTrim(map, {-32.00f, 2.4f, 0.0f},   {-31.90f, 2.95f, 37.5f}, TexId::TrimCyan,   {0.20f, 0.94f, 1.0f});
    addGlowTrim(map, {31.90f, 2.4f, 0.0f},    {32.00f, 2.95f, 37.5f},  TexId::TrimCyan,   {0.20f, 0.94f, 1.0f});

    // ------------------------------------------------------------------------
    // 2. CENTRAL MULTI-TIER TURBINE HALL & MASSIVE GLOWING COOLANT SHAFT
    // ------------------------------------------------------------------------
    // Massive Octagonal Glowing Coolant Shaft (x, z ∈ [-4.2, 4.2], y = 0.0..15.2)
    addBrush(map, {-4.2f, 0.0f, -2.0f}, {4.2f, 15.2f, 2.0f},
             TexId::CeilingPanel, TexId::ObsidianRune, TexId::ConcreteDark, {0.88f, 0.94f, 1.0f}, 0.34f);
    addBrush(map, {-2.0f, 0.0f, -4.2f}, {2.0f, 15.2f, 4.2f},
             TexId::CeilingPanel, TexId::ObsidianRune, TexId::ConcreteDark, {0.88f, 0.94f, 1.0f}, 0.34f);
    addBrush(map, {-3.3f, 0.0f, -3.3f}, {3.3f, 15.2f, 3.3f},
             TexId::CeilingPanel, TexId::MetalGrate, TexId::ConcreteDark, {0.86f, 0.92f, 0.98f}, 0.38f);

    // Brilliant vertical coolant plasma tubes on all 4 cardinal shaft faces
    addGlowTrim(map, {-1.05f, 0.4f, -4.26f}, {1.05f, 14.8f, -4.16f}, TexId::TrimOrange, {1.0f, 0.40f, 0.22f});
    addGlowTrim(map, {-1.05f, 0.4f, 4.16f},  {1.05f, 14.8f, 4.26f},  TexId::TrimCyan,   {0.22f, 0.96f, 1.0f});
    addGlowTrim(map, {-4.26f, 0.4f, -1.05f}, {-4.16f, 14.8f, 1.05f}, TexId::TrimCyan,   {0.42f, 0.92f, 1.0f});
    addGlowTrim(map, {4.16f, 0.4f, -1.05f},  {4.26f, 14.8f, 1.05f},  TexId::TrimCyan,   {0.42f, 0.92f, 1.0f});

    // Upper Gantry Walk (y = 5.0, slab 4.4..5.0) ringing the Coolant Shaft & Vault Overlooks!
    // North Deck (RED Overlook + North Turbine Gantry: x ∈ [-18.5, 18.5], z ∈ [-22.0, -9.0])
    addBrush(map, {-18.5f, 4.4f, -22.0f}, {18.5f, 5.0f, -9.0f},
             TexId::MetalGrate, TexId::RustPlate, TexId::CeilingPanel, {0.95f, 0.92f, 0.94f}, 0.34f);
    // South Deck (BLUE Overlook + South Turbine Gantry: x ∈ [-18.5, 18.5], z ∈ [9.0, 22.0])
    addBrush(map, {-18.5f, 4.4f, 9.0f}, {18.5f, 5.0f, 22.0f},
             TexId::MetalGrate, TexId::RustPlate, TexId::CeilingPanel, {0.92f, 0.95f, 0.98f}, 0.34f);

    // West & East Upper Gantry Catwalks flanking the Coolant Shaft (x ∈ [±6.5, ±11.5], z ∈ [-9.0, 9.0])
    addBrush(map, {-11.5f, 4.4f, -9.0f}, {-6.5f, 5.0f, 9.0f},
             TexId::MetalGrate, TexId::HazardStripe, TexId::CeilingPanel, {0.94f, 0.96f, 1.0f}, 0.38f);
    addBrush(map, {6.5f, 4.4f, -9.0f}, {11.5f, 5.0f, 9.0f},
             TexId::MetalGrate, TexId::HazardStripe, TexId::CeilingPanel, {0.94f, 0.96f, 1.0f}, 0.38f);

    // North & South Coolant Shaft Overlook Bridges (x ∈ [-6.5, 6.5], z ∈ [±5.4, ±9.0])
    addBrush(map, {-6.5f, 4.4f, -9.0f}, {6.5f, 5.0f, -5.4f},
             TexId::MetalGrate, TexId::TrimOrange, TexId::CeilingPanel, {0.96f, 0.94f, 0.96f}, 0.38f);
    addBrush(map, {-6.5f, 4.4f, 5.4f}, {6.5f, 5.0f, 9.0f},
             TexId::MetalGrate, TexId::TrimCyan, TexId::CeilingPanel, {0.94f, 0.96f, 0.98f}, 0.38f);

    // Upper Gantry glowing edge trims
    addGlowTrim(map, {-18.4f, 4.52f, -22.06f}, {18.4f, 4.86f, -21.96f}, TexId::TrimOrange, {1.0f, 0.36f, 0.18f});
    addGlowTrim(map, {-18.4f, 4.52f, 21.96f},  {18.4f, 4.86f, 22.06f},  TexId::TrimCyan,   {0.20f, 0.94f, 1.0f});

    // Upper Vault Balcony peek parapets (split with wide central drop gap x ∈ [-6.5, 6.5])
    addBox(map, {-14.5f, 5.0f, -22.0f}, {-6.5f, 5.95f, -21.55f}, TexId::RustPlate, {0.94f, 0.90f, 0.90f}, 0.50f);
    addBox(map, {6.5f, 5.0f, -22.0f},   {14.5f, 5.95f, -21.55f}, TexId::RustPlate, {0.94f, 0.90f, 0.90f}, 0.50f);
    addBox(map, {-14.5f, 5.0f, 21.55f}, {-6.5f, 5.95f, 22.0f},   TexId::RustPlate, {0.90f, 0.94f, 0.98f}, 0.50f);
    addBox(map, {6.5f, 5.0f, 21.55f},   {14.5f, 5.95f, 22.0f},   TexId::RustPlate, {0.90f, 0.94f, 0.98f}, 0.50f);

    // Structural Support Columns under Upper Gantry (clear of lanes & jump pads)
    for (float sx : {-1.0f, 1.0f}) {
        for (float sz : {-1.0f, 1.0f}) {
            addBox(map,
                   {sx * 6.8f - 0.60f, 0.0f, sz * 15.2f - 0.60f},
                   {sx * 6.8f + 0.60f, 4.4f, sz * 15.2f + 0.60f},
                   TexId::ConcreteDark, {0.86f, 0.88f, 0.94f}, 0.40f);
        }
    }

    // ------------------------------------------------------------------------
    // 3. WIDE CTRL SLIDE-JUMP EXPRESS RAMPS (rise = 0.3125m <= 0.32m, depth = 1.125m >= 1.1m!)
    // ------------------------------------------------------------------------
    // West Express Slide-Ramp: x ∈ [-15.8, -11.5] (4.3m wide!), z: -9.0 (y=0.0) -> +9.0 (y=5.0), 16 steps
    addStairZ(map, -15.8f, -11.5f, -9.0f, 9.0f, 0.0f, 5.0f, 16, true, 0.60f,
              TexId::MetalGrate, TexId::ConcreteDark, {0.94f, 0.96f, 1.0f});
    // East Express Slide-Ramp: x ∈ [11.5, 15.8] (4.3m wide!), z: +9.0 (y=0.0) -> -9.0 (y=5.0), 16 steps
    addStairZ(map, 11.5f, 15.8f, 9.0f, -9.0f, 0.0f, 5.0f, 16, true, 0.60f,
              TexId::MetalGrate, TexId::ConcreteDark, {0.94f, 0.96f, 1.0f});

    // ------------------------------------------------------------------------
    // 4. EAST & WEST HIGH-SPEED PLASMA DUCTS (x ∈ [±20.5, ±32.0]) + BULKHEADS
    // ------------------------------------------------------------------------
    // Industrial Bulkhead Partition Walls with 8.0m Mid Cross-Tunnels (z ∈ [-4.0, 4.0])
    for (float sx : {-1.0f, 1.0f}) {
        float bx0 = (sx < 0) ? -20.5f : 18.5f;
        float bx1 = (sx < 0) ? -18.5f : 20.5f;
        addBrush(map, {bx0, 0.0f, -17.5f}, {bx1, 15.2f, -4.0f},
                 TexId::ConcreteDark, TexId::ObsidianRune, TexId::ConcreteDark, {0.90f, 0.90f, 0.94f}, 0.28f);
        addBrush(map, {bx0, 0.0f, 4.0f}, {bx1, 15.2f, 17.5f},
                 TexId::ConcreteDark, TexId::ObsidianRune, TexId::ConcreteDark, {0.88f, 0.92f, 0.96f}, 0.28f);
        // Header beam spanning the 8.0m mid cross-tunnel (y = 5.0..15.2 -> 5.0m tall express arch!)
        addBrush(map, {bx0, 5.0f, -4.0f}, {bx1, 15.2f, 4.0f},
                 TexId::ConcreteDark, TexId::HazardStripe, TexId::CeilingPanel, {0.92f, 0.94f, 0.98f}, 0.34f);

        // Tactical Plasma Duct Cover Pillars (x = ±26.2, z = ±11.0, leaving 4.7m+ lanes on both sides!)
        for (float sz : {-1.0f, 1.0f}) {
            float px = sx * 26.2f;
            float pz = sz * 11.0f;
            addBrush(map, {px - 1.0f, 0.0f, pz - 1.0f}, {px + 1.0f, 15.2f, pz + 1.0f},
                     TexId::ObsidianRune, TexId::ObsidianRune, TexId::ConcreteDark, {0.88f, 0.92f, 0.96f}, 0.34f);
            addGlowTrim(map, {px - 0.35f, 0.5f, pz - 1.06f}, {px + 0.35f, 14.2f, pz + 1.06f},
                        (sz < 0) ? TexId::TrimOrange : TexId::TrimCyan);
        }
    }

    // ------------------------------------------------------------------------
    // 5. RED (-Z) & BLUE (+Z) REACTOR VAULT DEFENSIVE ARCHITECTURE
    // ------------------------------------------------------------------------
    for (int side : {-1, 1}) {
        const float s = static_cast<float>(side);
        const bool isRed = (side < 0);
        const TexId teamTrim = isRed ? TexId::TrimOrange : TexId::TrimCyan;
        const Vec3 trimTint  = isRed ? Vec3{1.0f, 0.34f, 0.18f} : Vec3{0.20f, 0.94f, 1.0f};
        const Vec3 colTint   = isRed ? Vec3{0.92f, 0.86f, 0.88f} : Vec3{0.86f, 0.92f, 0.98f};

        // Flag Pedestal Floor Visual Glow Pad at (0, 0, s*32.0)
        addGlowTrim(map, {-2.2f, 0.01f, s * 32.0f - 2.2f}, {2.2f, 0.05f, s * 32.0f + 2.2f}, teamTrim, trimTint);

        // Twin Vault Defense Pillars flanking each flag (x ∈ [±5.5, ±7.5], z ∈ [±28.5, ±30.5])
        float z0 = std::min(s * 28.5f, s * 30.5f);
        float z1 = std::max(s * 28.5f, s * 30.5f);
        for (float sx : {-1.0f, 1.0f}) {
            float x0 = (sx < 0) ? -7.5f : 5.5f;
            float x1 = (sx < 0) ? -5.5f : 7.5f;
            addBrush(map, {x0, 0.0f, z0}, {x1, 15.2f, z1},
                     TexId::ObsidianRune, TexId::ObsidianRune, TexId::ConcreteDark, colTint, 0.34f);
            addGlowTrim(map, {x0 + 0.55f, 0.5f, z0 - 0.06f}, {x1 - 0.55f, 14.0f, z1 + 0.06f}, teamTrim, trimTint);
        }

        // Back Vault Glowing Reactor Wall Core Panel
        float wz0 = std::min(s * 37.88f, s * 38.00f);
        float wz1 = std::max(s * 37.88f, s * 38.00f);
        addGlowTrim(map, {-3.5f, 0.8f, wz0}, {3.5f, 8.6f, wz1}, teamTrim, trimTint);
    }

    // ------------------------------------------------------------------------
    // 6. 4 BALLISTICALLY VERIFIED REACTOR VAULT JUMP PADS (-> UPPER GANTRY y=5.0)
    // ------------------------------------------------------------------------
    // Apex = 5.0 + 2.4 = 7.4m -> head = 9.25m << overhead beams (14.4m)!
    addVerifiedJumpPad(map, {-13.5f, 0.0f, -28.0f}, {-11.5f, 5.0f, -19.0f}, 2.4f, {1.0f, 0.42f, 0.20f});
    addVerifiedJumpPad(map, {13.5f, 0.0f, -28.0f},  {11.5f, 5.0f, -19.0f},  2.4f, {1.0f, 0.42f, 0.20f});
    addVerifiedJumpPad(map, {-13.5f, 0.0f, 28.0f},  {-11.5f, 5.0f, 19.0f},  2.4f, {0.20f, 0.94f, 1.0f});
    addVerifiedJumpPad(map, {13.5f, 0.0f, 28.0f},   {11.5f, 5.0f, 19.0f},   2.4f, {0.20f, 0.94f, 1.0f});

    // ------------------------------------------------------------------------
    // 7. TWIN BASE-ESCAPE PORTALS (Base Rear Corner -> Opposite Plasma Duct Mid!)
    // ------------------------------------------------------------------------
    {
        Teleporter tRed;
        tRed.entryPos = {-28.5f, 0.0f, -35.0f};
        tRed.radius = 1.30f;
        tRed.exitPos = {26.2f, 0.0f, 0.0f};
        tRed.exitYaw = yawToward(tRed.exitPos.x, tRed.exitPos.z, 0.0f, 0.0f);
        tRed.color = {1.0f, 0.36f, 0.20f};
        addTeleporterArch(map, tRed.entryPos, tRed.exitPos, tRed.color, true);
        map.teleporters.push_back(tRed);

        Teleporter tBlue;
        tBlue.entryPos = {28.5f, 0.0f, 35.0f};
        tBlue.radius = 1.30f;
        tBlue.exitPos = {-26.2f, 0.0f, 0.0f};
        tBlue.exitYaw = yawToward(tBlue.exitPos.x, tBlue.exitPos.z, 0.0f, 0.0f);
        tBlue.color = {0.20f, 0.94f, 1.0f};
        addTeleporterArch(map, tBlue.entryPos, tBlue.exitPos, tBlue.color, true);
        map.teleporters.push_back(tBlue);
    }

    // ------------------------------------------------------------------------
    // 8. CLEAN, SPREAD-OUT V6 PICKUPS (All 11 Weapons + Grapple & Double-Jump!)
    // ------------------------------------------------------------------------
    // 11 Spread-Out Weapons (Shotgun, Desert Eagle & Rift Katana are ALL pickups!)
    addPickupItem(map, PickupType::WeaponNova,        {0.0f, 5.90f, -7.2f},   28.0f); // North Coolant Shaft Overlook!
    addPickupItem(map, PickupType::WeaponShotgun,     {0.0f, 0.85f, -11.5f},  14.0f); // North Turbine Hall Entry
    addPickupItem(map, PickupType::WeaponFlak,        {0.0f, 0.85f, 11.5f},   14.0f); // South Turbine Hall Entry
    addPickupItem(map, PickupType::WeaponDesertEagle, {-19.5f, 0.85f, 0.0f},  14.0f); // West Mid Cross-Tunnel
    addPickupItem(map, PickupType::WeaponSword,       {19.5f, 0.85f, 0.0f},   14.0f); // East Mid Cross-Tunnel
    addPickupItem(map, PickupType::WeaponRailgun,     {-9.0f, 5.85f, 0.0f},   14.0f); // West Upper Gantry Catwalk
    addPickupItem(map, PickupType::WeaponIonLance,    {9.0f, 5.85f, 0.0f},    14.0f); // East Upper Gantry Catwalk
    addPickupItem(map, PickupType::WeaponRocket,      {-26.2f, 0.85f, -21.0f},14.0f); // West Plasma Duct North
    addPickupItem(map, PickupType::WeaponPlasma,      {26.2f, 0.85f, 21.0f},  14.0f); // East Plasma Duct South
    addPickupItem(map, PickupType::WeaponLightning,   {26.2f, 0.85f, -21.0f}, 14.0f); // East Plasma Duct North
    addPickupItem(map, PickupType::WeaponGrenade,     {-26.2f, 0.85f, 21.0f}, 14.0f); // West Plasma Duct South

    // 3 Spread-Out Active Ability Pickups (Grapple + Double-Jump + Chrono)
    addPickupItem(map, PickupType::ActiveGrapple,     {0.0f, 5.85f, -19.0f},  22.0f); // RED Upper Vault Overlook
    addPickupItem(map, PickupType::ActiveDoubleJump,  {0.0f, 5.85f, 19.0f},   22.0f); // BLUE Upper Vault Overlook
    addPickupItem(map, PickupType::ActiveChrono,      {0.0f, 5.85f, 7.2f},    26.0f); // South Coolant Shaft Overlook

    // 7 Sparse Essential Sustains & Major Powerups
    addPickupItem(map, PickupType::MegaArmor,       {-8.5f, 0.85f, 0.0f},   28.0f); // West Coolant Shaft Floor
    addPickupItem(map, PickupType::MegaHealth,      {8.5f, 0.85f, 0.0f},    30.0f); // East Coolant Shaft Floor
    addPickupItem(map, PickupType::QuadDamage,      {0.0f, 6.00f, -12.5f},  30.0f, true); // North Upper Gantry Surge
    addPickupItem(map, PickupType::HealthSmall,     {16.0f, 0.85f, -35.0f}, 16.0f); // RED Rear Vault East
    addPickupItem(map, PickupType::HealthSmall,     {-16.0f, 0.85f, 35.0f}, 16.0f); // BLUE Rear Vault West
    addPickupItem(map, PickupType::AmmoPack,        {-16.0f, 0.85f, -35.0f},14.0f); // RED Rear Vault West
    addPickupItem(map, PickupType::AmmoPack,        {16.0f, 0.85f, 35.0f},  14.0f); // BLUE Rear Vault East

    // ------------------------------------------------------------------------
    // 9. 12 TEAM-TAGGED REACTOR VAULT SPAWNS (6 RED team=1, 6 BLUE team=2)
    // ------------------------------------------------------------------------
    auto addSpawn = [&](float x, float y, float z, int team) {
        map.spawns.push_back({{x, y, z}, yawToward(x, z, 0.0f, 0.0f), team});
    };

    // 6 RED Reactor Vault Spawns (team = 1)
    addSpawn(-5.5f, 0.05f, -35.5f, 1);
    addSpawn(5.5f, 0.05f, -35.5f, 1);
    addSpawn(-10.5f, 0.05f, -24.5f, 1);
    addSpawn(10.5f, 0.05f, -24.5f, 1);
    addSpawn(-26.2f, 0.05f, -29.5f, 1);
    addSpawn(26.2f, 0.05f, -29.5f, 1);

    // 6 BLUE Reactor Vault Spawns (team = 2)
    addSpawn(-5.5f, 0.05f, 35.5f, 2);
    addSpawn(5.5f, 0.05f, 35.5f, 2);
    addSpawn(-10.5f, 0.05f, 24.5f, 2);
    addSpawn(10.5f, 0.05f, 24.5f, 2);
    addSpawn(-26.2f, 0.05f, 29.5f, 2);
    addSpawn(26.2f, 0.05f, 29.5f, 2);

    // ------------------------------------------------------------------------
    // 10. 100% STRONGLY CONNECTED 3D REACTOR CTF NAV GRAPH (68 nodes!)
    // ------------------------------------------------------------------------
    // RED Reactor Vault Ground (y = 0.0)
    int nR_Flag    = addNavNode(map, {0.0f, 0.0f, -32.0f});
    int nR_Ammo    = addNavNode(map, {-16.0f, 0.0f, -35.0f});  // AmmoPack
    int nR_HP      = addNavNode(map, {16.0f, 0.0f, -35.0f});   // HealthSmall
    int nR_PreTele = addNavNode(map, {-28.5f, 0.0f, -31.8f});  // Portal approach along Z
    int nR_Tele    = addNavNode(map, {-28.5f, 0.0f, -35.0f});  // Escape Portal
    int nR_CorE    = addNavNode(map, {26.2f, 0.0f, -32.0f});
    int nR_JP_W    = addNavNode(map, {-13.5f, 0.10f, -28.0f}); // JP -> RED Gantry W
    int nR_JP_E    = addNavNode(map, {13.5f, 0.10f, -28.0f});  // JP -> RED Gantry E
    int nR_MidC    = addNavNode(map, {0.0f, 0.0f, -22.5f});
    int nR_FrontW  = addNavNode(map, {-13.5f, 0.0f, -21.0f});
    int nR_FrontE  = addNavNode(map, {13.5f, 0.0f, -21.0f});

    // BLUE Reactor Vault Ground (y = 0.0)
    int nB_Flag    = addNavNode(map, {0.0f, 0.0f, 32.0f});
    int nB_HP      = addNavNode(map, {-16.0f, 0.0f, 35.0f});   // HealthSmall
    int nB_Ammo    = addNavNode(map, {16.0f, 0.0f, 35.0f});    // AmmoPack
    int nB_PreTele = addNavNode(map, {28.5f, 0.0f, 31.8f});    // Portal approach along Z
    int nB_Tele    = addNavNode(map, {28.5f, 0.0f, 35.0f});    // Escape Portal
    int nB_CorW    = addNavNode(map, {-26.2f, 0.0f, 32.0f});
    int nB_JP_W    = addNavNode(map, {-13.5f, 0.10f, 28.0f});  // JP -> BLUE Gantry W
    int nB_JP_E    = addNavNode(map, {13.5f, 0.10f, 28.0f});   // JP -> BLUE Gantry E
    int nB_MidC    = addNavNode(map, {0.0f, 0.0f, 22.5f});
    int nB_FrontW  = addNavNode(map, {-13.5f, 0.0f, 21.0f});
    int nB_FrontE  = addNavNode(map, {13.5f, 0.0f, 21.0f});

    // Central Turbine Hall Ground Ring (y = 0.0)
    int nT_N       = addNavNode(map, {0.0f, 0.0f, -11.5f});    // WeaponShotgun
    int nT_S       = addNavNode(map, {0.0f, 0.0f, 11.5f});     // WeaponFlak
    int nT_NW      = addNavNode(map, {-8.5f, 0.0f, -8.5f});
    int nT_NE      = addNavNode(map, {8.5f, 0.0f, -8.5f});
    int nT_SW      = addNavNode(map, {-8.5f, 0.0f, 8.5f});
    int nT_SE      = addNavNode(map, {8.5f, 0.0f, 8.5f});
    int nT_W       = addNavNode(map, {-8.5f, 0.0f, 0.0f});     // MegaArmor
    int nT_E       = addNavNode(map, {8.5f, 0.0f, 0.0f});      // MegaHealth

    // Express Slide-Ramp Bases & Midpoints (y = 0 -> 5.0)
    int nRW_Base   = addNavNode(map, {-13.6f, 0.0f, -11.5f});
    int nRW_Mid    = addNavNode(map, {-13.6f, 2.85f, 0.0f});
    int nRE_Base   = addNavNode(map, {13.6f, 0.0f, 11.5f});
    int nRE_Mid    = addNavNode(map, {13.6f, 2.85f, 0.0f});

    // West & East High-Speed Plasma Ducts (y = 0.0, cleanly routing around ±26.2, ±11.0 pillars!)
    int nDW_RN     = addNavNode(map, {-26.2f, 0.0f, -21.0f});  // WeaponRocket
    int nDW_PinN   = addNavNode(map, {-22.8f, 0.0f, -11.0f});  // Inner lane around NW duct pillar
    int nDW_PoutN  = addNavNode(map, {-29.6f, 0.0f, -11.0f});  // Outer lane around NW duct pillar
    int nDW_Mid    = addNavNode(map, {-26.2f, 0.0f, 0.0f});    // BLUE Portal exit
    int nDW_Tunnel = addNavNode(map, {-19.5f, 0.0f, 0.0f});    // West Mid Cross-Tunnel
    int nDW_PinS   = addNavNode(map, {-22.8f, 0.0f, 11.0f});   // Inner lane around SW duct pillar
    int nDW_PoutS  = addNavNode(map, {-29.6f, 0.0f, 11.0f});   // Outer lane around SW duct pillar
    int nDW_RS     = addNavNode(map, {-26.2f, 0.0f, 21.0f});   // WeaponGrenade

    int nDE_RN     = addNavNode(map, {26.2f, 0.0f, -21.0f});   // WeaponLightning
    int nDE_PinN   = addNavNode(map, {22.8f, 0.0f, -11.0f});
    int nDE_PoutN  = addNavNode(map, {29.6f, 0.0f, -11.0f});
    int nDE_Mid    = addNavNode(map, {26.2f, 0.0f, 0.0f});     // RED Portal exit
    int nDE_Tunnel = addNavNode(map, {19.5f, 0.0f, 0.0f});     // East Mid Cross-Tunnel
    int nDE_PinS   = addNavNode(map, {22.8f, 0.0f, 11.0f});
    int nDE_PoutS  = addNavNode(map, {29.6f, 0.0f, 11.0f});
    int nDE_RS     = addNavNode(map, {26.2f, 0.0f, 21.0f});    // WeaponPlasma

    // Upper Gantry Walk & Vault Overlooks (y = 5.0)
    int nG_RN_W    = addNavNode(map, {-11.5f, 5.0f, -19.0f});  // RED JP W landing
    int nG_RN_C    = addNavNode(map, {0.0f, 5.0f, -19.0f});    // ActiveRepulsor
    int nG_RN_E    = addNavNode(map, {11.5f, 5.0f, -19.0f});   // RED JP E landing
    int nG_N_C     = addNavNode(map, {0.0f, 5.0f, -12.5f});    // QuadDamage
    int nG_N_E     = addNavNode(map, {14.0f, 5.0f, -11.2f});   // East Ramp Top!
    int nG_N_W     = addNavNode(map, {-9.0f, 5.0f, -11.2f});
    int nG_ShfN    = addNavNode(map, {0.0f, 5.0f, -7.2f});     // WeaponNova
    int nG_W       = addNavNode(map, {-9.0f, 5.0f, 0.0f});     // WeaponRailgun
    int nG_E       = addNavNode(map, {9.0f, 5.0f, 0.0f});      // WeaponIonLance
    int nG_ShfS    = addNavNode(map, {0.0f, 5.0f, 7.2f});      // ActiveChrono
    int nG_S_W     = addNavNode(map, {-14.0f, 5.0f, 11.2f});   // West Ramp Top!
    int nG_S_C     = addNavNode(map, {0.0f, 5.0f, 12.5f});
    int nG_S_E     = addNavNode(map, {9.0f, 5.0f, 11.2f});
    int nG_BN_W    = addNavNode(map, {-11.5f, 5.0f, 19.0f});   // BLUE JP W landing
    int nG_BN_C    = addNavNode(map, {0.0f, 5.0f, 19.0f});     // ActiveShield
    int nG_BN_E    = addNavNode(map, {11.5f, 5.0f, 19.0f});    // BLUE JP E landing

    // RED Reactor Vault Ground Links
    addBiLink(map, nR_Flag, nR_MidC);
    addBiLink(map, nR_Flag, nR_Ammo);
    addBiLink(map, nR_Flag, nR_HP);
    addBiLink(map, nR_Ammo, nR_PreTele);
    addBiLink(map, nR_PreTele, nR_Tele);
    addBiLink(map, nR_Ammo, nR_JP_W);
    addBiLink(map, nR_HP, nR_CorE);
    addBiLink(map, nR_HP, nR_JP_E);
    addBiLink(map, nR_JP_W, nR_FrontW);
    addBiLink(map, nR_JP_E, nR_FrontE);
    addBiLink(map, nR_MidC, nR_FrontW);
    addBiLink(map, nR_MidC, nR_FrontE);
    addBiLink(map, nR_MidC, nT_N);
    addBiLink(map, nR_FrontW, nRW_Base);
    addBiLink(map, nR_FrontW, nDW_RN);
    addBiLink(map, nR_FrontE, nDE_RN);
    addBiLink(map, nR_PreTele, nDW_RN);
    addBiLink(map, nR_CorE, nDE_RN);

    // BLUE Reactor Vault Ground Links
    addBiLink(map, nB_Flag, nB_MidC);
    addBiLink(map, nB_Flag, nB_HP);
    addBiLink(map, nB_Flag, nB_Ammo);
    addBiLink(map, nB_HP, nB_CorW);
    addBiLink(map, nB_HP, nB_JP_W);
    addBiLink(map, nB_Ammo, nB_PreTele);
    addBiLink(map, nB_PreTele, nB_Tele);
    addBiLink(map, nB_Ammo, nB_JP_E);
    addBiLink(map, nB_JP_W, nB_FrontW);
    addBiLink(map, nB_JP_E, nB_FrontE);
    addBiLink(map, nB_MidC, nB_FrontW);
    addBiLink(map, nB_MidC, nB_FrontE);
    addBiLink(map, nB_MidC, nT_S);
    addBiLink(map, nB_FrontE, nRE_Base);
    addBiLink(map, nB_FrontW, nDW_RS);
    addBiLink(map, nB_FrontE, nDE_RS);
    addBiLink(map, nB_CorW, nDW_RS);
    addBiLink(map, nB_PreTele, nDE_RS);

    // Central Turbine Hall Ground Ring
    addBiLink(map, nT_N, nT_NW);
    addBiLink(map, nT_N, nT_NE);
    addBiLink(map, nT_N, nRW_Base);
    addBiLink(map, nT_NW, nT_W);
    addBiLink(map, nT_W, nT_SW);
    addBiLink(map, nT_SW, nT_S);
    addBiLink(map, nT_S, nT_SE);
    addBiLink(map, nT_S, nRE_Base);
    addBiLink(map, nT_SE, nT_E);
    addBiLink(map, nT_E, nT_NE);

    // Express Slide-Ramp Climbs (Ground <-> Upper Gantry y = 5.0)
    addBiLink(map, nRW_Base, nRW_Mid);
    addBiLink(map, nRW_Mid, nG_S_W);
    addBiLink(map, nRE_Base, nRE_Mid);
    addBiLink(map, nRE_Mid, nG_N_E);

    // West & East High-Speed Plasma Duct Lanes + Mid Cross-Tunnels
    addBiLink(map, nDW_RN, nDW_PinN);
    addBiLink(map, nDW_RN, nDW_PoutN);
    addBiLink(map, nDW_PinN, nDW_Mid);
    addBiLink(map, nDW_PoutN, nDW_Mid);
    addBiLink(map, nDW_Mid, nDW_Tunnel);
    addBiLink(map, nDW_Mid, nDW_PinS);
    addBiLink(map, nDW_Mid, nDW_PoutS);
    addBiLink(map, nDW_PinS, nDW_RS);
    addBiLink(map, nDW_PoutS, nDW_RS);

    addBiLink(map, nDE_RN, nDE_PinN);
    addBiLink(map, nDE_RN, nDE_PoutN);
    addBiLink(map, nDE_PinN, nDE_Mid);
    addBiLink(map, nDE_PoutN, nDE_Mid);
    addBiLink(map, nDE_Mid, nDE_Tunnel);
    addBiLink(map, nDE_Mid, nDE_PinS);
    addBiLink(map, nDE_Mid, nDE_PoutS);
    addBiLink(map, nDE_PinS, nDE_RS);
    addBiLink(map, nDE_PoutS, nDE_RS);

    // Express Bypass Corridors (2.7m wide lanes x ∈ [±15.8, ±18.5] linking Mid Cross-Tunnels to BOTH vaults!)
    int nCor_W0    = addNavNode(map, {-17.15f, 0.0f, 0.0f});
    int nCor_WN    = addNavNode(map, {-17.15f, 0.0f, -11.5f});
    int nCor_WS    = addNavNode(map, {-17.15f, 0.0f, 11.5f});
    int nCor_E0    = addNavNode(map, {17.15f, 0.0f, 0.0f});
    int nCor_EN    = addNavNode(map, {17.15f, 0.0f, -11.5f});
    int nCor_ES    = addNavNode(map, {17.15f, 0.0f, 11.5f});
    addBiLink(map, nDW_Tunnel, nCor_W0);
    addBiLink(map, nCor_W0, nCor_WN);
    addBiLink(map, nCor_W0, nCor_WS);
    addBiLink(map, nCor_WN, nRW_Base);
    addBiLink(map, nCor_WN, nR_FrontW);
    addBiLink(map, nCor_WS, nB_FrontW);
    addBiLink(map, nDE_Tunnel, nCor_E0);
    addBiLink(map, nCor_E0, nCor_EN);
    addBiLink(map, nCor_E0, nCor_ES);
    addBiLink(map, nCor_EN, nR_FrontE);
    addBiLink(map, nCor_ES, nRE_Base);
    addBiLink(map, nCor_ES, nB_FrontE);

    // Upper Gantry 360° Ring & Vault Overlooks (y = 5.0)
    addBiLink(map, nG_RN_W, nG_RN_C);
    addBiLink(map, nG_RN_C, nG_RN_E);
    addBiLink(map, nG_RN_W, nG_N_W);
    addBiLink(map, nG_RN_C, nG_N_C);
    addBiLink(map, nG_RN_E, nG_N_E);
    addBiLink(map, nG_N_W, nG_N_C);
    addBiLink(map, nG_N_C, nG_N_E);
    addBiLink(map, nG_N_C, nG_ShfN);
    addBiLink(map, nG_N_W, nG_ShfN);
    addBiLink(map, nG_N_E, nG_ShfN);
    addBiLink(map, nG_N_W, nG_W);
    addBiLink(map, nG_ShfN, nG_W);
    addBiLink(map, nG_ShfN, nG_E);
    addBiLink(map, nG_W, nG_ShfS);
    addBiLink(map, nG_E, nG_ShfS);
    addBiLink(map, nG_W, nG_S_W);
    addBiLink(map, nG_E, nG_S_E);
    addBiLink(map, nG_ShfS, nG_S_C);
    addBiLink(map, nG_ShfS, nG_S_W);
    addBiLink(map, nG_ShfS, nG_S_E);
    addBiLink(map, nG_S_W, nG_S_C);
    addBiLink(map, nG_S_C, nG_S_E);
    addBiLink(map, nG_S_W, nG_BN_W);
    addBiLink(map, nG_S_C, nG_BN_C);
    addBiLink(map, nG_S_E, nG_BN_E);
    addBiLink(map, nG_BN_W, nG_BN_C);
    addBiLink(map, nG_BN_C, nG_BN_E);

    // 4 Vault Jump Pad Arcs -> Upper Gantry Overlooks
    addNavLink(map, nR_JP_W, nG_RN_W, true, false, false);
    addNavLink(map, nR_JP_E, nG_RN_E, true, false, false);
    addNavLink(map, nB_JP_W, nG_BN_W, true, false, false);
    addNavLink(map, nB_JP_E, nG_BN_E, true, false, false);

    // 2 Base-Escape Portal Warps
    addNavLink(map, nR_Tele, nDE_Mid, false, true, false);
    addNavLink(map, nB_Tele, nDW_Mid, false, true, false);

    // Fast Tactical Drop-Downs from Upper Gantry to Vaults & Turbine Hall
    addNavLink(map, nG_RN_C, nR_MidC, false, false, false, 0.85f);
    addNavLink(map, nG_BN_C, nB_MidC, false, false, false, 0.85f);
    addNavLink(map, nG_W, nT_W, false, false, false, 0.85f);
    addNavLink(map, nG_E, nT_E, false, false, false, 0.85f);

    return map;
}

// ============================================================================
// MAP 8: THE CRUCIBLE [1v1] (Ultra-Tight Aerowalk/Blood Run Quake Duel Arena!)
// ============================================================================

ArenaMap buildCrucibleDuelArena() {
    ArenaMap map;
    map.id = MapId::CrucibleDuel;
    map.name = "THE CRUCIBLE [1v1]";
    map.openSky = false;
    map.voidKillY = -12.0f;
    map.isCtfMap = false;
    map.redFlagPos = {0.0f, 0.0f, -13.0f};
    map.blueFlagPos = {0.0f, 0.0f, 13.0f};
    map.ambientColor = {0.36f, 0.34f, 0.40f};
    map.fogColor = {0.07f, 0.055f, 0.09f};
    map.fogStart = 20.0f;
    map.fogEnd = 78.0f;
    map.mapMin = {-21.0f, -2.5f, -21.0f};
    map.mapMax = {21.0f, 13.5f, 21.0f};

    map.brushes.reserve(180);

    const Vec3 wallNorth = {0.96f, 0.90f, 0.88f};
    const Vec3 wallSouth = {0.88f, 0.94f, 0.98f};

    // ------------------------------------------------------------------------
    // 1. TIGHT OUTER ENCLOSURE (x, z ∈ [-20, 20], y ∈ [-1.5, 13.0])
    // ------------------------------------------------------------------------
    addBox(map, {-21.0f, -1.5f, -21.0f}, {21.0f, 13.0f, -20.0f}, TexId::ConcreteDark, wallNorth, 0.28f);
    addBox(map, {-21.0f, -1.5f, 20.0f},  {21.0f, 13.0f, 21.0f},  TexId::ConcreteDark, wallSouth, 0.28f);
    addBox(map, {-21.0f, -1.5f, -20.0f}, {-20.0f, 13.0f, 20.0f}, TexId::ObsidianRune, wallNorth, 0.28f);
    addBox(map, {20.0f, -1.5f, -20.0f},  {21.0f, 13.0f, 20.0f},  TexId::ObsidianRune, wallSouth, 0.28f);

    // High-visibility directional wall trim bands (great Wall-Ride guides along East/West walls!)
    addGlowTrim(map, {-19.6f, 1.8f, -20.00f}, {19.6f, 2.30f, -19.92f}, TexId::TrimOrange);
    addGlowTrim(map, {-19.6f, 6.2f, -20.00f}, {19.6f, 6.75f, -19.92f}, TexId::TrimOrange);
    addGlowTrim(map, {-20.00f, 5.8f, -19.6f}, {-19.92f, 6.35f, 19.6f}, TexId::TrimOrange);

    addGlowTrim(map, {-19.6f, 1.8f, 19.92f},  {19.6f, 2.30f, 20.00f},  TexId::TrimCyan);
    addGlowTrim(map, {-19.6f, 6.2f, 19.92f},  {19.6f, 6.75f, 20.00f},  TexId::TrimCyan);
    addGlowTrim(map, {19.92f, 5.8f, -19.6f},  {20.00f, 6.35f, 19.6f},  TexId::TrimCyan);

    // High Ceiling (y = 12.4..13.0) + Overhead Steel Cross-Beams (y = 11.7..12.4)
    addBrush(map, {-21.0f, 12.4f, -21.0f}, {21.0f, 13.0f, 21.0f},
             TexId::ConcreteDark, TexId::ConcreteDark, TexId::CeilingPanel, {0.86f, 0.86f, 0.92f}, 0.24f);
    for (float bz : {-10.0f, 0.0f, 10.0f}) {
        addBox(map, {-20.0f, 11.7f, bz - 0.55f}, {20.0f, 12.4f, bz + 0.55f}, TexId::RustPlate, {0.84f, 0.82f, 0.88f}, 0.36f);
    }
    addGlowTrim(map, {-9.5f, 12.32f, -9.8f}, {9.5f, 12.40f, -9.2f}, TexId::TrimOrange, {1.0f, 0.72f, 0.42f});
    addGlowTrim(map, {-9.5f, 12.32f, 9.2f},  {9.5f, 12.40f, 9.8f},  TexId::TrimCyan,   {0.48f, 0.92f, 1.0f});

    // ------------------------------------------------------------------------
    // 2. CENTRAL SUNKEN COURTYARD FLOOR (y = 0.0) & GLOWING MAGMA GRATE VENT
    // ------------------------------------------------------------------------
    // Split main floor cleanly around central glowing magma grate chamber [-2.6, 2.6]
    addBrush(map, {-20.0f, -1.5f, -20.0f}, {20.0f, 0.0f, -2.6f},
             TexId::FloorTile, TexId::ConcreteDark, TexId::ConcreteDark, {0.95f, 0.93f, 0.96f}, 0.34f);
    addBrush(map, {-20.0f, -1.5f, 2.6f},   {20.0f, 0.0f, 20.0f},
             TexId::FloorTile, TexId::ConcreteDark, TexId::ConcreteDark, {0.93f, 0.95f, 0.98f}, 0.34f);
    addBrush(map, {-20.0f, -1.5f, -2.6f},  {-2.6f, 0.0f, 2.6f},
             TexId::FloorTile, TexId::ConcreteDark, TexId::ConcreteDark, {0.95f, 0.93f, 0.96f}, 0.34f);
    addBrush(map, {2.6f, -1.5f, -2.6f},    {20.0f, 0.0f, 2.6f},
             TexId::FloorTile, TexId::ConcreteDark, TexId::ConcreteDark, {0.93f, 0.95f, 0.98f}, 0.34f);

    // Recessed glowing magma grate chamber (walkable flush MetalGrate deck at y = 0.0, zero snag!)
    addBrush(map, {-2.6f, -1.5f, -2.6f}, {2.6f, -0.55f, 2.6f},
             TexId::MagmaGlow, TexId::MagmaGlow, TexId::MagmaGlow, {1.0f, 0.88f, 0.65f}, 0.35f, true, true, false);
    addBrush(map, {-2.6f, -0.14f, -2.6f}, {2.6f, 0.0f, 2.6f},
             TexId::MetalGrate, TexId::HazardStripe, TexId::RustPlate, {0.98f, 0.92f, 0.88f}, 0.50f);
    // Glowing magma grate vent strips (non-solid visual hearth)
    addGlowTrim(map, {-2.45f, 0.005f, -2.45f}, {2.45f, 0.03f, -2.15f}, TexId::MagmaGlow, {1.0f, 0.48f, 0.16f});
    addGlowTrim(map, {-2.45f, 0.005f, 2.15f},  {2.45f, 0.03f, 2.45f},  TexId::MagmaGlow, {1.0f, 0.48f, 0.16f});
    addGlowTrim(map, {-2.45f, 0.005f, -2.15f}, {-2.15f, 0.03f, 2.15f}, TexId::MagmaGlow, {1.0f, 0.48f, 0.16f});
    addGlowTrim(map, {2.15f, 0.005f, -2.15f},  {2.45f, 0.03f, 2.15f},  TexId::MagmaGlow, {1.0f, 0.48f, 0.16f});
    addGlowTrim(map, {-0.85f, 0.005f, -0.85f}, {0.85f, 0.03f, 0.85f},  TexId::MagmaGlow, {1.0f, 0.55f, 0.18f});

    // ------------------------------------------------------------------------
    // 3. 360° UPPER TIER: NORTH ARMOR LEDGE, SOUTH HEALTH BALCONY & E/W CATWALKS (y = 4.2)
    // ------------------------------------------------------------------------
    // North Mega Armor Ledge (z ∈ [-20, -12], y = 3.6..4.2, Orange Trim)
    addBrush(map, {-20.0f, 3.6f, -20.0f}, {20.0f, 4.2f, -12.0f},
             TexId::FloorTile, TexId::RustPlate, TexId::CeilingPanel, {0.96f, 0.91f, 0.90f}, 0.34f);
    addGlowTrim(map, {-13.5f, 3.70f, -12.06f}, {13.5f, 4.02f, -11.96f}, TexId::TrimOrange);

    // South Mega Health Balcony (z ∈ [12, 20], y = 3.6..4.2, Cyan Trim)
    addBrush(map, {-20.0f, 3.6f, 12.0f}, {20.0f, 4.2f, 20.0f},
             TexId::FloorTile, TexId::ConcreteDark, TexId::CeilingPanel, {0.90f, 0.95f, 0.98f}, 0.34f);
    addGlowTrim(map, {-13.5f, 3.70f, 11.96f}, {13.5f, 4.02f, 12.06f}, TexId::TrimCyan);

    // West & East High-Speed Wrap-Around Catwalks (x ∈ [±13.5, ±20.0], z ∈ [-12, 12], y = 3.6..4.2)
    addBrush(map, {-20.0f, 3.6f, -12.0f}, {-13.5f, 4.2f, 12.0f},
             TexId::MetalGrate, TexId::RustPlate, TexId::CeilingPanel, {0.95f, 0.92f, 0.94f}, 0.38f);
    addGlowTrim(map, {-13.56f, 3.70f, -11.8f}, {-13.46f, 4.02f, 11.8f}, TexId::TrimOrange);

    addBrush(map, {13.5f, 3.6f, -12.0f}, {20.0f, 4.2f, 12.0f},
             TexId::MetalGrate, TexId::RustPlate, TexId::CeilingPanel, {0.92f, 0.95f, 0.98f}, 0.38f);
    addGlowTrim(map, {13.46f, 3.70f, -11.8f}, {13.56f, 4.02f, 11.8f}, TexId::TrimCyan);

    // Low tactical peek parapets on N/S balconies (leaving wide center drop-down & side lanes!)
    addBox(map, {-3.4f, 4.2f, -12.45f}, {3.4f, 5.05f, -12.0f}, TexId::RustPlate, {0.96f, 0.90f, 0.88f}, 0.50f);
    addBox(map, {-3.4f, 4.2f, 12.0f},   {3.4f, 5.05f, 12.45f}, TexId::ConcreteDark, {0.88f, 0.94f, 0.98f}, 0.50f);

    // 4 Corner Support Columns under Catwalk/Balcony Junctions (y = 0.0..3.6)
    for (float sx : {-1.0f, 1.0f}) {
        for (float sz : {-1.0f, 1.0f}) {
            addBrush(map,
                     {sx * 13.8f - 0.50f, 0.0f, sz * 12.3f - 0.50f},
                     {sx * 13.8f + 0.50f, 3.6f, sz * 12.3f + 0.50f},
                     TexId::ConcreteDark, TexId::ObsidianRune, TexId::ConcreteDark, {0.88f, 0.88f, 0.92f}, 0.42f);
        }
    }

    // ------------------------------------------------------------------------
    // 4. UPPER CENTRAL SNIPER ARCH (y = 7.4, slab 6.9..7.4) — TELEPORTER PERCH!
    // ------------------------------------------------------------------------
    addBrush(map, {-5.8f, 6.9f, -2.1f}, {5.8f, 7.4f, 2.1f},
             TexId::MetalGrate, TexId::HazardStripe, TexId::CeilingPanel, {0.96f, 0.94f, 0.98f}, 0.42f);
    addGlowTrim(map, {-5.86f, 7.00f, -2.16f}, {5.86f, 7.30f, -2.06f}, TexId::TrimOrange);
    addGlowTrim(map, {-5.86f, 7.00f, 2.06f},  {5.86f, 7.30f, 2.16f},  TexId::TrimCyan);

    // Twin sleek courtyard arch piers supporting Sniper Arch (y = 0.0..6.9, tactical rocket cover!)
    addBrush(map, {-6.6f, 0.0f, -1.5f}, {-5.6f, 6.9f, 1.5f},
             TexId::ObsidianRune, TexId::ObsidianRune, TexId::ConcreteDark, {0.90f, 0.88f, 0.94f}, 0.38f);
    addBrush(map, {5.6f, 0.0f, -1.5f},  {6.6f, 6.9f, 1.5f},
             TexId::ObsidianRune, TexId::ObsidianRune, TexId::ConcreteDark, {0.88f, 0.90f, 0.96f}, 0.38f);
    addGlowTrim(map, {-6.66f, 0.5f, -0.35f}, {-6.56f, 6.5f, 0.35f}, TexId::TrimOrange);
    addGlowTrim(map, {6.56f, 0.5f, -0.35f},  {6.66f, 6.5f, 0.35f},  TexId::TrimCyan);

    // ------------------------------------------------------------------------
    // 5. 2 SNAPPY CLIMBABLE STAIRWAYS (y = 0.0 -> 4.2, recording map.stairs!)
    // ------------------------------------------------------------------------
    // NW Stairway: Courtyard -> North Mega Armor Ledge (14 steps: rise 0.30m, depth 0.643m)
    addStairZ(map, -11.5f, -7.8f, -3.0f, -12.0f, 0.0f, 4.2f, 14, true, 0.55f,
              TexId::MetalGrate, TexId::ConcreteDark, {0.95f, 0.92f, 0.94f});
    // SE Stairway: Courtyard -> South Mega Health Balcony (14 steps: rise 0.30m, depth 0.643m)
    addStairZ(map, 7.8f, 11.5f, 3.0f, 12.0f, 0.0f, 4.2f, 14, true, 0.55f,
              TexId::MetalGrate, TexId::ConcreteDark, {0.92f, 0.95f, 0.98f});

    // ------------------------------------------------------------------------
    // 6. 2 CRISP JUMP PADS (Lower Corners -> East/West Catwalks y = 4.2)
    // ------------------------------------------------------------------------
    // Apex = 4.2 + 2.6 = 6.8m -> head = 8.65m << ceiling beams (11.7m)!
    addVerifiedJumpPad(map, {-10.2f, 0.0f, 7.8f}, {-16.5f, 4.2f, 0.0f}, 2.6f, {1.0f, 0.68f, 0.22f});
    addVerifiedJumpPad(map, {10.2f, 0.0f, -7.8f}, {16.5f, 4.2f, 0.0f},  2.6f, {0.22f, 0.94f, 1.0f});

    // ------------------------------------------------------------------------
    // 7. 1 STRATEGIC TELEPORTER (NW Lower Corner -> Upper Sniper Arch!)
    // ------------------------------------------------------------------------
    {
        Teleporter tArch;
        tArch.entryPos = {-17.0f, 0.0f, -16.8f};
        tArch.radius = 1.30f;
        tArch.exitPos = {-3.5f, 7.4f, 0.0f};
        tArch.exitYaw = yawToward(tArch.exitPos.x, tArch.exitPos.z, 3.5f, 0.0f);
        tArch.color = {0.20f, 0.96f, 1.0f};
        addTeleporterArch(map, tArch.entryPos, tArch.exitPos, tArch.color, true);
        map.teleporters.push_back(tArch);
    }

    // ------------------------------------------------------------------------
    // 8. CLEAN 1v1 DUEL PICKUPS (16 Tight Competitive Objectives!)
    // ------------------------------------------------------------------------
    // 7 Duel Weapons
    addPickupItem(map, PickupType::WeaponShotgun,     {-16.5f, 5.05f, 6.5f},  14.0f); // West Catwalk South
    addPickupItem(map, PickupType::WeaponDesertEagle, {16.5f, 5.05f, -6.5f},  14.0f); // East Catwalk North
    addPickupItem(map, PickupType::WeaponSword,       {0.0f, 0.85f, 0.0f},    14.0f); // Center Courtyard Magma Vent!
    addPickupItem(map, PickupType::WeaponRocket,      {16.5f, 5.05f, 6.5f},   14.0f); // East Catwalk South
    addPickupItem(map, PickupType::WeaponRailgun,     {3.5f, 8.25f, 0.0f},    14.0f); // Upper Sniper Arch East!
    addPickupItem(map, PickupType::WeaponLightning,   {-16.5f, 5.05f, -6.5f}, 14.0f); // West Catwalk North
    addPickupItem(map, PickupType::WeaponPlasma,      {16.5f, 0.85f, 16.5f},  14.0f); // SE Lower Underpass

    // 2 Active Ability Pickups (Grapple & Double-Jump!)
    addPickupItem(map, PickupType::ActiveGrapple,     {0.0f, 0.85f, -16.5f},  22.0f); // North Lower Underpass
    addPickupItem(map, PickupType::ActiveDoubleJump,  {0.0f, 0.85f, 16.5f},   22.0f); // South Lower Underpass

    // Major Duel Timers & Sustains
    addPickupItem(map, PickupType::MegaArmor,         {0.0f, 5.05f, -16.0f},  28.0f); // North Mega Armor Ledge!
    addPickupItem(map, PickupType::MegaHealth,        {0.0f, 5.05f, 16.0f},   30.0f); // South Mega Health Balcony!
    addPickupItem(map, PickupType::HealthSmall,       {-16.8f, 0.85f, 0.0f},  16.0f); // West Lower Underpass
    addPickupItem(map, PickupType::HealthSmall,       {16.8f, 0.85f, 0.0f},   16.0f); // East Lower Underpass
    addPickupItem(map, PickupType::AmmoPack,          {-16.5f, 0.85f, 16.5f}, 14.0f); // SW Lower Underpass
    addPickupItem(map, PickupType::AmmoPack,          {16.5f, 0.85f, -16.5f}, 14.0f); // NE Lower Underpass
    addPickupItem(map, PickupType::QuadDamage,        {0.0f, 8.40f, 0.0f},    30.0f, true); // Upper Sniper Arch Surge!

    // ------------------------------------------------------------------------
    // 9. 8 UNOBSTRUCTED DUEL SPAWNS (4 RED, 4 BLUE)
    // ------------------------------------------------------------------------
    auto addSpawn = [&](float x, float y, float z, int team) {
        map.spawns.push_back({{x, y, z}, yawToward(x, z, 0.0f, 0.0f), team});
    };

    // 4 RED spawns (North half)
    addSpawn(-15.5f, 4.25f, -15.5f, 1); // NW Balcony
    addSpawn(15.5f, 4.25f, -15.5f, 1);  // NE Balcony
    addSpawn(-8.0f, 0.05f, -16.5f, 1);  // North Lower West
    addSpawn(8.0f, 0.05f, -16.5f, 1);   // North Lower East

    // 4 BLUE spawns (South half)
    addSpawn(-15.5f, 4.25f, 15.5f, 2);  // SW Balcony
    addSpawn(15.5f, 4.25f, 15.5f, 2);   // SE Balcony
    addSpawn(-8.0f, 0.05f, 16.5f, 2);   // South Lower West
    addSpawn(8.0f, 0.05f, 16.5f, 2);    // South Lower East

    // ------------------------------------------------------------------------
    // 10. 100% STRONGLY CONNECTED 3D DUEL NAV GRAPH (36 nodes!)
    // ------------------------------------------------------------------------
    // Lower Courtyard & Underpass Perimeter (y = 0.0)
    int nC_Mid    = addNavNode(map, {0.0f, 0.0f, 0.0f});       // WeaponSword (Magma Vent)
    int nC_N      = addNavNode(map, {0.0f, 0.0f, -6.5f});
    int nC_S      = addNavNode(map, {0.0f, 0.0f, 6.5f});
    int nC_NW     = addNavNode(map, {-9.65f, 0.0f, -1.5f});    // NW Stair base
    int nC_SE     = addNavNode(map, {9.65f, 0.0f, 1.5f});      // SE Stair base
    int nJP_SW    = addNavNode(map, {-10.2f, 0.10f, 7.8f});    // SW Jump Pad -> West Catwalk
    int nJP_NE    = addNavNode(map, {10.2f, 0.10f, -7.8f});    // NE Jump Pad -> East Catwalk

    int nUn_N     = addNavNode(map, {0.0f, 0.0f, -16.5f});     // ActiveGrapple
    int nUn_S     = addNavNode(map, {0.0f, 0.0f, 16.5f});      // ActiveDoubleJump
    int nUn_NW_Ap = addNavNode(map, {-17.0f, 0.0f, -12.5f});   // Teleporter approach along Z
    int nUn_Tele  = addNavNode(map, {-17.0f, 0.0f, -16.8f});   // Teleporter -> Sniper Arch
    int nUn_NE    = addNavNode(map, {16.5f, 0.0f, -16.5f});    // AmmoPack
    int nUn_SW    = addNavNode(map, {-16.5f, 0.0f, 16.5f});    // AmmoPack
    int nUn_SE    = addNavNode(map, {16.5f, 0.0f, 16.5f});     // WeaponPlasma
    int nUn_W     = addNavNode(map, {-16.8f, 0.0f, 0.0f});     // HealthSmall
    int nUn_E     = addNavNode(map, {16.8f, 0.0f, 0.0f});      // HealthSmall
    int nUn_NW_E  = addNavNode(map, {-8.0f, 0.0f, -16.5f});
    int nUn_NE_W  = addNavNode(map, {8.0f, 0.0f, -16.5f});
    int nUn_SW_E  = addNavNode(map, {-8.0f, 0.0f, 16.5f});
    int nUn_SE_W  = addNavNode(map, {8.0f, 0.0f, 16.5f});

    // Stairway Midpoints (y = 0 -> 4.2)
    int nSt_NW_M  = addNavNode(map, {-9.65f, 2.40f, -7.5f});
    int nSt_SE_M  = addNavNode(map, {9.65f, 2.40f, 7.5f});

    // Upper 360° Balcony & Catwalk Ring (y = 4.2)
    int nUp_N     = addNavNode(map, {0.0f, 4.2f, -16.0f});     // MegaArmor
    int nUp_NW_T  = addNavNode(map, {-9.65f, 4.2f, -14.8f});   // NW Stair top
    int nUp_NE    = addNavNode(map, {15.5f, 4.2f, -15.5f});
    int nUp_NW    = addNavNode(map, {-15.5f, 4.2f, -15.5f});
    int nUp_S     = addNavNode(map, {0.0f, 4.2f, 16.0f});      // MegaHealth
    int nUp_SE_T  = addNavNode(map, {9.65f, 4.2f, 14.8f});     // SE Stair top
    int nUp_SW    = addNavNode(map, {-15.5f, 4.2f, 15.5f});
    int nUp_SE    = addNavNode(map, {15.5f, 4.2f, 15.5f});
    int nCat_WN   = addNavNode(map, {-16.5f, 4.2f, -6.5f});    // WeaponLightning
    int nCat_WC   = addNavNode(map, {-16.5f, 4.2f, 0.0f});     // SW JP landing
    int nCat_WS   = addNavNode(map, {-16.5f, 4.2f, 6.5f});     // WeaponShotgun
    int nCat_EN   = addNavNode(map, {16.5f, 4.2f, -6.5f});     // WeaponDesertEagle
    int nCat_EC   = addNavNode(map, {16.5f, 4.2f, 0.0f});      // NE JP landing
    int nCat_ES   = addNavNode(map, {16.5f, 4.2f, 6.5f});      // WeaponRocket

    // Upper Sniper Arch (y = 7.4)
    int nArch_W   = addNavNode(map, {-3.5f, 7.4f, 0.0f});      // Teleporter exit
    int nArch_C   = addNavNode(map, {0.0f, 7.4f, 0.0f});       // QuadDamage
    int nArch_E   = addNavNode(map, {3.5f, 7.4f, 0.0f});       // WeaponRailgun

    // Lower Courtyard Links (routed cleanly around Sniper Arch piers at x=±6.1, z∈[-1.5,1.5])
    addBiLink(map, nC_Mid, nC_N);
    addBiLink(map, nC_Mid, nC_S);
    addBiLink(map, nC_N, nC_NW);
    addBiLink(map, nC_N, nJP_NE);
    addBiLink(map, nC_N, nUn_N);
    addBiLink(map, nC_S, nC_SE);
    addBiLink(map, nC_S, nJP_SW);
    addBiLink(map, nC_S, nUn_S);
    addBiLink(map, nC_NW, nJP_SW);
    addBiLink(map, nC_NW, nUn_W);
    addBiLink(map, nC_SE, nJP_NE);
    addBiLink(map, nC_SE, nUn_E);

    // Lower Underpass Perimeter Ring
    addBiLink(map, nUn_N, nUn_NW_E);
    addBiLink(map, nUn_N, nUn_NE_W);
    addBiLink(map, nUn_NE_W, nUn_NE);
    addBiLink(map, nUn_NE_W, nJP_NE);
    addBiLink(map, nUn_NE, nUn_E);
    addBiLink(map, nUn_E, nJP_NE);
    addBiLink(map, nUn_E, nUn_SE);
    addBiLink(map, nUn_SE, nUn_SE_W);
    addBiLink(map, nUn_SE_W, nUn_S);
    addBiLink(map, nUn_S, nUn_SW_E);
    addBiLink(map, nUn_SW_E, nUn_SW);
    addBiLink(map, nUn_SW_E, nJP_SW);
    addBiLink(map, nUn_SW, nUn_W);
    addBiLink(map, nUn_W, nJP_SW);
    addBiLink(map, nUn_W, nUn_NW_Ap);
    addBiLink(map, nUn_NW_Ap, nUn_Tele);
    addBiLink(map, nUn_NW_E, nUn_NW_Ap);

    // 2 Snappy Stairways (Courtyard <-> Upper Decks)
    addBiLink(map, nC_NW, nSt_NW_M);
    addBiLink(map, nSt_NW_M, nUp_NW_T);
    addBiLink(map, nC_SE, nSt_SE_M);
    addBiLink(map, nSt_SE_M, nUp_SE_T);

    // Upper 360° Balcony & Catwalk Loop
    addBiLink(map, nUp_NW, nUp_NW_T);
    addBiLink(map, nUp_NW_T, nUp_N);
    addBiLink(map, nUp_N, nUp_NE);
    addBiLink(map, nUp_NE, nCat_EN);
    addBiLink(map, nCat_EN, nCat_EC);
    addBiLink(map, nCat_EC, nCat_ES);
    addBiLink(map, nCat_ES, nUp_SE);
    addBiLink(map, nUp_SE, nUp_SE_T);
    addBiLink(map, nUp_SE_T, nUp_S);
    addBiLink(map, nUp_S, nUp_SW);
    addBiLink(map, nUp_SW, nCat_WS);
    addBiLink(map, nCat_WS, nCat_WC);
    addBiLink(map, nCat_WC, nCat_WN);
    addBiLink(map, nCat_WN, nUp_NW);

    // Upper Sniper Arch Links
    addBiLink(map, nArch_W, nArch_C);
    addBiLink(map, nArch_C, nArch_E);

    // 2 Jump Pad Arcs
    addNavLink(map, nJP_SW, nCat_WC, true, false, false);
    addNavLink(map, nJP_NE, nCat_EC, true, false, false);

    // 1 Strategic Teleporter Warp (NW Lower Corner -> Upper Sniper Arch)
    addNavLink(map, nUn_Tele, nArch_W, false, true, false);

    // Crisp Duel Drop-Downs (Sniper Arch & Upper Loop -> Lower Courtyard)
    addNavLink(map, nArch_C, nC_N, false, false, false, 0.85f);
    addNavLink(map, nArch_C, nC_S, false, false, false, 0.85f);
    addNavLink(map, nArch_E, nC_N, false, false, false, 0.85f);
    addNavLink(map, nArch_W, nC_S, false, false, false, 0.85f);
    addNavLink(map, nCat_WC, nJP_SW, false, false, false, 0.85f);
    addNavLink(map, nCat_EC, nJP_NE, false, false, false, 0.85f);
    addNavLink(map, nUp_N, nC_N, false, false, false, 0.90f);
    addNavLink(map, nUp_S, nC_S, false, false, false, 0.90f);

    return map;
}

// ============================================================================
// MAP 9: SOLAR CANYON [OUTDOOR] (Sprawling Open-Air Desert Mesa & Canyon!)
// ============================================================================

ArenaMap buildSolarCanyonArena() {
    ArenaMap map;
    map.id = MapId::SolarCanyon;
    map.name = "SOLAR CANYON [OUTDOOR]";
    map.openSky = true;
    map.voidKillY = -12.0f;
    map.isCtfMap = false;
    map.redFlagPos = {0.0f, 6.0f, -42.0f};
    map.blueFlagPos = {0.0f, 6.0f, 42.0f};
    map.skyHorizonColor = {0.72f, 0.54f, 0.34f};
    map.skyZenithColor = {0.16f, 0.38f, 0.72f};
    map.ambientColor = {0.46f, 0.42f, 0.36f};
    map.fogColor = {0.42f, 0.36f, 0.30f};
    map.fogStart = 55.0f;
    map.fogEnd = 165.0f;
    map.mapMin = {-56.0f, -4.0f, -56.0f};
    map.mapMax = {56.0f, 28.0f, 56.0f};

    map.brushes.reserve(300);

    // Rich sunlit desert sandstone, red-rock terracotta, sun-steel & turquoise oasis palette
    const Vec3 sandFloor   = {1.00f, 0.84f, 0.62f};
    const Vec3 redRock     = {0.94f, 0.52f, 0.34f};
    const Vec3 deepCanyon  = {0.84f, 0.42f, 0.28f};
    const Vec3 sandstone   = {0.98f, 0.70f, 0.46f};
    const Vec3 sunSteel    = {0.94f, 0.90f, 0.84f};
    const Vec3 solarAmber  = {1.00f, 0.68f, 0.22f};
    const Vec3 oasisTeal   = {0.18f, 0.96f, 0.88f};

    // ------------------------------------------------------------------------
    // 1. SUN-BAKED CANYON FLOOR (y = 0.0) & TOWERING RED-ROCK CANYON RIM (±54m)
    // ------------------------------------------------------------------------
    addBrush(map, {-54.0f, -2.0f, -54.0f}, {54.0f, 0.0f, 54.0f},
             TexId::FloorTile, TexId::ConcreteDark, TexId::ConcreteDark, sandFloor, 0.22f);

    // Solid Towering Red-Rock Canyon Rim Walls enclosing ±54m (y = -2..22)
    addBox(map, {-56.0f, -2.0f, -56.0f}, {56.0f, 22.0f, -54.0f}, TexId::ConcreteDark, redRock, 0.18f);
    addBox(map, {-56.0f, -2.0f, 54.0f},  {56.0f, 22.0f, 56.0f},  TexId::ConcreteDark, redRock, 0.18f);
    addBox(map, {-56.0f, -2.0f, -54.0f}, {-54.0f, 22.0f, 54.0f}, TexId::RustPlate,    deepCanyon, 0.18f);
    addBox(map, {54.0f, -2.0f, -54.0f},  {56.0f, 22.0f, 54.0f},  TexId::RustPlate,    deepCanyon, 0.18f);

    // Dramatic Stepped Red-Rock Mesa Skyline Strata high along canyon rim (y = 16.5..26.0)
    for (float c = -42.0f; c <= 42.0f; c += 21.0f) {
        addBox(map, {c - 7.5f, 18.0f, -56.0f}, {c + 7.5f, 25.5f, -52.5f}, TexId::ConcreteDark, sandstone, 0.22f);
        addBox(map, {c - 7.5f, 18.0f, 52.5f},  {c + 7.5f, 25.5f, 56.0f},  TexId::ConcreteDark, sandstone, 0.22f);
        addBox(map, {-56.0f, 18.0f, c - 7.5f}, {-52.5f, 25.5f, c + 7.5f}, TexId::ConcreteDark, redRock,   0.22f);
        addBox(map, {52.5f, 18.0f, c - 7.5f},  {56.0f, 25.5f, c + 7.5f},  TexId::ConcreteDark, redRock,   0.22f);
    }

    // Dry Riverbed Turquoise Oasis Guide Strips along central floor valley
    addGlowTrim(map, {-1.1f, 0.01f, -19.5f}, {1.1f, 0.04f, -3.5f}, TexId::TrimCyan, oasisTeal);
    addGlowTrim(map, {-1.1f, 0.01f, 3.5f},   {1.1f, 0.04f, 19.5f}, TexId::TrimCyan, oasisTeal);
    addGlowTrim(map, {-28.0f, 0.01f, -0.8f}, {-3.5f, 0.04f, 0.8f}, TexId::TrimOrange, solarAmber);
    addGlowTrim(map, {3.5f, 0.01f, -0.8f},   {28.0f, 0.04f, 0.8f}, TexId::TrimOrange, solarAmber);

    // ------------------------------------------------------------------------
    // 2. NORTH & SOUTH SANDSTONE-STEEL CANYON MESAS (y = 6.0) + WATCHTOWERS (y = 11.5)
    // ------------------------------------------------------------------------
    for (int side : {-1, 1}) {
        const float s = static_cast<float>(side);
        const bool isNorth = (side < 0);
        const TexId trimTex = isNorth ? TexId::TrimOrange : TexId::TrimCyan;
        const Vec3 trimCol  = isNorth ? solarAmber : oasisTeal;

        auto zSpan = [s](float a, float b) -> std::pair<float, float> {
            float za = s * a;
            float zb = s * b;
            return {std::min(za, zb), std::max(za, zb)};
        };

        // Main Mesa Plateau (x ∈ [-24, 24], z ∈ [±32, ±52], y = 0.0..6.0)
        auto [mZ0, mZ1] = zSpan(32.0f, 52.0f);
        addBrush(map, {-24.0f, 0.0f, mZ0}, {24.0f, 6.0f, mZ1},
                 TexId::FloorTile, TexId::RustPlate, TexId::ConcreteDark, sandstone, 0.24f);
        auto [mfZ0, mfZ1] = zSpan(31.92f, 32.08f);
        addGlowTrim(map, {-23.6f, 5.55f, mfZ0}, {23.6f, 5.90f, mfZ1}, trimTex, trimCol);

        // Mesa Courtyard Flag Dais marker at (0, 6.0, s*42.0)
        addGlowTrim(map, {-2.2f, 6.01f, s * 42.0f - 2.2f}, {2.2f, 6.05f, s * 42.0f + 2.2f}, trimTex, trimCol);

        // Mesa Front Sandstone Parapet Walls (wide central & side stair gaps left open!)
        auto [pZ0, pZ1] = zSpan(32.0f, 32.65f);
        addBox(map, {-8.2f, 6.0f, pZ0}, {-3.2f, 7.15f, pZ1}, TexId::ConcreteDark, redRock, 0.42f);
        addBox(map, {3.2f, 6.0f, pZ0},  {8.2f, 7.15f, pZ1},  TexId::ConcreteDark, redRock, 0.42f);

        // Twin Wide Climbable Switchback Rock/Steel Stairs (y = 0.0 -> 3.0 -> 6.0, map.stairs recorded!)
        auto [lsZ0, lsZ1] = zSpan(20.0f, 24.0f);
        // West Switchback
        addStairX(map, -24.0f, -14.0f, lsZ0, lsZ1, 0.0f, 3.0f, 10, true, 0.55f,
                  TexId::MetalGrate, TexId::RustPlate, sandstone);
        addBrush(map, {-14.0f, 0.0f, lsZ0}, {-9.5f, 3.0f, lsZ1},
                 TexId::FloorTile, TexId::RustPlate, TexId::ConcreteDark, sandstone, 0.34f);
        addStairZ(map, -14.0f, -9.5f, s * 24.0f, s * 32.0f, 3.0f, 6.0f, 10, true, 0.55f,
                  TexId::MetalGrate, TexId::RustPlate, sandstone);
        // East Switchback
        addStairX(map, 24.0f, 14.0f, lsZ0, lsZ1, 0.0f, 3.0f, 10, true, 0.55f,
                  TexId::MetalGrate, TexId::RustPlate, sandstone);
        addBrush(map, {9.5f, 0.0f, lsZ0}, {14.0f, 3.0f, lsZ1},
                 TexId::FloorTile, TexId::RustPlate, TexId::ConcreteDark, sandstone, 0.34f);
        addStairZ(map, 9.5f, 14.0f, s * 24.0f, s * 32.0f, 3.0f, 6.0f, 10, true, 0.55f,
                  TexId::MetalGrate, TexId::RustPlate, sandstone);

        // Towering Rear Mesa Watchtower (y = 11.5, slab 10.9..11.5, x ∈ [-6.5, 6.5], z ∈ [±45.5, ±51.5])
        auto [wZ0, wZ1] = zSpan(45.5f, 51.5f);
        addBrush(map, {-6.5f, 10.9f, wZ0}, {6.5f, 11.5f, wZ1},
                 TexId::MetalGrate, TexId::HazardStripe, TexId::CeilingPanel, sunSteel, 0.38f);
        auto [wtZ0, wtZ1] = zSpan(45.44f, 45.56f);
        addGlowTrim(map, {-6.4f, 11.00f, wtZ0}, {6.4f, 11.35f, wtZ1}, trimTex, trimCol);

        // 4 Watchtower Support Legs (y = 6.0..10.9, open underneath!)
        auto [laZ0, laZ1] = zSpan(45.5f, 46.7f);
        auto [lbZ0, lbZ1] = zSpan(50.3f, 51.5f);
        for (float sx : {-1.0f, 1.0f}) {
            float lx0 = (sx < 0) ? -6.5f : 5.3f;
            float lx1 = (sx < 0) ? -5.3f : 6.5f;
            addBox(map, {lx0, 6.0f, laZ0}, {lx1, 10.9f, laZ1}, TexId::ObsidianRune, redRock, 0.38f);
            addBox(map, {lx0, 6.0f, lbZ0}, {lx1, 10.9f, lbZ1}, TexId::ObsidianRune, redRock, 0.38f);
            // Solar Beacon Masts rising from rear corners to y = 16.5
            addBox(map, {lx0, 11.5f, lbZ0}, {lx1, 16.2f, lbZ1}, TexId::RustPlate, sunSteel, 0.40f);
            addGlowTrim(map, {lx0 + 0.15f, 16.2f, lbZ0 + 0.15f}, {lx1 - 0.15f, 17.1f, lbZ1 - 0.15f}, trimTex, trimCol);
        }

        // Front Watchtower Sniper Parapets (center drop-down gap x ∈ [-2.0, 2.0])
        auto [wpZ0, wpZ1] = zSpan(45.5f, 46.0f);
        addBox(map, {-6.5f, 11.5f, wpZ0}, {-2.0f, 12.40f, wpZ1}, TexId::RustPlate, sunSteel, 0.50f);
        addBox(map, {2.0f, 11.5f, wpZ0},  {6.5f, 12.40f, wpZ1},  TexId::RustPlate, sunSteel, 0.50f);
    }

    // ------------------------------------------------------------------------
    // 3. EAST & WEST CANYON RIDGE CLIFFS (y = 6.0) + CENTRAL SUSPENSION SKY-BRIDGE (y = 6.0)
    // ------------------------------------------------------------------------
    // West Canyon Ridge Cliff (x ∈ [-52, -34], z ∈ [-24, 24], y = 0.0..6.0)
    addBrush(map, {-52.0f, 0.0f, -24.0f}, {-34.0f, 6.0f, 24.0f},
             TexId::FloorTile, TexId::ConcreteDark, TexId::ConcreteDark, sandstone, 0.24f);
    addGlowTrim(map, {-34.08f, 5.55f, -23.5f}, {-33.94f, 5.90f, 23.5f}, TexId::TrimOrange, solarAmber);
    // Climbable Rock Stairway on North Face of West Ridge (z: -36 -> -24, 20 steps: rise 0.30m, depth 0.60m)
    addStairZ(map, -44.0f, -39.0f, -36.0f, -24.0f, 0.0f, 6.0f, 20, true, 0.55f,
              TexId::FloorTile, TexId::RustPlate, sandstone);

    // East Canyon Ridge Cliff (x ∈ [34, 52], z ∈ [-24, 24], y = 0.0..6.0)
    addBrush(map, {34.0f, 0.0f, -24.0f}, {52.0f, 6.0f, 24.0f},
             TexId::FloorTile, TexId::ConcreteDark, TexId::ConcreteDark, sandstone, 0.24f);
    addGlowTrim(map, {33.94f, 5.55f, -23.5f}, {34.08f, 5.90f, 23.5f}, TexId::TrimCyan, oasisTeal);
    // Climbable Rock Stairway on South Face of East Ridge (z: 36 -> 24, 20 steps: rise 0.30m, depth 0.60m)
    addStairZ(map, 39.0f, 44.0f, 36.0f, 24.0f, 0.0f, 6.0f, 20, true, 0.55f,
              TexId::FloorTile, TexId::RustPlate, sandstone);

    // Long Central Suspension Sky-Bridge spanning 68m from West Ridge to East Ridge (y = 6.0, slab 5.3..6.0)
    addBrush(map, {-34.0f, 5.3f, -3.2f}, {34.0f, 6.0f, 3.2f},
             TexId::MetalGrate, TexId::HazardStripe, TexId::RustPlate, sunSteel, 0.36f);
    // Widened Central Sky-Bridge Dais (x ∈ [-6.5, 6.5], z ∈ [-5.2, 5.2])
    addBrush(map, {-6.5f, 5.3f, -5.2f}, {6.5f, 6.0f, -3.2f},
             TexId::MetalGrate, TexId::TrimOrange, TexId::RustPlate, sunSteel, 0.38f);
    addBrush(map, {-6.5f, 5.3f, 3.2f},  {6.5f, 6.0f, 5.2f},
             TexId::MetalGrate, TexId::TrimCyan, TexId::RustPlate, sunSteel, 0.38f);
    addGlowTrim(map, {-33.5f, 5.42f, -3.26f}, {-6.5f, 5.76f, -3.16f}, TexId::TrimOrange, solarAmber);
    addGlowTrim(map, {6.5f, 5.42f, -3.26f},   {33.5f, 5.76f, -3.16f}, TexId::TrimOrange, solarAmber);
    addGlowTrim(map, {-33.5f, 5.42f, 3.16f},  {-6.5f, 5.76f, 3.26f},  TexId::TrimCyan, oasisTeal);
    addGlowTrim(map, {6.5f, 5.42f, 3.16f},    {33.5f, 5.76f, 3.26f},  TexId::TrimCyan, oasisTeal);

    // Towering Suspension Bridge Steel Pylons (x = ±14.0, y = 0..17.5) — Awesome Grapple Anchor Points!
    for (float sx : {-1.0f, 1.0f}) {
        float px0 = sx * 14.0f - 0.70f;
        float px1 = sx * 14.0f + 0.70f;
        addBox(map, {px0, 0.0f, -4.4f}, {px1, 17.5f, -3.2f}, TexId::RustPlate, sunSteel, 0.34f);
        addBox(map, {px0, 0.0f, 3.2f},  {px1, 17.5f, 4.4f},  TexId::RustPlate, sunSteel, 0.34f);
        // High overhead suspension yoke (y = 15.5..16.5 -> 9.5m clear above bridge deck!)
        addBox(map, {px0 - 0.1f, 15.5f, -4.5f}, {px1 + 0.1f, 16.5f, 4.5f}, TexId::HazardStripe, solarAmber, 0.42f);
        addGlowTrim(map, {px0 + 0.15f, 17.5f, -4.2f}, {px1 - 0.15f, 18.2f, -3.4f}, TexId::TrimOrange, solarAmber);
        addGlowTrim(map, {px0 + 0.15f, 17.5f, 3.4f},  {px1 - 0.15f, 18.2f, 4.2f},  TexId::TrimCyan, oasisTeal);
    }

    // ------------------------------------------------------------------------
    // 4. 2 NATURAL RED-ROCK STONE ARCHWAYS (Grapple Swings & Wall-Riding!)
    // ------------------------------------------------------------------------
    for (float sz : {-1.0f, 1.0f}) {
        float az0 = (sz < 0) ? -14.0f : 10.0f;
        float az1 = (sz < 0) ? -10.0f : 14.0f;
        // Massive sandstone arch legs (x ∈ [±19.5, ±24.0], y = 0..11.6)
        addBrush(map, {-24.0f, 0.0f, az0}, {-19.5f, 11.6f, az1},
                 TexId::ConcreteDark, TexId::RustPlate, TexId::ConcreteDark, redRock, 0.24f);
        addBrush(map, {19.5f, 0.0f, az0},  {24.0f, 11.6f, az1},
                 TexId::ConcreteDark, TexId::RustPlate, TexId::ConcreteDark, redRock, 0.24f);
        // Soaring overhead natural stone arch span (y = 11.4..13.8 -> 11.4m tall open canyon arch!)
        addBrush(map, {-24.0f, 11.4f, az0 + 0.2f}, {24.0f, 13.8f, az1 - 0.2f},
                 TexId::FloorTile, TexId::ConcreteDark, TexId::ConcreteDark, sandstone, 0.24f);
        // Tapered upper rock keystone crest (y = 13.8..15.2)
        addBrush(map, {-11.0f, 13.8f, az0 + 0.5f}, {11.0f, 15.2f, az1 - 0.5f},
                 TexId::FloorTile, TexId::RustPlate, TexId::ConcreteDark, redRock, 0.26f);
    }

    // ------------------------------------------------------------------------
    // 5. DRY RIVERBED BOULDERS & CANYON FLOOR COVER (Clear of Slide Lanes!)
    // ------------------------------------------------------------------------
    // 4 sculpted multi-tier desert sandstone boulders
    addBox(map, {-30.5f, 0.0f, -8.0f},  {-27.5f, 2.5f, -5.0f},  TexId::ConcreteDark, redRock,   0.34f);
    addBox(map, {-29.8f, 2.5f, -7.3f},  {-28.2f, 3.4f, -5.7f},  TexId::RustPlate,    sandstone, 0.38f);
    addBox(map, {27.5f, 0.0f, 5.0f},    {30.5f, 2.5f, 8.0f},    TexId::ConcreteDark, redRock,   0.34f);
    addBox(map, {28.2f, 2.5f, 5.7f},    {29.8f, 3.4f, 7.3f},    TexId::RustPlate,    sandstone, 0.38f);

    addBox(map, {-8.0f, 0.0f, -29.0f},  {-5.0f, 2.4f, -26.0f},  TexId::ConcreteDark, sandstone, 0.34f);
    addBox(map, {5.0f, 0.0f, 26.0f},    {8.0f, 2.4f, 29.0f},    TexId::ConcreteDark, sandstone, 0.34f);

    // 2 low canyon slide-cover sandstone outcrops
    addBox(map, {-30.2f, 0.0f, 5.5f},   {-27.8f, 1.7f, 7.8f},   TexId::RustPlate,    sandstone, 0.38f);
    addBox(map, {27.8f, 0.0f, -7.8f},   {30.2f, 1.7f, -5.5f},   TexId::RustPlate,    sandstone, 0.38f);

    // Ridge Cliff Cover Boulders (far back along ridges, clear of lanes & landings)
    addBox(map, {-49.0f, 6.0f, -6.5f},  {-46.2f, 9.2f, -4.0f},  TexId::ConcreteDark, redRock,   0.34f);
    addBox(map, {46.2f, 6.0f, 4.0f},    {49.0f, 9.2f, 6.5f},    TexId::ConcreteDark, redRock,   0.34f);

    // ------------------------------------------------------------------------
    // 6. 6 HIGH-LAUNCH CANYON JUMP PADS (100% Open-Sky Verified Arcs!)
    // ------------------------------------------------------------------------
    // 2x Mesa -> Watchtower High Launches (y = 6.0 -> 11.5)
    addVerifiedJumpPad(map, {-17.0f, 6.0f, -39.0f}, {-2.5f, 11.5f, -48.5f}, 3.0f, solarAmber);
    addVerifiedJumpPad(map, {17.0f, 6.0f, 39.0f},   {2.5f, 11.5f, 48.5f},   3.0f, oasisTeal);
    // 2x Canyon Floor -> East/West Ridge Cliffs (y = 0.0 -> 6.0)
    addVerifiedJumpPad(map, {-25.0f, 0.0f, -18.0f}, {-39.0f, 6.0f, -14.0f}, 3.8f, solarAmber);
    addVerifiedJumpPad(map, {25.0f, 0.0f, 18.0f},   {39.0f, 6.0f, 14.0f},   3.8f, oasisTeal);
    // 2x Canyon Floor -> Central Suspension Sky-Bridge (y = 0.0 -> 6.0, inside stone arches!)
    addVerifiedJumpPad(map, {-11.0f, 0.0f, 8.2f},   {-9.0f, 6.0f, 0.0f},    3.6f, oasisTeal);
    addVerifiedJumpPad(map, {11.0f, 0.0f, -8.2f},   {9.0f, 6.0f, 0.0f},     3.6f, solarAmber);

    // ------------------------------------------------------------------------
    // 7. TWIN OASIS PORTALS (SW/NE Floor Oasis -> Opposite Ridge Overlooks!)
    // ------------------------------------------------------------------------
    {
        Teleporter tSW;
        tSW.entryPos = {-44.0f, 0.0f, 36.0f};
        tSW.radius = 1.30f;
        tSW.exitPos = {42.0f, 6.0f, -15.0f};
        tSW.exitYaw = yawToward(tSW.exitPos.x, tSW.exitPos.z, 0.0f, 0.0f);
        tSW.color = oasisTeal;
        addTeleporterArch(map, tSW.entryPos, tSW.exitPos, tSW.color, true);
        map.teleporters.push_back(tSW);

        Teleporter tNE;
        tNE.entryPos = {44.0f, 0.0f, -36.0f};
        tNE.radius = 1.30f;
        tNE.exitPos = {-42.0f, 6.0f, 15.0f};
        tNE.exitYaw = yawToward(tNE.exitPos.x, tNE.exitPos.z, 0.0f, 0.0f);
        tNE.color = solarAmber;
        addTeleporterArch(map, tNE.entryPos, tNE.exitPos, tNE.color, true);
        map.teleporters.push_back(tNE);
    }

    // ------------------------------------------------------------------------
    // 8. ALL 11 SPREAD-OUT WEAPONS + 4 ACTIVES + SPARSE SUSTAINS!
    // ------------------------------------------------------------------------
    // All 11 Weapons (including Desert Eagle & Rift Katana!)
    addPickupItem(map, PickupType::WeaponShotgun,     {0.0f, 0.85f, -16.5f},  14.0f); // North Canyon Floor
    addPickupItem(map, PickupType::WeaponDesertEagle, {0.0f, 0.85f, 16.5f},   14.0f); // South Canyon Floor
    addPickupItem(map, PickupType::WeaponSword,       {0.0f, 0.85f, 0.0f},    14.0f); // Under Central Sky-Bridge!
    addPickupItem(map, PickupType::WeaponRailgun,     {0.0f, 12.35f, -48.5f}, 14.0f); // North Mesa Watchtower!
    addPickupItem(map, PickupType::WeaponIonLance,    {0.0f, 12.35f, 48.5f},  14.0f); // South Mesa Watchtower!
    addPickupItem(map, PickupType::WeaponRocket,      {-42.0f, 6.85f, 0.0f},  14.0f); // West Ridge Cliff Center
    addPickupItem(map, PickupType::WeaponPlasma,      {42.0f, 6.85f, 0.0f},   14.0f); // East Ridge Cliff Center
    addPickupItem(map, PickupType::WeaponLightning,   {-16.0f, 6.85f, -35.5f},14.0f); // North Mesa West Overlook
    addPickupItem(map, PickupType::WeaponFlak,        {16.0f, 6.85f, 35.5f},  14.0f); // South Mesa East Overlook
    addPickupItem(map, PickupType::WeaponGrenade,     {-32.0f, 0.85f, 36.0f}, 14.0f); // SW Canyon Floor
    addPickupItem(map, PickupType::WeaponNova,        {0.0f, 6.90f, 3.2f},    28.0f); // Central Sky-Bridge South!

    // 4 Spread-Out Active Ability Pickups (Grapple + Double-Jump + Shield + Repulsor!)
    addPickupItem(map, PickupType::ActiveGrapple,     {-22.0f, 6.85f, 0.0f},  22.0f); // Sky-Bridge West Span!
    addPickupItem(map, PickupType::ActiveDoubleJump,  {22.0f, 6.85f, 0.0f},   22.0f); // Sky-Bridge East Span!
    addPickupItem(map, PickupType::ActiveShield,      {16.0f, 6.85f, -35.5f}, 24.0f); // North Mesa East Overlook
    addPickupItem(map, PickupType::ActiveRepulsor,    {-16.0f, 6.85f, 35.5f}, 22.0f); // South Mesa West Overlook

    // Sparse Major Powerups & Sustains
    addPickupItem(map, PickupType::MegaArmor,         {0.0f, 6.85f, -3.2f},   28.0f); // Sky-Bridge Center North
    addPickupItem(map, PickupType::QuadDamage,        {0.0f, 7.00f, 0.0f},    30.0f, true); // Sky-Bridge Surge Center!
    addPickupItem(map, PickupType::MegaHealth,        {-27.0f, 0.85f, 0.0f},  30.0f); // West Canyon Oasis Floor
    addPickupItem(map, PickupType::HealthSmall,       {27.0f, 0.85f, 0.0f},   16.0f); // East Canyon Floor
    addPickupItem(map, PickupType::HealthSmall,       {0.0f, 6.85f, -35.0f},  16.0f); // North Mesa Front
    addPickupItem(map, PickupType::HealthSmall,       {0.0f, 6.85f, 35.0f},   16.0f); // South Mesa Front
    addPickupItem(map, PickupType::AmmoPack,          {32.0f, 0.85f, -36.0f}, 14.0f); // NE Canyon Floor
    addPickupItem(map, PickupType::AmmoPack,          {-32.0f, 0.85f, -36.0f},14.0f); // NW Canyon Floor
    addPickupItem(map, PickupType::AmmoPack,          {32.0f, 0.85f, 36.0f},  14.0f); // SE Canyon Floor

    // ------------------------------------------------------------------------
    // 9. 12 TEAM-TAGGED OUTDOOR CANYON SPAWNS (6 RED, 6 BLUE)
    // ------------------------------------------------------------------------
    auto addSpawn = [&](float x, float y, float z, int team) {
        map.spawns.push_back({{x, y, z}, yawToward(x, z, 0.0f, 0.0f), team});
    };

    // 6 RED Spawns (North Mesa, West Ridge & NE Floor)
    addSpawn(-10.0f, 6.05f, -44.0f, 1);
    addSpawn(10.0f, 6.05f, -44.0f, 1);
    addSpawn(-20.0f, 6.05f, -46.0f, 1);
    addSpawn(20.0f, 6.05f, -46.0f, 1);
    addSpawn(-42.0f, 6.05f, -18.0f, 1);
    addSpawn(30.0f, 0.05f, -26.0f, 1);

    // 6 BLUE Spawns (South Mesa, East Ridge & SW Floor)
    addSpawn(-10.0f, 6.05f, 44.0f, 2);
    addSpawn(10.0f, 6.05f, 44.0f, 2);
    addSpawn(-20.0f, 6.05f, 46.0f, 2);
    addSpawn(20.0f, 6.05f, 46.0f, 2);
    addSpawn(42.0f, 6.05f, 18.0f, 2);
    addSpawn(-30.0f, 0.05f, 26.0f, 2);

    // ------------------------------------------------------------------------
    // 10. 100% STRONGLY CONNECTED 3D CANYON NAV GRAPH (70 nodes!)
    // ------------------------------------------------------------------------
    // Canyon Floor Network (y = 0.0)
    int nF_Center  = addNavNode(map, {0.0f, 0.0f, 0.0f});       // WeaponSword
    int nF_N       = addNavNode(map, {0.0f, 0.0f, -16.5f});     // WeaponShotgun
    int nF_S       = addNavNode(map, {0.0f, 0.0f, 16.5f});      // WeaponDesertEagle
    int nF_W       = addNavNode(map, {-27.0f, 0.0f, 0.0f});     // MegaHealth
    int nF_E       = addNavNode(map, {27.0f, 0.0f, 0.0f});      // HealthSmall
    int nF_MidW    = addNavNode(map, {-14.0f, 0.0f, 0.0f});
    int nF_MidE    = addNavNode(map, {14.0f, 0.0f, 0.0f});

    int nJP_BrSW   = addNavNode(map, {-11.0f, 0.10f, 8.2f});    // JP -> Sky-Bridge W
    int nJP_BrNE   = addNavNode(map, {11.0f, 0.10f, -8.2f});    // JP -> Sky-Bridge E
    int nJP_NW     = addNavNode(map, {-25.0f, 0.10f, -18.0f});  // JP -> West Ridge N
    int nJP_SE     = addNavNode(map, {25.0f, 0.10f, 18.0f});    // JP -> East Ridge S

    int nF_NW_Pass = addNavNode(map, {-27.5f, 0.0f, -12.0f});   // West of North Arch leg
    int nF_NE_Pass = addNavNode(map, {27.5f, 0.0f, -12.0f});    // East of North Arch leg
    int nF_SW_Pass = addNavNode(map, {-27.5f, 0.0f, 12.0f});    // West of South Arch leg
    int nF_SE_Pass = addNavNode(map, {27.5f, 0.0f, 12.0f});     // East of South Arch leg
    int nF_NE_Mid  = addNavNode(map, {25.5f, 0.0f, -17.5f});    // Clear corridor between North Arch & NE Switchback
    int nF_SW_Mid  = addNavNode(map, {-25.5f, 0.0f, 17.5f});    // Clear corridor between South Arch & SW Switchback

    int nF_NW_C    = addNavNode(map, {-32.0f, 0.0f, -36.0f});   // AmmoPack NW
    int nF_NE_C    = addNavNode(map, {32.0f, 0.0f, -36.0f});    // AmmoPack NE
    int nF_SW_C    = addNavNode(map, {-32.0f, 0.0f, 36.0f});    // WeaponGrenade
    int nF_SE_C    = addNavNode(map, {32.0f, 0.0f, 36.0f});     // AmmoPack SE
    int nF_NE_Sp   = addNavNode(map, {30.0f, 0.0f, -26.0f});
    int nF_SW_Sp   = addNavNode(map, {-30.0f, 0.0f, 26.0f});
    int nF_NW_App  = addNavNode(map, {-30.0f, 0.0f, -26.0f});
    int nF_SE_App  = addNavNode(map, {30.0f, 0.0f, 26.0f});

    // Twin Oasis Portals (y = 0.0)
    int nPre_SW    = addNavNode(map, {-44.0f, 0.0f, 31.5f});    // Approach SW portal along Z
    int nTele_SW   = addNavNode(map, {-44.0f, 0.0f, 36.0f});    // SW Oasis Portal -> East Ridge N
    int nPre_NE    = addNavNode(map, {44.0f, 0.0f, -31.5f});    // Approach NE portal along Z
    int nTele_NE   = addNavNode(map, {44.0f, 0.0f, -36.0f});    // NE Oasis Portal -> West Ridge S

    // Switchback Mesa Stairs (y = 0 -> 3 -> 6)
    int nSW_NW_B   = addNavNode(map, {-25.5f, 0.0f, -22.0f});
    int nSW_NW_M   = addNavNode(map, {-11.75f, 3.0f, -22.0f});
    int nSW_NE_B   = addNavNode(map, {25.5f, 0.0f, -22.0f});
    int nSW_NE_M   = addNavNode(map, {11.75f, 3.0f, -22.0f});
    int nSW_SW_B   = addNavNode(map, {-25.5f, 0.0f, 22.0f});
    int nSW_SW_M   = addNavNode(map, {-11.75f, 3.0f, 22.0f});
    int nSW_SE_B   = addNavNode(map, {25.5f, 0.0f, 22.0f});
    int nSW_SE_M   = addNavNode(map, {11.75f, 3.0f, 22.0f});

    // Ridge Cliff Rock Stairs (y = 0 -> 6)
    int nRS_W_B    = addNavNode(map, {-41.5f, 0.0f, -37.5f});
    int nRS_W_M    = addNavNode(map, {-41.5f, 3.65f, -30.0f});
    int nRS_E_B    = addNavNode(map, {41.5f, 0.0f, 37.5f});
    int nRS_E_M    = addNavNode(map, {41.5f, 3.65f, 30.0f});

    // North Mesa Courtyard & Watchtower (y = 6.0 & y = 11.5)
    int nNM_WTop   = addNavNode(map, {-11.75f, 6.0f, -33.5f});
    int nNM_ETop   = addNavNode(map, {11.75f, 6.0f, -33.5f});
    int nNM_Front  = addNavNode(map, {0.0f, 6.0f, -35.0f});     // HealthSmall
    int nNM_Flag   = addNavNode(map, {0.0f, 6.0f, -42.0f});     // RED Flag
    int nNM_W      = addNavNode(map, {-16.0f, 6.0f, -35.5f});   // WeaponLightning
    int nNM_E      = addNavNode(map, {16.0f, 6.0f, -35.5f});    // ActiveShield
    int nNM_JP     = addNavNode(map, {-17.0f, 6.10f, -39.0f});  // JP -> North Watchtower
    int nNM_BackW  = addNavNode(map, {-14.0f, 6.0f, -44.0f});
    int nNM_BackE  = addNavNode(map, {14.0f, 6.0f, -44.0f});
    int nNW_Land   = addNavNode(map, {-2.5f, 11.5f, -48.5f});   // North Watchtower JP landing
    int nNW_Rail   = addNavNode(map, {0.0f, 11.5f, -48.5f});    // WeaponRailgun

    // South Mesa Courtyard & Watchtower (y = 6.0 & y = 11.5)
    int nSM_WTop   = addNavNode(map, {-11.75f, 6.0f, 33.5f});
    int nSM_ETop   = addNavNode(map, {11.75f, 6.0f, 33.5f});
    int nSM_Front  = addNavNode(map, {0.0f, 6.0f, 35.0f});      // HealthSmall
    int nSM_Flag   = addNavNode(map, {0.0f, 6.0f, 42.0f});      // BLUE Flag
    int nSM_W      = addNavNode(map, {-16.0f, 6.0f, 35.5f});    // ActiveRepulsor
    int nSM_E      = addNavNode(map, {16.0f, 6.0f, 35.5f});     // WeaponFlak
    int nSM_JP     = addNavNode(map, {17.0f, 6.10f, 39.0f});    // JP -> South Watchtower
    int nSM_BackW  = addNavNode(map, {-14.0f, 6.0f, 44.0f});
    int nSM_BackE  = addNavNode(map, {14.0f, 6.0f, 44.0f});
    int nSW_Land   = addNavNode(map, {2.5f, 11.5f, 48.5f});     // South Watchtower JP landing
    int nSW_Ion    = addNavNode(map, {0.0f, 11.5f, 48.5f});     // WeaponIonLance

    // West & East Canyon Ridge Cliffs + Central Suspension Sky-Bridge (y = 6.0)
    int nWR_N      = addNavNode(map, {-41.5f, 6.0f, -21.0f});   // West Ridge Stair top
    int nWR_JP     = addNavNode(map, {-39.0f, 6.0f, -14.0f});   // NW JP landing
    int nWR_Mid    = addNavNode(map, {-42.0f, 6.0f, 0.0f});     // WeaponRocket
    int nWR_S      = addNavNode(map, {-42.0f, 6.0f, 15.0f});    // NE Portal exit
    int nER_N      = addNavNode(map, {42.0f, 6.0f, -15.0f});    // SW Portal exit
    int nER_Mid    = addNavNode(map, {42.0f, 6.0f, 0.0f});      // WeaponPlasma
    int nER_JP     = addNavNode(map, {39.0f, 6.0f, 14.0f});     // SE JP landing
    int nER_S      = addNavNode(map, {41.5f, 6.0f, 21.0f});     // East Ridge Stair top

    int nBr_W      = addNavNode(map, {-22.0f, 6.0f, 0.0f});     // ActiveGrapple
    int nBr_JW     = addNavNode(map, {-9.0f, 6.0f, 0.0f});      // SW Bridge JP landing
    int nBr_C      = addNavNode(map, {0.0f, 6.0f, 0.0f});       // Quad / MegaArmor / Nova
    int nBr_JE     = addNavNode(map, {9.0f, 6.0f, 0.0f});       // NE Bridge JP landing
    int nBr_E      = addNavNode(map, {22.0f, 6.0f, 0.0f});      // ActiveDoubleJump

    // Canyon Floor Links (routed cleanly around arch legs, bridge pylons & boulders)
    addBiLink(map, nF_Center, nF_N);
    addBiLink(map, nF_Center, nF_S);
    addBiLink(map, nF_Center, nF_MidW);
    addBiLink(map, nF_Center, nF_MidE);
    addBiLink(map, nF_Center, nJP_BrSW);
    addBiLink(map, nF_Center, nJP_BrNE);
    addBiLink(map, nF_MidW, nF_W);
    addBiLink(map, nF_MidW, nJP_BrSW);
    addBiLink(map, nF_MidE, nF_E);
    addBiLink(map, nF_MidE, nJP_BrNE);
    addBiLink(map, nF_N, nJP_BrNE);
    addBiLink(map, nF_S, nJP_BrSW);

    addBiLink(map, nF_W, nF_NW_Pass);
    addBiLink(map, nF_W, nF_SW_Pass);
    addBiLink(map, nF_E, nF_NE_Pass);
    addBiLink(map, nF_E, nF_SE_Pass);

    addBiLink(map, nF_NW_Pass, nJP_NW);
    addBiLink(map, nJP_NW, nSW_NW_B);
    addBiLink(map, nSW_NW_B, nF_NW_App);
    addBiLink(map, nF_NW_App, nF_NW_C);
    addBiLink(map, nF_NW_C, nRS_W_B);

    addBiLink(map, nF_NE_Pass, nSW_NE_B);
    addBiLink(map, nSW_NE_B, nF_NE_Sp);
    addBiLink(map, nF_NE_Sp, nF_NE_C);
    addBiLink(map, nF_NE_C, nPre_NE);
    addBiLink(map, nPre_NE, nTele_NE);
    addBiLink(map, nF_NE_Sp, nPre_NE);

    addBiLink(map, nF_SW_Pass, nSW_SW_B);
    addBiLink(map, nSW_SW_B, nF_SW_Sp);
    addBiLink(map, nF_SW_Sp, nF_SW_C);
    addBiLink(map, nF_SW_C, nPre_SW);
    addBiLink(map, nPre_SW, nTele_SW);
    addBiLink(map, nF_SW_Sp, nPre_SW);

    addBiLink(map, nF_SE_Pass, nJP_SE);
    addBiLink(map, nJP_SE, nSW_SE_B);
    addBiLink(map, nSW_SE_B, nF_SE_App);
    addBiLink(map, nF_SE_App, nF_SE_C);
    addBiLink(map, nF_SE_C, nRS_E_B);

    addBiLink(map, nF_N, nJP_NW);
    addBiLink(map, nF_N, nF_NE_Mid);
    addBiLink(map, nF_NE_Mid, nSW_NE_B);
    addBiLink(map, nF_NE_Mid, nF_NE_Pass);
    addBiLink(map, nF_S, nJP_SE);
    addBiLink(map, nF_S, nF_SW_Mid);
    addBiLink(map, nF_SW_Mid, nSW_SW_B);
    addBiLink(map, nF_SW_Mid, nF_SW_Pass);

    // Switchback Mesa Stairs & Ridge Rock Stairs
    addBiLink(map, nSW_NW_B, nSW_NW_M);
    addBiLink(map, nSW_NW_M, nNM_WTop);
    addBiLink(map, nSW_NE_B, nSW_NE_M);
    addBiLink(map, nSW_NE_M, nNM_ETop);
    addBiLink(map, nSW_SW_B, nSW_SW_M);
    addBiLink(map, nSW_SW_M, nSM_WTop);
    addBiLink(map, nSW_SE_B, nSW_SE_M);
    addBiLink(map, nSW_SE_M, nSM_ETop);

    addBiLink(map, nRS_W_B, nRS_W_M);
    addBiLink(map, nRS_W_M, nWR_N);
    addBiLink(map, nRS_E_B, nRS_E_M);
    addBiLink(map, nRS_E_M, nER_S);

    // North Mesa Courtyard & Watchtower Links
    addBiLink(map, nNM_WTop, nNM_Front);
    addBiLink(map, nNM_ETop, nNM_Front);
    addBiLink(map, nNM_WTop, nNM_W);
    addBiLink(map, nNM_ETop, nNM_E);
    addBiLink(map, nNM_W, nNM_JP);
    addBiLink(map, nNM_JP, nNM_BackW);
    addBiLink(map, nNM_E, nNM_BackE);
    addBiLink(map, nNM_Front, nNM_Flag);
    addBiLink(map, nNM_BackW, nNM_Flag);
    addBiLink(map, nNM_BackE, nNM_Flag);
    addBiLink(map, nNW_Land, nNW_Rail);

    // South Mesa Courtyard & Watchtower Links
    addBiLink(map, nSM_WTop, nSM_Front);
    addBiLink(map, nSM_ETop, nSM_Front);
    addBiLink(map, nSM_WTop, nSM_W);
    addBiLink(map, nSM_ETop, nSM_E);
    addBiLink(map, nSM_E, nSM_JP);
    addBiLink(map, nSM_JP, nSM_BackE);
    addBiLink(map, nSM_W, nSM_BackW);
    addBiLink(map, nSM_Front, nSM_Flag);
    addBiLink(map, nSM_BackW, nSM_Flag);
    addBiLink(map, nSM_BackE, nSM_Flag);
    addBiLink(map, nSW_Land, nSW_Ion);

    // East/West Canyon Ridges & Long Central Suspension Sky-Bridge Links
    addBiLink(map, nWR_N, nWR_JP);
    addBiLink(map, nWR_JP, nWR_Mid);
    addBiLink(map, nWR_Mid, nWR_S);
    addBiLink(map, nWR_Mid, nBr_W);
    addBiLink(map, nWR_JP, nBr_W);
    addBiLink(map, nWR_S, nBr_W);

    addBiLink(map, nER_N, nER_Mid);
    addBiLink(map, nER_Mid, nER_JP);
    addBiLink(map, nER_JP, nER_S);
    addBiLink(map, nER_Mid, nBr_E);
    addBiLink(map, nER_N, nBr_E);
    addBiLink(map, nER_JP, nBr_E);

    addBiLink(map, nBr_W, nBr_JW);
    addBiLink(map, nBr_JW, nBr_C);
    addBiLink(map, nBr_C, nBr_JE);
    addBiLink(map, nBr_JE, nBr_E);

    // 6 High-Launch Canyon Jump Pad Arcs
    addNavLink(map, nNM_JP, nNW_Land, true, false, false);
    addNavLink(map, nSM_JP, nSW_Land, true, false, false);
    addNavLink(map, nJP_NW, nWR_JP, true, false, false);
    addNavLink(map, nJP_SE, nER_JP, true, false, false);
    addNavLink(map, nJP_BrSW, nBr_JW, true, false, false);
    addNavLink(map, nJP_BrNE, nBr_JE, true, false, false);

    // 2 Twin Oasis Portal Warps
    addNavLink(map, nTele_SW, nER_N, false, true, false);
    addNavLink(map, nTele_NE, nWR_S, false, true, false);

    // Fast Tactical Drop-Downs (Watchtowers -> Mesas, Mesas/Ridges/Sky-Bridge -> Canyon Floor)
    addNavLink(map, nNW_Rail, nNM_Flag, false, false, false, 0.85f);
    addNavLink(map, nSW_Ion, nSM_Flag, false, false, false, 0.85f);
    addNavLink(map, nNM_Front, nF_N, false, false, false, 0.85f);
    addNavLink(map, nSM_Front, nF_S, false, false, false, 0.85f);
    addNavLink(map, nWR_Mid, nF_W, false, false, false, 0.85f);
    addNavLink(map, nER_Mid, nF_E, false, false, false, 0.85f);
    addNavLink(map, nBr_JW, nJP_BrSW, false, false, false, 0.85f);
    addNavLink(map, nBr_JE, nJP_BrNE, false, false, false, 0.85f);

    return map;
}

// ============================================================================
// Collision & Spatial Query Functions
// ============================================================================

// ============================================================================
// AUTOMATIC BOT NAVIGATION (used by the newer, bigger maps)
// ============================================================================
// Places route points on every walkable surface and links two points when a player could
// walk (or drop) from one to the other: every step at most STEP_HEIGHT up, with head room
// along the whole way. Jump pads and teleporters are linked by the map itself afterwards.

namespace {

// Highest walkable top under (x, z) that is reachable from height curY (climb at most a step).
bool supportHeight(const ArenaMap& map, float x, float z, float curY, float& outY) {
    bool found = false;
    float best = -1e9f;
    for (const auto& b : map.brushes) {
        if (!b.solid || b.isHazardLava) continue;
        // tiny overlap so the seam between two stair steps still counts as ground
        if (x < b.min.x - 0.01f || x > b.max.x + 0.01f || z < b.min.z - 0.01f || z > b.max.z + 0.01f) continue;
        if (b.max.y > curY + STEP_HEIGHT + 0.05f) continue;
        if (b.max.y > best) {
            best = b.max.y;
            found = true;
        }
    }
    outY = best;
    return found;
}

// Room for a player standing at feet; anything lower than 'stepOver' (a stair step) is ignored
bool standsClear(const ArenaMap& map, const Vec3& feet, float halfW, float stepOver = 0.06f) {
    return !checkBoxCollision(map, {feet.x - halfW, feet.y + stepOver, feet.z - halfW},
                              {feet.x + halfW, feet.y + FIGHTER_HEIGHT - 0.02f, feet.z + halfW});
}

bool walkable(const ArenaMap& map, const Vec3& a, const Vec3& b) {
    float dist = lengthXZ(b - a);
    int n = std::max(2, static_cast<int>(dist / 0.35f));
    float y = a.y;
    for (int i = 1; i <= n; ++i) {
        float k = static_cast<float>(i) / static_cast<float>(n);
        float x = a.x + (b.x - a.x) * k;
        float z = a.z + (b.z - a.z) * k;
        float top = 0.0f;
        if (!supportHeight(map, x, z, y, top)) return false;
        if (y - top > 12.0f) return false;           // no fall damage, but no huge drops either
        y = top;
        if (!standsClear(map, {x, y, z}, 0.36f, STEP_HEIGHT * 0.9f)) return false;
    }
    return std::fabs(y - b.y) < 0.35f;
}

} // namespace

void autoBuildNav(ArenaMap& map, float spacing) {
    map.navNodes.clear();
    for (const auto& b : map.brushes) {
        if (!b.solid || b.isHazardLava) continue;
        float w = b.max.x - b.min.x, d = b.max.z - b.min.z;
        if (w < 1.6f || d < 1.6f) continue;
        int nx = std::max(1, static_cast<int>(w / spacing));
        int nz = std::max(1, static_cast<int>(d / spacing));
        for (int ix = 0; ix < nx; ++ix) {
            for (int iz = 0; iz < nz; ++iz) {
                Vec3 p = {b.min.x + w * (ix + 0.5f) / nx, b.max.y, b.min.z + d * (iz + 0.5f) / nz};
                if (p.x < map.mapMin.x + 1.0f || p.x > map.mapMax.x - 1.0f ||
                    p.z < map.mapMin.z + 1.0f || p.z > map.mapMax.z - 1.0f) continue;
                if (!standsClear(map, p, FIGHTER_HALF_W)) continue;
                bool dup = false;
                for (const auto& n : map.navNodes) {
                    if (lengthXZ(n.pos - p) < spacing * 0.45f && std::fabs(n.pos.y - p.y) < 0.8f) { dup = true; break; }
                }
                if (!dup) addNavNode(map, p);
            }
        }
    }
    // Stair steps are too narrow for the grid above: put route points along every recorded staircase
    for (const auto& st : map.stairs) {
        float len = lengthXZ(st.top - st.bottom);
        int n = std::max(2, static_cast<int>(std::ceil(len / 2.5f))) + 1;
        for (int i = 0; i <= n; ++i) {
            float k = static_cast<float>(i) / static_cast<float>(n);
            float x = st.bottom.x + (st.top.x - st.bottom.x) * k;
            float z = st.bottom.z + (st.top.z - st.bottom.z) * k;
            float y = 0.0f;
            if (!supportHeight(map, x, z, 1000.0f, y)) continue;
            Vec3 p = {x, y, z};
            if (!standsClear(map, p, 0.30f, STEP_HEIGHT * 0.9f)) continue;
            addNavNode(map, p);
        }
    }

    const float linkRange = spacing * 1.6f;
    for (size_t i = 0; i < map.navNodes.size(); ++i) {
        for (size_t j = 0; j < map.navNodes.size(); ++j) {
            if (i == j) continue;
            const Vec3& a = map.navNodes[i].pos;
            const Vec3& b = map.navNodes[j].pos;
            if (lengthXZ(b - a) > linkRange || b.y - a.y > 3.3f || a.y - b.y > 12.0f) continue;
            if (walkable(map, a, b)) addNavLink(map, static_cast<int>(i), static_cast<int>(j));
        }
    }
}

namespace {

int nearestNode(const ArenaMap& map, const Vec3& p) {
    int best = -1;
    float bd = 1e9f;
    for (size_t i = 0; i < map.navNodes.size(); ++i) {
        float d = length(map.navNodes[i].pos - p);
        if (d < bd) { bd = d; best = static_cast<int>(i); }
    }
    return best;
}

void linkPad(ArenaMap& map, const Vec3& pad, const Vec3& landing) {
    int a = nearestNode(map, pad), b = nearestNode(map, landing);
    if (a >= 0 && b >= 0 && a != b) addNavLink(map, a, b, true);
}

void addTeleporterPair(ArenaMap& map, const Vec3& entry, const Vec3& exit, float exitYaw, const Vec3& color, bool alongZ) {
    addTeleporterArch(map, entry, exit, color, alongZ);
    Teleporter tp;
    tp.entryPos = entry;
    tp.exitPos = exit + Vec3{0.0f, 0.05f, 0.0f};
    tp.exitYaw = exitYaw;
    tp.color = color;
    map.teleporters.push_back(tp);
}

void linkTeleporter(ArenaMap& map, const Vec3& entry, const Vec3& exit) {
    int a = nearestNode(map, entry), b = nearestNode(map, exit);
    if (a >= 0 && b >= 0 && a != b) addNavLink(map, a, b, false, true);
}

// Simple solid block with a top/side texture pair
void block(ArenaMap& map, float x0, float y0, float z0, float x1, float y1, float z1,
           TexId top, TexId side, const Vec3& tint, float uv = 0.30f) {
    addBrush(map, {x0, y0, z0}, {x1, y1, z1}, top, side, TexId::ConcreteDark, tint, uv);
}

} // namespace

// ============================================================================
// MAP 10: TITAN FORGEWORKS (huge 120m x 120m industrial arena)
// ============================================================================

ArenaMap buildTitanForgeArena() {
    ArenaMap map;
    map.id = MapId::TitanForge;
    map.name = "TITAN FORGEWORKS [LARGE]";
    map.openSky = false;
    map.voidKillY = -12.0f;
    map.ambientColor = {0.34f, 0.30f, 0.30f};
    map.fogColor = {0.10f, 0.07f, 0.06f};
    map.fogStart = 45.0f;
    map.fogEnd = 150.0f;
    map.skyHorizonColor = {0.28f, 0.12f, 0.06f};
    map.skyZenithColor = {0.05f, 0.03f, 0.03f};
    map.mapMin = {-61.0f, -6.0f, -61.0f};
    map.mapMax = {61.0f, 30.0f, 61.0f};
    map.redFlagPos = {0.0f, 0.0f, -48.0f};
    map.blueFlagPos = {0.0f, 0.0f, 48.0f};
    map.brushes.reserve(320);

    const Vec3 steel = {0.78f, 0.80f, 0.86f};
    const Vec3 rust = {0.92f, 0.66f, 0.50f};
    const Vec3 dark = {0.62f, 0.62f, 0.68f};
    const Vec3 ember = {1.00f, 0.55f, 0.18f};
    const Vec3 cyan = {0.25f, 0.90f, 1.00f};

    // Floor and walls
    block(map, -60, -2, -60, 60, 0, 60, TexId::FloorTile, TexId::ConcreteDark, steel, 0.20f);
    addBox(map, {-61, -2, -61}, {61, 20, -60}, TexId::RustPlate, dark, 0.2f);
    addBox(map, {-61, -2, 60}, {61, 20, 61}, TexId::RustPlate, dark, 0.2f);
    addBox(map, {-61, -2, -60}, {-60, 20, 60}, TexId::RustPlate, dark, 0.2f);
    addBox(map, {60, -2, -60}, {61, 20, 60}, TexId::RustPlate, dark, 0.2f);

    // Central Forge Plaza (y = 4) with a stair on each side
    block(map, -14, 0, -14, 14, 4, 14, TexId::MetalGrate, TexId::HazardStripe, steel, 0.28f);
    addGlowTrim(map, {-14.05f, 3.6f, -14.05f}, {14.05f, 3.9f, -13.95f}, TexId::TrimOrange, ember);
    addGlowTrim(map, {-14.05f, 3.6f, 13.95f}, {14.05f, 3.9f, 14.05f}, TexId::TrimOrange, ember);
    addStairZ(map, -2.5f, 2.5f, -21.0f, -14.0f, 0.0f, 4.0f, 10, true, 0.55f, TexId::MetalGrate, TexId::RustPlate, steel);
    addStairZ(map, -2.5f, 2.5f, 21.0f, 14.0f, 0.0f, 4.0f, 10, true, 0.55f, TexId::MetalGrate, TexId::RustPlate, steel);
    addStairX(map, -21.0f, -14.0f, -2.5f, 2.5f, 0.0f, 4.0f, 10, true, 0.55f, TexId::MetalGrate, TexId::RustPlate, steel);
    addStairX(map, 21.0f, 14.0f, -2.5f, 2.5f, 0.0f, 4.0f, 10, true, 0.55f, TexId::MetalGrate, TexId::RustPlate, steel);
    // Forge core on the plaza (cover) and a glowing crucible ring
    block(map, -3, 4, -3, 3, 6.4f, 3, TexId::MagmaGlow, TexId::ObsidianRune, ember, 0.4f);
    for (int sx : {-1, 1}) for (int sz : {-1, 1}) {
        block(map, sx * 7.0f - 1.2f, 4, sz * 7.0f - 1.2f, sx * 7.0f + 1.2f, 5.3f, sz * 7.0f + 1.2f,
              TexId::CrateAmmo, TexId::CrateAmmo, rust, 0.5f);
    }

    // Four corner towers (top y = 8) with a stair along the inner side
    for (int sx : {-1, 1}) for (int sz : {-1, 1}) {
        float cx = sx * 42.0f, cz = sz * 42.0f;
        block(map, cx - 7, 0, cz - 7, cx + 7, 8, cz + 7, TexId::MetalGrate, TexId::RustPlate, rust, 0.24f);
        addGlowTrim(map, {cx - 7.05f, 7.5f, cz - 7.05f}, {cx + 7.05f, 7.8f, cz + 7.05f}, TexId::TrimCyan, cyan);
        // Stair from the floor toward the map centre, along X
        float sx0 = cx - sx * 7.0f;                  // tower inner face
        addStairX(map, sx0 - sx * 13.0f, sx0, cz - sz * 5.0f - 2.0f, cz - sz * 5.0f + 2.0f, 0.0f, 8.0f, 16, true, 0.55f,
                  TexId::MetalGrate, TexId::RustPlate, steel);
        // Low parapet on the outer edges
        block(map, cx - 7, 8, cz + sz * 6.6f - 0.2f, cx + 7, 9.1f, cz + sz * 6.6f + 0.2f, TexId::ConcreteDark, TexId::RustPlate, dark);
    }

    // Long cover walls and crates across the floor
    const float walls[][4] = {
        {-36, -22, -26, -21}, {26, -22, 36, -21}, {-36, 21, -26, 22}, {26, 21, 36, 22},
        {-17, -38, -16, -28}, {16, -38, 17, -28}, {-17, 28, -16, 38}, {16, 28, 17, 38},
        {-52, -6, -51, 6}, {51, -6, 52, 6}, {-6, -52, 6, -51}, {-6, 51, 6, 52},
    };
    for (const auto& w : walls) block(map, w[0], 0, w[1], w[2], 2.4f, w[3], TexId::ConcreteDark, TexId::HazardStripe, dark);
    const float crates[][3] = {
        {-30, -8, 1.6f}, {30, 8, 1.6f}, {-8, 30, 1.6f}, {8, -30, 1.6f},
        {-46, 20, 2.2f}, {46, -20, 2.2f}, {20, 46, 2.2f}, {-20, -46, 2.2f},
        {-18, -32, 1.2f}, {18, 32, 1.2f}, {32, -14, 1.2f}, {-32, 14, 1.2f},
    };
    for (const auto& c : crates) block(map, c[0] - 1.3f, 0, c[1] - 1.3f, c[0] + 1.3f, c[2], c[1] + 1.3f, TexId::CrateHealth, TexId::CrateHealth, rust, 0.5f);

    // Side catwalks along the east and west walls (y = 3), stairs at both ends
    for (int sx : {-1, 1}) {
        float x0 = sx * 60.0f, x1 = sx * 55.0f;
        block(map, std::min(x0, x1), 0, -26, std::max(x0, x1), 3, 26, TexId::MetalGrate, TexId::RustPlate, steel, 0.3f);
        addStairZ(map, std::min(x0, x1), std::max(x0, x1), -34.0f, -26.0f, 0.0f, 3.0f, 8, true, 0.55f, TexId::MetalGrate, TexId::RustPlate, steel);
        addStairZ(map, std::min(x0, x1), std::max(x0, x1), 34.0f, 26.0f, 0.0f, 3.0f, 8, true, 0.55f, TexId::MetalGrate, TexId::RustPlate, steel);
    }

    autoBuildNav(map, 4.0f);

    // Jump pads: plaza corners up to the towers, tower tops back to the plaza
    for (int sx : {-1, 1}) for (int sz : {-1, 1}) {
        Vec3 padTop = {sx * 11.5f, 4.0f, sz * 11.5f};
        Vec3 landing = {sx * 38.5f, 8.0f, sz * 38.5f};
        addVerifiedJumpPad(map, padTop, landing, 3.0f, ember);
        linkPad(map, padTop, landing);
    }
    // Teleporters between opposite corners of the floor
    addTeleporterPair(map, {-52.0f, 0.0f, 30.0f}, {48.0f, 0.0f, -30.0f}, yawToward(48, -30, 0, 0), cyan, true);
    addTeleporterPair(map, {52.0f, 0.0f, 30.0f}, {-48.0f, 0.0f, -30.0f}, yawToward(-48, -30, 0, 0), ember, true);
    linkTeleporter(map, {-52.0f, 0.0f, 30.0f}, {48.0f, 0.0f, -30.0f});
    linkTeleporter(map, {52.0f, 0.0f, 30.0f}, {-48.0f, 0.0f, -30.0f});

    // Pickups (y + 0.85 above the surface)
    auto pk = [&](PickupType t, float x, float y, float z, float dur, bool surge = false) {
        addPickupItem(map, t, {x, y + 0.85f, z}, dur, surge);
    };
    pk(PickupType::QuadDamage, 0, 4.0f, -9.5f, 45.0f);
    pk(PickupType::MegaArmor, 42, 8, 42, 30.0f);
    pk(PickupType::MegaHealth, -42, 8, -42, 30.0f);
    pk(PickupType::WeaponNova, 42, 8, -42, 20.0f);
    pk(PickupType::WeaponRailgun, -42, 8, 42, 20.0f);
    pk(PickupType::WeaponRocket, -9.5f, 4, 4, 20.0f);
    pk(PickupType::WeaponShotgun, 9.5f, 4, -4, 20.0f);
    pk(PickupType::WeaponLightning, -57.5f, 3, 0, 20.0f);
    pk(PickupType::WeaponIonLance, 57.5f, 3, 0, 20.0f);
    pk(PickupType::WeaponGrenade, 0, 0, -36, 20.0f);
    pk(PickupType::WeaponFlak, 0, 0, 36, 20.0f);
    pk(PickupType::WeaponPlasma, -36, 0, 0, 20.0f);
    pk(PickupType::WeaponDesertEagle, 36, 0, 0, 20.0f);
    pk(PickupType::WeaponSword, 0, 0, -56, 20.0f);
    pk(PickupType::ActiveGrapple, -30, 0, -30, 25.0f);
    pk(PickupType::ActiveDoubleJump, 30, 0, 30, 25.0f);
    pk(PickupType::ActiveShield, 30, 0, -30, 25.0f);
    pk(PickupType::ActiveRepulsor, -30, 0, 30, 25.0f);
    for (int sx : {-1, 1}) for (int sz : {-1, 1}) {
        pk(PickupType::HealthSmall, sx * 18.0f, 0, sz * 26.0f, 16.0f);
        pk(PickupType::ArmorShard, sx * 26.0f, 0, sz * 18.0f, 16.0f);
        pk(PickupType::AmmoPack, sx * 48.0f, 0, sz * 12.0f, 14.0f);
    }

    // Spawns all around the floor and on the catwalks
    const float sp[][4] = {
        {-50, 0, -50, 0}, {50, 0, 50, 0}, {-50, 0, 50, 0}, {50, 0, -50, 0},
        {0, 0, -44, 1}, {-8, 0, -44, 1}, {8, 0, -44, 1}, {0, 0, 44, 2}, {-8, 0, 44, 2}, {8, 0, 44, 2},
        {-30, 0, 0, 0}, {30, 0, 0, 0}, {-57.5f, 3, -18, 0}, {57.5f, 3, 18, 0}, {-25, 0, -48, 1}, {25, 0, 48, 2},
    };
    for (const auto& s : sp) {
        map.spawns.push_back({{s[0], s[1] + 0.05f, s[2]}, yawToward(s[0], s[2], 0.0f, 0.0f), static_cast<int>(s[3])});
    }
    return map;
}

// ============================================================================
// MAP 11: GLACIER OUTPOST (huge 110m x 110m open-sky snowfield)
// ============================================================================

ArenaMap buildGlacierOutpostArena() {
    ArenaMap map;
    map.id = MapId::GlacierOutpost;
    map.name = "GLACIER OUTPOST [LARGE]";
    map.openSky = true;
    map.voidKillY = -12.0f;
    map.ambientColor = {0.46f, 0.50f, 0.58f};
    map.fogColor = {0.70f, 0.78f, 0.88f};
    map.fogStart = 50.0f;
    map.fogEnd = 160.0f;
    // The sky is drawn about 1.7x brighter than these values (and the horizon band 2.2x)
    map.skyHorizonColor = {0.42f, 0.47f, 0.53f};
    map.skyZenithColor = {0.15f, 0.26f, 0.44f};
    map.mapMin = {-56.0f, -6.0f, -56.0f};
    map.mapMax = {56.0f, 30.0f, 56.0f};
    map.redFlagPos = {0.0f, 3.0f, -42.0f};
    map.blueFlagPos = {0.0f, 3.0f, 42.0f};
    map.brushes.reserve(320);

    const Vec3 snow = {0.94f, 0.97f, 1.00f};
    const Vec3 ice = {0.62f, 0.86f, 1.00f};
    const Vec3 rock = {0.62f, 0.66f, 0.74f};
    const Vec3 bunker = {0.72f, 0.76f, 0.70f};
    const Vec3 warn = {1.00f, 0.62f, 0.20f};
    const Vec3 aqua = {0.30f, 0.95f, 1.00f};

    // Snowfield floor, glacier cliffs all around
    block(map, -55, -2, -55, 55, 0, 55, TexId::FloorTile, TexId::ConcreteDark, snow, 0.18f);
    addBox(map, {-56, -2, -56}, {56, 22, -55}, TexId::ConcreteDark, rock, 0.18f);
    addBox(map, {-56, -2, 55}, {56, 22, 56}, TexId::ConcreteDark, rock, 0.18f);
    addBox(map, {-56, -2, -55}, {-55, 22, 55}, TexId::ConcreteDark, rock, 0.18f);
    addBox(map, {55, -2, -55}, {56, 22, 55}, TexId::ConcreteDark, rock, 0.18f);
    for (float c = -40.0f; c <= 40.0f; c += 20.0f) {
        block(map, c - 6, 0, -55, c + 6, 5.5f, -51, TexId::FloorTile, TexId::ConcreteDark, snow, 0.25f);
        block(map, c - 6, 0, 51, c + 6, 5.5f, 55, TexId::FloorTile, TexId::ConcreteDark, snow, 0.25f);
    }

    // Frozen lake in the centre (flat, glowing ice) with a radio tower
    block(map, -16, -0.3f, -16, 16, 0.0f, 16, TexId::FloorTile, TexId::ConcreteDark, ice, 0.25f);
    addGlowTrim(map, {-16, 0.01f, -16}, {16, 0.04f, -15.8f}, TexId::TrimCyan, aqua);
    addGlowTrim(map, {-16, 0.01f, 15.8f}, {16, 0.04f, 16}, TexId::TrimCyan, aqua);
    block(map, -2.5f, 0, -2.5f, 2.5f, 10, 2.5f, TexId::MetalGrate, TexId::HazardStripe, rock, 0.3f);   // tower core
    block(map, -5.5f, 10, -5.5f, 5.5f, 10.6f, 5.5f, TexId::MetalGrate, TexId::HazardStripe, bunker, 0.3f); // top deck

    // North and south bunkers (roof y = 3) with doorways and a stair to the roof
    for (int sz : {-1, 1}) {
        float z0 = sz * 34.0f, z1 = sz * 48.0f;
        float zn = std::min(z0, z1), zf = std::max(z0, z1);
        block(map, -14, 2.6f, zn, 14, 3.0f, zf, TexId::MetalGrate, TexId::ConcreteDark, bunker, 0.28f); // roof
        // walls with gaps for doors
        block(map, -14, 0, zn, -12.5f, 2.6f, zf, TexId::ConcreteDark, TexId::RustPlate, bunker);
        block(map, 12.5f, 0, zn, 14, 2.6f, zf, TexId::ConcreteDark, TexId::RustPlate, bunker);
        float front = sz < 0 ? zf : zn;
        block(map, -12.5f, 0, front - 0.6f, -3, 2.6f, front + 0.6f, TexId::ConcreteDark, TexId::RustPlate, bunker);
        block(map, 3, 0, front - 0.6f, 12.5f, 2.6f, front + 0.6f, TexId::ConcreteDark, TexId::RustPlate, bunker);
        addGlowTrim(map, {-14.05f, 2.2f, front - 0.62f}, {14.05f, 2.45f, front + 0.62f}, TexId::TrimOrange, warn);
        // stair up to the roof on the east side
        addStairX(map, 22.0f, 14.0f, zn + 3.0f, zn + 7.0f, 0.0f, 3.0f, 8, true, 0.55f, TexId::MetalGrate, TexId::RustPlate, bunker);
        // roof parapet at the back
        float back = sz < 0 ? zn : zf;
        block(map, -14, 3.0f, back - 0.25f, 14, 4.1f, back + 0.25f, TexId::ConcreteDark, TexId::RustPlate, bunker);
    }

    // Ice ridges east and west (top y = 2.5) with stairs at each end
    for (int sx : {-1, 1}) {
        float x0 = sx * 30.0f, x1 = sx * 38.0f;
        float xa = std::min(x0, x1), xb = std::max(x0, x1);
        block(map, xa, 0, -18, xb, 2.5f, 18, TexId::FloorTile, TexId::ConcreteDark, ice, 0.25f);
        addStairZ(map, xa, xb, -25.0f, -18.0f, 0.0f, 2.5f, 7, true, 0.55f, TexId::FloorTile, TexId::ConcreteDark, snow);
        addStairZ(map, xa, xb, 25.0f, 18.0f, 0.0f, 2.5f, 7, true, 0.55f, TexId::FloorTile, TexId::ConcreteDark, snow);
        // ice tunnel through the outer side: roof over a corridor
        float tx0 = sx * 44.0f, tx1 = sx * 52.0f;
        float ta = std::min(tx0, tx1), tb = std::max(tx0, tx1);
        block(map, ta, 3.2f, -14, tb, 4.0f, 14, TexId::FloorTile, TexId::ConcreteDark, ice, 0.25f);
        float wx = (sx > 0) ? ta : tb - 0.8f;   // wall on the side facing the middle, with a doorway
        block(map, wx, 0, -14, wx + 0.8f, 3.2f, -4, TexId::ConcreteDark, TexId::ConcreteDark, ice);
        block(map, wx, 0, 4, wx + 0.8f, 3.2f, 14, TexId::ConcreteDark, TexId::ConcreteDark, ice);
    }

    // Snow drifts and supply crates for cover
    const float cover[][4] = {
        {-24, -26, 1.4f, 3.0f}, {24, 26, 1.4f, 3.0f}, {-24, 26, 1.4f, 3.0f}, {24, -26, 1.4f, 3.0f},
        {-8, -24, 1.8f, 1.4f}, {8, 24, 1.8f, 1.4f}, {-20, 0, 1.2f, 1.6f}, {20, 0, 1.2f, 1.6f},
        {-42, -34, 2.2f, 2.0f}, {42, 34, 2.2f, 2.0f}, {-42, 34, 2.2f, 2.0f}, {42, -34, 2.2f, 2.0f},
    };
    for (const auto& c : cover) {
        block(map, c[0] - c[3], 0, c[1] - c[3], c[0] + c[3], c[2], c[1] + c[3], TexId::FloorTile, TexId::ConcreteDark, snow, 0.35f);
    }

    autoBuildNav(map, 4.0f);

    // Jump pads to the radio tower deck, and from the ridges to the bunker roofs
    for (int sx : {-1, 1}) {
        Vec3 pad = {sx * 9.0f, 0.0f, 0.0f};
        Vec3 land = {sx * 3.8f, 10.6f, 0.0f};
        addVerifiedJumpPad(map, pad, land, 2.5f, aqua);
        linkPad(map, pad, land);
    }
    for (int sz : {-1, 1}) {
        Vec3 pad = {-34.0f, 2.5f, sz * 12.0f};
        Vec3 land = {-8.0f, 3.0f, sz * 40.0f};
        addVerifiedJumpPad(map, pad, land, 3.0f, warn);
        linkPad(map, pad, land);
    }
    // Teleporters linking the two tunnels
    addTeleporterPair(map, {-48.0f, 0.0f, 0.0f}, {44.0f, 0.0f, 22.0f}, yawToward(44, 22, 0, 0), aqua, false);
    addTeleporterPair(map, {48.0f, 0.0f, 0.0f}, {-44.0f, 0.0f, -22.0f}, yawToward(-44, -22, 0, 0), warn, false);
    linkTeleporter(map, {-48.0f, 0.0f, 0.0f}, {44.0f, 0.0f, 22.0f});
    linkTeleporter(map, {48.0f, 0.0f, 0.0f}, {-44.0f, 0.0f, -22.0f});

    auto pk = [&](PickupType t, float x, float y, float z, float dur, bool surge = false) {
        addPickupItem(map, t, {x, y + 0.85f, z}, dur, surge);
    };
    pk(PickupType::QuadDamage, 0, 10.6f, 0, 45.0f);
    pk(PickupType::MegaHealth, 0, 3.0f, -40, 30.0f);
    pk(PickupType::MegaArmor, 0, 3.0f, 40, 30.0f);
    pk(PickupType::WeaponRailgun, -34, 2.5f, 0, 20.0f);
    pk(PickupType::WeaponIonLance, 34, 2.5f, 0, 20.0f);
    pk(PickupType::WeaponRocket, 0, 0, -20, 20.0f);
    pk(PickupType::WeaponGrenade, 0, 0, 20, 20.0f);
    pk(PickupType::WeaponShotgun, -48, 0, -9, 20.0f);
    pk(PickupType::WeaponFlak, 48, 0, 9, 20.0f);
    pk(PickupType::WeaponLightning, -8, 0, -41, 20.0f);
    pk(PickupType::WeaponPlasma, 8, 0, 41, 20.0f);
    pk(PickupType::WeaponDesertEagle, -24, 0, 12, 20.0f);
    pk(PickupType::WeaponSword, 24, 0, -12, 20.0f);
    pk(PickupType::WeaponNova, 0, 0, -10, 30.0f);
    pk(PickupType::ActiveGrapple, -12, 0, 0, 25.0f);
    pk(PickupType::ActiveDoubleJump, 12, 0, 0, 25.0f);
    pk(PickupType::ActiveChrono, -44, 0, 44, 25.0f);
    pk(PickupType::ActiveGravSlam, 44, 0, -44, 25.0f);
    for (int sx : {-1, 1}) for (int sz : {-1, 1}) {
        pk(PickupType::HealthSmall, sx * 20.0f, 0, sz * 14.0f, 16.0f);
        pk(PickupType::ArmorShard, sx * 14.0f, 0, sz * 28.0f, 16.0f);
        pk(PickupType::AmmoPack, sx * 40.0f, 0, sz * 22.0f, 14.0f);
    }

    const float sp[][4] = {
        {-46, 0, -46, 1}, {46, 0, -46, 1}, {-46, 0, 46, 2}, {46, 0, 46, 2},
        {0, 0, -30, 1}, {-6, 0, -41, 1}, {6, 0, -41, 1}, {0, 0, 30, 2}, {-6, 0, 41, 2}, {6, 0, 41, 2},
        {-26, 0, 0, 0}, {26, 0, 0, 0}, {-48, 0, -26, 0}, {48, 0, 26, 0}, {-30, 0, 40, 0}, {30, 0, -40, 0},
    };
    for (const auto& s : sp) {
        map.spawns.push_back({{s[0], s[1] + 0.05f, s[2]}, yawToward(s[0], s[2], 0.0f, 0.0f), static_cast<int>(s[3])});
    }
    return map;
}

std::vector<BoxBrush> brushesForDrawing(const ArenaMap& map) {
    constexpr float SAME_PLANE = 0.015f;
    constexpr float LIFT = 0.02f;         // enough for the depth buffer across the largest map
    constexpr float MIN_OVERLAP = 0.01f;
    float Vec3::* const AXES[3] = {&Vec3::x, &Vec3::y, &Vec3::z};

    std::vector<BoxBrush> out = map.brushes;
    const auto separate = [&](size_t j, int ax, bool positive) {
        const auto A = AXES[ax], U = AXES[(ax + 1) % 3], V = AXES[(ax + 2) % 3];
        const auto texOn = [&](const BoxBrush& x) { return ax != 1 ? x.texSide : positive ? x.texTop : x.texBottom; };
        BoxBrush& b = out[j];
        float& pb = positive ? b.max.*A : b.min.*A;
        for (size_t i = 0; i < j; ++i) {
            const BoxBrush& a = out[i];
            const float pa = positive ? a.max.*A : a.min.*A;
            if (std::fabs(pa - pb) >= SAME_PLANE) continue;
            if (std::min(a.max.*U, b.max.*U) - std::max(a.min.*U, b.min.*U) <= MIN_OVERLAP ||
                std::min(a.max.*V, b.max.*V) - std::max(a.min.*V, b.min.*V) <= MIN_OVERLAP) continue;
            const bool sameLook = texOn(a) == texOn(b) && lengthSq(a.tint - b.tint) < 1e-4f && a.uvScale == b.uvScale &&
                                  a.emissive == b.emissive && a.isHazardLava == b.isHazardLava;
            if (sameLook) continue;
            pb = pa + (positive ? LIFT : -LIFT);
            return true;
        }
        return false;
    };
    for (size_t j = 1; j < out.size(); ++j) {
        // Moving one face can make another one clash, so go round until the box is clear of all earlier ones
        bool moved = true;
        for (int round = 0; moved && round < 8; ++round) {
            moved = false;
            for (int ax = 0; ax < 3; ++ax) {
                moved = separate(j, ax, false) || moved;
                moved = separate(j, ax, true) || moved;
            }
        }
    }
    return out;
}

RayHit raycastMap(const ArenaMap& map, const Vec3& origin, const Vec3& dir, float maxDist) {
    RayHit best;
    best.hit = false;
    best.dist = maxDist;

    float dirLen = length(dir);
    if (dirLen < 1e-6f || maxDist <= 0.0f) {
        return best;
    }
    const Vec3 d = dir / dirLen;

    const float origArr[3] = {origin.x, origin.y, origin.z};
    const float dirArr[3]  = {d.x, d.y, d.z};

    const int brushCount = static_cast<int>(map.brushes.size());
    for (int i = 0; i < brushCount; ++i) {
        const BoxBrush& b = map.brushes[i];
        if (!b.solid) continue;

        const float bMin[3] = {b.min.x, b.min.y, b.min.z};
        const float bMax[3] = {b.max.x, b.max.y, b.max.z};

        float tMin = -std::numeric_limits<float>::infinity();
        float tMax = best.dist;
        int hitAxis = -1;
        float hitSign = 0.0f;
        bool missed = false;

        for (int axis = 0; axis < 3; ++axis) {
            if (std::abs(dirArr[axis]) < 1e-8f) {
                if (origArr[axis] < bMin[axis] || origArr[axis] > bMax[axis]) {
                    missed = true;
                    break;
                }
            } else {
                float invD = 1.0f / dirArr[axis];
                float t1 = (bMin[axis] - origArr[axis]) * invD;
                float t2 = (bMax[axis] - origArr[axis]) * invD;
                float nSign = -1.0f;
                if (t1 > t2) {
                    std::swap(t1, t2);
                    nSign = 1.0f;
                }
                if (t1 > tMin) {
                    tMin = t1;
                    hitAxis = axis;
                    hitSign = nSign;
                }
                if (t2 < tMax) {
                    tMax = t2;
                }
                if (tMin > tMax) {
                    missed = true;
                    break;
                }
            }
        }

        if (missed || tMax < 0.0f) {
            continue;
        }

        float tHit = (tMin >= 0.0f) ? tMin : 0.0f;
        if (tHit <= best.dist) {
            best.hit = true;
            best.dist = tHit;
            best.point = origin + d * tHit;
            best.brushIndex = i;
            if (tMin >= 0.0f && hitAxis >= 0) {
                best.normal = {0.0f, 0.0f, 0.0f};
                if (hitAxis == 0) best.normal.x = hitSign;
                else if (hitAxis == 1) best.normal.y = hitSign;
                else best.normal.z = hitSign;
            } else {
                best.normal = -d;
            }
        }
    }

    return best;
}

bool hasLineOfSight(const ArenaMap& map, const Vec3& a, const Vec3& b) {
    Vec3 delta = b - a;
    float dist = length(delta);
    if (dist < 1e-4f) {
        return true;
    }
    RayHit hit = raycastMap(map, a, delta / dist, std::max(0.0f, dist - 0.02f));
    return !hit.hit;
}

bool checkBoxCollision(const ArenaMap& map, const Vec3& boxMin, const Vec3& boxMax) {
    for (const BoxBrush& b : map.brushes) {
        if (!b.solid) continue;
        if (boxMax.x > b.min.x && boxMin.x < b.max.x &&
            boxMax.y > b.min.y && boxMin.y < b.max.y &&
            boxMax.z > b.min.z && boxMin.z < b.max.z) {
            return true;
        }
    }
    return false;
}

bool checkLavaHazard(const ArenaMap& map, const Vec3& feetPos) {
    const Vec3 boxMin = {
        feetPos.x - FIGHTER_HALF_W,
        feetPos.y - 0.15f,
        feetPos.z - FIGHTER_HALF_W
    };
    const Vec3 boxMax = {
        feetPos.x + FIGHTER_HALF_W,
        feetPos.y + 0.50f,
        feetPos.z + FIGHTER_HALF_W
    };

    for (const BoxBrush& b : map.brushes) {
        if (!b.isHazardLava) continue;
        if (boxMax.x > b.min.x && boxMin.x < b.max.x &&
            boxMax.y > b.min.y && boxMin.y < b.max.y &&
            boxMax.z > b.min.z && boxMin.z < b.max.z) {
            return true;
        }
    }
    return false;
}

int findNearestNavNode(const ArenaMap& map, const Vec3& pos) {
    if (map.navNodes.empty()) {
        return -1;
    }
    int bestIdx = 0;
    float bestScore = std::numeric_limits<float>::infinity();

    const int count = static_cast<int>(map.navNodes.size());
    for (int i = 0; i < count; ++i) {
        const Vec3& np = map.navNodes[i].pos;
        float dx = np.x - pos.x;
        float dy = (np.y - pos.y) * 2.4f; // Bias strongly toward same floor tier
        float dz = np.z - pos.z;
        float score = dx * dx + dy * dy + dz * dz;
        if (score < bestScore) {
            bestScore = score;
            bestIdx = i;
        }
    }
    return bestIdx;
}

} // namespace rf
