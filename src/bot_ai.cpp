#include "bot_ai.h"
#include "map_arena.h"
#include "physics.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <queue>
#include <string>
#include <utility>
#include <vector>

namespace rf {

namespace {

// ============================================================================
// Difficulty Profiles & 5 Distinct CPU Personality Archetypes
// ============================================================================

struct DifficultyProfile {
    float turnSpeed;          // rad/s max aim slew rate
    float aimSpread;          // rad organic tracking error
    float reactionTime;       // s delay upon acquiring LOS
    float leadFactor;         // projectile velocity lead multiplier
    float airGravityLead;     // gravity compensation for airborne targets
    float fireAngleTol;       // rad max angular error to pull trigger
    float bhopChance;         // probability to chain bunnyhops
    float slideRate;          // reactions/sec for CTRL power-slides
    float itemControlWeight;  // priority weight on weapons/Mega/Quad/Armor
    float preTimeWindow;      // s before major item respawn to move into position
    float dashRate;           // reactions/sec for permanent [SHIFT] Phase Dash
    float activeRate;         // reactions/sec for limited-use [E] Active Pickups
    float strafeMinTime;      // s min time before strafe direction flip
    float strafeMaxTime;      // s max time before strafe direction flip
    bool  burstCadence;       // slight fire hesitation on Recruit
    bool  suppressCorners;    // occasional splash/grenade shot on vanished targets
};

// Three anchor profiles (soft / mid / max) blended across the 7 difficulty levels.
// Retuned: the old default ("Duelist") felt far too hard, so the curve is now much gentler.
DifficultyProfile getProfile(BotDifficulty diff) {
    static const DifficultyProfile SOFT = {
        2.2f,   // turnSpeed
        0.20f,  // aimSpread
        0.80f,  // reactionTime
        0.25f,  // leadFactor
        0.0f,   // airGravityLead
        0.36f,  // fireAngleTol
        0.0f,   // bhopChance
        0.10f,  // slideRate
        0.55f,  // itemControlWeight
        0.0f,   // preTimeWindow
        0.15f,  // dashRate
        0.30f,  // activeRate
        1.60f,  // strafeMinTime
        2.80f,  // strafeMaxTime
        true,   // burstCadence
        false   // suppressCorners
    };
    static const DifficultyProfile MID = {
        6.2f,   // turnSpeed
        0.070f, // aimSpread
        0.26f,  // reactionTime
        0.72f,  // leadFactor
        0.20f,  // airGravityLead
        0.19f,  // fireAngleTol
        0.40f,  // bhopChance
        0.70f,  // slideRate
        1.00f,  // itemControlWeight
        0.8f,   // preTimeWindow
        2.5f,   // dashRate
        3.0f,   // activeRate
        0.95f,  // strafeMinTime
        1.90f,  // strafeMaxTime
        false,  // burstCadence
        true    // suppressCorners
    };
    static const DifficultyProfile MAX = {
        13.8f,  // turnSpeed
        0.015f, // aimSpread
        0.06f,  // reactionTime
        1.00f,  // leadFactor
        0.80f,  // airGravityLead
        0.095f, // fireAngleTol
        0.95f,  // bhopChance
        1.95f,  // slideRate
        1.44f,  // itemControlWeight
        3.6f,   // preTimeWindow
        20.0f,  // dashRate
        19.0f,  // activeRate
        0.54f,  // strafeMinTime
        1.24f,  // strafeMaxTime
        false,  // burstCadence
        true    // suppressCorners
    };
    // Level -> position on the soft..mid..max curve (0 = soft, 1 = mid, 2 = max)
    static constexpr float POS[7] = {0.0f, 0.15f, 0.30f, 0.45f, 0.80f, 1.30f, 2.0f};
    float t = POS[std::clamp(static_cast<int>(diff), 0, 6)];
    const DifficultyProfile& A = (t <= 1.0f) ? SOFT : MID;
    const DifficultyProfile& B = (t <= 1.0f) ? MID : MAX;
    float k = (t <= 1.0f) ? t : (t - 1.0f);
    auto L = [k](float a, float b) { return a + (b - a) * k; };
    DifficultyProfile r{};
    r.turnSpeed = L(A.turnSpeed, B.turnSpeed);
    r.aimSpread = L(A.aimSpread, B.aimSpread);
    r.reactionTime = L(A.reactionTime, B.reactionTime);
    r.leadFactor = L(A.leadFactor, B.leadFactor);
    r.airGravityLead = L(A.airGravityLead, B.airGravityLead);
    r.fireAngleTol = L(A.fireAngleTol, B.fireAngleTol);
    r.bhopChance = L(A.bhopChance, B.bhopChance);
    r.slideRate = L(A.slideRate, B.slideRate);
    r.itemControlWeight = L(A.itemControlWeight, B.itemControlWeight);
    r.preTimeWindow = L(A.preTimeWindow, B.preTimeWindow);
    r.dashRate = L(A.dashRate, B.dashRate);
    r.activeRate = L(A.activeRate, B.activeRate);
    r.strafeMinTime = L(A.strafeMinTime, B.strafeMinTime);
    r.strafeMaxTime = L(A.strafeMaxTime, B.strafeMaxTime);
    r.burstCadence = static_cast<int>(diff) <= static_cast<int>(BotDifficulty::Recruit);
    r.suppressCorners = static_cast<int>(diff) >= static_cast<int>(BotDifficulty::Regular);
    return r;
}

struct ArchetypeProfile {
    float idealDistScale;      // scales base weapon ideal range
    float minCombatDist;       // floor on preferred engagement range
    float maxCombatDist;       // ceiling on preferred engagement range
    float itemControlMult;     // general item/powerup priority multiplier
    float megaControlBonus;    // extra priority for MegaHealth / MegaArmor / Quad
    float armorControlBonus;   // extra priority for MegaArmor / ArmorShard
    float highGroundBonus;     // bonus score for elevated catwalk/tower vantage nodes
    float slideMult;           // multiplier on CTRL power-slide rate
    float dashMult;            // multiplier on SHIFT Phase Dash rate
    float bhopMult;            // multiplier on bunnyhop probability
    float strafeCadenceMult;   // <1 flips strafe faster, >1 steadier stance
    float aimSpreadMult;       // precision modifier
    float aggressionBias;      // bonus to hunt/duel desire
    bool  aggressiveDashPush;  // charges directly at foes with Phase Dash
    bool  flankDash;           // dashes laterally around targets
    bool  backOffWhenRushed;   // creates distance when rushed up close
    bool  holdChokePoints;     // anchors ground & drops Chrono domes
};

ArchetypeProfile getArchetypeProfile(BotArchetype arch) {
    switch (arch) {
        case BotArchetype::Berserker: // KRAKEN-02: hyper-aggressive CQC slide/dash rusher
            return {
                0.62f,  // idealDistScale
                4.0f,   // minCombatDist
                10.5f,  // maxCombatDist
                0.92f,  // itemControlMult
                1.00f,  // megaControlBonus
                1.05f,  // armorControlBonus
                -8.0f,  // highGroundBonus
                2.15f,  // slideMult
                1.80f,  // dashMult
                1.10f,  // bhopMult
                0.88f,  // strafeCadenceMult
                1.06f,  // aimSpreadMult
                34.0f,  // aggressionBias
                true,   // aggressiveDashPush
                false,  // flankDash
                false,  // backOffWhenRushed
                false   // holdChokePoints
            };
        case BotArchetype::Sniper: // NYX-77: high-ground Railgun & IonLance phantom
            return {
                1.28f,  // idealDistScale
                18.5f,  // minCombatDist
                31.5f,  // maxCombatDist
                1.05f,  // itemControlMult
                1.05f,  // megaControlBonus
                1.00f,  // armorControlBonus
                58.0f,  // highGroundBonus
                0.85f,  // slideMult
                1.10f,  // dashMult
                0.85f,  // bhopMult
                1.05f,  // strafeCadenceMult
                0.82f,  // aimSpreadMult
                6.0f,   // aggressionBias
                false,  // aggressiveDashPush
                false,  // flankDash
                true,   // backOffWhenRushed
                false   // holdChokePoints
            };
        case BotArchetype::SpeedDemon: // VOLT-04: nonstop bhop + slide + Phase Dash flanker
            return {
                0.88f,  // idealDistScale
                7.5f,   // minCombatDist
                15.0f,  // maxCombatDist
                1.02f,  // itemControlMult
                1.04f,  // megaControlBonus
                0.95f,  // armorControlBonus
                8.0f,   // highGroundBonus
                1.95f,  // slideMult
                1.85f,  // dashMult
                1.55f,  // bhopMult
                0.68f,  // strafeCadenceMult
                0.96f,  // aimSpreadMult
                22.0f,  // aggressionBias
                true,   // aggressiveDashPush
                true,   // flankDash
                false,  // backOffWhenRushed
                false   // holdChokePoints
            };
        case BotArchetype::Juggernaut: // TITAN-X: heavy armor + explosive/BFG choke-point tank
            return {
                0.96f,  // idealDistScale
                9.5f,   // minCombatDist
                17.5f,  // maxCombatDist
                1.18f,  // itemControlMult
                1.18f,  // megaControlBonus
                1.42f,  // armorControlBonus
                16.0f,  // highGroundBonus
                0.65f,  // slideMult
                0.78f,  // dashMult
                0.55f,  // bhopMult
                1.30f,  // strafeCadenceMult
                1.00f,  // aimSpreadMult
                18.0f,  // aggressionBias
                false,  // aggressiveDashPush
                false,  // flankDash
                false,  // backOffWhenRushed
                true    // holdChokePoints
            };
        case BotArchetype::Tactician: // VEX-99: balanced Rocket/Rail/Ion & Mega/Quad controller
        default:
            return {
                1.00f,  // idealDistScale
                9.0f,   // minCombatDist
                22.0f,  // maxCombatDist
                1.28f,  // itemControlMult
                1.32f,  // megaControlBonus
                1.18f,  // armorControlBonus
                22.0f,  // highGroundBonus
                1.05f,  // slideMult
                1.05f,  // dashMult
                1.00f,  // bhopMult
                1.00f,  // strafeCadenceMult
                0.94f,  // aimSpreadMult
                12.0f,  // aggressionBias
                false,  // aggressiveDashPush
                false,  // flankDash
                false,  // backOffWhenRushed
                false   // holdChokePoints
            };
    }
}

float archetypeWeaponPickupWeight(BotArchetype arch, WeaponType w) {
    switch (arch) {
        case BotArchetype::Tactician:
            switch (w) {
                case WeaponType::DesertEagle: return 1.42f;
                case WeaponType::Shotgun:     return 1.34f;
                case WeaponType::Rocket:      return 1.32f;
                case WeaponType::Railgun:     return 1.30f;
                case WeaponType::IonLance:    return 1.26f;
                case WeaponType::Nova:        return 1.18f;
                case WeaponType::Lightning:   return 1.08f;
                case WeaponType::Sword:       return 1.04f;
                default:                      return 0.98f;
            }
        case BotArchetype::Berserker:
            switch (w) {
                case WeaponType::Sword:       return 1.62f;
                case WeaponType::Shotgun:     return 1.54f;
                case WeaponType::Flak:        return 1.48f;
                case WeaponType::Grenade:     return 1.34f;
                case WeaponType::Rocket:      return 1.18f;
                case WeaponType::Nova:        return 1.12f;
                case WeaponType::DesertEagle: return 0.88f;
                case WeaponType::Railgun:     return 0.78f;
                case WeaponType::IonLance:    return 0.80f;
                default:                      return 1.00f;
            }
        case BotArchetype::Sniper:
            switch (w) {
                case WeaponType::Railgun:     return 1.56f;
                case WeaponType::IonLance:    return 1.50f;
                case WeaponType::DesertEagle: return 1.48f;
                case WeaponType::Nova:        return 1.06f;
                case WeaponType::Rocket:      return 0.98f;
                case WeaponType::Shotgun:     return 0.92f;
                case WeaponType::Flak:        return 0.76f;
                case WeaponType::Grenade:     return 0.76f;
                case WeaponType::Sword:       return 0.72f;
                default:                      return 0.92f;
            }
        case BotArchetype::SpeedDemon:
            switch (w) {
                case WeaponType::Sword:       return 1.54f;
                case WeaponType::Lightning:   return 1.50f;
                case WeaponType::Plasma:      return 1.40f;
                case WeaponType::Shotgun:     return 1.18f;
                case WeaponType::DesertEagle: return 1.12f;
                case WeaponType::IonLance:    return 1.08f;
                case WeaponType::Flak:        return 1.08f;
                case WeaponType::Rocket:      return 1.02f;
                default:                      return 0.95f;
            }
        case BotArchetype::Juggernaut:
            switch (w) {
                case WeaponType::Nova:        return 1.50f;
                case WeaponType::Grenade:     return 1.40f;
                case WeaponType::Rocket:      return 1.36f;
                case WeaponType::Flak:        return 1.16f;
                case WeaponType::Shotgun:     return 1.08f;
                case WeaponType::Sword:       return 1.02f;
                case WeaponType::Plasma:      return 0.95f;
                case WeaponType::DesertEagle: return 0.95f;
                case WeaponType::Railgun:     return 0.88f;
                default:                      return 0.96f;
            }
        default:
            return 1.0f;
    }
}

float archetypeActivePickupWeight(BotArchetype arch, ActiveAbilityType act) {
    switch (arch) {
        case BotArchetype::Tactician:
            switch (act) {
                case ActiveAbilityType::ChronoField: return 1.42f;
                case ActiveAbilityType::Grapple:     return 1.28f;
                case ActiveAbilityType::DoubleJump:  return 1.26f;
                case ActiveAbilityType::AegisShield: return 1.16f;
                case ActiveAbilityType::Repulsor:    return 1.12f;
                case ActiveAbilityType::GravSlam:    return 0.96f;
                default:                             return 1.0f;
            }
        case BotArchetype::Berserker:
            switch (act) {
                case ActiveAbilityType::GravSlam:    return 1.48f;
                case ActiveAbilityType::Grapple:     return 1.46f;
                case ActiveAbilityType::AegisShield: return 1.38f;
                case ActiveAbilityType::DoubleJump:  return 1.30f;
                case ActiveAbilityType::Repulsor:    return 1.02f;
                case ActiveAbilityType::ChronoField: return 0.92f;
                default:                             return 1.0f;
            }
        case BotArchetype::Sniper:
            switch (act) {
                case ActiveAbilityType::Grapple:     return 1.40f;
                case ActiveAbilityType::DoubleJump:  return 1.36f;
                case ActiveAbilityType::Repulsor:    return 1.26f;
                case ActiveAbilityType::ChronoField: return 1.24f;
                case ActiveAbilityType::AegisShield: return 1.18f;
                case ActiveAbilityType::GravSlam:    return 0.72f;
                default:                             return 1.0f;
            }
        case BotArchetype::SpeedDemon:
            switch (act) {
                case ActiveAbilityType::Grapple:     return 1.56f;
                case ActiveAbilityType::DoubleJump:  return 1.52f;
                case ActiveAbilityType::Repulsor:    return 1.48f;
                case ActiveAbilityType::GravSlam:    return 1.22f;
                case ActiveAbilityType::AegisShield: return 1.06f;
                case ActiveAbilityType::ChronoField: return 0.98f;
                default:                             return 1.0f;
            }
        case BotArchetype::Juggernaut:
            switch (act) {
                case ActiveAbilityType::AegisShield: return 1.50f;
                case ActiveAbilityType::ChronoField: return 1.42f;
                case ActiveAbilityType::DoubleJump:  return 1.14f;
                case ActiveAbilityType::Grapple:     return 1.10f;
                case ActiveAbilityType::GravSlam:    return 1.08f;
                case ActiveAbilityType::Repulsor:    return 0.96f;
                default:                             return 1.0f;
            }
        default:
            return 1.0f;
    }
}

float archetypeWeaponCombatBonus(BotArchetype arch, WeaponType w) {
    switch (arch) {
        case BotArchetype::Tactician:
            if (w == WeaponType::DesertEagle) return 20.0f;
            if (w == WeaponType::Rocket)      return 18.0f;
            if (w == WeaponType::IonLance)    return 18.0f;
            if (w == WeaponType::Railgun)     return 16.0f;
            if (w == WeaponType::Nova)        return 10.0f;
            if (w == WeaponType::Sword)       return 4.0f;
            return 0.0f;
        case BotArchetype::Berserker:
            if (w == WeaponType::Sword)       return 32.0f;
            if (w == WeaponType::Flak)        return 26.0f;
            if (w == WeaponType::Shotgun)     return 24.0f;
            if (w == WeaponType::Grenade)     return 18.0f;
            if (w == WeaponType::DesertEagle) return -4.0f;
            if (w == WeaponType::IonLance)    return -10.0f;
            if (w == WeaponType::Railgun)     return -14.0f;
            return 0.0f;
        case BotArchetype::Sniper:
            if (w == WeaponType::Railgun)     return 28.0f;
            if (w == WeaponType::IonLance)    return 26.0f;
            if (w == WeaponType::DesertEagle) return 24.0f;
            if (w == WeaponType::Flak)        return -10.0f;
            if (w == WeaponType::Shotgun)     return -12.0f;
            if (w == WeaponType::Sword)       return -18.0f;
            return 0.0f;
        case BotArchetype::SpeedDemon:
            if (w == WeaponType::Sword)       return 26.0f;
            if (w == WeaponType::Lightning)   return 26.0f;
            if (w == WeaponType::Plasma)      return 22.0f;
            if (w == WeaponType::PulseRifle)  return 18.0f;
            if (w == WeaponType::DesertEagle) return 8.0f;
            return 0.0f;
        case BotArchetype::Juggernaut:
            if (w == WeaponType::Nova)        return 26.0f;
            if (w == WeaponType::Grenade)     return 24.0f;
            if (w == WeaponType::Rocket)      return 22.0f;
            if (w == WeaponType::Flak)        return 10.0f;
            if (w == WeaponType::Sword)       return 6.0f;
            if (w == WeaponType::DesertEagle) return 4.0f;
            return 0.0f;
        default:
            return 0.0f;
    }
}

// ============================================================================
// Math & Safety Helpers (9-Map Aware: Hazards + Skyline & Twin Bastions Void)
// ============================================================================

float wrapAngle(float a) {
    while (a > PI)  a -= TWO_PI;
    while (a < -PI) a += TWO_PI;
    return a;
}

Vec3 normalizeXZ(const Vec3& v) {
    float len = std::sqrt(v.x * v.x + v.z * v.z);
    if (len < 1e-5f) {
        return {0.0f, 0.0f, 0.0f};
    }
    return {v.x / len, 0.0f, v.z / len};
}

Vec3 rotateXZ(const Vec3& dir, float angleRad) {
    float c = std::cos(angleRad);
    float s = std::sin(angleRad);
    return {dir.x * c - dir.z * s, 0.0f, dir.x * s + dir.z * c};
}

// Open-void maps with bridge / floating-platform drops: Skyline Citadel & Twin Bastions [CTF]!
bool isOpenVoidMap(const ArenaMap& map) {
    return map.id == MapId::Skyline || map.id == MapId::TwinBastions;
}

// Foundry central magma pit footprint
bool isFoundryMagmaZone(const ArenaMap& map, const Vec3& p) {
    if (map.id != MapId::Foundry) {
        return false;
    }
    return std::fabs(p.x) < 5.8f && std::fabs(p.z) < 5.8f && p.y < 1.5f;
}

bool isDangerMagma(const ArenaMap& map, const Vec3& p) {
    if (isFoundryMagmaZone(map, p)) {
        return true;
    }
    return checkLavaHazard(map, p);
}

// Downward floor raycast for Skyline Citadel & Twin Bastions [CTF] void safety
bool hasFloorUnder(const ArenaMap& map, const Vec3& probePos) {
    RayHit floorHit = raycastMap(map, probePos + Vec3{0.0f, 0.55f, 0.0f}, {0.0f, -1.0f, 0.0f}, 4.8f);
    return floorHit.hit;
}

// Checks direct or recessed magma/hazard pits on Foundry, NeonDockyard, ReactorRiftCTF, etc.
// Bridges/overpasses with solid decking directly beneath feet are recognized as safe!
bool isHazardProbeUnsafe(const ArenaMap& map, const Vec3& probePos) {
    if (isFoundryMagmaZone(map, probePos)) {
        return true;
    }
    if (checkLavaHazard(map, probePos)) {
        return true;
    }
    if (checkLavaHazard(map, probePos - Vec3{0.0f, 0.85f, 0.0f}) ||
        checkLavaHazard(map, probePos - Vec3{0.0f, 1.55f, 0.0f})) {
        RayHit deckHit = raycastMap(map, probePos + Vec3{0.0f, 0.40f, 0.0f}, {0.0f, -1.0f, 0.0f}, 0.90f);
        if (!deckHit.hit) {
            return true;
        }
    }
    return false;
}

bool isGroundSafeAt(const ArenaMap& map, const Vec3& probePos) {
    if (isHazardProbeUnsafe(map, probePos)) {
        return false;
    }
    if (isOpenVoidMap(map) && !hasFloorUnder(map, probePos)) {
        return false;
    }
    return true;
}

// Verifies an entire Phase Dash path won't slam a wall or blink off a Skyline / Twin Bastions bridge
bool isDashPathSafe(const ArenaMap& map, const Fighter& bot, const Vec3& dir, float dist) {
    Vec3 d = normalizeXZ(dir);
    if (lengthXZ(d) < 0.1f) {
        return false;
    }
    if (raycastMap(map, bot.centerPos(), d, std::min(dist, 4.2f)).hit) {
        return false;
    }
    if (!isGroundSafeAt(map, bot.pos + d * dist)) {
        return false;
    }
    if (isOpenVoidMap(map)) {
        if (!hasFloorUnder(map, bot.pos + d * (dist * 0.34f)) ||
            !hasFloorUnder(map, bot.pos + d * (dist * 0.68f)) ||
            !hasFloorUnder(map, bot.pos + d * (dist + 0.75f))) {
            return false;
        }
    }
    return true;
}

bool canUseWeapon(const Fighter& f, WeaponType w) {
    int idx = static_cast<int>(w);
    if (idx < 0 || idx >= static_cast<int>(WeaponType::COUNT)) {
        return false;
    }
    return f.hasWeapon[static_cast<size_t>(idx)] &&
           f.ammo[static_cast<size_t>(idx)] >= WEAPON_TABLE[idx].ammoPerShot;
}

WeaponType gunGameWeaponFor(const Fighter& f) {
    int tier = std::clamp(f.gunGameTier, 0, WEAPON_COUNT - 1);
    return GUN_GAME_ORDER[tier];
}

bool isInstagibActive(const GameState& gs) {
    return gs.mutatorMode == MutatorMode::InstagibRail ||
           gs.battleMode == BattleMode::InstagibCTF;
}

int computeEffectiveAmmo(const Fighter& f) {
    int score = 0;
    if (f.hasWeapon[static_cast<size_t>(WeaponType::Shotgun)])
        score += f.ammo[static_cast<size_t>(WeaponType::Shotgun)];
    if (f.hasWeapon[static_cast<size_t>(WeaponType::PulseRifle)])
        score += (f.ammo[static_cast<size_t>(WeaponType::PulseRifle)] + 4) / 5;
    if (f.hasWeapon[static_cast<size_t>(WeaponType::Rocket)])
        score += f.ammo[static_cast<size_t>(WeaponType::Rocket)] * 2;
    if (f.hasWeapon[static_cast<size_t>(WeaponType::Railgun)])
        score += f.ammo[static_cast<size_t>(WeaponType::Railgun)] * 2;
    if (f.hasWeapon[static_cast<size_t>(WeaponType::Plasma)])
        score += (f.ammo[static_cast<size_t>(WeaponType::Plasma)] + 3) / 4;
    if (f.hasWeapon[static_cast<size_t>(WeaponType::Lightning)])
        score += (f.ammo[static_cast<size_t>(WeaponType::Lightning)] + 7) / 8;
    if (f.hasWeapon[static_cast<size_t>(WeaponType::Flak)])
        score += f.ammo[static_cast<size_t>(WeaponType::Flak)] * 2;
    if (f.hasWeapon[static_cast<size_t>(WeaponType::Grenade)])
        score += f.ammo[static_cast<size_t>(WeaponType::Grenade)] * 2;
    if (f.hasWeapon[static_cast<size_t>(WeaponType::IonLance)])
        score += (f.ammo[static_cast<size_t>(WeaponType::IonLance)] + 1) / 2;
    if (f.hasWeapon[static_cast<size_t>(WeaponType::Nova)])
        score += f.ammo[static_cast<size_t>(WeaponType::Nova)] * 4;
    if (f.hasWeapon[static_cast<size_t>(WeaponType::DesertEagle)])
        score += f.ammo[static_cast<size_t>(WeaponType::DesertEagle)];
    if (f.hasWeapon[static_cast<size_t>(WeaponType::Sword)])
        score += 4; // Katana never runs out of swings
    return score;
}

int computeOwnedWeaponAmmoSum(const Fighter& f) {
    int sum = 0;
    for (int i = 0; i < static_cast<int>(WeaponType::COUNT); ++i) {
        if (f.hasWeapon[static_cast<size_t>(i)]) {
            sum += f.ammo[static_cast<size_t>(i)];
        }
    }
    return sum;
}

int countOwnedWeapons(const Fighter& f) {
    int count = 0;
    for (int i = 0; i < static_cast<int>(WeaponType::COUNT); ++i) {
        if (f.hasWeapon[static_cast<size_t>(i)]) {
            ++count;
        }
    }
    return count;
}

// ============================================================================
// Personality Quips + Distinct Synthesized Voice Barks (Globally Rate-Limited)
// ============================================================================

float gLastGlobalQuipMatchTime = -99.0f;
float gLastGlobalTauntMatchTime = -99.0f;

void tryPushQuip(GameState& gs, const Fighter& bot, BotBrain& brain, const char* quote) {
    if (gs.matchTime < gLastGlobalQuipMatchTime) {
        gLastGlobalQuipMatchTime = -99.0f;
    }
    float globalGap = (gs.bots.size() >= 4) ? 10.5f : (gs.bots.size() >= 2 ? 8.5f : 6.5f);
    if (brain.quipCooldown > 0.0f || (gs.matchTime - gLastGlobalQuipMatchTime) < globalGap) {
        return;
    }

    gLastGlobalQuipMatchTime = gs.matchTime;
    brain.quipCooldown = gs.randRange(16.0f, 26.0f);

    const std::string speaker = bot.name.empty() ? "BOT" : bot.name;
    Vec3 col = lerp(bot.accentColor, {1.0f, 0.92f, 0.85f}, 0.32f);
    gs.pushFeed(speaker + ": \"" + quote + "\"", col);
    gs.pushSound(botVoiceForArchetype(bot.archetype), 0.75f, 1.0f, computeAudioPan(gs.player, bot.pos));
}

const char* pickPersonalityDuelQuip(GameState& gs, BotArchetype arch) {
    static const char* kTactician[4] = {
        "CALCULATED.", "MY ARENA.", "PREDICTABLE.", "OUTPLAYED."
    };
    static const char* kBerserker[4] = {
        "GET CRUSHED!", "NO ESCAPE!", "EAT SHRAPNEL!", "CLOSE QUARTERS!"
    };
    static const char* kSniper[4] = {
        "LOCKED ON.", "TOO EXPOSED.", "CLEAN SHOT.", "TARGET ACQUIRED."
    };
    static const char* kSpeedDemon[4] = {
        "CATCH ME!", "TOO SLOW!", "LIGHTNING FAST!", "OVERCLOCKED!"
    };
    static const char* kJuggernaut[4] = {
        "CRUSHING THEM.", "ARMOR ONLINE.", "OBLITERATED.", "HEAVY IMPACT."
    };

    const int idx = static_cast<int>(gs.rand01() * 4.0f) % 4;
    switch (arch) {
        case BotArchetype::Berserker:  return kBerserker[idx];
        case BotArchetype::Sniper:     return kSniper[idx];
        case BotArchetype::SpeedDemon: return kSpeedDemon[idx];
        case BotArchetype::Juggernaut: return kJuggernaut[idx];
        case BotArchetype::Tactician:
        default:                       return kTactician[idx];
    }
}

// ============================================================================
// Capture The Flag Tactical Context
// ============================================================================

struct CtfContext {
    bool active = false;
    int ownIdx = 0;
    int enemyIdx = 1;
    const FlagState* ownFlag = nullptr;
    const FlagState* enemyFlag = nullptr;
    bool carryingEnemyFlag = false;
    bool ownFlagDropped = false;
    bool ownFlagStolen = false;
    const Fighter* enemyFlagCarrier = nullptr;
    const Fighter* alliedFlagCarrier = nullptr;
    bool isInterceptorRole = false;
    bool isDefenderRole = false;
};

CtfContext buildCtfContext(const GameState& gs, const Fighter& bot) {
    CtfContext ctf;
    if (!isCtfMode(gs.battleMode) || (bot.team != 1 && bot.team != 2)) {
        return ctf;
    }

    ctf.active = true;
    ctf.ownIdx = (bot.team == 2) ? 1 : 0;
    ctf.enemyIdx = 1 - ctf.ownIdx;
    ctf.ownFlag = &gs.flags[ctf.ownIdx];
    ctf.enemyFlag = &gs.flags[ctf.enemyIdx];

    ctf.carryingEnemyFlag = (ctf.enemyFlag->carrierId == bot.id);
    ctf.ownFlagDropped = (!ctf.ownFlag->atHome && ctf.ownFlag->carrierId == -1);
    ctf.ownFlagStolen = (ctf.ownFlag->carrierId >= 0);

    if (ctf.ownFlagStolen) {
        const Fighter* carrier = gs.getFighterById(ctf.ownFlag->carrierId);
        if (carrier && carrier->alive && !carrier->isSpectator && gs.areEnemies(bot, *carrier)) {
            ctf.enemyFlagCarrier = carrier;
        }
    }
    if (ctf.enemyFlag->carrierId >= 0 && ctf.enemyFlag->carrierId != bot.id) {
        const Fighter* ally = gs.getFighterById(ctf.enemyFlag->carrierId);
        if (ally && ally->alive && !ally->isSpectator && !gs.areEnemies(bot, *ally)) {
            ctf.alliedFlagCarrier = ally;
        }
    }

    ctf.isInterceptorRole = (bot.archetype == BotArchetype::Berserker ||
                             bot.archetype == BotArchetype::SpeedDemon ||
                             bot.archetype == BotArchetype::Tactician);
    ctf.isDefenderRole = (bot.archetype == BotArchetype::Sniper ||
                          bot.archetype == BotArchetype::Juggernaut);
    return ctf;
}

// ============================================================================
// Multi-Bot Enemy & Ally Enumeration & Target Selection (All 8 Battle Modes!)
// ============================================================================

struct TargetEval {
    const Fighter* fighter = nullptr;
    bool hasLOS = false;
    float dist = 999.0f;
    float horizDist = 999.0f;
    int enemiesNearTarget = 0;
};

template <typename Fn>
void forEachLivingEnemy(const GameState& gs, const Fighter& bot, Fn&& fn) {
    if (gs.player.alive && !gs.player.isSpectator && gs.areEnemies(bot, gs.player)) {
        fn(gs.player);
    }
    for (const Fighter& other : gs.bots) {
        if (other.alive && !other.isSpectator && gs.areEnemies(bot, other)) {
            fn(other);
        }
    }
}

template <typename Fn>
void forEachLivingAlly(const GameState& gs, const Fighter& bot, Fn&& fn) {
    if (gs.player.id != bot.id && gs.player.alive && !gs.player.isSpectator && !gs.areEnemies(bot, gs.player)) {
        fn(gs.player);
    }
    for (const Fighter& other : gs.bots) {
        if (other.id != bot.id && other.alive && !other.isSpectator && !gs.areEnemies(bot, other)) {
            fn(other);
        }
    }
}

TargetEval selectBestTarget(const GameState& gs,
                            const Fighter& bot,
                            const BotBrain& brain,
                            const CtfContext& ctf) {
    const ArenaMap& map = gs.map;
    const bool isInstagibCtf = (gs.battleMode == BattleMode::InstagibCTF);
    const bool isSolarCanyon = isLargeMap(map.id);   // large open maps share the long-range tuning
    const bool isTeamBattle = isTeamMode(gs.battleMode) || gs.battleMode == BattleMode::VsTeamBots;
    TargetEval best;
    float bestScore = -1e9f;

    forEachLivingEnemy(gs, bot, [&](const Fighter& cand) {
        Vec3 delta = cand.centerPos() - bot.eyePos();
        float dist = length(delta);
        float horizDist = lengthXZ(cand.pos - bot.pos);
        bool los = hasLineOfSight(map, bot.eyePos(), cand.centerPos()) ||
                   hasLineOfSight(map, bot.eyePos(), cand.eyePos());

        float distDecay = (bot.archetype == BotArchetype::Sniper) ? 0.032f : 0.065f;
        if (isSolarCanyon || isInstagibCtf) {
            distDecay *= 0.68f; // Long canyon / instagib sightlines!
        }
        float score = 100.0f / (1.0f + dist * distDecay);

        // Sniper loves clear long-range targets; Berserker & Katana love close targets!
        if (bot.archetype == BotArchetype::Sniper && los && dist >= 16.0f &&
            dist <= (isSolarCanyon ? 52.0f : 36.0f)) {
            score += 22.0f;
        } else if ((bot.archetype == BotArchetype::Berserker || bot.weapon == WeaponType::Sword) &&
                   dist < 13.0f) {
            score += 22.0f;
        }

        // InstagibCTF: aggressive Railgun peek-shooting on visible cross-lane targets
        if (isInstagibCtf && los) {
            score += 20.0f;
            if (dist >= 14.0f && dist <= 44.0f) {
                score += 14.0f;
            }
        }

        // Strong priority for enemies we can actually see right now
        if (los) {
            score += 72.0f;
        } else if (cand.id == brain.targetFighterId && brain.timeSinceSawTarget < 3.5f) {
            score += 20.0f;
        }

        // Low-health finish priority (smells blood!)
        if (cand.health < 55) {
            score += static_cast<float>(55 - cand.health) * 0.95f;
        }
        if (cand.armor < 20 && cand.shieldHP <= 0) {
            score += 8.0f;
        }

        // Quad Damage carrier is high-priority target
        if (cand.quadTimer > 0.0f) {
            score += los ? 34.0f : 18.0f;
        }

        // Team modes (TDM / CTF / VsTeamBots): focus-fire enemies pressuring a living squadmate!
        if (isTeamBattle) {
            bool threateningAlly = false;
            forEachLivingAlly(gs, bot, [&](const Fighter& ally) {
                if (length(cand.pos - ally.pos) < 15.0f) {
                    threateningAlly = true;
                }
            });
            if (threateningAlly) {
                score += los ? 16.0f : 9.0f;
            }
        }

        // CTF & InstagibCTF tactical target priorities (enemy flag carrier, base intruders, escort threats)
        if (ctf.active) {
            if (ctf.ownFlagStolen && cand.id == ctf.ownFlag->carrierId) {
                if (ctf.carryingEnemyFlag) {
                    score += los ? 160.0f : 120.0f;
                } else if (ctf.isInterceptorRole) {
                    score += los ? 135.0f : 95.0f;
                } else {
                    score += los ? 105.0f : 65.0f;
                }
            }
            if (ctf.isDefenderRole && lengthXZ(cand.pos - ctf.ownFlag->homePos) < 24.0f) {
                score += los ? 48.0f : 26.0f;
            }
            if (ctf.alliedFlagCarrier && length(cand.pos - ctf.alliedFlagCarrier->pos) < 16.0f) {
                score += los ? 36.0f : 18.0f;
            }
            if (ctf.carryingEnemyFlag && dist < 18.0f && los) {
                score += 28.0f;
            }
        }

        // Hysteresis to prevent rapid target flipping between similar-distance enemies
        if (cand.id == brain.targetFighterId) {
            score += 14.0f;
        }

        // Retaliate against whoever just damaged us
        if (bot.hurtFlashTimer > 0.05f && dist < 26.0f) {
            Vec3 toCand = normalize(cand.centerPos() - bot.centerPos());
            if (dot(toCand, bot.lastHurtDir) > 0.55f) {
                score += 26.0f;
            }
        }

        // Tiny per-bot/per-target jitter: equal scores must not always resolve to the human (checked first)
        score += static_cast<float>(((bot.id * 7 + cand.id * 13) % 11)) * 0.01f;

        // Slight preference for enemies already in our field of view
        Vec3 botFwd = forwardFlat(bot.yaw);
        Vec3 toCandXZ = normalizeXZ(cand.pos - bot.pos);
        float fovAlign = dot(botFwd, toCandXZ);
        score += fovAlign * 10.0f;

        if (score > bestScore) {
            bestScore = score;
            best.fighter = &cand;
            best.hasLOS = los;
            best.dist = dist;
            best.horizDist = horizDist;
        }
    });

    // Count living enemies clustered near target (great for Nova / Rocket / Grenade!)
    if (best.fighter) {
        forEachLivingEnemy(gs, bot, [&](const Fighter& cand) {
            if (length(cand.pos - best.fighter->pos) <= 7.5f) {
                ++best.enemiesNearTarget;
            }
        });
    }

    return best;
}

// ============================================================================
// A* 3D Waypoint Pathfinding
// ============================================================================

std::vector<int> findPathAStar(const ArenaMap& map, int startNode, int goalNode, int avoidNode) {
    const int n = static_cast<int>(map.navNodes.size());
    if (n <= 0 || startNode < 0 || startNode >= n || goalNode < 0 || goalNode >= n) {
        return {};
    }
    if (startNode == goalNode) {
        return {startNode};
    }

    constexpr float INF = std::numeric_limits<float>::infinity();
    std::vector<float> gScore(static_cast<size_t>(n), INF);
    std::vector<int> cameFrom(static_cast<size_t>(n), -1);
    std::vector<uint8_t> closed(static_cast<size_t>(n), 0);

    using PQItem = std::pair<float, int>;
    std::priority_queue<PQItem, std::vector<PQItem>, std::greater<PQItem>> open;

    auto heuristic = [&](int u) -> float {
        return length(map.navNodes[static_cast<size_t>(u)].pos -
                      map.navNodes[static_cast<size_t>(goalNode)].pos) * 0.65f;
    };

    gScore[static_cast<size_t>(startNode)] = 0.0f;
    open.push({heuristic(startNode), startNode});

    while (!open.empty()) {
        auto [fCurr, u] = open.top();
        open.pop();
        (void)fCurr;

        if (closed[static_cast<size_t>(u)]) {
            continue;
        }
        closed[static_cast<size_t>(u)] = 1;

        if (u == goalNode) {
            std::vector<int> path;
            for (int cur = goalNode; cur != -1; cur = cameFrom[static_cast<size_t>(cur)]) {
                path.push_back(cur);
            }
            std::reverse(path.begin(), path.end());
            return path;
        }

        const NavNode& node = map.navNodes[static_cast<size_t>(u)];
        for (const NavLink& link : node.links) {
            int v = link.target;
            if (v < 0 || v >= n || closed[static_cast<size_t>(v)]) {
                continue;
            }
            float edgeCost = link.cost > 0.05f
                ? link.cost
                : length(node.pos - map.navNodes[static_cast<size_t>(v)].pos);

            if (v == avoidNode && v != goalNode) {
                edgeCost += 28.0f;
            }
            if (isDangerMagma(map, map.navNodes[static_cast<size_t>(v)].pos)) {
                edgeCost += 38.0f;
            }

            float tentativeG = gScore[static_cast<size_t>(u)] + edgeCost;
            if (tentativeG < gScore[static_cast<size_t>(v)]) {
                cameFrom[static_cast<size_t>(v)] = u;
                gScore[static_cast<size_t>(v)] = tentativeG;
                open.push({tentativeG + heuristic(v), v});
            }
        }
    }

    return {};
}

const NavLink* findNavLink(const ArenaMap& map, int fromIdx, int toIdx) {
    const int n = static_cast<int>(map.navNodes.size());
    if (fromIdx < 0 || fromIdx >= n || toIdx < 0 || toIdx >= n) {
        return nullptr;
    }
    for (const NavLink& l : map.navNodes[static_cast<size_t>(fromIdx)].links) {
        if (l.target == toIdx) {
            return &l;
        }
    }
    return nullptr;
}

const JumpPad* findBestJumpPadForLink(const ArenaMap& map, const Vec3& fromPos, const Vec3& toPos) {
    const JumpPad* best = nullptr;
    float bestScore = 1e9f;
    for (const JumpPad& jp : map.jumpPads) {
        float dFrom = length(jp.pos - fromPos);
        Vec3 toGoal = toPos - jp.pos;
        float alignPenalty = (dot(normalizeXZ(jp.launchVel), normalizeXZ(toGoal)) < 0.0f) ? 8.0f : 0.0f;
        float score = dFrom + alignPenalty;
        if (score < bestScore) {
            bestScore = score;
            best = &jp;
        }
    }
    return best;
}

const Teleporter* findBestTeleporterForLink(const ArenaMap& map, const Vec3& fromPos, const Vec3& toPos) {
    const Teleporter* best = nullptr;
    float bestScore = 1e9f;
    for (const Teleporter& tp : map.teleporters) {
        float score = length(tp.entryPos - fromPos) + length(tp.exitPos - toPos) * 0.5f;
        if (score < bestScore) {
            bestScore = score;
            best = &tp;
        }
    }
    return best;
}

// ============================================================================
// Tactical Goal Scoring (11 Weapon Pickups + 6 Active Pickups + 8 Modes + 9 Maps)
// ============================================================================

struct TacticalGoal {
    int nodeIdx = -1;
    Vec3 worldPos = {0.0f, 0.0f, 0.0f};
    std::string label = "HUNT";
    float score = -1e9f;
    bool isPickup = false;
    bool isUrgentItem = false;
    bool isWeaponHunt = false;
    bool isFlagObjective = false;
};

TacticalGoal selectTacticalGoal(const GameState& gs,
                                const Fighter& bot,
                                const BotBrain& brain,
                                const TargetEval& targetEval,
                                const CtfContext& ctf,
                                const DifficultyProfile& cfg,
                                const ArchetypeProfile& arch) {
    const ArenaMap& map = gs.map;
    const Fighter* target = targetEval.fighter;
    const bool hasLOS = targetEval.hasLOS;
    const bool isInstagib = isInstagibActive(gs);
    const bool isGunGame = (gs.battleMode == BattleMode::GunGame);
    const bool isLMS = (gs.battleMode == BattleMode::LastManStanding);
    const bool lmsFinalLife = isLMS && (bot.livesLeft <= 1);
    const bool isTdm = (gs.battleMode == BattleMode::TeamDeathmatch);
    const bool isCrucible = (map.id == MapId::CrucibleDuel);
    const bool isSolarCanyon = isLargeMap(map.id);   // large open maps share the long-range tuning
    const bool gunGameKatanaRush = isGunGame && (bot.gunGameTier >= WEAPON_COUNT - 1 || bot.weapon == WeaponType::Sword);
    const bool holdingKatana = (bot.weapon == WeaponType::Sword) || gunGameKatanaRush;

    TacticalGoal best;
    if (map.navNodes.empty()) {
        best.worldPos = target ? target->pos : Vec3{0.0f, 0.5f, 0.0f};
        best.label = hasLOS ? "DUEL" : "HUNT";
        best.score = 100.0f;
        return best;
    }

    const int effAmmo = computeEffectiveAmmo(bot);
    const int rawAmmo = computeOwnedWeaponAmmoSum(bot);
    const int ownedWeapons = countOwnedWeapons(bot);
    const bool lowHealth = !isInstagib && (bot.health < (lmsFinalLife ? 82 : 60));
    const bool critHealth = !isInstagib && (bot.health < (lmsFinalLife ? 52 : 38));
    const bool lowAmmo = !isInstagib && !isGunGame && (effAmmo < 10 || rawAmmo < 8);
    const bool botHasQuad = bot.quadTimer > 0.0f;
    const bool targetHasQuad = target && target->quadTimer > 0.0f;
    const bool needsActiveSlot = (bot.heldActive == ActiveAbilityType::None || bot.activeCharges <= 0);

    // CrucibleDuel: tighter item timing window for classic 1v1 Mega Health / Mega Armor loops!
    float preTimeWindow = cfg.preTimeWindow;
    if (isCrucible) {
        preTimeWindow += isEasyDifficulty(gs.difficulty) ? 0.5f : 1.4f;
    }

    // 1. Score all pickups (11 map weapon pickups, 6 limited-use actives, Mega/Quad/Armor/Health/Ammo)
    for (const Pickup& pk : map.pickups) {
        bool readyNow = pk.active;
        bool preTiming = false;
        if (!readyNow) {
            bool majorItem = (pk.type == PickupType::QuadDamage ||
                              pk.type == PickupType::MegaHealth ||
                              pk.type == PickupType::MegaArmor ||
                              pk.type == PickupType::WeaponNova);
            if (majorItem && !pk.isSurgeOnly && preTimeWindow > 0.0f &&
                pk.respawnTimer <= preTimeWindow) {
                preTiming = true;
            } else {
                continue;
            }
        }

        // In InstagibRail / InstagibCTF, skip irrelevant weapon/health/armor/ammo pickups
        if (isInstagib && !isActivePickup(pk.type) && pk.type != PickupType::QuadDamage) {
            continue;
        }
        // In Gun Game, weapons are locked to GUN_GAME_ORDER[gunGameTier]: NEVER waste time hunting weapon pickups!
        if (isGunGame && isWeaponPickup(pk.type)) {
            continue;
        }
        if (!pickupAllowed(gs, pk.type)) {
            continue;
        }

        float base = 0.0f;
        std::string label = "HUNT";
        bool urgent = false;
        bool isWepOrActive = false;
        const float dist = length(pk.pos - bot.pos);

        if (isWeaponPickup(pk.type)) {
            isWepOrActive = true;
            WeaponType wt = weaponFromPickup(pk.type);
            int wIdx = static_cast<int>(wt);
            bool alreadyOwned = bot.hasWeapon[static_cast<size_t>(wIdx)];
            int curAmmo = bot.ammo[static_cast<size_t>(wIdx)];
            int startAmmo = WEAPON_TABLE[wIdx].startAmmo;
            float archMult = archetypeWeaponPickupWeight(bot.archetype, wt);

            if (!alreadyOwned) {
                switch (pk.type) {
                    case PickupType::WeaponShotgun:
                        base = isCrucible ? 204.0f : 194.0f;
                        label = "SHOTGUN!";
                        urgent = (!hasLOS || ownedWeapons <= 1 || dist < 13.0f ||
                                  bot.archetype == BotArchetype::Berserker ||
                                  bot.archetype == BotArchetype::Tactician);
                        break;
                    case PickupType::WeaponNova:
                        base = 248.0f;
                        label = "NOVA!";
                        urgent = (!hasLOS || dist < 14.5f);
                        break;
                    case PickupType::WeaponRailgun:
                        base = (map.id == MapId::Skyline || map.id == MapId::TwinBastions || isSolarCanyon) ? 224.0f :
                               (isCrucible ? 208.0f : 198.0f);
                        label = "RAIL!";
                        urgent = (!hasLOS || dist < 12.0f || bot.archetype == BotArchetype::Sniper || isSolarCanyon);
                        break;
                    case PickupType::WeaponIonLance:
                        base = isSolarCanyon ? 212.0f : 196.0f;
                        label = "ION!";
                        urgent = (!hasLOS || dist < 11.5f || bot.archetype == BotArchetype::Sniper || isSolarCanyon);
                        break;
                    case PickupType::WeaponDesertEagle:
                        base = (isSolarCanyon || map.id == MapId::Skyline) ? 214.0f :
                               (isCrucible ? 206.0f : 198.0f);
                        label = "DEAGLE!";
                        urgent = (!hasLOS || dist < 12.5f ||
                                  bot.archetype == BotArchetype::Sniper ||
                                  bot.archetype == BotArchetype::Tactician);
                        break;
                    case PickupType::WeaponSword:
                        base = isCrucible ? 208.0f : 192.0f;
                        label = "KATANA!";
                        urgent = (!hasLOS || dist < 12.5f ||
                                  bot.archetype == BotArchetype::Berserker ||
                                  bot.archetype == BotArchetype::SpeedDemon);
                        break;
                    case PickupType::WeaponRocket:
                        base = isCrucible ? 212.0f : 202.0f;
                        label = "ROCKET!";
                        urgent = (!hasLOS || dist < 11.5f);
                        break;
                    case PickupType::WeaponLightning:
                        base = isCrucible ? 204.0f : 194.0f;
                        label = "ARC!";
                        urgent = (!hasLOS || dist < 11.0f || bot.archetype == BotArchetype::SpeedDemon);
                        break;
                    case PickupType::WeaponFlak:
                        base = 190.0f;
                        label = "FLAK!";
                        urgent = (!hasLOS || dist < 11.0f || bot.archetype == BotArchetype::Berserker);
                        break;
                    case PickupType::WeaponGrenade:
                        base = 186.0f;
                        label = "GRENADE";
                        urgent = (!hasLOS || dist < 10.5f || bot.archetype == BotArchetype::Juggernaut);
                        break;
                    case PickupType::WeaponPlasma:
                        base = (map.id == MapId::CryoLab || map.id == MapId::ReactorRiftCTF) ? 190.0f : 176.0f;
                        label = "PLASMA";
                        urgent = (!hasLOS && ownedWeapons <= 2) ||
                                 (bot.archetype == BotArchetype::SpeedDemon && dist < 12.0f);
                        break;
                    default:
                        continue;
                }
                base *= archMult;
                // Strong early arm-up hunger right after spawn (bots spawn with ONLY [1] PulseRifle!)
                if (ownedWeapons <= 1) {
                    base *= 1.36f;
                    if (dist < 18.0f) {
                        base *= 1.15f;
                        urgent = true;
                    }
                } else if (ownedWeapons == 2) {
                    base *= 1.14f;
                }
            } else {
                (void)curAmmo; (void)startAmmo;
                continue; // weapon stay: an owned gun's pad gives nothing (ammo comes from ammo packs)
            }
        } else if (isActivePickup(pk.type)) {
            if (!needsActiveSlot) {
                continue;
            }
            isWepOrActive = true;
            ActiveAbilityType act = activeFromPickup(pk.type);
            float archMult = archetypeActivePickupWeight(bot.archetype, act);
            base = 176.0f * archMult;
            urgent = (!hasLOS || dist < 11.0f);

            // Map & Mode synergy for Grapple, DoubleJump & AegisShield!
            if ((act == ActiveAbilityType::Grapple || act == ActiveAbilityType::DoubleJump) &&
                (isSolarCanyon || isOpenVoidMap(map) || gunGameKatanaRush)) {
                base *= isSolarCanyon ? 1.24f : 1.16f;
                if (dist < 16.0f) {
                    urgent = true;
                }
            }
            if (act == ActiveAbilityType::AegisShield && lmsFinalLife) {
                base *= 1.58f;
                urgent = true;
            } else if (act == ActiveAbilityType::AegisShield && isLMS) {
                base *= 1.18f;
            }

            switch (act) {
                case ActiveAbilityType::Repulsor:    label = "REPULSOR"; break;
                case ActiveAbilityType::GravSlam:    label = "SLAM!";    break;
                case ActiveAbilityType::ChronoField: label = "CHRONO!";  break;
                case ActiveAbilityType::AegisShield: label = "SHIELD!";  break;
                case ActiveAbilityType::Grapple:     label = "GRAPPLE!"; break;
                case ActiveAbilityType::DoubleJump:  label = "DBL-JUMP"; break;
                default:                             label = "ACTIVE";   break;
            }
        } else {
            switch (pk.type) {
                case PickupType::QuadDamage:
                    base = 295.0f * arch.megaControlBonus;
                    label = "QUAD!";
                    urgent = true;
                    break;

                case PickupType::MegaHealth:
                    if (bot.health < 95) {
                        base = (185.0f + static_cast<float>(95 - bot.health) * 1.15f) * arch.megaControlBonus;
                        urgent = true;
                    } else if (bot.health < 165) {
                        base = 124.0f * cfg.itemControlWeight * arch.megaControlBonus;
                        urgent = !hasLOS || lmsFinalLife;
                    } else {
                        base = 56.0f * cfg.itemControlWeight * arch.megaControlBonus;
                    }
                    if (lmsFinalLife) {
                        base *= 1.52f;
                        if (bot.health < 135) urgent = true;
                    } else if (isLMS) {
                        base *= 1.16f;
                    }
                    if (isCrucible) {
                        base *= 1.28f;
                        if (bot.health < 140) urgent = true;
                    }
                    label = critHealth ? "RETREAT" : "MEGA-HP";
                    break;

                case PickupType::MegaArmor:
                    if (bot.armor < 80) {
                        base = (160.0f + static_cast<float>(80 - bot.armor) * 0.88f) * arch.armorControlBonus;
                        urgent = (bot.armor < 40 || bot.archetype == BotArchetype::Juggernaut || lmsFinalLife || isCrucible);
                    } else if (bot.armor < 130) {
                        base = 96.0f * cfg.itemControlWeight * arch.armorControlBonus;
                        if (lmsFinalLife || isCrucible) urgent = !hasLOS;
                    } else {
                        base = 44.0f * cfg.itemControlWeight * arch.armorControlBonus;
                    }
                    if (lmsFinalLife) {
                        base *= 1.48f;
                        if (bot.armor < 110) urgent = true;
                    } else if (isLMS) {
                        base *= 1.14f;
                    }
                    if (isCrucible) {
                        base *= 1.28f;
                    }
                    label = "MEGA-AP";
                    break;

                case PickupType::HealthSmall:
                    if (lowHealth) {
                        float hpCeiling = lmsFinalLife ? 82.0f : 60.0f;
                        base = 128.0f + std::max(0.0f, hpCeiling - static_cast<float>(bot.health)) * 1.6f;
                        if (lmsFinalLife) base *= 1.22f;
                        urgent = critHealth;
                        label = critHealth ? "RETREAT" : "HEALTH";
                    } else if (bot.health < (lmsFinalLife ? 98 : 92)) {
                        base = lmsFinalLife ? 78.0f : 48.0f;
                        label = "HEALTH";
                    } else {
                        continue;
                    }
                    break;

                case PickupType::ArmorShard:
                    if (bot.armor < (lmsFinalLife ? 85 : 55)) {
                        float apCeiling = lmsFinalLife ? 85.0f : 55.0f;
                        base = (88.0f + std::max(0.0f, apCeiling - static_cast<float>(bot.armor)) * 0.65f) * arch.armorControlBonus;
                        if (lmsFinalLife) base *= 1.28f;
                        label = "ARMOR";
                    } else if (bot.armor < 95) {
                        base = 38.0f * arch.armorControlBonus;
                        label = "ARMOR";
                    } else {
                        continue;
                    }
                    break;

                case PickupType::AmmoPack:
                    if (isGunGame) {
                        continue;
                    }
                    if (lowAmmo) {
                        base = 168.0f;
                        urgent = (rawAmmo < 5);
                        label = "AMMO";
                    } else if (!canUseWeapon(bot, WeaponType::Shotgun) &&
                               !canUseWeapon(bot, WeaponType::Rocket) &&
                               !canUseWeapon(bot, WeaponType::Railgun) &&
                               !canUseWeapon(bot, WeaponType::Lightning) &&
                               !canUseWeapon(bot, WeaponType::IonLance) &&
                               !canUseWeapon(bot, WeaponType::Flak) &&
                               !canUseWeapon(bot, WeaponType::Grenade) &&
                               !canUseWeapon(bot, WeaponType::DesertEagle)) {
                        base = 110.0f;
                        label = "AMMO";
                    } else if (effAmmo < 20) {
                        base = 52.0f;
                        label = "AMMO";
                    } else {
                        continue;
                    }
                    break;

                default:
                    continue;
            }
        }

        if (preTiming) {
            base *= isCrucible ? 0.88f : 0.78f;
        }
        if (!critHealth && !lowAmmo && pk.type != PickupType::QuadDamage && !isWepOrActive) {
            base *= (0.70f + 0.30f * cfg.itemControlWeight) * arch.itemControlMult;
        }

        float distDecay = isSolarCanyon ? 0.026f : 0.036f;
        float distFactor = 1.0f / (1.0f + dist * distDecay);
        float score = base * distFactor;

        // Contest major powerups / Nova if an enemy is racing for them!
        if (pk.type == PickupType::QuadDamage || pk.type == PickupType::MegaHealth ||
            pk.type == PickupType::MegaArmor || pk.type == PickupType::WeaponNova) {
            bool enemyRacing = false;
            forEachLivingEnemy(gs, bot, [&](const Fighter& enemy) {
                float eDist = length(pk.pos - enemy.pos);
                if (eDist < dist + 7.0f && eDist < 18.0f) {
                    enemyRacing = true;
                }
            });
            if (enemyRacing) {
                score *= isCrucible ? 1.24f : 1.16f;
            }
        }

        // If bot already has Quad, focus on fragging/CTF unless critically hurt or grabbing Nova
        if (botHasQuad && pk.type != PickupType::QuadDamage && !critHealth &&
            !(pk.type == PickupType::WeaponNova && !bot.hasWeapon[static_cast<size_t>(WeaponType::Nova)])) {
            score *= 0.50f;
        }

        // GunGame final tier (Rift Katana): stay laser-focused on securing the winning blade frag!
        if (gunGameKatanaRush && !critHealth && pk.type != PickupType::QuadDamage &&
            pk.type != PickupType::ActiveGrapple && pk.type != PickupType::ActiveDoubleJump) {
            score *= 0.45f;
        }

        // When carrying the enemy flag in CTF / InstagibCTF, ignore distant detours unless right on the way!
        if (ctf.active && ctf.carryingEnemyFlag) {
            bool quickSurvivalGrab = (dist < 6.2f) &&
                                     (pk.type == PickupType::QuadDamage ||
                                      pk.type == PickupType::MegaHealth ||
                                      (lowHealth && pk.type == PickupType::HealthSmall) ||
                                      (needsActiveSlot && (pk.type == PickupType::ActiveShield ||
                                                           pk.type == PickupType::ActiveGrapple ||
                                                           pk.type == PickupType::ActiveDoubleJump)));
            score *= quickSurvivalGrab ? 1.15f : 0.32f;
        }

        // Slight per-bot spread in multi-bot matches so bots don't stampede one identical pickup
        if (gs.bots.size() > 1 && pk.type != PickupType::QuadDamage && !critHealth) {
            float hashBias = std::sin(static_cast<float>(bot.id) * 2.31f + pk.pos.x * 0.37f + pk.pos.z * 0.53f);
            score *= (1.0f + hashBias * 0.07f);
        }

        if (score > best.score) {
            best.score = score;
            best.nodeIdx = findNearestNavNode(map, pk.pos);
            best.worldPos = pk.pos;
            best.label = label;
            best.isPickup = true;
            best.isUrgentItem = urgent;
            best.isWeaponHunt = isWepOrActive;
            best.isFlagObjective = false;
        }
    }

    // 1B. Capture The Flag & Instagib CTF Tactical Roles & Live Flag Objectives!
    if (ctf.active) {
        auto considerFlagGoal = [&](float score,
                                    const Vec3& targetPos,
                                    int nodeIdx,
                                    const std::string& label,
                                    bool urgent,
                                    bool directFlagTouch) {
            if (score > best.score) {
                best.score = score;
                best.nodeIdx = (nodeIdx >= 0) ? nodeIdx : findNearestNavNode(map, targetPos);
                best.worldPos = targetPos;
                best.label = label;
                best.isPickup = false;
                best.isUrgentItem = urgent;
                best.isWeaponHunt = false;
                best.isFlagObjective = directFlagTouch;
            }
        };

        if (ctf.carryingEnemyFlag) {
            // THIS bot is carrying the enemy flag!
            if (ctf.ownFlag->atHome) {
                // Sprint/bunnyhop/slide/dash straight back to ownFlag.homePos to SCORE!
                considerFlagGoal(540.0f, ctf.ownFlag->homePos, -1, "SCORE FLAG!", true, true);
            } else if (ctf.ownFlagDropped) {
                // Our own flag is dropped — touch it to return immediately so we can score!
                considerFlagGoal(510.0f, ctf.ownFlag->pos, -1, "SCORE FLAG!", true, true);
            } else if (ctf.ownFlagStolen && ctf.enemyFlagCarrier) {
                // Our own flag is stolen — hunt the enemy holding our flag!
                Vec3 huntCarrierPos = ctf.enemyFlagCarrier->pos;
                bool carrierInSight = hasLOS && target && (target->id == ctf.enemyFlagCarrier->id);
                considerFlagGoal(475.0f, huntCarrierPos, -1, "SCORE FLAG!", !carrierInSight, true);
            } else {
                considerFlagGoal(500.0f, ctf.ownFlag->homePos, -1, "SCORE FLAG!", true, true);
            }
        } else if (ctf.ownFlagDropped) {
            // Our own flag is DROPPED — high-priority rush to return it immediately!
            float distOwn = length(ctf.ownFlag->pos - bot.pos);
            float retScore = 425.0f / (1.0f + distOwn * 0.012f);
            considerFlagGoal(retScore, ctf.ownFlag->pos, -1, "RETURN FLAG", true, true);
        } else if (ctf.ownFlagStolen && ctf.enemyFlagCarrier) {
            // Our own flag is CARRIED by an enemy!
            Vec3 carrierPos = ctf.enemyFlagCarrier->pos;
            Vec3 interceptPos = carrierPos;
            bool carrierInSight = hasLOS && target && (target->id == ctf.enemyFlagCarrier->id);
            if (!carrierInSight) {
                // Lead slightly along the enemy carrier's escape vector toward their base
                Vec3 toEnemyBase = normalizeXZ(ctf.enemyFlag->homePos - carrierPos);
                if (lengthXZ(toEnemyBase) > 0.1f && isGroundSafeAt(map, carrierPos + toEnemyBase * 3.0f)) {
                    interceptPos = carrierPos + toEnemyBase * 3.0f;
                }
            }
            float distCarrier = length(carrierPos - bot.pos);
            float interceptScore = ctf.isInterceptorRole
                ? (375.0f - distCarrier * 0.65f)
                : ((distCarrier < 26.0f || carrierInSight) ? 285.0f : 225.0f);
            considerFlagGoal(interceptScore, interceptPos, -1, "INTERCEPT", !carrierInSight, true);
        } else {
            // Normal CTF state: Runners push enemyFlag.pos; Sniper/Juggernaut mix DEFEND + power weapons!
            if (ctf.isInterceptorRole) {
                // SpeedDemon / Berserker / Tactician -> Flag Runners!
                if (ctf.enemyFlag->carrierId == -1) {
                    float distEnemyFlag = length(ctf.enemyFlag->pos - bot.pos);
                    float runnerBase = (bot.archetype == BotArchetype::SpeedDemon) ? 282.0f :
                                       (bot.archetype == BotArchetype::Berserker ? 262.0f : 246.0f);
                    // Freshly spawned with ONLY PulseRifle: allow grabbing a nearby weapon on the way out
                    if (ownedWeapons <= 1 && !isInstagib) {
                        runnerBase -= 54.0f;
                    }
                    // If enemy flag is dropped mid-map, rush it hard!
                    if (!ctf.enemyFlag->atHome) {
                        runnerBase += 60.0f;
                    }
                    bool rushFlag = (distEnemyFlag < 14.0f || bot.archetype == BotArchetype::SpeedDemon ||
                                     !ctf.enemyFlag->atHome);
                    considerFlagGoal(runnerBase, ctf.enemyFlag->pos, -1, "TAKE FLAG", rushFlag, true);
                } else if (ctf.alliedFlagCarrier) {
                    // Escort allied flag carrier back toward our base!
                    Vec3 allyPos = ctf.alliedFlagCarrier->pos;
                    Vec3 toHome = normalizeXZ(ctf.ownFlag->homePos - allyPos);
                    Vec3 escortPos = allyPos;
                    if (lengthXZ(toHome) > 0.1f && isGroundSafeAt(map, allyPos + toHome * 3.5f)) {
                        escortPos = allyPos + toHome * 3.5f;
                    }
                    considerFlagGoal(242.0f, escortPos, -1, "ESCORT", false, false);
                }
            } else {
                // Sniper / Juggernaut -> Base Defense ("DEFEND") mixed with power-weapon control!
                const Vec3& homePos = ctf.ownFlag->homePos;
                const Fighter* intruder = nullptr;
                float nearestIntruderDist = 26.0f;
                forEachLivingEnemy(gs, bot, [&](const Fighter& enemy) {
                    float dHome = lengthXZ(enemy.pos - homePos);
                    if (dHome < nearestIntruderDist) {
                        nearestIntruderDist = dHome;
                        intruder = &enemy;
                    }
                });

                int bestDefNode = -1;
                float bestDefNodeScore = -1e9f;
                const float minDefR = (bot.archetype == BotArchetype::Sniper) ? 5.5f : 2.5f;
                const float maxDefR = (bot.archetype == BotArchetype::Sniper) ? 24.0f : 14.0f;
                for (int i = 0; i < static_cast<int>(map.navNodes.size()); ++i) {
                    const Vec3& np = map.navNodes[static_cast<size_t>(i)].pos;
                    if (isDangerMagma(map, np)) {
                        continue;
                    }
                    float dHome = lengthXZ(np - homePos);
                    if (dHome < minDefR || dHome > maxDefR) {
                        continue;
                    }
                    float nScore = 40.0f - dHome * 0.85f;
                    if (bot.archetype == BotArchetype::Sniper || isInstagib) {
                        nScore += (np.y - homePos.y) * 9.5f;
                    } else {
                        nScore -= std::fabs(np.y - homePos.y) * 1.5f;
                    }
                    if (hasLineOfSight(map, np + Vec3{0.0f, FIGHTER_EYE_H, 0.0f},
                                       homePos + Vec3{0.0f, 1.2f, 0.0f})) {
                        nScore += 28.0f;
                    }
                    if (nScore > bestDefNodeScore) {
                        bestDefNodeScore = nScore;
                        bestDefNode = i;
                    }
                }

                Vec3 defPos = (bestDefNode >= 0) ? map.navNodes[static_cast<size_t>(bestDefNode)].pos : homePos;
                float defScore = (ownedWeapons >= 2 || isInstagib) ? 182.0f : 138.0f;
                if (intruder) {
                    // Enemy invading our base — rally hard to defend!
                    defScore = 278.0f;
                    if (bot.archetype == BotArchetype::Juggernaut && !isInstagib) {
                        defPos = intruder->pos;
                        bestDefNode = findNearestNavNode(map, intruder->pos);
                    }
                }
                considerFlagGoal(defScore, defPos, bestDefNode, "DEFEND", false, false);
            }
        }
    }

    // 2. Score hunting / engaging the chosen target enemy
    if (target) {
        Vec3 targetPos = (brain.timeSinceSawTarget < 7.5f) ? brain.lastSeenTargetPos : target->pos;

        // Subtle flank spread in TeamDeathmatch / VsTeamBots / CTF so squadmates encircle cleanly!
        Vec3 huntPos = targetPos;
        if ((isTeamMode(gs.battleMode) || gs.battleMode == BattleMode::VsTeamBots) &&
            gs.bots.size() > 1 && !hasLOS) {
            float flankAngle = static_cast<float>(bot.id) * 1.25f;
            float flankRadius = isTdm ? 4.4f : 3.8f;
            Vec3 offset = {std::cos(flankAngle) * flankRadius, 0.0f, std::sin(flankAngle) * flankRadius};
            if (isGroundSafeAt(map, targetPos + offset)) {
                huntPos = targetPos + offset;
            }
        }

        // TeamDeathmatch: coordinate / regroup toward a nearby fighting teammate when far apart!
        if (isTdm && !hasLOS && !critHealth && !botHasQuad) {
            const Fighter* bestAlly = nullptr;
            float bestAllyDist = 1e9f;
            forEachLivingAlly(gs, bot, [&](const Fighter& ally) {
                float dToTarget = length(ally.pos - targetPos);
                float dToBot = length(ally.pos - bot.pos);
                if (dToTarget < 18.0f && dToBot > 14.0f && dToBot < 36.0f && dToBot < bestAllyDist) {
                    bestAllyDist = dToBot;
                    bestAlly = &ally;
                }
            });
            if (bestAlly) {
                Vec3 flankSide = normalizeXZ(cross(targetPos - bestAlly->pos, {0.0f, 1.0f, 0.0f}));
                float sideSign = ((bot.id % 2) == 0) ? 1.0f : -1.0f;
                Vec3 squadPos = bestAlly->pos + flankSide * (3.5f * sideSign);
                if (!isGroundSafeAt(map, squadPos)) {
                    squadPos = bestAlly->pos;
                }
                float squadScore = 122.0f + arch.aggressionBias * 0.6f;
                if (squadScore > best.score) {
                    best.score = squadScore;
                    best.nodeIdx = findNearestNavNode(map, squadPos);
                    best.worldPos = squadPos;
                    best.label = "FLANK";
                    best.isPickup = false;
                    best.isUrgentItem = false;
                    best.isWeaponHunt = false;
                    best.isFlagObjective = false;
                }
            }
        }

        int huntNode = findNearestNavNode(map, huntPos);

        float huntScore = 110.0f + arch.aggressionBias;
        if (isInstagib) {
            huntScore += 55.0f;
        }
        if (isGunGame) {
            huntScore += 44.0f; // Gun Game: focus aggressively on hunting enemies to climb tiers!
        }
        if (gunGameKatanaRush) {
            huntScore += 76.0f; // Tier 11 Rift Katana: all-in blade rush for the winning frag!
        } else if (bot.weapon == WeaponType::Sword && hasLOS && targetEval.dist < 10.5f) {
            huntScore += 32.0f;
        }
        if (bot.health >= 70 && !lowAmmo) {
            huntScore += 28.0f;
        }
        if (ownedWeapons >= 3) {
            huntScore += 18.0f;
        } else if (ownedWeapons <= 1 && !isInstagib && !isGunGame && !botHasQuad &&
                   !(hasLOS && (target->health < 40 || targetEval.dist < 8.0f))) {
            // Encourage freshly spawned PulseRifle-only bots to grab a nearby map weapon first!
            huntScore -= 26.0f;
        }
        if (botHasQuad) {
            huntScore += 135.0f;
        }
        if (hasLOS && target->health < 45) {
            huntScore += 45.0f;
        }
        if (lmsFinalLife && !botHasQuad && (bot.health + bot.armor + bot.shieldHP < 135) &&
            !(hasLOS && target->health < 35)) {
            // Last Man Standing final life: value survival & item control over reckless pushes!
            huntScore -= 26.0f;
        }
        if (critHealth && bot.armor < (lmsFinalLife ? 35 : 25) && bot.shieldHP <= 0) {
            huntScore -= (bot.archetype == BotArchetype::Berserker && !lmsFinalLife) ? 38.0f : 68.0f;
        }
        if (targetHasQuad && !botHasQuad && bot.health < 95 && bot.archetype != BotArchetype::Berserker) {
            huntScore -= 45.0f;
        }
        if (ctf.active) {
            if (ctf.carryingEnemyFlag) {
                huntScore -= 180.0f;
            } else if (ctf.isDefenderRole && !botHasQuad &&
                       lengthXZ(targetPos - ctf.ownFlag->homePos) > 26.0f) {
                // Keep CTF defenders anchored near home instead of chasing across the whole map
                huntScore -= 55.0f;
            }
        }

        if (huntScore > best.score) {
            best.score = huntScore;
            best.nodeIdx = huntNode;
            best.worldPos = targetPos;
            best.label = gunGameKatanaRush ? "BLADE RUSH" : (hasLOS ? "DUEL" : "HUNT");
            best.isPickup = false;
            best.isUrgentItem = false;
            best.isWeaponHunt = false;
            best.isFlagObjective = false;
        }

        // 3. High-ground vantage point near target (NYX-77 Sniper, SolarCanyon mesas, & Instagib!)
        const bool hasVantageWeapon = isInstagib ||
                                      canUseWeapon(bot, WeaponType::Railgun) ||
                                      canUseWeapon(bot, WeaponType::IonLance) ||
                                      canUseWeapon(bot, WeaponType::DesertEagle) ||
                                      canUseWeapon(bot, WeaponType::Rocket) ||
                                      canUseWeapon(bot, WeaponType::Grenade) ||
                                      canUseWeapon(bot, WeaponType::Nova) ||
                                      canUseWeapon(bot, WeaponType::Lightning);
        if ((isInstagib || bot.health >= 55) && hasVantageWeapon &&
            !holdingKatana &&
            bot.archetype != BotArchetype::Berserker &&
            !(ctf.active && ctf.carryingEnemyFlag)) {
            const float minVantageDist = (bot.archetype == BotArchetype::Sniper) ? (isCrucible ? 10.0f : 14.0f) : 7.0f;
            const float maxVantageDist = isSolarCanyon
                ? ((bot.archetype == BotArchetype::Sniper) ? 48.0f : 36.0f)
                : ((bot.archetype == BotArchetype::Sniper) ? 36.0f : 26.0f);
            int bestVantage = -1;
            float bestVantageScore = -1e9f;
            for (int i = 0; i < static_cast<int>(map.navNodes.size()); ++i) {
                const Vec3& np = map.navNodes[static_cast<size_t>(i)].pos;
                if (np.y < targetPos.y + 1.5f || isDangerMagma(map, np)) {
                    continue;
                }
                float dTarget = lengthXZ(np - targetPos);
                if (dTarget < minVantageDist || dTarget > maxVantageDist) {
                    continue;
                }
                float dBot = length(np - bot.pos);
                float vScore = 114.0f + arch.highGroundBonus +
                               (np.y - targetPos.y) * 4.6f - dBot * (isSolarCanyon ? 0.85f : 1.15f);
                if (isInstagib) {
                    vScore += 28.0f;
                }
                if (isSolarCanyon) {
                    vScore += 18.0f; // Claim canyon mesas for dominant long-range sightlines!
                }
                if (botHasQuad) {
                    vScore += 45.0f;
                }
                if (vScore > bestVantageScore &&
                    hasLineOfSight(map, np + Vec3{0.0f, FIGHTER_EYE_H, 0.0f},
                                   targetPos + Vec3{0.0f, 1.0f, 0.0f})) {
                    bestVantageScore = vScore;
                    bestVantage = i;
                }
            }
            if (bestVantage >= 0 && bestVantageScore > best.score) {
                best.score = bestVantageScore;
                best.nodeIdx = bestVantage;
                best.worldPos = map.navNodes[static_cast<size_t>(bestVantage)].pos;
                best.label = hasLOS ? "OVERWATCH" : "VANTAGE";
                best.isPickup = false;
                best.isUrgentItem = false;
                best.isWeaponHunt = false;
                best.isFlagObjective = false;
            }
        }

        // 4. Retreat to safe node far from target if critically injured or facing Quad (earlier on LMS final life!)
        if (!isInstagib && !(ctf.active && ctf.carryingEnemyFlag) && !gunGameKatanaRush &&
            ((critHealth && bot.armor < (lmsFinalLife ? 35 : 20) && bot.shieldHP <= 0) ||
             (targetHasQuad && !botHasQuad && bot.health < 75 && bot.archetype != BotArchetype::Berserker))) {
            int retreatNode = -1;
            float bestRetreat = -1e9f;
            for (int i = 0; i < static_cast<int>(map.navNodes.size()); ++i) {
                const Vec3& np = map.navNodes[static_cast<size_t>(i)].pos;
                if (isDangerMagma(map, np)) {
                    continue;
                }
                float dTarget = length(np - target->pos);
                float dBot = length(np - bot.pos);
                float rScore = (lmsFinalLife ? 132.0f : 115.0f) + dTarget * 2.2f - dBot * 1.2f;
                if (rScore > bestRetreat) {
                    bestRetreat = rScore;
                    retreatNode = i;
                }
            }
            if (retreatNode >= 0 && bestRetreat > best.score) {
                best.score = bestRetreat;
                best.nodeIdx = retreatNode;
                best.worldPos = map.navNodes[static_cast<size_t>(retreatNode)].pos;
                best.label = "RETREAT";
                best.isPickup = false;
                best.isUrgentItem = true;
                best.isWeaponHunt = false;
                best.isFlagObjective = false;
            }
        }
    } else {
        // All enemies respawning — patrol an elevated node
        if (best.nodeIdx < 0) {
            int bestPatrol = 0;
            float bestY = -1e9f;
            for (int i = 0; i < static_cast<int>(map.navNodes.size()); ++i) {
                const Vec3& np = map.navNodes[static_cast<size_t>(i)].pos;
                if (!isDangerMagma(map, np) && np.y > bestY) {
                    bestY = np.y;
                    bestPatrol = i;
                }
            }
            best.nodeIdx = bestPatrol;
            best.worldPos = map.navNodes[static_cast<size_t>(bestPatrol)].pos;
            best.label = "PATROL";
        }
    }

    return best;
}

// ============================================================================
// 12-Weapon Mastery Selection (Owned + Ammo > 0, Archetype-Weighted, Mode-Aware)
// ============================================================================

bool isTargetNearWalls(const ArenaMap& map, const Vec3& targetCenter) {
    static const Vec3 dirs[4] = {
        {1.0f, 0.0f, 0.0f}, {-1.0f, 0.0f, 0.0f},
        {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, -1.0f}
    };
    int hits = 0;
    for (const Vec3& d : dirs) {
        RayHit rh = raycastMap(map, targetCenter, d, 3.8f);
        if (rh.hit) {
            ++hits;
        }
    }
    return hits >= 2;
}

WeaponType chooseBestWeapon(const GameState& gs,
                            const Fighter& bot,
                            const Fighter* target,
                            float dist,
                            bool hasLOS,
                            int enemiesNearTarget) {
    // Gun Game: always stay locked to the current tier weapon!
    if (gs.battleMode == BattleMode::GunGame) {
        WeaponType ggWep = gunGameWeaponFor(bot);
        if (canUseWeapon(bot, ggWep)) {
            return ggWep;
        }
        return bot.weapon;
    }

    // InstagibRail mutator & InstagibCTF: always Volt-Rail!
    if (isInstagibActive(gs)) {
        if (canUseWeapon(bot, WeaponType::Railgun)) {
            return WeaponType::Railgun;
        }
    }

    // Avoid rapid weapon-flipping mid-switch animation unless current weapon is dry
    if (bot.weaponSwitchAnim > 0.06f && canUseWeapon(bot, bot.weapon)) {
        return bot.weapon;
    }

    const bool hasHighGround = target && (bot.pos.y > target->pos.y + 1.25f);
    const bool nearWalls = target && isTargetNearWalls(gs.map, target->centerPos());
    const bool targetAirborne = target && !target->onGround;
    const bool targetLowHP = target && target->health <= 75;
    const bool targetVeryLowHP = target && target->health <= 48;
    const bool isSolarCanyon = isLargeMap(gs.map.id);

    WeaponType bestWeapon = bot.weapon;
    float bestScore = -1e9f;

    for (int i = 0; i < static_cast<int>(WeaponType::COUNT); ++i) {
        WeaponType w = static_cast<WeaponType>(i);
        if (!canUseWeapon(bot, w)) {
            continue;
        }

        float score = 20.0f;

        switch (w) {
            case WeaponType::Shotgun:
                if (dist < 6.0f) {
                    score = 122.0f - dist * 2.5f;
                    if (targetLowHP) score += 16.0f;
                } else if (dist < 9.5f) {
                    score = 96.0f - (dist - 6.0f) * 9.5f;
                } else {
                    score = std::max(14.0f, 52.0f - dist * 1.4f);
                }
                break;

            case WeaponType::PulseRifle:
                // Reliable rapid-fire hitscan carbine across short-to-mid range
                // Fallback gun: weaker past 12 m and less accurate while spraying
                if (dist >= 4.0f && dist <= 14.0f) {
                    score = 66.0f - std::fabs(dist - 9.0f) * 1.2f;
                } else if (dist < 4.0f) {
                    score = 60.0f;
                } else {
                    score = std::max(18.0f, 54.0f - (dist - 14.0f) * 2.0f);
                }
                if (targetAirborne && hasLOS) score += 10.0f;
                if (targetVeryLowHP && hasLOS && dist < 16.0f) score += 12.0f;
                break;

            case WeaponType::Rocket:
                if (dist < 4.2f) {
                    score = (bot.health < 65) ? 18.0f : 52.0f;
                } else if (dist <= 20.0f) {
                    score = 104.0f - std::fabs(dist - 12.5f) * 1.4f;
                } else {
                    score = std::max(34.0f, 82.0f - (dist - 20.0f) * 2.0f);
                }
                if (hasHighGround && dist >= 5.5f) score += 26.0f;
                if (nearWalls && dist >= 5.5f)     score += 14.0f;
                if (enemiesNearTarget >= 2 && dist >= 6.0f) score += 18.0f;
                if (targetAirborne && dist > 12.0f) score -= 12.0f;
                break;

            case WeaponType::Railgun:
                if (dist > 15.0f) {
                    score = 120.0f + clampf((dist - 15.0f) * 0.8f, 0.0f, isSolarCanyon ? 26.0f : 18.0f);
                } else if (dist > 9.5f) {
                    score = 88.0f + (dist - 9.5f) * 3.8f;
                } else {
                    score = 54.0f;
                }
                if (hasLOS && targetLowHP && dist > 8.5f) {
                    score += targetVeryLowHP ? 34.0f : 20.0f;
                }
                if (hasLOS && targetAirborne && dist > 11.0f && !isEasyDifficulty(gs.difficulty)) {
                    score += 20.0f;
                }
                if (!hasLOS) score -= 24.0f;
                break;

            case WeaponType::Plasma:
                if (dist >= 5.5f && dist <= 18.0f) {
                    score = 96.0f - std::fabs(dist - 11.0f) * 1.5f;
                } else if (dist < 5.5f) {
                    score = 80.0f;
                } else {
                    score = std::max(26.0f, 76.0f - (dist - 18.0f) * 2.2f);
                }
                if (nearWalls) score += 22.0f;
                break;

            case WeaponType::Lightning:
                if (hasLOS && dist >= 4.5f && dist <= 19.5f) {
                    score = 114.0f - std::fabs(dist - 11.5f) * 1.6f;
                    if (!nearWalls) score += 10.0f;
                    if (targetAirborne) score += 12.0f;
                } else if (hasLOS && dist < 4.5f) {
                    score = 82.0f;
                } else {
                    score = 5.0f; // Out of shaft range or blocked LOS
                }
                break;

            case WeaponType::Flak:
                if (dist >= 2.8f && dist <= 12.0f) {
                    score = 118.0f - std::fabs(dist - 7.0f) * 2.2f;
                } else if (dist < 2.8f) {
                    score = 86.0f;
                } else {
                    score = std::max(18.0f, 82.0f - (dist - 12.0f) * 4.0f);
                }
                if (nearWalls && dist < 14.0f) score += 18.0f;
                break;

            case WeaponType::Grenade:
                // Bouncing timed high-splash shells — deadly in corridors, around corners, and from above!
                if (dist < 5.2f) {
                    score = (bot.health < 70) ? 14.0f : 44.0f;
                } else if (dist <= 18.5f) {
                    score = 102.0f - std::fabs(dist - 11.5f) * 1.6f;
                } else {
                    score = std::max(22.0f, 74.0f - (dist - 18.5f) * 3.0f);
                }
                if (nearWalls && dist >= 5.5f)     score += 24.0f;
                if (hasHighGround && dist >= 5.5f) score += 22.0f;
                if (enemiesNearTarget >= 2 && dist >= 6.0f) score += 20.0f;
                if (!hasLOS && dist < 17.0f)       score += 18.0f; // Corner lobbing!
                if (targetAirborne)                score -= 18.0f;
                break;

            case WeaponType::IonLance:
                // Crisp mid-to-long-range precision burning hitscan beam!
                if (dist >= 10.0f && dist <= (isSolarCanyon ? 44.0f : 32.0f)) {
                    score = 112.0f - std::fabs(dist - 19.5f) * (isSolarCanyon ? 0.55f : 0.9f);
                } else if (dist < 10.0f) {
                    score = 72.0f + dist * 2.2f;
                } else {
                    score = 98.0f;
                }
                if (hasLOS && targetAirborne && dist > 10.0f) score += 16.0f;
                if (hasLOS && targetLowHP && dist > 10.0f)    score += 14.0f;
                if (!hasLOS) score -= 22.0f;
                break;

            case WeaponType::Nova:
                // Singularity BFG orb — unleashes devastation into groups, corridors, or healthy mid-range foes
                if (!hasLOS || dist < 7.2f || dist > 28.0f) {
                    score = 12.0f;
                } else {
                    score = 98.0f;
                    if (enemiesNearTarget >= 2)          score += 34.0f;
                    if (nearWalls && dist <= 22.0f)      score += 22.0f;
                    if (!target || target->health >= 55) score += 16.0f;
                }
                break;

            case WeaponType::DesertEagle:
                // .50 AE precision hand-cannon: crisp mid-to-long range hitscan with lethal 2.2x headshots!
                if (dist >= 10.0f && dist <= (isSolarCanyon ? 42.0f : 34.0f)) {
                    score = 114.0f - std::fabs(dist - 19.0f) * (isSolarCanyon ? 0.55f : 0.85f);
                } else if (dist >= 5.0f && dist < 10.0f) {
                    score = 86.0f + (dist - 5.0f) * 4.4f;
                } else if (dist < 5.0f) {
                    score = 74.0f;
                } else {
                    score = 100.0f;
                }
                if (hasLOS && targetLowHP && dist > 6.5f) score += 16.0f;
                if (hasLOS && targetAirborne && dist > 9.0f) score += 14.0f;
                if (!hasLOS) score -= 22.0f;
                break;

            case WeaponType::Sword:
                // Rift Katana: lethal close-range (< 6.5m) lunge & slide blade!
                if (dist < 3.6f) {
                    score = 138.0f;
                } else if (dist < 6.5f) {
                    score = 118.0f - (dist - 3.6f) * 8.5f;
                    if (target && target->health <= 85) score += 14.0f;
                    if (bot.quadTimer > 0.0f) score += 16.0f;
                } else if (dist < 8.5f && hasLOS &&
                           (bot.archetype == BotArchetype::Berserker || bot.archetype == BotArchetype::SpeedDemon)) {
                    score = 78.0f;
                } else {
                    score = 8.0f;
                }
                if (!hasLOS && dist > 3.5f) score -= 18.0f;
                break;

            default:
                break;
        }

        // Apply archetype weapon mastery bonus + anti-flicker hysteresis
        score += archetypeWeaponCombatBonus(bot.archetype, w);
        if (w == bot.weapon) {
            score += 8.0f;
        }

        if (score > bestScore) {
            bestScore = score;
            bestWeapon = w;
        }
    }

    return bestWeapon;
}

// ============================================================================
// Incoming Enemy Projectile Threat Detection (Rocket / Grenade / Nova / Plasma / Flak)
// ============================================================================

struct IncomingThreat {
    bool detected = false;
    bool highPriority = false; // Rocket, Grenade, or Nova
    bool reflectable = false;  // Rocket, Grenade, Nova, or Plasma (for Repulsor!)
    float dist = 1e9f;
    Vec3 projPos = {0.0f, 0.0f, 0.0f};
    Vec3 projDir = {0.0f, 0.0f, -1.0f};
};

IncomingThreat detectIncomingThreat(const GameState& gs, const Fighter& bot) {
    IncomingThreat threat;
    const Vec3 botCenter = bot.centerPos();

    for (const Projectile& p : gs.projectiles) {
        if (p.ownerId == bot.id) {
            continue;
        }
        const Fighter* owner = gs.getFighterById(p.ownerId);
        if (owner && !gs.areEnemies(bot, *owner)) {
            continue;
        }

        Vec3 toBot = botCenter - p.pos;
        float dist = length(toBot);
        float maxCheckDist = (p.type == WeaponType::Nova) ? 11.5f : 8.5f;
        if (dist > maxCheckDist || dist < 0.25f) {
            continue;
        }
        float speed = length(p.vel);
        if (speed < 1.0f) {
            continue;
        }
        Vec3 pDir = p.vel / speed;
        Vec3 toBotDir = toBot / dist;
        float approach = dot(pDir, toBotDir);
        if (approach < 0.72f) {
            continue;
        }

        float projAlong = dot(toBot, pDir);
        Vec3 closestPt = p.pos + pDir * projAlong;
        float missDist = length(botCenter - closestPt);

        float dangerRadius = 1.45f;
        if (p.type == WeaponType::Rocket) {
            dangerRadius = 2.55f;
        } else if (p.type == WeaponType::Grenade) {
            dangerRadius = 2.75f;
        } else if (p.type == WeaponType::Nova) {
            dangerRadius = 4.8f;
        } else if (p.type == WeaponType::Flak) {
            dangerRadius = 1.80f;
        } else if (p.type == WeaponType::Plasma) {
            dangerRadius = 1.65f;
        }

        if (missDist > dangerRadius) {
            continue;
        }

        bool isHeavy = (p.type == WeaponType::Rocket ||
                        p.type == WeaponType::Grenade ||
                        p.type == WeaponType::Nova);
        bool isRefl = isHeavy || (p.type == WeaponType::Plasma);

        bool better = !threat.detected ||
                      (isHeavy && !threat.highPriority) ||
                      (isHeavy == threat.highPriority && dist < threat.dist);
        if (better) {
            threat.detected = true;
            threat.highPriority = isHeavy;
            threat.reflectable = isRefl;
            threat.dist = dist;
            threat.projPos = p.pos;
            threat.projDir = pDir;
        }
    }
    return threat;
}

// ============================================================================
// 5-Map Hazard & Void Safety (Foundry/NeonDockyard Hazards + Skyline Void)
// ============================================================================

Vec3 avoidHazardsAndVoid(const ArenaMap& map,
                         const Fighter& bot,
                         Vec3 wishDir,
                         float& strafeDir,
                         bool onSpecialLink) {
    if (lengthXZ(wishDir) < 1e-4f) {
        return wishDir;
    }
    wishDir = normalizeXZ(wishDir);

    // 1. Direct magma / hazard escape (Foundry magma, NeonDockyard hazard basin, etc.)
    if (isDangerMagma(map, bot.pos)) {
        // Steer straight toward the nearest safe nav node or radially outward from Foundry pit
        int safeNode = -1;
        float bestDist = 1e9f;
        for (int i = 0; i < static_cast<int>(map.navNodes.size()); ++i) {
            const Vec3& np = map.navNodes[static_cast<size_t>(i)].pos;
            if (!isDangerMagma(map, np)) {
                float d = length(np - bot.pos);
                if (d < bestDist) {
                    bestDist = d;
                    safeNode = i;
                }
            }
        }
        if (safeNode >= 0) {
            Vec3 toSafe = normalizeXZ(map.navNodes[static_cast<size_t>(safeNode)].pos - bot.pos);
            if (lengthXZ(toSafe) > 1e-4f) {
                return toSafe;
            }
        }
        Vec3 out = normalizeXZ({bot.pos.x, 0.0f, bot.pos.z});
        return (lengthXZ(out) < 1e-4f) ? Vec3{1.0f, 0.0f, 0.0f} : out;
    }

    // 2. Proactive hazard rim avoidance on Foundry, NeonDockyard, etc.
    if (!onSpecialLink) {
        Vec3 probeNear = bot.pos + wishDir * 1.45f;
        Vec3 probeFar = bot.pos + wishDir * 2.15f;
        if (isHazardProbeUnsafe(map, probeNear) || isHazardProbeUnsafe(map, probeFar)) {
            static const float tryAngles[7] = {
                0.75f, -0.75f, 1.45f, -1.45f, 2.20f, -2.20f, PI
            };
            bool foundSafe = false;
            for (float ang : tryAngles) {
                Vec3 cand = normalizeXZ(rotateXZ(wishDir, ang * strafeDir));
                if (!isHazardProbeUnsafe(map, bot.pos + cand * 1.45f) &&
                    !isHazardProbeUnsafe(map, bot.pos + cand * 2.15f)) {
                    wishDir = cand;
                    foundSafe = true;
                    break;
                }
            }
            if (!foundSafe) {
                Vec3 out = normalizeXZ({bot.pos.x, 0.0f, bot.pos.z});
                if (lengthXZ(out) < 1e-4f) {
                    out = {1.0f, 0.0f, 0.0f};
                }
                Vec3 tangent = {-out.z * strafeDir, 0.0f, out.x * strafeDir};
                wishDir = normalizeXZ(out * 0.75f + tangent * 0.65f);
            }
            strafeDir = -strafeDir;
        }
    }

    // 3. Skyline Citadel & Twin Bastions [CTF] open-void bridge & platform edge protection
    if (isOpenVoidMap(map) && !onSpecialLink) {
        if (bot.onGround) {
            Vec3 probeNear = bot.pos + wishDir * 1.25f;
            Vec3 probeFar = bot.pos + wishDir * 2.15f;
            if (!hasFloorUnder(map, probeNear) || !hasFloorUnder(map, probeFar)) {
                static const float tryAngles[7] = {
                    0.70f, -0.70f, 1.35f, -1.35f, 2.15f, -2.15f, PI
                };
                bool foundSafe = false;
                for (float ang : tryAngles) {
                    Vec3 cand = normalizeXZ(rotateXZ(wishDir, ang * strafeDir));
                    if (hasFloorUnder(map, bot.pos + cand * 1.30f) &&
                        hasFloorUnder(map, bot.pos + cand * 2.15f)) {
                        wishDir = cand;
                        foundSafe = true;
                        break;
                    }
                }
                if (!foundSafe) {
                    int nearIdx = findNearestNavNode(map, bot.pos);
                    if (nearIdx >= 0 && nearIdx < static_cast<int>(map.navNodes.size())) {
                        Vec3 toNode = normalizeXZ(map.navNodes[static_cast<size_t>(nearIdx)].pos - bot.pos);
                        wishDir = (lengthXZ(toNode) > 1e-3f) ? toNode : Vec3{0.0f, 0.0f, 0.0f};
                    } else {
                        wishDir = {0.0f, 0.0f, 0.0f};
                    }
                }
                strafeDir = -strafeDir;
            }
        } else if (bot.vel.y <= 1.8f && !hasFloorUnder(map, bot.pos) &&
                   !hasFloorUnder(map, bot.pos + wishDir * 1.8f)) {
            // Airborne over void: air-steer back toward nearest safe bridge/deck nav node!
            int nearIdx = findNearestNavNode(map, bot.pos);
            if (nearIdx >= 0 && nearIdx < static_cast<int>(map.navNodes.size())) {
                Vec3 toNode = normalizeXZ(map.navNodes[static_cast<size_t>(nearIdx)].pos - bot.pos);
                if (lengthXZ(toNode) > 1e-3f) {
                    wishDir = toNode;
                }
            }
        }
    }

    return wishDir;
}

} // namespace

// ============================================================================
// Public API
// ============================================================================

void resetBotBrain(BotBrain& brain) {
    brain.currentGoalNode = -1;
    brain.path.clear();
    brain.pathIndex = 0;
    brain.repathTimer = 0.0f;
    brain.strafeDir = 1.0f;
    brain.strafeSwitchTimer = 1.1f;
    brain.reactionTimer = 0.25f;
    brain.quipCooldown = 6.0f;
    brain.stuckTimer = 0.0f;
    brain.lastCheckPos = {0.0f, 0.0f, 0.0f};
    brain.targetFighterId = 0;
    brain.lastSeenTargetPos = {0.0f, 0.0f, 0.0f};
    brain.timeSinceSawTarget = 99.0f;
    brain.aimYaw = 0.0f;
    brain.aimPitch = 0.0f;
    brain.bhopTimer = 0.35f;
    brain.currentStateLabel = "PATROL";
}

PlayerInput updateBotAI(GameState& gs, int botIndex, float dt) {
    PlayerInput input;
    if (botIndex < 0 ||
        botIndex >= static_cast<int>(gs.bots.size()) ||
        botIndex >= static_cast<int>(gs.botBrains.size())) {
        return input;
    }

    const Fighter& bot = gs.bots[static_cast<size_t>(botIndex)];

    // CRITICAL V6: Never pilot spectators or remote human players! Only control active AI bots.
    if (bot.isSpectator || bot.isRemoteHuman || !bot.isBot) {
        return input;
    }

    dt = clampf(dt, 0.0001f, 0.1f);

    BotBrain& brain = gs.botBrains[static_cast<size_t>(botIndex)];
    const ArenaMap& map = gs.map;

    // Dead bot waits cleanly for respawn
    if (!bot.alive) {
        brain.path.clear();
        brain.pathIndex = 0;
        brain.currentGoalNode = -1;
        brain.stuckTimer = 0.0f;
        brain.repathTimer = 0.0f;
        brain.aimYaw = bot.yaw;
        brain.aimPitch = bot.pitch;
        brain.currentStateLabel = "RESPAWN";
        return input;
    }

    const DifficultyProfile cfg = getProfile(gs.difficulty);
    const ArchetypeProfile arch = getArchetypeProfile(bot.archetype);
    const bool isInstagib = isInstagibActive(gs);
    const bool isInstagibCtf = (gs.battleMode == BattleMode::InstagibCTF);
    const bool isGunGame = (gs.battleMode == BattleMode::GunGame);
    const bool isLMS = (gs.battleMode == BattleMode::LastManStanding);
    const bool lmsFinalLife = isLMS && (bot.livesLeft <= 1);
    const bool isCrucible = (map.id == MapId::CrucibleDuel);
    const bool isSolarCanyon = isLargeMap(map.id);   // large open maps share the long-range tuning
    const bool gunGameKatanaRush = isGunGame && (bot.gunGameTier >= WEAPON_COUNT - 1 || bot.weapon == WeaponType::Sword);
    const bool katanaRush = (bot.weapon == WeaponType::Sword) || gunGameKatanaRush;

    // Tick cooldown timers
    brain.repathTimer = std::max(0.0f, brain.repathTimer - dt);
    brain.strafeSwitchTimer = std::max(0.0f, brain.strafeSwitchTimer - dt);
    brain.quipCooldown = std::max(0.0f, brain.quipCooldown - dt);
    brain.bhopTimer = std::max(0.0f, brain.bhopTimer - dt);

    // ========================================================================
    // 1. Multi-Bot Perception & Target Selection (All 8 Battle Modes!)
    // ========================================================================
    const CtfContext ctf = buildCtfContext(gs, bot);
    const int prevTargetId = brain.targetFighterId;
    TargetEval targetEval = selectBestTarget(gs, bot, brain, ctf);
    const Fighter* target = targetEval.fighter;
    const bool hasLOS = targetEval.hasLOS;
    const float distToTarget = targetEval.dist;
    const float horizDistToTarget = targetEval.horizDist;

    if (target) {
        if (target->id != prevTargetId) {
            brain.targetFighterId = target->id;
            brain.lastSeenTargetPos = target->pos;
            brain.timeSinceSawTarget = hasLOS ? 0.0f : 3.2f;
            if (hasLOS) {
                float reactScale = isInstagibCtf ? 0.36f : (isInstagib ? 0.42f : 0.55f);
                brain.reactionTimer = std::max(brain.reactionTimer, cfg.reactionTime * reactScale);
            }
        }

        if (hasLOS) {
            brain.lastSeenTargetPos = target->pos;
            brain.timeSinceSawTarget = 0.0f;
            brain.reactionTimer = std::max(0.0f, brain.reactionTimer - dt);

            // Contextual personality quips + distinct voice barks (globally rate-limited)
            if (gunGameKatanaRush && distToTarget < 14.0f && gs.rand01() < dt * 0.48f) {
                tryPushQuip(gs, bot, brain,
                            (bot.archetype == BotArchetype::SpeedDemon) ? "BLADE FINISH!" :
                            (bot.archetype == BotArchetype::Berserker) ? "FEEL THE KATANA!" :
                            "FINAL TIER — EN GARDE!");
            } else if (ctf.active && ctf.carryingEnemyFlag && gs.rand01() < dt * 0.42f) {
                tryPushQuip(gs, bot, brain,
                            (bot.archetype == BotArchetype::SpeedDemon) ? "CATCH ME!" :
                            (bot.archetype == BotArchetype::Berserker) ? "GET OUT OF MY WAY!" :
                            "BRINGING IT HOME!");
            } else if (ctf.active && ctf.ownFlagStolen && target->id == ctf.ownFlag->carrierId &&
                       gs.rand01() < dt * 0.45f) {
                tryPushQuip(gs, bot, brain,
                            (bot.archetype == BotArchetype::Sniper) ? "TARGET ACQUIRED." :
                            (bot.archetype == BotArchetype::Berserker) ? "DROP THAT FLAG!" :
                            "NOT ON MY WATCH!");
            } else if (target->quadTimer > 0.0f && gs.rand01() < dt * 0.35f) {
                tryPushQuip(gs, bot, brain,
                            (bot.archetype == BotArchetype::Sniper) ? "TOO EXPOSED." :
                            (bot.archetype == BotArchetype::Juggernaut) ? "CRUSHING THEM." :
                            "QUAD WON'T SAVE YOU.");
            } else if (bot.quadTimer > 0.0f && gs.rand01() < dt * 0.38f) {
                tryPushQuip(gs, bot, brain,
                            (bot.archetype == BotArchetype::Berserker) ? "NO ESCAPE!" :
                            (bot.archetype == BotArchetype::Juggernaut) ? "OBLITERATED." :
                            (bot.archetype == BotArchetype::SpeedDemon) ? "LIGHTNING FAST!" :
                            "NOWHERE TO RUN.");
            } else if (bot.weapon == WeaponType::Nova && bot.fireCooldown <= 0.0f &&
                       targetEval.enemiesNearTarget >= 2 && gs.rand01() < dt * 0.65f) {
                tryPushQuip(gs, bot, brain,
                            (bot.archetype == BotArchetype::Juggernaut) ? "OBLITERATED." :
                            "SINGULARITY INBOUND.");
            } else if (bot.archetype == BotArchetype::Sniper &&
                       (bot.weapon == WeaponType::Railgun || bot.weapon == WeaponType::IonLance ||
                        bot.weapon == WeaponType::DesertEagle) &&
                       distToTarget > 18.0f && gs.rand01() < dt * 0.24f) {
                tryPushQuip(gs, bot, brain, pickPersonalityDuelQuip(gs, bot.archetype));
            } else if (bot.hurtFlashTimer > 0.1f && distToTarget < 20.0f && gs.rand01() < dt * 0.42f) {
                tryPushQuip(gs, bot, brain, pickPersonalityDuelQuip(gs, bot.archetype));
            }
        } else {
            brain.timeSinceSawTarget += dt;
            if (brain.timeSinceSawTarget > 0.65f) {
                brain.reactionTimer = isInstagib ? (cfg.reactionTime * (isInstagibCtf ? 0.68f : 0.78f)) : cfg.reactionTime;
            }
        }
    } else {
        brain.targetFighterId = -1;
        brain.timeSinceSawTarget += dt;
        brain.reactionTimer = cfg.reactionTime;
    }

    // ========================================================================
    // 2. Stuck Detection & Recovery (every 0.65s)
    // ========================================================================
    int avoidNode = -1;
    bool recoveringStuck = false;
    brain.stuckTimer += dt;
    if (brain.stuckTimer >= 0.65f) {
        float moved = length(bot.pos - brain.lastCheckPos);
        if (moved < 0.45f) {
            recoveringStuck = true;
            brain.strafeDir = -brain.strafeDir;
            brain.strafeSwitchTimer = gs.randRange(cfg.strafeMinTime, cfg.strafeMaxTime) * arch.strafeCadenceMult;
            input.jumpPressed = true;
            input.jumpHeld = true;
            brain.repathTimer = 0.0f;

            if (brain.pathIndex >= 0 && brain.pathIndex < static_cast<int>(brain.path.size())) {
                avoidNode = brain.path[static_cast<size_t>(brain.pathIndex)];
            }
            brain.path.clear();
            brain.pathIndex = 0;
        }
        brain.lastCheckPos = bot.pos;
        brain.stuckTimer = 0.0f;
    }

    // ========================================================================
    // 3. Tactical Goal Selection & A* Pathfinding
    // ========================================================================
    TacticalGoal goal = selectTacticalGoal(gs, bot, brain, targetEval, ctf, cfg, arch);
    brain.currentStateLabel = goal.label;

    const bool needRepath = (brain.repathTimer <= 0.0f) ||
                            (goal.nodeIdx != brain.currentGoalNode) ||
                            brain.path.empty() ||
                            (brain.pathIndex >= static_cast<int>(brain.path.size()));

    if (needRepath && !map.navNodes.empty()) {
        int startNode = findNearestNavNode(map, bot.pos);
        int chosenGoal = goal.nodeIdx;

        if (recoveringStuck && startNode >= 0 && startNode < static_cast<int>(map.navNodes.size())) {
            const auto& links = map.navNodes[static_cast<size_t>(startNode)].links;
            std::vector<int> candidates;
            for (const NavLink& l : links) {
                if (l.target != avoidNode && l.target >= 0 &&
                    l.target < static_cast<int>(map.navNodes.size()) &&
                    !isDangerMagma(map, map.navNodes[static_cast<size_t>(l.target)].pos)) {
                    candidates.push_back(l.target);
                }
            }
            if (!candidates.empty()) {
                int pick = static_cast<int>(gs.rand01() * static_cast<float>(candidates.size())) %
                           static_cast<int>(candidates.size());
                chosenGoal = candidates[static_cast<size_t>(pick)];
            }
        }

        brain.currentGoalNode = chosenGoal;
        brain.path = findPathAStar(map, startNode, chosenGoal, avoidNode);
        brain.pathIndex = 0;

        if (brain.path.size() > 1) {
            const Vec3& n0 = map.navNodes[static_cast<size_t>(brain.path[0])].pos;
            if (lengthXZ(bot.pos - n0) < 2.0f && std::fabs(bot.pos.y - n0.y) < 1.8f) {
                brain.pathIndex = 1;
            }
        }
        brain.repathTimer = recoveringStuck ? 0.50f : (isCrucible ? 0.52f : 0.72f);
    }

    // ========================================================================
    // 4. Waypoint Traversal (Stairs, Jump Pads, Teleporters, Jump Links)
    // ========================================================================
    Vec3 navMoveDir = {0.0f, 0.0f, 0.0f};
    Vec3 navLookPoint = bot.pos + forwardFlat(bot.yaw) * 6.0f;
    bool onSpecialLink = false;

    if (!map.navNodes.empty() && !brain.path.empty() &&
        brain.pathIndex < static_cast<int>(brain.path.size())) {

        while (brain.pathIndex < static_cast<int>(brain.path.size())) {
            int currIdx = brain.path[static_cast<size_t>(brain.pathIndex)];
            const Vec3& currPos = map.navNodes[static_cast<size_t>(currIdx)].pos;
            float dXZ = lengthXZ(bot.pos - currPos);
            float dY = std::fabs(bot.pos.y - currPos.y);

            if (dXZ < 1.65f && dY < 1.85f) {
                ++brain.pathIndex;
            } else {
                break;
            }
        }

        if (brain.pathIndex < static_cast<int>(brain.path.size())) {
            int currIdx = brain.path[static_cast<size_t>(brain.pathIndex)];
            int prevIdx = (brain.pathIndex > 0) ? brain.path[static_cast<size_t>(brain.pathIndex - 1)] : -1;
            const Vec3& currPos = map.navNodes[static_cast<size_t>(currIdx)].pos;
            const NavLink* link = (prevIdx >= 0) ? findNavLink(map, prevIdx, currIdx) : nullptr;

            Vec3 steerTarget = currPos;

            if (link && link->viaTeleporter) {
                onSpecialLink = true;
                const Vec3& prevPos = map.navNodes[static_cast<size_t>(prevIdx)].pos;
                const Teleporter* tp = findBestTeleporterForLink(map, prevPos, currPos);
                if (tp) {
                    if (length(bot.pos - tp->entryPos) < length(bot.pos - tp->exitPos)) {
                        steerTarget = tp->entryPos;
                    } else {
                        steerTarget = currPos;
                    }
                }
            } else if (link && link->viaJumpPad) {
                onSpecialLink = true;
                const Vec3& prevPos = map.navNodes[static_cast<size_t>(prevIdx)].pos;
                const JumpPad* jp = findBestJumpPadForLink(map, prevPos, currPos);
                if (jp && bot.onGround && bot.jumpPadCooldown <= 0.0f &&
                    (bot.pos.y < currPos.y - 0.9f ||
                     lengthXZ(currPos - bot.pos) > (isSolarCanyon ? 6.2f : 7.5f) ||
                     isOpenVoidMap(map) || isSolarCanyon)) {
                    steerTarget = jp->pos;
                } else {
                    steerTarget = currPos;
                }
            } else if (link && link->requiresJump) {
                onSpecialLink = true;
                float dXZ = lengthXZ(currPos - bot.pos);
                if (bot.onGround && (dXZ < 6.0f || currPos.y > bot.pos.y + 0.45f)) {
                    input.jumpPressed = true;
                    input.jumpHeld = true;
                }
            }

            // Steer directly onto pickup or CTF flag/capture pad when on the final node
            if ((goal.isPickup || goal.isFlagObjective) &&
                brain.pathIndex == static_cast<int>(brain.path.size()) - 1 &&
                lengthXZ(bot.pos - goal.worldPos) < 6.5f &&
                std::fabs(bot.pos.y - goal.worldPos.y) < 2.2f) {
                steerTarget = goal.worldPos;
            }

            navMoveDir = normalizeXZ(steerTarget - bot.pos);
            navLookPoint = steerTarget + Vec3{0.0f, FIGHTER_EYE_H * 0.85f, 0.0f};
        } else if (goal.isPickup || goal.isFlagObjective) {
            navMoveDir = normalizeXZ(goal.worldPos - bot.pos);
            navLookPoint = goal.worldPos + Vec3{0.0f, 1.0f, 0.0f};
        }
    } else {
        navMoveDir = normalizeXZ(goal.worldPos - bot.pos);
        navLookPoint = goal.worldPos + Vec3{0.0f, 1.0f, 0.0f};
    }

    // ========================================================================
    // 5. Full 12-Weapon Smart Selection (Owned + Ammo > 0 + GunGame + Instagib)
    // ========================================================================
    WeaponType desiredWeapon = bot.weapon;
    if (isGunGame) {
        WeaponType ggWep = gunGameWeaponFor(bot);
        if (canUseWeapon(bot, ggWep)) {
            desiredWeapon = ggWep;
        }
    } else if (isInstagib && canUseWeapon(bot, WeaponType::Railgun)) {
        desiredWeapon = WeaponType::Railgun;
    } else if (target && (hasLOS || brain.timeSinceSawTarget < 3.0f)) {
        float effectiveDist = hasLOS ? distToTarget : length(brain.lastSeenTargetPos - bot.pos);
        desiredWeapon = chooseBestWeapon(gs, bot, target, effectiveDist, hasLOS, targetEval.enemiesNearTarget);
    } else if (!canUseWeapon(bot, bot.weapon)) {
        desiredWeapon = chooseBestWeapon(gs, bot, nullptr, 12.0f, false, 0);
    }

    if (desiredWeapon != bot.weapon && canUseWeapon(bot, desiredWeapon)) {
        input.weaponSelect = static_cast<int>(desiredWeapon);
    }

    // ========================================================================
    // 6. Combat Movement (Archetype-Tuned Circle-Strafe, Katana Rush & Range Control)
    // ========================================================================
    if (brain.strafeSwitchTimer <= 0.0f) {
        brain.strafeDir = -brain.strafeDir;
        brain.strafeSwitchTimer = gs.randRange(cfg.strafeMinTime, cfg.strafeMaxTime) * arch.strafeCadenceMult;
    }

    Vec3 wishWorldDir = navMoveDir;

    if (hasLOS && target && !onSpecialLink) {
        Vec3 toTargetXZ = normalizeXZ(target->pos - bot.pos);
        Vec3 perpXZ = {-toTargetXZ.z, 0.0f, toTargetXZ.x};
        Vec3 strafeProbeDir = perpXZ * brain.strafeDir;

        auto strafeDirectionSafe = [&](const Vec3& dir) -> bool {
            if (raycastMap(map, bot.centerPos(), dir, 1.85f).hit) {
                return false;
            }
            if (isHazardProbeUnsafe(map, bot.pos + dir * 2.0f)) {
                return false;
            }
            if (isOpenVoidMap(map)) {
                if (!hasFloorUnder(map, bot.pos + dir * 1.45f) ||
                    !hasFloorUnder(map, bot.pos + dir * 2.35f)) {
                    return false;
                }
            }
            return true;
        };

        bool strafeSafe = strafeDirectionSafe(strafeProbeDir);
        if (!strafeSafe) {
            Vec3 flipped = perpXZ * (-brain.strafeDir);
            if (strafeDirectionSafe(flipped)) {
                brain.strafeDir = -brain.strafeDir;
                strafeProbeDir = flipped;
                brain.strafeSwitchTimer = gs.randRange(cfg.strafeMinTime, cfg.strafeMaxTime) * arch.strafeCadenceMult;
                strafeSafe = true;
            } else {
                strafeProbeDir = {0.0f, 0.0f, 0.0f};
            }
        }

        if ((goal.isUrgentItem || goal.isWeaponHunt) && !gunGameKatanaRush) {
            // Keep moving swiftly toward Quad / Mega / Weapon / Active while weaving safely
            wishWorldDir = normalizeXZ(navMoveDir * 0.84f + strafeProbeDir * 0.36f);
        } else {
            // Ideal engagement distance across all 12 weapons, tuned by archetype & map!
            float idealDist = 12.5f;
            switch (bot.weapon) {
                case WeaponType::Sword:       idealDist = 1.4f;  break;
                case WeaponType::Shotgun:     idealDist = 5.0f;  break;
                case WeaponType::Flak:        idealDist = 8.0f;  break;
                case WeaponType::PulseRifle:  idealDist = 10.5f; break;
                case WeaponType::Plasma:      idealDist = 11.0f; break;
                case WeaponType::Lightning:   idealDist = 11.5f; break;
                case WeaponType::Grenade:     idealDist = 12.5f; break;
                case WeaponType::Rocket:      idealDist = 13.5f; break;
                case WeaponType::Nova:        idealDist = 15.0f; break;
                case WeaponType::DesertEagle: idealDist = isSolarCanyon ? 23.0f : 18.0f; break;
                case WeaponType::IonLance:    idealDist = isSolarCanyon ? 25.0f : 19.5f; break;
                case WeaponType::Railgun:     idealDist = isSolarCanyon ? 28.0f : 22.0f; break;
                default: break;
            }

            if (katanaRush) {
                // Never clamp Rift Katana range up to Sniper/Tactician minimum combat distance!
                idealDist = 1.4f;
            } else {
                float maxCap = isCrucible ? std::min(arch.maxCombatDist, 18.0f)
                                          : (isSolarCanyon ? (arch.maxCombatDist * 1.25f) : arch.maxCombatDist);
                idealDist = clampf(idealDist * arch.idealDistScale, arch.minCombatDist, maxCap);
            }

            if (bot.quadTimer > 0.0f && bot.archetype != BotArchetype::Sniper && !katanaRush) {
                idealDist = std::min(idealDist, 9.0f);
            }
            if (isInstagib && !katanaRush) {
                idealDist = std::max(idealDist, isSolarCanyon ? 22.0f : 16.0f);
            }

            float radial = 0.0f;
            if (katanaRush) {
                // Rift Katana / GunGame Tier 11: relentlessly charge into slash/lunge range!
                radial = (horizDistToTarget > 1.8f) ? 0.96f : 0.35f;
            } else if (arch.backOffWhenRushed && horizDistToTarget < 16.5f) {
                // NYX-77 Sniper actively backs off when rushed!
                radial = -0.82f;
            } else if (bot.archetype == BotArchetype::Berserker && horizDistToTarget > 6.5f) {
                // KRAKEN-02 Berserker relentlessly closes distance!
                radial = 0.85f;
            } else if (horizDistToTarget > idealDist + 2.4f) {
                radial = arch.holdChokePoints ? 0.42f : 0.65f;
            } else if (horizDistToTarget < idealDist - 2.1f) {
                radial = -0.60f;
            }

            // Never backpedal off Skyline/TwinBastions void or into Foundry/NeonDockyard hazard!
            if (radial < 0.0f) {
                Vec3 backDir = -toTargetXZ;
                bool backUnsafe = isHazardProbeUnsafe(map, bot.pos + backDir * 2.0f) ||
                                  (isOpenVoidMap(map) && (!hasFloorUnder(map, bot.pos + backDir * 1.45f) ||
                                                          !hasFloorUnder(map, bot.pos + backDir * 2.30f)));
                if (backUnsafe) {
                    radial = 0.0f;
                }
            }

            // Never step forward off Skyline/TwinBastions void or into hazard while dueling
            if (radial > 0.0f) {
                bool fwdUnsafe = isHazardProbeUnsafe(map, bot.pos + toTargetXZ * 2.0f) ||
                                 (isOpenVoidMap(map) && (!hasFloorUnder(map, bot.pos + toTargetXZ * 1.6f) ||
                                                         !hasFloorUnder(map, bot.pos + toTargetXZ * 2.4f)));
                if (fwdUnsafe) {
                    radial = 0.0f;
                }
            }

            float strafeWeight = katanaRush ? 0.36f :
                                 ((bot.archetype == BotArchetype::SpeedDemon) ? 1.15f :
                                  (arch.holdChokePoints ? 0.65f : 0.92f));
            Vec3 duelDir = normalizeXZ(toTargetXZ * radial + strafeProbeDir * strafeWeight);
            if (lengthXZ(duelDir) < 1e-3f) {
                duelDir = navMoveDir;
            }

            // Sniper climbs aggressively to high-ground vantage even while exchanging fire
            if (!katanaRush && !goal.isPickup &&
                (goal.worldPos.y > bot.pos.y + 1.5f ||
                 (bot.archetype == BotArchetype::Sniper && goal.label == "VANTAGE"))) {
                wishWorldDir = normalizeXZ(duelDir * 0.45f + navMoveDir * 0.68f);
            } else {
                wishWorldDir = duelDir;
            }
        }
    }

    // Apply 9-map hazard & Skyline / Twin Bastions void safety
    wishWorldDir = avoidHazardsAndVoid(map, bot, wishWorldDir, brain.strafeDir, onSpecialLink);

    // ========================================================================
    // 7. Abilities: [SHIFT] Phase Dash, [E] All 6 Active Pickups, [CTRL] Power-Slides, Wall-Kicks
    // ========================================================================
    IncomingThreat threat = detectIncomingThreat(gs, bot);
    const float effDashRate = cfg.dashRate * arch.dashMult;
    const float effSlideRate = cfg.slideRate * arch.slideMult;
    const bool canTriggerActive = (bot.heldActive != ActiveAbilityType::None &&
                                   bot.activeCharges > 0 &&
                                   bot.activeUseCooldown <= 0.0f);

    // Grapple Hook aim-alignment state (resolved cleanly after Section 8 updates aimYaw/aimPitch!)
    bool wantGrapple = false;
    bool grappleIsEmergency = false;
    Vec3 grappleAnchor = {0.0f, 0.0f, 0.0f};
    const char* grappleQuip = nullptr;

    // 7A. Emergency Lava / Skyline & Twin Bastions Void Escape (Phase Dash, DoubleJump, or Grapple!)
    if (isDangerMagma(map, bot.pos)) {
        input.jumpPressed = true;
        input.jumpHeld = true;
        if (bot.blinkCooldown <= 0.0f) {
            input.blinkPressed = true;
        } else if (canTriggerActive && !bot.onGround && bot.heldActive == ActiveAbilityType::DoubleJump) {
            input.activePressed = true;
        }
    } else if (isOpenVoidMap(map) && !bot.onGround && bot.vel.y < -3.2f && !hasFloorUnder(map, bot.pos)) {
        int rescueNode = findNearestNavNode(map, bot.pos);
        if (rescueNode >= 0 && rescueNode < static_cast<int>(map.navNodes.size())) {
            const Vec3& deckPos = map.navNodes[static_cast<size_t>(rescueNode)].pos;
            Vec3 toDeck = normalizeXZ(deckPos - bot.pos);
            if (lengthXZ(toDeck) > 0.1f) {
                wishWorldDir = toDeck;
            }
            if (bot.blinkCooldown <= 0.0f && lengthXZ(toDeck) > 0.1f) {
                input.blinkPressed = true;
            } else if (canTriggerActive && bot.heldActive == ActiveAbilityType::DoubleJump) {
                input.activePressed = true;
            } else if (canTriggerActive && !bot.grappleActive && bot.heldActive == ActiveAbilityType::Grapple) {
                Vec3 probeDir = normalize(deckPos - bot.eyePos());
                RayHit rh = raycastMap(map, bot.eyePos(), probeDir, GRAPPLE_MAX_RANGE - 1.0f);
                if (rh.hit && rh.dist >= 3.0f && rh.dist <= GRAPPLE_MAX_RANGE - 1.0f) {
                    wantGrapple = true;
                    grappleIsEmergency = true;
                    grappleAnchor = rh.point;
                    grappleQuip = "NICE TRY!";
                }
            }
        }
    }

    // 7B. Limited-Use [E] Active Pickup Usage (Repulsor, GravSlam, ChronoField, AegisShield, Grapple, DoubleJump)
    if (canTriggerActive && !input.activePressed) {
        switch (bot.heldActive) {
            case ActiveAbilityType::Repulsor:
                if (threat.detected && threat.reflectable && threat.dist <= 7.0f) {
                    Vec3 botFwd = forwardDir(bot.yaw, bot.pitch);
                    Vec3 toProj = normalize(threat.projPos - bot.centerPos());
                    if (dot(botFwd, toProj) > 0.28f && gs.rand01() < cfg.activeRate * dt * 1.45f) {
                        input.activePressed = true;
                        tryPushQuip(gs, bot, brain,
                                    (bot.archetype == BotArchetype::SpeedDemon) ? "TOO SLOW!" :
                                    "RETURN TO SENDER.");
                    }
                }
                break;

            case ActiveAbilityType::GravSlam:
                if (target && !bot.onGround && !bot.isSlamming &&
                    bot.pos.y > target->pos.y + 2.0f && horizDistToTarget < 6.0f &&
                    isGroundSafeAt(map, target->pos) &&
                    gs.rand01() < cfg.activeRate * dt * 1.25f) {
                    input.activePressed = true;
                    tryPushQuip(gs, bot, brain,
                                (bot.archetype == BotArchetype::Berserker) ? "GET CRUSHED!" :
                                "IMPACT INCOMING.");
                }
                break;

            case ActiveAbilityType::ChronoField:
                if (hasLOS && target && distToTarget < 13.0f &&
                    ((bot.health < (lmsFinalLife ? 100 : 85) && bot.health > 12) ||
                     (ctf.active && ctf.carryingEnemyFlag))) {
                    bool ownDomeActive = false;
                    for (const ChronoDome& d : gs.chronoDomes) {
                        if (d.ownerId == bot.id && length(d.pos - bot.pos) < d.radius * 0.85f) {
                            ownDomeActive = true;
                            break;
                        }
                    }
                    float chronoBias = (bot.archetype == BotArchetype::Tactician ||
                                        bot.archetype == BotArchetype::Juggernaut ||
                                        lmsFinalLife ||
                                        (ctf.active && ctf.carryingEnemyFlag)) ? 0.65f : 0.38f;
                    if (!ownDomeActive && gs.rand01() < cfg.activeRate * chronoBias * dt) {
                        input.activePressed = true;
                        tryPushQuip(gs, bot, brain,
                                    (bot.archetype == BotArchetype::Tactician) ? "CALCULATED." :
                                    "CHRONO DOME DEPLOYED.");
                    }
                }
                break;

            case ActiveAbilityType::AegisShield:
                if (bot.shieldTimer <= 0.0f &&
                    ((hasLOS && target && distToTarget < 24.0f && bot.health < (lmsFinalLife ? 105 : 90)) ||
                     (bot.hurtFlashTimer > 0.08f && bot.health < (lmsFinalLife ? 115 : 95)) ||
                     (ctf.active && ctf.carryingEnemyFlag && (bot.hurtFlashTimer > 0.05f || (hasLOS && target && distToTarget < 24.0f))) ||
                     (hasLOS && target && distToTarget < 15.0f && bot.archetype == BotArchetype::Juggernaut))) {
                    float shieldBias = lmsFinalLife ? 0.95f :
                                       ((bot.archetype == BotArchetype::Juggernaut ||
                                         bot.archetype == BotArchetype::Berserker ||
                                         (ctf.active && ctf.carryingEnemyFlag)) ? 0.78f : 0.50f);
                    if (gs.rand01() < cfg.activeRate * shieldBias * dt) {
                        input.activePressed = true;
                        tryPushQuip(gs, bot, brain,
                                    (bot.archetype == BotArchetype::Juggernaut) ? "ARMOR ONLINE." :
                                    (bot.archetype == BotArchetype::Berserker) ? "NO ESCAPE!" :
                                    "SHIELD ONLINE.");
                    }
                }
                break;

            case ActiveAbilityType::DoubleJump:
                if (!bot.onGround && !bot.isSlamming && !bot.grappleActive && bot.timeOffGround > 0.10f) {
                    bool climbingLedge = (goal.worldPos.y > bot.pos.y + 1.15f) &&
                                         bot.vel.y < 3.6f && bot.vel.y > -6.5f;
                    bool escapingDanger = (threat.detected && threat.dist < 7.8f) ||
                                          (bot.hurtFlashTimer > 0.08f && bot.health < (lmsFinalLife ? 82 : 62)) ||
                                          (ctf.active && ctf.carryingEnemyFlag && (threat.detected || bot.hurtFlashTimer > 0.05f));
                    bool canyonBoost = isSolarCanyon && bot.vel.y < 1.8f && bot.vel.y > -5.5f &&
                                       (goal.worldPos.y > bot.pos.y + 0.8f ||
                                        bot.archetype == BotArchetype::SpeedDemon ||
                                        bot.archetype == BotArchetype::Sniper);
                    float djBias = 0.0f;
                    if (escapingDanger) {
                        djBias = 1.55f;
                    } else if (climbingLedge) {
                        djBias = isSolarCanyon ? 1.35f : 1.10f;
                    } else if (canyonBoost) {
                        djBias = 0.70f;
                    }
                    if (djBias > 0.0f && gs.rand01() < std::max(cfg.activeRate, 1.8f) * djBias * dt) {
                        input.activePressed = true;
                        if (escapingDanger && gs.rand01() < 0.35f) {
                            tryPushQuip(gs, bot, brain, "SKY HIGH!");
                        }
                    }
                }
                break;

            case ActiveAbilityType::Grapple:
                if (!bot.grappleActive && !wantGrapple) {
                    // 1) Chase a distant target (10m..30m with clear sightline) when rushing/closing!
                    bool wantChaseTarget = target && hasLOS &&
                                           distToTarget >= 10.0f && distToTarget <= 30.0f &&
                                           (katanaRush ||
                                            bot.archetype == BotArchetype::Berserker ||
                                            bot.archetype == BotArchetype::SpeedDemon ||
                                            bot.weapon == WeaponType::Shotgun ||
                                            bot.weapon == WeaponType::Flak ||
                                            bot.quadTimer > 0.0f ||
                                            (ctf.active && ctf.ownFlagStolen && target->id == ctf.ownFlag->carrierId)) &&
                                           isGroundSafeAt(map, target->pos);
                    if (wantChaseTarget) {
                        Vec3 chaseDir = normalize(target->centerPos() - bot.eyePos());
                        RayHit wallBehind = raycastMap(map, bot.eyePos(), chaseDir, GRAPPLE_MAX_RANGE - 1.5f);
                        if (wallBehind.hit && wallBehind.dist >= 9.0f && wallBehind.dist <= 34.0f) {
                            wantGrapple = true;
                            grappleAnchor = target->centerPos();
                            grappleQuip = katanaRush ? "GET OVER HERE!" : "LOCKING ON!";
                        }
                    }

                    // 2) Rush high ground / canyon cliffs / elevated vantage or objective!
                    if (!wantGrapple && !(hasLOS && target && distToTarget < 9.5f)) {
                        Vec3 goalDelta = goal.worldPos - bot.pos;
                        float goalDist = length(goalDelta);
                        float minClimbY = isSolarCanyon ? 1.8f : 2.3f;
                        bool highGroundRush = (goalDelta.y > minClimbY && goalDist >= 8.5f && goalDist <= 31.0f);
                        bool flagGrappleZip = ctf.active &&
                                              (ctf.carryingEnemyFlag || goal.label == "RETURN FLAG" || goal.label == "TAKE FLAG") &&
                                              goalDist >= 12.0f && goalDist <= 30.0f &&
                                              goalDelta.y >= -1.5f;
                        if (highGroundRush || flagGrappleZip) {
                            // Probe slightly below goal ledge lip first (hits cliff face/balcony rim cleanly!)
                            Vec3 probePt = goal.worldPos + Vec3{0.0f, highGroundRush ? -0.25f : 1.0f, 0.0f};
                            Vec3 probeDir = normalize(probePt - bot.eyePos());
                            RayHit cliffHit = raycastMap(map, bot.eyePos(), probeDir, 32.0f);
                            if (cliffHit.hit && cliffHit.dist >= 7.5f && cliffHit.dist <= 31.0f &&
                                cliffHit.point.y >= bot.pos.y + (highGroundRush ? 1.2f : -0.5f)) {
                                wantGrapple = true;
                                grappleAnchor = cliffHit.point;
                                grappleQuip = isSolarCanyon ? "TAKING HIGH GROUND!" : "ZIPPING UP!";
                            }
                        }
                    }
                }
                break;

            default:
                break;
        }
    }

    // 7C. Permanent [SHIFT] Phase Dash — Dodge Rockets/Grenades/Nova OR Close/Flank/Disengage/CTF/Katana Sprint
    if (!input.blinkPressed && !input.activePressed && !bot.grappleActive && bot.blinkCooldown <= 0.0f) {
        if (threat.detected && threat.highPriority && threat.dist < 8.5f &&
            gs.rand01() < effDashRate * dt) {
            Vec3 dodgeSide = normalizeXZ({-threat.projDir.z, 0.0f, threat.projDir.x}) * brain.strafeDir;
            dodgeSide = avoidHazardsAndVoid(map, bot, dodgeSide, brain.strafeDir, false);
            if (isDashPathSafe(map, bot, dodgeSide, 5.8f)) {
                wishWorldDir = dodgeSide;
                input.blinkPressed = true;
                tryPushQuip(gs, bot, brain,
                            (bot.archetype == BotArchetype::SpeedDemon) ? "CATCH ME!" :
                            (bot.archetype == BotArchetype::Tactician) ? "PREDICTABLE." :
                            "TOO SLOW!");
            }
        } else if (!onSpecialLink && lengthXZ(wishWorldDir) > 0.5f &&
                   isDashPathSafe(map, bot, wishWorldDir, 6.0f)) {
            const float goalDistXZ = lengthXZ(goal.worldPos - bot.pos);
            bool raceMajor = (goal.label == "QUAD!" || goal.label == "NOVA!") &&
                             goalDistXZ > 7.0f && goalDistXZ < 20.0f;
            bool ctfDashSprint = ctf.active &&
                                 (goal.label == "SCORE FLAG!" ||
                                  goal.label == "RETURN FLAG" ||
                                  goal.label == "INTERCEPT" ||
                                  (goal.label == "TAKE FLAG" && bot.archetype == BotArchetype::SpeedDemon)) &&
                                 goalDistXZ > 7.0f;

            // Rift Katana / GunGame Tier-11 / Berserker / SpeedDemon aggressive gap-close straight toward enemies!
            bool katanaGapClose = katanaRush && hasLOS && target &&
                                  horizDistToTarget > 4.0f && horizDistToTarget < 15.5f;
            bool aggressiveClose = hasLOS && target &&
                                   (arch.aggressiveDashPush ||
                                    bot.weapon == WeaponType::Shotgun ||
                                    bot.weapon == WeaponType::Flak ||
                                    bot.quadTimer > 0.0f) &&
                                   horizDistToTarget > 6.8f && horizDistToTarget < 16.5f;

            // SpeedDemon high-speed lateral flank dash!
            bool flankBurst = arch.flankDash && hasLOS && target && !katanaRush &&
                              horizDistToTarget > 5.0f && horizDistToTarget < 15.0f;

            // Sniper (or LMS final-life injured) emergency disengage dash when rushed inside 9m!
            bool sniperDisengage = !katanaRush && hasLOS && target && horizDistToTarget < 9.0f &&
                                   (arch.backOffWhenRushed || (lmsFinalLife && bot.health < 58));

            if (ctfDashSprint &&
                gs.rand01() < effDashRate * dt * (ctf.carryingEnemyFlag ? 0.56f : 0.36f)) {
                input.blinkPressed = true;
            } else if (katanaGapClose &&
                       gs.rand01() < std::max(effDashRate, 2.5f) * dt * (gunGameKatanaRush ? 0.55f : 0.38f)) {
                Vec3 rushDir = normalizeXZ(target->pos - bot.pos);
                if (isDashPathSafe(map, bot, rushDir, 6.0f)) {
                    wishWorldDir = rushDir;
                    input.blinkPressed = true;
                }
            } else if (raceMajor && gs.rand01() < effDashRate * dt * 0.35f) {
                input.blinkPressed = true;
            } else if (aggressiveClose &&
                       gs.rand01() < effDashRate * dt * (bot.archetype == BotArchetype::Berserker ? 0.32f : 0.16f)) {
                if (bot.archetype == BotArchetype::Berserker) {
                    Vec3 rushDir = normalizeXZ(target->pos - bot.pos);
                    if (isDashPathSafe(map, bot, rushDir, 6.0f)) {
                        wishWorldDir = rushDir;
                    }
                    tryPushQuip(gs, bot, brain, "GET CRUSHED!");
                }
                input.blinkPressed = true;
            } else if (flankBurst && gs.rand01() < effDashRate * dt * 0.22f) {
                input.blinkPressed = true;
                tryPushQuip(gs, bot, brain, "CATCH ME!");
            } else if (sniperDisengage && gs.rand01() < effDashRate * dt * 0.26f) {
                Vec3 away = normalizeXZ(bot.pos - target->pos);
                if (isDashPathSafe(map, bot, away, 5.8f)) {
                    wishWorldDir = away;
                    input.blinkPressed = true;
                }
            }
        }
    }

    // 7D. Power-Slides ([CTRL] crouchPressed / crouchHeld) — signature for Katana, Berserker, SpeedDemon & CTF!
    if (bot.isSliding) {
        Vec3 slideFwd = normalizeXZ(bot.slideDir);
        bool slidePathSafe = isGroundSafeAt(map, bot.pos + slideFwd * 1.4f) &&
                             isGroundSafeAt(map, bot.pos + slideFwd * 2.6f) &&
                             !raycastMap(map, bot.centerPos(), slideFwd, 2.2f).hit;
        if (slidePathSafe && bot.slideTimer > 0.12f) {
            input.crouchHeld = true;
        }
    } else if (!input.jumpPressed && !input.blinkPressed && !bot.grappleActive && bot.onGround && !onSpecialLink &&
               bot.slideCooldown <= 0.0f && lengthXZ(bot.vel) > 7.2f && lengthXZ(wishWorldDir) > 0.6f) {
        bool deckClear = !raycastMap(map, bot.centerPos(), wishWorldDir, 4.8f).hit &&
                         isGroundSafeAt(map, bot.pos + wishWorldDir * 1.5f) &&
                         isGroundSafeAt(map, bot.pos + wishWorldDir * 2.6f) &&
                         isGroundSafeAt(map, bot.pos + wishWorldDir * 4.6f);

        if (deckClear) {
            float goalDistXZ = lengthXZ(goal.worldPos - bot.pos);
            bool ctfSlideSprint = ctf.active &&
                                  (goal.label == "SCORE FLAG!" ||
                                   goal.label == "RETURN FLAG" ||
                                   goal.label == "TAKE FLAG" ||
                                   goal.label == "INTERCEPT") &&
                                  goalDistXZ > 5.5f &&
                                  std::fabs(goal.worldPos.y - bot.pos.y) < 1.6f;
            bool katanaSlidePush = katanaRush && hasLOS && target &&
                                   horizDistToTarget > 3.2f && horizDistToTarget < 13.5f &&
                                   dot(wishWorldDir, normalizeXZ(target->pos - bot.pos)) > 0.55f;
            bool rushingPickup = goal.isPickup &&
                                 (goal.isWeaponHunt || goal.isUrgentItem || goal.label == "MEGA-HP" ||
                                  goal.label == "MEGA-AP" || goal.label == "QUAD!") &&
                                 goalDistXZ > 5.0f && goalDistXZ < 24.0f &&
                                 std::fabs(goal.worldPos.y - bot.pos.y) < 1.5f;
            bool aggressiveSlidePush = hasLOS && target &&
                                       (bot.archetype == BotArchetype::Berserker ||
                                        bot.archetype == BotArchetype::SpeedDemon ||
                                        bot.weapon == WeaponType::Shotgun ||
                                        bot.weapon == WeaponType::Flak ||
                                        bot.quadTimer > 0.0f) &&
                                       horizDistToTarget > 5.8f && horizDistToTarget < 15.5f &&
                                       dot(wishWorldDir, normalizeXZ(target->pos - bot.pos)) > 0.45f;
            bool speedStrafeSlide = (bot.archetype == BotArchetype::SpeedDemon) && hasLOS && target &&
                                    horizDistToTarget > 5.5f && horizDistToTarget < 16.0f;
            bool deckLaneRush = (map.id == MapId::CryoLab || map.id == MapId::ReactorRiftCTF || isSolarCanyon) &&
                                !hasLOS && goalDistXZ > 8.0f;

            float slideMult = 0.0f;
            if (ctfSlideSprint) {
                slideMult = ctf.carryingEnemyFlag ? 1.50f : 1.15f;
            } else if (katanaSlidePush) {
                slideMult = gunGameKatanaRush ? 1.75f : 1.50f;
            } else if (aggressiveSlidePush && bot.archetype == BotArchetype::Berserker) {
                slideMult = 1.35f;
            } else if (rushingPickup) {
                slideMult = 1.00f;
            } else if (aggressiveSlidePush) {
                slideMult = 0.80f;
            } else if (speedStrafeSlide) {
                slideMult = 0.72f;
            } else if (deckLaneRush) {
                slideMult = 0.55f;
            }

            if (slideMult > 0.0f && gs.rand01() < std::max(effSlideRate, katanaSlidePush ? 0.9f : 0.0f) * slideMult * dt) {
                input.crouchPressed = true;
                input.crouchHeld = true;
            }
        }
    }

    // 7E. Bunnyhopping during pursuit/navigation, CTF sprints & combat (nonstop for SpeedDemon!)
    float effBhopChance = clampf(cfg.bhopChance * arch.bhopMult, 0.05f, 0.98f);
    if (ctf.active && (ctf.carryingEnemyFlag || goal.label == "RETURN FLAG" || goal.label == "INTERCEPT")) {
        effBhopChance = std::max(effBhopChance, isEasyDifficulty(gs.difficulty) ? 0.40f : 0.80f);
    }
    const bool bhopSafe = isGroundSafeAt(map, bot.pos + wishWorldDir * 2.5f) &&
                          (!isOpenVoidMap(map) || hasFloorUnder(map, bot.pos + wishWorldDir * 4.2f));
    if (!input.jumpPressed && !input.crouchPressed && !bot.isSliding &&
        bot.onGround && !onSpecialLink &&
        lengthXZ(bot.vel) > 4.6f && brain.bhopTimer <= 0.0f && bhopSafe) {
        if (gs.rand01() < effBhopChance) {
            input.jumpPressed = true;
            input.jumpHeld = true;
            if (bot.archetype == BotArchetype::SpeedDemon ||
                gs.difficulty == BotDifficulty::Nightmare ||
                (ctf.active && ctf.carryingEnemyFlag)) {
                brain.bhopTimer = 0.05f;
            } else {
                brain.bhopTimer = 0.22f;
            }
        } else {
            brain.bhopTimer = (bot.archetype == BotArchetype::SpeedDemon) ? 0.20f : 0.60f;
        }
    }

    // 7F. Wall-Kicks (chain jumpPressed when airborne near a wall on climbs, void saves, or escapes!)
    if (!input.jumpPressed && !bot.onGround && !bot.isSliding && !bot.isSlamming &&
        bot.timeOffGround > 0.12f && bot.wallKicksLeft > 0 && bot.wallKickCooldown <= 0.0f) {
        static const Vec3 kWallDirs[8] = {
            { 1.0f, 0.0f,  0.0f}, {-1.0f, 0.0f,  0.0f},
            { 0.0f, 0.0f,  1.0f}, { 0.0f, 0.0f, -1.0f},
            { 0.707f, 0.0f,  0.707f}, {-0.707f, 0.0f,  0.707f},
            { 0.707f, 0.0f, -0.707f}, {-0.707f, 0.0f, -0.707f}
        };
        bool foundWall = false;
        Vec3 bestWallNormal = {0.0f, 0.0f, 0.0f};
        float closestWallDist = 1e9f;
        for (const Vec3& wd : kWallDirs) {
            RayHit wh = raycastMap(map, bot.centerPos(), wd, 1.12f);
            if (wh.hit && std::fabs(wh.normal.y) < 0.35f && wh.dist < closestWallDist) {
                closestWallDist = wh.dist;
                bestWallNormal = wh.normal;
                foundWall = true;
            }
        }

        if (foundWall) {
            Vec3 kickBounceDir = normalizeXZ(bestWallNormal);
            bool bounceSafe = !isOpenVoidMap(map) ||
                              isGroundSafeAt(map, bot.pos + kickBounceDir * 2.2f) ||
                              hasFloorUnder(map, bot.pos + kickBounceDir * 3.0f);

            bool emergencyVoidWallSave = isOpenVoidMap(map) && !hasFloorUnder(map, bot.pos) && bot.vel.y < 1.2f;
            bool climbingToGoal = (goal.worldPos.y > bot.pos.y + 1.0f) && bot.vel.y < 4.2f && bounceSafe;
            bool agileEscapeOrRun = bounceSafe && bot.vel.y < 2.5f && bot.vel.y > -7.5f &&
                                    ((ctf.active && ctf.carryingEnemyFlag) ||
                                     threat.detected ||
                                     bot.hurtFlashTimer > 0.12f ||
                                     bot.archetype == BotArchetype::SpeedDemon ||
                                     bot.archetype == BotArchetype::Berserker);

            float wallKickProb = 0.0f;
            if (emergencyVoidWallSave) {
                wallKickProb = 1.0f;
            } else if (climbingToGoal) {
                wallKickProb = isEasyDifficulty(gs.difficulty) ? 0.35f : 0.72f;
            } else if (agileEscapeOrRun) {
                float diffMult = (gs.difficulty == BotDifficulty::Nightmare) ? 1.55f :
                                 (isEasyDifficulty(gs.difficulty) ? 0.45f : 1.0f);
                float archChance = (bot.archetype == BotArchetype::SpeedDemon) ? 2.4f :
                                   (bot.archetype == BotArchetype::Berserker ? 1.8f : 1.1f);
                wallKickProb = clampf(archChance * diffMult * dt, 0.0f, 0.45f);
            }

            if (wallKickProb > 0.0f && gs.rand01() < wallKickProb) {
                input.jumpPressed = true;
                input.jumpHeld = true;
            }
        }
    }

    // ========================================================================
    // 8. Predictive Aiming Across All 12 Weapons & Smooth View Slew (+ Grapple Aim)
    // ========================================================================
    Vec3 aimPoint = navLookPoint;
    bool aimingAtEnemy = false;
    bool firingSuppression = false;
    float extraPitchOffset = 0.0f;

    const bool lowGrav = (gs.mutatorMode == MutatorMode::LowGravity) ||
                         (gs.activeMutator == MutatorType::LowGravity);
    const float grav = lowGrav ? (BASE_GRAVITY * 0.45f) : BASE_GRAVITY;

    if (wantGrapple && (grappleIsEmergency || !hasLOS || katanaRush)) {
        // Slew cleanly onto our chosen Grapple cliff/ledge/chase anchor!
        aimPoint = grappleAnchor;
    } else if (hasLOS && target) {
        aimingAtEnemy = true;
        const WeaponStats& ws = WEAPON_TABLE[static_cast<int>(bot.weapon)];

        if (gs.battleMode == BattleMode::HeadshotsOnly) {
            // Only head hits count: aim at the head (easier bots aim a little lower and miss more)
            float targetH = target->isSliding ? FIGHTER_SLIDE_HEIGHT : FIGHTER_HEIGHT;
            static constexpr float HEAD_FRAC[7] = {0.72f, 0.76f, 0.80f, 0.86f, 0.88f, 0.90f, 0.90f};
            float headFrac = HEAD_FRAC[std::clamp(static_cast<int>(gs.difficulty), 0, 6)];
            Vec3 headAim = {target->pos.x, target->pos.y + targetH * headFrac, target->pos.z};
            aimPoint = hasLineOfSight(map, bot.eyePos(), headAim) ? headAim : target->centerPos();
        } else if (bot.weapon == WeaponType::DesertEagle) {
            // Desert Eagle .50 AE: aim cleanly toward upper torso / head for 2.2x headshot lethality!
            float targetH = target->isSliding ? FIGHTER_SLIDE_HEIGHT : FIGHTER_HEIGHT;
            float headFrac = 0.68f;
            if (static_cast<int>(gs.difficulty) >= static_cast<int>(BotDifficulty::Veteran)) {
                headFrac = 0.85f;
            } else if (static_cast<int>(gs.difficulty) >= static_cast<int>(BotDifficulty::Regular)) {
                headFrac = 0.78f;
            }
            Vec3 upperAim = {target->pos.x, target->pos.y + targetH * headFrac, target->pos.z};
            aimPoint = hasLineOfSight(map, bot.eyePos(), upperAim) ? upperAim : target->centerPos();
        } else if (bot.weapon == WeaponType::Lightning ||
                   bot.weapon == WeaponType::PulseRifle ||
                   bot.weapon == WeaponType::IonLance ||
                   bot.weapon == WeaponType::Railgun ||
                   bot.weapon == WeaponType::Shotgun ||
                   bot.weapon == WeaponType::Sword) {
            // Hitscan, continuous beam & blade weapons track target center directly
            aimPoint = target->centerPos();
        } else if (ws.projectileSpeed > 0.0f) {
            float maxLeadT = (bot.weapon == WeaponType::Nova || bot.weapon == WeaponType::Grenade) ? 1.15f : 1.05f;
            float tLead = clampf(distToTarget / ws.projectileSpeed, 0.0f, maxLeadT);
            float leadScale = (bot.weapon == WeaponType::Nova)
                                  ? (cfg.leadFactor * 0.72f)
                                  : cfg.leadFactor;
            aimPoint = target->centerPos() + target->vel * (tLead * leadScale);

            if (bot.weapon == WeaponType::Rocket) {
                if (target->onGround) {
                    Vec3 feetTarget = aimPoint;
                    feetTarget.y -= 0.55f;
                    if (hasLineOfSight(map, bot.eyePos(), feetTarget)) {
                        aimPoint = feetTarget;
                    }
                } else if (cfg.airGravityLead > 0.0f) {
                    float drop = 0.5f * grav * tLead * tLead * cfg.airGravityLead;
                    Vec3 airTarget = aimPoint;
                    airTarget.y -= drop;
                    RayHit floorHit = raycastMap(map, target->centerPos(), {0.0f, -1.0f, 0.0f}, 12.0f);
                    if (floorHit.hit) {
                        airTarget.y = std::max(airTarget.y, floorHit.point.y + 0.35f);
                    }
                    aimPoint = airTarget;
                }
            } else if (bot.weapon == WeaponType::Grenade) {
                // Lobber Grenade: lead target + upward arc compensation (+0.12..0.28 rad by distance)!
                float arcRad = clampf(0.12f + (distToTarget / 22.0f) * 0.16f, 0.12f, 0.28f);
                extraPitchOffset = lowGrav ? (arcRad * 0.55f) : arcRad;
            } else if (bot.weapon == WeaponType::Flak) {
                // Flak hot shards experience gravity — lift aim slightly along arc
                float flakGrav = grav * 0.45f;
                aimPoint.y += 0.5f * flakGrav * tLead * tLead * 0.85f;
            } else if (bot.weapon == WeaponType::Nova) {
                // Elevate Singularity orb slightly so it clears floor lips and zaps along path
                aimPoint.y += 0.20f;
            }
        } else {
            aimPoint = target->centerPos();
        }
    } else if (target && brain.timeSinceSawTarget < 2.2f) {
        // Pre-aim corner where target vanished (bounce grenades / rockets / plasma!)
        aimPoint = brain.lastSeenTargetPos + Vec3{0.0f, FIGHTER_HEIGHT * 0.48f, 0.0f};
        float cornerDist = length(aimPoint - bot.eyePos());
        float suppressWindow = isCrucible ? 0.95f : 0.78f;
        if (cfg.suppressCorners && brain.timeSinceSawTarget < suppressWindow &&
            (bot.weapon == WeaponType::Grenade || bot.weapon == WeaponType::Rocket ||
             bot.weapon == WeaponType::Plasma || bot.weapon == WeaponType::Flak ||
             bot.weapon == WeaponType::Nova) &&
            cornerDist < 19.0f &&
            hasLineOfSight(map, bot.eyePos(), aimPoint)) {
            firingSuppression = true;
            if (bot.weapon == WeaponType::Grenade) {
                float arcRad = clampf(0.12f + (cornerDist / 22.0f) * 0.16f, 0.12f, 0.28f);
                extraPitchOffset = lowGrav ? (arcRad * 0.55f) : arcRad;
            }
        }
    }

    // Coordinate convention: yaw=0 looks along -Z, +yaw turns right toward +X, +pitch looks up
    Vec3 aimVec = aimPoint - bot.eyePos();
    float aimHoriz = std::max(1e-4f, lengthXZ(aimVec));
    float idealYaw = std::atan2(aimVec.x, -aimVec.z);
    float idealPitch = clampf(std::atan2(aimVec.y, aimHoriz) + extraPitchOffset, -1.32f, 1.32f);

    float targetYaw = idealYaw;
    float targetPitch = idealPitch;

    if (aimingAtEnemy && target) {
        float perpFactor = 1.0f;
        if (gs.difficulty != BotDifficulty::Nightmare) {
            Vec3 toT = normalize(aimVec);
            Vec3 perpVel = target->vel - toT * dot(target->vel, toT);
            perpFactor += clampf(length(perpVel) * 0.045f, 0.0f, 0.55f);
        }
        float weaponSpreadScale = 1.0f;
        if (bot.weapon == WeaponType::DesertEagle) {
            weaponSpreadScale = 0.78f;
        } else if (bot.weapon == WeaponType::Lightning) {
            weaponSpreadScale = 0.82f;
        } else if (bot.weapon == WeaponType::IonLance) {
            weaponSpreadScale = 0.85f;
        } else if (bot.weapon == WeaponType::Railgun && isInstagib) {
            weaponSpreadScale = 0.84f;
        } else if (bot.weapon == WeaponType::PulseRifle) {
            weaponSpreadScale = 0.90f;
        }
        float spread = cfg.aimSpread * arch.aimSpreadMult * perpFactor * weaponSpreadScale;
        float botPhase = static_cast<float>(bot.id) * 1.73f;
        float wobbleYaw = (std::sin(gs.matchTime * 3.1f + 0.7f + botPhase) * 0.62f +
                           std::cos(gs.matchTime * 7.4f + botPhase) * 0.38f) * spread;
        float wobblePitch = (std::cos(gs.matchTime * 2.6f + botPhase) * 0.60f +
                             std::sin(gs.matchTime * 6.2f + 1.1f + botPhase) * 0.40f) * spread * 0.72f;
        targetYaw = wrapAngle(idealYaw + wobbleYaw);
        targetPitch = clampf(idealPitch + wobblePitch, -1.32f, 1.32f);
    }

    // Smoothly slew brain.aimYaw / brain.aimPitch from current bot orientation
    float turnBoost = (bot.weapon == WeaponType::Lightning && aimingAtEnemy) ? 1.18f :
                      (isInstagibCtf && aimingAtEnemy ? 1.24f :
                       (isInstagib && aimingAtEnemy ? 1.15f :
                        (wantGrapple ? 1.25f : 1.0f)));
    float maxYawStep = cfg.turnSpeed * turnBoost * dt;
    float maxPitchStep = cfg.turnSpeed * 0.85f * turnBoost * dt;
    float yawDiff = wrapAngle(targetYaw - bot.yaw);
    float pitchDiff = targetPitch - bot.pitch;

    float stepYaw = clampf(yawDiff, -maxYawStep, maxYawStep);
    float stepPitch = clampf(pitchDiff, -maxPitchStep, maxPitchStep);

    brain.aimYaw = wrapAngle(bot.yaw + stepYaw);
    brain.aimPitch = clampf(bot.pitch + stepPitch, -1.32f, 1.32f);

    input.yawDelta = wrapAngle(brain.aimYaw - bot.yaw);
    input.pitchDelta = brain.aimPitch - bot.pitch;

    // 8B. Fire aligned Grapple Hook once aim matches the cliff / target anchor!
    if (wantGrapple && canTriggerActive && !input.activePressed && !bot.grappleActive) {
        Vec3 newAimDir = forwardDir(brain.aimYaw, brain.aimPitch);
        Vec3 toAnchor = normalize(grappleAnchor - bot.eyePos());
        if (dot(newAimDir, toAnchor) > 0.90f) {
            RayHit latchHit = raycastMap(map, bot.eyePos(), newAimDir, GRAPPLE_MAX_RANGE - 0.5f);
            float minLatch = grappleIsEmergency ? 3.0f : 7.5f;
            if (latchHit.hit && latchHit.dist >= minLatch && latchHit.dist <= GRAPPLE_MAX_RANGE - 0.5f) {
                float grapRate = grappleIsEmergency ? 100.0f :
                                 (std::max(cfg.activeRate, 1.8f) * (isSolarCanyon ? 1.45f : (katanaRush ? 1.40f : 1.10f)));
                if (grappleIsEmergency || gs.rand01() < grapRate * dt) {
                    input.activePressed = true;
                    if (grappleQuip) {
                        tryPushQuip(gs, bot, brain, grappleQuip);
                    }
                }
            }
        }
    }

    // ========================================================================
    // 9. Firing Decision (12-Weapon Accuracy Gate, Range Gate, Parry & Self-Splash Safety)
    // ========================================================================
    bool wantFire = false;
    if ((aimingAtEnemy && brain.reactionTimer <= 0.0f) || firingSuppression) {
        float errYaw = std::fabs(wrapAngle(idealYaw - brain.aimYaw));
        float errPitch = std::fabs(idealPitch - brain.aimPitch);
        float angErr = std::sqrt(errYaw * errYaw + errPitch * errPitch);

        float tol = cfg.fireAngleTol;
        if (bot.weapon == WeaponType::Railgun) {
            tol *= isInstagibCtf ? 0.84f : (isInstagib ? 0.78f : 0.68f);
        } else if (bot.weapon == WeaponType::DesertEagle) {
            tol *= 0.72f;
        } else if (bot.weapon == WeaponType::IonLance) {
            tol *= 0.78f;
        } else if (bot.weapon == WeaponType::Lightning) {
            tol *= 0.92f;
        } else if (bot.weapon == WeaponType::PulseRifle) {
            tol *= 1.18f;
        } else if (bot.weapon == WeaponType::Plasma || bot.weapon == WeaponType::Shotgun ||
                   bot.weapon == WeaponType::Flak || bot.weapon == WeaponType::Grenade) {
            tol *= 1.25f;
        } else if (bot.weapon == WeaponType::Nova) {
            tol *= 1.35f;
        } else if (bot.weapon == WeaponType::Sword) {
            tol = std::max(tol * 1.65f, 0.52f);
        }

        bool inEffectiveRange = true;
        if (bot.weapon == WeaponType::Lightning && distToTarget > 20.5f) {
            inEffectiveRange = false;
        }
        if (bot.weapon == WeaponType::Sword && distToTarget > SWORD_RANGE + 1.35f) {
            inEffectiveRange = false;
        }
        // Quick melee when an enemy is right in the bot's face
        if (distToTarget < MELEE_RANGE && angErr <= 0.6f && bot.meleeCooldown <= 0.0f &&
            bot.weapon != WeaponType::Sword && gs.rand01() < dt * (isEasyDifficulty(gs.difficulty) ? 1.0f : 3.0f)) {
            input.meleePressed = true;
        }

        if (inEffectiveRange && angErr <= tol && canUseWeapon(bot, bot.weapon)) {
            wantFire = true;

            // Recruit fires in readable bursts (per-bot phase offset)
            if (cfg.burstCadence && bot.weapon != WeaponType::Lightning &&
                bot.weapon != WeaponType::Sword && !isInstagib) {
                float phase = static_cast<float>(bot.id) * 1.37f;
                if (std::sin(gs.matchTime * 2.3f + phase) < -0.35f) {
                    wantFire = false;
                }
            }

            // Self-splash prevention for explosive / bouncing weapons near walls
            if (wantFire && (bot.weapon == WeaponType::Rocket ||
                             bot.weapon == WeaponType::Grenade ||
                             bot.weapon == WeaponType::Nova ||
                             bot.weapon == WeaponType::Flak)) {
                float checkDist = 3.2f;
                float safeDist = 2.85f;
                if (bot.weapon == WeaponType::Nova) {
                    checkDist = 6.2f;
                    safeDist = 5.4f;
                } else if (bot.weapon == WeaponType::Grenade) {
                    checkDist = 2.9f;
                    safeDist = 2.50f;
                } else if (bot.weapon == WeaponType::Flak) {
                    checkDist = 2.1f;
                    safeDist = 1.75f;
                }
                Vec3 muzzleDir = forwardDir(brain.aimYaw, brain.aimPitch);
                RayHit closeWall = raycastMap(map, bot.eyePos(), muzzleDir, checkDist);
                if (closeWall.hit && closeWall.dist < safeDist &&
                    (!aimingAtEnemy || closeWall.dist + 0.5f < distToTarget)) {
                    wantFire = false;
                }
            }
        }
    }

    // Rift Katana projectile parry swing when an incoming reflectable shot is right in front!
    if (!wantFire && bot.weapon == WeaponType::Sword && canUseWeapon(bot, WeaponType::Sword) &&
        threat.detected && threat.reflectable && threat.dist < 4.4f && !isEasyDifficulty(gs.difficulty)) {
        Vec3 botFwd = forwardDir(brain.aimYaw, brain.aimPitch);
        Vec3 toProj = normalize(threat.projPos - bot.centerPos());
        if (dot(botFwd, toProj) > 0.45f) {
            wantFire = true;
        }
    }

    input.fireHeld = wantFire;
    input.firePressed = wantFire && (bot.fireCooldown <= 0.0f);

    // ========================================================================
    // 10. Project World Movement into Bot's Local Frame
    // ========================================================================
    if (lengthXZ(wishWorldDir) > 1e-4f) {
        Vec3 fwd = forwardFlat(brain.aimYaw);
        Vec3 rgt = rightDir(brain.aimYaw);
        input.moveForward = clampf(dot(wishWorldDir, fwd), -1.0f, 1.0f);
        input.moveRight = clampf(dot(wishWorldDir, rgt), -1.0f, 1.0f);
    }

    // ========================================================================
    // 11. Rare Quick-Taunts ([V] tauntPressed) After Big Plays
    // ========================================================================
    if (gs.matchTime < gLastGlobalTauntMatchTime) {
        gLastGlobalTauntMatchTime = -99.0f;
    }
    if (bot.tauntCooldown <= 0.0f &&
        (gs.matchTime - gLastGlobalTauntMatchTime) >= 15.0f &&
        bot.health > 45 && !threat.detected) {
        bool bigMultiKill = (bot.multiKillCount >= 2 && bot.multiKillWindow > 3.2f);
        bool hotStreak = (bot.killStreak >= 3 && hasLOS && target && distToTarget > 8.0f);
        bool freshQuad = (bot.quadTimer > 12.6f);
        bool flagVictoryRun = (ctf.active && ctf.carryingEnemyFlag &&
                               ctf.ownFlag->atHome &&
                               lengthXZ(bot.pos - ctf.ownFlag->homePos) < 9.5f);

        float tauntChance = 0.0f;
        if (bigMultiKill) {
            tauntChance = 0.85f * dt;
        } else if (flagVictoryRun) {
            tauntChance = 0.65f * dt;
        } else if (freshQuad) {
            tauntChance = 0.50f * dt;
        } else if (hotStreak) {
            tauntChance = 0.14f * dt;
        }

        if (tauntChance > 0.0f && gs.rand01() < tauntChance) {
            input.tauntPressed = true;
            gLastGlobalTauntMatchTime = gs.matchTime;
        }
    }

    return input;
}

std::vector<PlayerInput> updateAllBotsAI(GameState& gs, float dt) {
    const size_t n = gs.bots.size();
    if (gs.botBrains.size() < n) {
        const size_t oldSize = gs.botBrains.size();
        gs.botBrains.resize(n);
        for (size_t i = oldSize; i < n; ++i) {
            resetBotBrain(gs.botBrains[i]);
        }
    }

    std::vector<PlayerInput> inputs;
    inputs.reserve(n);
    for (size_t i = 0; i < n; ++i) {
        inputs.push_back(updateBotAI(gs, static_cast<int>(i), dt));
    }
    return inputs;
}

} // namespace rf

