#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include <array>
#include <algorithm>

namespace rf {

constexpr float PI = 3.14159265358979323846f;
constexpr float TWO_PI = 6.28318530717958647692f;
constexpr float DEG2RAD = PI / 180.0f;
constexpr float RAD2DEG = 180.0f / PI;

// ============================================================================
// Math Types
// ============================================================================

struct Vec2 {
    float x = 0.0f, y = 0.0f;
    constexpr Vec2() = default;
    constexpr Vec2(float x_, float y_) : x(x_), y(y_) {}
    Vec2 operator+(const Vec2& o) const { return {x + o.x, y + o.y}; }
    Vec2 operator-(const Vec2& o) const { return {x - o.x, y - o.y}; }
    Vec2 operator*(float s) const { return {x * s, y * s}; }
};

struct Vec3 {
    float x = 0.0f, y = 0.0f, z = 0.0f;
    constexpr Vec3() = default;
    constexpr Vec3(float x_, float y_, float z_) : x(x_), y(y_), z(z_) {}
    Vec3 operator+(const Vec3& o) const { return {x + o.x, y + o.y, z + o.z}; }
    Vec3 operator-(const Vec3& o) const { return {x - o.x, y - o.y, z - o.z}; }
    Vec3 operator-() const { return {-x, -y, -z}; }
    Vec3 operator*(float s) const { return {x * s, y * s, z * s}; }
    Vec3 operator/(float s) const { return {x / s, y / s, z / s}; }
    Vec3 operator*(const Vec3& o) const { return {x * o.x, y * o.y, z * o.z}; }
    Vec3& operator+=(const Vec3& o) { x += o.x; y += o.y; z += o.z; return *this; }
    Vec3& operator-=(const Vec3& o) { x -= o.x; y -= o.y; z -= o.z; return *this; }
    Vec3& operator*=(float s) { x *= s; y *= s; z *= s; return *this; }
};

inline Vec3 operator*(float s, const Vec3& v) { return {v.x * s, v.y * s, v.z * s}; }

inline float dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 cross(const Vec3& a, const Vec3& b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline float lengthSq(const Vec3& v) { return dot(v, v); }
inline float length(const Vec3& v) { return std::sqrt(lengthSq(v)); }
inline float lengthXZ(const Vec3& v) { return std::sqrt(v.x * v.x + v.z * v.z); }
inline Vec3 normalize(const Vec3& v) {
    float l = length(v);
    return l > 1e-6f ? (v / l) : Vec3{0.0f, 0.0f, -1.0f};
}
inline Vec3 lerp(const Vec3& a, const Vec3& b, float t) { return a + (b - a) * t; }
inline float clampf(float v, float lo, float hi) { return std::max(lo, std::min(hi, v)); }

inline Vec3 forwardDir(float yaw, float pitch) {
    float cp = std::cos(pitch);
    return {std::sin(yaw) * cp, std::sin(pitch), -std::cos(yaw) * cp};
}
inline Vec3 forwardFlat(float yaw) {
    return {std::sin(yaw), 0.0f, -std::cos(yaw)};
}
inline Vec3 rightDir(float yaw) {
    return {std::cos(yaw), 0.0f, std::sin(yaw)};
}

struct Mat4 {
    float m[16] = {};

    static Mat4 identity() {
        Mat4 r;
        r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1.0f;
        return r;
    }

    static Mat4 perspective(float fovYRad, float aspect, float zNear, float zFar) {
        Mat4 r;
        float f = 1.0f / std::tan(fovYRad * 0.5f);
        r.m[0] = f / aspect;
        r.m[5] = f;
        r.m[10] = (zFar + zNear) / (zNear - zFar);
        r.m[11] = -1.0f;
        r.m[14] = (2.0f * zFar * zNear) / (zNear - zFar);
        return r;
    }

    static Mat4 ortho(float left, float right, float bottom, float top) {
        Mat4 r = identity();
        r.m[0] = 2.0f / (right - left);
        r.m[5] = 2.0f / (top - bottom);
        r.m[10] = -1.0f;
        r.m[12] = -(right + left) / (right - left);
        r.m[13] = -(top + bottom) / (top - bottom);
        return r;
    }

    static Mat4 lookAt(const Vec3& eye, const Vec3& center, const Vec3& up) {
        Vec3 f = normalize(center - eye);
        Vec3 s = normalize(cross(f, up));
        Vec3 u = cross(s, f);
        Mat4 r = identity();
        r.m[0] = s.x;  r.m[4] = s.y;  r.m[8]  = s.z;  r.m[12] = -dot(s, eye);
        r.m[1] = u.x;  r.m[5] = u.y;  r.m[9]  = u.z;  r.m[13] = -dot(u, eye);
        r.m[2] = -f.x; r.m[6] = -f.y; r.m[10] = -f.z; r.m[14] = dot(f, eye);
        return r;
    }

    static Mat4 translate(const Vec3& t) {
        Mat4 r = identity();
        r.m[12] = t.x; r.m[13] = t.y; r.m[14] = t.z;
        return r;
    }

    static Mat4 scale(const Vec3& s) {
        Mat4 r;
        r.m[0] = s.x; r.m[5] = s.y; r.m[10] = s.z; r.m[15] = 1.0f;
        return r;
    }

    static Mat4 rotateY(float rad) {
        Mat4 r = identity();
        float c = std::cos(rad), s = std::sin(rad);
        r.m[0] = c;  r.m[8] = s;
        r.m[2] = -s; r.m[10] = c;
        return r;
    }

    static Mat4 rotateX(float rad) {
        Mat4 r = identity();
        float c = std::cos(rad), s = std::sin(rad);
        r.m[5] = c; r.m[9] = -s;
        r.m[6] = s; r.m[10] = c;
        return r;
    }

    static Mat4 rotateZ(float rad) {
        Mat4 r = identity();
        float c = std::cos(rad), s = std::sin(rad);
        r.m[0] = c; r.m[4] = -s;
        r.m[1] = s; r.m[5] = c;
        return r;
    }

    Mat4 operator*(const Mat4& o) const {
        Mat4 r;
        for (int c = 0; c < 4; ++c) {
            for (int row = 0; row < 4; ++row) {
                float sum = 0.0f;
                for (int k = 0; k < 4; ++k) {
                    sum += m[k * 4 + row] * o.m[c * 4 + k];
                }
                r.m[c * 4 + row] = sum;
            }
        }
        return r;
    }
};

// ============================================================================
// Customization, XP Leveling & Unlockable Cosmetics
// ============================================================================

inline constexpr int PALETTE_COUNT = 18;
inline const Vec3 ARMOR_PALETTE[PALETTE_COUNT] = {
    {1.00f, 0.20f, 0.24f}, // 0: Crimson (Lv1)
    {0.12f, 0.90f, 1.00f}, // 1: Cyber Cyan (Lv1)
    {0.28f, 1.00f, 0.30f}, // 2: Toxic Lime (Lv1)
    {1.00f, 0.80f, 0.14f}, // 3: Solar Gold (Lv1)
    {0.96f, 0.24f, 0.92f}, // 4: Neon Magenta (Lv1)
    {1.00f, 0.48f, 0.12f}, // 5: Blaze Orange (Lv1)
    {0.58f, 0.38f, 1.00f}, // 6: Void Violet (Lv1)
    {0.90f, 0.94f, 1.00f}, // 7: Chrome White (Lv1)
    {0.08f, 1.00f, 0.65f}, // 8: Neon Emerald (Unlocks Lv2)
    {1.00f, 0.92f, 0.32f}, // 9: Hyper Gold (Unlocks Lv4)
    {0.82f, 0.96f, 1.00f}, // 10: Plasma Ice (Unlocks Lv7)
    {1.00f, 0.16f, 0.56f}, // 11: Void Prism (Unlocks Lv8)
    {0.95f, 0.62f, 0.52f}, // 12: Rose Gold (Lv10)
    {0.10f, 0.78f, 0.74f}, // 13: Arctic Teal (Lv11)
    {0.85f, 0.06f, 0.04f}, // 14: Inferno Red (Lv12)
    {0.75f, 1.00f, 0.05f}, // 15: Hyper Neon (Lv13)
    {0.40f, 0.18f, 0.85f}, // 16: Galaxy (Lv14)
    {0.12f, 0.12f, 0.14f}  // 17: Stealth Black (Lv15)
};

inline const char* ARMOR_PALETTE_NAMES[PALETTE_COUNT] = {
    "CRIMSON", "CYBER CYAN", "TOXIC LIME", "SOLAR GOLD",
    "NEON MAGENTA", "BLAZE ORANGE", "VOID VIOLET", "CHROME",
    "EMERALD [LV2]", "HYPER GOLD [LV4]", "PLASMA ICE [LV7]", "VOID PRISM [LV8]",
    "ROSE GOLD [LV10]", "ARCTIC TEAL [LV11]", "INFERNO RED [LV12]", "HYPER NEON [LV13]",
    "GALAXY [LV14]", "STEALTH BLACK [LV15]"
};
inline const int PALETTE_UNLOCK_LV[PALETTE_COUNT] = {1,1,1,1,1,1,1,1, 2,4,7,8, 10,11,12,13,14,15};

inline constexpr int CHASSIS_COUNT = 6;
inline const char* CHASSIS_NAMES[CHASSIS_COUNT] = {
    "GLADIATOR", "RECON", "TITAN", "SAMURAI", "PHANTOM", "OVERLORD"
};
inline const int CHASSIS_UNLOCK_LV[CHASSIS_COUNT] = {1, 1, 1, 1, 3, 6};

inline constexpr int VISOR_COUNT = 9;
inline const char* VISOR_NAMES[VISOR_COUNT] = {
    "CYCLOPS", "TWIN OPTICS", "SKULL GRID", "CROWN", "HALO ARC", "INFERNO", "VIPER SLIT", "STAR CROWN", "GHOST MASK"
};
inline const int VISOR_UNLOCK_LV[VISOR_COUNT] = {1, 1, 1, 1, 2, 5, 6, 9, 12};

inline constexpr int AURA_COUNT = 7;
inline const char* AURA_NAMES[AURA_COUNT] = {
    "NONE", "SPARK TRAIL", "CYBER RINGS", "RIFT FLAME", "HALO CROWN", "VOID ORBIT", "STORM CLOUD"
};
inline const int AURA_UNLOCK_LV[AURA_COUNT] = {1, 3, 5, 8, 10, 12, 15};

inline int xpNeededForLevel(int lv) {
    return 400 + (lv - 1) * 250;
}

inline const char* rankTitleForLevel(int lv) {
    if (lv >= 25) return "RIFT IMMORTAL";
    if (lv >= 20) return "ARENA LEGEND";
    if (lv >= 15) return "QUAKE GOD";
    if (lv >= 10) return "RIFT WARLORD";
    if (lv >= 7)  return "CYBER CHAMPION";
    if (lv >= 4)  return "ARENA VETERAN";
    if (lv >= 2)  return "CONTENDER";
    return "RECRUIT";
}

struct CharacterConfig {
    std::string callsign = "PLAYER";
    int chassisStyle = 0;  // 0..5
    int visorStyle = 0;    // 0..5
    int armorColorIdx = 1; // 0..11
    int visorColorIdx = 3; // 0..11
    int auraStyle = 0;     // 0..3

    Vec3 armorColor() const { return ARMOR_PALETTE[std::clamp(armorColorIdx, 0, PALETTE_COUNT - 1)]; }
    Vec3 visorColor() const { return ARMOR_PALETTE[std::clamp(visorColorIdx, 0, PALETTE_COUNT - 1)]; }
};

struct MatchHistoryEntry {
    int frags = 0;
    int deaths = 0;
    int xpEarned = 0;
    int won = 0;
};

struct ProfileStats {
    int level = 1;
    int xp = 0;
    int totalKills = 0;
    int totalDeaths = 0;
    int totalWins = 0;
    int totalMatches = 0;
    int totalFlagCaptures = 0;
    int bestKillStreak = 0;
    int totalMedals = 0;
    std::array<int, 12> weaponKills = {};   // one per WeaponType (static_assert below)
    int totalHeadshots = 0;
    std::vector<MatchHistoryEntry> history; // last 12 matches for graph!

    bool addXP(int amount) {
        if (amount <= 0) return false;
        xp += amount;
        bool leveled = false;
        while (xp >= xpNeededForLevel(level)) {
            xp -= xpNeededForLevel(level);
            ++level;
            leveled = true;
        }
        return leveled;
    }
};

// ============================================================================
// Enums & Constants
// ============================================================================

enum class TexId : int {
    ConcreteDark = 0,
    MetalGrate,
    RustPlate,
    HazardStripe,
    ObsidianRune,
    MagmaGlow,
    JumpPadChevron,
    PortalVortex,
    CyberArmorBot,
    WeaponMetal,
    TrimOrange,
    TrimCyan,
    FloorTile,
    CeilingPanel,
    CrateAmmo,
    CrateHealth,
    COUNT
};

// 10 Distinct Weapons!
// ONLY [1] Vulcan Pulse SMG is starter; [2] Shotgun through [0] BFG are ALL map pickups!
enum class WeaponType : int {
    PulseRifle = 0, // [1] Vulcan Pulse SMG (STARTER!)
    Shotgun    = 1, // [2] Scatter-Ripper Shotgun (MAP PICKUP!)
    Rocket     = 2, // [3] Hellbore Launcher (pickup)
    Railgun    = 3, // [4] Volt-Rail (pickup)
    Plasma     = 4, // [5] Cryo-Plasma ricochet (pickup)
    Lightning  = 5, // [6] Arc-Lightning shaft (pickup)
    Flak       = 6, // [7] Flak-Shredder 7 bouncing shards (pickup)
    Grenade    = 7, // [8] Lobber Grenade bouncing shells (pickup)
    IonLance   = 8, // [9] Thermal Ion Lance precision beam (pickup)
    Nova       = 9, // [0] Singularity BFG zapping orb (rare pickup)
    DesertEagle = 10, // [Z] Desert Eagle hand-cannon sidearm (STARTER, 2x headshots)
    Sword      = 11, // [X] Rift Katana melee blade (STARTER)
    COUNT      = 12
};

constexpr int WEAPON_COUNT = static_cast<int>(WeaponType::COUNT);
static_assert(WEAPON_COUNT == 12, "update ProfileStats::weaponKills size");

inline bool isMeleeWeapon(WeaponType w) { return w == WeaponType::Sword; }

enum class ActiveAbilityType : int {
    None = 0,
    Repulsor,    // 2 charges
    GravSlam,    // 2 charges
    ChronoField, // 1 charge (16m localized Chrono Dome)
    AegisShield, // 2 charges (+40 overshield)
    COUNT
};

inline const char* activeAbilityName(ActiveAbilityType t) {
    switch (t) {
        case ActiveAbilityType::Repulsor:    return "REPULSOR";
        case ActiveAbilityType::GravSlam:    return "GRAV-SLAM";
        case ActiveAbilityType::ChronoField: return "CHRONO DOME";
        case ActiveAbilityType::AegisShield: return "AEGIS SHIELD";
        default:                             return "EMPTY SLOT";
    }
}

inline Vec3 activeAbilityColor(ActiveAbilityType t) {
    switch (t) {
        case ActiveAbilityType::Repulsor:    return {1.00f, 0.58f, 0.14f};
        case ActiveAbilityType::GravSlam:    return {1.00f, 0.34f, 0.22f};
        case ActiveAbilityType::ChronoField: return {0.72f, 0.28f, 1.00f};
        case ActiveAbilityType::AegisShield: return {0.20f, 0.92f, 1.00f};
        default:                             return {0.42f, 0.46f, 0.54f};
    }
}

enum class PickupType : int {
    HealthSmall = 0,
    MegaHealth,
    ArmorShard,
    MegaArmor,
    AmmoPack,
    QuadDamage,
    // Limited-use Active Ability Pickups
    ActiveRepulsor,
    ActiveGravSlam,
    ActiveChrono,
    ActiveShield,
    // 9 Spread-Out Map Weapon Pickups (keys 2..0 — Shotgun is now a pickup!)
    WeaponShotgun,
    WeaponRocket,
    WeaponRailgun,
    WeaponPlasma,
    WeaponLightning,
    WeaponFlak,
    WeaponGrenade,
    WeaponIonLance,
    WeaponNova,
    COUNT
};

inline bool isWeaponPickup(PickupType t) {
    return t >= PickupType::WeaponShotgun && t <= PickupType::WeaponNova;
}

inline bool isActivePickup(PickupType t) {
    return t >= PickupType::ActiveRepulsor && t <= PickupType::ActiveShield;
}

inline WeaponType weaponFromPickup(PickupType t) {
    switch (t) {
        case PickupType::WeaponShotgun:   return WeaponType::Shotgun;
        case PickupType::WeaponRocket:    return WeaponType::Rocket;
        case PickupType::WeaponRailgun:   return WeaponType::Railgun;
        case PickupType::WeaponPlasma:    return WeaponType::Plasma;
        case PickupType::WeaponLightning: return WeaponType::Lightning;
        case PickupType::WeaponFlak:      return WeaponType::Flak;
        case PickupType::WeaponGrenade:   return WeaponType::Grenade;
        case PickupType::WeaponIonLance:  return WeaponType::IonLance;
        case PickupType::WeaponNova:      return WeaponType::Nova;
        default:                          return WeaponType::PulseRifle;
    }
}

inline ActiveAbilityType activeFromPickup(PickupType t) {
    switch (t) {
        case PickupType::ActiveRepulsor: return ActiveAbilityType::Repulsor;
        case PickupType::ActiveGravSlam: return ActiveAbilityType::GravSlam;
        case PickupType::ActiveChrono:   return ActiveAbilityType::ChronoField;
        case PickupType::ActiveShield:   return ActiveAbilityType::AegisShield;
        default:                         return ActiveAbilityType::None;
    }
}

inline int activeMaxCharges(ActiveAbilityType t) {
    switch (t) {
        case ActiveAbilityType::Repulsor:    return 2;
        case ActiveAbilityType::GravSlam:    return 2;
        case ActiveAbilityType::ChronoField: return 1;
        case ActiveAbilityType::AegisShield: return 2;
        default:                             return 0;
    }
}

// 7 Playable Arenas (5 Classic/Huge + 2 Dedicated Capture The Flag Maps!)
enum class MapId : int {
    Foundry = 0,
    Skyline = 1,
    CryoLab = 2,
    ObsidianTemple = 3,
    NeonDockyard = 4,
    TwinBastions = 5,   // CTF Map 1: Facing-Worlds inspired twin space-fortresses!
    ReactorRiftCTF = 6, // CTF Map 2: Mirrored high-speed PS2 reactor complex!
    COUNT = 7
};

inline const char* mapDisplayName(MapId id) {
    switch (id) {
        case MapId::Foundry:        return "SHATTERED FOUNDRY";
        case MapId::Skyline:        return "SKYLINE CITADEL";
        case MapId::CryoLab:        return "CRYO-REACTOR LAB";
        case MapId::ObsidianTemple: return "OBSIDIAN TEMPLE";
        case MapId::NeonDockyard:   return "NEON DOCKYARD";
        case MapId::TwinBastions:   return "TWIN BASTIONS [CTF]";
        case MapId::ReactorRiftCTF: return "REACTOR RIFT [CTF]";
        default:                    return "ARENA";
    }
}

enum class BattleMode : int {
    FreeForAll = 0,
    VsTeamBots = 1,
    CaptureTheFlag = 2, // Red vs Blue CTF!
    ArenaTour = 3       // Free-for-all across all 5 main maps; points carry over between rounds
};

constexpr int TOUR_ROUNDS = 5;            // Foundry, Skyline, CryoLab, Obsidian, Neon
constexpr int TOUR_FRAG_LIMIT = 15;

inline const char* battleModeName(BattleMode m) {
    switch (m) {
        case BattleMode::FreeForAll:     return "FREE-FOR-ALL";
        case BattleMode::VsTeamBots:     return "1 VS BOTS";
        case BattleMode::CaptureTheFlag: return "CAPTURE THE FLAG";
        case BattleMode::ArenaTour:      return "ARENA TOUR";
        default:                         return "FFA";
    }
}

// Toggleable Game Mutators WITH Clear Explanations!
enum class MutatorMode : int {
    Off = 0,
    RiftSurge = 1,
    LowGravity = 2,
    InstagibRail = 3,
    HyperSpeed = 4,
    Vampiric = 5,
    COUNT = 6
};

inline const char* mutatorModeName(MutatorMode m) {
    switch (m) {
        case MutatorMode::Off:          return "OFF (CLASSIC)";
        case MutatorMode::RiftSurge:    return "RIFT SURGE";
        case MutatorMode::LowGravity:   return "LOW GRAVITY";
        case MutatorMode::InstagibRail: return "INSTAGIB RAIL";
        case MutatorMode::HyperSpeed:   return "HYPER SPEED";
        case MutatorMode::Vampiric:     return "VAMPIRIC";
        default:                        return "OFF";
    }
}

inline const char* mutatorModeDesc(MutatorMode m) {
    switch (m) {
        case MutatorMode::Off:          return "PURE CLASSIC ARENA RULES - NO RANDOM MUTATORS";
        case MutatorMode::RiftSurge:    return "TRIGGERS LOW-GRAV, QUAD CORE, OR HASTE EVERY 28S";
        case MutatorMode::LowGravity:   return "PERMANENT MOON GRAVITY FOR AERIAL AIRSHOT DUELS";
        case MutatorMode::InstagibRail: return "1-HIT-KILL VOLT-RAIL ONLY WITH INFINITE AMMO";
        case MutatorMode::HyperSpeed:   return "+32% RUN SPEED AND +32% FIRE RATE FOR EVERYONE";
        case MutatorMode::Vampiric:     return "STEAL 35% OF ALL DAMAGE DEALT BACK AS HEALTH";
        default:                        return "";
    }
}

enum class MutatorType : int {
    None = 0,
    LowGravity,
    QuadCore,
    OverclockHaste
};

enum class BotDifficulty : int {
    Practice = 0,
    Rookie = 1,
    Recruit = 2,
    Regular = 3,
    Duelist = 4,
    Veteran = 5,
    Nightmare = 6,
    COUNT = 7
};

inline const char* difficultyName(BotDifficulty d) {
    switch (d) {
        case BotDifficulty::Practice:  return "PRACTICE";
        case BotDifficulty::Rookie:    return "ROOKIE";
        case BotDifficulty::Recruit:   return "RECRUIT";
        case BotDifficulty::Regular:   return "REGULAR";
        case BotDifficulty::Duelist:   return "DUELIST";
        case BotDifficulty::Veteran:   return "VETERAN";
        case BotDifficulty::Nightmare: return "NIGHTMARE";
        default:                       return "REGULAR";
    }
}
inline bool isEasyDifficulty(BotDifficulty d) { return static_cast<int>(d) <= static_cast<int>(BotDifficulty::Recruit); }

enum class BotArchetype : int {
    Tactician = 0,
    Berserker = 1,
    Sniper = 2,
    SpeedDemon = 3,
    Juggernaut = 4
};

inline const char* archetypeName(BotArchetype a) {
    switch (a) {
        case BotArchetype::Tactician:  return "TACTICIAN";
        case BotArchetype::Berserker:  return "BERSERKER";
        case BotArchetype::Sniper:     return "SNIPER";
        case BotArchetype::SpeedDemon: return "SPEED DEMON";
        case BotArchetype::Juggernaut: return "JUGGERNAUT";
        default:                       return "GLADIATOR";
    }
}

enum class MedalType : int {
    None = 0,
    FirstBlood,
    DoubleKill,
    TripleKill,
    MultiKill,
    Airshot,
    CoreNuke,
    RailSnipe,
    SlideKill,
    BankShot,
    Revenge,
    Denied,
    FlagCapture,
    Unstoppable,
    Godlike,
    Headshot
};

enum class GameScreen : int {
    Title = 0,
    Customize = 1,
    Profile = 2,
    Options = 3,
    Servers = 4,
    IntroCinematic = 5,
    Playing = 6,
    Paused = 7,
    MatchOver = 8,
    Lobby = 9      // Multiplayer pre-match lobby (host configures, clients wait)
};

enum class NetRole : int {
    Offline = 0,
    Host = 1,
    Client = 2
};

enum class SoundId : int {
    PulseFire = 0,
    ShotgunFire,
    RocketFire,
    RocketExplode,
    RailFire,
    PlasmaFire,
    PlasmaBounce,
    LightningHum,
    FlakFire,
    FlakBounce,
    GrenadeFire,
    GrenadeBounce,
    IonLanceFire,
    NovaFire,
    NovaExplode,
    CoreNukeExplode,
    SlideStart,
    WallKick,
    PickupWeapon,
    PickupActive,
    ShieldActivate,
    ChronoDomeDrop,
    HitBeepLow,
    HitBeepMid,
    HitBeepHigh,
    KillConfirmPopup,
    AirshotChime,
    PhaseBlink,
    GravSlam,
    RepulsorReflect,
    ChronoStart,
    ChronoEnd,
    Jump,
    JumpPad,
    Teleport,
    PickupHealth,
    PickupArmor,
    PickupAmmo,
    PickupQuad,
    PlayerHurt,
    FragKill,
    FragDeath,
    SurgeAnnounce,
    CinematicIntroSting,
    // Spoken English Narrator / Announcer Voice Lines (WAV + fallback)
    AnnounceFight,
    AnnounceFirstBlood,
    AnnounceDoubleKill,
    AnnounceTripleKill,
    AnnounceMultiKill,
    AnnounceAirshot,
    AnnounceCoreNuke,
    AnnounceHeadshot,
    AnnounceSlideKill,
    AnnounceRevenge,
    AnnounceUnstoppable,
    AnnounceGodlike,
    AnnounceMatchPoint,
    AnnounceFlagTaken,
    AnnounceFlagCaptured,
    AnnounceFlagReturned,
    AnnounceVictory,
    AnnounceDefeat,
    // Spoken English CPU Personality Voice Lines + Player Taunt
    BotVoiceVex,
    BotVoiceKraken,
    BotVoiceNyx,
    BotVoiceVolt,
    BotVoiceTitan,
    PlayerTaunt,
    MenuClick,
    WeaponSwitch,
    COUNT
};

struct WeaponStats {
    const char* name;
    const char* shortName;
    float fireInterval;
    int damage;
    float splashRadius;
    float knockback;
    int ammoPerShot;
    int maxAmmo;
    int startAmmo;
    float projectileSpeed; // 0 = hitscan
    Vec3 accentColor;
};

inline const WeaponStats WEAPON_TABLE[static_cast<int>(WeaponType::COUNT)] = {
    {"VULCAN PULSE",    "SMG", 0.095f,13, 0.0f,   2.8f, 1, 160, 80,  0.0f, {0.88f, 0.92f, 0.45f}}, // [1] STARTER
    {"SCATTER-RIPPER",  "SHG", 0.68f, 11, 0.0f,  11.5f, 1,  36, 18,  0.0f, {1.00f, 0.65f, 0.25f}}, // [2] PICKUP
    {"HELLBORE RKT",    "RKT", 0.80f, 90, 4.6f,  17.0f, 1,  28, 12, 32.0f, {1.00f, 0.36f, 0.10f}}, // [3] PICKUP
    {"VOLT-RAIL",       "RLG", 1.28f, 82, 0.0f,  12.0f, 1,  18,  8,  0.0f, {0.76f, 0.28f, 1.00f}}, // [4] PICKUP
    {"CRYO-PLASMA",     "PLS", 0.12f, 19, 1.5f,   4.2f, 1, 100, 50, 40.0f, {0.15f, 0.92f, 1.00f}}, // [5] PICKUP
    {"ARC-LIGHTNING",   "ARC", 0.06f,  8, 0.0f,   4.8f, 1, 150, 75,  0.0f, {0.38f, 0.78f, 1.00f}}, // [6] PICKUP
    {"FLAK-SHREDDER",   "FLK", 0.76f, 18, 1.4f,   7.2f, 1,  30, 14, 34.0f, {1.00f, 0.52f, 0.12f}}, // [7] PICKUP
    {"LOBBER GRENADE",  "GRN", 0.78f, 94, 5.2f,  18.0f, 1,  24, 10, 23.0f, {0.42f, 1.00f, 0.28f}}, // [8] PICKUP
    {"THERMAL LANCE",   "ION", 0.42f, 38, 0.0f,   6.5f, 1,  48, 22,  0.0f, {1.00f, 0.78f, 0.18f}}, // [9] PICKUP
    {"SINGULARITY BFG", "NVA", 1.65f,120, 7.6f,  22.0f, 1,   6,  3, 17.5f, {1.00f, 0.18f, 0.62f}}, // [0] PICKUP
    {"DESERT EAGLE",    "DGL", 0.40f, 40, 0.0f,   6.0f, 1,  35, 21,  0.0f, {1.00f, 0.86f, 0.62f}}, // [Z] STARTER
    {"RIFT KATANA",     "SWD", 0.50f, 65, 0.0f,   9.0f, 0,   1,  1,  0.0f, {0.55f, 0.95f, 1.00f}}  // [X] STARTER
};

// Quick melee (mouse side button): short-range bash usable with any weapon
constexpr int   MELEE_DAMAGE   = 25;
constexpr float MELEE_RANGE    = 2.3f;
constexpr float MELEE_COOLDOWN = 0.65f;
constexpr float SWORD_RANGE    = 2.9f;
constexpr float HEADSHOT_ZONE  = 0.80f; // top 20% of the body counts as the head

// Fighter physical dimensions & movement
constexpr float FIGHTER_HALF_W       = 0.48f;
constexpr float FIGHTER_HEIGHT       = 1.85f;
constexpr float FIGHTER_SLIDE_HEIGHT = 1.15f;
constexpr float FIGHTER_EYE_H        = 1.56f;
constexpr float FIGHTER_SLIDE_EYE_H  = 0.90f;
constexpr float BASE_GRAVITY         = 24.0f;
constexpr float BASE_RUN_SPEED       = 11.4f;
constexpr float BASE_JUMP_SPEED      = 9.6f;
constexpr float STEP_HEIGHT          = 0.66f;

constexpr float CD_DASH            = 3.8f;
constexpr float DUR_DASH           = 0.08f;
constexpr float CD_ACTIVE_USE      = 1.2f;
constexpr float CD_SLIDE           = 0.65f;
constexpr float DUR_CHRONO_DOME    = 2.6f;
constexpr float RADIUS_CHRONO_DOME = 16.0f;
constexpr float DUR_SHIELD         = 4.0f;

// ============================================================================
// World / Map Structures
// ============================================================================

struct BoxBrush {
    Vec3 min;
    Vec3 max;
    TexId texTop = TexId::FloorTile;
    TexId texSide = TexId::ConcreteDark;
    TexId texBottom = TexId::CeilingPanel;
    Vec3 tint = {1.0f, 1.0f, 1.0f};
    float uvScale = 0.32f;
    bool emissive = false;
    bool solid = true;
    bool isHazardLava = false;
};

struct JumpPad {
    Vec3 pos;
    float radius = 1.45f;
    Vec3 launchVel;
};

struct Teleporter {
    Vec3 entryPos;
    float radius = 1.30f;
    Vec3 exitPos;
    float exitYaw = 0.0f;
    Vec3 color = {0.15f, 1.0f, 0.55f};
};

struct Pickup {
    PickupType type = PickupType::HealthSmall;
    Vec3 pos;
    bool active = true;
    float respawnTimer = 0.0f;
    float respawnDuration = 16.0f;
    bool isSurgeOnly = false;
};

struct SpawnPoint {
    Vec3 pos;
    float yaw = 0.0f;
    int team = 0; // 0 = neutral, 1 = RED base, 2 = BLUE base
};

struct NavLink {
    int target = -1;
    float cost = 1.0f;
    bool viaJumpPad = false;
    bool viaTeleporter = false;
    bool requiresJump = false;
};

struct NavNode {
    Vec3 pos;
    std::vector<NavLink> links;
};

struct StairRun {   // metadata recorded by the stair builders (used by tests / bots)
    Vec3 bottom;    // floor point just before the first step
    Vec3 top;       // point on the last step
};

struct ArenaMap {
    MapId id = MapId::Foundry;
    std::string name;
    std::vector<BoxBrush> brushes;
    std::vector<JumpPad> jumpPads;
    std::vector<Teleporter> teleporters;
    std::vector<Pickup> pickups;
    std::vector<SpawnPoint> spawns;
    std::vector<NavNode> navNodes;
    std::vector<StairRun> stairs;
    Vec3 ambientColor = {0.32f, 0.32f, 0.38f};
    Vec3 fogColor = {0.07f, 0.07f, 0.12f};
    float fogStart = 30.0f;
    float fogEnd = 108.0f;
    Vec3 mapMin = {-36.0f, -6.0f, -36.0f};
    Vec3 mapMax = {36.0f, 20.0f, 36.0f};
    float voidKillY = -12.0f;
    bool openSky = false;
    Vec3 skyHorizonColor = {0.10f, 0.12f, 0.24f};
    Vec3 skyZenithColor = {0.03f, 0.03f, 0.08f};
    // CTF Base Flag Positions (valid on all maps, primary on TwinBastions & ReactorRiftCTF!)
    bool isCtfMap = false;
    Vec3 redFlagPos = {0.0f, 0.0f, -26.0f};
    Vec3 blueFlagPos = {0.0f, 0.0f, 26.0f};
};

// ============================================================================
// CTF Flag State
// ============================================================================

struct FlagState {
    int team = 1; // 1 = RED flag, 2 = BLUE flag
    Vec3 homePos;
    Vec3 pos;
    int carrierId = -1; // -1 = not carried
    bool atHome = true;
    float dropReturnTimer = 0.0f; // auto-returns after 20s if dropped
};

// ============================================================================
// Mouse-Clickable UI Action IDs (Shared between Renderer & main.cpp)
// ============================================================================

enum UIAction : int {
    UIA_NONE = 0,
    // Title Screen
    UIA_PLAY_MATCH = 100,
    UIA_OPEN_CUSTOMIZE,
    UIA_OPEN_PROFILE,
    UIA_OPEN_OPTIONS,
    UIA_OPEN_SERVERS,
    UIA_QUIT_GAME,
    UIA_MAP_PREV,
    UIA_MAP_NEXT,
    UIA_BOTS_CYCLE,
    UIA_MODE_CYCLE,
    UIA_MUTATOR_CYCLE,
    UIA_DIFF_0,
    UIA_DIFF_1,
    UIA_DIFF_2,
    UIA_LIMIT_5,
    UIA_LIMIT_10,
    UIA_LIMIT_15,
    UIA_CHECK_UPDATE,
    // Customize Screen
    UIA_CUST_EDIT_NAME = 200,
    UIA_CUST_CHASSIS_BASE = 210,  // +0..5
    UIA_CUST_VISOR_BASE   = 220,  // +0..5
    UIA_CUST_ARMOR_BASE   = 230,  // +0..11
    UIA_CUST_VCOL_BASE    = 250,  // +0..11
    UIA_CUST_AURA_BASE    = 270,  // +0..3
    UIA_BACK_TITLE        = 299,
    // Options Screen
    UIA_OPT_FOV_DEC = 300,
    UIA_OPT_FOV_INC,
    UIA_OPT_SENS_DEC,
    UIA_OPT_SENS_INC,
    UIA_OPT_VSYNC,
    UIA_OPT_RES,
    UIA_OPT_BLOOM,
    UIA_OPT_COLOR,
    UIA_OPT_FILTER,
    UIA_OPT_HIGHVIS,
    UIA_OPT_MINIMAP,
    UIA_OPT_MUSIC,
    UIA_OPT_ANNOUNCER,
    UIA_OPT_FULLSCREEN,
    UIA_OPT_TAB_BASE = 320,      // +0..3 (GAME, VIDEO, AUDIO, CONTROLS)
    UIA_OPT_SFX_DEC = 330,
    UIA_OPT_SFX_INC,
    UIA_OPT_MUSVOL_DEC,
    UIA_OPT_MUSVOL_INC,
    UIA_OPT_ZOOMSENS_DEC,
    UIA_OPT_ZOOMSENS_INC,
    UIA_OPT_AUTOSWITCH,
    UIA_OPT_FLASH,
    UIA_OPT_TRACK,
    UIA_OPT_RESET_BINDS,
    UIA_OPT_BIND_BASE = 360,     // +0..BIND_COUNT-1
    // Servers Screen
    UIA_SRV_HOST = 400,
    UIA_SRV_EDIT_NAME,
    UIA_SRV_PLAYIT_TOGGLE,
    UIA_SRV_COPY_INVITE,
    UIA_SRV_EDIT_IP,
    UIA_SRV_JOIN_IP,
    UIA_SRV_PASTE_JOIN,
    UIA_SRV_ROW_BASE = 420, // +0..15

    UIA_LOBBY_START = 440,
    UIA_LOBBY_MAP_PREV,
    UIA_LOBBY_MAP_NEXT,
    UIA_LOBBY_BOTS_DEC,
    UIA_LOBBY_BOTS_INC,
    UIA_LOBBY_MODE,
    UIA_LOBBY_DIFF,
    UIA_LOBBY_LIMIT,
    UIA_LOBBY_MUTATOR,
    UIA_LOBBY_LEAVE,
    // Pause & MatchOver
    UIA_RESUME = 500,
    UIA_RESTART_MATCH,
    UIA_SKIP_INTRO
};

struct UIButton {
    float x = 0, y = 0, w = 0, h = 0;
    int action = UIA_NONE;
};

// ============================================================================
// Entities & Combat State
// ============================================================================

struct PlayerInput {
    float moveForward = 0.0f;
    float moveRight = 0.0f;
    float yawDelta = 0.0f;
    float pitchDelta = 0.0f;
    bool jumpHeld = false;
    bool jumpPressed = false;
    bool crouchHeld = false;
    bool crouchPressed = false;
    bool fireHeld = false;
    bool firePressed = false;
    bool zoomHeld = false;      // Hold RMB for smooth precision zoom!
    bool blinkPressed = false;  // Permanent Phase Dash [SHIFT]
    bool activePressed = false; // Limited-Use Active Pickup [E / F]
    bool tauntPressed = false;  // Quick-Taunt [V]
    bool meleePressed = false;  // Quick melee [Mouse side button]
    int weaponSelect = -1;      // 0..9, -1 = none
    int weaponWheel = 0;        // -1 / +1
    bool quickSwap = false;
};

struct Fighter {
    int id = 0;
    bool isBot = false;
    bool isRemoteHuman = false;
    int team = 0; // 0 = FFA, 1 = RED, 2 = BLUE
    BotArchetype archetype = BotArchetype::Tactician;
    std::string name = "PLAYER";
    CharacterConfig custom;
    Vec3 accentColor = {0.12f, 0.90f, 1.00f};

    Vec3 pos = {0.0f, 0.5f, 0.0f};
    Vec3 vel = {0.0f, 0.0f, 0.0f};
    float yaw = 0.0f;
    float pitch = 0.0f;

    bool onGround = false;
    float timeOffGround = 0.0f;
    bool alive = true;
    float respawnTimer = 0.0f;

    // Fluid Movement: Power-Slide, Wall-Kick, Air-Turn Shake, RMB Zoom
    bool isSliding = false;
    float slideTimer = 0.0f;
    float slideCooldown = 0.0f;
    Vec3 slideDir = {0.0f, 0.0f, -1.0f};
    float eyeHeightCurrent = FIGHTER_EYE_H;
    int wallKicksLeft = 2;
    float wallKickCooldown = 0.0f;
    float wallKickRoll = 0.0f;
    float airTurnShake = 0.0f;
    float airTurnPhase = 0.0f;
    float zoomFactor = 0.0f; // 0..1 smooth RMB zoom

    int health = 100;
    int armor = 50;
    int shieldHP = 0;
    float shieldTimer = 0.0f;
    int frags = 0;
    int deaths = 0;
    int lastKilledById = -1;

    WeaponType weapon = WeaponType::PulseRifle;
    WeaponType prevWeapon = WeaponType::PulseRifle;
    // ONLY PulseRifle [1] unlocked on spawn — Shotgun [2] through BFG [0] are map pickups!
    std::array<bool, static_cast<int>(WeaponType::COUNT)> hasWeapon = {
        true, false, false, false, false, false, false, false, false, false, true, true
    };
    std::array<int, static_cast<int>(WeaponType::COUNT)> ammo = {
        80, 0, 0, 0, 0, 0, 0, 0, 0, 0, 21, 1
    };
    float meleeCooldown = 0.0f;
    float meleeAnim = 0.0f;   // 1 -> 0 quick-melee / sword swing animation
    int headshots = 0;      // headshot kills
    int headshotHits = 0;   // headshot hits (drives client hit markers)
    bool autoSwitchPickup = true; // switch to newly picked-up weapons
    float fireCooldown = 0.0f;
    float weaponSwitchAnim = 0.0f;
    float weaponRecoil = 0.0f;
    float muzzleFlashTimer = 0.0f;

    bool lightningActive = false;
    Vec3 lightningEnd = {0.0f, 0.0f, 0.0f};

    // Permanent Phase Dash
    float blinkCooldown = 0.0f;
    float blinkActiveTimer = 0.0f;

    // Limited-Use Pickable Active Ability
    ActiveAbilityType heldActive = ActiveAbilityType::None;
    int activeCharges = 0;
    float activeUseCooldown = 0.0f;
    bool  isSlamming = false;
    float repulsorFlash = 0.0f;

    // Powerups, Taunts, Multi-Kills & Feedback
    float quadTimer = 0.0f;
    float hitFlashTimer = 0.0f;
    float hurtFlashTimer = 0.0f;
    Vec3  lastHurtDir = {0.0f, 0.0f, -1.0f};
    float jumpPadCooldown = 0.0f;
    float teleportCooldown = 0.0f;
    float lavaTickTimer = 0.0f;
    float bobPhase = 0.0f;
    float strafeRoll = 0.0f;
    float animWalkPhase = 0.0f;
    float multiKillWindow = 0.0f;
    int   multiKillCount = 0;
    float tauntCooldown = 0.0f;
    float tauntBubbleTimer = 0.0f;
    std::string tauntText;

    // Telemetry / Stats
    int shotsFired = 0;
    int shotsHit = 0;
    int damageDealt = 0;
    int airshots = 0;
    int directRockets = 0;
    int railHits = 0;
    int medalsEarned = 0;
    int flagCaptures = 0;
    int xpEarnedMatch = 0;
    float peakSpeedUPS = 0.0f;
    int killStreak = 0;

    Vec3 eyePos() const { return {pos.x, pos.y + eyeHeightCurrent, pos.z}; }
    Vec3 centerPos() const {
        float h = isSliding ? FIGHTER_SLIDE_HEIGHT : FIGHTER_HEIGHT;
        return {pos.x, pos.y + h * 0.5f, pos.z};
    }
};

struct ChronoDome {
    int ownerId = 0;
    Vec3 pos;
    float radius = RADIUS_CHRONO_DOME;
    float life = DUR_CHRONO_DOME;
    float maxLife = DUR_CHRONO_DOME;
    Vec3 color = {0.72f, 0.28f, 1.00f};
};

struct Projectile {
    int ownerId = 0;
    WeaponType type = WeaponType::Rocket;
    Vec3 pos;
    Vec3 vel;
    float radius = 0.22f;
    float life = 5.0f;
    int bouncesLeft = 0;
    float gravityScale = 0.0f;
    float zapTimer = 0.0f;
    bool boostedQuad = false;
    bool reflected = false;
};

struct RailBeam {
    Vec3 start;
    Vec3 end;
    Vec3 color;
    float life = 0.85f;
    float maxLife = 0.85f;
};

struct LightningArc {
    Vec3 start;
    Vec3 end;
    Vec3 color;
    float life = 0.10f;
    float maxLife = 0.10f;
};

struct ShockwaveRing {
    Vec3 pos;
    Vec3 normal = {0.0f, 1.0f, 0.0f};
    Vec3 color;
    float radius = 0.3f;
    float maxRadius = 6.5f;
    float life = 0.4f;
    float maxLife = 0.4f;
};

struct Particle {
    Vec3 pos;
    Vec3 vel;
    Vec3 color;
    float size = 0.15f;
    float life = 0.5f;
    float maxLife = 0.5f;
    float gravityScale = 0.4f;
};

struct Gib {
    Vec3 pos;
    Vec3 vel;
    Vec3 rot;
    Vec3 angVel;
    Vec3 color;
    Vec3 scale = {0.22f, 0.22f, 0.22f};
    float life = 5.0f;
};

struct DynamicLight {
    Vec3 pos;
    Vec3 color;
    float radius = 8.0f;
    float intensity = 1.0f;
};

struct FeedEvent {
    std::string text;
    Vec3 color = {1.0f, 1.0f, 1.0f};
    float timer = 4.8f;
};

struct KillPopup {
    std::string victimName;
    std::string weaponShort;
    std::string medalLabel;
    Vec3 medalColor = {1.0f, 0.85f, 0.20f};
    MedalType medal = MedalType::None;
    float timer = 0.0f;
    float maxTimer = 2.6f;
    int killNumber = 0;
    int xpBonus = 100;
};

struct ChatLine {
    std::string name;
    std::string text;
    Vec3 color = {1.0f, 1.0f, 1.0f};
    float timer = 10.0f;
};

struct SoundRequest {
    SoundId id;
    float volume = 1.0f;
    float pitch = 1.0f;
    float pan = 0.0f;
};

struct BotBrain {
    int currentGoalNode = -1;
    std::vector<int> path;
    int pathIndex = 0;
    float repathTimer = 0.0f;
    float strafeDir = 1.0f;
    float strafeSwitchTimer = 0.0f;
    float reactionTimer = 0.0f;
    float quipCooldown = 0.0f;
    float stuckTimer = 0.0f;
    Vec3 lastCheckPos = {0.0f, 0.0f, 0.0f};
    int targetFighterId = 0;
    Vec3 lastSeenTargetPos = {0.0f, 0.0f, 0.0f};
    float timeSinceSawTarget = 99.0f;
    float aimYaw = 0.0f;
    float aimPitch = 0.0f;
    float bhopTimer = 0.0f;
    std::string currentStateLabel = "PATROL";
};

struct ServerInfo {
    std::string name;
    std::string ip;
    uint16_t port = 27960;
    MapId mapId = MapId::Foundry;
    int playerCount = 1;
    int maxPlayers = 8;
    int pingMs = 0;
    bool isLan = true;
    float lastSeenTime = 0.0f;
};

// Rebindable controls. Codes: SDL scancode, or BIND_MOUSE_BASE + SDL mouse button.
enum BindAction : int {
    BIND_FORWARD = 0, BIND_BACK, BIND_LEFT, BIND_RIGHT,
    BIND_JUMP, BIND_CROUCH, BIND_DASH, BIND_ABILITY, BIND_MELEE,
    BIND_QUICKSWAP, BIND_TAUNT, BIND_CHAT, BIND_DEAGLE, BIND_SWORD, BIND_ZOOM,
    BIND_COUNT
};
constexpr int BIND_MOUSE_BASE = 1000;
inline const char* bindActionName(int a) {
    static const char* names[BIND_COUNT] = {
        "MOVE FORWARD", "MOVE BACK", "STRAFE LEFT", "STRAFE RIGHT",
        "JUMP", "CROUCH / SLIDE", "PHASE DASH", "USE ABILITY", "QUICK MELEE",
        "QUICK SWAP", "TAUNT", "CHAT", "DESERT EAGLE", "RIFT KATANA", "ZOOM (HOLD)"
    };
    return (a >= 0 && a < BIND_COUNT) ? names[a] : "?";
}

// PS2 Options + Max FPS VSync Control + FOV + Audio
struct RenderSettings {
    int resPreset = 1;           // 0: 854x480, 1: 960x540, 2: 1280x720
    bool ps2Bloom = true;        // F2
    int ps2ColorMode = 0;        // F3: 0=CLEAN, 1=VIVID, 2=CRT 480P
    bool bilinearFilter = true;  // F5
    bool enemyHighVis = true;    // F6
    bool showMinimap = true;     // F4
    bool vsyncEnabled = false;   // OFF by default for MAXIMUM FPS!
    float baseFovDeg = 100.0f;   // 75..120 adjustable in Options!
    float mouseSens = 0.0022f;
    bool musicEnabled = true;
    bool announcerEnabled = true;
    bool fullscreen = false;
    float sfxVolume = 0.8f;         // 0..1
    float musicVolume = 0.6f;       // 0..1
    float zoomSensMult = 0.56f;     // mouse sensitivity multiplier while zoomed (RMB)
    bool autoSwitchOnPickup = true; // switch to a newly picked-up weapon
    bool reducedFlash = true;       // softer muzzle flashes / screen flashes (photosensitivity)
    int musicTrack = 0;             // 0 = auto (per map), 1..N fixed track
    std::array<int, BIND_COUNT> binds{}; // see BindAction; filled with defaults by resetBinds()
};

struct GameState {
    GameScreen screen = GameScreen::Title;
    GameScreen optionsReturnScreen = GameScreen::Title;
    NetRole netRole = NetRole::Offline;
    int localPlayerId = 0;

    BotDifficulty difficulty = BotDifficulty::Regular;
    BattleMode battleMode = BattleMode::FreeForAll;
    MutatorMode mutatorMode = MutatorMode::Off;
    MapId selectedMap = MapId::Foundry;
    int botCount = 3; // 0, 1, 3, or 5 bots
    int fragLimit = 10;
    int ctfCaptureLimit = 3;

    // Player customization + persistent XP/Levels/Stats
    CharacterConfig playerProfile;
    ProfileStats profileStats;
    bool leveledUpThisMatch = false;

    // Pre-match Intro Cinematic
    float introTimer = 0.0f;
    float introDuration = 4.2f;
    int   introLastCountdown = 4;

    // Multiplayer / Playit.gg / Git Updater UI state
    std::string serverNameInput = "RIFTFRAG ARENA";
    std::string lobbyServerName;   // name shown in the lobby (host: own name, client: from host)
    std::string lobbyAddrText;     // host only: LAN addresses friends can type to join
    std::string connectIpInput = "127.0.0.1:27960";
    uint16_t netPort = 27960;
    int selectedServerIdx = 0;
    bool editingText = false;
    std::string netStatusMsg;
    std::string playitInviteAddr; // e.g. "riftfrag.gl.at.ply.gg:12345"
    bool playitRunning = false;
    int currentPingMs = 0;
    std::string updateStatusMsg;
    std::vector<ServerInfo> discoveredServers;

    // Capture The Flag State
    FlagState flags[2];   // [0] = RED flag (team 1), [1] = BLUE flag (team 2)
    int teamScore[2] = {0, 0}; // [0] = RED caps, [1] = BLUE caps

    ArenaMap map;
    Fighter player;
    std::vector<Fighter> bots;
    std::vector<BotBrain> botBrains;

    std::vector<Projectile> projectiles;
    std::vector<ChronoDome> chronoDomes;
    std::vector<RailBeam> railBeams;
    std::vector<LightningArc> lightningArcs;
    std::vector<ShockwaveRing> shockwaves;
    std::vector<Particle> particles;
    std::vector<Gib> gibs;
    std::vector<DynamicLight> tempLights;
    std::vector<FeedEvent> feed;
    std::vector<SoundRequest> soundQueue;

    // Match timers, Mutator & Dynamic Music Intensity
    float matchTime = 0.0f;
    float titleOrbitAngle = 0.0f;
    float surgeCooldown = 28.0f;
    MutatorType activeMutator = MutatorType::None;
    float mutatorTimer = 0.0f;
    bool firstBloodDone = false;
    bool matchPointAnnounced = false;
    float musicIntensity = 0.0f; // 0..1 drives overdrive synth & arena lighting!

    // Chat (online + bot banter)
    std::vector<ChatLine> chat;
    bool chatOpen = false;
    int optionsTab = 0;          // 0 GAME, 1 VIDEO, 2 AUDIO, 3 CONTROLS
    int rebindingAction = -1;  // Options > Controls: waiting for a key/button
    bool rebindArmed = false;  // ignore the click that started the rebind
    std::array<std::string, BIND_COUNT> bindNames; // display names (filled by main)
    uint32_t chatSeq = 0;   // increments on every pushChat (host relays new lines)
    std::string chatInput;
    std::vector<std::string> outgoingChat;
    std::string musicTrackName;   // lines typed locally, consumed by NetManager
    float botChatTimer = 9.0f;

    // Arena Tour (5-map points run)
    int tourRound = 0;                      // 0-based index into the tour
    bool tourFinished = false;
    std::vector<std::pair<std::string, int>> tourPoints; // name -> points (sorted for display)
    std::vector<std::pair<std::string, int>> tourRoundResult; // last round: name -> points earned

    // HUD transient feedback & Kill Popup
    float headshotMarkerTimer = 0.0f;
    float hitmarkerTimer = 0.0f;
    bool  hitmarkerKill = false;
    KillPopup killPopup;
    std::string centerBanner;
    Vec3 centerBannerColor = {1.0f, 0.85f, 0.2f};
    float centerBannerTimer = 0.0f;
    float screenShake = 0.0f;
    bool playerInsideEnemyChrono = false;

    bool playerWon = false;
    std::string winnerName = "PLAYER";
    uint32_t rngState = 0x99F4A61Du;

    Fighter* getFighterById(int fid) {
        if (player.id == fid) return &player;
        for (auto& b : bots) {
            if (b.id == fid) return &b;
        }
        return nullptr;
    }

    const Fighter* getFighterById(int fid) const {
        if (player.id == fid) return &player;
        for (const auto& b : bots) {
            if (b.id == fid) return &b;
        }
        return nullptr;
    }

    bool areEnemies(const Fighter& a, const Fighter& b) const {
        if (a.id == b.id) return false;
        if (battleMode == BattleMode::CaptureTheFlag) {
            return a.team != b.team; // RED (1) vs BLUE (2)
        }
        if (battleMode == BattleMode::VsTeamBots) {
            return a.isBot != b.isBot;
        }
        return true;
    }

    float rand01() {
        uint32_t x = rngState;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        rngState = x;
        return static_cast<float>(x & 0x00FFFFFFu) / static_cast<float>(0x01000000u);
    }

    float randRange(float lo, float hi) {
        return lo + (hi - lo) * rand01();
    }

    void pushSound(SoundId id, float vol = 1.0f, float pitch = 1.0f, float pan = 0.0f) {
        soundQueue.push_back({id, vol, pitch, pan});
    }

    void pushChat(const std::string& who, const std::string& text, const Vec3& col = {0.9f, 0.95f, 1.0f}) {
        chat.push_back({who, text, col, 10.0f});
        ++chatSeq;
        if (chat.size() > 8) chat.erase(chat.begin());
    }

    void pushFeed(const std::string& msg, const Vec3& col = {0.95f, 0.95f, 0.95f}) {
        feed.push_back({msg, col, 5.0f});
        if (feed.size() > 6) {
            feed.erase(feed.begin());
        }
    }

    void setBanner(const std::string& msg, const Vec3& col = {1.0f, 0.85f, 0.2f}, float dur = 2.4f) {
        centerBanner = msg;
        centerBannerColor = col;
        centerBannerTimer = dur;
    }

    void triggerKillPopup(const std::string& victim, const std::string& wepShort,
                          MedalType medal, const std::string& medalText, const Vec3& medalCol,
                          int fragsNow, int xpGain = 100) {
        killPopup.victimName = victim;
        killPopup.weaponShort = wepShort;
        killPopup.medal = medal;
        killPopup.medalLabel = medalText;
        killPopup.medalColor = medalCol;
        killPopup.timer = killPopup.maxTimer;
        killPopup.killNumber = fragsNow;
        killPopup.xpBonus = xpGain;
    }
};

} // namespace rf
