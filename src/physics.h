#pragma once

#include "game_types.h"
#include <vector>

namespace rf {

// Initializes or resets a full match (applies playerProfile, spawns bots, resets weapons/pickups/intro cinematic).
void initMatch(GameState& gs);

// Spawns (or respawns) a fighter at the safest spawn point farthest from living enemies.
void respawnFighter(GameState& gs, Fighter& f);

// Advances combat, Quake movement + CTRL power-slides + air-turn shake,
// all 10 weapons, permanent Phase Dash + limited-use Active Pickups, localized Chrono Domes,
// kill medals/announcer/popups, optional MutatorMode, and multi-fighter simulation.
void updateGameSimulation(GameState& gs, const PlayerInput& playerIn,
                          const std::vector<PlayerInput>& otherInputs, float dt);

// Computes spatial stereo pan (-1..+1) from player ears to a 3D world position.
float computeAudioPan(const Fighter& listener, const Vec3& soundPos);

// Helper to map BotArchetype to its distinct synthesized voice bark SoundId.
SoundId botVoiceForArchetype(BotArchetype arch);

} // namespace rf
