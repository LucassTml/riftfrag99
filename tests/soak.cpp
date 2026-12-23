// Headless soak test: plays bot matches in every mode on one map (or all of them) and checks that
// nothing breaks over time. Needs no SDL, window or sound.
//
//   soak            all maps, 60 simulated seconds per mode
//   soak 3 120      map 3 only, 120 simulated seconds per mode (run one process per map to go faster)

#include "bot_ai.h"
#include "map_arena.h"
#include "physics.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

using namespace rf;

namespace {

bool finite(const Vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

std::string checkFighter(const Fighter& f) {
    if (!finite(f.pos) || !finite(f.vel) || !std::isfinite(f.yaw) || !std::isfinite(f.pitch)) return "not a number";
    if (f.alive && length(f.pos) > 400.0f) return "left the map";
    if (f.alive && length(f.vel) > 250.0f) return "absurd speed";
    if (f.alive && f.health <= 0) return "alive with no health";
    if (f.health > 400 || f.armor > 400 || f.armor < 0) return "health/armor out of range";
    for (int a : f.ammo) if (a < 0) return "negative ammo";
    return "";
}

bool playMode(MapId map, BattleMode mode, MutatorMode mutator, BotDifficulty diff, float seconds) {
    GameState gs;
    gs.selectedMap = map;
    gs.map = buildArenaMap(map);
    gs.battleMode = mode;
    gs.mutatorMode = mutator;
    gs.difficulty = diff;
    gs.botCount = 5;
    gs.fragLimit = 15;
    initMatch(gs);
    for (auto& br : gs.botBrains) resetBotBrain(br);
    gs.screen = GameScreen::Playing;
    gs.introTimer = 0.0f;

    const std::string label = gs.map.name + " / " + battleModeName(mode) + " / " + mutatorModeName(mutator);
    const int ticks = static_cast<int>(seconds / FIXED_SIM_DT);
    int matches = 0;
    float travelled = 0.0f;
    size_t mostParticles = 0;
    std::vector<Vec3> prev(gs.bots.size());

    for (int t = 0; t < ticks; ++t) {
        PlayerInput in;
        in.moveForward = gs.randRange(-0.3f, 1.0f);
        in.moveRight = gs.randRange(-1.0f, 1.0f);
        in.yawDelta = gs.randRange(-0.08f, 0.10f);
        in.jumpPressed = in.jumpHeld = gs.rand01() < 0.03f;
        in.crouchPressed = in.crouchHeld = gs.rand01() < 0.02f;
        in.fireHeld = in.firePressed = gs.rand01() < 0.5f;
        in.blinkPressed = gs.rand01() < 0.01f;
        in.activePressed = gs.rand01() < 0.01f;
        in.meleePressed = gs.rand01() < 0.01f;
        if (gs.rand01() < 0.01f) in.weaponSelect = static_cast<int>(gs.rand01() * WEAPON_COUNT);

        auto bots = updateAllBotsAI(gs, FIXED_SIM_DT);
        updateGameSimulation(gs, in, bots, FIXED_SIM_DT);
        gs.soundQueue.clear();

        std::string bad = checkFighter(gs.player);
        for (size_t i = 0; i < gs.bots.size() && bad.empty(); ++i) {
            bad = checkFighter(gs.bots[i]);
            const float step = length(gs.bots[i].pos - prev[i]);
            if (gs.bots[i].alive && step < 2.0f) travelled += step;
            prev[i] = gs.bots[i].pos;
        }
        if (bad.empty() && gs.projectiles.size() > 2000) bad = "projectiles piling up";
        mostParticles = std::max(mostParticles, gs.particles.size());
        if (bad.empty() && mostParticles > 50000) bad = "particles piling up";
        if (!bad.empty()) {
            std::printf("[SOAK] FAIL %s at %.1fs: %s\n", label.c_str(), t * FIXED_SIM_DT, bad.c_str());
            return false;
        }

        if (gs.screen == GameScreen::MatchOver) {
            ++matches;
            initMatch(gs);
            for (auto& br : gs.botBrains) resetBotBrain(br);
            gs.screen = GameScreen::Playing;
            gs.introTimer = 0.0f;
        }
    }

    const float perBot = travelled / static_cast<float>(std::max<size_t>(1, gs.bots.size())) / seconds;
    std::printf("[SOAK] ok   %-62s finished=%d botSpeed=%.1fm/s\n", label.c_str(), matches, perBot);
    if (perBot < 0.5f) {
        std::printf("[SOAK] FAIL %s: bots barely move\n", label.c_str());
        return false;
    }
    return true;
}

} // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const int only = argc > 1 ? std::atoi(argv[1]) : -1;
    const float seconds = argc > 2 ? static_cast<float>(std::atof(argv[2])) : 60.0f;
    int failures = 0;
    for (int m = 0; m < static_cast<int>(MapId::COUNT); ++m) {
        if (only >= 0 && m != only) continue;
        for (int mode = 0; mode < static_cast<int>(BattleMode::COUNT); ++mode) {
            const BattleMode bm = static_cast<BattleMode>(mode);
            if (isCtfMode(bm) && !isCtfOnlyMap(static_cast<MapId>(m))) continue;
            const auto mutator = static_cast<MutatorMode>((m + mode) % static_cast<int>(MutatorMode::COUNT));
            const auto diff = static_cast<BotDifficulty>((m * 3 + mode) % static_cast<int>(BotDifficulty::COUNT));
            if (!playMode(static_cast<MapId>(m), bm, mutator, diff, seconds)) ++failures;
        }
    }
    std::printf("[SOAK] %s\n", failures ? "FAILED" : "PASS");
    return failures ? 1 : 0;
}
