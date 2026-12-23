#include "physics.h"
#include "map_arena.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace rf {

namespace {

constexpr float COLLIDE_EPS     = 0.001f;
constexpr float MAX_AIR_SPEED   = 28.5f;  // ~868 UPS
constexpr float MAX_HASTE_SPEED = 32.5f;
constexpr int   MAX_PARTICLES   = 720;
constexpr int   MAX_GIBS        = 56;
constexpr int   WCOUNT          = static_cast<int>(WeaponType::COUNT);
constexpr float QUAD_MULT       = 2.2f;
constexpr float QUAD_DURATION   = 14.0f;

struct BotPreset {
    const char* name;
    BotArchetype archetype;
    int chassisStyle;
    int visorStyle;
    int armorColorIdx;
    int visorColorIdx;
    int killEffect;
    int victoryPose;
};

constexpr BotPreset BOT_ROSTER[5] = {
    {"VEX-99",    BotArchetype::Tactician,  0, 0, 0, 3, 0, 0}, // Gladiator, Cyclops, Crimson, Gold visor
    {"KRAKEN-02", BotArchetype::Berserker,  2, 2, 1, 0, 3, 2}, // Titan, Skull Grid, Cyber Cyan, Crimson visor
    {"NYX-77",    BotArchetype::Sniper,     1, 1, 2, 7, 1, 3}, // Recon, Twin Optics, Toxic Lime, Chrome visor
    {"VOLT-04",   BotArchetype::SpeedDemon, 3, 3, 3, 1, 4, 1}, // Samurai, Crown, Solar Gold, Cyan visor
    {"TITAN-X",   BotArchetype::Juggernaut, 2, 0, 4, 5, 2, 4}  // Titan, Cyclops, Neon Magenta, Orange visor
};

struct DamageMeta {
    const char* cause = "COMBAT";
    const char* weaponShort = nullptr;
    WeaponType weaponType = WeaponType::PulseRifle;
    bool hasWeaponType = false;
    bool isAirshot = false;
    bool isReflected = false;
    bool isBankShot = false;
    bool isCoreNuke = false;
    bool isHeadshot = false;
    bool isMelee = false;
};

// True if a hitscan impact point lies in the target's head zone (top 20% of the body).
inline bool isHeadHit(const Fighter& t, const Vec3& hitPt);

// ----------------------------------------------------------------------------
// Helpers: Fighter Roster Iteration, Mutator Queries, Chrono Domes, Audio, VFX
// ----------------------------------------------------------------------------

template <typename Fn>
inline void forEachFighter(GameState& gs, Fn&& fn) {
    fn(gs.player);
    for (auto& other : gs.bots) {
        fn(other);
    }
}

template <typename Fn>
inline void forEachFighter(const GameState& gs, Fn&& fn) {
    fn(gs.player);
    for (const auto& other : gs.bots) {
        fn(other);
    }
}

inline bool isLocalPlayer(const GameState& gs, const Fighter& f) {
    return (!f.isBot && f.id == gs.localPlayerId);
}

inline bool isLowGravityActive(const GameState& gs) {
    return (gs.mutatorMode == MutatorMode::LowGravity) ||
           (gs.mutatorMode == MutatorMode::RiftSurge && gs.activeMutator == MutatorType::LowGravity);
}

inline bool isHyperSpeedActive(const GameState& gs) {
    return (gs.mutatorMode == MutatorMode::HyperSpeed) ||
           (gs.mutatorMode == MutatorMode::RiftSurge && gs.activeMutator == MutatorType::OverclockHaste);
}

inline bool isInstagibActive(const GameState& gs) {
    return gs.mutatorMode == MutatorMode::InstagibRail ||
           gs.battleMode == BattleMode::InstagibCTF;
}

inline bool hasProjectileBounced(const Projectile& p) {
    if (p.type == WeaponType::Plasma)  return p.bouncesLeft < 1;
    if (p.type == WeaponType::Flak)    return p.bouncesLeft < 2;
    if (p.type == WeaponType::Grenade) return p.bouncesLeft < 4;
    return false;
}

inline bool isInsideEnemyChronoDome(const GameState& gs, const Fighter& f) {
    Vec3 center = f.centerPos();
    for (const auto& dome : gs.chronoDomes) {
        if (dome.life <= 0.0f) continue;
        if (dome.ownerId == f.id) continue;
        const Fighter* owner = gs.getFighterById(dome.ownerId);
        if (owner && !gs.areEnemies(*owner, f)) continue;
        if (length(center - dome.pos) <= dome.radius) {
            return true;
        }
    }
    return false;
}

inline bool isProjectileInsideEnemyChronoDome(const GameState& gs, const Projectile& p) {
    const Fighter* shooter = gs.getFighterById(p.ownerId);
    for (const auto& dome : gs.chronoDomes) {
        if (dome.life <= 0.0f) continue;
        if (dome.ownerId == p.ownerId) continue;
        const Fighter* domeOwner = gs.getFighterById(dome.ownerId);
        if (domeOwner && shooter && !gs.areEnemies(*domeOwner, *shooter)) continue;
        if (length(p.pos - dome.pos) <= dome.radius) {
            return true;
        }
    }
    return false;
}

inline float fighterHeight(const Fighter& f) {
    return f.isSliding ? FIGHTER_SLIDE_HEIGHT : FIGHTER_HEIGHT;
}

inline float wrapAngle(float a) {
    while (a > PI)  a -= TWO_PI;
    while (a < -PI) a += TWO_PI;
    return a;
}

inline void pushSpatialSound(GameState& gs, SoundId id, const Vec3& pos,
                             float baseVol = 1.0f, float pitch = 1.0f, float maxDist = 42.0f) {
    float dist = length(pos - gs.player.eyePos());
    float atten = clampf(1.0f - dist / maxDist, 0.08f, 1.0f);
    float vol = baseVol * atten * atten;
    if (vol < 0.02f) return;
    float pan = computeAudioPan(gs.player, pos);
    gs.pushSound(id, vol, pitch, pan);
}

inline void spawnParticle(GameState& gs, const Vec3& pos, const Vec3& vel,
                          const Vec3& color, float size, float life, float gravScale = 0.4f) {
    if (static_cast<int>(gs.particles.size()) >= MAX_PARTICLES) {
        gs.particles.erase(gs.particles.begin());
    }
    gs.particles.push_back({pos, vel, color, size, life, life, gravScale});
}

void spawnBurst(GameState& gs, const Vec3& center, int count, const Vec3& color,
                float speedMin, float speedMax, float sizeMin, float sizeMax,
                float lifeMin, float lifeMax, float gravScale = 0.45f,
                const Vec3& biasVel = {0.0f, 0.0f, 0.0f}) {
    for (int i = 0; i < count; ++i) {
        float theta = gs.randRange(0.0f, TWO_PI);
        float z = gs.randRange(-1.0f, 1.0f);
        float r = std::sqrt(std::max(0.0f, 1.0f - z * z));
        Vec3 dir = {r * std::cos(theta), z, r * std::sin(theta)};
        float spd = gs.randRange(speedMin, speedMax);
        Vec3 col = {
            clampf(color.x + gs.randRange(-0.12f, 0.12f), 0.0f, 1.0f),
            clampf(color.y + gs.randRange(-0.12f, 0.12f), 0.0f, 1.0f),
            clampf(color.z + gs.randRange(-0.12f, 0.12f), 0.0f, 1.0f)
        };
        spawnParticle(gs, center, dir * spd + biasVel, col,
                      gs.randRange(sizeMin, sizeMax),
                      gs.randRange(lifeMin, lifeMax), gravScale);
    }
}

void spawnShockwave(GameState& gs, const Vec3& pos, const Vec3& normal,
                    const Vec3& color, float maxRadius, float life) {
    gs.shockwaves.push_back({pos, normalize(normal), color, 0.3f, maxRadius, life, life});
}

void spawnGibs(GameState& gs, const Vec3& center, const Vec3& baseVel,
               const Vec3& accentColor) {
    constexpr int count = 12;
    for (int i = 0; i < count; ++i) {
        if (static_cast<int>(gs.gibs.size()) >= MAX_GIBS) {
            gs.gibs.erase(gs.gibs.begin());
        }
        float theta = gs.randRange(0.0f, TWO_PI);
        float up = gs.randRange(4.0f, 11.5f);
        float out = gs.randRange(2.5f, 9.5f);
        Gib g;
        g.pos = center + Vec3{gs.randRange(-0.28f, 0.28f),
                              gs.randRange(-0.45f, 0.45f),
                              gs.randRange(-0.28f, 0.28f)};
        g.vel = baseVel * 0.35f + Vec3{std::cos(theta) * out, up, std::sin(theta) * out};
        g.rot = {gs.randRange(0.0f, TWO_PI), gs.randRange(0.0f, TWO_PI), gs.randRange(0.0f, TWO_PI)};
        g.angVel = {gs.randRange(-11.0f, 11.0f), gs.randRange(-11.0f, 11.0f), gs.randRange(-11.0f, 11.0f)};
        if (i % 3 == 0) {
            g.color = accentColor;
        } else if (i % 2 == 0) {
            g.color = {0.78f, 0.10f, 0.12f};
        } else {
            g.color = {0.42f, 0.06f, 0.08f};
        }
        float sc = gs.randRange(0.14f, 0.28f);
        g.scale = {sc, sc * gs.randRange(0.65f, 1.35f), sc * gs.randRange(0.65f, 1.35f)};
        g.life = gs.randRange(4.0f, 6.2f);
        gs.gibs.push_back(g);
    }
}

void spawnKillEffect(GameState& gs, const Fighter& victim, int killFx) {
    Vec3 center = victim.centerPos();
    switch (std::clamp(killFx, 0, KILL_FX_COUNT - 1)) {
        case 1: {
            // 1: VAPORIZE CYAN — rising glowing cyan ash & ionized rings
            Vec3 cyan = {0.14f, 0.96f, 1.00f};
            Vec3 ice  = {0.82f, 0.98f, 1.00f};
            spawnShockwave(gs, center, {0.0f, 1.0f, 0.0f}, cyan, 4.4f, 0.44f);
            spawnShockwave(gs, center, {0.707f, 0.707f, 0.0f}, ice, 3.6f, 0.36f);
            for (int i = 0; i < 38; ++i) {
                Vec3 offset = {gs.randRange(-0.45f, 0.45f), gs.randRange(-0.75f, 0.85f), gs.randRange(-0.45f, 0.45f)};
                Vec3 vel = {gs.randRange(-1.8f, 1.8f), gs.randRange(2.4f, 7.2f), gs.randRange(-1.8f, 1.8f)};
                Vec3 col = (i % 3 == 0) ? ice : cyan;
                spawnParticle(gs, center + offset, vel, col,
                              gs.randRange(0.08f, 0.19f), gs.randRange(0.45f, 1.05f), -0.25f);
            }
            break;
        }
        case 2: {
            // 2: PLASMA CONFETTI — rainbow bursting particles & colorful tumbling shards!
            static constexpr Vec3 RAINBOW[6] = {
                {1.00f, 0.22f, 0.30f}, {1.00f, 0.78f, 0.14f}, {0.26f, 1.00f, 0.36f},
                {0.16f, 0.92f, 1.00f}, {0.98f, 0.26f, 0.92f}, {0.62f, 0.38f, 1.00f}
            };
            spawnShockwave(gs, center, {0.0f, 1.0f, 0.0f}, {1.00f, 0.32f, 0.88f}, 4.5f, 0.42f);
            for (int i = 0; i < 46; ++i) {
                float theta = gs.randRange(0.0f, TWO_PI);
                float out = gs.randRange(3.2f, 13.5f);
                float up  = gs.randRange(2.0f, 10.5f);
                Vec3 col = RAINBOW[i % 6];
                spawnParticle(gs, center + Vec3{gs.randRange(-0.3f, 0.3f), gs.randRange(-0.5f, 0.5f), gs.randRange(-0.3f, 0.3f)},
                              {std::cos(theta) * out, up, std::sin(theta) * out},
                              col, gs.randRange(0.09f, 0.18f), gs.randRange(0.55f, 1.15f), 0.26f);
            }
            for (int i = 0; i < 10; ++i) {
                if (static_cast<int>(gs.gibs.size()) >= MAX_GIBS) {
                    gs.gibs.erase(gs.gibs.begin());
                }
                float theta = gs.randRange(0.0f, TWO_PI);
                float out = gs.randRange(3.0f, 10.0f);
                Gib g;
                g.pos = center + Vec3{gs.randRange(-0.25f, 0.25f), gs.randRange(-0.4f, 0.4f), gs.randRange(-0.25f, 0.25f)};
                g.vel = {std::cos(theta) * out, gs.randRange(5.0f, 11.5f), std::sin(theta) * out};
                g.rot = {gs.randRange(0.0f, TWO_PI), gs.randRange(0.0f, TWO_PI), gs.randRange(0.0f, TWO_PI)};
                g.angVel = {gs.randRange(-15.0f, 15.0f), gs.randRange(-15.0f, 15.0f), gs.randRange(-15.0f, 15.0f)};
                g.color = RAINBOW[i % 6];
                g.scale = {0.20f, 0.04f, 0.14f};
                g.life = gs.randRange(3.5f, 5.2f);
                gs.gibs.push_back(g);
            }
            break;
        }
        case 3: {
            // 3: VOID IMPLOSION — purple-black collapsing ring + dark burst!
            Vec3 violet = {0.58f, 0.16f, 1.00f};
            Vec3 dark   = {0.10f, 0.04f, 0.18f};
            spawnShockwave(gs, center, {0.0f, 1.0f, 0.0f}, violet, 4.8f, 0.46f);
            spawnShockwave(gs, center, {0.0f, 0.707f, 0.707f}, {0.35f, 0.08f, 0.70f}, 3.6f, 0.36f);
            for (int i = 0; i < 24; ++i) {
                float theta = gs.randRange(0.0f, TWO_PI);
                float z = gs.randRange(-1.0f, 1.0f);
                float r = std::sqrt(std::max(0.0f, 1.0f - z * z));
                Vec3 dir = {r * std::cos(theta), z, r * std::sin(theta)};
                Vec3 startPos = center + dir * gs.randRange(1.8f, 3.2f);
                spawnParticle(gs, startPos, -dir * gs.randRange(6.5f, 10.5f),
                              (i % 2 == 0) ? violet : dark,
                              gs.randRange(0.11f, 0.22f), gs.randRange(0.24f, 0.40f), 0.0f);
            }
            spawnBurst(gs, center, 22, dark, 2.5f, 10.5f, 0.12f, 0.26f, 0.32f, 0.78f, 0.12f);
            spawnBurst(gs, center, 16, violet, 4.0f, 13.0f, 0.09f, 0.20f, 0.25f, 0.65f, 0.08f);
            break;
        }
        case 4: {
            // 4: GOLDEN SHATTER — golden tumbling shards + bright shockwave!
            Vec3 gold   = {1.00f, 0.84f, 0.18f};
            Vec3 bright = {1.00f, 0.97f, 0.68f};
            spawnShockwave(gs, center, {0.0f, 1.0f, 0.0f}, gold, 5.2f, 0.48f);
            spawnShockwave(gs, center, {0.707f, 0.707f, 0.0f}, bright, 4.0f, 0.36f);
            spawnBurst(gs, center, 24, gold, 4.0f, 14.5f, 0.09f, 0.21f, 0.30f, 0.80f, 0.35f);
            spawnBurst(gs, center, 14, bright, 2.5f, 9.5f, 0.08f, 0.16f, 0.18f, 0.48f, 0.10f);
            for (int i = 0; i < 14; ++i) {
                if (static_cast<int>(gs.gibs.size()) >= MAX_GIBS) {
                    gs.gibs.erase(gs.gibs.begin());
                }
                float theta = gs.randRange(0.0f, TWO_PI);
                float up  = gs.randRange(4.5f, 12.0f);
                float out = gs.randRange(3.5f, 11.0f);
                Gib g;
                g.pos = center + Vec3{gs.randRange(-0.28f, 0.28f), gs.randRange(-0.45f, 0.45f), gs.randRange(-0.28f, 0.28f)};
                g.vel = victim.vel * 0.30f + Vec3{std::cos(theta) * out, up, std::sin(theta) * out};
                g.rot = {gs.randRange(0.0f, TWO_PI), gs.randRange(0.0f, TWO_PI), gs.randRange(0.0f, TWO_PI)};
                g.angVel = {gs.randRange(-14.0f, 14.0f), gs.randRange(-14.0f, 14.0f), gs.randRange(-14.0f, 14.0f)};
                g.color = (i % 3 == 0) ? bright : gold;
                float sc = gs.randRange(0.14f, 0.26f);
                g.scale = {sc * 0.55f, sc * 1.45f, sc * 0.55f};
                g.life = gs.randRange(4.0f, 6.0f);
                gs.gibs.push_back(g);
            }
            break;
        }
        case 0:
        default: {
            // 0: CLASSIC GIBS
            spawnGibs(gs, center, victim.vel, victim.accentColor);
            spawnBurst(gs, center, 26, {0.95f, 0.15f, 0.12f},
                       3.5f, 12.0f, 0.10f, 0.24f, 0.30f, 0.75f, 0.65f);
            spawnShockwave(gs, center, {0.0f, 1.0f, 0.0f}, victim.accentColor, 3.5f, 0.35f);
            break;
        }
    }
}

void spawnSlideSparks(GameState& gs, const Vec3& feetPos, const Vec3& slideDir, int count) {
    Vec3 backBias = -slideDir * 3.8f + Vec3{0.0f, 2.2f, 0.0f};
    for (int i = 0; i < count; ++i) {
        Vec3 origin = feetPos + Vec3{gs.randRange(-0.22f, 0.22f), 0.08f, gs.randRange(-0.22f, 0.22f)};
        Vec3 vel = backBias + Vec3{gs.randRange(-2.4f, 2.4f), gs.randRange(0.6f, 3.0f), gs.randRange(-2.4f, 2.4f)};
        Vec3 col = (i % 3 == 0) ? Vec3{0.35f, 0.92f, 1.0f} : Vec3{1.0f, 0.72f, 0.22f};
        spawnParticle(gs, origin, vel, col, gs.randRange(0.06f, 0.12f), gs.randRange(0.14f, 0.28f), 0.55f);
    }
}

// ----------------------------------------------------------------------------
// Collision Helpers (AABB vs Arena Solid Brushes + Fighter Hitbox)
// ----------------------------------------------------------------------------

inline bool fighterCollidesAt(const ArenaMap& map, const Vec3& feetPos, float height = FIGHTER_HEIGHT) {
    Vec3 bmin = {feetPos.x - FIGHTER_HALF_W + COLLIDE_EPS,
                 feetPos.y + COLLIDE_EPS,
                 feetPos.z - FIGHTER_HALF_W + COLLIDE_EPS};
    Vec3 bmax = {feetPos.x + FIGHTER_HALF_W - COLLIDE_EPS,
                 feetPos.y + height - COLLIDE_EPS,
                 feetPos.z + FIGHTER_HALF_W - COLLIDE_EPS};
    return checkBoxCollision(map, bmin, bmax);
}

inline bool brushOverlapsAABB(const BoxBrush& br, const Vec3& bmin, const Vec3& bmax) {
    return (bmin.x < br.max.x && bmax.x > br.min.x &&
            bmin.y < br.max.y && bmax.y > br.min.y &&
            bmin.z < br.max.z && bmax.z > br.min.z);
}

struct HorizResult {
    Vec3 pos;
    bool hitX = false;
    bool hitZ = false;
};

HorizResult moveHorizontalAxis(const ArenaMap& map, const Vec3& start, float dx, float dz, float height) {
    HorizResult res;
    res.pos = start;

    const float yBot = start.y + 0.004f;
    const float yTop = start.y + height - 0.004f;

    if (std::fabs(dx) > 1e-7f) {
        res.pos.x += dx;
        Vec3 bmin = {res.pos.x - FIGHTER_HALF_W, yBot, res.pos.z - FIGHTER_HALF_W + 0.002f};
        Vec3 bmax = {res.pos.x + FIGHTER_HALF_W, yTop, res.pos.z + FIGHTER_HALF_W - 0.002f};
        for (const auto& br : map.brushes) {
            if (!br.solid) continue;
            if (brushOverlapsAABB(br, bmin, bmax)) {
                if (dx > 0.0f) {
                    res.pos.x = br.min.x - FIGHTER_HALF_W - COLLIDE_EPS;
                } else {
                    res.pos.x = br.max.x + FIGHTER_HALF_W + COLLIDE_EPS;
                }
                bmin.x = res.pos.x - FIGHTER_HALF_W;
                bmax.x = res.pos.x + FIGHTER_HALF_W;
                res.hitX = true;
            }
        }
    }

    if (std::fabs(dz) > 1e-7f) {
        res.pos.z += dz;
        Vec3 bmin = {res.pos.x - FIGHTER_HALF_W + 0.002f, yBot, res.pos.z - FIGHTER_HALF_W};
        Vec3 bmax = {res.pos.x + FIGHTER_HALF_W - 0.002f, yTop, res.pos.z + FIGHTER_HALF_W};
        for (const auto& br : map.brushes) {
            if (!br.solid) continue;
            if (brushOverlapsAABB(br, bmin, bmax)) {
                if (dz > 0.0f) {
                    res.pos.z = br.min.z - FIGHTER_HALF_W - COLLIDE_EPS;
                } else {
                    res.pos.z = br.max.z + FIGHTER_HALF_W + COLLIDE_EPS;
                }
                bmin.z = res.pos.z - FIGHTER_HALF_W;
                bmax.z = res.pos.z + FIGHTER_HALF_W;
                res.hitZ = true;
            }
        }
    }

    return res;
}

struct VertResult {
    float y = 0.0f;
    bool hitFloor = false;
    bool hitCeil = false;
};

VertResult moveVerticalAxis(const ArenaMap& map, const Vec3& pos, float dy, float height) {
    VertResult vr;
    vr.y = pos.y + dy;

    const float xMin = pos.x - FIGHTER_HALF_W + 0.003f;
    const float xMax = pos.x + FIGHTER_HALF_W - 0.003f;
    const float zMin = pos.z - FIGHTER_HALF_W + 0.003f;
    const float zMax = pos.z + FIGHTER_HALF_W - 0.003f;

    Vec3 bmin = {xMin, vr.y, zMin};
    Vec3 bmax = {xMax, vr.y + height, zMax};

    for (const auto& br : map.brushes) {
        if (!br.solid) continue;
        if (brushOverlapsAABB(br, bmin, bmax)) {
            if (dy <= 0.0f) {
                vr.y = br.max.y + COLLIDE_EPS;
                bmin.y = vr.y;
                bmax.y = vr.y + height;
                vr.hitFloor = true;
            } else {
                vr.y = br.min.y - height - COLLIDE_EPS;
                bmin.y = vr.y;
                bmax.y = vr.y + height;
                vr.hitCeil = true;
            }
        }
    }
    return vr;
}

bool isNearGround(const ArenaMap& map, const Vec3& pos, float probeDist) {
    Vec3 bmin = {pos.x - FIGHTER_HALF_W + 0.005f, pos.y - probeDist, pos.z - FIGHTER_HALF_W + 0.005f};
    Vec3 bmax = {pos.x + FIGHTER_HALF_W - 0.005f, pos.y + 0.02f,     pos.z + FIGHTER_HALF_W - 0.005f};
    return checkBoxCollision(map, bmin, bmax);
}

void unstickFighter(const ArenaMap& map, Vec3& pos, const Vec3& fallbackPos, float height = FIGHTER_HEIGHT) {
    if (!fighterCollidesAt(map, pos, height)) return;

    static constexpr Vec3 dirs[6] = {
        { 0.0f,  1.0f,  0.0f},
        { 1.0f,  0.0f,  0.0f},
        {-1.0f,  0.0f,  0.0f},
        { 0.0f,  0.0f,  1.0f},
        { 0.0f,  0.0f, -1.0f},
        { 0.0f, -1.0f,  0.0f}
    };
    static constexpr float dists[4] = {0.04f, 0.14f, 0.32f, 0.60f};
    for (float d : dists) {
        for (const Vec3& dir : dirs) {
            Vec3 candidate = pos + dir * d;
            if (!fighterCollidesAt(map, candidate, height)) {
                pos = candidate;
                return;
            }
        }
    }
    if (!fighterCollidesAt(map, fallbackPos, height)) {
        pos = fallbackPos;
    }
}

float raycastAABB(const Vec3& origin, const Vec3& dir, const Vec3& bmin, const Vec3& bmax, float maxDist) {
    float tmin = 0.0f;
    float tmax = maxDist;

    auto testAxis = [&](float o, float d, float mn, float mx) -> bool {
        if (std::fabs(d) < 1e-7f) {
            return (o >= mn && o <= mx);
        }
        float invD = 1.0f / d;
        float t1 = (mn - o) * invD;
        float t2 = (mx - o) * invD;
        if (t1 > t2) std::swap(t1, t2);
        tmin = std::max(tmin, t1);
        tmax = std::min(tmax, t2);
        return tmin <= tmax;
    };

    if (!testAxis(origin.x, dir.x, bmin.x, bmax.x)) return -1.0f;
    if (!testAxis(origin.y, dir.y, bmin.y, bmax.y)) return -1.0f;
    if (!testAxis(origin.z, dir.z, bmin.z, bmax.z)) return -1.0f;
    return tmin;
}

float raycastFighter(const Vec3& origin, const Vec3& dir, const Fighter& target,
                     float maxDist, float inflate = 0.08f) {
    if (!target.alive || target.isSpectator) return -1.0f;
    float hw = FIGHTER_HALF_W + inflate;
    float h = fighterHeight(target);
    Vec3 bmin = {target.pos.x - hw, target.pos.y - inflate * 0.25f, target.pos.z - hw};
    Vec3 bmax = {target.pos.x + hw, target.pos.y + h + inflate * 0.5f, target.pos.z + hw};
    return raycastAABB(origin, dir, bmin, bmax, maxDist);
}

inline bool isHeadHit(const Fighter& t, const Vec3& hitPt) {
    float h = fighterHeight(t);
    return hitPt.y >= t.pos.y + h * HEADSHOT_ZONE;
}

// Generous finite vertical cylinder intersection for Arc-Lightning tracking beam
float raycastFighterCylinder(const Vec3& origin, const Vec3& dir, const Fighter& target,
                             float maxDist, float radius) {
    if (!target.alive || target.isSpectator) return -1.0f;
    float yMin = target.pos.y - 0.08f;
    float yMax = target.pos.y + fighterHeight(target) + 0.14f;

    float ox = origin.x - target.pos.x;
    float oz = origin.z - target.pos.z;
    float a = dir.x * dir.x + dir.z * dir.z;
    float b = 2.0f * (ox * dir.x + oz * dir.z);
    float c = ox * ox + oz * oz - radius * radius;

    float tMinCyl = 0.0f;
    float tMaxCyl = maxDist;

    if (a < 1e-7f) {
        if (c > 0.0f) return -1.0f;
    } else {
        float disc = b * b - 4.0f * a * c;
        if (disc < 0.0f) return -1.0f;
        float sq = std::sqrt(disc);
        float inv2a = 0.5f / a;
        float t0 = (-b - sq) * inv2a;
        float t1 = (-b + sq) * inv2a;
        tMinCyl = std::max(tMinCyl, t0);
        tMaxCyl = std::min(tMaxCyl, t1);
        if (tMinCyl > tMaxCyl) return -1.0f;
    }

    if (std::fabs(dir.y) < 1e-7f) {
        if (origin.y < yMin || origin.y > yMax) return -1.0f;
    } else {
        float ty0 = (yMin - origin.y) / dir.y;
        float ty1 = (yMax - origin.y) / dir.y;
        if (ty0 > ty1) std::swap(ty0, ty1);
        tMinCyl = std::max(tMinCyl, ty0);
        tMaxCyl = std::min(tMaxCyl, ty1);
        if (tMinCyl > tMaxCyl) return -1.0f;
    }

    return (tMinCyl >= 0.0f && tMinCyl <= maxDist) ? tMinCyl : -1.0f;
}

float distancePointToFighterAABB(const Vec3& pt, const Fighter& f) {
    float h = fighterHeight(f);
    Vec3 bmin = {f.pos.x - FIGHTER_HALF_W, f.pos.y, f.pos.z - FIGHTER_HALF_W};
    Vec3 bmax = {f.pos.x + FIGHTER_HALF_W, f.pos.y + h, f.pos.z + FIGHTER_HALF_W};
    Vec3 closest = {
        clampf(pt.x, bmin.x, bmax.x),
        clampf(pt.y, bmin.y, bmax.y),
        clampf(pt.z, bmin.z, bmax.z)
    };
    return length(pt - closest);
}

// ----------------------------------------------------------------------------
// Gun Game Loadout Helper
// ----------------------------------------------------------------------------

void applyGunGameLoadout(Fighter& f) {
    f.gunGameTier = std::clamp(f.gunGameTier, 0, WCOUNT - 1);
    WeaponType wt = GUN_GAME_ORDER[f.gunGameTier];
    int idx = static_cast<int>(wt);
    f.hasWeapon.fill(false);
    f.ammo.fill(0);
    f.hasWeapon[idx] = true;
    f.ammo[idx] = (wt == WeaponType::Sword) ? 1 : WEAPON_TABLE[idx].maxAmmo;
    f.prevWeapon = wt;
    f.weapon = wt;
    f.weaponSwitchAnim = 1.0f;
    f.lightningActive = false;
}

// ----------------------------------------------------------------------------
// Match Completion & Persistent Profile Stats / XP Commit
// ----------------------------------------------------------------------------

void finishMatch(GameState& gs, bool playerWon, const std::string& winnerName,
                 const Vec3& loseBannerCol, const Fighter* explicitWinner = nullptr) {
    if (gs.screen != GameScreen::Playing) return;

    // First call: play the winning moment in slow motion, the results screen comes ~1.5 s later
    if (!gs.finalPending) {
        if (gs.finalSlowmo > 0.0f) return;   // already playing out
        gs.finalSlowmo = FINAL_SLOWMO_SEC;
        gs.finalPlayerWon = playerWon;
        gs.finalWinnerName = winnerName;
        gs.finalColor = loseBannerCol;
        gs.finalWinnerId = explicitWinner ? explicitWinner->id : -1;
        gs.setBanner("FINAL KILL!", {1.0f, 0.86f, 0.24f}, FINAL_SLOWMO_SEC);

        // a close finish gets its own line
        bool close = false;
        if (isTeamMode(gs.battleMode)) {
            close = std::abs(gs.teamScore[0] - gs.teamScore[1]) <= 1;
        } else if (explicitWinner && gs.battleMode != BattleMode::LastManStanding && gs.battleMode != BattleMode::GunGame) {
            int second = -1;
            forEachFighter(gs, [&](const Fighter& f) {
                if (f.id != explicitWinner->id && !f.isSpectator) second = std::max(second, f.frags);
            });
            close = second >= 0 && explicitWinner->frags - second <= 1;
        }
        gs.pushSound(close ? SoundId::AnnounceWhatAFinish : SoundId::AnnounceFinalKill, 1.0f, 1.0f, 0.0f);
        return;
    }
    gs.finalPending = false;

    gs.playerWon = playerWon;
    gs.winnerName = winnerName;
    gs.screen = GameScreen::MatchOver;
    setupMapVote(gs);

    bool tourHandled = false;
    if (gs.battleMode == BattleMode::ArenaTour) {
        // Round points: frags + placement bonus (1st +5, 2nd +3, 3rd +1); totals carry across all 5 maps.
        struct Row { std::string name; int frags; };
        std::vector<Row> rows;
        forEachFighter(gs, [&](const Fighter& f) { rows.push_back({f.name, f.frags}); });
        std::stable_sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.frags > b.frags; });
        gs.tourRoundResult.clear();
        for (size_t i = 0; i < rows.size(); ++i) {
            int pts = rows[i].frags + (i == 0 ? 5 : i == 1 ? 3 : i == 2 ? 1 : 0);
            gs.tourRoundResult.push_back({rows[i].name, pts});
            auto it = std::find_if(gs.tourPoints.begin(), gs.tourPoints.end(),
                                   [&](const std::pair<std::string, int>& p) { return p.first == rows[i].name; });
            if (it != gs.tourPoints.end()) it->second += pts;
            else gs.tourPoints.push_back({rows[i].name, pts});
        }
        std::stable_sort(gs.tourPoints.begin(), gs.tourPoints.end(),
                         [](const std::pair<std::string, int>& a, const std::pair<std::string, int>& b) { return a.second > b.second; });
        gs.tourFinished = (gs.tourRound >= TOUR_ROUNDS - 1);
        std::string roundTag = "ROUND " + std::to_string(gs.tourRound + 1) + "/" + std::to_string(TOUR_ROUNDS);
        if (gs.tourFinished && !gs.tourPoints.empty()) {
            gs.winnerName = gs.tourPoints.front().first;
            gs.playerWon = (gs.winnerName == gs.player.name);
            if (gs.playerWon) {
                gs.player.xpEarnedMatch += 500;
                gs.setBanner("ARENA TOUR CHAMPION! (+500 XP)", {0.25f, 1.0f, 0.55f}, 7.0f);
                gs.pushSound(SoundId::AnnounceVictory, 1.0f, 1.0f, 0.0f);
            } else {
                gs.setBanner("TOUR CHAMPION: " + gs.winnerName, loseBannerCol, 7.0f);
                gs.pushSound(SoundId::AnnounceDefeat, 1.0f, 1.0f, 0.0f);
            }
        } else {
            if (playerWon) gs.player.xpEarnedMatch += 100;
            gs.setBanner(roundTag + " WON BY " + winnerName, playerWon ? Vec3{0.25f, 1.0f, 0.55f} : loseBannerCol, 6.0f);
            gs.pushSound(playerWon ? SoundId::AnnounceVictory : SoundId::AnnounceMatchPoint, 1.0f, 1.0f, 0.0f);
        }
        playerWon = gs.playerWon;
        tourHandled = true;
    }

    // Resolve winning Fighter metadata for Match Results 3D Victory Pose showcase!
    const Fighter* showcaseWinner = nullptr;
    if (gs.battleMode == BattleMode::ArenaTour && gs.tourFinished && !gs.tourPoints.empty()) {
        forEachFighter(gs, [&](const Fighter& f) {
            if (!showcaseWinner && f.name == gs.winnerName) showcaseWinner = &f;
        });
    }
    if (!showcaseWinner && explicitWinner) {
        showcaseWinner = explicitWinner;
    }
    if (!showcaseWinner) {
        forEachFighter(gs, [&](const Fighter& f) {
            if (!showcaseWinner && f.name == gs.winnerName) showcaseWinner = &f;
        });
    }
    if (!showcaseWinner && isTeamMode(gs.battleMode)) {
        int winTeam = (gs.teamScore[0] >= gs.teamScore[1]) ? 1 : 2;
        int bestFrags = -1;
        forEachFighter(gs, [&](const Fighter& f) {
            if (f.team == winTeam && f.frags > bestFrags) {
                bestFrags = f.frags;
                showcaseWinner = &f;
            }
        });
    }
    if (!showcaseWinner) {
        showcaseWinner = &gs.player;
    }
    gs.winnerFighterId = showcaseWinner->id;
    gs.winnerConfig = showcaseWinner->custom;
    if (gs.winnerConfig.callsign.empty()) {
        gs.winnerConfig.callsign = showcaseWinner->name;
    }

    if (tourHandled) {
        // banners already set above
    } else if (playerWon) {
        gs.player.xpEarnedMatch += 300;
        gs.setBanner("VICTORY! ARENA DOMINATED (+300 XP)", {0.25f, 1.0f, 0.55f}, 6.0f);
        gs.pushSound(SoundId::AnnounceVictory, 1.0f, 1.0f, 0.0f);
    } else {
        gs.setBanner("DEFEATED BY " + winnerName, loseBannerCol, 6.0f);
        gs.pushSound(SoundId::AnnounceDefeat, 1.0f, 1.0f, 0.0f);
    }

    recordMatchResult(gs, playerWon);
}

