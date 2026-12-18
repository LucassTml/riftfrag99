#pragma once

#include "game_types.h"
#include <vector>

namespace rf {

// Resets a bot's internal AI brain state.
void resetBotBrain(BotBrain& brain);

// Updates a single bot (by index into gs.bots / gs.botBrains) for the current tick:
// A* 3D nav traversal, weapon & item hunting (all 7 weapons!), FFA or Team-Hunt targeting,
// predictive aiming, strafing, CTRL power-slides, abilities, and retro quips.
PlayerInput updateBotAI(GameState& gs, int botIndex, float dt);

// Convenience helper returning inputs for all active bots in gs.bots.
std::vector<PlayerInput> updateAllBotsAI(GameState& gs, float dt);

// Bot chat: periodic jokes/banter and replies to human chat lines (run on offline games and on the host).
void updateBotChat(GameState& gs, float dt);

} // namespace rf
