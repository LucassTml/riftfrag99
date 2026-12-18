#pragma once

#include "game_types.h"
#include <vector>
#include <string>

namespace rf {

class NetManager {
public:
    NetManager();
    ~NetManager();

    bool initSockets();
    void shutdown();

    bool startHost(GameState& gs, uint16_t port, const std::string& serverName);
    bool connectToServer(GameState& gs, const std::string& ip, uint16_t port);
    void disconnect(GameState& gs);

    void startDiscovery();
    void pollDiscovery(GameState& gs, float dt);

    // Built-in 1-click playit.gg tunnel integration for effortless Internet hosting!
    bool startPlayitTunnel(GameState& gs);
    void stopPlayitTunnel(GameState& gs);
    void pollPlayitTunnel(GameState& gs);

    // Strip optional "riftfrag://" invite prefix and parse host:port cleanly
    static void parseInviteLink(const std::string& raw, std::string& outHost, uint16_t& outPort);

    void hostPreSim(GameState& gs, std::vector<PlayerInput>& otherInputs, float dt);
    void hostPostSim(GameState& gs, float dt);

    bool clientUpdate(GameState& gs, const PlayerInput& localInput, float dt);

    NetRole role() const;
    int connectedClientCount() const;
    int estimatedPingMs() const;
    std::string statusText() const;
    // Host only: this PC's LAN addresses with port, e.g. "192.168.0.33:27960" (refreshed on call)
    std::string hostAddressText() const;

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

} // namespace rf