// Last Man Standing is normally decided by the final elimination. This covers the other way to end up
// alone: everyone else disconnected, was kicked or went to spectate.
void finishLmsIfAlone(GameState& gs) {
    if (gs.battleMode != BattleMode::LastManStanding || gs.screen != GameScreen::Playing) return;
    int remaining = 0;
    const Fighter* survivor = nullptr;
    forEachFighter(gs, [&](const Fighter& f) {
        if (f.isSpectator) return;
        ++remaining;
        survivor = &f;
    });
    gs.lmsMostFighters = std::max(gs.lmsMostFighters, remaining);
    if (gs.lmsMostFighters < 2 || remaining > 1) return;
    if (survivor) {
        finishMatch(gs, isLocalPlayer(gs, *survivor), survivor->name, survivor->accentColor, survivor);
    } else {
        finishMatch(gs, false, "NOBODY", {0.70f, 0.75f, 0.85f});
    }
}

} // namespace

void setupMapVote(GameState& gs) {
    gs.voteActive = false;
    gs.voteNum = 0;
    gs.myVote = -1;
    for (int& v : gs.fighterVote) v = -1;
    for (int& c : gs.voteCounts) c = 0;
    if (gs.battleMode == BattleMode::ArenaTour) return;   // the tour picks its own next map

    std::vector<int> pool;
    for (int m = 0; m < static_cast<int>(MapId::COUNT); ++m) {
        MapId id = static_cast<MapId>(m);
        if (id == gs.selectedMap) continue;
        if (isCtfMode(gs.battleMode) != isCtfOnlyMap(id)) continue;
        pool.push_back(m);
    }
    gs.voteMaps[0] = static_cast<int>(gs.selectedMap);
    gs.voteNum = 1;
    while (gs.voteNum < 3 && !pool.empty()) {
        int pick = static_cast<int>(gs.rand01() * static_cast<float>(pool.size())) % static_cast<int>(pool.size());
        gs.voteMaps[gs.voteNum++] = pool[pick];
        pool.erase(pool.begin() + pick);
    }
    gs.voteTimer = MAP_VOTE_SEC;
    gs.voteActive = true;
}

int updateMapVote(GameState& gs, float dt, bool forceEnd) {
    if (!gs.voteActive) return -1;
    // solo games wait for the player; online games count down so nobody is held up
    if (gs.netRole != NetRole::Offline) gs.voteTimer = std::max(0.0f, gs.voteTimer - dt);

    for (int& c : gs.voteCounts) c = 0;
    int humans = 0, voted = 0;
    auto count = [&](const Fighter& f) {
        if (f.isBot && !f.isRemoteHuman) return;
        if (f.id < 0 || f.id >= 8) return;
        ++humans;
        int v = gs.fighterVote[f.id];
        if (v >= 0 && v < gs.voteNum) { ++gs.voteCounts[v]; ++voted; }
    };
    count(gs.player);
    for (const auto& b : gs.bots) count(b);
    // dedicated server: the host "player" is not a person
    if (gs.player.isSpectator && gs.player.name == "SERVER_HOST") {
        --humans;
        if (gs.fighterVote[gs.player.id] >= 0) { --voted; --gs.voteCounts[gs.fighterVote[gs.player.id]]; }
    }

    bool over = forceEnd || gs.voteTimer <= 0.0f || (humans > 0 && voted >= humans);
    if (!over) return -1;
    int best = 0;
    for (int i = 1; i < gs.voteNum; ++i) {
        if (gs.voteCounts[i] > gs.voteCounts[best]) best = i;
    }
    // nobody voted: a dedicated server moves on to a new map, a player's own game plays the same map again
    if (voted == 0 && gs.player.name == "SERVER_HOST" && gs.voteNum > 1) best = 1;
    gs.voteActive = false;
    return gs.voteMaps[best];
}