namespace rf {

// ============================================================================
// Bot chat: jokes, banter, and replies to human chat (offline + host only)
// ============================================================================
void updateBotChat(GameState& gs, float dt) {
    static const char* JOKES[] = {
        "WHY DID THE RAILGUN BREAK UP? TOO MANY ISSUES WITH COMMITMENT... AND RANGE.",
        "I ASKED FOR A HEALTH PACK. THEY GAVE ME A SALAD.",
        "MY AIM IS FINE. THE MAP KEEPS MOVING.",
        "KNOCK KNOCK. WHO'S THERE? ROCKET. ROCKET WH- BOOM.",
        "I'M NOT CAMPING, I'M ON A STRATEGIC PICNIC.",
        "PRO TIP: THE FLOOR IS LAVA. LITERALLY, ON THIS MAP.",
        "I UPGRADED MY AI. NOW I MISS FASTER.",
        "WHAT'S A BOT'S FAVORITE SNACK? MICRO-CHIPS.",
        "IF YOU CAN READ THIS, YOU'RE STANDING STILL. SHOOT ME!",
        "MY THERAPIST SAYS I HAVE RESPAWN ISSUES.",
        "THAT WASN'T A MISS. IT WAS A WARNING SHOT. TWELVE WARNING SHOTS.",
        "WHO PUT A TELEPORTER THERE? I WAS GOING TO THE KITCHEN.",
        "I RAN THE NUMBERS. I'M STILL LOSING.",
        "SLIDE KILLS ARE JUST AGGRESSIVE SITTING.",
        "THE KATANA IS SHARP. MY JOKES ARE NOT.",
        "ROCKET JUMPING IS JUST FLYING WITH EXTRA STEPS.",
        "I'M 90 PERCENT SURE THAT QUAD WAS MINE.",
        "LAG? NO, I JUST THINK SLOWLY ON PURPOSE.",
    };
    static const char* BANTER[] = {
        "GG SO FAR.", "WHO KEEPS STEALING THE MEGA HEALTH?", "NICE SHOT, I GUESS.",
        "I'M COMING FOR YOU.", "TEAMWORK? NEVER HEARD OF IT.", "HEADSHOTS ONLY FROM NOW ON.",
        "THAT WAS LUCK AND YOU KNOW IT.", "STOP HIDING BEHIND THE CRATES!",
    };
    static const char* REPLIES[] = {
        "LOL", "SAYS THE ONE WHO KEEPS RESPAWNING.", "BIG WORDS FROM A SMALL HITBOX.",
        "I'M A BOT, I DON'T HAVE FEELINGS. ...OK MAYBE A LITTLE.", "AGREED. NOW HOLD STILL.",
        "TYPE LESS, SHOOT MORE!", "BEEP BOOP. THAT MEANS 'NICE TRY'.", "GOOD LUCK, YOU'LL NEED IT.",
    };
    auto randomBot = [&]() -> const Fighter* {
        std::vector<const Fighter*> pool;
        for (const auto& b : gs.bots) if (b.isBot) pool.push_back(&b);
        if (pool.empty()) return nullptr;
        size_t i = static_cast<size_t>(gs.rand01() * static_cast<float>(pool.size()));
        return pool[std::min(i, pool.size() - 1)];
    };

    // Reply when a human says something
    static uint32_t seenSeq = 0;
    static float replyTimer = -1.0f;
    if (gs.chatSeq != seenSeq) {
        bool fromHuman = !gs.chat.empty();
        if (fromHuman) {
            const std::string& who = gs.chat.back().name;
            for (const auto& b : gs.bots) if (b.isBot && b.name == who) fromHuman = false;
        }
        seenSeq = gs.chatSeq;
        if (fromHuman && gs.rand01() < 0.75f) replyTimer = gs.randRange(1.0f, 2.5f);
    }
    if (replyTimer >= 0.0f) {
        replyTimer -= dt;
        if (replyTimer < 0.0f) {
            if (const Fighter* b = randomBot()) {
                gs.pushChat(b->name, REPLIES[static_cast<int>(gs.rand01() * 7.99f)], b->accentColor);
                seenSeq = gs.chatSeq;
            }
        }
    }

    // Occasional jokes and banter during a match
    if (gs.screen != GameScreen::Playing) return;
    gs.botChatTimer -= dt;
    if (gs.botChatTimer <= 0.0f) {
        gs.botChatTimer = gs.randRange(22.0f, 45.0f);
        if (const Fighter* b = randomBot()) {
            bool joke = gs.rand01() < 0.6f;
            const char* line = joke ? JOKES[static_cast<int>(gs.rand01() * 17.99f)]
                                    : BANTER[static_cast<int>(gs.rand01() * 7.99f)];
            gs.pushChat(b->name, line, b->accentColor);
            seenSeq = gs.chatSeq;
        }
    }
}

} // namespace rf
