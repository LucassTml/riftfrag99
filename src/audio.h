#pragma once

#include "game_types.h"

namespace rf {

class AudioEngine {
public:
    AudioEngine() = default;
    ~AudioEngine();

    bool init();
    void shutdown();

    void play(const SoundRequest& req);
    void flushQueue(GameState& gs);
    void setMusicEnabled(bool enabled);
    void setAnnouncerEnabled(bool enabled);
    void setTimeWarpFactor(float factor);
    void setMusicIntensity(float intensity); // 0.0..1.0 overdrive momentum music!

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

} // namespace rf