namespace {

// Time ran out: the leader (or leading team) wins
void endMatchOnTime(GameState& gs) {
    if (gs.screen != GameScreen::Playing) return;
    if (isTeamMode(gs.battleMode)) {
        int red = gs.teamScore[0], blue = gs.teamScore[1];
        if (isCtfMode(gs.battleMode)) { red = gs.teamScore[0]; blue = gs.teamScore[1]; }
        int team = red >= blue ? 1 : 2;
        std::string name = red == blue ? "DRAW - RED TEAM (TIEBREAK)" : (team == 1 ? "RED TEAM" : "BLUE TEAM");
        Vec3 col = team == 1 ? Vec3{1.00f, 0.24f, 0.28f} : Vec3{0.18f, 0.70f, 1.00f};
        Fighter* best = nullptr;
        forEachFighter(gs, [&](Fighter& f) {
            if (f.team == team && (!best || f.frags > best->frags)) best = &f;
        });
        gs.pushFeed("TIME LIMIT REACHED", {1.0f, 0.78f, 0.22f});
        finishMatch(gs, gs.player.team == team, name, col, best);
        return;
    }
    Fighter* best = nullptr;
    forEachFighter(gs, [&](Fighter& f) {
        if (f.isSpectator && gs.battleMode != BattleMode::LastManStanding) return;
        int score = (gs.battleMode == BattleMode::LastManStanding) ? f.livesLeft * 1000 + f.frags
                  : (gs.battleMode == BattleMode::GunGame) ? f.gunGameTier * 1000 + f.frags
                  : f.frags;
        int bestScore = !best ? -1
                      : (gs.battleMode == BattleMode::LastManStanding) ? best->livesLeft * 1000 + best->frags
                      : (gs.battleMode == BattleMode::GunGame) ? best->gunGameTier * 1000 + best->frags
                      : best->frags;
        if (score > bestScore) best = &f;
    });
    if (!best) return;
    gs.pushFeed("TIME LIMIT REACHED", {1.0f, 0.78f, 0.22f});
    bool won = (best->id == gs.player.id) || (gs.battleMode == BattleMode::VsTeamBots && !best->isBot);
    finishMatch(gs, won, best->name, best->accentColor, best);
}

// ----------------------------------------------------------------------------
// Damage, Aegis Shield, Armor Absorption, Vampiric Heal, Medals & Match End
// ----------------------------------------------------------------------------

int applyDamage(GameState& gs, Fighter& victim, Fighter* attacker, int rawDamage,
                const Vec3& sourcePos, const DamageMeta& meta) {
    if (!victim.alive || victim.isSpectator || rawDamage <= 0) return 0;
    if (gs.finalSlowmo > 0.0f) return 0;

    // Fresh spawns cannot be hurt by other players for a moment
    if (victim.spawnProtect > 0.0f && attacker && attacker != &victim) {
        return 0;
    }

    // Prevent friendly fire between allies in team modes & VsTeamBots
    if (attacker && attacker != &victim && !gs.areEnemies(*attacker, victim)) {
        return 0;
    }

    // Headshots Only: body hits do nothing, every head hit kills
    if (gs.battleMode == BattleMode::HeadshotsOnly && attacker && attacker != &victim) {
        if (!meta.isHeadshot) {
            spawnBurst(gs, victim.centerPos(), 4, {0.75f, 0.80f, 0.90f}, 1.0f, 4.0f, 0.05f, 0.10f, 0.10f, 0.20f, 0.0f);
            return 0;
        }
        rawDamage = 999;
    }

    // Permanent Phase Dash grants brief 0.08s dodge grace against enemy attacks
    if (victim.blinkActiveTimer > 0.0f && attacker != &victim) {
        spawnBurst(gs, victim.centerPos(), 7, victim.custom.visorColor(), 2.0f, 7.0f, 0.09f, 0.16f, 0.15f, 0.30f, 0.0f);
        return 0;
    }

    // Easier bot difficulties deal less damage to human players.
    if (attacker && attacker->isBot && !victim.isBot && attacker != &victim) {
        static constexpr float BOT_DMG[7] = {0.32f, 0.42f, 0.50f, 0.60f, 0.72f, 0.86f, 1.0f};
        int di = std::clamp(static_cast<int>(gs.difficulty), 0, 6);
        rawDamage = std::max(1, static_cast<int>(std::lround(static_cast<float>(rawDamage) * BOT_DMG[di])));
    }

    // 1) Aegis Shield absorbs incoming damage FIRST before armor & health!
    int remainingDmg = rawDamage;
    if (victim.shieldHP > 0 && victim.shieldTimer > 0.0f) {
        int absorbed = std::min(victim.shieldHP, remainingDmg);
        victim.shieldHP -= absorbed;
        remainingDmg -= absorbed;
        spawnBurst(gs, victim.centerPos(), 7, {0.20f, 0.92f, 1.00f},
                   2.2f, 7.0f, 0.07f, 0.14f, 0.12f, 0.26f, 0.05f);
        if (victim.shieldHP <= 0) {
            victim.shieldHP = 0;
            victim.shieldTimer = 0.0f;
            spawnShockwave(gs, victim.centerPos(), {0.0f, 1.0f, 0.0f}, {0.20f, 0.92f, 1.00f}, 2.4f, 0.24f);
        }
    }

    // 2) Quake 2/3 style armor absorption: armor absorbs 66% of remaining damage
    int armorAbsorb = static_cast<int>(std::lround(static_cast<float>(remainingDmg) * 0.66f));
    armorAbsorb = std::min(armorAbsorb, victim.armor);
    int healthDmg = remainingDmg - armorAbsorb;

    victim.armor -= armorAbsorb;
    victim.health -= healthDmg;
    victim.timeSinceDamage = 0.0f;
    victim.regenCarry = 0.0f;

    victim.hitFlashTimer = 0.14f;
    victim.hurtFlashTimer = std::min(1.0f, victim.hurtFlashTimer + clampf(rawDamage / 55.0f, 0.22f, 0.85f));
    Vec3 fromSrc = sourcePos - victim.centerPos();
    if (lengthSq(fromSrc) > 1e-4f) {
        victim.lastHurtDir = normalize(fromSrc);
    }

    const bool victimIsLocal = isLocalPlayer(gs, victim);
    if (victimIsLocal) {
        gs.screenShake = std::max(gs.screenShake, clampf(rawDamage / 80.0f, 0.10f, 0.62f));
        gs.pushSound(SoundId::PlayerHurt, clampf(0.45f + rawDamage * 0.006f, 0.45f, 0.95f),
                     gs.randRange(0.92f, 1.08f), 0.0f);
    }

    bool killed = (victim.health <= 0);

    if (attacker && attacker != &victim) {
        attacker->damageDealt += rawDamage;

        // Vampiric Mutator: heal attacker by 35% of damage dealt (up to 150 HP)!
        if (gs.mutatorMode == MutatorMode::Vampiric && attacker->alive && attacker->health < 150) {
            int heal = std::max(1, static_cast<int>(std::lround(static_cast<float>(rawDamage) * 0.35f)));
            attacker->health = std::min(150, attacker->health + heal);
            spawnBurst(gs, attacker->centerPos(), 3, {0.95f, 0.18f, 0.42f},
                       1.0f, 3.8f, 0.06f, 0.11f, 0.14f, 0.30f, -0.15f);
        }

        // Quake damage-scaled hitbeep & hitmarker for local player.
        // CRITICAL: Headshot marker ONLY shown on headshot KILLS!
        if (isLocalPlayer(gs, *attacker)) {
            SoundId beep = SoundId::HitBeepLow;
            float beepVol = (rawDamage <= 13) ? 0.58f : 0.85f;
            if (rawDamage > 65) {
                beep = SoundId::HitBeepHigh;
            } else if (rawDamage >= 25) {
                beep = SoundId::HitBeepMid;
            }
            gs.pushSound(beep, beepVol, 1.0f, 0.0f);
            gs.hitmarkerTimer = 0.22f;
            gs.hitmarkerKill = killed;
            if (killed && meta.isHeadshot) {
                gs.headshotMarkerTimer = 0.45f;
                gs.pushSound(SoundId::HitBeepHigh, 0.78f, 1.38f, 0.0f);
            }
        }
    }

    if (killed) {
        bool victimHadQuad = (victim.quadTimer > 0.0f);

        victim.health = 0;
        victim.alive = false;
        victim.deaths++;
        victim.killStreak = 0;
        victim.multiKillCount = 0;
        victim.multiKillWindow = 0.0f;
        victim.respawnTimer = 2.2f;
        victim.isSlamming = false;
        victim.isSliding = false;
        victim.slideTimer = 0.0f;
        victim.isWallRiding = false;
        victim.wallRideTimer = 0.0f;
        victim.wallRideRoll = 0.0f;
        victim.grappleActive = false;
        victim.grappleTimer = 0.0f;
        victim.swordParryTimer = 0.0f;
        victim.inspectAnim = 0.0f;
        victim.slideBlowback = 0.0f;
        victim.lightningActive = false;
        victim.quadTimer = 0.0f;
        victim.shieldHP = 0;
        victim.shieldTimer = 0.0f;
        victim.heldActive = ActiveAbilityType::None;
        victim.activeCharges = 0;
        victim.activeUseCooldown = 0.0f;

        // Spawn attacker's equipped 3D Kill Effect!
        int killFx = (attacker && attacker != &victim) ? attacker->custom.killEffect : 0;
        spawnKillEffect(gs, victim, killFx);

        if (attacker && attacker != &victim) {
            attacker->frags++;
            attacker->killStreak++;

            const bool attackerIsLocal = isLocalPlayer(gs, *attacker);
            std::string skinUnlockMsg;
            if (attackerIsLocal) {
                if (attacker->killStreak > gs.profileStats.bestKillStreak) {
                    gs.profileStats.bestKillStreak = attacker->killStreak;
                }
                if (meta.hasWeaponType) {
                    int wIdx = static_cast<int>(meta.weaponType);
                    if (wIdx >= 0 && wIdx < WCOUNT) {
                        gs.profileStats.weaponKills[wIdx]++;
                        int wk = gs.profileStats.weaponKills[wIdx];
                        for (int s = 1; s < WEAPON_SKIN_COUNT; ++s) {
                            if (wk == WEAPON_SKIN_KILLS[s]) {
                                skinUnlockMsg = "SKIN UNLOCKED: " + std::string(WEAPON_SKIN_NAMES[s]) +
                                                " FOR " + std::string(WEAPON_TABLE[wIdx].name) + "!";
                                break;
                            }
                        }
                    }
                }
            }

            // Headshot kill counters (ONLY incremented on headshot KILLS!)
            if (meta.isHeadshot) {
                attacker->headshots++;
                if (attackerIsLocal) {
                    gs.profileStats.totalHeadshots++;
                }
            }

            // Track Multi-Kill window (4.2s)
            if (attacker->multiKillWindow > 0.0f) {
                attacker->multiKillCount++;
            } else {
                attacker->multiKillCount = 1;
            }
            attacker->multiKillWindow = 4.2f;

            // Track First Blood & Revenge
            bool isFirstBlood = !gs.firstBloodDone;
            if (isFirstBlood) {
                gs.firstBloodDone = true;
            }
            bool isRevenge = (attacker->lastKilledById == victim.id);
            if (isRevenge) {
                attacker->lastKilledById = -1;
            }
            victim.lastKilledById = attacker->id;

            // Determine headline Kill Medal, XP Bonus & Exact Spoken Narrator Line
            MedalType medal = MedalType::None;
            std::string medalLabel;
            Vec3 medalColor = {1.0f, 0.85f, 0.20f};
            int medalXP = 0;
            bool hasAnnouncer = false;
            SoundId announcerSnd = SoundId::AnnounceFirstBlood;

            // Comeback: was 4+ frags behind the leader this match and now leads alone
            bool isComeback = false;
            if (!isTeamMode(gs.battleMode) && gs.battleMode != BattleMode::GunGame &&
                gs.battleMode != BattleMode::LastManStanding && attacker->id >= 0 && attacker->id < 8) {
                int leader = 0, others = -1;
                forEachFighter(gs, [&](const Fighter& f) {
                    if (f.isSpectator) return;
                    leader = std::max(leader, f.frags);
                    if (f.id != attacker->id) others = std::max(others, f.frags);
                });
                if (gs.comebackDeficit[attacker->id] >= 4 && attacker->frags > others) {
                    isComeback = true;
                    gs.comebackDeficit[attacker->id] = 0;
                }
                forEachFighter(gs, [&](const Fighter& f) {
                    if (f.id >= 0 && f.id < 8) gs.comebackDeficit[f.id] = std::max(gs.comebackDeficit[f.id], leader - f.frags);
                });
            }

            if (meta.isCoreNuke) {
                medal = MedalType::CoreNuke;
                medalLabel = "CORE NUKE!";
                medalColor = {1.00f, 0.88f, 0.18f};
                medalXP = 0;
            } else if (isFirstBlood) {
                medal = MedalType::FirstBlood;
                medalLabel = "FIRST BLOOD!";
                medalColor = {1.00f, 0.18f, 0.24f};
                medalXP = 100;
                hasAnnouncer = true;
                announcerSnd = SoundId::AnnounceFirstBlood;
            } else if (attacker->killStreak == 8 || (attacker->killStreak > 8 && attacker->killStreak % 4 == 0)) {
                medal = MedalType::Godlike;
                medalLabel = "GODLIKE!";
                medalColor = {1.00f, 0.22f, 0.78f};
                medalXP = 150;
                hasAnnouncer = true;
                announcerSnd = SoundId::AnnounceGodlike;
            } else if (isComeback) {
                medal = MedalType::Comeback;
                medalLabel = "COMEBACK!";
                medalColor = {0.40f, 1.00f, 0.55f};
                medalXP = 150;
                hasAnnouncer = true;
                announcerSnd = SoundId::AnnounceComeback;
            } else if (attacker->killStreak == 10) {
                medal = MedalType::Rampage;
                medalLabel = "RAMPAGE!";
                medalColor = {1.00f, 0.30f, 0.30f};
                medalXP = 150;
                hasAnnouncer = true;
                announcerSnd = SoundId::AnnounceRampage;
            } else if (attacker->killStreak == 5) {
                medal = MedalType::Unstoppable;
                medalLabel = "UNSTOPPABLE!";
                medalColor = {1.00f, 0.44f, 0.14f};
                medalXP = 125;
                hasAnnouncer = true;
                announcerSnd = SoundId::AnnounceUnstoppable;
            } else if (attacker->multiKillCount >= 4) {
                medal = MedalType::MultiKill;
                medalLabel = "MULTI KILL!";
                medalColor = {1.00f, 0.24f, 0.56f};
                medalXP = 150;
                hasAnnouncer = true;
                announcerSnd = SoundId::AnnounceMultiKill;
            } else if (attacker->multiKillCount == 3) {
                medal = MedalType::TripleKill;
                medalLabel = "TRIPLE KILL!";
                medalColor = {1.00f, 0.48f, 0.14f};
                medalXP = 125;
                hasAnnouncer = true;
                announcerSnd = SoundId::AnnounceTripleKill;
            } else if (attacker->multiKillCount == 2) {
                medal = MedalType::DoubleKill;
                medalLabel = "DOUBLE KILL!";
                medalColor = {1.00f, 0.80f, 0.18f};
                medalXP = 75;
                hasAnnouncer = true;
                announcerSnd = SoundId::AnnounceDoubleKill;
            } else if (attacker->killStreak == 3) {
                medal = MedalType::KillingSpree;
                medalLabel = "KILLING SPREE!";
                medalColor = {1.00f, 0.62f, 0.20f};
                medalXP = 75;
                hasAnnouncer = true;
                announcerSnd = SoundId::AnnounceKillingSpree;
            } else if (meta.isHeadshot) {
                medal = MedalType::Headshot;
                medalLabel = "HEADSHOT!";
                medalColor = {1.00f, 0.30f, 0.22f};
                medalXP = 75;
                hasAnnouncer = true;
                announcerSnd = SoundId::AnnounceHeadshot;
            } else if (meta.isAirshot) {
                medal = MedalType::Airshot;
                medalLabel = "AIRSHOT!";
                medalColor = {1.00f, 0.88f, 0.20f};
                medalXP = 125;
                hasAnnouncer = true;
                announcerSnd = SoundId::AnnounceAirshot;
            } else if (meta.isBankShot) {
                medal = MedalType::BankShot;
                medalLabel = "BANK SHOT!";
                medalColor = {0.34f, 1.00f, 0.42f};
                medalXP = 75;
            } else if (victimHadQuad) {
                medal = MedalType::Denied;
                medalLabel = "DENIED!";
                medalColor = {0.86f, 0.30f, 1.00f};
                medalXP = 75;
            } else if (meta.hasWeaponType && meta.weaponType == WeaponType::Railgun) {
                medal = MedalType::RailSnipe;
                medalLabel = "RAIL SNIPE!";
                medalColor = {0.78f, 0.36f, 1.00f};
                medalXP = 75;
            } else if (attacker->isSliding) {
                medal = MedalType::SlideKill;
                medalLabel = "SLIDE KILL!";
                medalColor = {0.20f, 0.94f, 1.00f};
                medalXP = 75;
                hasAnnouncer = true;
                announcerSnd = SoundId::AnnounceSlideKill;
            } else if (isRevenge) {
                medal = MedalType::Revenge;
                medalLabel = "REVENGE!";
                medalColor = {1.00f, 0.38f, 0.20f};
                medalXP = 50;
                hasAnnouncer = true;
                announcerSnd = SoundId::AnnounceRevenge;
            }

            if (medal != MedalType::None && !meta.isCoreNuke) {
                attacker->medalsEarned++;
            }

            // Award Kill XP (+100 base + medal bonus)
            int killXP = 100 + medalXP;
            attacker->xpEarnedMatch += killXP;

            // Kill feed message
            std::string msg;
            Vec3 col = attacker->isBot ? attacker->accentColor : Vec3{0.30f, 1.0f, 0.65f};
            if (meta.isCoreNuke) {
                msg = attacker->name + " [CORE NUKE!] -> " + victim.name;
                col = {1.00f, 0.88f, 0.18f};
            } else if (meta.isReflected) {
                msg = attacker->name + " REFLECTED KILL! -> " + victim.name;
                col = {0.20f, 1.0f, 0.95f};
            } else if (medal != MedalType::None) {
                msg = attacker->name + " [" + medalLabel + "] -> " + victim.name;
                col = medalColor;
            } else if (std::strcmp(meta.cause, "SINGULARITY BFG") == 0 ||
                       std::strcmp(meta.cause, "SINGULARITY ARC") == 0) {
                msg = attacker->name + " VAPORIZED " + victim.name + " [NVA]";
                col = {1.0f, 0.22f, 0.72f};
            } else if (std::strcmp(meta.cause, "GRAV-SLAM") == 0) {
                msg = attacker->name + " GRAV-SLAM CRUSH! -> " + victim.name;
                col = {1.0f, 0.55f, 0.15f};
            } else {
                msg = attacker->name + " FRAGGED " + victim.name + " [" + std::string(meta.cause) + "]";
            }
            gs.pushFeed(msg, col);

            if (attackerIsLocal) {
                std::string wepShort = meta.weaponShort
                    ? std::string(meta.weaponShort)
                    : (meta.hasWeaponType ? std::string(WEAPON_TABLE[static_cast<int>(meta.weaponType)].shortName)
                                          : std::string("FRG"));

                int popupXP = meta.isCoreNuke ? (killXP + 150) : killXP;
                gs.triggerKillPopup(victim.name, wepShort, medal, medalLabel, medalColor, attacker->frags, popupXP);
                gs.pushSound(SoundId::KillConfirmPopup, 0.94f, 1.0f, 0.0f);
                gs.pushSound(SoundId::FragKill, 0.82f, 1.0f, 0.0f);

                if (hasAnnouncer) {
                    gs.pushSound(announcerSnd, 0.98f, 1.0f, 0.0f);
                }

                if (medal != MedalType::None) {
                    gs.setBanner(medalLabel, medalColor, 2.2f);
                } else if (meta.isReflected) {
                    gs.setBanner("REFLECTED FRAG!", {0.20f, 1.0f, 0.95f}, 2.0f);
                }

                // Celebratory gold banner & feed when unlocking a new Weapon Skin (5/15/30/50 kills)!
                if (!skinUnlockMsg.empty()) {
                    gs.setBanner(skinUnlockMsg, {1.00f, 0.88f, 0.20f}, 3.2f);
                    gs.pushFeed(skinUnlockMsg, {1.00f, 0.88f, 0.20f});
                    gs.pushSound(SoundId::AirshotChime, 0.96f, 1.22f, 0.0f);
                }
            } else if (victimIsLocal) {
                gs.pushSound(SoundId::FragDeath, 0.92f, 1.0f, 0.0f);
                gs.setBanner("FRAGGED BY " + attacker->name, attacker->accentColor, 1.9f);
                if (isFirstBlood) {
                    gs.pushSound(SoundId::AnnounceFirstBlood, 0.95f, 1.0f, 0.0f);
                }
                if (attacker->isBot) {
                    pushSpatialSound(gs, botVoiceForArchetype(attacker->archetype),
                                     attacker->centerPos(), 0.92f, gs.randRange(0.95f, 1.05f), 64.0f);
                }
            } else {
                pushSpatialSound(gs, SoundId::FragDeath, victim.centerPos(), 0.55f, 1.12f, 48.0f);
                if (isFirstBlood) {
                    gs.pushSound(SoundId::AnnounceFirstBlood, 0.95f, 1.0f, 0.0f);
                }
                if (attacker->isBot && gs.rand01() < 0.42f) {
                    pushSpatialSound(gs, botVoiceForArchetype(attacker->archetype),
                                     attacker->centerPos(), 0.72f, gs.randRange(0.94f, 1.06f), 54.0f);
                }
            }

            // Mode-specific win / scoring rules on enemy kill
            if (gs.screen == GameScreen::Playing) {
                if (gs.battleMode == BattleMode::TeamDeathmatch) {
                    if (attacker->team == 1 || attacker->team == 2) {
                        int tIdx = attacker->team - 1;
                        gs.teamScore[tIdx]++;
                        std::string teamName = (attacker->team == 1) ? "RED TEAM" : "BLUE TEAM";
                        Vec3 teamCol = (attacker->team == 1) ? Vec3{1.00f, 0.24f, 0.28f} : Vec3{0.18f, 0.70f, 1.00f};
                        if (gs.teamScore[tIdx] >= gs.fragLimit) {
                            bool won = (attacker->team == gs.player.team);
                            finishMatch(gs, won, teamName, teamCol, attacker);
                        } else if (!gs.matchPointAnnounced &&
                                   gs.teamScore[tIdx] >= std::max(1, gs.fragLimit - 2)) {
                            gs.matchPointAnnounced = true;
                            gs.pushSound(SoundId::AnnounceMatchPoint, 1.0f, 1.0f, 0.0f);
                            gs.pushFeed("MATCH POINT! " + teamName + " NEEDS " +
                                        std::to_string(gs.fragLimit - gs.teamScore[tIdx]) + " MORE!",
                                        {1.00f, 0.34f, 0.22f});
                        }
                    }
                } else if (gs.battleMode == BattleMode::GunGame) {
                    // Melee/Katana kill demotes victim by 1 tier!
                    if ((meta.isMelee || (meta.hasWeaponType && meta.weaponType == WeaponType::Sword)) &&
                        victim.gunGameTier > 0) {
                        victim.gunGameTier = std::max(0, victim.gunGameTier - 1);
                        gs.pushFeed(victim.name + " DEMOTED TO TIER " +
                                    std::to_string(victim.gunGameTier + 1) + "/12!",
                                    {1.00f, 0.35f, 0.25f});
                        if (victimIsLocal) {
                            gs.setBanner("DEMOTED! TIER " + std::to_string(victim.gunGameTier + 1) + "/12",
                                         {1.00f, 0.28f, 0.24f}, 2.2f);
                        }
                    }

                    // Attacker advances tier; killing at Tier 11 (Rift Katana) wins the match!
                    if (attacker->gunGameTier >= WCOUNT - 1) {
                        finishMatch(gs, attackerIsLocal, attacker->name, attacker->accentColor, attacker);
                    } else {
                        attacker->gunGameTier++;
                        applyGunGameLoadout(*attacker);
                        const WeaponStats& nextWs = WEAPON_TABLE[static_cast<int>(GUN_GAME_ORDER[attacker->gunGameTier])];
                        std::string tierLabel = "TIER " + std::to_string(attacker->gunGameTier + 1) + "/12: " +
                                                std::string(nextWs.name);
                        if (attackerIsLocal) {
                            gs.setBanner(tierLabel, {1.00f, 0.88f, 0.22f}, 2.2f);
                            gs.pushFeed(tierLabel, {1.00f, 0.88f, 0.22f});
                            gs.pushSound(SoundId::AirshotChime, 0.88f, 1.16f, 0.0f);
                        } else {
                            gs.pushFeed(attacker->name + " -> " + tierLabel, attacker->accentColor);
                        }
                        if (!gs.matchPointAnnounced && attacker->gunGameTier == WCOUNT - 1) {
                            gs.matchPointAnnounced = true;
                            gs.pushSound(SoundId::AnnounceMatchPoint, 1.0f, 1.0f, 0.0f);
                            gs.pushFeed("FINAL TIER! " + attacker->name + " HAS THE RIFT KATANA!",
                                        {1.00f, 0.34f, 0.22f});
                        }
                    }
                } else if (!isCtfMode(gs.battleMode) && gs.battleMode != BattleMode::LastManStanding) {
                    // FFA, VsTeamBots, ArenaTour: frag-limit win
                    if (attacker->frags >= gs.fragLimit) {
                        bool won = attackerIsLocal || (gs.battleMode == BattleMode::VsTeamBots && !attacker->isBot);
                        finishMatch(gs, won, attacker->name, attacker->accentColor, attacker);
                    } else if (!gs.matchPointAnnounced &&
                               attacker->frags >= std::max(1, gs.fragLimit - 2)) {
                        gs.matchPointAnnounced = true;
                        gs.pushSound(SoundId::AnnounceMatchPoint, 1.0f, 1.0f, 0.0f);
                        gs.pushFeed("MATCH POINT! " + attacker->name + " NEEDS " +
                                    std::to_string(gs.fragLimit - attacker->frags) + " MORE!",
                                    {1.00f, 0.34f, 0.22f});
                    }
                }
            }
        } else {
            // Self-frag / environmental hazard death
            victim.frags = std::max(0, victim.frags - 1);
            if (std::strcmp(meta.cause, "FELL INTO THE VOID") == 0) {
                gs.pushFeed(victim.name + " FELL INTO THE VOID", {0.72f, 0.42f, 1.0f});
                if (victimIsLocal) {
                    gs.setBanner("FELL INTO THE VOID", {0.72f, 0.42f, 1.0f}, 1.8f);
                }
            } else {
                gs.pushFeed(victim.name + " SELF-FRAGGED [" + std::string(meta.cause) + "]", {1.0f, 0.42f, 0.20f});
            }
            if (victimIsLocal) {
                gs.pushSound(SoundId::FragDeath, 0.90f, 1.0f, 0.0f);
            }
        }

        // Last Man Standing: decrement victim lives on ANY death; eliminate at 0 lives!
        if (gs.battleMode == BattleMode::LastManStanding && gs.screen == GameScreen::Playing) {
            victim.livesLeft = std::max(0, victim.livesLeft - 1);
            if (victim.livesLeft <= 0) {
                victim.isSpectator = true;
                victim.alive = false;
                victim.respawnTimer = 9999.0f;
                gs.pushFeed(victim.name + " ELIMINATED!", {1.00f, 0.26f, 0.24f});
                if (victimIsLocal) {
                    gs.setBanner("ELIMINATED! SPECTATING", {1.00f, 0.26f, 0.24f}, 3.0f);
                }

                int totalParticipants = 1 + static_cast<int>(gs.bots.size());
                int remaining = 0;
                Fighter* survivor = nullptr;
                forEachFighter(gs, [&](Fighter& cand) {
                    if (!cand.isSpectator) {
                        remaining++;
                        survivor = &cand;
                    }
                });
                if (victimIsLocal && survivor) {
                    gs.spectateTargetId = survivor->id;
                }
                if (totalParticipants >= 2 && remaining == 1 && survivor) {
                    finishMatch(gs, isLocalPlayer(gs, *survivor), survivor->name, survivor->accentColor, survivor);
                } else if (totalParticipants >= 2 && remaining == 0) {
                    Fighter* winF = (attacker && attacker != &victim) ? attacker : &gs.player;
                    finishMatch(gs, isLocalPlayer(gs, *winF), winF->name, winF->accentColor, winF);
                } else if (!gs.matchPointAnnounced && totalParticipants >= 2 && remaining == 2) {
                    gs.matchPointAnnounced = true;
                    gs.pushSound(SoundId::AnnounceMatchPoint, 1.0f, 1.0f, 0.0f);
                    gs.pushFeed("FINAL TWO FIGHTERS REMAINING!", {1.00f, 0.34f, 0.22f});
                }
            } else if (victimIsLocal) {
                gs.pushFeed("LIVES REMAINING: " + std::to_string(victim.livesLeft), {1.00f, 0.78f, 0.22f});
            }
        }
    }

    return rawDamage;
}

// ----------------------------------------------------------------------------
// Splash Explosions (Rockets, Grenades, Plasma, Flak Shards, Singularity Nova)
// ----------------------------------------------------------------------------

void triggerExplosion(GameState& gs, const Vec3& impactPos, const Projectile& proj,
                      Fighter* skipDirectVictim) {
    Fighter* shooter = gs.getFighterById(proj.ownerId);
    const WeaponStats& stats = WEAPON_TABLE[static_cast<int>(proj.type)];
    const bool isRocket  = (proj.type == WeaponType::Rocket);
    const bool isGrenade = (proj.type == WeaponType::Grenade);
    const bool isFlak    = (proj.type == WeaponType::Flak);
    const bool isNova    = (proj.type == WeaponType::Nova);
    const bool isBank    = hasProjectileBounced(proj);
    const float quadMult = proj.boostedQuad ? QUAD_MULT : 1.0f;

    if (isNova) {
        spawnBurst(gs, impactPos, 44, {1.0f, 0.18f, 0.72f}, 5.0f, 19.0f, 0.18f, 0.44f, 0.35f, 0.85f, 0.15f);
        spawnBurst(gs, impactPos, 22, {0.72f, 0.30f, 1.0f}, 3.0f, 13.0f, 0.14f, 0.32f, 0.22f, 0.60f, 0.05f);
        spawnBurst(gs, impactPos, 14, {1.0f, 0.85f, 1.0f},  2.0f, 9.0f,  0.12f, 0.26f, 0.14f, 0.34f, 0.0f);
        spawnShockwave(gs, impactPos, {0.0f, 1.0f, 0.0f}, {1.0f, 0.18f, 0.68f}, stats.splashRadius, 0.56f);
        spawnShockwave(gs, impactPos, {0.707f, 0.707f, 0.0f}, {0.65f, 0.28f, 1.0f}, stats.splashRadius * 0.88f, 0.48f);
        pushSpatialSound(gs, SoundId::NovaExplode, impactPos, 1.0f, gs.randRange(0.92f, 1.04f), 68.0f);

        float distToPlayer = length(impactPos - gs.player.centerPos());
        if (distToPlayer < 22.0f) {
            float shake = clampf((1.0f - distToPlayer / 22.0f) * 0.95f, 0.0f, 0.95f);
            gs.screenShake = std::max(gs.screenShake, shake);
        }
    } else if (isGrenade) {
        spawnBurst(gs, impactPos, 26, {0.42f, 1.00f, 0.28f}, 4.0f, 15.0f, 0.14f, 0.34f, 0.24f, 0.62f, 0.32f);
        spawnBurst(gs, impactPos, 16, {1.00f, 0.62f, 0.14f}, 3.0f, 11.5f, 0.11f, 0.26f, 0.16f, 0.40f, 0.18f);
        spawnShockwave(gs, impactPos, {0.0f, 1.0f, 0.0f},
                       proj.boostedQuad ? Vec3{0.85f, 0.30f, 1.0f} : Vec3{0.46f, 1.00f, 0.28f},
                       stats.splashRadius, 0.38f);
        pushSpatialSound(gs, SoundId::RocketExplode, impactPos, 1.0f, gs.randRange(0.88f, 1.02f), 54.0f);

        float distToPlayer = length(impactPos - gs.player.centerPos());
        if (distToPlayer < 13.5f) {
            float shake = clampf((1.0f - distToPlayer / 13.5f) * 0.58f, 0.0f, 0.58f);
            gs.screenShake = std::max(gs.screenShake, shake);
        }
    } else if (isRocket) {
        spawnBurst(gs, impactPos, 28, {1.0f, 0.50f, 0.12f}, 4.0f, 14.5f, 0.14f, 0.34f, 0.25f, 0.65f, 0.30f);
        spawnBurst(gs, impactPos, 12, {1.0f, 0.92f, 0.45f}, 2.0f, 8.0f,  0.10f, 0.22f, 0.12f, 0.32f, 0.05f);
        spawnShockwave(gs, impactPos, {0.0f, 1.0f, 0.0f},
                       proj.boostedQuad ? Vec3{0.85f, 0.30f, 1.0f} : Vec3{1.0f, 0.48f, 0.12f},
                       stats.splashRadius, 0.36f);
        pushSpatialSound(gs, SoundId::RocketExplode, impactPos, 1.0f, gs.randRange(0.92f, 1.08f), 50.0f);

        float distToPlayer = length(impactPos - gs.player.centerPos());
        if (distToPlayer < 12.0f) {
            float shake = clampf((1.0f - distToPlayer / 12.0f) * 0.55f, 0.0f, 0.55f);
            gs.screenShake = std::max(gs.screenShake, shake);
        }
    } else if (isFlak) {
        spawnBurst(gs, impactPos, 10, {1.0f, 0.54f, 0.14f}, 2.5f, 9.0f, 0.07f, 0.16f, 0.12f, 0.30f, 0.35f);
        spawnShockwave(gs, impactPos, {0.0f, 1.0f, 0.0f}, {1.0f, 0.56f, 0.14f}, stats.splashRadius, 0.18f);
        pushSpatialSound(gs, SoundId::FlakBounce, impactPos, 0.46f, gs.randRange(0.76f, 0.94f), 32.0f);
    } else {
        // Plasma splash
        spawnBurst(gs, impactPos, 12, {0.18f, 0.92f, 1.0f}, 2.5f, 8.5f, 0.08f, 0.18f, 0.14f, 0.34f, 0.15f);
        spawnShockwave(gs, impactPos, {0.0f, 1.0f, 0.0f}, {0.18f, 0.92f, 1.0f}, stats.splashRadius, 0.20f);
    }

    const bool heavyExplosive = (isRocket || isGrenade || isNova);

    forEachFighter(gs, [&](Fighter& target) {
        if (!target.alive || &target == skipDirectVictim) return;

        bool isSelf = (shooter && &target == shooter);
        if (!isSelf && shooter && !gs.areEnemies(*shooter, target)) return;

        float dist = distancePointToFighterAABB(impactPos, target);
        if (dist > stats.splashRadius) return;

        float frac = clampf(1.0f - dist / stats.splashRadius, 0.0f, 1.0f);
        float splashScale = heavyExplosive ? frac : (0.65f * frac);
        float dmgF = static_cast<float>(stats.damage) * splashScale * quadMult;

        if (isSelf) {
            dmgF *= 0.42f;
            float maxSelf = 8.0f;
            if (isRocket)       maxSelf = proj.boostedQuad ? 44.0f : 38.0f;
            else if (isGrenade) maxSelf = proj.boostedQuad ? 44.0f : 36.0f;
            else if (isNova)    maxSelf = proj.boostedQuad ? 52.0f : 44.0f;
            else if (isFlak)    maxSelf = 6.0f;
            dmgF = std::min(dmgF, maxSelf);
        }

        Vec3 delta = target.centerPos() - impactPos;
        if (lengthSq(delta) < 1e-4f) {
            delta = {0.0f, 1.0f, 0.0f};
        }
        Vec3 pushDir = normalize(delta);

        if (heavyExplosive && isSelf) {
            // Generous upward bias for effortless Quake rocket/grenade jumps
            if (target.centerPos().y >= impactPos.y - 0.45f) {
                pushDir.y = std::max(pushDir.y, 0.58f);
                pushDir = normalize(pushDir);
            }
            float kb = stats.knockback * (0.42f + 0.72f * frac);
            target.vel += pushDir * kb;
            if (frac > 0.20f && pushDir.y > 0.15f) {
                target.onGround = false;
            }
        } else {
            float kb = stats.knockback * (0.30f + 0.70f * frac);
            float lift = isNova ? (6.5f * frac) : ((isRocket || isGrenade) ? 2.8f * frac : 0.6f * frac);
            target.vel += pushDir * kb + Vec3{0.0f, lift, 0.0f};
            if (heavyExplosive && frac > 0.30f) {
                target.onGround = false;
            }
        }

        int dmg = static_cast<int>(std::lround(dmgF));
        if (dmg > 0) {
            DamageMeta meta;
            meta.weaponType = proj.type;
            meta.hasWeaponType = true;
            meta.isReflected = proj.reflected;
            meta.isBankShot = isBank;
            if (isNova) {
                meta.cause = proj.reflected ? "REFLECTED NOVA" : "SINGULARITY BFG";
            } else if (isGrenade) {
                meta.cause = proj.reflected ? "REFLECTED GRENADE" : "LOBBER GRENADE";
            } else if (isRocket) {
                meta.cause = proj.reflected ? "REFLECTED ROCKET" : "HELLBORE ROCKET";
            } else if (isFlak) {
                meta.cause = proj.reflected ? "REFLECTED FLAK" : "FLAK-SHREDDER";
            } else {
                meta.cause = proj.reflected ? "REFLECTED PLASMA" : "CRYO-PLASMA";
            }
            applyDamage(gs, target, shooter, dmg, impactPos, meta);
        }
    });
}

// ----------------------------------------------------------------------------
// Weapon Combos ("Tech Plays"): CORE NUKE Detonation
// ----------------------------------------------------------------------------

int findCoreNukeProjectile(const GameState& gs, const Vec3& origin, const Vec3& dir,
                           float maxDist, float& outProjT) {
    int bestIdx = -1;
    float bestT = maxDist;
    for (size_t i = 0; i < gs.projectiles.size(); ++i) {
        const Projectile& p = gs.projectiles[i];
        if (p.type != WeaponType::Rocket && p.type != WeaponType::Grenade && p.type != WeaponType::Nova) {
            continue;
        }
        Vec3 toP = p.pos - origin;
        float t = dot(toP, dir);
        if (t <= 0.1f || t >= bestT) continue;
        Vec3 closest = origin + dir * t;
        float perpDist = length(p.pos - closest);
        if (perpDist <= 0.85f) {
            bestT = t;
            bestIdx = static_cast<int>(i);
        }
    }
    outProjT = bestT;
    return bestIdx;
}

void triggerCoreNukeExplosion(GameState& gs, const Vec3& nukePos, const Projectile& proj, Fighter& shooter) {
    const WeaponStats& pStats = WEAPON_TABLE[static_cast<int>(proj.type)];
    const float nukeRadius = std::max(10.5f, pStats.splashRadius * 2.0f);
    const float quadMult = (shooter.quadTimer > 0.0f || proj.boostedQuad) ? QUAD_MULT : 1.0f;

    // Dual golden + white ShockwaveRings + massive thermonuclear particle burst
    spawnShockwave(gs, nukePos, {0.0f, 1.0f, 0.0f}, {1.00f, 0.84f, 0.18f}, nukeRadius, 0.62f);
    spawnShockwave(gs, nukePos, {0.60f, 0.80f, 0.0f}, {1.00f, 0.98f, 0.92f}, nukeRadius * 0.92f, 0.52f);
    spawnBurst(gs, nukePos, 48, {1.00f, 0.84f, 0.16f}, 5.5f, 22.0f, 0.18f, 0.44f, 0.35f, 0.90f, 0.18f);
    spawnBurst(gs, nukePos, 28, {1.00f, 0.98f, 0.92f}, 3.5f, 15.0f, 0.14f, 0.32f, 0.22f, 0.55f, 0.05f);
    spawnBurst(gs, nukePos, 24, {1.00f, 0.45f, 0.10f}, 4.0f, 18.0f, 0.15f, 0.36f, 0.30f, 0.78f, 0.35f,
               {0.0f, 4.0f, 0.0f});

    pushSpatialSound(gs, SoundId::CoreNukeExplode, nukePos, 1.0f, 1.0f, 84.0f);
    gs.pushSound(SoundId::AnnounceCoreNuke, 1.0f, 1.0f, 0.0f);

    float distToPlayer = length(nukePos - gs.player.centerPos());
    if (distToPlayer < 26.0f) {
        float shake = clampf((1.0f - distToPlayer / 26.0f) * 1.0f, 0.20f, 1.0f);
        gs.screenShake = std::max(gs.screenShake, shake);
    }

    // Award MedalType::CoreNuke ("CORE NUKE!", +150 XP) to combo shooter
    shooter.shotsHit++;
    shooter.medalsEarned++;
    shooter.xpEarnedMatch += 150;
    gs.pushFeed(shooter.name + " DETONATED A CORE NUKE! (+150 XP)", {1.00f, 0.88f, 0.20f});
    if (isLocalPlayer(gs, shooter)) {
        gs.setBanner("CORE NUKE! +150 XP", {1.00f, 0.88f, 0.20f}, 2.6f);
    }

    forEachFighter(gs, [&](Fighter& target) {
        if (!target.alive) return;
        bool isSelf = (&target == &shooter);
        if (!isSelf && !gs.areEnemies(shooter, target)) return;

        float dist = distancePointToFighterAABB(nukePos, target);
        if (dist > nukeRadius) return;

        float frac = clampf(1.0f - dist / nukeRadius, 0.0f, 1.0f);
        float dmgF = 175.0f * frac * quadMult;
        if (isSelf) {
            dmgF = std::min(dmgF * 0.35f, 48.0f);
        }

        Vec3 delta = target.centerPos() - nukePos;
        if (lengthSq(delta) < 1e-4f) {
            delta = {0.0f, 1.0f, 0.0f};
        }
        Vec3 pushDir = normalize(delta);
        float kb = 24.0f * (0.35f + 0.65f * frac);
        target.vel += pushDir * kb + Vec3{0.0f, 8.5f * frac, 0.0f};
        if (frac > 0.15f) {
            target.onGround = false;
        }

        int dmg = static_cast<int>(std::lround(dmgF));
        if (dmg > 0) {
            DamageMeta meta;
            meta.cause = "CORE NUKE";
            meta.weaponShort = "NUK";
            meta.weaponType = shooter.weapon;
            meta.hasWeaponType = true;
            meta.isCoreNuke = true;
            applyDamage(gs, target, &shooter, dmg, nukePos, meta);
        }
    });
}

// ----------------------------------------------------------------------------
// Weapons: Switching & Firing (All 10 Distinct Weapons!)
// ----------------------------------------------------------------------------

void handleWeaponSwitch(GameState& gs, Fighter& f, const PlayerInput& in) {
    if (gs.battleMode == BattleMode::GunGame || isInstagibActive(gs)) {
        return;
    }

    int cur = static_cast<int>(f.weapon);
    int desired = cur;

    if (in.weaponSelect >= 0 && in.weaponSelect < WCOUNT) {
        if (f.hasWeapon[in.weaponSelect]) {
            desired = in.weaponSelect;
        }
    } else if (in.weaponWheel != 0) {
        int step = (in.weaponWheel > 0) ? 1 : -1;
        for (int tries = 1; tries <= WCOUNT; ++tries) {
            int cand = (cur + step * tries + WCOUNT * 4) % WCOUNT;
            if (f.hasWeapon[cand]) {
                desired = cand;
                break;
            }
        }
    } else if (in.quickSwap) {
        int prevIdx = static_cast<int>(f.prevWeapon);
        if (prevIdx >= 0 && prevIdx < WCOUNT && f.hasWeapon[prevIdx]) {
            desired = prevIdx;
        }
    }

    if (desired != cur && f.hasWeapon[desired]) {
        f.prevWeapon = f.weapon;
        f.weapon = static_cast<WeaponType>(desired);
        f.weaponSwitchAnim = 1.0f;
        f.inspectAnim = 0.0f;
        f.fireCooldown = std::max(f.fireCooldown, 0.14f);
        f.lightningActive = false;
        if (isLocalPlayer(gs, f)) {
            gs.pushSound(SoundId::WeaponSwitch, 0.55f, 1.0f, 0.0f);
        }
    }
}

void ensureHasAmmoOrSwitch(GameState& gs, Fighter& f) {
    if (gs.battleMode == BattleMode::GunGame) {
        int tier = std::clamp(f.gunGameTier, 0, WCOUNT - 1);
        WeaponType wt = GUN_GAME_ORDER[tier];
        int idx = static_cast<int>(wt);
        if (!f.hasWeapon[idx] || f.weapon != wt) {
            applyGunGameLoadout(f);
        }
        f.ammo[idx] = (wt == WeaponType::Sword) ? 1 : WEAPON_TABLE[idx].maxAmmo;
        return;
    }

    if (isInstagibActive(gs)) {
        int rIdx = static_cast<int>(WeaponType::Railgun);
        f.hasWeapon.fill(false);
        f.hasWeapon[rIdx] = true;
        f.ammo[rIdx] = 999;
        f.weapon = WeaponType::Railgun;
        return;
    }

    if (gs.battleMode == BattleMode::HeadshotsOnly) {
        // unlimited ammo for the two head-hunting guns
        f.ammo[static_cast<int>(WeaponType::DesertEagle)] = 999;
        f.ammo[static_cast<int>(WeaponType::Railgun)] = 999;
        if (f.weapon != WeaponType::DesertEagle && f.weapon != WeaponType::Railgun) f.weapon = WeaponType::DesertEagle;
        return;
    }

    int cur = static_cast<int>(f.weapon);
    if (f.hasWeapon[cur] && f.ammo[cur] >= WEAPON_TABLE[cur].ammoPerShot) return;

    // Auto-switch priority across all 10 owned weapons
    static constexpr int priority[WCOUNT] = {2, 8, 5, 4, 6, 7, 3, 1, 10, 0, 9, 11};
    for (int w : priority) {
        if (f.hasWeapon[w] && f.ammo[w] >= WEAPON_TABLE[w].ammoPerShot) {
            f.prevWeapon = f.weapon;
            f.weapon = static_cast<WeaponType>(w);
            f.weaponSwitchAnim = 1.0f;
            f.fireCooldown = std::max(f.fireCooldown, 0.16f);
            f.lightningActive = false;
            if (isLocalPlayer(gs, f)) {
                gs.pushSound(SoundId::WeaponSwitch, 0.55f, 0.90f, 0.0f);
            }
            return;
        }
    }

    // Emergency ammo fallback if completely dry across all owned weapons
    int pulseIdx = static_cast<int>(WeaponType::PulseRifle);
    f.hasWeapon[pulseIdx] = true;
    f.ammo[pulseIdx] = 30;
    f.weapon = WeaponType::PulseRifle;
    f.weaponSwitchAnim = 1.0f;
    if (isLocalPlayer(gs, f)) {
        gs.pushFeed("EMERGENCY CELLS SYNTHESIZED (+30 SMG)", {0.95f, 0.85f, 0.35f});
    }
}

Vec3 safeProjectileSpawnPos(const ArenaMap& map, const Fighter& f, const Vec3& aimDir) {
    Vec3 eye = f.eyePos();
    Vec3 right = rightDir(f.yaw);
    Vec3 desired = eye + aimDir * 0.62f + right * 0.12f - Vec3{0.0f, 0.12f, 0.0f};
    Vec3 toDesired = desired - eye;
    float d = length(toDesired);
    if (d < 1e-4f) return eye;
    RayHit hit = raycastMap(map, eye, toDesired / d, d + 0.12f);
    if (hit.hit) {
        return eye + (toDesired / d) * std::max(0.05f, hit.dist - 0.16f);
    }
    return desired;
}

struct LightningRayResult {
    Vec3 endPoint;
    Fighter* hitEnemy = nullptr;
};

LightningRayResult traceLightningBeam(GameState& gs, const Fighter& shooter,
                                      const Vec3& eye, const Vec3& aimDir) {
    constexpr float maxRange = 21.0f;
    RayHit mapHit = raycastMap(gs.map, eye, aimDir, maxRange);
    float bestDist = mapHit.hit ? mapHit.dist : maxRange;

    LightningRayResult res;
    res.endPoint = mapHit.hit ? mapHit.point : (eye + aimDir * maxRange);
    res.hitEnemy = nullptr;

    forEachFighter(gs, [&](Fighter& cand) {
        if (!cand.alive || !gs.areEnemies(shooter, cand)) return;
        float d = raycastFighterCylinder(eye, aimDir, cand, bestDist, 0.58f);
        if (d >= 0.0f && d < bestDist) {
            bestDist = d;
            res.hitEnemy = &cand;
            res.endPoint = eye + aimDir * d;
        }
    });

    return res;
}

// Rift Katana parry window: deflect enemy projectiles within 2.6m in front back at their owner at 1.35x speed!
void tryKatanaParry(GameState& gs, Fighter& f) {
    if (!f.alive || f.isSpectator || f.swordParryTimer <= 0.0f) return;
    Vec3 eye = f.eyePos();
    Vec3 look = forwardDir(f.yaw, f.pitch);
    bool parriedAny = false;

    for (auto& p : gs.projectiles) {
        if (p.ownerId == f.id) continue;
        Fighter* origOwner = gs.getFighterById(p.ownerId);
        if (origOwner && !gs.areEnemies(f, *origOwner)) continue;

        Vec3 toP = p.pos - eye;
        float d = length(toP);
        if (d <= 2.6f && (d < 0.95f || dot(toP / std::max(d, 1e-4f), look) > 0.12f)) {
            p.ownerId = f.id;
            p.reflected = true;
            float spd = length(p.vel) * 1.35f;
            Vec3 reflDir = look;
            if (origOwner && origOwner->alive && !origOwner->isSpectator) {
                Vec3 toOwner = origOwner->centerPos() - p.pos;
                float dOwner = length(toOwner);
                if (dOwner > 1e-4f) {
                    reflDir = toOwner / dOwner;
                }
            }
            p.vel = reflDir * spd;
            p.life = std::max(p.life, 3.8f);
            parriedAny = true;

            spawnBurst(gs, p.pos, 16, {0.45f, 0.96f, 1.00f},
                       3.0f, 11.0f, 0.07f, 0.16f, 0.14f, 0.34f, 0.15f);
            spawnShockwave(gs, p.pos, reflDir, {0.45f, 0.96f, 1.00f}, 2.2f, 0.22f);
        }
    }

    if (parriedAny) {
        pushSpatialSound(gs, SoundId::RepulsorReflect, eye, 1.0f, 1.18f, 46.0f);
        if (isLocalPlayer(gs, f)) {
            gs.setBanner("KATANA PARRY!", {0.45f, 0.96f, 1.00f}, 1.8f);
        }
        gs.pushFeed(f.name + " PARRIED A PROJECTILE!", {0.45f, 0.96f, 1.00f});
    }
}

// Short-range frontal melee (quick bash on mouse side button, or the Rift Katana's lunge + parry cleave).
void performMelee(GameState& gs, Fighter& f, int damage, float range, bool isSword) {
    Vec3 eye = f.eyePos();
    Vec3 aim = forwardDir(f.yaw, f.pitch);
    f.meleeAnim = 1.0f;
    f.inspectAnim = 0.0f;

    if (isSword) {
        // Alternate diagonal slash combo & open 0.18s projectile parry window!
        f.swordCombo = 1 - f.swordCombo;
        f.swordParryTimer = 0.18f;

        // Snappy forward blade-lunge impulse (+6.5 m/s along forwardFlat(yaw) within cap!)
        Vec3 lungeDir = forwardFlat(f.yaw);
        float lungeCap = (isHyperSpeedActive(gs) ? MAX_HASTE_SPEED : MAX_AIR_SPEED) * 0.85f;
        float curProj = f.vel.x * lungeDir.x + f.vel.z * lungeDir.z;
        if (curProj < lungeCap) {
            float add = std::min(6.5f, lungeCap - curProj);
            f.vel.x += lungeDir.x * add;
            f.vel.z += lungeDir.z * add;
            if (!f.onGround) {
                f.vel.y = std::max(f.vel.y, 1.6f);
            }
        }

        // Immediate parry check on swing frame!
        tryKatanaParry(gs, f);

        pushSpatialSound(gs, SoundId::SwordSlash, eye, 0.90f,
                         (f.swordCombo == 0) ? gs.randRange(0.96f, 1.04f) : gs.randRange(1.06f, 1.14f), 34.0f);
    }

    float quadMult = (f.quadTimer > 0.0f) ? QUAD_MULT : 1.0f;
    Vec3 col = isSword ? Vec3{0.45f, 0.96f, 1.00f} : Vec3{1.0f, 0.9f, 0.7f};

    bool hitAny = false;
    if (isSword) {
        // Generous Rift Katana cleave arc (85 base, 130 on head/backstab cleave!)
        Vec3 attackerFwd = forwardFlat(f.yaw);
        forEachFighter(gs, [&](Fighter& cand) {
            if (!cand.alive || cand.isSpectator || &cand == &f || !gs.areEnemies(f, cand)) return;
            Vec3 to = cand.centerPos() - eye;
            float d = distancePointToFighterAABB(eye, cand);
            if (d > range) return;
            float len = length(to);
            if (len > 1e-3f && dot(to / len, aim) < 0.35f) return;
            if (!hasLineOfSight(gs.map, eye, cand.centerPos())) return;

            hitAny = true;
            f.shotsHit++;
            Vec3 hitPt = eye + aim * std::max(0.35f, d);
            bool headCleave = isHeadHit(cand, hitPt);
            Vec3 toFlat = {cand.pos.x - f.pos.x, 0.0f, cand.pos.z - f.pos.z};
            float flatLen = lengthXZ(toFlat);
            Vec3 candFwd = forwardFlat(cand.yaw);
            bool backstab = (flatLen > 0.1f) &&
                            (dot(candFwd, attackerFwd) > 0.45f) &&
                            (dot(toFlat / flatLen, candFwd) > 0.25f);

            int baseDmg = (headCleave || backstab) ? 130 : damage;
            int dmg = static_cast<int>(std::lround(static_cast<float>(baseDmg) * quadMult));

            cand.vel += aim * 8.5f + Vec3{0.0f, 2.8f, 0.0f};
            cand.onGround = false;

            DamageMeta meta;
            meta.cause = backstab ? "KATANA BACKSTAB" : "RIFT KATANA";
            meta.weaponShort = "SWD";
            meta.weaponType = WeaponType::Sword;
            meta.hasWeaponType = true;
            meta.isMelee = true;
            meta.isHeadshot = headCleave;
            applyDamage(gs, cand, &f, dmg, eye, meta);

            Vec3 sparkCol = (headCleave || backstab) ? Vec3{1.0f, 0.35f, 0.25f} : col;
            spawnBurst(gs, hitPt, (headCleave || backstab) ? 20 : 14, sparkCol,
                       2.5f, 9.5f, 0.06f, 0.14f, 0.12f, 0.30f, 0.20f);
        });

        if (hitAny) {
            pushSpatialSound(gs, SoundId::SwordHit, eye, 0.96f, gs.randRange(0.94f, 1.08f), 38.0f);
            if (isLocalPlayer(gs, f)) {
                gs.screenShake = std::max(gs.screenShake, 0.12f);
            }
        }
    } else {
        // Quick Melee Bash (V5.0 preserved!)
        Fighter* best = nullptr;
        float bestD = range + 1.0f;
        forEachFighter(gs, [&](Fighter& cand) {
            if (!cand.alive || cand.isSpectator || &cand == &f || !gs.areEnemies(f, cand)) return;
            Vec3 to = cand.centerPos() - eye;
            float d = distancePointToFighterAABB(eye, cand);
            if (d > range) return;
            float len = length(to);
            if (len > 1e-3f && dot(to / len, aim) < 0.55f) return;
            if (!hasLineOfSight(gs.map, eye, cand.centerPos())) return;
            if (d < bestD) { bestD = d; best = &cand; }
        });

        if (best) {
            f.shotsHit++;
            best->vel += aim * 5.5f + Vec3{0.0f, 2.2f, 0.0f};
            DamageMeta meta;
            meta.cause = "MELEE BASH";
            meta.weaponShort = "MLE";
            meta.isMelee = true;
            int dmg = static_cast<int>(std::lround(static_cast<float>(damage) * quadMult));
            Vec3 hitPt = eye + aim * std::max(0.3f, bestD);
            applyDamage(gs, *best, &f, dmg, eye, meta);
            spawnBurst(gs, hitPt, 8, col, 2.0f, 8.0f, 0.05f, 0.12f, 0.10f, 0.26f, 0.2f);
            pushSpatialSound(gs, SoundId::HitBeepMid, eye, 0.85f, 0.5f, 30.0f);
        } else {
            pushSpatialSound(gs, SoundId::SlideStart, eye, 0.55f, 1.3f, 26.0f);
        }
    }

    // Visible diagonal swing arc (alternates slash angle on swordCombo!)
    Vec3 right = rightDir(f.yaw);
    Vec3 up = normalize(cross(right, aim));
    float diagSign = (isSword && f.swordCombo == 1) ? -1.0f : 1.0f;
    for (int i = 0; i < (isSword ? 11 : 5); ++i) {
        float frac = static_cast<float>(i) / (isSword ? 10.0f : 4.0f);
        float a = (-0.85f + 1.70f * frac) * diagSign;
        float vOff = isSword ? (a * 0.28f) : -0.15f;
        Vec3 p = eye + aim * (range * 0.58f) + right * (a * range * 0.44f) + up * vOff;
        spawnParticle(gs, p, aim * 2.6f + right * (a * 3.4f), col, isSword ? 0.08f : 0.07f, 0.18f, 0.0f);
    }
}

void fireWeapon(GameState& gs, Fighter& f) {
    ensureHasAmmoOrSwitch(gs, f);
    int wIdx = static_cast<int>(f.weapon);
    const WeaponStats& stats = WEAPON_TABLE[wIdx];
    if (!f.hasWeapon[wIdx] || f.ammo[wIdx] < stats.ammoPerShot) return;

    f.inspectAnim = 0.0f;

    if (isMeleeWeapon(f.weapon)) {
        f.fireCooldown = stats.fireInterval / (isHyperSpeedActive(gs) ? 1.32f : 1.0f);
        f.shotsFired++;
        performMelee(gs, f, stats.damage, SWORD_RANGE, true);
        return;
    }

    if (gs.battleMode == BattleMode::GunGame) {
        f.ammo[wIdx] = stats.maxAmmo;
    } else if (isInstagibActive(gs)) {
        f.ammo[wIdx] = 999;
    } else {
        f.ammo[wIdx] -= stats.ammoPerShot;
    }
    f.shotsFired++;

    float fireRateMult = isHyperSpeedActive(gs) ? 1.32f : 1.0f;
    f.fireCooldown = stats.fireInterval / fireRateMult;
    float zoomScale = 1.0f - 0.25f * clampf(f.zoomFactor, 0.0f, 1.0f); // 0.75x recoil & spread when zoomed

    if (f.weapon == WeaponType::Lightning) {
        f.muzzleFlashTimer = 0.065f;
        f.weaponRecoil = 0.22f * zoomScale;
    } else if (f.weapon == WeaponType::PulseRifle) {
        // Flash lasts the whole fire interval so it reads as a steady glow instead of a 10 Hz strobe.
        f.muzzleFlashTimer = 0.10f;
        f.weaponRecoil = 0.28f * zoomScale;
    } else if (f.weapon == WeaponType::DesertEagle) {
        f.muzzleFlashTimer = 0.075f;
        f.weaponRecoil = 1.18f * zoomScale;
        f.slideBlowback = 1.0f;
    } else if (f.weapon == WeaponType::Plasma) {
        f.muzzleFlashTimer = 0.055f;
        f.weaponRecoil = 0.45f * zoomScale;
    } else if (f.weapon == WeaponType::IonLance) {
        f.muzzleFlashTimer = 0.090f;
        f.weaponRecoil = 0.65f * zoomScale;
    } else if (f.weapon == WeaponType::Nova) {
        f.muzzleFlashTimer = 0.18f;
        f.weaponRecoil = 1.35f * zoomScale;
    } else {
        f.muzzleFlashTimer = 0.10f;
        f.weaponRecoil = 1.0f * zoomScale;
    }

    Vec3 eye = f.eyePos();
    Vec3 aimDir = forwardDir(f.yaw, f.pitch);
    Vec3 right = rightDir(f.yaw);
    Vec3 up = normalize(cross(right, aimDir));
    float quadMult = (f.quadTimer > 0.0f) ? QUAD_MULT : 1.0f;

    switch (f.weapon) {
        case WeaponType::Shotgun: {
            // [2] SCATTER-RIPPER SHOTGUN (MAP PICKUP): 10 deterministic pellets
            static constexpr float pelletAng[10][2] = {
                { 0.000f,  0.000f},
                { 0.026f,  0.000f}, {-0.013f,  0.0225f}, {-0.013f, -0.0225f},
                { 0.056f,  0.000f}, { 0.028f,  0.0485f}, {-0.028f,  0.0485f},
                {-0.056f,  0.000f}, {-0.028f, -0.0485f}, { 0.028f, -0.0485f}
            };
            float rot = static_cast<float>(f.shotsFired) * 0.65f;
            float cr = std::cos(rot), sr = std::sin(rot);

            struct PelletTally {
                Fighter* target = nullptr;
                int pellets = 0;
                int dmg = 0;
            };
            std::vector<PelletTally> tallies;

            for (int i = 0; i < 10; ++i) {
                float ox = (pelletAng[i][0] * cr - pelletAng[i][1] * sr) * zoomScale;
                float oy = (pelletAng[i][0] * sr + pelletAng[i][1] * cr) * zoomScale;
                Vec3 dir = normalize(aimDir + right * ox + up * oy);

                RayHit mapHit = raycastMap(gs.map, eye, dir, 65.0f);
                float bestD = mapHit.hit ? mapHit.dist : 65.0f;
                Fighter* hitTarget = nullptr;

                forEachFighter(gs, [&](Fighter& cand) {
                    if (!cand.alive || !gs.areEnemies(f, cand)) return;
                    float d = raycastFighter(eye, dir, cand, bestD, 0.10f);
                    if (d >= 0.0f && d < bestD) {
                        bestD = d;
                        hitTarget = &cand;
                    }
                });

                if (hitTarget) {
                    int dmg = static_cast<int>(std::lround(static_cast<float>(stats.damage) * quadMult));
                    auto it = std::find_if(tallies.begin(), tallies.end(),
                                           [hitTarget](const PelletTally& t) { return t.target == hitTarget; });
                    if (it != tallies.end()) {
                        it->pellets++;
                        it->dmg += dmg;
                    } else {
                        tallies.push_back({hitTarget, 1, dmg});
                    }
                    Vec3 hitPt = eye + dir * bestD;
                    spawnBurst(gs, hitPt, 2, {1.0f, 0.72f, 0.25f}, 2.0f, 6.0f, 0.06f, 0.11f, 0.10f, 0.24f, 0.3f);
                } else if (mapHit.hit) {
                    spawnBurst(gs, mapHit.point + mapHit.normal * 0.03f, 2,
                               {1.0f, 0.70f, 0.30f}, 1.5f, 5.5f, 0.05f, 0.10f, 0.12f, 0.28f, 0.5f,
                               mapHit.normal * 2.5f);
                }
            }

            if (!tallies.empty()) {
                f.shotsHit++;
                for (const auto& t : tallies) {
                    if (!t.target || !t.target->alive) continue;
                    float kbScale = clampf(static_cast<float>(t.pellets) / 7.0f, 0.30f, 1.20f);
                    t.target->vel += aimDir * (stats.knockback * kbScale) + Vec3{0.0f, 2.0f * kbScale, 0.0f};
                    DamageMeta meta;
                    meta.cause = "SCATTER-RIPPER";
                    meta.weaponType = WeaponType::Shotgun;
                    meta.hasWeaponType = true;
                    applyDamage(gs, *t.target, &f, t.dmg, eye, meta);
                }
            }

            pushSpatialSound(gs, SoundId::ShotgunFire, eye, 0.92f, gs.randRange(0.95f, 1.05f));
            break;
        }

        case WeaponType::PulseRifle: {
            // [1] VULCAN PULSE SMG (STARTER): Rapid-fire accurate hitscan carbine with crisp 0.012 spread
            // Spread grows while spraying and settles again after ~0.4 s off the trigger
            float spread = (SMG_BASE_SPREAD + (SMG_MAX_SPREAD - SMG_BASE_SPREAD) * clampf(f.sprayHeat, 0.0f, 1.0f)) * zoomScale;
            f.sprayHeat = std::min(1.0f, f.sprayHeat + 0.075f);
            float ox = gs.randRange(-spread, spread);
            float oy = gs.randRange(-spread, spread);
            Vec3 dir = normalize(aimDir + right * ox + up * oy);

            constexpr float maxRange = 95.0f;
            RayHit mapHit = raycastMap(gs.map, eye, dir, maxRange);
            float bestD = mapHit.hit ? mapHit.dist : maxRange;
            Fighter* hitTarget = nullptr;

            forEachFighter(gs, [&](Fighter& cand) {
                if (!cand.alive || !gs.areEnemies(f, cand)) return;
                float d = raycastFighter(eye, dir, cand, bestD, 0.09f);
                if (d >= 0.0f && d < bestD) {
                    bestD = d;
                    hitTarget = &cand;
                }
            });

            Vec3 muzzlePos = safeProjectileSpawnPos(gs.map, f, dir);
            Vec3 impactPt = hitTarget ? (eye + dir * bestD)
                                      : (mapHit.hit ? mapHit.point : (eye + dir * maxRange));
            Vec3 tracerCol = (f.quadTimer > 0.0f) ? Vec3{0.92f, 0.40f, 1.0f} : Vec3{1.00f, 0.90f, 0.34f};

            // Quick bright gold tracer spark mid-flight
            Vec3 midPt = lerp(muzzlePos, impactPt, 0.35f);
            spawnParticle(gs, midPt, dir * 18.0f, tracerCol, 0.07f, 0.06f, 0.0f);

            if (hitTarget) {
                f.shotsHit++;
                hitTarget->vel += dir * stats.knockback + Vec3{0.0f, 0.45f, 0.0f};
                bool head = isHeadHit(*hitTarget, impactPt);
                float falloff = 1.0f - (1.0f - SMG_MIN_DMG_SCALE) *
                    clampf((bestD - SMG_FULL_DMG_RANGE) / (SMG_MIN_DMG_RANGE - SMG_FULL_DMG_RANGE), 0.0f, 1.0f);
                int dmg = std::max(1, static_cast<int>(std::lround(static_cast<float>(stats.damage) * quadMult *
                                                                    falloff * (head ? 1.5f : 1.0f))));
                DamageMeta meta;
                meta.cause = "VULCAN PULSE";
                meta.weaponType = WeaponType::PulseRifle;
                meta.hasWeaponType = true;
                meta.isHeadshot = head;
                applyDamage(gs, *hitTarget, &f, dmg, eye, meta);
                spawnBurst(gs, impactPt, 5, tracerCol, 2.5f, 8.5f, 0.05f, 0.11f, 0.09f, 0.22f, 0.30f);
            } else if (mapHit.hit) {
                spawnBurst(gs, mapHit.point + mapHit.normal * 0.03f, 4, tracerCol,
                           2.0f, 7.5f, 0.04f, 0.09f, 0.10f, 0.24f, 0.45f, mapHit.normal * 2.8f);
            }

            pushSpatialSound(gs, SoundId::PulseFire, eye, 0.74f, gs.randRange(0.95f, 1.06f));
            break;
        }

        case WeaponType::Rocket: {
            // [3] HELLBORE ROCKET LAUNCHER
            Projectile p;
            p.ownerId = f.id;
            p.type = WeaponType::Rocket;
            p.pos = safeProjectileSpawnPos(gs.map, f, aimDir);
            p.vel = aimDir * stats.projectileSpeed;
            p.radius = 0.24f;
            p.life = 6.0f;
            p.bouncesLeft = 0;
            p.gravityScale = 0.0f;
            p.boostedQuad = (f.quadTimer > 0.0f);
            p.reflected = false;
            gs.projectiles.push_back(p);

            pushSpatialSound(gs, SoundId::RocketFire, eye, 0.95f, gs.randRange(0.96f, 1.04f));
            break;
        }

        case WeaponType::Railgun: {
            // [4] VOLT-RAIL (piercing railgun; 500 dmg instant-kill in InstagibRail; CORE NUKE combo!)
            RayHit mapHit = raycastMap(gs.map, eye, aimDir, 130.0f);
            float maxD = mapHit.hit ? mapHit.dist : 130.0f;
            Vec3 beamStart = safeProjectileSpawnPos(gs.map, f, aimDir);
            Vec3 beamColor = (f.quadTimer > 0.0f) ? Vec3{1.0f, 0.35f, 1.0f} : stats.accentColor;

            // CORE NUKE Tech Play: check if ray passes within 0.85m of any flying Rocket/Grenade/Nova!
            float nukeT = maxD;
            int nukeIdx = findCoreNukeProjectile(gs, eye, aimDir, maxD, nukeT);
            while (nukeIdx >= 0) {
                Projectile nukedProj = gs.projectiles[static_cast<size_t>(nukeIdx)];
                gs.projectiles.erase(gs.projectiles.begin() + nukeIdx);
                triggerCoreNukeExplosion(gs, nukedProj.pos, nukedProj, f);
                nukeIdx = findCoreNukeProjectile(gs, eye, aimDir, maxD, nukeT);
            }

            int baseDmg = isInstagibActive(gs) ? 500 : stats.damage;
            int hits = 0;
            float farthestHitD = -1.0f;
            forEachFighter(gs, [&](Fighter& cand) {
                if (!cand.alive || !gs.areEnemies(f, cand)) return;
                float d = raycastFighter(eye, aimDir, cand, maxD, 0.11f);
                if (d >= 0.0f) {
                    hits++;
                    farthestHitD = std::max(farthestHitD, d);
                    Vec3 hitPt = eye + aimDir * d;
                    cand.vel += aimDir * stats.knockback + Vec3{0.0f, 2.2f, 0.0f};
                    bool head = isHeadHit(cand, hitPt);
                    int dmg = static_cast<int>(std::lround(static_cast<float>(baseDmg) * quadMult * (head ? 1.5f : 1.0f)));
                    DamageMeta meta;
                    meta.cause = "VOLT-RAIL";
                    meta.weaponType = WeaponType::Railgun;
                    meta.hasWeaponType = true;
                    meta.isHeadshot = head;
                    applyDamage(gs, cand, &f, dmg, eye, meta);
                    spawnBurst(gs, hitPt, 14, beamColor, 2.5f, 9.0f, 0.07f, 0.16f, 0.18f, 0.45f, 0.20f);
                }
            });

            if (hits > 0) {
                f.shotsHit++;
                f.railHits += hits;
                if (hits >= 2 && isLocalPlayer(gs, f)) {
                    gs.setBanner("DOUBLE RAIL PIERCE!", {0.86f, 0.42f, 1.0f}, 2.2f);
                }
            }

            Vec3 endPt = mapHit.hit ? mapHit.point
                                    : (farthestHitD > 0.0f ? (eye + aimDir * farthestHitD) : (eye + aimDir * 130.0f));
            gs.railBeams.push_back({beamStart, endPt, beamColor, 0.85f, 0.85f});

            if (mapHit.hit) {
                spawnBurst(gs, endPt, 12, beamColor, 2.5f, 8.5f, 0.07f, 0.15f, 0.18f, 0.42f, 0.20f);
            }
            float beamLen = length(endPt - beamStart);
            int trailDots = std::min(18, std::max(3, static_cast<int>(beamLen / 2.2f)));
            for (int i = 1; i < trailDots; ++i) {
                float t = static_cast<float>(i) / static_cast<float>(trailDots);
                Vec3 pt = lerp(beamStart, endPt, t);
                spawnParticle(gs, pt, {gs.randRange(-0.8f, 0.8f), gs.randRange(-0.4f, 1.0f), gs.randRange(-0.8f, 0.8f)},
                              beamColor, 0.09f, 0.42f, 0.0f);
            }

            pushSpatialSound(gs, SoundId::RailFire, eye, 0.98f, gs.randRange(0.97f, 1.03f));
            break;
        }

        case WeaponType::Plasma: {
            // [5] CRYO-PLASMA (ricochet plasma!)
            Projectile p;
            p.ownerId = f.id;
            p.type = WeaponType::Plasma;
            p.pos = safeProjectileSpawnPos(gs.map, f, aimDir);
            p.vel = aimDir * stats.projectileSpeed;
            p.radius = 0.18f;
            p.life = 4.0f;
            p.bouncesLeft = 1;
            p.gravityScale = 0.0f;
            p.boostedQuad = (f.quadTimer > 0.0f);
            p.reflected = false;
            gs.projectiles.push_back(p);

            pushSpatialSound(gs, SoundId::PlasmaFire, eye, 0.65f, gs.randRange(0.94f, 1.09f));
            break;
        }

        case WeaponType::Lightning: {
            // [6] ARC-LIGHTNING SHAFT
            LightningRayResult trace = traceLightningBeam(gs, f, eye, aimDir);
            Vec3 beamStart = safeProjectileSpawnPos(gs.map, f, aimDir);
            Vec3 arcColor = (f.quadTimer > 0.0f) ? Vec3{0.85f, 0.35f, 1.0f} : stats.accentColor;

            f.lightningActive = true;
            f.lightningEnd = trace.endPoint;
            gs.lightningArcs.push_back({beamStart, trace.endPoint, arcColor, 0.09f, 0.09f});

            if (trace.hitEnemy) {
                f.shotsHit++;
                Fighter& victim = *trace.hitEnemy;
                Vec3 push = aimDir * (stats.knockback * 0.55f);
                if (!victim.onGround) {
                    push.y += 1.25f;
                }
                victim.vel += push;
                int dmg = static_cast<int>(std::lround(static_cast<float>(stats.damage) * quadMult));
                DamageMeta meta;
                meta.cause = "ARC-LIGHTNING";
                meta.weaponType = WeaponType::Lightning;
                meta.hasWeaponType = true;
                applyDamage(gs, victim, &f, dmg, eye, meta);
                spawnBurst(gs, trace.endPoint, 4, arcColor, 2.5f, 8.5f, 0.06f, 0.13f, 0.08f, 0.20f, 0.15f);
            } else {
                spawnBurst(gs, trace.endPoint, 2, arcColor, 1.5f, 5.5f, 0.05f, 0.10f, 0.08f, 0.18f, 0.25f);
            }

            if ((f.shotsFired % 2) == 1) {
                pushSpatialSound(gs, SoundId::LightningHum, eye, 0.68f, gs.randRange(0.96f, 1.06f), 36.0f);
            }
            break;
        }

        case WeaponType::Flak: {
            // [7] FLAK-SHREDDER (7 bouncing superheated shards)
            static constexpr float flakCone[7][2] = {
                { 0.000f,  0.000f},
                { 0.052f,  0.000f}, { 0.026f,  0.045f}, {-0.026f,  0.045f},
                {-0.052f,  0.000f}, {-0.026f, -0.045f}, { 0.026f, -0.045f}
            };
            float rot = static_cast<float>(f.shotsFired) * 0.52f;
            float cr = std::cos(rot), sr = std::sin(rot);
            Vec3 spawnOrigin = safeProjectileSpawnPos(gs.map, f, aimDir);

            for (int i = 0; i < 7; ++i) {
                float ox = (flakCone[i][0] * cr - flakCone[i][1] * sr + gs.randRange(-0.010f, 0.010f)) * zoomScale;
                float oy = (flakCone[i][0] * sr + flakCone[i][1] * cr + gs.randRange(-0.010f, 0.010f)) * zoomScale;
                Vec3 shardDir = normalize(aimDir + right * ox + up * oy);

                Projectile p;
                p.ownerId = f.id;
                p.type = WeaponType::Flak;
                p.pos = spawnOrigin;
                p.vel = shardDir * stats.projectileSpeed + Vec3{0.0f, 1.4f, 0.0f};
                p.radius = 0.14f;
                p.life = 2.6f;
                p.bouncesLeft = 2;
                p.gravityScale = 0.45f;
                p.boostedQuad = (f.quadTimer > 0.0f);
                p.reflected = false;
                gs.projectiles.push_back(p);
            }

            spawnBurst(gs, spawnOrigin, 10, {1.0f, 0.58f, 0.14f}, 3.0f, 9.5f, 0.07f, 0.14f, 0.10f, 0.24f, 0.25f,
                       aimDir * 4.5f);
            pushSpatialSound(gs, SoundId::FlakFire, eye, 0.95f, gs.randRange(0.95f, 1.06f));
            break;
        }

        case WeaponType::Grenade: {
            // [8] LOBBER GRENADE LAUNCHER: arcing bouncing timed shells!
            Vec3 spawnOrigin = safeProjectileSpawnPos(gs.map, f, aimDir);

            Projectile p;
            p.ownerId = f.id;
            p.type = WeaponType::Grenade;
            p.pos = spawnOrigin;
            p.vel = aimDir * stats.projectileSpeed + Vec3{0.0f, 2.4f, 0.0f};
            p.radius = 0.22f;
            p.life = 1.9f;
            p.bouncesLeft = 4;
            p.gravityScale = 0.85f;
            p.boostedQuad = (f.quadTimer > 0.0f);
            p.reflected = false;
            gs.projectiles.push_back(p);

            spawnBurst(gs, spawnOrigin, 8, {0.46f, 1.00f, 0.28f}, 2.0f, 6.5f, 0.06f, 0.13f, 0.10f, 0.22f, 0.25f,
                       aimDir * 3.0f);
            pushSpatialSound(gs, SoundId::GrenadeFire, eye, 0.94f, gs.randRange(0.94f, 1.05f));
            break;
        }

        case WeaponType::IonLance: {
            // [9] THERMAL ION LANCE: precision solar hitscan beam + CORE NUKE & Shield Refraction combos!
            constexpr float maxRange = 130.0f;
            RayHit mapHit = raycastMap(gs.map, eye, aimDir, maxRange);
            float wallD = mapHit.hit ? mapHit.dist : maxRange;
            float bestD = wallD;
            Fighter* hitTarget = nullptr;

            forEachFighter(gs, [&](Fighter& cand) {
                if (!cand.alive || !gs.areEnemies(f, cand)) return;
                float d = raycastFighter(eye, aimDir, cand, bestD, 0.09f);
                if (d >= 0.0f && d < bestD) {
                    bestD = d;
                    hitTarget = &cand;
                }
            });

            // CORE NUKE Tech Play: check if ray passes within 0.85m of any flying Rocket/Grenade/Nova closer than wall!
            float nukeT = wallD;
            int nukeIdx = findCoreNukeProjectile(gs, eye, aimDir, wallD, nukeT);

            Vec3 beamStart = safeProjectileSpawnPos(gs.map, f, aimDir);
            Vec3 beamColor = (f.quadTimer > 0.0f) ? Vec3{1.0f, 0.45f, 0.95f} : Vec3{1.00f, 0.74f, 0.16f};
            Vec3 endPt = hitTarget ? (eye + aimDir * bestD)
                                   : (mapHit.hit ? mapHit.point : (eye + aimDir * maxRange));

            if (nukeIdx >= 0 && nukeT <= bestD) {
                Projectile nukedProj = gs.projectiles[static_cast<size_t>(nukeIdx)];
                gs.projectiles.erase(gs.projectiles.begin() + nukeIdx);
                endPt = nukedProj.pos;
                gs.railBeams.push_back({beamStart, endPt, {1.00f, 0.88f, 0.25f}, 0.34f, 0.34f});
                triggerCoreNukeExplosion(gs, nukedProj.pos, nukedProj, f);
            } else {
                gs.railBeams.push_back({beamStart, endPt, beamColor, 0.28f, 0.28f});

                if (hitTarget) {
                    f.shotsHit++;
                    float relH = (endPt.y - hitTarget->pos.y) / std::max(fighterHeight(*hitTarget), 0.1f);
                    bool bonusHit = (bestD > 20.0f) || (relH >= 0.68f);
                    int baseDmg = bonusHit ? 54 : stats.damage;
                    int totalDmg = static_cast<int>(std::lround(static_cast<float>(baseDmg) * quadMult));

                    // Shield Refraction Combo: shatter active AegisShield + reflect golden beam + bonus +15 shock dmg!
                    bool refractedShield = (hitTarget->shieldHP > 0 && hitTarget->shieldTimer > 0.0f);
                    if (refractedShield) {
                        hitTarget->shieldHP = 0;
                        hitTarget->shieldTimer = 0.0f;
                        totalDmg += 15;

                        spawnShockwave(gs, endPt, -aimDir, {1.00f, 0.88f, 0.22f}, 3.6f, 0.32f);
                        spawnBurst(gs, endPt, 18, {0.20f, 0.94f, 1.00f}, 3.0f, 11.0f, 0.07f, 0.15f, 0.18f, 0.42f, 0.20f);

                        // Bounce golden beam toward nearest secondary enemy (with LOS) or arena wall
                        Fighter* secondaryTarget = nullptr;
                        float bestSecDist = 36.0f;
                        forEachFighter(gs, [&](Fighter& cand) {
                            if (!cand.alive || &cand == hitTarget || !gs.areEnemies(f, cand)) return;
                            float d = length(cand.centerPos() - endPt);
                            if (d < bestSecDist && hasLineOfSight(gs.map, endPt, cand.centerPos())) {
                                bestSecDist = d;
                                secondaryTarget = &cand;
                            }
                        });

                        Vec3 goldenCol = {1.00f, 0.90f, 0.22f};
                        if (secondaryTarget) {
                            Vec3 bounceEnd = secondaryTarget->centerPos();
                            gs.railBeams.push_back({endPt, bounceEnd, goldenCol, 0.44f, 0.44f});
                            DamageMeta secMeta;
                            secMeta.cause = "SHIELD REFRACTION";
                            secMeta.weaponShort = "ION";
                            secMeta.weaponType = WeaponType::IonLance;
                            secMeta.hasWeaponType = true;
                            applyDamage(gs, *secondaryTarget, &f,
                                        static_cast<int>(std::lround(25.0f * quadMult)), endPt, secMeta);
                            spawnBurst(gs, bounceEnd, 14, goldenCol, 2.5f, 9.0f, 0.06f, 0.14f, 0.16f, 0.38f, 0.25f);
                        } else {
                            Vec3 outNorm = normalize(Vec3{endPt.x - hitTarget->pos.x, 0.25f, endPt.z - hitTarget->pos.z});
                            Vec3 bounceDir = normalize(aimDir - outNorm * (2.0f * dot(aimDir, outNorm)) +
                                                       Vec3{0.0f, 0.18f, 0.0f});
                            RayHit bounceHit = raycastMap(gs.map, endPt + bounceDir * 0.16f, bounceDir, 45.0f);
                            Vec3 bounceEnd = bounceHit.hit ? bounceHit.point : (endPt + bounceDir * 30.0f);
                            gs.railBeams.push_back({endPt, bounceEnd, goldenCol, 0.44f, 0.44f});
                            if (bounceHit.hit) {
                                spawnBurst(gs, bounceEnd, 10, goldenCol, 2.0f, 7.5f, 0.05f, 0.12f,
                                           0.14f, 0.34f, 0.35f, bounceHit.normal * 2.5f);
                            }
                        }

                        gs.pushFeed(f.name + " SHATTERED " + hitTarget->name + "'S AEGIS! (+15)", goldenCol);
                        if (isLocalPlayer(gs, f)) {
                            gs.setBanner("SHIELD REFRACTION! +15", goldenCol, 2.0f);
                        }
                    }

                    hitTarget->vel += aimDir * stats.knockback + Vec3{0.0f, 1.6f, 0.0f};
                    DamageMeta meta;
                    meta.cause = refractedShield ? "SHIELD REFRACTION"
                                                 : (bonusHit ? "THERMAL LANCE CRIT" : "THERMAL LANCE");
                    meta.weaponType = WeaponType::IonLance;
                    meta.hasWeaponType = true;
                    meta.isHeadshot = (relH >= HEADSHOT_ZONE);
                    applyDamage(gs, *hitTarget, &f, totalDmg, eye, meta);

                    spawnBurst(gs, endPt, bonusHit ? 16 : 10, {1.00f, 0.68f, 0.14f},
                               2.5f, 9.5f, 0.06f, 0.15f, 0.16f, 0.42f, 0.38f);
                    spawnBurst(gs, endPt, 6, {1.00f, 0.94f, 0.55f},
                               1.5f, 6.0f, 0.05f, 0.10f, 0.12f, 0.26f, 0.20f);
                } else if (mapHit.hit) {
                    spawnBurst(gs, endPt + mapHit.normal * 0.03f, 10, {1.00f, 0.64f, 0.14f},
                               2.0f, 7.5f, 0.05f, 0.12f, 0.15f, 0.38f, 0.42f, mapHit.normal * 2.5f);
                }

                // Also detonate any Core Nuke projectile if one was behind hitTarget? No, beam stopped at hitTarget.
            }

            // Burning ember sparks along the lance trajectory
            float beamLen = length(endPt - beamStart);
            int emberCount = std::min(14, std::max(3, static_cast<int>(beamLen / 2.8f)));
            for (int i = 1; i < emberCount; ++i) {
                float t = static_cast<float>(i) / static_cast<float>(emberCount);
                Vec3 pt = lerp(beamStart, endPt, t);
                spawnParticle(gs, pt,
                              {gs.randRange(-0.9f, 0.9f), gs.randRange(0.2f, 1.5f), gs.randRange(-0.9f, 0.9f)},
                              {1.00f, 0.72f, 0.16f}, 0.07f, 0.28f, 0.28f);
            }

            pushSpatialSound(gs, SoundId::IonLanceFire, eye, 0.95f, gs.randRange(0.96f, 1.05f));
            break;
        }

        case WeaponType::Nova: {
            // [0] SINGULARITY BFG
            Vec3 spawnOrigin = safeProjectileSpawnPos(gs.map, f, aimDir);

            Projectile p;
            p.ownerId = f.id;
            p.type = WeaponType::Nova;
            p.pos = spawnOrigin;
            p.vel = aimDir * stats.projectileSpeed;
            p.radius = 0.42f;
            p.life = 5.5f;
            p.bouncesLeft = 0;
            p.gravityScale = 0.0f;
            p.zapTimer = 0.16f;
            p.boostedQuad = (f.quadTimer > 0.0f);
            p.reflected = false;
            gs.projectiles.push_back(p);

            f.vel -= aimDir * 2.8f;
            spawnBurst(gs, spawnOrigin, 16, {1.0f, 0.20f, 0.72f}, 2.5f, 9.0f, 0.09f, 0.20f, 0.14f, 0.34f, 0.05f,
                       aimDir * 3.5f);
            pushSpatialSound(gs, SoundId::NovaFire, eye, 1.0f, gs.randRange(0.96f, 1.04f), 55.0f);
            if (isLocalPlayer(gs, f)) {
                gs.screenShake = std::max(gs.screenShake, 0.24f);
            }
            break;
        }

        case WeaponType::DesertEagle: {
            // [Z] DESERT EAGLE .50 AE (MAP PICKUP): 52 base dmg, 2.2x headshot = 114 instant kill!
            float spread = 0.004f * zoomScale;
            Vec3 dir = normalize(aimDir + right * gs.randRange(-spread, spread) + up * gs.randRange(-spread, spread));
            constexpr float maxRange = 110.0f;
            RayHit mapHit = raycastMap(gs.map, eye, dir, maxRange);
            float bestD = mapHit.hit ? mapHit.dist : maxRange;
            Fighter* hitTarget = nullptr;
            forEachFighter(gs, [&](Fighter& cand) {
                if (!cand.alive || cand.isSpectator || !gs.areEnemies(f, cand)) return;
                float d = raycastFighter(eye, dir, cand, bestD, 0.06f);
                if (d >= 0.0f && d < bestD) { bestD = d; hitTarget = &cand; }
            });
            Vec3 muzzlePos = safeProjectileSpawnPos(gs.map, f, dir);
            Vec3 impactPt = hitTarget ? (eye + dir * bestD) : (mapHit.hit ? mapHit.point : (eye + dir * maxRange));
            Vec3 tracerCol = (f.quadTimer > 0.0f) ? Vec3{0.92f, 0.40f, 1.0f} : stats.accentColor;
            gs.railBeams.push_back({muzzlePos, impactPt, tracerCol * 0.85f, 0.11f, 0.11f});
            if (hitTarget) {
                f.shotsHit++;
                bool head = isHeadHit(*hitTarget, impactPt);
                hitTarget->vel += dir * stats.knockback + Vec3{0.0f, 1.0f, 0.0f};
                int dmg = static_cast<int>(std::lround(static_cast<float>(stats.damage) * quadMult * (head ? 2.2f : 1.0f)));
                DamageMeta meta;
                meta.cause = "DESERT EAGLE";
                meta.weaponType = WeaponType::DesertEagle;
                meta.hasWeaponType = true;
                meta.isHeadshot = head;
                applyDamage(gs, *hitTarget, &f, dmg, eye, meta);
                spawnBurst(gs, impactPt, head ? 14 : 7, head ? Vec3{1.0f, 0.28f, 0.20f} : tracerCol,
                           2.5f, 9.5f, 0.05f, 0.12f, 0.10f, 0.28f, 0.30f);
            } else if (mapHit.hit) {
                spawnBurst(gs, mapHit.point + mapHit.normal * 0.03f, 6, tracerCol,
                           2.0f, 8.0f, 0.04f, 0.10f, 0.10f, 0.26f, 0.45f, mapHit.normal * 3.0f);
            }
            pushSpatialSound(gs, SoundId::DeagleFire, eye, 0.94f, gs.randRange(0.96f, 1.05f), 62.0f);
            if (isLocalPlayer(gs, f)) gs.screenShake = std::max(gs.screenShake, 0.11f);
            break;
        }

        default:
            break;
    }
}

// ----------------------------------------------------------------------------
// Rebalanced Abilities: Permanent Phase Dash [SHIFT] + Active Pickups [E / F]
// ----------------------------------------------------------------------------

void triggerGravSlamImpact(GameState& gs, Fighter& f, bool miniGroundPulse = false) {
    f.isSlamming = false;

    const float radius   = miniGroundPulse ? 5.5f : 6.2f;
    const float baseDmg  = miniGroundPulse ? 22.0f : 32.0f;
    const float launchY  = miniGroundPulse ? 8.2f : 11.8f;
    const float awayPush = miniGroundPulse ? 6.5f : 7.2f;

    Vec3 impactPos = {f.pos.x, f.pos.y + 0.12f, f.pos.z};
    spawnShockwave(gs, impactPos, {0.0f, 1.0f, 0.0f}, {1.0f, 0.42f, 0.18f}, radius, miniGroundPulse ? 0.34f : 0.44f);
    spawnBurst(gs, impactPos, miniGroundPulse ? 18 : 28, {1.0f, 0.48f, 0.16f},
               4.0f, 13.0f, 0.11f, 0.26f, 0.20f, 0.52f, 0.55f, {0.0f, 3.2f, 0.0f});
    pushSpatialSound(gs, SoundId::GravSlam, impactPos, miniGroundPulse ? 0.85f : 1.0f,
                     miniGroundPulse ? 1.18f : 1.0f, 50.0f);

    float distToPlayer = length(impactPos - gs.player.pos);
    if (distToPlayer < 14.0f) {
        float maxShake = miniGroundPulse ? 0.36f : 0.58f;
        gs.screenShake = std::max(gs.screenShake, clampf((1.0f - distToPlayer / 14.0f) * maxShake, 0.10f, maxShake));
    }

    float quadMult = (f.quadTimer > 0.0f) ? QUAD_MULT : 1.0f;
    forEachFighter(gs, [&](Fighter& target) {
        if (!target.alive || !gs.areEnemies(f, target)) return;
        float dist = length(target.centerPos() - impactPos);
        if (dist <= radius) {
            Vec3 away = target.pos - impactPos;
            away.y = 0.0f;
            Vec3 awayDir = (lengthXZ(away) > 1e-4f) ? normalize(away) : forwardFlat(f.yaw);

            target.vel.x += awayDir.x * awayPush;
            target.vel.z += awayDir.z * awayPush;
            target.vel.y = launchY;
            target.onGround = false;
            target.isSliding = false;

            DamageMeta meta;
            meta.cause = "GRAV-SLAM";
            meta.weaponShort = "SLM";
            applyDamage(gs, target, &f, static_cast<int>(std::lround(baseDmg * quadMult)), impactPos, meta);
        }
    });
}

void triggerDoubleJump(GameState& gs, Fighter& f, const Vec3& wishDir) {
    if (f.heldActive != ActiveAbilityType::DoubleJump || f.activeCharges <= 0 || f.activeUseCooldown > 0.0f) {
        return;
    }
    f.activeCharges--;
    if (f.activeCharges <= 0) {
        f.activeCharges = 0;
        f.heldActive = ActiveAbilityType::None;
    }
    f.activeUseCooldown = 0.32f;

    f.vel.y = 11.2f;
    f.vel.x += wishDir.x * 6.5f;
    f.vel.z += wishDir.z * 6.5f;
    float maxSpd = (isHyperSpeedActive(gs) || f.blinkActiveTimer > 0.0f) ? MAX_HASTE_SPEED : MAX_AIR_SPEED;
    float curXZ = lengthXZ(f.vel);
    if (curXZ > maxSpd) {
        float sc = maxSpd / curXZ;
        f.vel.x *= sc;
        f.vel.z *= sc;
    }
    f.onGround = false;
    f.isSlamming = false;
    f.isSliding = false;
    f.slideTimer = 0.0f;
    f.isWallRiding = false;
    f.grappleActive = false;
    f.grappleTimer = 0.0f;

    Vec3 col = activeAbilityColor(ActiveAbilityType::DoubleJump);
    Vec3 feet = f.pos + Vec3{0.0f, 0.15f, 0.0f};
    spawnShockwave(gs, feet, {0.0f, 1.0f, 0.0f}, col, 3.6f, 0.30f);
    spawnBurst(gs, feet, 20, col, 2.5f, 9.5f, 0.08f, 0.17f, 0.16f, 0.40f, 0.20f, {0.0f, -3.5f, 0.0f});
    pushSpatialSound(gs, SoundId::DoubleJumpBoost, feet, isLocalPlayer(gs, f) ? 0.96f : 0.72f,
                     gs.randRange(0.95f, 1.08f), 44.0f);
}

// Phase Dash movement only (no VFX). Shared by the authoritative sim and client-side prediction,
// so a joining player's dash starts instantly instead of after a network round trip.
bool applyPhaseDash(Fighter& f, const PlayerInput& in, const Vec3& wishDir, Vec3& dashDir) {
    if (!in.blinkPressed || f.blinkCooldown > 0.0f) return false;
    f.blinkCooldown = CD_DASH;
    f.blinkActiveTimer = DUR_DASH;
    f.isSlamming = false;
    f.isSliding = false;
    f.slideTimer = 0.0f;
    f.isWallRiding = false;
    f.grappleActive = false;
    f.grappleTimer = 0.0f;

    dashDir = (lengthXZ(wishDir) > 0.1f) ? wishDir : forwardFlat(f.yaw);
    float speed = std::max(24.5f, lengthXZ(f.vel) * 1.06f);
    f.vel.x = dashDir.x * speed;
    f.vel.z = dashDir.z * speed;
    f.vel.y = std::max(f.vel.y, 2.3f);
    f.onGround = false;
    return true;
}

void handleAbilities(GameState& gs, Fighter& f, const PlayerInput& in, const Vec3& wishDir) {
    // [SHIFT] Permanent Phase Dash (fair 3.8s CD, 24.5 m/s burst, brief 0.08s dodge grace)
    Vec3 dashDir;
    if (applyPhaseDash(f, in, wishDir, dashDir)) {
        Vec3 visorCol = f.custom.visorColor();
        spawnBurst(gs, f.centerPos(), 16, visorCol, 2.0f, 9.0f, 0.09f, 0.20f, 0.16f, 0.38f, 0.05f,
                   -dashDir * 3.2f);
        spawnShockwave(gs, f.centerPos(), dashDir, visorCol, 2.4f, 0.22f);
        pushSpatialSound(gs, SoundId::PhaseBlink, f.centerPos(), 0.90f, 1.0f);
    }

    // [E / F] Limited-Use Active Pickup
    if (in.activePressed && f.heldActive != ActiveAbilityType::None &&
        f.activeCharges > 0 && f.activeUseCooldown <= 0.0f) {

        ActiveAbilityType used = f.heldActive;

        // Special case: DoubleJump handles its own charge/cooldown cleanly
        if (used == ActiveAbilityType::DoubleJump) {
            triggerDoubleJump(gs, f, wishDir);
            return;
        }

        // Special case: Grapple only consumes a charge if raycast hits map or an enemy!
        if (used == ActiveAbilityType::Grapple) {
            Vec3 eye = f.eyePos();
            Vec3 look = forwardDir(f.yaw, f.pitch);
            RayHit mapHit = raycastMap(gs.map, eye, look, GRAPPLE_MAX_RANGE);
            float bestD = mapHit.hit ? mapHit.dist : GRAPPLE_MAX_RANGE;
            bool hitAnything = mapHit.hit;
            Vec3 hitPt = mapHit.hit ? mapHit.point : Vec3{};
            Vec3 hitNorm = mapHit.hit ? mapHit.normal : -look;
            Fighter* hitEnemy = nullptr;

            forEachFighter(gs, [&](Fighter& cand) {
                if (!cand.alive || cand.isSpectator || !gs.areEnemies(f, cand)) return;
                float d = raycastFighter(eye, look, cand, bestD, 0.24f);
                if (d >= 0.0f && d < bestD) {
                    bestD = d;
                    hitAnything = true;
                    hitEnemy = &cand;
                    hitPt = eye + look * d;
                    hitNorm = -look;
                }
            });

            if (hitAnything && bestD > 1.8f) {
                f.activeCharges--;
                if (f.activeCharges <= 0) {
                    f.activeCharges = 0;
                    f.heldActive = ActiveAbilityType::None;
                }
                f.activeUseCooldown = 0.45f;
                f.grappleActive = true;
                f.grapplePoint = hitPt;
                f.grappleTimer = 1.45f;
                f.isSliding = false;
                f.slideTimer = 0.0f;
                f.isSlamming = false;
                f.isWallRiding = false;
                f.onGround = false;

                Vec3 col = activeAbilityColor(ActiveAbilityType::Grapple);
                spawnShockwave(gs, hitPt, hitNorm, col, 2.4f, 0.28f);
                spawnBurst(gs, hitPt, 14, col, 2.0f, 8.5f, 0.07f, 0.15f, 0.14f, 0.34f, 0.10f);
                pushSpatialSound(gs, SoundId::GrappleFire, eye, isLocalPlayer(gs, f) ? 0.96f : 0.75f,
                                 gs.randRange(0.96f, 1.06f), 48.0f);
                if (hitEnemy) {
                    // Slight yank spark on latched enemy
                    hitEnemy->vel += (-look) * 4.5f + Vec3{0.0f, 2.0f, 0.0f};
                }
            } else if (isLocalPlayer(gs, f)) {
                gs.pushSound(SoundId::MenuClick, 0.45f, 0.65f, 0.0f);
            }
            return;
        }

        f.activeCharges--;
        if (f.activeCharges <= 0) {
            f.activeCharges = 0;
            f.heldActive = ActiveAbilityType::None;
        }
        f.activeUseCooldown = CD_ACTIVE_USE;

        switch (used) {
            case ActiveAbilityType::Repulsor: {
                // Ground or air directional shockwave reflecting enemy projectiles within 7.5m + 18 dmg shove!
                f.repulsorFlash = 0.36f;
                Vec3 eye = f.eyePos();
                Vec3 look = forwardDir(f.yaw, f.pitch);
                Vec3 col = activeAbilityColor(ActiveAbilityType::Repulsor);

                spawnShockwave(gs, eye + look * 0.9f, look, col, 4.8f, 0.32f);
                spawnBurst(gs, eye + look * 1.1f, 18, col, 4.0f, 12.0f, 0.08f, 0.18f, 0.12f, 0.30f, 0.05f,
                           look * 5.0f);

                bool reflectedAny = false;
                bool reflectedNova = false;
                for (auto& p : gs.projectiles) {
                    if (p.ownerId == f.id) continue;
                    const Fighter* origOwner = gs.getFighterById(p.ownerId);
                    if (origOwner && !gs.areEnemies(f, *origOwner)) continue;

                    Vec3 toP = p.pos - eye;
                    float d = length(toP);
                    if (d <= 7.5f && (d < 1.4f || dot(normalize(toP), look) > 0.10f)) {
                        p.ownerId = f.id;
                        p.reflected = true;
                        float spd = length(p.vel) * 1.30f;

                        // Steer reflected projectile gently toward best enemy in front cone
                        Vec3 reflDir = look;
                        float bestScore = -1.0f;
                        forEachFighter(gs, [&](const Fighter& cand) {
                            if (!cand.alive || !gs.areEnemies(f, cand)) return;
                            Vec3 toCand = cand.centerPos() - p.pos;
                            float distC = length(toCand);
                            if (distC < 1e-4f) return;
                            Vec3 dirC = toCand / distC;
                            float align = dot(dirC, look);
                            if (align > 0.15f) {
                                float score = align * 2.0f - distC * 0.02f + (&cand == origOwner ? 0.35f : 0.0f);
                                if (score > bestScore) {
                                    bestScore = score;
                                    reflDir = normalize(lerp(look, dirC, 0.65f));
                                }
                            }
                        });

                        p.vel = reflDir * spd;
                        p.life = std::max(p.life, 3.8f);
                        reflectedAny = true;
                        if (p.type == WeaponType::Nova) {
                            reflectedNova = true;
                        }
                        spawnBurst(gs, p.pos, 14, {0.25f, 1.0f, 0.95f}, 3.0f, 10.0f, 0.09f, 0.18f, 0.15f, 0.35f, 0.0f);
                    }
                }

                if (reflectedAny) {
                    pushSpatialSound(gs, SoundId::RepulsorReflect, eye, 1.0f, reflectedNova ? 0.82f : 1.0f);
                    if (isLocalPlayer(gs, f)) {
                        gs.setBanner(reflectedNova ? "SINGULARITY REFLECTED!" : "PROJECTILE REFLECTED!",
                                     {0.20f, 1.0f, 0.95f}, 1.8f);
                    }
                    gs.pushFeed(f.name + (reflectedNova ? " REFLECTED A SINGULARITY ORB!" : " REFLECTED A PROJECTILE!"),
                                {0.20f, 1.0f, 0.95f});
                } else {
                    pushSpatialSound(gs, SoundId::RepulsorReflect, eye, 0.78f, 1.18f);
                }

                float quadMult = (f.quadTimer > 0.0f) ? QUAD_MULT : 1.0f;
                forEachFighter(gs, [&](Fighter& target) {
                    if (!target.alive || !gs.areEnemies(f, target)) return;
                    Vec3 toOpp = target.centerPos() - eye;
                    float dOpp = length(toOpp);
                    if (dOpp <= 6.5f && (dOpp < 1.6f || dot(normalize(toOpp), look) > 0.18f)) {
                        Vec3 push = (dOpp > 1e-4f) ? (toOpp / dOpp) : look;
                        target.vel += push * 13.5f + Vec3{0.0f, 5.8f, 0.0f};
                        target.onGround = false;
                        target.isSliding = false;
                        DamageMeta meta;
                        meta.cause = "REPULSOR";
                        meta.weaponShort = "REP";
                        applyDamage(gs, target, &f, static_cast<int>(std::lround(18.0f * quadMult)), eye, meta);
                    }
                });
                break;
            }

            case ActiveAbilityType::GravSlam: {
                if (!f.onGround) {
                    // Aerial kinetic slam dive!
                    f.isSlamming = true;
                    f.isSliding = false;
                    f.slideTimer = 0.0f;
                    f.vel.y = -30.0f;
                    spawnBurst(gs, f.centerPos(), 12, {1.0f, 0.42f, 0.18f},
                               1.5f, 6.0f, 0.10f, 0.18f, 0.14f, 0.30f, -0.2f);
                    pushSpatialSound(gs, SoundId::PhaseBlink, f.centerPos(), 0.78f, 0.62f);
                } else {
                    // Grounded mini shockwave pulse so the charge is never wasted!
                    triggerGravSlamImpact(gs, f, true);
                }
                break;
            }

            case ActiveAbilityType::ChronoField: {
                // Drops a localized 16m 3D Chrono Dome (2.6s) slowing enemy fighters (55%) & projectiles (45%)!
                ChronoDome dome;
                dome.ownerId = f.id;
                dome.pos = f.centerPos();
                dome.radius = RADIUS_CHRONO_DOME;
                dome.life = DUR_CHRONO_DOME;
                dome.maxLife = DUR_CHRONO_DOME;
                dome.color = activeAbilityColor(ActiveAbilityType::ChronoField);
                gs.chronoDomes.push_back(dome);

                spawnShockwave(gs, dome.pos, {0.0f, 1.0f, 0.0f}, dome.color, 8.5f, 0.50f);
                spawnBurst(gs, dome.pos, 24, dome.color, 2.5f, 10.5f, 0.10f, 0.22f, 0.25f, 0.60f, 0.0f);
                pushSpatialSound(gs, SoundId::ChronoDomeDrop, dome.pos, 0.98f, 1.0f, 60.0f);

                if (isLocalPlayer(gs, f)) {
                    gs.setBanner("CHRONO DOME DEPLOYED!", dome.color, 1.8f);
                } else {
                    gs.pushFeed(f.name + " DEPLOYED CHRONO DOME!", dome.color);
                }
                break;
            }

            case ActiveAbilityType::AegisShield: {
                // Grants +40 temporary overshield for 4.0s (absorbs damage before armor/HP)
                f.shieldHP = 40;
                f.shieldTimer = DUR_SHIELD;
                Vec3 col = activeAbilityColor(ActiveAbilityType::AegisShield);

                spawnShockwave(gs, f.centerPos(), {0.0f, 1.0f, 0.0f}, col, 4.2f, 0.36f);
                spawnBurst(gs, f.centerPos(), 20, col, 2.0f, 8.5f, 0.09f, 0.19f, 0.20f, 0.48f, 0.0f);
                pushSpatialSound(gs, SoundId::ShieldActivate, f.centerPos(), 0.95f, 1.0f, 48.0f);

                if (isLocalPlayer(gs, f)) {
                    gs.setBanner("AEGIS SHIELD ONLINE (+40)", col, 1.7f);
                }
                break;
            }

            default:
                break;
        }
    }
}

// ----------------------------------------------------------------------------
// Deterministic Core Movement (Shared by Authoritative Sim & Client Prediction!)
// ----------------------------------------------------------------------------

struct MoveEvents {
    bool startedSlide = false;
    bool slideSparkTick = false;
    bool slideJumped = false;
    bool normalJumped = false;
    bool wallJumped = false;
    Vec3 wallJumpContact = {};
    Vec3 wallJumpNormal = {};
    bool wallRideSparkTick = false;
    Vec3 wallRideContact = {};
    Vec3 wallRideNormal = {};
    bool grappleSlingshot = false;
    bool anyJumpConsumed = false;
    bool wasOnGroundBefore = false;
    bool landed = false;
    float landImpactSpeed = 0.0f;
    bool hitJumpPad = false;
    Vec3 jumpPadPos = {};
    bool teleported = false;
    Vec3 teleportFrom = {};
    Vec3 teleportTo = {};
    Vec3 teleportDir = {};
    Vec3 teleportColor = {};
    bool fellInVoid = false;
};

bool probeSideWall(const ArenaMap& map, const Fighter& f, float sideSign, Vec3& outNormal) {
    Vec3 rDir = rightDir(f.yaw);
    Vec3 probeOff = rDir * (sideSign * 0.42f);
    float h = fighterHeight(f);
    float torsoYMin = f.pos.y + 0.35f;
    float torsoYMax = f.pos.y + h - 0.25f;
    Vec3 bmin = {
        f.pos.x - FIGHTER_HALF_W + probeOff.x,
        torsoYMin,
        f.pos.z - FIGHTER_HALF_W + probeOff.z
    };
    Vec3 bmax = {
        f.pos.x + FIGHTER_HALF_W + probeOff.x,
        torsoYMax,
        f.pos.z + FIGHTER_HALF_W + probeOff.z
    };
    if (!checkBoxCollision(map, bmin, bmax)) {
        return false;
    }

    Vec3 accum = {0.0f, 0.0f, 0.0f};
    for (const auto& br : map.brushes) {
        if (!br.solid) continue;
        if (!brushOverlapsAABB(br, bmin, bmax)) continue;
        Vec3 n = {0.0f, 0.0f, 0.0f};
        if (f.pos.x <= br.min.x)      n.x = -1.0f;
        else if (f.pos.x >= br.max.x) n.x =  1.0f;
        if (f.pos.z <= br.min.z)      n.z = -1.0f;
        else if (f.pos.z >= br.max.z) n.z =  1.0f;
        if (lengthSq(n) < 0.5f) {
            float dxNeg = std::fabs(f.pos.x - br.min.x);
            float dxPos = std::fabs(f.pos.x - br.max.x);
            float dzNeg = std::fabs(f.pos.z - br.min.z);
            float dzPos = std::fabs(f.pos.z - br.max.z);
            float minD = std::min({dxNeg, dxPos, dzNeg, dzPos});
            if (minD == dxNeg)      n = {-1.0f, 0.0f,  0.0f};
            else if (minD == dxPos) n = { 1.0f, 0.0f,  0.0f};
            else if (minD == dzNeg) n = { 0.0f, 0.0f, -1.0f};
            else                    n = { 0.0f, 0.0f,  1.0f};
        } else {
            n = normalize(n);
        }
        accum += n;
    }

    if (lengthSq(accum) > 1e-4f) {
        outNormal = normalize(accum);
    } else {
        outNormal = normalize(-probeOff);
    }
    return true;
}

void simulateFighterMovementCore(const ArenaMap& map, Fighter& f, const PlayerInput& in,
                                 float fDt, float rawDt, float gravScale, float speedMult,
                                 bool applyLook, MoveEvents* ev) {
    if (!f.alive || f.isSpectator || fDt <= 0.0f) return;

    // Movement cooldowns & camera springs
    f.slideCooldown     = std::max(0.0f, f.slideCooldown - fDt);
    f.wallKickCooldown  = std::max(0.0f, f.wallKickCooldown - fDt);
    f.jumpPadCooldown   = std::max(0.0f, f.jumpPadCooldown - fDt);
    f.teleportCooldown  = std::max(0.0f, f.teleportCooldown - fDt);
    f.wallKickRoll     *= std::exp(-9.0f * rawDt);
    if (std::fabs(f.wallKickRoll) < 0.0005f) f.wallKickRoll = 0.0f;
    f.landDip          *= std::exp(-12.5f * rawDt);
    if (std::fabs(f.landDip) < 0.0005f) f.landDip = 0.0f;

    if (applyLook) {
        f.yaw = wrapAngle(f.yaw + in.yawDelta);
        f.pitch = clampf(f.pitch + in.pitchDelta, -1.48f, 1.48f);
    }

    // Wish direction in XZ plane
    Vec3 fwd = forwardFlat(f.yaw);
    Vec3 right = rightDir(f.yaw);
    Vec3 wishVec = fwd * in.moveForward + right * in.moveRight;
    float wishLen = lengthXZ(wishVec);
    Vec3 wishDir = (wishLen > 1e-4f) ? (wishVec / wishLen) : Vec3{0.0f, 0.0f, 0.0f};
    float wishMag = clampf(wishLen, 0.0f, 1.0f);

    float maxGroundSpeed = BASE_RUN_SPEED * speedMult;
    float wishSpeed = maxGroundSpeed * wishMag;
    float maxSpd = (speedMult > 1.05f || f.blinkActiveTimer > 0.0f) ? MAX_HASTE_SPEED : MAX_AIR_SPEED;

    auto accelerate = [&](const Vec3& dir, float wSpeed, float accel) {
        if (wSpeed <= 1e-4f) return;
        float currentSpeed = f.vel.x * dir.x + f.vel.z * dir.z;
        float addSpeed = wSpeed - currentSpeed;
        if (addSpeed <= 0.0f) return;
        float accelSpeed = accel * fDt * wSpeed;
        if (accelSpeed > addSpeed) accelSpeed = addSpeed;
        f.vel.x += accelSpeed * dir.x;
        f.vel.z += accelSpeed * dir.z;
    };

    bool jumpedThisFrame = false;
    bool wasOnGround = f.onGround;
    if (ev) ev->wasOnGroundBefore = wasOnGround;

    // ------------------------------------------------------------------------
    // 1) Grappling Hook Pull & Slingshot Jump Cancel
    // ------------------------------------------------------------------------
    if (f.grappleActive) {
        f.grappleTimer -= fDt;
        Vec3 toAnchor = f.grapplePoint - f.centerPos();
        float dist = length(toAnchor);

        if (in.jumpPressed) {
            f.grappleActive = false;
            f.grappleTimer = 0.0f;
            f.vel.y = std::min(19.5f, std::max(f.vel.y, 2.0f) + 8.5f);
            f.onGround = false;
            jumpedThisFrame = true;
            if (ev) {
                ev->grappleSlingshot = true;
                ev->anyJumpConsumed = true;
            }
        } else if (dist <= 2.2f || f.grappleTimer <= 0.0f) {
            f.grappleActive = false;
            f.grappleTimer = 0.0f;
        } else {
            Vec3 pullDir = toAnchor / std::max(dist, 1e-4f);
            Vec3 targetVel = pullDir * GRAPPLE_PULL_SPEED;
            float blend = std::min(1.0f, 14.0f * fDt);
            f.vel = lerp(f.vel, targetVel, blend);
            f.onGround = false;
            f.isSliding = false;
            f.isWallRiding = false;
        }
    }

    // ------------------------------------------------------------------------
    // 2) Power-Slide Initiation, Slide-Jump, & Sliding Physics
    // ------------------------------------------------------------------------
    if (!f.grappleActive) {
        if (f.isSliding) {
            if (f.onGround && (in.jumpPressed || in.jumpHeld)) {
                f.isSliding = false;
                f.slideTimer = 0.0f;
                f.slideCooldown = CD_SLIDE;

                float horizSpd = lengthXZ(f.vel);
                Vec3 hopDir = (horizSpd > 0.5f) ? Vec3{f.vel.x / horizSpd, 0.0f, f.vel.z / horizSpd} : f.slideDir;
                f.vel.x += hopDir.x * 1.5f;
                f.vel.z += hopDir.z * 1.5f;
                f.vel.y = BASE_JUMP_SPEED * 1.05f;
                f.onGround = false;
                f.timeOffGround = 0.0f;
                jumpedThisFrame = true;
                if (ev) {
                    ev->slideJumped = true;
                    ev->anyJumpConsumed = true;
                }
            } else if (!f.onGround) {
                f.isSliding = false;
                f.slideTimer = 0.0f;
                f.slideCooldown = CD_SLIDE;
            } else {
                float prevSlideT = f.slideTimer;
                f.slideTimer -= fDt;

                float spd = lengthXZ(f.vel);
                if (spd > 0.001f) {
                    float drop = spd * 1.6f * fDt;
                    float newSpd = std::max(0.0f, spd - drop);
                    float scale = newSpd / spd;
                    f.vel.x *= scale;
                    f.vel.z *= scale;
                }

                if (wishMag > 0.1f) {
                    float curSpd = lengthXZ(f.vel);
                    float steerSpeed = clampf(std::max(curSpd, maxGroundSpeed), maxGroundSpeed, 24.0f);
                    accelerate(wishDir, steerSpeed, 2.4f);
                }

                float curSpd = lengthXZ(f.vel);
                if (curSpd > 1.0f) {
                    f.slideDir = {f.vel.x / curSpd, 0.0f, f.vel.z / curSpd};
                }

                int prevBucket = static_cast<int>(prevSlideT / 0.06f);
                int curBucket  = static_cast<int>(std::max(0.0f, f.slideTimer) / 0.06f);
                if (prevBucket != curBucket && ev) {
                    ev->slideSparkTick = true;
                }

                if (!in.crouchHeld || f.slideTimer <= 0.0f || curSpd < 5.5f) {
                    f.isSliding = false;
                    f.slideTimer = 0.0f;
                    f.slideCooldown = CD_SLIDE;
                }
            }
        } else if (f.onGround && f.slideCooldown <= 0.0f &&
                   (in.crouchPressed || (in.crouchHeld && (lengthXZ(f.vel) > 3.0f || wishMag > 0.1f)))) {
            f.isSliding = true;
            f.slideTimer = 0.82f;

            float curSpd = lengthXZ(f.vel);
            if (wishMag > 0.1f) {
                f.slideDir = wishDir;
            } else if (curSpd > 0.5f) {
                f.slideDir = {f.vel.x / curSpd, 0.0f, f.vel.z / curSpd};
            } else {
                f.slideDir = forwardFlat(f.yaw);
            }

            float boostSpeed = std::min(28.0f, std::max(curSpd + 5.8f, 17.8f * speedMult));
            f.vel.x = f.slideDir.x * boostSpeed;
            f.vel.z = f.slideDir.z * boostSpeed;
            if (ev) ev->startedSlide = true;
        }

        // --------------------------------------------------------------------
        // 3) Standard Bunnyhop Jump
        // --------------------------------------------------------------------
        if (!jumpedThisFrame && !f.isSliding && f.onGround && (in.jumpHeld || in.jumpPressed)) {
            f.vel.y = BASE_JUMP_SPEED;
            f.onGround = false;
            f.timeOffGround = 0.0f;
            jumpedThisFrame = true;
            if (ev) {
                ev->normalJumped = true;
                ev->anyJumpConsumed = true;
            }
        }

        // --------------------------------------------------------------------
        // 4) Wall-Riding Engagement & Continuation (Probe ±rightDir * 0.42f)
        // --------------------------------------------------------------------
        if (!f.onGround && !f.isSlamming && !jumpedThisFrame &&
            in.moveForward > 0.2f && f.wallRideTimer < 1.85f &&
            f.wallKickCooldown <= 0.0f && (lengthXZ(f.vel) > 5.8f || f.isWallRiding)) {

            Vec3 wallN = {0.0f, 0.0f, 0.0f};
            bool foundWall = false;
            if (f.isWallRiding) {
                float prefSide = (dot(right, f.wallRideNormal) <= 0.0f) ? 1.0f : -1.0f;
                foundWall = probeSideWall(map, f, prefSide, wallN);
                if (!foundWall) {
                    foundWall = probeSideWall(map, f, -prefSide, wallN);
                }
            } else {
                foundWall = probeSideWall(map, f, 1.0f, wallN);
                if (!foundWall) {
                    foundWall = probeSideWall(map, f, -1.0f, wallN);
                }
            }

            if (foundWall) {
                float prevWRT = f.wallRideTimer;
                f.isWallRiding = true;
                f.wallRideNormal = wallN;
                f.wallRideTimer += fDt;

                // Project & boost horizontal speed smoothly along the wall tangent (min 11.5 m/s)
                Vec3 tang = {-wallN.z, 0.0f, wallN.x};
                if (dot(tang, fwd) < 0.0f) tang = -tang;
                float targetSpd = std::max(lengthXZ(f.vel), 11.5f * speedMult);
                Vec3 targetXZ = tang * targetSpd;
                float blend = std::min(1.0f, 12.0f * fDt);
                f.vel.x += (targetXZ.x - f.vel.x) * blend;
                f.vel.z += (targetXZ.z - f.vel.z) * blend;
                f.vel.y = std::max(f.vel.y, -1.2f);

                int prevBucket = static_cast<int>(prevWRT / 0.07f);
                int curBucket  = static_cast<int>(f.wallRideTimer / 0.07f);
                if (prevBucket != curBucket && ev) {
                    ev->wallRideSparkTick = true;
                    ev->wallRideContact = f.centerPos() - wallN * FIGHTER_HALF_W;
                    ev->wallRideNormal = wallN;
                }
            } else {
                f.isWallRiding = false;
            }
        } else {
            f.isWallRiding = false;
        }

        // Smooth camera wall-ride roll lean
        float targetWallRoll = f.isWallRiding ? (dot(right, f.wallRideNormal) * 0.19f) : 0.0f;
        f.wallRideRoll += (targetWallRoll - f.wallRideRoll) * std::min(1.0f, 14.0f * rawDt);
        if (!f.isWallRiding && std::fabs(f.wallRideRoll) < 0.0005f) {
            f.wallRideRoll = 0.0f;
        }

        // --------------------------------------------------------------------
        // 5) Explosive Wall-Jump (while Wall-Riding OR brushing any wall!)
        // --------------------------------------------------------------------
        if (!jumpedThisFrame && !f.onGround && in.jumpPressed &&
            f.wallKickCooldown <= 0.0f && (f.isWallRiding || f.wallKicksLeft > 0)) {
            Vec3 wallNormal = {0.0f, 0.0f, 0.0f};
            bool hitWall = false;

            if (f.isWallRiding && lengthSq(f.wallRideNormal) > 0.25f) {
                wallNormal = normalize(f.wallRideNormal);
                hitWall = true;
            } else {
                static constexpr Vec3 probeDirs[4] = {
                    { 1.0f, 0.0f,  0.0f},
                    {-1.0f, 0.0f,  0.0f},
                    { 0.0f, 0.0f,  1.0f},
                    { 0.0f, 0.0f, -1.0f}
                };
                const float torsoYMin = f.pos.y + 0.35f;
                const float torsoYMax = f.pos.y + fighterHeight(f) - 0.25f;
                Vec3 firstNormal = {0.0f, 0.0f, 0.0f};

                for (const Vec3& pd : probeDirs) {
                    Vec3 bmin = {
                        f.pos.x - FIGHTER_HALF_W + pd.x * 0.38f,
                        torsoYMin,
                        f.pos.z - FIGHTER_HALF_W + pd.z * 0.38f
                    };
                    Vec3 bmax = {
                        f.pos.x + FIGHTER_HALF_W + pd.x * 0.38f,
                        torsoYMax,
                        f.pos.z + FIGHTER_HALF_W + pd.z * 0.38f
                    };
                    if (checkBoxCollision(map, bmin, bmax)) {
                        Vec3 n = -pd;
                        if (!hitWall) {
                            firstNormal = n;
                            hitWall = true;
                        }
                        wallNormal += n;
                    }
                }
                if (hitWall) {
                    wallNormal = (lengthSq(wallNormal) < 1e-4f) ? firstNormal : normalize(wallNormal);
                }
            }

            if (hitWall) {
                f.vel.y = 10.2f;
                Vec3 boost = wallNormal * 9.0f + forwardFlat(f.yaw) * 5.0f;
                f.vel.x += boost.x;
                f.vel.z += boost.z;
                float xzSpd = lengthXZ(f.vel);
                float wallCap = std::max(28.0f, maxSpd);
                if (xzSpd > wallCap) {
                    float sc = wallCap / xzSpd;
                    f.vel.x *= sc;
                    f.vel.z *= sc;
                }

                if (f.wallKicksLeft > 0) f.wallKicksLeft--;
                f.wallKickCooldown = 0.24f;
                f.wallKickRoll = dot(rightDir(f.yaw), wallNormal) * 0.16f;
                f.isWallRiding = false;
                f.wallRideTimer = 0.0f;
                f.isSlamming = false;
                jumpedThisFrame = true;

                if (ev) {
                    ev->wallJumped = true;
                    ev->anyJumpConsumed = true;
                    ev->wallJumpNormal = wallNormal;
                    ev->wallJumpContact = f.centerPos() - wallNormal * FIGHTER_HALF_W;
                }
            }
        }

        // --------------------------------------------------------------------
        // 6) Quake Ground Friction/Accel vs Air Strafe-Jump + CPMA Control + Gravity
        // --------------------------------------------------------------------
        if (f.onGround && !f.isSliding) {
            float spd = lengthXZ(f.vel);
            if (spd > 0.001f) {
                constexpr float stopSpeed = 3.2f;
                float control = (spd < stopSpeed) ? stopSpeed : spd;
                float drop = control * 6.8f * fDt;
                float newSpd = std::max(0.0f, spd - drop);
                float scale = newSpd / spd;
                f.vel.x *= scale;
                f.vel.z *= scale;
            } else {
                f.vel.x = 0.0f;
                f.vel.z = 0.0f;
            }
            accelerate(wishDir, wishSpeed, 11.0f);
        } else if (!f.onGround) {
            if (!f.isWallRiding) {
                bool pureStrafe  = (std::fabs(in.moveForward) < 0.05f && std::fabs(in.moveRight) > 0.10f);
                bool pureForward = (std::fabs(in.moveForward) > 0.10f && std::fabs(in.moveRight) < 0.05f);

                if (pureStrafe) {
                    float airWish = std::min(wishSpeed, 2.4f);
                    accelerate(wishDir, airWish, 54.0f);
                } else {
                    accelerate(wishDir, wishSpeed, 2.25f);
                }

                if (pureForward && wishMag > 0.1f) {
                    float spd = lengthXZ(f.vel);
                    if (spd > 0.1f) {
                        Vec3 velDir = {f.vel.x / spd, 0.0f, f.vel.z / spd};
                        float d = velDir.x * wishDir.x + velDir.z * wishDir.z;
                        if (d > 0.0f) {
                            float k = 68.0f * d * d * fDt;
                            Vec3 steered = {velDir.x * spd + wishDir.x * k, 0.0f, velDir.z * spd + wishDir.z * k};
                            float sl = lengthXZ(steered);
                            if (sl > 1e-4f) {
                                f.vel.x = (steered.x / sl) * spd;
                                f.vel.z = (steered.z / sl) * spd;
                            }
                        }
                    }
                }
            }

            // Gravity (0.22x while Wall-Riding!)
            float grav = BASE_GRAVITY * gravScale * (f.isWallRiding ? 0.22f : 1.0f);
            f.vel.y -= grav * fDt;
            if (f.isWallRiding) {
                f.vel.y = std::max(f.vel.y, -1.2f);
            }
            if (f.isSlamming) {
                f.vel.y = std::min(f.vel.y, -30.0f);
            }
        }
    }

    // Soft horizontal speed cap (allow full grapple pull speed while grappling)
    float activeCap = f.grappleActive ? std::max(maxSpd, GRAPPLE_PULL_SPEED) : maxSpd;
    float curXZ = lengthXZ(f.vel);
    if (curXZ > activeCap) {
        float scale = activeCap / curXZ;
        f.vel.x *= scale;
        f.vel.z *= scale;
    }

    // ------------------------------------------------------------------------
    // 7) Sub-stepped Collision + Stair Step-Up (V5.0 high-FPS fix preserved!)
    // ------------------------------------------------------------------------
    const float activeH = fighterHeight(f);
    Vec3 prevPos = f.pos;
    float preImpactVelY = f.vel.y;
    float totalHorizMove = lengthXZ(f.vel) * fDt;
    int substeps = std::max(1, std::min(4, static_cast<int>(std::ceil(totalHorizMove / 0.32f))));
    float subDt = fDt / static_cast<float>(substeps);

    for (int s = 0; s < substeps; ++s) {
        Vec3 stepStart = f.pos;
        float dx = f.vel.x * subDt;
        float dz = f.vel.z * subDt;
        bool canStepUp = !jumpedThisFrame && !f.isSlamming && !f.grappleActive &&
                         (f.onGround || isNearGround(map, f.pos, 0.15f));

        HorizResult resA = moveHorizontalAxis(map, stepStart, dx, dz, activeH);

        bool steppedUp = false;
        if ((resA.hitX || resA.hitZ) && canStepUp) {
            VertResult lift = moveVerticalAxis(map, stepStart, STEP_HEIGHT, activeH);
            float liftedAmt = lift.y - stepStart.y;
            float intended = std::sqrt(dx * dx + dz * dz);
            if (liftedAmt > 0.02f && intended > 1e-7f) {
                float probe = std::max(intended, 0.06f);
                float pdx = dx / intended * probe;
                float pdz = dz / intended * probe;
                Vec3 liftedPos = {stepStart.x, lift.y, stepStart.z};
                HorizResult resB = moveHorizontalAxis(map, liftedPos, pdx, pdz, activeH);
                VertResult drop = moveVerticalAxis(map, resB.pos, -(liftedAmt + 0.04f), activeH);
                Vec3 steppedPos = {resB.pos.x, drop.y, resB.pos.z};
                bool climbed = drop.hitFloor && drop.y > stepStart.y + 0.02f;
                if (climbed && !fighterCollidesAt(map, steppedPos, activeH)) {
                    f.pos = steppedPos;
                    if (resB.hitX) f.vel.x = 0.0f;
                    if (resB.hitZ) f.vel.z = 0.0f;
                    f.onGround = true;
                    steppedUp = true;
                }
            }
        }

        if (!steppedUp) {
            f.pos = resA.pos;
            if (resA.hitX) f.vel.x = 0.0f;
            if (resA.hitZ) f.vel.z = 0.0f;
        }

        float dy = f.vel.y * subDt;
        VertResult vr = moveVerticalAxis(map, f.pos, dy, activeH);
        f.pos.y = vr.y;

        if (vr.hitFloor) {
            if (f.vel.y < preImpactVelY) preImpactVelY = f.vel.y;
            f.vel.y = 0.0f;
            f.onGround = true;
        } else if (vr.hitCeil) {
            if (f.vel.y > 0.0f) f.vel.y = 0.0f;
        } else {
            if (f.vel.y <= 0.05f && !jumpedThisFrame && !f.grappleActive && isNearGround(map, f.pos, 0.03f)) {
                f.onGround = true;
                if (f.vel.y < 0.0f) f.vel.y = 0.0f;
            } else {
                f.onGround = false;
            }
        }
    }

    if (f.isSliding && !f.onGround) {
        f.isSliding = false;
        f.slideTimer = 0.0f;
        f.slideCooldown = CD_SLIDE;
    }

    unstickFighter(map, f.pos, prevPos, fighterHeight(f));

    // Smooth eye height interpolation between standing and power-slide
    float targetEyeH = f.isSliding ? FIGHTER_SLIDE_EYE_H : FIGHTER_EYE_H;
    f.eyeHeightCurrent += (targetEyeH - f.eyeHeightCurrent) * std::min(1.0f, 16.0f * rawDt);

    // Clamp inside outer arena bounds & detect void kill plane
    f.pos.x = clampf(f.pos.x, map.mapMin.x + FIGHTER_HALF_W, map.mapMax.x - FIGHTER_HALF_W);
    f.pos.z = clampf(f.pos.z, map.mapMin.z + FIGHTER_HALF_W, map.mapMax.z - FIGHTER_HALF_W);
    if (f.pos.y < map.voidKillY || f.pos.y < map.mapMin.y - 4.0f) {
        if (ev) ev->fellInVoid = true;
        return;
    }

    // Touchdown landing dip spring & wall-kick/wall-ride reset
    if (f.onGround) {
        if (!wasOnGround) {
            float impactSpd = std::max(0.0f, -preImpactVelY);
            if (impactSpd > 2.2f) {
                f.landDip = std::min(1.0f, f.landDip + clampf((impactSpd - 2.0f) / 14.0f, 0.08f, 0.90f));
            }
            if (ev) {
                ev->landed = true;
                ev->landImpactSpeed = impactSpd;
            }
        }
        f.timeOffGround = 0.0f;
        f.wallKicksLeft = 2;
        f.isWallRiding = false;
        f.wallRideTimer = 0.0f;
    } else {
        f.timeOffGround += fDt;
    }

    // Jump Pads
    if (f.jumpPadCooldown <= 0.0f) {
        for (const auto& pad : map.jumpPads) {
            float dx = f.pos.x - pad.pos.x;
            float dz = f.pos.z - pad.pos.z;
            float horizDist = std::sqrt(dx * dx + dz * dz);
            if (horizDist <= pad.radius + FIGHTER_HALF_W * 0.45f &&
                f.pos.y >= pad.pos.y - 0.55f && f.pos.y <= pad.pos.y + 1.15f) {
                f.vel = pad.launchVel;
                if (gravScale < 0.75f) {
                    f.vel.y *= 0.80f;
                }
                f.onGround = false;
                f.wallKicksLeft = 2;
                f.isWallRiding = false;
                f.wallRideTimer = 0.0f;
                f.grappleActive = false;
                f.grappleTimer = 0.0f;
                f.isSlamming = false;
                f.isSliding = false;
                f.slideTimer = 0.0f;
                f.jumpPadCooldown = 0.30f;
                if (ev) {
                    ev->hitJumpPad = true;
                    ev->jumpPadPos = pad.pos;
                }
                break;
            }
        }
    }

    // Twin Rift Teleporters
    if (f.teleportCooldown <= 0.0f) {
        for (const auto& tp : map.teleporters) {
            float dx = f.pos.x - tp.entryPos.x;
            float dz = f.pos.z - tp.entryPos.z;
            float horizDist = std::sqrt(dx * dx + dz * dz);
            if (horizDist <= tp.radius + FIGHTER_HALF_W * 0.35f &&
                f.pos.y >= tp.entryPos.y - 0.50f && f.pos.y <= tp.entryPos.y + 2.25f) {
                Vec3 fromPos = f.centerPos();
                float preservedSpd = std::max(lengthXZ(f.vel), 10.5f);
                Vec3 exitDir = forwardFlat(tp.exitYaw);

                f.pos = tp.exitPos;
                f.vel.x = exitDir.x * preservedSpd;
                f.vel.z = exitDir.z * preservedSpd;
                f.vel.y = std::max(f.vel.y, 1.6f);
                f.yaw = wrapAngle(tp.exitYaw);
                f.onGround = false;
                f.isWallRiding = false;
                f.wallRideTimer = 0.0f;
                f.grappleActive = false;
                f.grappleTimer = 0.0f;
                f.isSlamming = false;
                f.isSliding = false;
                f.slideTimer = 0.0f;
                f.teleportCooldown = 0.55f;

                unstickFighter(map, f.pos, tp.exitPos + Vec3{0.0f, 0.2f, 0.0f});
                if (ev) {
                    ev->teleported = true;
                    ev->teleportFrom = fromPos;
                    ev->teleportTo = f.centerPos();
                    ev->teleportDir = exitDir;
                    ev->teleportColor = tp.color;
                }
                break;
            }
        }
    }

    // Bobbing, leg animation, air-turn shake & banking roll
    float speedXZ = lengthXZ(f.vel);
    float speedUPS = speedXZ * 30.48f;
    if (speedUPS > f.peakSpeedUPS) {
        f.peakSpeedUPS = speedUPS;
    }
    if (f.onGround && !f.isSliding && speedXZ > 0.4f) {
        f.bobPhase += speedXZ * 0.85f * fDt;
    }
    f.animWalkPhase += (f.onGround ? (speedXZ * 1.15f) : 2.2f) * fDt;

    if (!f.onGround) {
        float turnRate = std::abs(in.yawDelta) / std::max(rawDt, 0.004f);
        float speedFactor = clampf(speedXZ / 14.0f, 0.3f, 1.4f);
        float targetShake = clampf(turnRate * 0.035f * speedFactor, 0.0f, 1.0f);
        if (targetShake > f.airTurnShake) {
            f.airTurnShake += (targetShake - f.airTurnShake) * std::min(1.0f, 14.0f * rawDt);
        } else {
            f.airTurnShake *= std::exp(-12.0f * rawDt);
        }
        f.airTurnPhase += rawDt * 34.0f;
        if (f.airTurnPhase > TWO_PI * 64.0f) {
            f.airTurnPhase -= TWO_PI * 64.0f;
        }
    } else {
        f.airTurnShake *= std::exp(-12.0f * rawDt);
        if (f.airTurnShake < 0.001f) {
            f.airTurnShake = 0.0f;
        }
    }

    float strafeVel = dot(f.vel, rightDir(f.yaw));
    float strafeTerm = clampf(-strafeVel * 0.0042f, -0.045f, 0.045f);
    float airTurnBank = (!f.onGround) ? clampf(in.yawDelta * 1.8f, -0.055f, 0.055f) : 0.0f;
    float targetRoll = clampf(strafeTerm + airTurnBank, -0.075f, 0.075f);
    f.strafeRoll += (targetRoll - f.strafeRoll) * std::min(1.0f, 12.0f * rawDt);
}

// ----------------------------------------------------------------------------
// Fighter Full Authoritative Tick (Combat + Abilities + Movement + Hazards)
// ----------------------------------------------------------------------------

void updateFighter(GameState& gs, Fighter& f, const PlayerInput& in, float fDt, float rawDt) {
    // Spectators never participate in combat, spawns, or physics
    if (f.isSpectator) {
        f.alive = false;
        f.isSliding = false;
        f.isWallRiding = false;
        f.grappleActive = false;
        f.lightningActive = false;
        f.airTurnShake *= std::exp(-12.0f * rawDt);
        f.zoomFactor += (0.0f - f.zoomFactor) * std::min(1.0f, 14.0f * rawDt);
        return;
    }

    // Visual flashes, timers, multi-kill window & Aegis shield decay
    f.hitFlashTimer    = std::max(0.0f, f.hitFlashTimer - rawDt);
    f.hurtFlashTimer   = std::max(0.0f, f.hurtFlashTimer - rawDt * 1.9f);
    f.muzzleFlashTimer = std::max(0.0f, f.muzzleFlashTimer - rawDt);
    f.weaponRecoil     = std::max(0.0f, f.weaponRecoil - rawDt * 6.5f);
    f.weaponSwitchAnim = std::max(0.0f, f.weaponSwitchAnim - rawDt * 5.8f);
    f.slideBlowback    = std::max(0.0f, f.slideBlowback - rawDt * 7.5f);
    f.inspectAnim      = std::max(0.0f, f.inspectAnim - rawDt / 1.1f);
    f.swordParryTimer  = std::max(0.0f, f.swordParryTimer - rawDt);
    f.repulsorFlash    = std::max(0.0f, f.repulsorFlash - rawDt);
    f.quadTimer        = std::max(0.0f, f.quadTimer - rawDt);
    f.tauntCooldown    = std::max(0.0f, f.tauntCooldown - rawDt);
    f.tauntBubbleTimer = std::max(0.0f, f.tauntBubbleTimer - rawDt);
    f.lightningActive  = false;

    if (f.shieldTimer > 0.0f) {
        f.shieldTimer = std::max(0.0f, f.shieldTimer - rawDt);
        if (f.shieldTimer <= 0.0f) {
            f.shieldHP = 0;
        }
    }

    if (f.multiKillWindow > 0.0f) {
        f.multiKillWindow = std::max(0.0f, f.multiKillWindow - rawDt);
        if (f.multiKillWindow <= 0.0f) {
            f.multiKillCount = 0;
        }
    }

    // Dead state: tick respawn
    if (!f.alive) {
        f.isSliding = false;
        f.isWallRiding = false;
        f.grappleActive = false;
        f.airTurnShake *= std::exp(-12.0f * rawDt);
        f.zoomFactor += (0.0f - f.zoomFactor) * std::min(1.0f, 14.0f * rawDt);
        f.respawnTimer -= rawDt;
        if (f.respawnTimer <= 0.0f && gs.screen == GameScreen::Playing) {
            respawnFighter(gs, f);
        }
        return;
    }

    // Health regeneration after a while without taking damage (never into overheal)
    f.timeSinceDamage += rawDt;
    if (gs.optRegen && f.timeSinceDamage >= REGEN_DELAY && f.health < REGEN_CAP) {
        f.regenCarry += REGEN_RATE * rawDt;
        int heal = static_cast<int>(f.regenCarry);
        if (heal > 0) {
            f.regenCarry -= static_cast<float>(heal);
            f.health = std::min(REGEN_CAP, f.health + heal);
        }
    } else if (f.health >= REGEN_CAP) {
        f.regenCarry = 0.0f;
    }

    // Non-movement cooldowns tick with fighter's effective dt
    f.fireCooldown      = std::max(0.0f, f.fireCooldown - fDt);
    f.sprayHeat         = std::max(0.0f, f.sprayHeat - rawDt * ((in.fireHeld || in.firePressed) ? 0.0f : 2.5f));
    if (f.spawnProtect > 0.0f) {
        f.spawnProtect = std::max(0.0f, f.spawnProtect - rawDt);
        // Attacking ends it, but the first second always stays so you can't be farmed while spawning in
        if ((in.fireHeld || in.firePressed || in.meleePressed) && f.spawnProtect < SPAWN_PROTECT_SEC - 1.0f) f.spawnProtect = 0.0f;
    }
    f.meleeCooldown     = std::max(0.0f, f.meleeCooldown - fDt);
    f.meleeAnim         = std::max(0.0f, f.meleeAnim - rawDt * 3.2f);
    f.blinkCooldown     = std::max(0.0f, f.blinkCooldown - fDt);
    f.blinkActiveTimer  = std::max(0.0f, f.blinkActiveTimer - rawDt);
    f.activeUseCooldown = std::max(0.0f, f.activeUseCooldown - fDt);
    f.lavaTickTimer     = std::max(0.0f, f.lavaTickTimer - fDt);

    // [H] Weapon Inspect Flourish (1.0 -> 0.0 over 1.1s)
    if (in.inspectPressed && f.inspectAnim <= 0.05f && gs.screen == GameScreen::Playing) {
        f.inspectAnim = 1.0f;
    }

    // Hold RMB smooth precision zoom (0..1 at rate 14.0f * dt)
    float targetZoom = in.zoomHeld ? 1.0f : 0.0f;
    f.zoomFactor += (targetZoom - f.zoomFactor) * std::min(1.0f, 14.0f * rawDt);
    f.zoomFactor = clampf(f.zoomFactor, 0.0f, 1.0f);

    // Quick-Taunt [V]
    if (in.tauntPressed && f.tauntCooldown <= 0.0f && gs.screen == GameScreen::Playing) {
        static constexpr const char* TAUNT_LINES[4] = {
            "BRING IT ON!", "IS THAT ALL?", "TOO SLOW!", "NEXT!"
        };
        int idx = static_cast<int>(gs.randRange(0.0f, 3.99f));
        idx = std::clamp(idx, 0, 3);
        f.tauntCooldown = 3.5f;
        f.tauntBubbleTimer = 2.6f;
        f.tauntText = TAUNT_LINES[idx];
        if (f.isBot) {
            pushSpatialSound(gs, botVoiceForArchetype(f.archetype), f.centerPos(), 0.90f,
                             gs.randRange(0.95f, 1.05f), 58.0f);
        } else if (isLocalPlayer(gs, f)) {
            gs.pushSound(SoundId::PlayerTaunt, 0.96f, 1.0f, 0.0f);
        } else {
            pushSpatialSound(gs, SoundId::PlayerTaunt, f.centerPos(), 0.88f,
                             gs.randRange(0.96f, 1.04f), 58.0f);
        }
        gs.pushFeed(f.name + ": \"" + f.tauntText + "\"", f.accentColor);
    }

    // Visor-colored dash trail particles during Phase Dash
    if (f.blinkActiveTimer > 0.0f) {
        spawnParticle(gs, f.centerPos() + Vec3{gs.randRange(-0.2f, 0.2f), gs.randRange(-0.3f, 0.3f), gs.randRange(-0.2f, 0.2f)},
                      -f.vel * 0.12f, f.custom.visorColor(), 0.12f, 0.22f, 0.0f);
    }

    // Look rotation (applied before weapon/ability aim checks)
    f.yaw = wrapAngle(f.yaw + in.yawDelta);
    f.pitch = clampf(f.pitch + in.pitchDelta, -1.48f, 1.48f);

    // Wish direction in XZ plane
    Vec3 fwd = forwardFlat(f.yaw);
    Vec3 right = rightDir(f.yaw);
    Vec3 wishVec = fwd * in.moveForward + right * in.moveRight;
    float wishLen = lengthXZ(wishVec);
    Vec3 wishDir = (wishLen > 1e-4f) ? (wishVec / wishLen) : Vec3{0.0f, 0.0f, 0.0f};

    // Weapons & Abilities
    handleWeaponSwitch(gs, f, in);
    handleAbilities(gs, f, in, wishDir);

    if (in.meleePressed && f.meleeCooldown <= 0.0f && gs.screen == GameScreen::Playing) {
        performMelee(gs, f, MELEE_DAMAGE, MELEE_RANGE, false);
        f.meleeCooldown = MELEE_COOLDOWN;
        f.fireCooldown = std::max(f.fireCooldown, 0.25f);
    }

    if ((in.fireHeld || in.firePressed) && gs.screen == GameScreen::Playing) {
        if (f.fireCooldown <= 0.0f) {
            fireWeapon(gs, f);
        } else if (f.weapon == WeaponType::Lightning &&
                   f.hasWeapon[static_cast<int>(WeaponType::Lightning)] &&
                   f.ammo[static_cast<int>(WeaponType::Lightning)] >= WEAPON_TABLE[static_cast<int>(WeaponType::Lightning)].ammoPerShot) {
            Vec3 eye = f.eyePos();
            Vec3 aimDir = forwardDir(f.yaw, f.pitch);
            LightningRayResult trace = traceLightningBeam(gs, f, eye, aimDir);
            f.lightningActive = true;
            f.lightningEnd = trace.endPoint;
        }
    }

    // Execute shared deterministic movement step!
    float gravScale = isLowGravityActive(gs) ? 0.48f : 1.0f;
    float speedMult = isHyperSpeedActive(gs) ? 1.32f : 1.0f;
    MoveEvents moveEv;
    simulateFighterMovementCore(gs.map, f, in, fDt, rawDt, gravScale, speedMult, false, &moveEv);

    // Mid-air [JUMP] triggers Jet Double-Jump if holding DoubleJump & didn't wall-kick/grapple-slingshot!
    if (!moveEv.anyJumpConsumed && !moveEv.wasOnGroundBefore && !f.onGround &&
        in.jumpPressed && f.heldActive == ActiveAbilityType::DoubleJump &&
        f.activeCharges > 0 && f.activeUseCooldown <= 0.0f) {
        triggerDoubleJump(gs, f, wishDir);
    }

    // Emit VFX & audio from movement events
    if (moveEv.startedSlide) {
        spawnSlideSparks(gs, f.pos, f.slideDir, 10);
        pushSpatialSound(gs, SoundId::SlideStart, f.pos, isLocalPlayer(gs, f) ? 0.88f : 0.55f,
                         gs.randRange(0.95f, 1.06f), 32.0f);
    }
    if (moveEv.slideSparkTick) {
        spawnSlideSparks(gs, f.pos, f.slideDir, 3);
    }
    if (moveEv.slideJumped) {
        spawnSlideSparks(gs, f.pos, f.slideDir, 8);
        pushSpatialSound(gs, SoundId::Jump, f.pos, isLocalPlayer(gs, f) ? 0.58f : 0.42f,
                         gs.randRange(1.10f, 1.20f), 30.0f);
    }
    if (moveEv.normalJumped) {
        pushSpatialSound(gs, SoundId::Jump, f.pos, isLocalPlayer(gs, f) ? 0.45f : 0.35f,
                         gs.randRange(0.95f, 1.06f), 28.0f);
    }
    if (moveEv.grappleSlingshot) {
        Vec3 col = activeAbilityColor(ActiveAbilityType::Grapple);
        spawnBurst(gs, f.centerPos(), 10, col, 2.0f, 8.0f, 0.07f, 0.14f, 0.12f, 0.28f, 0.10f);
        pushSpatialSound(gs, SoundId::Jump, f.pos, isLocalPlayer(gs, f) ? 0.72f : 0.50f, 1.24f, 34.0f);
    }
    if (moveEv.wallRideSparkTick) {
        spawnBurst(gs, moveEv.wallRideContact, 3, {0.35f, 0.94f, 1.00f},
                   1.5f, 5.0f, 0.05f, 0.10f, 0.10f, 0.22f, 0.25f,
                   moveEv.wallRideNormal * 2.2f);
    }
    if (moveEv.wallJumped) {
        spawnBurst(gs, moveEv.wallJumpContact, 14, {0.35f, 0.94f, 1.00f},
                   2.5f, 8.5f, 0.06f, 0.13f, 0.14f, 0.32f, 0.35f,
                   moveEv.wallJumpNormal * 3.8f + Vec3{0.0f, 2.2f, 0.0f});
        spawnShockwave(gs, moveEv.wallJumpContact, moveEv.wallJumpNormal, {0.35f, 0.94f, 1.00f}, 1.9f, 0.22f);
        pushSpatialSound(gs, SoundId::WallKick, moveEv.wallJumpContact, isLocalPlayer(gs, f) ? 0.92f : 0.65f,
                         gs.randRange(0.95f, 1.08f), 36.0f);
    }
    if (f.isSlamming && !f.onGround) {
        spawnParticle(gs, f.centerPos(), {gs.randRange(-1.0f, 1.0f), 4.0f, gs.randRange(-1.0f, 1.0f)},
                      {1.0f, 0.44f, 0.16f}, 0.12f, 0.16f, 0.0f);
    }
    if (f.grappleActive && gs.rand01() < 0.45f) {
        Vec3 col = activeAbilityColor(ActiveAbilityType::Grapple);
        spawnParticle(gs, lerp(f.centerPos(), f.grapplePoint, gs.randRange(0.15f, 0.90f)),
                      {gs.randRange(-0.8f, 0.8f), gs.randRange(-0.8f, 0.8f), gs.randRange(-0.8f, 0.8f)},
                      col, 0.07f, 0.14f, 0.0f);
    }

    // Space-void kill plane
    if (moveEv.fellInVoid) {
        DamageMeta meta;
        meta.cause = "FELL INTO THE VOID";
        applyDamage(gs, f, nullptr, 999, f.pos, meta);
        return;
    }

    // Grav-Slam touchdown impact
    if (moveEv.landed && f.isSlamming) {
        triggerGravSlamImpact(gs, f, false);
    }

    // Jump Pad VFX & Sound
    if (moveEv.hitJumpPad) {
        spawnBurst(gs, moveEv.jumpPadPos + Vec3{0.0f, 0.25f, 0.0f}, 16, {1.0f, 0.72f, 0.15f},
                   2.0f, 7.5f, 0.09f, 0.18f, 0.20f, 0.50f, 0.10f, {0.0f, 6.0f, 0.0f});
        spawnShockwave(gs, moveEv.jumpPadPos + Vec3{0.0f, 0.15f, 0.0f}, {0.0f, 1.0f, 0.0f},
                       {1.0f, 0.72f, 0.15f}, 2.8f, 0.28f);
        pushSpatialSound(gs, SoundId::JumpPad, moveEv.jumpPadPos, 0.95f, 1.0f);
    }

    // Teleporter VFX & Sound
    if (moveEv.teleported) {
        spawnBurst(gs, moveEv.teleportFrom, 16, moveEv.teleportColor, 2.5f, 8.5f, 0.10f, 0.20f, 0.20f, 0.45f, 0.05f);
        spawnBurst(gs, moveEv.teleportTo, 20, moveEv.teleportColor, 3.0f, 9.5f, 0.10f, 0.22f, 0.22f, 0.50f, 0.05f);
        spawnShockwave(gs, moveEv.teleportTo, moveEv.teleportDir, moveEv.teleportColor, 3.2f, 0.32f);
        pushSpatialSound(gs, SoundId::Teleport, moveEv.teleportTo, 0.95f, 1.0f);
        if (isLocalPlayer(gs, f)) {
            gs.screenShake = std::max(gs.screenShake, 0.14f);
        }
    }

    // Magma Pit Hazard (18 dmg / 0.45s + upward Quake lava bounce!)
    if (f.alive && f.lavaTickTimer <= 0.0f && checkLavaHazard(gs.map, f.pos)) {
        f.lavaTickTimer = 0.45f;
        f.vel.y = std::max(f.vel.y, 10.5f);
        f.onGround = false;
        f.isSlamming = false;
        f.isSliding = false;
        f.isWallRiding = false;
        f.grappleActive = false;

        spawnBurst(gs, f.pos + Vec3{0.0f, 0.25f, 0.0f}, 18, {1.0f, 0.38f, 0.06f},
                   2.5f, 8.5f, 0.10f, 0.22f, 0.20f, 0.55f, 0.40f, {0.0f, 5.5f, 0.0f});
        DamageMeta meta;
        meta.cause = "MAGMA PIT";
        applyDamage(gs, f, nullptr, 18, f.pos, meta);
        if (!f.alive) return;
    }
}

void resolveFighterSeparation(const ArenaMap& map, Fighter& a, Fighter& b) {
    if (!a.alive || !b.alive || a.isSpectator || b.isSpectator) return;
    float hA = fighterHeight(a);
    float hB = fighterHeight(b);
    if (a.pos.y + hA < b.pos.y || b.pos.y + hB < a.pos.y) return;

    float dx = b.pos.x - a.pos.x;
    float dz = b.pos.z - a.pos.z;
    float distSq = dx * dx + dz * dz;
    float minDist = FIGHTER_HALF_W * 1.95f;
    if (distSq < minDist * minDist && distSq > 1e-6f) {
        float dist = std::sqrt(distSq);
        float overlap = (minDist - dist) * 0.5f;
        Vec3 push = {dx / dist * overlap, 0.0f, dz / dist * overlap};
        Vec3 candA = a.pos - push;
        Vec3 candB = b.pos + push;
        if (!fighterCollidesAt(map, candA, hA)) a.pos = candA;
        if (!fighterCollidesAt(map, candB, hB)) b.pos = candB;
    }
}

// ----------------------------------------------------------------------------
// Projectiles (Rockets, Grenades, Plasma, Flak Shards, Singularity Nova)
// ----------------------------------------------------------------------------

void handleDirectProjectileHit(GameState& gs, Projectile& p, Fighter* shooter,
                               Fighter& hitTarget, const Vec3& hitPos, const Vec3& dir) {
    if (shooter) shooter->shotsHit++;

    const WeaponStats& stats = WEAPON_TABLE[static_cast<int>(p.type)];
    const float quadMult = p.boostedQuad ? QUAD_MULT : 1.0f;
    const bool isBank = hasProjectileBounced(p);

    if (p.type == WeaponType::Rocket || p.type == WeaponType::Grenade) {
        const bool isGrenade = (p.type == WeaponType::Grenade);
        if (shooter && !isGrenade) shooter->directRockets++;
        bool isAirshot = (!hitTarget.onGround && hitTarget.timeOffGround > 0.25f);
        int baseDmg = stats.damage + (isAirshot ? 15 : 0);
        int totalDmg = static_cast<int>(std::lround(static_cast<float>(baseDmg) * quadMult));

        if (isAirshot && shooter) {
            shooter->airshots++;
            shooter->blinkCooldown = std::max(0.0f, shooter->blinkCooldown - 1.4f);
            gs.pushSound(SoundId::AirshotChime, 0.95f, 1.0f, 0.0f);
            if (isLocalPlayer(gs, *shooter)) {
                gs.setBanner("AIRSHOT! +15 BONUS", {1.0f, 0.88f, 0.20f}, 2.2f);
            }
            gs.pushFeed(shooter->name + " AIRSHOT! +15 BONUS", {1.0f, 0.88f, 0.20f});
        }

        hitTarget.vel += dir * (isGrenade ? 14.0f : 13.5f) + Vec3{0.0f, 5.4f, 0.0f};
        hitTarget.onGround = false;

        DamageMeta meta;
        meta.weaponType = p.type;
        meta.hasWeaponType = true;
        meta.isAirshot = isAirshot;
        meta.isReflected = p.reflected;
        meta.isBankShot = isBank;
        if (isGrenade) {
            meta.cause = p.reflected ? "REFLECTED GRENADE"
                                     : (isAirshot ? "AIRSHOT GRENADE" : "LOBBER GRENADE");
        } else {
            meta.cause = p.reflected ? "REFLECTED ROCKET"
                                     : (isAirshot ? "AIRSHOT ROCKET" : "HELLBORE ROCKET");
        }
        applyDamage(gs, hitTarget, shooter, totalDmg, hitPos, meta);
        triggerExplosion(gs, hitPos, p, &hitTarget);
    } else if (p.type == WeaponType::Nova) {
        int totalDmg = static_cast<int>(std::lround(static_cast<float>(stats.damage) * quadMult));
        hitTarget.vel += dir * stats.knockback + Vec3{0.0f, 7.0f, 0.0f};
        hitTarget.onGround = false;
        DamageMeta meta;
        meta.cause = p.reflected ? "REFLECTED NOVA" : "SINGULARITY BFG";
        meta.weaponType = WeaponType::Nova;
        meta.hasWeaponType = true;
        meta.isReflected = p.reflected;
        applyDamage(gs, hitTarget, shooter, totalDmg, hitPos, meta);
        triggerExplosion(gs, hitPos, p, &hitTarget);
    } else if (p.type == WeaponType::Flak) {
        int totalDmg = static_cast<int>(std::lround(static_cast<float>(stats.damage) * quadMult));
        hitTarget.vel += dir * (stats.knockback * 0.55f) + Vec3{0.0f, 1.0f, 0.0f};
        DamageMeta meta;
        meta.cause = p.reflected ? "REFLECTED FLAK" : "FLAK-SHREDDER";
        meta.weaponType = WeaponType::Flak;
        meta.hasWeaponType = true;
        meta.isReflected = p.reflected;
        meta.isBankShot = isBank;
        applyDamage(gs, hitTarget, shooter, totalDmg, hitPos, meta);
        triggerExplosion(gs, hitPos, p, &hitTarget);
    } else {
        // Direct Plasma hit
        int totalDmg = static_cast<int>(std::lround(static_cast<float>(stats.damage) * quadMult));
        hitTarget.vel += dir * stats.knockback;
        DamageMeta meta;
        meta.cause = p.reflected ? "REFLECTED PLASMA" : "CRYO-PLASMA";
        meta.weaponType = WeaponType::Plasma;
        meta.hasWeaponType = true;
        meta.isReflected = p.reflected;
        meta.isBankShot = isBank;
        applyDamage(gs, hitTarget, shooter, totalDmg, hitPos, meta);
        triggerExplosion(gs, hitPos, p, &hitTarget);
    }
}

void updateProjectiles(GameState& gs, float rawDt) {
    // Active Rift Katana parry windows deflect nearby enemy projectiles before they hit!
    forEachFighter(gs, [&](Fighter& f) {
        if (f.alive && !f.isSpectator && f.swordParryTimer > 0.0f) {
            tryKatanaParry(gs, f);
        }
    });

    for (size_t i = 0; i < gs.projectiles.size(); ) {
        Projectile& p = gs.projectiles[i];
        Fighter* shooter = gs.getFighterById(p.ownerId);

        // Localized Chrono Dome slows enemy projectiles to 45%!
        float pDt = isProjectileInsideEnemyChronoDome(gs, p) ? (rawDt * 0.45f) : rawDt;

        p.life -= pDt;
        if (p.life <= 0.0f) {
            if (p.type == WeaponType::Nova || p.type == WeaponType::Grenade) {
                triggerExplosion(gs, p.pos, p, nullptr);
            }
            gs.projectiles.erase(gs.projectiles.begin() + static_cast<ptrdiff_t>(i));
            continue;
        }

        // Apply projectile gravity (Flak shrapnel & Lobber Grenades!)
        if (p.gravityScale > 0.0f) {
            float grav = BASE_GRAVITY * (isLowGravityActive(gs) ? 0.48f : 1.0f);
            p.vel.y -= grav * p.gravityScale * pDt;
        }

        // Singularity Nova mid-flight quirk: zap enemies within 8.5m with LOS every 0.22s!
        if (p.type == WeaponType::Nova) {
            p.zapTimer -= pDt;
            if (p.zapTimer <= 0.0f) {
                p.zapTimer = 0.22f;
                float quadMult = p.boostedQuad ? QUAD_MULT : 1.0f;
                bool zappedAny = false;
                forEachFighter(gs, [&](Fighter& target) {
                    if (!target.alive) return;
                    if (shooter) {
                        if (!gs.areEnemies(*shooter, target)) return;
                    } else if (target.id == p.ownerId) {
                        return;
                    }
                    Vec3 toOrb = p.pos - target.centerPos();
                    float dist = length(toOrb);
                    if (dist <= 8.5f && hasLineOfSight(gs.map, p.pos, target.centerPos())) {
                        zappedAny = true;
                        gs.lightningArcs.push_back({p.pos, target.centerPos(), {1.0f, 0.22f, 0.78f}, 0.14f, 0.14f});
                        if (dist > 0.45f) {
                            target.vel += (toOrb / dist) * 4.8f + Vec3{0.0f, 1.2f, 0.0f};
                        }
                        int zapDmg = static_cast<int>(std::lround(16.0f * quadMult));
                        DamageMeta meta;
                        meta.cause = "SINGULARITY ARC";
                        meta.weaponType = WeaponType::Nova;
                        meta.hasWeaponType = true;
                        meta.isReflected = p.reflected;
                        applyDamage(gs, target, shooter, zapDmg, p.pos, meta);
                        spawnBurst(gs, target.centerPos(), 6, {1.0f, 0.24f, 0.78f},
                                   2.0f, 7.0f, 0.07f, 0.14f, 0.10f, 0.24f, 0.1f);
                    }
                });
                if (zappedAny) {
                    pushSpatialSound(gs, SoundId::LightningHum, p.pos, 0.65f, 0.78f, 44.0f);
                }
            }
        }

        // Projectiles fly through Twin Teleporters!
        for (const auto& tp : gs.map.teleporters) {
            float dx = p.pos.x - tp.entryPos.x;
            float dz = p.pos.z - tp.entryPos.z;
            float horiz = std::sqrt(dx * dx + dz * dz);
            if (horiz <= tp.radius * 0.92f &&
                p.pos.y >= tp.entryPos.y - 0.2f && p.pos.y <= tp.entryPos.y + 2.3f) {
                spawnBurst(gs, p.pos, 8, tp.color, 1.5f, 5.5f, 0.07f, 0.14f, 0.12f, 0.28f, 0.0f);

                float minSpd = (p.type == WeaponType::Nova) ? 16.0f : 18.0f;
                float horizSpd = std::max(lengthXZ(p.vel), minSpd);
                Vec3 exitDir = forwardFlat(tp.exitYaw);
                Vec3 exitBase = tp.exitPos + Vec3{0.0f, 1.05f, 0.0f};
                Vec3 exitAhead = exitBase + exitDir * (tp.radius + 0.45f);

                RayHit check = raycastMap(gs.map, exitBase, exitDir, tp.radius + 0.55f);
                p.pos = check.hit ? (exitBase + exitDir * std::max(0.1f, check.dist - 0.2f)) : exitAhead;
                p.vel.x = exitDir.x * horizSpd;
                p.vel.z = exitDir.z * horizSpd;

                spawnBurst(gs, p.pos, 10, tp.color, 2.0f, 6.5f, 0.08f, 0.15f, 0.14f, 0.30f, 0.0f);
                pushSpatialSound(gs, SoundId::Teleport, p.pos, 0.50f, 1.38f, 35.0f);
                break;
            }
        }

        // Trail particles
        if (p.type == WeaponType::Rocket) {
            Vec3 col = p.boostedQuad ? Vec3{0.85f, 0.30f, 1.0f} : Vec3{1.0f, 0.52f, 0.14f};
            spawnParticle(gs, p.pos, {gs.randRange(-0.8f, 0.8f), gs.randRange(0.2f, 1.2f), gs.randRange(-0.8f, 0.8f)},
                          col, 0.14f, 0.24f, -0.05f);
        } else if (p.type == WeaponType::Grenade) {
            if (gs.rand01() < 0.72f) {
                Vec3 col = p.boostedQuad ? Vec3{0.85f, 0.30f, 1.0f}
                                         : ((gs.rand01() < 0.65f) ? Vec3{0.42f, 1.00f, 0.28f} : Vec3{1.0f, 0.62f, 0.14f});
                spawnParticle(gs, p.pos, {gs.randRange(-0.7f, 0.7f), gs.randRange(0.2f, 1.1f), gs.randRange(-0.7f, 0.7f)},
                              col, 0.11f, 0.20f, 0.10f);
            }
        } else if (p.type == WeaponType::Nova) {
            for (int k = 0; k < 2; ++k) {
                Vec3 col = (k == 0) ? Vec3{1.0f, 0.18f, 0.68f} : Vec3{0.62f, 0.25f, 1.0f};
                spawnParticle(gs, p.pos + Vec3{gs.randRange(-0.22f, 0.22f), gs.randRange(-0.22f, 0.22f), gs.randRange(-0.22f, 0.22f)},
                              {gs.randRange(-1.8f, 1.8f), gs.randRange(-1.8f, 1.8f), gs.randRange(-1.8f, 1.8f)},
                              col, gs.randRange(0.14f, 0.24f), gs.randRange(0.18f, 0.35f), 0.0f);
            }
        } else if (p.type == WeaponType::Flak) {
            if (gs.rand01() < 0.55f) {
                Vec3 col = p.boostedQuad ? Vec3{0.92f, 0.30f, 1.0f} : Vec3{1.0f, 0.58f, 0.12f};
                spawnParticle(gs, p.pos, {gs.randRange(-0.5f, 0.5f), gs.randRange(-0.5f, 0.5f), gs.randRange(-0.5f, 0.5f)},
                              col, 0.08f, 0.13f, 0.2f);
            }
        } else if (gs.rand01() < 0.55f) {
            Vec3 col = p.boostedQuad ? Vec3{0.82f, 0.35f, 1.0f} : Vec3{0.15f, 0.92f, 1.0f};
            spawnParticle(gs, p.pos, {gs.randRange(-0.4f, 0.4f), gs.randRange(-0.4f, 0.4f), gs.randRange(-0.4f, 0.4f)},
                          col, 0.09f, 0.14f, 0.0f);
        }

        Vec3 step = p.vel * pDt;
        float stepDist = length(step);

        // Even a resting/slow grenade should detonate immediately if an enemy touches it!
        if (stepDist < 1e-5f) {
            if (p.type == WeaponType::Grenade) {
                Fighter* touchEnemy = nullptr;
                forEachFighter(gs, [&](Fighter& cand) {
                    if (touchEnemy || !cand.alive || cand.id == p.ownerId) return;
                    if (shooter && !gs.areEnemies(*shooter, cand)) return;
                    if (distancePointToFighterAABB(p.pos, cand) <= p.radius + 0.18f) {
                        touchEnemy = &cand;
                    }
                });
                if (touchEnemy) {
                    Vec3 dir = normalize(touchEnemy->centerPos() - p.pos);
                    handleDirectProjectileHit(gs, p, shooter, *touchEnemy, p.pos, dir);
                    gs.projectiles.erase(gs.projectiles.begin() + static_cast<ptrdiff_t>(i));
                    continue;
                }
            }
            ++i;
            continue;
        }

        Vec3 dir = step / stepDist;
        RayHit wallHit = raycastMap(gs.map, p.pos, dir, stepDist + p.radius);
        float maxD = wallHit.hit ? wallHit.dist : (stepDist + p.radius);

        // Find closest living enemy hit along step before wall
        Fighter* hitTarget = nullptr;
        float bestEnemyD = maxD;
        forEachFighter(gs, [&](Fighter& cand) {
            if (!cand.alive || cand.id == p.ownerId) return;
            if (shooter && !gs.areEnemies(*shooter, cand)) return;
            float d = raycastFighter(p.pos, dir, cand, bestEnemyD, p.radius + 0.10f);
            if (d >= 0.0f && d < bestEnemyD) {
                bestEnemyD = d;
                hitTarget = &cand;
            }
        });

        if (hitTarget) {
            Vec3 hitPos = p.pos + dir * bestEnemyD;
            handleDirectProjectileHit(gs, p, shooter, *hitTarget, hitPos, dir);
            gs.projectiles.erase(gs.projectiles.begin() + static_cast<ptrdiff_t>(i));
            continue;
        }

        if (wallHit.hit) {
            if (p.type == WeaponType::Grenade) {
                // Smooth wall/floor bounce (0.68 restitution, GrenadeBounce, green-orange sparks);
                // waits for enemy contact OR fuse expiry (life <= 0) to detonate!
                p.pos = wallHit.point + wallHit.normal * (p.radius + 0.04f);
                if (p.bouncesLeft > 0) {
                    p.bouncesLeft--;
                    p.vel = (p.vel - wallHit.normal * (2.0f * dot(p.vel, wallHit.normal))) * 0.68f;
                    if (wallHit.normal.y > 0.7f && length(p.vel) < 2.2f) {
                        p.vel.y = 0.0f;
                        p.vel.x *= 0.80f;
                        p.vel.z *= 0.80f;
                    }
                    spawnBurst(gs, wallHit.point, 7, {0.55f, 1.00f, 0.25f},
                               1.8f, 6.5f, 0.05f, 0.11f, 0.10f, 0.24f, 0.35f, wallHit.normal * 2.5f);
                    pushSpatialSound(gs, SoundId::GrenadeBounce, wallHit.point, 0.68f,
                                     gs.randRange(0.92f, 1.12f), 38.0f);
                } else {
                    // Out of bounces: roll/settle gently until fuse blows
                    p.vel = (p.vel - wallHit.normal * dot(p.vel, wallHit.normal)) * 0.55f;
                    if (lengthSq(p.vel) < 0.36f) {
                        p.vel = {0.0f, 0.0f, 0.0f};
                    }
                }
                ++i;
                continue;
            }

            if (p.type == WeaponType::Plasma && p.bouncesLeft > 0) {
                p.bouncesLeft--;
                p.vel = p.vel - wallHit.normal * (2.0f * dot(p.vel, wallHit.normal));
                p.pos = wallHit.point + wallHit.normal * (p.radius + 0.05f);

                spawnBurst(gs, wallHit.point, 10, {0.15f, 0.95f, 1.0f}, 2.5f, 8.0f, 0.06f, 0.14f, 0.12f, 0.28f, 0.15f,
                           wallHit.normal * 3.0f);
                pushSpatialSound(gs, SoundId::PlasmaBounce, wallHit.point, 0.72f, gs.randRange(0.95f, 1.12f), 36.0f);
                ++i;
                continue;
            }

            if (p.type == WeaponType::Flak && p.bouncesLeft > 0) {
                p.bouncesLeft--;
                p.vel = (p.vel - wallHit.normal * (2.0f * dot(p.vel, wallHit.normal))) * 0.82f;
                p.pos = wallHit.point + wallHit.normal * (p.radius + 0.05f);

                spawnBurst(gs, wallHit.point, 7, {1.0f, 0.56f, 0.12f}, 2.2f, 7.5f, 0.05f, 0.11f, 0.10f, 0.24f, 0.35f,
                           wallHit.normal * 2.8f);
                pushSpatialSound(gs, SoundId::FlakBounce, wallHit.point, 0.44f, gs.randRange(0.92f, 1.18f), 34.0f);
                ++i;
                continue;
            }

            Vec3 impactPos = wallHit.point + wallHit.normal * 0.08f;
            triggerExplosion(gs, impactPos, p, nullptr);
            gs.projectiles.erase(gs.projectiles.begin() + static_cast<ptrdiff_t>(i));
            continue;
        }

        p.pos += step;
        ++i;
    }
}

// ----------------------------------------------------------------------------
// Pickups (Health, Armor, Ammo, Quad, Active Pickups, & All 8 Map Weapons!)
// ----------------------------------------------------------------------------

void updatePickups(GameState& gs, float rawDt) {
    for (auto& p : gs.map.pickups) {
        if (!p.active) {
            if (!p.isSurgeOnly) {
                p.respawnTimer -= rawDt;
                if (p.respawnTimer <= 0.0f) {
                    p.active = true;
                    p.respawnTimer = 0.0f;
                    spawnBurst(gs, p.pos + Vec3{0.0f, 0.5f, 0.0f}, 8, {0.85f, 0.95f, 1.0f},
                               1.0f, 4.0f, 0.06f, 0.12f, 0.15f, 0.35f, 0.0f);
                }
            }
            continue;
        }

        // In InstagibRail, InstagibCTF, and GunGame, ignore map weapon pickups!
        if ((isInstagibActive(gs) || gs.battleMode == BattleMode::GunGame) && isWeaponPickup(p.type)) {
            continue;
        }
        // Headshots Only, the host's weapon set and the power-ups option
        if (!pickupAllowed(gs, p.type)) {
            continue;
        }

        bool itemClaimed = false;
        forEachFighter(gs, [&](Fighter& f) {
            if (itemClaimed || !f.alive || f.isSpectator) return;

            float dx = f.pos.x - p.pos.x;
            float dz = f.pos.z - p.pos.z;
            if (dx * dx + dz * dz > 1.35f * 1.35f) return;
            if (std::fabs(f.centerPos().y - (p.pos.y + 0.5f)) > 1.55f) return;

            bool collected = false;
            SoundId snd = SoundId::PickupHealth;
            Vec3 burstCol = {0.2f, 1.0f, 0.4f};

            if (isWeaponPickup(p.type)) {
                WeaponType wt = weaponFromPickup(p.type);
                int idx = static_cast<int>(wt);
                const WeaponStats& ws = WEAPON_TABLE[idx];
                bool isNew = !f.hasWeapon[idx];

                if (isNew) {
                    f.hasWeapon[idx] = true;
                    f.ammo[idx] = std::min(ws.maxAmmo, f.ammo[idx] + ws.startAmmo);
                    collected = true;
                    snd = SoundId::PickupWeapon;
                    burstCol = ws.accentColor;

                    if (isNew) {
                        // Respect the "switch weapon on pickup" option (local player / remote humans);
                        // bots always switch.
                        bool doSwitch = f.isBot || f.autoSwitchPickup;
                        if (doSwitch) {
                            f.prevWeapon = f.weapon;
                            f.weapon = wt;
                            f.weaponSwitchAnim = 0.22f;
                            f.fireCooldown = std::max(f.fireCooldown, 0.14f);
                            f.lightningActive = false;
                        }

                        std::string keyNum;
                        if (idx == 9) keyNum = "0";
                        else if (idx == 10) keyNum = "Z";
                        else if (idx == 11) keyNum = "X";
                        else keyNum = std::to_string(idx + 1);
                        std::string label = std::string(ws.name) + " [" + keyNum + "]";
                        if (isLocalPlayer(gs, f)) {
                            gs.setBanner("ACQUIRED: " + label, ws.accentColor, 2.0f);
                            gs.pushFeed("ACQUIRED: " + label, ws.accentColor);
                        } else if (wt == WeaponType::Nova || wt == WeaponType::Railgun ||
                                   wt == WeaponType::DesertEagle || wt == WeaponType::Sword) {
                            gs.pushFeed(f.name + " CLAIMED " + std::string(ws.name) + "!", ws.accentColor);
                        }
                    }
                }
            } else if (isActivePickup(p.type)) {
                ActiveAbilityType ab = activeFromPickup(p.type);
                int maxCh = activeMaxCharges(ab);
                if (f.heldActive != ab || f.activeCharges < maxCh) {
                    f.heldActive = ab;
                    f.activeCharges = maxCh;
                    collected = true;
                    snd = SoundId::PickupActive;
                    burstCol = activeAbilityColor(ab);

                    std::string label = "ACTIVE PICKUP: " + std::string(activeAbilityName(ab)) +
                                        " (x" + std::to_string(maxCh) + ")";
                    if (isLocalPlayer(gs, f)) {
                        gs.setBanner(label, burstCol, 2.1f);
                        gs.pushFeed(label, burstCol);
                    } else {
                        gs.pushFeed(f.name + " EQUIPPED " + std::string(activeAbilityName(ab)), burstCol);
                    }
                }
            } else {
                switch (p.type) {
                    case PickupType::HealthSmall:
                        if (f.health < 100) {
                            f.health = std::min(100, f.health + 25);
                            collected = true;
                            snd = SoundId::PickupHealth;
                            burstCol = {0.20f, 1.0f, 0.45f};
                        }
                        break;

                    case PickupType::MegaHealth:
                        if (f.health < 200) {
                            f.health = std::min(200, f.health + 100);
                            collected = true;
                            snd = SoundId::PickupHealth;
                            burstCol = {0.25f, 0.90f, 1.0f};
                            gs.pushFeed(f.name + " GRABBED MEGA HEALTH!", {0.25f, 0.90f, 1.0f});
                        }
                        break;

                    case PickupType::ArmorShard:
                        if (f.armor < 100) {
                            f.armor = std::min(100, f.armor + 25);
                            collected = true;
                            snd = SoundId::PickupArmor;
                            burstCol = {1.0f, 0.82f, 0.20f};
                        }
                        break;

                    case PickupType::MegaArmor:
                        if (f.armor < 150) {
                            f.armor = std::min(150, f.armor + 100);
                            collected = true;
                            snd = SoundId::PickupArmor;
                            burstCol = {1.0f, 0.55f, 0.15f};
                            gs.pushFeed(f.name + " SECURED MEGA ARMOR!", {1.0f, 0.65f, 0.20f});
                        }
                        break;

                    case PickupType::AmmoPack: {
                        for (int w = 0; w < WCOUNT; ++w) {
                            if (!f.hasWeapon[w]) continue;
                            int maxA = WEAPON_TABLE[w].maxAmmo;
                            if (f.ammo[w] < maxA) {
                                int refill = std::max(1, static_cast<int>(std::lround(static_cast<float>(maxA) * 0.40f)));
                                f.ammo[w] = std::min(maxA, f.ammo[w] + refill);
                                collected = true;
                            }
                        }
                        snd = SoundId::PickupAmmo;
                        burstCol = {0.95f, 0.72f, 0.30f};
                        break;
                    }

                    case PickupType::QuadDamage:
                        f.quadTimer = QUAD_DURATION;
                        collected = true;
                        snd = SoundId::PickupQuad;
                        burstCol = {0.82f, 0.25f, 1.0f};
                        spawnShockwave(gs, p.pos + Vec3{0.0f, 0.6f, 0.0f}, {0.0f, 1.0f, 0.0f}, burstCol, 5.5f, 0.45f);
                        gs.pushFeed(f.name + " CLAIMED QUAD DAMAGE (2.2x)!", burstCol);
                        if (isLocalPlayer(gs, f)) {
                            gs.setBanner("QUAD DAMAGE! 2.2x POWER", burstCol, 2.4f);
                        } else {
                            gs.setBanner("WARNING: " + f.name + " HAS QUAD!", {1.0f, 0.30f, 0.85f}, 2.2f);
                        }
                        break;

                    default:
                        break;
                }
            }

            if (collected && isWeaponPickup(p.type)) {
                // Weapon stay: the gun remains for everyone else
                if (isLocalPlayer(gs, f)) gs.pushSound(snd, 0.9f, 1.0f, 0.0f);
                else pushSpatialSound(gs, snd, p.pos, 0.6f, 1.0f, 30.0f);
                spawnBurst(gs, p.pos + Vec3{0.0f, 0.5f, 0.0f}, 8, burstCol, 1.0f, 4.0f, 0.06f, 0.12f, 0.15f, 0.35f, 0.0f);
                return;
            }
            if (collected) {
                p.active = false;
                p.respawnTimer = p.isSurgeOnly ? 0.0f : p.respawnDuration;
                spawnBurst(gs, p.pos + Vec3{0.0f, 0.5f, 0.0f}, 14, burstCol,
                           2.0f, 7.0f, 0.08f, 0.16f, 0.18f, 0.42f, 0.10f, {0.0f, 2.0f, 0.0f});
                pushSpatialSound(gs, snd, p.pos, 0.90f, 1.0f);
                itemClaimed = true;
            }
        });
    }
}

void updateRiftSurge(GameState& gs, float rawDt) {
    if (gs.mutatorMode != MutatorMode::RiftSurge) {
        gs.activeMutator = MutatorType::None;
        gs.mutatorTimer = 0.0f;
        return;
    }

    if (gs.activeMutator != MutatorType::None) {
        gs.mutatorTimer -= rawDt;
        if (gs.mutatorTimer <= 0.0f) {
            gs.activeMutator = MutatorType::None;
            gs.mutatorTimer = 0.0f;
            gs.pushFeed("RIFT SURGE SUBSIDED", {0.72f, 0.78f, 0.88f});
        }
        return;
    }

    gs.surgeCooldown -= rawDt;
    if (gs.surgeCooldown <= 0.0f) {
        int cycle = static_cast<int>(std::max(0.0f, gs.matchTime - 10.0f) / 41.0f) % 3;
        gs.mutatorTimer = 13.0f;
        gs.surgeCooldown = 28.0f;

        gs.pushSound(SoundId::SurgeAnnounce, 0.95f, 1.0f, 0.0f);

        if (cycle == 0) {
            gs.activeMutator = MutatorType::LowGravity;
            gs.setBanner("RIFT SURGE: LOW GRAVITY!", {0.32f, 0.86f, 1.0f}, 3.0f);
            gs.pushFeed("RIFT SURGE: LOW GRAVITY (13s)", {0.32f, 0.86f, 1.0f});
        } else if (cycle == 1) {
            gs.activeMutator = MutatorType::QuadCore;
            for (auto& p : gs.map.pickups) {
                if (p.isSurgeOnly) {
                    p.active = true;
                    p.respawnTimer = 0.0f;
                    spawnShockwave(gs, p.pos + Vec3{0.0f, 0.6f, 0.0f}, {0.0f, 1.0f, 0.0f},
                                   {0.85f, 0.25f, 1.0f}, 6.5f, 0.55f);
                    spawnBurst(gs, p.pos + Vec3{0.0f, 0.6f, 0.0f}, 24, {0.85f, 0.25f, 1.0f},
                               3.0f, 9.5f, 0.10f, 0.22f, 0.25f, 0.65f, 0.05f, {0.0f, 3.0f, 0.0f});
                }
            }
            gs.setBanner("RIFT SURGE: QUAD CORE ONLINE!", {0.88f, 0.28f, 1.0f}, 3.0f);
            gs.pushFeed("RIFT SURGE: QUAD DAMAGE SPAWNED!", {0.88f, 0.28f, 1.0f});
        } else {
            gs.activeMutator = MutatorType::OverclockHaste;
            gs.setBanner("RIFT SURGE: OVERCLOCK HASTE!", {1.0f, 0.68f, 0.16f}, 3.0f);
            gs.pushFeed("RIFT SURGE: OVERCLOCK HASTE (+32% SPD & ROF)", {1.0f, 0.68f, 0.16f});
        }
    }
}

void updateChronoDomes(GameState& gs, float rawDt) {
    for (size_t i = 0; i < gs.chronoDomes.size(); ) {
        auto& dome = gs.chronoDomes[i];
        dome.life -= rawDt;
        if (dome.life <= 0.0f) {
            pushSpatialSound(gs, SoundId::ChronoEnd, dome.pos, 0.68f, 1.0f, 52.0f);
            gs.chronoDomes.erase(gs.chronoDomes.begin() + static_cast<ptrdiff_t>(i));
        } else {
            if (gs.rand01() < 0.35f) {
                float theta = gs.randRange(0.0f, TWO_PI);
                float r = gs.randRange(dome.radius * 0.45f, dome.radius * 0.95f);
                Vec3 pt = dome.pos + Vec3{std::cos(theta) * r, gs.randRange(-1.2f, 2.2f), std::sin(theta) * r};
                spawnParticle(gs, pt, {0.0f, gs.randRange(0.6f, 1.8f), 0.0f}, dome.color, 0.11f, 0.32f, 0.0f);
            }
            ++i;
        }
    }
}

// ----------------------------------------------------------------------------
// VFX & Dynamic Lights
// ----------------------------------------------------------------------------

void updateVfxAndLights(GameState& gs, float worldDt, float rawDt) {
    // Rail & Ion Lance beams
    for (size_t i = 0; i < gs.railBeams.size(); ) {
        gs.railBeams[i].life -= worldDt;
        if (gs.railBeams[i].life <= 0.0f) {
            gs.railBeams.erase(gs.railBeams.begin() + static_cast<ptrdiff_t>(i));
        } else {
            ++i;
        }
    }

    // Lightning arcs
    for (size_t i = 0; i < gs.lightningArcs.size(); ) {
        gs.lightningArcs[i].life -= worldDt;
        if (gs.lightningArcs[i].life <= 0.0f) {
            gs.lightningArcs.erase(gs.lightningArcs.begin() + static_cast<ptrdiff_t>(i));
        } else {
            ++i;
        }
    }

    // Shockwave rings
    for (size_t i = 0; i < gs.shockwaves.size(); ) {
        auto& sw = gs.shockwaves[i];
        sw.life -= worldDt;
        if (sw.life <= 0.0f) {
            gs.shockwaves.erase(gs.shockwaves.begin() + static_cast<ptrdiff_t>(i));
        } else {
            float progress = 1.0f - (sw.life / std::max(sw.maxLife, 1e-4f));
            sw.radius = 0.3f + (sw.maxRadius - 0.3f) * std::sqrt(clampf(progress, 0.0f, 1.0f));
            ++i;
        }
    }

    // Particles
    for (size_t i = 0; i < gs.particles.size(); ) {
        auto& pt = gs.particles[i];
        pt.life -= worldDt;
        if (pt.life <= 0.0f) {
            gs.particles.erase(gs.particles.begin() + static_cast<ptrdiff_t>(i));
        } else {
            pt.vel.y -= BASE_GRAVITY * pt.gravityScale * worldDt;
            pt.pos += pt.vel * worldDt;
            ++i;
        }
    }

    // Tumbling 3D Gibs with map bounce
    for (size_t i = 0; i < gs.gibs.size(); ) {
        auto& g = gs.gibs[i];
        g.life -= worldDt;
        if (g.life <= 0.0f) {
            gs.gibs.erase(gs.gibs.begin() + static_cast<ptrdiff_t>(i));
            continue;
        }
        g.vel.y -= BASE_GRAVITY * 0.92f * worldDt;
        Vec3 step = g.vel * worldDt;
        float dist = length(step);
        if (dist > 1e-5f) {
            RayHit hit = raycastMap(gs.map, g.pos, step / dist, dist + 0.14f);
            if (hit.hit) {
                g.pos = hit.point + hit.normal * 0.14f;
                g.vel = (g.vel - hit.normal * (2.0f * dot(g.vel, hit.normal))) * 0.45f;
                g.angVel *= 0.65f;
                if (lengthSq(g.vel) < 0.25f) {
                    g.vel = {0.0f, 0.0f, 0.0f};
                    g.angVel = {0.0f, 0.0f, 0.0f};
                }
            } else {
                g.pos += step;
            }
        }
        g.rot += g.angVel * worldDt;
        ++i;
    }

    // Kill feed, Kill Popup & HUD timers
    for (size_t i = 0; i < gs.feed.size(); ) {
        gs.feed[i].timer -= rawDt;
        if (gs.feed[i].timer <= 0.0f) {
            gs.feed.erase(gs.feed.begin() + static_cast<ptrdiff_t>(i));
        } else {
            ++i;
        }
    }
    gs.headshotMarkerTimer = std::max(0.0f, gs.headshotMarkerTimer - rawDt);
    gs.hitmarkerTimer      = std::max(0.0f, gs.hitmarkerTimer - rawDt);
    gs.killPopup.timer     = std::max(0.0f, gs.killPopup.timer - rawDt);
    gs.centerBannerTimer   = std::max(0.0f, gs.centerBannerTimer - rawDt);
    gs.screenShake         = std::max(0.0f, gs.screenShake - rawDt * 2.4f);

    // Rebuild per-frame dynamic point lights for renderer
    gs.tempLights.clear();

    forEachFighter(gs, [&](const Fighter& f) {
        if (!f.alive || f.isSpectator) return;
        if (f.muzzleFlashTimer > 0.0f) {
            const Vec3& col = WEAPON_TABLE[static_cast<int>(f.weapon)].accentColor;
            gs.tempLights.push_back({f.eyePos() + forwardDir(f.yaw, f.pitch) * 0.65f, col, 7.5f, 1.35f});
        }
        if (f.lightningActive) {
            gs.tempLights.push_back({f.lightningEnd, {0.38f, 0.82f, 1.0f}, 6.5f, 1.25f});
        }
        if (f.grappleActive) {
            gs.tempLights.push_back({f.grapplePoint, activeAbilityColor(ActiveAbilityType::Grapple), 5.5f, 1.0f});
        }
        if (f.quadTimer > 0.0f) {
            gs.tempLights.push_back({f.centerPos(), {0.82f, 0.25f, 1.0f}, 6.5f, 1.0f});
        }
        if (f.shieldHP > 0 && f.shieldTimer > 0.0f) {
            gs.tempLights.push_back({f.centerPos(), {0.20f, 0.92f, 1.0f}, 5.0f, 0.85f});
        }
    });

    for (const auto& dome : gs.chronoDomes) {
        float alpha = clampf(dome.life / std::max(dome.maxLife, 1e-4f), 0.25f, 1.0f);
        gs.tempLights.push_back({dome.pos, dome.color, dome.radius * 0.85f, alpha * 1.15f});
    }

    int flakLightSkip = 0;
    for (const auto& p : gs.projectiles) {
        if (p.type == WeaponType::Nova) {
            gs.tempLights.push_back({p.pos, {1.0f, 0.20f, 0.72f}, 11.5f, 1.65f});
        } else if (p.type == WeaponType::Grenade) {
            Vec3 col = p.boostedQuad ? Vec3{0.88f, 0.30f, 1.0f} : Vec3{0.46f, 1.00f, 0.28f};
            gs.tempLights.push_back({p.pos, col, 6.2f, 1.10f});
        } else if (p.type == WeaponType::Rocket) {
            Vec3 col = p.boostedQuad ? Vec3{0.92f, 0.30f, 1.0f} : Vec3{1.0f, 0.45f, 0.12f};
            gs.tempLights.push_back({p.pos, col, 7.5f, 1.15f});
        } else if (p.type == WeaponType::Flak) {
            if ((flakLightSkip++ & 1) == 0) {
                Vec3 col = p.boostedQuad ? Vec3{0.92f, 0.30f, 1.0f} : Vec3{1.0f, 0.54f, 0.12f};
                gs.tempLights.push_back({p.pos, col, 4.2f, 0.85f});
            }
        } else {
            Vec3 col = p.boostedQuad ? Vec3{0.80f, 0.35f, 1.0f} : Vec3{0.15f, 0.90f, 1.0f};
            gs.tempLights.push_back({p.pos, col, 5.0f, 1.15f});
        }
    }

    for (const auto& sw : gs.shockwaves) {
        float alpha = clampf(sw.life / std::max(sw.maxLife, 1e-4f), 0.0f, 1.0f);
        gs.tempLights.push_back({sw.pos, sw.color, sw.maxRadius * 1.4f, alpha * 1.4f});
    }

    for (const auto& rb : gs.railBeams) {
        float alpha = clampf(rb.life / std::max(rb.maxLife, 1e-4f), 0.0f, 1.0f);
        gs.tempLights.push_back({rb.end, rb.color, 6.5f, alpha * 1.1f});
    }

    for (const auto& arc : gs.lightningArcs) {
        float alpha = clampf(arc.life / std::max(arc.maxLife, 1e-4f), 0.0f, 1.0f);
        gs.tempLights.push_back({arc.end, arc.color, 5.5f, alpha * 1.05f});
    }

    if (isCtfMode(gs.battleMode)) {
        gs.tempLights.push_back({gs.flags[0].pos + Vec3{0.0f, 1.1f, 0.0f}, {1.00f, 0.20f, 0.24f}, 7.5f, 1.15f});
        gs.tempLights.push_back({gs.flags[1].pos + Vec3{0.0f, 1.1f, 0.0f}, {0.16f, 0.65f, 1.00f}, 7.5f, 1.15f});
    }
}

// ----------------------------------------------------------------------------
// Capture The Flag & Instagib CTF (RED = team 1, BLUE = team 2)
// ----------------------------------------------------------------------------

void updateFlags(GameState& gs, float rawDt) {
    if (!isCtfMode(gs.battleMode) || gs.screen != GameScreen::Playing) {
        return;
    }

    auto flagColor = [](int team) -> Vec3 {
        return (team == 1) ? Vec3{1.00f, 0.24f, 0.28f} : Vec3{0.18f, 0.70f, 1.00f};
    };
    auto flagLabel = [](int team) -> std::string {
        return (team == 1) ? "RED FLAG" : "BLUE FLAG";
    };

    // 1) Update carried / dropped state and auto-return timers for both flags
    for (int idx = 0; idx < 2; ++idx) {
        FlagState& flag = gs.flags[idx];
        if (flag.carrierId >= 0) {
            Fighter* carrier = gs.getFighterById(flag.carrierId);
            if (!carrier || !carrier->alive) {
                // Carrier died or disconnected -> drop flag (or auto-return if over the void!)
                Vec3 dropPos = carrier ? carrier->pos : flag.pos;
                bool fellVoid = (dropPos.y < gs.map.voidKillY + 1.5f || dropPos.y < gs.map.mapMin.y - 3.0f);
                if (!fellVoid) {
                    RayHit floorHit = raycastMap(gs.map, dropPos + Vec3{0.0f, 0.6f, 0.0f}, {0.0f, -1.0f, 0.0f}, 24.0f);
                    if (floorHit.hit && floorHit.point.y > gs.map.voidKillY + 1.0f) {
                        dropPos = floorHit.point + Vec3{0.0f, 0.05f, 0.0f};
                    } else if (!floorHit.hit) {
                        fellVoid = true;
                    }
                }

                flag.carrierId = -1;
                if (fellVoid) {
                    flag.pos = flag.homePos;
                    flag.atHome = true;
                    flag.dropReturnTimer = 0.0f;
                    gs.pushSound(SoundId::AnnounceFlagReturned, 0.95f, 1.0f, 0.0f);
                    gs.pushFeed(flagLabel(flag.team) + " RETURNED FROM VOID!", flagColor(flag.team));
                    spawnShockwave(gs, flag.homePos + Vec3{0.0f, 0.4f, 0.0f}, {0.0f, 1.0f, 0.0f},
                                   flagColor(flag.team), 4.0f, 0.36f);
                } else {
                    flag.pos = dropPos;
                    flag.atHome = false;
                    flag.dropReturnTimer = 20.0f;
                    gs.pushFeed(flagLabel(flag.team) + " DROPPED!", flagColor(flag.team));
                    spawnBurst(gs, flag.pos + Vec3{0.0f, 0.7f, 0.0f}, 14, flagColor(flag.team),
                               2.0f, 7.0f, 0.08f, 0.16f, 0.18f, 0.44f, 0.25f);
                }
            } else {
                flag.pos = carrier->pos + Vec3{0.0f, 1.2f, 0.0f};
                flag.atHome = false;
                flag.dropReturnTimer = 0.0f;
            }
        } else if (!flag.atHome) {
            flag.dropReturnTimer -= rawDt;
            if (flag.dropReturnTimer <= 0.0f) {
                flag.pos = flag.homePos;
                flag.atHome = true;
                flag.dropReturnTimer = 0.0f;
                gs.pushSound(SoundId::AnnounceFlagReturned, 0.96f, 1.0f, 0.0f);
                gs.pushFeed(flagLabel(flag.team) + " AUTO-RETURNED TO BASE!", flagColor(flag.team));
                gs.setBanner(flagLabel(flag.team) + " RETURNED!", flagColor(flag.team), 2.0f);
                spawnShockwave(gs, flag.homePos + Vec3{0.0f, 0.4f, 0.0f}, {0.0f, 1.0f, 0.0f},
                               flagColor(flag.team), 4.2f, 0.36f);
            }
        }
    }

    // 2) Fighter touches: steal enemy flag, return own dropped flag, or score capture!
    forEachFighter(gs, [&](Fighter& f) {
        if (!f.alive || f.isSpectator || gs.screen != GameScreen::Playing) return;
        if (f.team != 1 && f.team != 2) return;

        const int ownIdx = f.team - 1;
        const int enemyIdx = 1 - ownIdx;
        FlagState& ownFlag = gs.flags[ownIdx];
        FlagState& enemyFlag = gs.flags[enemyIdx];

        auto distToPos = [&](const Vec3& targetPos) -> float {
            float dFeet = length(f.pos - targetPos);
            float dCenter = length(f.centerPos() - (targetPos + Vec3{0.0f, 0.75f, 0.0f}));
            return std::min(dFeet, dCenter);
        };

        // Pick up uncarried enemy flag within 1.8m
        if (enemyFlag.carrierId < 0 && distToPos(enemyFlag.pos) <= 1.8f) {
            enemyFlag.carrierId = f.id;
            enemyFlag.atHome = false;
            enemyFlag.dropReturnTimer = 0.0f;
            enemyFlag.pos = f.pos + Vec3{0.0f, 1.2f, 0.0f};

            Vec3 fCol = flagColor(enemyFlag.team);
            std::string fName = flagLabel(enemyFlag.team);
            gs.pushSound(SoundId::AnnounceFlagTaken, 0.98f, 1.0f, 0.0f);
            gs.setBanner(fName + " TAKEN BY " + f.name + "!", fCol, 2.3f);
            gs.pushFeed(fName + " TAKEN BY " + f.name + "!", fCol);
            spawnShockwave(gs, f.centerPos(), {0.0f, 1.0f, 0.0f}, fCol, 4.2f, 0.36f);
            spawnBurst(gs, f.centerPos(), 18, fCol, 2.5f, 8.5f, 0.08f, 0.16f, 0.18f, 0.45f, 0.15f);
        }

        // Return own dropped flag within 1.8m
        if (ownFlag.carrierId < 0 && !ownFlag.atHome && distToPos(ownFlag.pos) <= 1.8f) {
            ownFlag.pos = ownFlag.homePos;
            ownFlag.atHome = true;
            ownFlag.dropReturnTimer = 0.0f;
            f.xpEarnedMatch += 75;

            Vec3 fCol = flagColor(ownFlag.team);
            gs.pushSound(SoundId::AnnounceFlagReturned, 0.96f, 1.0f, 0.0f);
            gs.pushFeed(f.name + " RETURNED THE FLAG! (+75 XP)", fCol);
            if (isLocalPlayer(gs, f)) {
                gs.setBanner("FLAG RETURNED! +75 XP", fCol, 2.0f);
            }
            spawnShockwave(gs, ownFlag.homePos + Vec3{0.0f, 0.4f, 0.0f}, {0.0f, 1.0f, 0.0f}, fCol, 4.2f, 0.36f);
            spawnBurst(gs, ownFlag.homePos + Vec3{0.0f, 0.6f, 0.0f}, 16, fCol,
                       2.0f, 7.5f, 0.08f, 0.16f, 0.16f, 0.40f, 0.15f);
        }

        // Score capture: carrying enemy flag within 2.2m of own home flag while own flag is at home!
        if (enemyFlag.carrierId == f.id && ownFlag.atHome && distToPos(ownFlag.homePos) <= 2.2f) {
            gs.teamScore[ownIdx]++;
            f.flagCaptures++;
            f.frags += 2;
            f.xpEarnedMatch += 250;
            f.medalsEarned++;

            // Reset enemy flag to its home pedestal
            enemyFlag.carrierId = -1;
            enemyFlag.pos = enemyFlag.homePos;
            enemyFlag.atHome = true;
            enemyFlag.dropReturnTimer = 0.0f;

            Vec3 goldCol = {1.00f, 0.86f, 0.18f};
            std::string teamName = (f.team == 1) ? "RED TEAM" : "BLUE TEAM";
            gs.pushSound(SoundId::AnnounceFlagCaptured, 1.0f, 1.0f, 0.0f);
            spawnShockwave(gs, ownFlag.homePos + Vec3{0.0f, 0.5f, 0.0f}, {0.0f, 1.0f, 0.0f}, goldCol, 9.0f, 0.56f);
            spawnBurst(gs, f.centerPos(), 34, goldCol, 3.5f, 13.5f, 0.10f, 0.22f, 0.24f, 0.65f, 0.20f);

            gs.pushFeed(f.name + " CAPTURED THE FLAG FOR " + teamName + "! (+250 XP)", goldCol);
            gs.setBanner(teamName + " SCORES! (" + std::to_string(gs.teamScore[0]) +
                         " - " + std::to_string(gs.teamScore[1]) + ")", goldCol, 2.8f);

            if (isLocalPlayer(gs, f)) {
                gs.triggerKillPopup(teamName + " CAPTURE", "CTF", MedalType::FlagCapture,
                                    "FLAG CAPTURED!", goldCol, gs.teamScore[ownIdx], 250);
                gs.pushSound(SoundId::KillConfirmPopup, 0.96f, 1.08f, 0.0f);
            }

            if (gs.teamScore[ownIdx] >= gs.ctfCaptureLimit) {
                bool playerWon = (f.team == gs.player.team);
                finishMatch(gs, playerWon, teamName, flagColor(f.team), &f);
            } else if (!gs.matchPointAnnounced && gs.teamScore[ownIdx] >= std::max(1, gs.ctfCaptureLimit - 1)) {
                gs.matchPointAnnounced = true;
                gs.pushSound(SoundId::AnnounceMatchPoint, 1.0f, 1.0f, 0.0f);
                gs.pushFeed("MATCH POINT! " + teamName + " NEEDS 1 MORE CAPTURE!", {1.00f, 0.34f, 0.22f});
            }
        }
    });
}

void updateMusicIntensity(GameState& gs, float rawDt) {
    float target = 0.35f; // base combat intensity

    bool hotStreakOrFlag = false;
    if (isCtfMode(gs.battleMode)) {
        if (gs.flags[0].carrierId >= 0 || gs.flags[1].carrierId >= 0) {
            hotStreakOrFlag = true;
        }
    }
    if (!hotStreakOrFlag) {
        forEachFighter(gs, [&](const Fighter& f) {
            if (f.killStreak >= 3) {
                hotStreakOrFlag = true;
            }
        });
    }
    if (hotStreakOrFlag) {
        target += 0.35f;
    }

    if (gs.matchPointAnnounced) {
        target += 0.45f;
    }

    target = clampf(target, 0.0f, 1.0f);
    gs.musicIntensity += (target - gs.musicIntensity) * std::min(1.0f, 2.4f * rawDt);
    gs.musicIntensity = clampf(gs.musicIntensity, 0.0f, 1.0f);
}

} // anonymous namespace

