#pragma once

#include "game_types.h"
#include <string>

namespace rf {

class Renderer {
public:
    Renderer() = default;
    ~Renderer();

    bool init(int windowW, int windowH);
    void shutdown();

    void uploadMap(const ArenaMap& map);

    // Track mouse cursor position for hover highlights & pixel-exact clickable UI buttons!
    void setMousePos(float mx, float my);
    int hitTestButton(float mx, float my) const;

    void renderFrame(const GameState& gs, const RenderSettings& settings, int windowW, int windowH, float fps);

    bool saveScreenshotPPM(const std::string& path, int windowW, int windowH);

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

} // namespace rf
