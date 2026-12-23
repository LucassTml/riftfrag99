#pragma once

#include "game_types.h"
#include <vector>

namespace rf {

void initMatch(GameState& gs);

// End-of-match map vote. setupMapVote picks the choices (the same map first),
// updateMapVote counts the humans' votes and returns the winning map when the vote is over (-1 while running).
void setupMapVote(GameState& gs);
int updateMapVote(GameState& gs, float dt, bool forceEnd = false);
void respawnFighter(GameState& gs, Fighter& f);

// Enters or leaves spectator mode. Leaving waits out a normal respawn. Returns false when not allowed
// (eliminated in Last Man Standing).
bool setSpectator(GameState& gs, Fighter& f, bool on);

// Adds the finished match (gs.player's score and XP) to the saved career stats.
void recordMatchResult(GameState& gs, bool playerWon);

// Pure movement + collision + slide + wall-ride/wall-jump + grapple step for a single fighter.
// Used BOTH by authoritative simulation AND by Client-Side Prediction in net.cpp (at 120 Hz)!
void simulateFighterMovementOnly(const ArenaMap& map, Fighter& f, const PlayerInput& in,
                                 float dt, float gravScale, float speedMult);

// Host only: runs exactly one 120 Hz command sent by a joined player (movement, weapons, abilities).
void runNetFighterCommand(GameState& gs, Fighter& f, const PlayerInput& in, float dt);

// Client only: applies a weapon switch locally right away (the host confirms it afterwards).
void predictWeaponSwitch(GameState& gs, Fighter& f, const PlayerInput& in);

void updateGameSimulation(GameState& gs, const PlayerInput& playerIn,
                          const std::vector<PlayerInput>& otherInputs, float dt);

float computeAudioPan(const Fighter& listener, const Vec3& soundPos);
SoundId botVoiceForArchetype(BotArchetype arch);

} // namespace rf