// ============================================================================
// Public API
// ============================================================================

float computeAudioPan(const Fighter& listener, const Vec3& soundPos) {
    Vec3 delta = soundPos - listener.pos;
    float dist = length(delta);
    if (dist < 1e-4f) return 0.0f;
    float rawPan = dot(rightDir(listener.yaw), delta / dist);
    float closeFade = clampf(dist / 1.5f, 0.0f, 1.0f);
    return clampf(rawPan * closeFade, -1.0f, 1.0f);
}

SoundId botVoiceForArchetype(BotArchetype arch) {
    switch (arch) {
        case BotArchetype::Tactician:  return SoundId::BotVoiceVex;
        case BotArchetype::Berserker:  return SoundId::BotVoiceKraken;
        case BotArchetype::Sniper:     return SoundId::BotVoiceNyx;
        case BotArchetype::SpeedDemon: return SoundId::BotVoiceVolt;
        case BotArchetype::Juggernaut: return SoundId::BotVoiceTitan;
        default:                       return SoundId::BotVoiceVex;
    }
}

void simulateFighterMovementOnly(const ArenaMap& map, Fighter& f, const PlayerInput& in,
                                 float dt, float gravScale, float speedMult) {
    float clampedDt = clampf(dt, 0.0f, 0.05f);
    if (clampedDt <= 0.0f || !f.alive || f.isSpectator) return;

    // Same order as updateFighter(): dash timers, then dash, then movement
    f.blinkCooldown    = std::max(0.0f, f.blinkCooldown - clampedDt);
    f.blinkActiveTimer = std::max(0.0f, f.blinkActiveTimer - clampedDt);
    Vec3 wishVec = forwardFlat(f.yaw) * in.moveForward + rightDir(f.yaw) * in.moveRight;
    float wishLen = lengthXZ(wishVec);
    Vec3 wishDir = (wishLen > 1e-4f) ? (wishVec / wishLen) : Vec3{0.0f, 0.0f, 0.0f};
    Vec3 dashDir;
    applyPhaseDash(f, in, wishDir, dashDir);

    simulateFighterMovementCore(map, f, in, clampedDt, clampedDt, gravScale, speedMult, true, nullptr);
}

