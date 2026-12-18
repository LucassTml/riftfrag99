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
    void setVolumes(float sfx, float music);   // 0..1 each
    void setMusicTrack(int song);              // switches on the next 4-bar loop
    static int songCount();
    static const char* songName(int song);

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

} // namespace rf
