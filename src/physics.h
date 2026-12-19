#pragma once

#include "game_types.h"
#include <vector>

namespace rf {

void initMatch(GameState& gs);
void respawnFighter(GameState& gs, Fighter& f);

// Pure movement + collision + slide + wall-ride/wall-jump + grapple step for a single fighter.
// Used BOTH by authoritative simulation AND by Client-Side Prediction in net.cpp (at 120 Hz)!
void simulateFighterMovementOnly(const ArenaMap& map, Fighter& f, const PlayerInput& in,
                                 float dt, float gravScale, float speedMult);

void updateGameSimulation(GameState& gs, const PlayerInput& playerIn,
                          const std::vector<PlayerInput>& otherInputs, float dt);

float computeAudioPan(const Fighter& listener, const Vec3& soundPos);
SoundId botVoiceForArchetype(BotArchetype arch);

} // namespace rf