void runNetFighterCommand(GameState& gs, Fighter& f, const PlayerInput& in, float dt) {
    if (gs.screen != GameScreen::Playing) return;
    float fDt = isInsideEnemyChronoDome(gs, f) ? (dt * 0.55f) : dt;
    updateFighter(gs, f, in, fDt, dt);
}

void predictWeaponSwitch(GameState& gs, Fighter& f, const PlayerInput& in) {
    handleWeaponSwitch(gs, f, in);
}

bool setSpectator(GameState& gs, Fighter& f, bool on) {
    if (f.isSpectator == on) return true;
    if (!on && gs.battleMode == BattleMode::LastManStanding && f.livesLeft <= 0) return false;
    f.isSpectator = on;
    f.alive = false;
    if (on) {
        for (auto& flag : gs.flags) {
            if (flag.carrierId == f.id) {
                flag.carrierId = -1;
                flag.dropReturnTimer = 20.0f;
            }
        }
    } else {
        f.respawnTimer = SPECTATE_RETURN_DELAY;
    }
    return true;
}

void recordMatchResult(GameState& gs, bool playerWon) {
    // Commit match results to persistent player ProfileStats & XP leveling
    gs.profileStats.totalKills += gs.player.frags;
    gs.profileStats.totalDeaths += gs.player.deaths;
    gs.profileStats.totalMatches += 1;
    if (playerWon) {
        gs.profileStats.totalWins += 1;
    }
    gs.profileStats.totalFlagCaptures += gs.player.flagCaptures;
    if (gs.player.killStreak > gs.profileStats.bestKillStreak) {
        gs.profileStats.bestKillStreak = gs.player.killStreak;
    }
    gs.profileStats.totalMedals += gs.player.medalsEarned;

    MatchHistoryEntry entry;
    entry.frags = gs.player.frags;
    entry.deaths = gs.player.deaths;
    entry.xpEarned = gs.player.xpEarnedMatch;
    entry.won = playerWon ? 1 : 0;
    gs.profileStats.history.push_back(entry);
    while (gs.profileStats.history.size() > 12) {
        gs.profileStats.history.erase(gs.profileStats.history.begin());
    }

    gs.leveledUpThisMatch = gs.profileStats.addXP(gs.player.xpEarnedMatch);
    if (gs.leveledUpThisMatch) {
        gs.pushFeed("LEVEL UP! LV." + std::to_string(gs.profileStats.level) + " " +
                    std::string(rankTitleForLevel(gs.profileStats.level)),
                    {1.0f, 0.88f, 0.22f});
    }
}

