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

    bool startPlayitTunnel(GameState& gs);
    void stopPlayitTunnel(GameState& gs);
    void pollPlayitTunnel(GameState& gs);

    static void parseInviteLink(const std::string& raw, std::string& outHost, uint16_t& outPort);

    // Host admin helper: kick a connected client by callsign (returns true if kicked)
    bool kickClientByName(GameState& gs, const std::string& name);

    void hostPreSim(GameState& gs, std::vector<PlayerInput>& otherInputs, float dt);
    void hostPostSim(GameState& gs, float dt);

    // Client tick: runs 120 Hz client-side movement prediction + quiet server reconciliation!
    bool clientUpdate(GameState& gs, const PlayerInput& localInput, float dt);

    NetRole role() const;
    int connectedClientCount() const;
    int estimatedPingMs() const;
    std::string statusText() const;
    std::string hostAddressText() const;

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

} // namespace rf
