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

// Builds any of the 7 arenas:
//   Foundry        -> "SHATTERED FOUNDRY"
//   Skyline        -> "SKYLINE CITADEL"
//   CryoLab        -> "CRYO-REACTOR LAB"
//   ObsidianTemple -> "OBSIDIAN TEMPLE"
//   NeonDockyard   -> "NEON DOCKYARD"
//   TwinBastions   -> "TWIN BASTIONS [CTF]" (dedicated CTF map 1!)
//   ReactorRiftCTF -> "REACTOR RIFT [CTF]"  (dedicated CTF map 2!)
ArenaMap buildArenaMap(MapId id);
ArenaMap buildFoundryArena();
ArenaMap buildSkylineArena();
ArenaMap buildCryoLabArena();
ArenaMap buildObsidianTempleArena();
ArenaMap buildNeonDockyardArena();
ArenaMap buildTwinBastionsArena();
ArenaMap buildReactorRiftCTFArena();

RayHit raycastMap(const ArenaMap& map, const Vec3& origin, const Vec3& dir, float maxDist);
bool hasLineOfSight(const ArenaMap& map, const Vec3& a, const Vec3& b);
bool checkBoxCollision(const ArenaMap& map, const Vec3& boxMin, const Vec3& boxMax);
bool checkLavaHazard(const ArenaMap& map, const Vec3& feetPos);
int findNearestNavNode(const ArenaMap& map, const Vec3& pos);

} // namespace rf