void respawnFighter(GameState& gs, Fighter& f) {
    if (f.isSpectator) return;

    SpawnPoint chosen;
    chosen.pos = {0.0f, 1.0f, 0.0f};
    chosen.yaw = 0.0f;

    if (!gs.map.spawns.empty()) {
        // In Team Modes (CTF / TDM / InstagibCTF), prefer spawns tagged with f.team when available
        bool useTeamSpawns = false;
        if (isTeamMode(gs.battleMode) && f.team != 0) {
            for (const auto& sp : gs.map.spawns) {
                if (sp.team == f.team) {
                    useTeamSpawns = true;
                    break;
                }
            }
        }

        Vec3 ownBasePos = (f.team == 1) ? gs.map.redFlagPos : gs.map.blueFlagPos;
        float bestScore = -1e9f;
        for (const auto& sp : gs.map.spawns) {
            if (useTeamSpawns && sp.team != f.team) continue;

            float minDistToOther = 1e9f;
            bool hasOtherAlive = false;

            forEachFighter(gs, [&](const Fighter& other) {
                if (other.id == f.id || !other.alive || other.isSpectator) return;
                if (isTeamMode(gs.battleMode) && !gs.areEnemies(f, other)) return;
                hasOtherAlive = true;
                float d = length(sp.pos - other.pos);
                if (d < minDistToOther) {
                    minDistToOther = d;
                }
            });

            float baseDist = hasOtherAlive ? minDistToOther : 0.0f;

            // Never spawn in plain sight of an enemy, and prefer spawns next to a gun (weapon stay keeps it there)
            int watchers = 0;
            forEachFighter(gs, [&](const Fighter& other) {
                if (other.id == f.id || !other.alive || other.isSpectator) return;
                if (isTeamMode(gs.battleMode) && !gs.areEnemies(f, other)) return;
                if (length(sp.pos - other.pos) < 45.0f &&
                    hasLineOfSight(gs.map, other.eyePos(), sp.pos + Vec3{0.0f, FIGHTER_EYE_H, 0.0f})) {
                    ++watchers;
                }
            });
            baseDist -= 1000.0f * static_cast<float>(watchers); // any unseen spawn beats every seen one
            if (gs.battleMode != BattleMode::GunGame && !isInstagibActive(gs)) {
                for (const auto& pk : gs.map.pickups) {
                    if (isWeaponPickup(pk.type) && pickupAllowed(gs, pk.type) && length(pk.pos - sp.pos) < 14.0f) {
                        baseDist += 8.0f;
                        break;
                    }
                }
            }
            float baseBias = (isCtfMode(gs.battleMode) && !useTeamSpawns && f.team != 0)
                                 ? (-0.35f * length(sp.pos - ownBasePos))
                                 : 0.0f;
            float score = baseDist + baseBias + gs.randRange(0.0f, 0.45f);
            if (score > bestScore) {
                bestScore = score;
                chosen = sp;
            }
        }
    }

    f.pos = chosen.pos;
    f.vel = {0.0f, 0.0f, 0.0f};
    f.yaw = wrapAngle(chosen.yaw);
    f.pitch = 0.0f;
    unstickFighter(gs.map, f.pos, chosen.pos + Vec3{0.0f, 0.15f, 0.0f}, FIGHTER_HEIGHT);

    f.onGround = false;
    f.timeOffGround = 0.0f;
    f.alive = true;
    f.respawnTimer = 0.0f;
    f.timeSinceDamage = 0.0f;
    f.regenCarry = 0.0f;
    f.spawnProtect = SPAWN_PROTECT_SEC;
    f.sprayHeat = 0.0f;

    // Reset Power-Slide, Wall-Ride, Wall-Kick, Grapple, Zoom & Camera Springs
    f.isSliding = false;
    f.slideTimer = 0.0f;
    f.slideCooldown = 0.0f;
    f.slideDir = forwardFlat(f.yaw);
    f.eyeHeightCurrent = FIGHTER_EYE_H;
    f.wallKicksLeft = 2;
    f.wallKickCooldown = 0.0f;
    f.wallKickRoll = 0.0f;
    f.isWallRiding = false;
    f.wallRideTimer = 0.0f;
    f.wallRideNormal = {0.0f, 0.0f, 0.0f};
    f.wallRideRoll = 0.0f;
    f.grappleActive = false;
    f.grapplePoint = {0.0f, 0.0f, 0.0f};
    f.grappleTimer = 0.0f;
    f.airTurnShake = 0.0f;
    f.airTurnPhase = 0.0f;
    f.zoomFactor = 0.0f;
    f.tauntBubbleTimer = 0.0f;

    f.health = 100;
    f.armor = 50;
    f.shieldHP = 0;
    f.shieldTimer = 0.0f;

    // V6.0 Starter Loadout:
    // - GunGame: ONLY current tier weapon (GUN_GAME_ORDER[gunGameTier])!
    // - InstagibRail / InstagibCTF: ONLY Volt-Rail (999 infinite ammo, 1-shot-kill)!
    // - LastManStanding: PulseRifle [1] + Desert Eagle [Z] + map pickups!
    // - Standard (FFA/TDM/CTF/VsBots/Tour): ONLY [1] PulseRifle (80 ammo)!
    //   Desert Eagle [Z], Rift Katana [X], Shotgun [2]..Nova [0] are ALL MAP PICKUPS!
    if (gs.battleMode == BattleMode::GunGame) {
        applyGunGameLoadout(f);
    } else if (isInstagibActive(gs)) {
        f.hasWeapon.fill(false);
        f.ammo.fill(0);
        int rIdx = static_cast<int>(WeaponType::Railgun);
        f.hasWeapon[rIdx] = true;
        f.ammo[rIdx] = 999;
        f.weapon = WeaponType::Railgun;
        f.prevWeapon = WeaponType::Railgun;
    } else if (gs.battleMode == BattleMode::HeadshotsOnly) {
        f.hasWeapon.fill(false);
        f.ammo.fill(0);
        f.hasWeapon[static_cast<int>(WeaponType::DesertEagle)] = true;
        f.ammo[static_cast<int>(WeaponType::DesertEagle)] = 999;
        f.hasWeapon[static_cast<int>(WeaponType::Railgun)] = true;
        f.ammo[static_cast<int>(WeaponType::Railgun)] = 999;
        f.weapon = WeaponType::DesertEagle;
        f.prevWeapon = WeaponType::Railgun;
    } else if (gs.battleMode == BattleMode::LastManStanding) {
        f.hasWeapon.fill(false);
        f.ammo.fill(0);
        f.hasWeapon[static_cast<int>(WeaponType::PulseRifle)] = true;
        f.ammo[static_cast<int>(WeaponType::PulseRifle)] = 80;
        f.hasWeapon[static_cast<int>(WeaponType::DesertEagle)] = true;
        f.ammo[static_cast<int>(WeaponType::DesertEagle)] = WEAPON_TABLE[static_cast<int>(WeaponType::DesertEagle)].startAmmo;
        f.weapon = WeaponType::PulseRifle;
        f.prevWeapon = WeaponType::DesertEagle;
    } else {
        f.hasWeapon.fill(false);
        f.ammo.fill(0);
        f.hasWeapon[static_cast<int>(WeaponType::PulseRifle)] = true;
        f.ammo[static_cast<int>(WeaponType::PulseRifle)] = 80;
        f.weapon = WeaponType::PulseRifle;
        f.prevWeapon = WeaponType::PulseRifle;
    }

    f.fireCooldown = 0.20f;
    f.meleeCooldown = 0.0f;
    f.meleeAnim = 0.0f;
    f.swordCombo = 0;
    f.swordParryTimer = 0.0f;
    f.inspectAnim = 0.0f;
    f.landDip = 0.0f;
    f.slideBlowback = 0.0f;
    f.weaponSwitchAnim = 1.0f;
    f.weaponRecoil = 0.0f;
    f.muzzleFlashTimer = 0.0f;
    f.lightningActive = false;
    f.lightningEnd = f.pos;

    f.blinkCooldown = 0.0f;
    f.blinkActiveTimer = 0.0f;
    f.heldActive = ActiveAbilityType::None;
    f.activeCharges = 0;
    f.activeUseCooldown = 0.0f;
    f.isSlamming = false;
    f.repulsorFlash = 0.0f;

    f.quadTimer = 0.0f;
    f.hitFlashTimer = 0.0f;
    f.hurtFlashTimer = 0.0f;
    f.jumpPadCooldown = 0.0f;
    f.teleportCooldown = 0.25f;
    f.lavaTickTimer = 0.0f;
    f.killStreak = 0;
    f.multiKillWindow = 0.0f;
    f.multiKillCount = 0;

    // Bright teleport-in particle burst & shockwave
    Vec3 burstCol = f.accentColor;
    spawnBurst(gs, f.centerPos(), 24, burstCol, 2.5f, 9.5f, 0.10f, 0.22f, 0.22f, 0.55f, 0.05f, {0.0f, 2.0f, 0.0f});
    spawnShockwave(gs, f.pos + Vec3{0.0f, 0.35f, 0.0f}, {0.0f, 1.0f, 0.0f}, burstCol, 3.0f, 0.35f);
    pushSpatialSound(gs, SoundId::Teleport, f.centerPos(), 0.85f, 1.08f);
}

