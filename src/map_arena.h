#pragma once

#include "game_types.h"

namespace rf {

struct RayHit {
    bool hit = false;
    float dist = 1e9f;
    Vec3 point;
    Vec3 normal;
    int brushIndex = -1;
};

// Builds any of the 9 arenas:
//   0 Foundry, 1 Skyline, 2 CryoLab, 3 ObsidianTemple, 4 NeonDockyard,
//   5 TwinBastions [CTF], 6 ReactorRiftCTF [CTF],
//   7 CrucibleDuel [1v1], 8 SolarCanyon [OUTDOOR]
ArenaMap buildArenaMap(MapId id);
ArenaMap buildFoundryArena();
ArenaMap buildSkylineArena();
ArenaMap buildCryoLabArena();
ArenaMap buildObsidianTempleArena();
ArenaMap buildNeonDockyardArena();
ArenaMap buildTwinBastionsArena();
ArenaMap buildReactorRiftCTFArena();
ArenaMap buildCrucibleDuelArena();
ArenaMap buildSolarCanyonArena();
ArenaMap buildTitanForgeArena();
ArenaMap buildGlacierOutpostArena();

// Generates bot routes over every walkable surface (used by the newer maps)
void autoBuildNav(ArenaMap& map, float spacing);

// The brushes as they should be drawn: where two differently textured faces lie in the same plane, the later one
// is moved out by a hair so they cannot flicker through each other. Collision keeps using map.brushes.
std::vector<BoxBrush> brushesForDrawing(const ArenaMap& map);

RayHit raycastMap(const ArenaMap& map, const Vec3& origin, const Vec3& dir, float maxDist);
bool hasLineOfSight(const ArenaMap& map, const Vec3& a, const Vec3& b);
bool checkBoxCollision(const ArenaMap& map, const Vec3& boxMin, const Vec3& boxMax);
bool checkLavaHazard(const ArenaMap& map, const Vec3& feetPos);
int findNearestNavNode(const ArenaMap& map, const Vec3& pos);

} // namespace rf