void initMatch(GameState& gs) {
    gs.botCount = std::clamp(gs.botCount, 0, 5);

    // Preserve any connected remote human fighters when resetting a hosted match
    struct RemoteHumanIdentity {
        int id = 1;
        std::string name;
        CharacterConfig custom;
        Vec3 accentColor;
    };
    std::vector<RemoteHumanIdentity> remoteHumans;
    for (const auto& f : gs.bots) {
        if (f.isRemoteHuman) {
            remoteHumans.push_back({f.id, f.name, f.custom, f.accentColor});
        }
    }

    // Apply player customization profile
    gs.player = Fighter{};
    gs.player.id = gs.localPlayerId;
    gs.player.isBot = false;
    gs.player.isRemoteHuman = false;
    gs.player.isSpectator = false;
    gs.player.livesLeft = LMS_START_LIVES;
    gs.player.gunGameTier = 0;
    gs.player.custom = gs.playerProfile;
    gs.player.name = gs.playerProfile.callsign.empty() ? "PLAYER" : gs.playerProfile.callsign;
    gs.player.accentColor = gs.playerProfile.armorColor();
    gs.player.alive = false;
    gs.player.lastKilledById = -1;

    gs.bots.clear();
    gs.botBrains.clear();

    // Re-add connected remote human players first
    auto idInUse = [&](int candId) -> bool {
        if (candId == gs.player.id) return true;
        for (const auto& existing : gs.bots) {
            if (existing.id == candId) return true;
        }
        return false;
    };

    for (const auto& rh : remoteHumans) {
        Fighter f{};
        f.id = rh.id;
        f.isBot = false;
        f.isRemoteHuman = true;
        f.isSpectator = false;
        f.livesLeft = LMS_START_LIVES;
        f.gunGameTier = 0;
        f.custom = rh.custom;
        f.name = rh.name.empty() ? ("PLAYER " + std::to_string(rh.id)) : rh.name;
        f.accentColor = rh.custom.armorColor();
        f.alive = false;
        f.lastKilledById = -1;
        gs.bots.push_back(f);
        gs.botBrains.push_back(BotBrain{});
    }

    // Friends come first: bots only fill the places that are left
    const int botsToAdd = std::min(gs.botCount, std::max(0, MAX_FIGHTERS - 1 - static_cast<int>(remoteHumans.size())));

    // Create AI bots with distinct Archetypes, Chassis, Visors, Kill Effects & Victory Poses
    int nextId = 1;
    for (int i = 0; i < botsToAdd; ++i) {
        while (idInUse(nextId)) ++nextId;

        const BotPreset& preset = BOT_ROSTER[i];
        Fighter b{};
        b.id = nextId++;
        b.isBot = true;
        b.isRemoteHuman = false;
        b.isSpectator = false;
        b.livesLeft = LMS_START_LIVES;
        b.gunGameTier = 0;
        b.archetype = preset.archetype;
        b.name = preset.name;
        b.custom.callsign = preset.name;
        b.custom.chassisStyle = preset.chassisStyle;
        b.custom.visorStyle = preset.visorStyle;
        b.custom.armorColorIdx = preset.armorColorIdx;
        b.custom.visorColorIdx = preset.visorColorIdx;
        b.custom.killEffect = preset.killEffect;
        b.custom.victoryPose = preset.victoryPose;
        b.accentColor = b.custom.armorColor();
        b.alive = false;
        b.lastKilledById = -1;

        gs.bots.push_back(b);
        gs.botBrains.push_back(BotBrain{});
    }

    // Team assignment & CTF Flags setup (CaptureTheFlag, TeamDeathmatch, InstagibCTF)
    if (isTeamMode(gs.battleMode)) {
        gs.player.team = 2; // Local player = BLUE team
        const Vec3 redTint  = {1.00f, 0.20f, 0.24f};
        const Vec3 blueTint = {0.16f, 0.65f, 1.00f};

        for (size_t i = 0; i < gs.bots.size(); ++i) {
            // Alternate RED (1) then BLUE (2) so teams balance evenly with Player on BLUE!
            int team = ((i % 2) == 0) ? 1 : 2;
            gs.bots[i].team = team;
            gs.bots[i].accentColor = lerp(gs.bots[i].accentColor, (team == 1) ? redTint : blueTint, 0.72f);
        }
    } else {
        gs.player.team = 0;
        for (auto& other : gs.bots) {
            other.team = 0;
        }
    }

    gs.flags[0] = FlagState{};
    gs.flags[0].team = 1;
    gs.flags[0].homePos = gs.map.redFlagPos;
    gs.flags[0].pos = gs.map.redFlagPos;
    gs.flags[0].carrierId = -1;
    gs.flags[0].atHome = true;
    gs.flags[0].dropReturnTimer = 0.0f;

    gs.flags[1] = FlagState{};
    gs.flags[1].team = 2;
    gs.flags[1].homePos = gs.map.blueFlagPos;
    gs.flags[1].pos = gs.map.blueFlagPos;
    gs.flags[1].carrierId = -1;
    gs.flags[1].atHome = true;
    gs.flags[1].dropReturnTimer = 0.0f;

    gs.teamScore[0] = 0;
    gs.teamScore[1] = 0;

    gs.projectiles.clear();
    gs.chronoDomes.clear();
    gs.railBeams.clear();
    gs.lightningArcs.clear();
    gs.shockwaves.clear();
    gs.particles.clear();
    gs.gibs.clear();
    gs.tempLights.clear();
    gs.feed.clear();

    for (auto& p : gs.map.pickups) {
        p.respawnTimer = 0.0f;
        p.active = !p.isSurgeOnly;
    }

    gs.matchTime = 0.0f;
    gs.finalSlowmo = 0.0f;
    gs.finalPending = false;
    for (int& d : gs.comebackDeficit) d = 0;
    gs.surgeCooldown = 28.0f;
    gs.activeMutator = MutatorType::None;
    gs.mutatorTimer = 0.0f;
    gs.firstBloodDone = false;
    gs.matchPointAnnounced = false;
    gs.lmsMostFighters = 0;
    gs.musicIntensity = 0.25f;
    gs.leveledUpThisMatch = false;

    // Pre-Match Intro Cinematic state
    gs.introTimer = gs.introDuration;
    gs.introLastCountdown = 4;

    gs.headshotMarkerTimer = 0.0f;
    gs.hitmarkerTimer = 0.0f;
    gs.hitmarkerKill = false;
    gs.killPopup = KillPopup{};
    gs.centerBanner.clear();
    gs.centerBannerTimer = 0.0f;
    gs.screenShake = 0.0f;
    gs.playerInsideEnemyChrono = false;
    gs.playerWon = false;
    gs.winnerName = gs.player.name;
    gs.winnerFighterId = gs.player.id;
    gs.winnerConfig = gs.player.custom;

    // Spawn player and every fighter sequentially so respawnFighter maximizes separation
    respawnFighter(gs, gs.player);
    for (auto& other : gs.bots) {
        respawnFighter(gs, other);
    }

    int totalFighters = 1 + static_cast<int>(gs.bots.size());
    if (gs.battleMode == BattleMode::CaptureTheFlag) {
        gs.setBanner("CAPTURE THE FLAG - FIRST TO " + std::to_string(gs.ctfCaptureLimit),
                     {0.20f, 0.72f, 1.00f}, 2.6f);
        gs.pushFeed("MATCH LIVE: BLUE TEAM vs RED TEAM ON " + gs.map.name, {0.20f, 0.72f, 1.00f});
    } else if (gs.battleMode == BattleMode::InstagibCTF) {
        gs.setBanner("INSTAGIB CTF - 1-SHOT RAIL - FIRST TO " + std::to_string(gs.ctfCaptureLimit),
                     {0.82f, 0.34f, 1.00f}, 2.7f);
        gs.pushFeed("MATCH LIVE: INSTAGIB RAIL CTF ON " + gs.map.name, {0.82f, 0.34f, 1.00f});
    } else if (gs.battleMode == BattleMode::TeamDeathmatch) {
        gs.setBanner("TEAM DEATHMATCH - FIRST TO " + std::to_string(gs.fragLimit),
                     {0.22f, 0.76f, 1.00f}, 2.6f);
        gs.pushFeed("MATCH LIVE: BLUE TEAM vs RED TEAM TDM ON " + gs.map.name, {0.22f, 0.76f, 1.00f});
    } else if (gs.battleMode == BattleMode::GunGame) {
        gs.setBanner("GUN GAME - CLIMB ALL 12 WEAPONS!", {1.00f, 0.84f, 0.20f}, 2.6f);
        gs.pushFeed("MATCH LIVE: GUN GAME (TIER 1/12: VULCAN PULSE) ON " + gs.map.name, {1.00f, 0.84f, 0.20f});
    } else if (gs.battleMode == BattleMode::LastManStanding) {
        gs.setBanner("LAST MAN STANDING - " + std::to_string(LMS_START_LIVES) + " LIVES EACH!",
                     {1.00f, 0.34f, 0.24f}, 2.6f);
        gs.pushFeed("MATCH LIVE: LAST MAN STANDING (" + std::to_string(totalFighters) + " FIGHTERS)", {1.00f, 0.34f, 0.24f});
    } else if (gs.battleMode == BattleMode::HeadshotsOnly) {
        gs.setBanner("HEADSHOTS ONLY - FIRST TO " + std::to_string(gs.fragLimit), {1.00f, 0.30f, 0.30f}, 2.6f);
        gs.pushFeed("ONLY HEAD HITS COUNT - EVERY ONE KILLS", {1.00f, 0.45f, 0.40f});
    } else if (gs.battleMode == BattleMode::ArenaTour) {
        gs.setBanner("ARENA TOUR ROUND " + std::to_string(gs.tourRound + 1) + "/" + std::to_string(TOUR_ROUNDS),
                     {1.00f, 0.82f, 0.22f}, 2.6f);
        gs.pushFeed("ARENA TOUR: ROUND " + std::to_string(gs.tourRound + 1) + " ON " + gs.map.name, {1.00f, 0.82f, 0.22f});
    } else if (gs.bots.size() == 1) {
        gs.setBanner("DUEL START - FIRST TO " + std::to_string(gs.fragLimit), {0.28f, 0.95f, 1.0f}, 2.4f);
        gs.pushFeed("MATCH LIVE: " + gs.player.name + " vs " + gs.bots[0].name, {0.28f, 0.95f, 1.0f});
    } else if (gs.battleMode == BattleMode::VsTeamBots && botsToAdd > 0) {
        gs.setBanner("SQUAD BATTLE - FIRST TO " + std::to_string(gs.fragLimit),
                     {1.0f, 0.42f, 0.25f}, 2.5f);
        gs.pushFeed("MATCH LIVE: HUMANS vs " + std::to_string(botsToAdd) + " ALLIED BOTS", {1.0f, 0.42f, 0.25f});
    } else {
        gs.setBanner("FFA ARENA (" + std::to_string(totalFighters) + " FIGHTERS) - FIRST TO " +
                     std::to_string(gs.fragLimit), {0.28f, 0.95f, 1.0f}, 2.5f);
        gs.pushFeed("MATCH LIVE: FREE-FOR-ALL ON " + gs.map.name, {0.28f, 0.95f, 1.0f});
    }

    if (gs.mutatorMode != MutatorMode::Off) {
        gs.pushFeed("MUTATOR ACTIVE: " + std::string(mutatorModeName(gs.mutatorMode)), {1.0f, 0.78f, 0.20f});
    }
}

void updateGameSimulation(GameState& gs, const PlayerInput& playerIn,
                          const std::vector<PlayerInput>& otherInputs, float dt) {
    float rawDt = clampf(dt, 0.0f, 0.05f);
    if (rawDt <= 0.0f) return;

    if (gs.finalSlowmo > 0.0f && gs.screen == GameScreen::Playing) {
        gs.finalSlowmo -= rawDt;
        if (gs.finalSlowmo <= 0.0f) {
            gs.finalSlowmo = 0.0f;
            gs.finalPending = true;
            Fighter* w = nullptr;
            forEachFighter(gs, [&](Fighter& f) { if (f.id == gs.finalWinnerId) w = &f; });
            finishMatch(gs, gs.finalPlayerWon, gs.finalWinnerName, gs.finalColor, w);
            return;
        }
        rawDt *= FINAL_SLOWMO_SPEED;
    } else if (gs.screen != GameScreen::Playing) {
        gs.finalSlowmo = 0.0f;
    }

    if (gs.screen != GameScreen::Playing) {
        if (gs.screen == GameScreen::MatchOver || gs.screen == GameScreen::IntroCinematic) {
            gs.musicIntensity += (0.25f - gs.musicIntensity) * std::min(1.0f, 2.0f * rawDt);
            updateVfxAndLights(gs, rawDt * 0.50f, rawDt);
        }
        return;
    }

    // Track whole-second ticks for authentic Quake MegaHealth overheal decay (>100 HP)
    int prevSec = static_cast<int>(gs.matchTime);
    gs.matchTime += rawDt;
    int curSec = static_cast<int>(gs.matchTime);
    if (gs.timeLimitMin > 0 && gs.screen == GameScreen::Playing && gs.battleMode != BattleMode::ArenaTour) {
        const int limitSec = gs.timeLimitMin * 60;
        if (prevSec < limitSec - 60 && curSec >= limitSec - 60) {
            gs.setBanner("1 MINUTE LEFT", {1.0f, 0.78f, 0.22f}, 2.0f);
            gs.pushSound(SoundId::AnnounceOneMinute, 0.95f, 1.0f, 0.0f);
        }
        if (curSec >= limitSec) endMatchOnTime(gs);
    }
    if (curSec > prevSec) {
        forEachFighter(gs, [](Fighter& f) {
            if (f.alive && !f.isSpectator && f.health > 100) {
                f.health--;
            }
        });
    }

    // Toggleable Rift Surge Mutator cycle (only active in MutatorMode::RiftSurge)
    updateRiftSurge(gs, rawDt);

    // Localized 3D Chrono Domes
    updateChronoDomes(gs, rawDt);

    // Check if local player is inside an enemy ChronoDome (for subtle HUD/post-process tint & 55% slow)
    bool playerSlowed = (!gs.player.isSpectator && gs.player.alive && isInsideEnemyChronoDome(gs, gs.player));
    gs.playerInsideEnemyChrono = playerSlowed;
    float playerDt = playerSlowed ? (rawDt * 0.55f) : rawDt;

    // Update local player
    updateFighter(gs, gs.player, playerIn, playerDt, rawDt);

    // Update all other fighters (AI bots AND remote connected humans in gs.bots) aligned 1:1 with otherInputs
    const PlayerInput emptyInput{};
    for (size_t i = 0; i < gs.bots.size(); ++i) {
        Fighter& other = gs.bots[i];
        if (other.netDriven) continue; // joined players are stepped by NetManager, one step per received command
        const PlayerInput& oin = (i < otherInputs.size()) ? otherInputs[i] : emptyInput;
        float oDt = isInsideEnemyChronoDome(gs, other) ? (rawDt * 0.55f) : rawDt;
        updateFighter(gs, other, oin, oDt, rawDt);
    }

    // Pairwise fighter separation across local player + all others
    for (size_t i = 0; i < gs.bots.size(); ++i) {
        resolveFighterSeparation(gs.map, gs.player, gs.bots[i]);
        for (size_t j = i + 1; j < gs.bots.size(); ++j) {
            resolveFighterSeparation(gs.map, gs.bots[i], gs.bots[j]);
        }
    }

    // Update projectiles, pickups, CTF flags, dynamic music intensity, and VFX
    updateProjectiles(gs, rawDt);
    updatePickups(gs, rawDt);
    updateFlags(gs, rawDt);
    finishLmsIfAlone(gs);
    updateMusicIntensity(gs, rawDt);
    updateVfxAndLights(gs, rawDt, rawDt);
}

} // namespace rf
