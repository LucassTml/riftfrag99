// Multiplayer tests over loopback: a real host against real clients, hand-made packets and noise.
// Needs no SDL, window or sound.
//
//   net_tests            every test
//   net_tests speed xp   only these (each uses its own port, so they can run side by side)

#include "bot_ai.h"
#include "map_arena.h"
#include "net.h"
#include "physics.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
  #ifndef NOMINMAX
    #define NOMINMAX
  #endif
  #include <winsock2.h>
  #include <ws2tcpip.h>
  using Sock = SOCKET;
  using SockLen = int;
#else
  #include <arpa/inet.h>
  #include <fcntl.h>
  #include <netinet/in.h>
  #include <sys/socket.h>
  #include <unistd.h>
  using Sock = int;
  using SockLen = socklen_t;
#endif

using namespace rf;
using Bytes = std::vector<uint8_t>;

namespace {

int failures = 0;
void check(bool ok, const std::string& what) {
    std::printf("[NET] %s %s\n", ok ? "ok  " : "FAIL", what.c_str());
    if (!ok) ++failures;
}
void nap(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

// ---------------------------------------------------------------- hand-made peers

template <typename T> void put(Bytes& b, T v) {
    const auto* p = reinterpret_cast<const uint8_t*>(&v);
    b.insert(b.end(), p, p + sizeof(v));
}
void putText(Bytes& b, const std::string& s, size_t width) {
    for (size_t i = 0; i < width; ++i) b.push_back(i < s.size() && i + 1 < width ? static_cast<uint8_t>(s[i]) : 0);
}
Bytes packet(uint8_t type) { return {'R', 'F', '9', 'C', type}; }

enum : uint8_t { JOIN_REQ = 2, JOIN_ACK = 3, INPUT = 4, SNAPSHOT = 5, DISCONNECT = 6, CHAT = 7 };
constexpr uint16_t TOGGLE_SPECTATE = 1u << 13;

struct RawPeer {
    Sock sock;
    sockaddr_in to{};
    sockaddr_in from{};
    uint32_t seq = 0;
    uint32_t acked = 0; // newest input step the host says it has simulated
    Bytes lastSnapshot, lastJoinAck;

    explicit RawPeer(uint16_t hostPort, uint16_t bindPort = 0) {
        sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        sockaddr_in me{};
        me.sin_family = AF_INET;
        me.sin_port = htons(bindPort);
        inet_pton(AF_INET, "127.0.0.1", &me.sin_addr);
        bind(sock, reinterpret_cast<sockaddr*>(&me), sizeof(me));
        to = me;
        to.sin_port = htons(hostPort);
#ifdef _WIN32
        u_long on = 1;
        ioctlsocket(sock, FIONBIO, &on);
#else
        fcntl(sock, F_SETFL, O_NONBLOCK);
#endif
    }
    ~RawPeer() {
#ifdef _WIN32
        closesocket(sock);
#else
        close(sock);
#endif
    }
    RawPeer(const RawPeer&) = delete;
    RawPeer& operator=(const RawPeer&) = delete;

    void send(const Bytes& b) {
        sendto(sock, reinterpret_cast<const char*>(b.data()), static_cast<int>(b.size()), 0,
               reinterpret_cast<sockaddr*>(&to), sizeof(to));
    }
    bool receive(Bytes& out) {
        out.resize(4096);
        SockLen len = sizeof(from);
        const auto n = recvfrom(sock, reinterpret_cast<char*>(out.data()), static_cast<int>(out.size()), 0,
                                reinterpret_cast<sockaddr*>(&from), &len);
        if (n <= 0) return false;
        out.resize(static_cast<size_t>(n));
        return true;
    }
    void join(const std::string& name, const std::string& password = "") {
        Bytes b = packet(JOIN_REQ);
        putText(b, NET_PROTOCOL_VERSION, 12);
        putText(b, name, 16);
        b.insert(b.end(), 8, 0);  // looks
        put<uint64_t>(b, 0);      // skins
        b.push_back(1);
        putText(b, password, 16);
        send(b);
    }
    void sendSteps(int count, uint16_t buttons = 0) {
        seq += static_cast<uint32_t>(count);
        Bytes b = packet(INPUT);
        put<uint32_t>(b, seq);
        put<uint32_t>(b, 1);
        put<uint32_t>(b, 0);
        put<uint16_t>(b, 20);
        b.push_back(static_cast<uint8_t>(count));
        for (int i = 0; i < count; ++i) {
            put<uint16_t>(b, i == 0 ? buttons : uint16_t(0));
            put<int8_t>(b, 100); // forward
            put<int8_t>(b, 0);
            put<int16_t>(b, 0);
            put<int16_t>(b, 0);
            put<int8_t>(b, -1);
            put<int8_t>(b, 0);
        }
        send(b);
    }
    void chat(const std::string& text) {
        Bytes b = packet(CHAT);
        putText(b, "X", 16);
        putText(b, text, 72);
        b.insert(b.end(), 3, 255);
        send(b);
    }
    void leave() { Bytes b = packet(DISCONNECT); b.push_back(0); send(b); }
    void drain() {
        Bytes b;
        while (receive(b)) {
            if (b.size() > 17 && b[4] == SNAPSHOT) {
                std::memcpy(&acked, &b[13], 4);
                lastSnapshot = b;
            } else if (b.size() > 5 && b[4] == JOIN_ACK) {
                lastJoinAck = b;
            }
        }
    }
};

// ---------------------------------------------------------------- a real host

struct Host {
    GameState gs;
    NetManager net;

    Host(uint16_t port, BattleMode mode, int bots, MapId map = MapId::Foundry) {
        gs.selectedMap = map;
        gs.map = buildArenaMap(map);
        gs.battleMode = mode;
        gs.botCount = bots;
        gs.playerProfile.callsign = "HOST";
        restart();
        if (!net.initSockets() || !net.startHost(gs, port, "TEST")) check(false, "host could not open its port");
    }
    void restart() {
        initMatch(gs);
        for (auto& b : gs.botBrains) resetBotBrain(b);
        gs.screen = GameScreen::Playing;
        gs.introTimer = 0.0f;
    }
    void tick(bool botsThink = false) {
        std::vector<PlayerInput> in(gs.bots.size());
        if (botsThink) in = updateAllBotsAI(gs, FIXED_SIM_DT);
        net.hostPreSim(gs, in, FIXED_SIM_DT);
        updateGameSimulation(gs, PlayerInput{}, in, FIXED_SIM_DT);
        net.hostPostSim(gs, FIXED_SIM_DT);
        gs.soundQueue.clear();
    }
    // Runs until everyone who asked has joined
    void admit(int clients) {
        for (int i = 0; i < 100 && net.connectedClientCount() < clients; ++i) { tick(); nap(2); }
        check(net.connectedClientCount() == clients, std::to_string(clients) + " joined");
    }
    Fighter* human(size_t nth = 0) {
        for (auto& b : gs.bots) if (b.isRemoteHuman && nth-- == 0) return &b;
        return nullptr;
    }
};

// Ticks for the slow-motion final moment to play out and the results to arrive
constexpr int ENDING = static_cast<int>(FINAL_SLOWMO_SEC / FIXED_SIM_DT) + 60;

// Host and one real client, side by side
struct Pair {
    Host host;
    GameState gs;
    NetManager net;

    Pair(uint16_t port, BattleMode mode, int bots, MapId map = MapId::Foundry) : host(port, mode, bots, map) {
        gs.map = buildArenaMap(MapId::Foundry);
        gs.playerProfile.callsign = "FRIEND";
        initMatch(gs);
        gs.screen = GameScreen::Servers;
        net.initSockets();
        net.connectToServer(gs, "127.0.0.1", port);
        run(40);
        check(host.net.connectedClientCount() == 1 && gs.screen == GameScreen::Playing, "real client joined");
    }
    void run(int ticks) {
        for (int i = 0; i < ticks; ++i) {
            host.tick();
            if (net.clientUpdate(gs, PlayerInput{}, FIXED_SIM_DT)) gs.map = buildArenaMap(gs.selectedMap);
            gs.soundQueue.clear();
            nap(1);
        }
    }
    // The friend's rocket lands on a bot that has 1 health left
    void friendKillsBot() {
        Fighter* me = host.human();
        for (auto& b : host.gs.bots) {
            if (!b.isBot || !me) continue;
            b.alive = true;
            b.isSpectator = false;
            b.health = 1;
            b.armor = 0;
            b.spawnProtect = 0.0f;
            Projectile p;
            p.ownerId = me->id;
            p.type = WeaponType::Rocket;
            p.pos = b.centerPos();
            p.vel = {0.0f, -1.0f, 0.0f};
            host.gs.projectiles.push_back(p);
            return;
        }
    }
};

// ---------------------------------------------------------------- tests

void speed() {
    Host host(28010, BattleMode::FreeForAll, 0);
    RawPeer cheat(28010);
    cheat.join("CHEAT");
    host.admit(1);
    constexpr int TICKS = 960;
    for (int t = 0; t < TICKS; ++t) {
        cheat.sendSteps(4); // four times as many steps as real time allows
        host.tick();
        if (t % 8 == 7) nap(1);
        cheat.drain();
    }
    // Dropped steps count as confirmed too, so judge by how fast the fighter's own clock runs
    Host fair(28011, BattleMode::FreeForAll, 0);
    RawPeer honest(28011);
    honest.join("HONEST");
    fair.admit(1);
    auto respawnTicks = [](Host& h, RawPeer& p, int perTick) {
        Fighter* f = h.human();
        f->alive = false;
        f->respawnTimer = 3.0f;
        int t = 0;
        for (; t < 1000; ++t) {
            p.sendSteps(perTick);
            h.tick();
            if (t % 4 == 3) nap(1);
            if (h.human()->alive) break;
        }
        return t;
    };
    const int slow = respawnTicks(fair, honest, 1), fast = respawnTicks(host, cheat, 4);
    std::printf("[NET]      3 s respawn took %d ticks for an honest player, %d for the cheater\n", slow, fast);
    check(slow >= 300 && slow < 420, "an honest player's time runs at normal speed");
    check(fast > slow * 8 / 10, "flooding the host with input does not speed a player up");
}

void hiccup() {
    Host host(28012, BattleMode::FreeForAll, 0);
    RawPeer p(28012);
    p.join("WIFI");
    host.admit(1);
    int owed = 0;
    for (int t = 0; t < 1200; ++t) {
        ++owed;
        const bool stalled = (t % 200) >= 180; // 170 ms without packets, then all of it at once
        if (!stalled) { p.sendSteps(owed); owed = 0; }
        host.tick();
        if (t % 4 == 3) nap(1);
        p.drain();
    }
    nap(20);
    for (int t = 0; t < 30; ++t) { host.tick(); nap(1); p.drain(); }
    std::printf("[NET]      sent %u steps, host confirmed %u\n", p.seq, p.acked);
    check(p.seq - p.acked < 12, "a player with short network stalls still catches up");
}

void botcap() {
    Host host(28013, BattleMode::FreeForAll, 5);
    std::vector<std::unique_ptr<RawPeer>> peers;
    for (int i = 0; i < 5; ++i) {
        peers.push_back(std::make_unique<RawPeer>(uint16_t(28013)));
        peers.back()->join("P" + std::to_string(i));
    }
    host.admit(5);
    host.restart();
    std::printf("[NET]      5 friends + host after a rematch with 5 bots set: %zu fighters\n", 1 + host.gs.bots.size());
    check(1 + host.gs.bots.size() == 8, "a rematch keeps the match at 8 fighters");
    check(host.gs.botCount == 5, "the bot setting itself is kept");
}

void names() {
    Host host(28014, BattleMode::FreeForAll, 1);
    RawPeer a(28014), b(28014), c(28014), d(28014);
    a.join("PLAYER");
    b.join("PLAYER");
    c.join("HOST");
    d.join("ABCDEFGHIJKLMNO");
    host.admit(4);
    RawPeer e(28014);
    e.join("ABCDEFGHIJKLMNO");
    host.admit(5);
    std::set<std::string> seen{host.gs.player.name};
    bool fits = true;
    for (const auto& f : host.gs.bots) { seen.insert(f.name); fits = fits && f.name.size() <= 15; }
    check(seen.size() == 1 + host.gs.bots.size(), "everyone has a different name");
    check(fits, "names still fit in a packet");
    RawPeer odd(28014);
    odd.join("\x01\xF0\x9F\x98\x80");
    host.admit(6);
    bool printable = true;
    for (const auto& f : host.gs.bots) for (char ch : f.name) printable = printable && ch >= 32 && ch <= 126;
    check(printable, "names only contain characters the game can draw");
}

void rejoin() {
    Host host(28015, BattleMode::FreeForAll, 0);
    auto old = std::make_unique<RawPeer>(uint16_t(28015));
    old->join("LUNA");
    host.admit(1);
    host.human()->frags = 7;
    old.reset(); // the game crashed: no goodbye
    nap(300);
    RawPeer back(28015);
    back.join("LUNA");
    host.admit(2);
    for (int t = 0; t < 700 && host.net.connectedClientCount() > 1; ++t) { back.sendSteps(1); host.tick(); nap(5); }
    check(host.net.connectedClientCount() == 1, "the crashed game's body is removed");
    check(host.human() && host.human()->name == "LUNA" && host.human()->frags == 7, "name and score are kept");
}

void spectate() {
    Host host(28016, BattleMode::FreeForAll, 0);
    RawPeer p(28016);
    p.join("DODGER");
    host.admit(1);
    host.human()->health = 5;
    p.sendSteps(1, TOGGLE_SPECTATE);
    for (int t = 0; t < 12; ++t) { host.tick(); nap(1); }
    check(host.human()->isSpectator, "player went to spectate");
    p.sendSteps(1, TOGGLE_SPECTATE);
    for (int t = 0; t < 12; ++t) { host.tick(); nap(1); }
    check(!host.human()->isSpectator && !host.human()->alive, "coming back waits for a respawn (no instant heal)");
    for (int t = 0; t < 400 && !host.human()->alive; ++t) { p.sendSteps(1); host.tick(); if (t % 4 == 3) nap(1); }
    check(host.human()->alive, "and then respawns normally");
}

void lms() {
    Host host(28017, BattleMode::LastManStanding, 0);
    RawPeer p(28017);
    p.join("QUITTER");
    host.admit(1);
    for (int t = 0; t < 10; ++t) { host.tick(); nap(1); }
    check(host.gs.screen == GameScreen::Playing, "match is running with two players");
    p.leave();
    for (int t = 0; t < 400 && host.gs.screen == GameScreen::Playing; ++t) { host.tick(); nap(1); }
    check(host.gs.screen == GameScreen::MatchOver && host.gs.playerWon, "the last player left wins when the other quits");

    Host solo(28018, BattleMode::LastManStanding, 0);
    for (int t = 0; t < 240; ++t) solo.tick();
    check(solo.gs.screen == GameScreen::Playing, "waiting alone for friends does not end the match");
}

void chat() {
    Host host(28019, BattleMode::FreeForAll, 0);
    RawPeer p(28019);
    p.join("SPAM");
    host.admit(1);
    const uint32_t before = host.gs.chatSeq;
    for (int i = 0; i < 100; ++i) p.chat("BUY NOW");
    for (int t = 0; t < 30; ++t) { host.tick(); nap(1); }
    const uint32_t got = host.gs.chatSeq - before;
    std::printf("[NET]      100 lines sent at once, %u shown\n", got);
    check(got >= 3 && got <= 6, "chat floods are cut off, normal chat is not");
}

void xp() {
    Pair g(28020, BattleMode::FreeForAll, 1);
    g.host.gs.fragLimit = 2;
    g.friendKillsBot();
    g.run(30);
    check(g.gs.profileStats.totalMatches == 0, "nothing is recorded before the match ends");
    g.friendKillsBot();
    g.run(ENDING);
    const ProfileStats& st = g.gs.profileStats;
    std::printf("[NET]      friend: matches=%d wins=%d kills=%d level=%d xp=%d rocketKills=%d\n", st.totalMatches,
                st.totalWins, st.totalKills, st.level, st.xp, st.weaponKills[0] + st.weaponKills[2]);
    check(g.gs.screen == GameScreen::MatchOver, "client sees the results screen");
    check(st.totalMatches == 1 && st.totalWins == 1 && st.totalKills == 2, "a joined player's match counts once");
    check(st.level * 1000 + st.xp > 1000, "a joined player earns XP");
    int weapons = 0;
    for (int k : st.weaponKills) weapons += k;
    check(weapons == 2, "weapon kills count towards skins");
    g.host.restart();
    g.host.gs.fragLimit = 1;
    g.run(30);
    g.friendKillsBot();
    g.run(ENDING);
    check(st.totalMatches == 2 && st.totalKills == 3, "so does the rematch");
}

void ctf() {
    Pair g(28021, BattleMode::CaptureTheFlag, 0, MapId::TwinBastions);
    g.host.gs.ctfCaptureLimit = 1;
    Fighter* me = g.host.human();
    const int own = me->team - 1;
    me->pos = g.host.gs.flags[1 - own].homePos;
    g.run(5);
    check(g.host.gs.flags[1 - own].carrierId == g.host.human()->id, "friend picked up the flag");
    g.host.human()->pos = g.host.gs.flags[own].homePos;
    g.run(ENDING);
    const ProfileStats& st = g.gs.profileStats;
    int weapons = 0;
    for (int k : st.weaponKills) weapons += k;
    std::printf("[NET]      friend: matches=%d captures=%d kills on weapons=%d\n", st.totalMatches, st.totalFlagCaptures, weapons);
    check(st.totalMatches == 1 && st.totalWins == 1 && st.totalFlagCaptures == 1, "a capture is recorded for a joined player");
    check(weapons == 0, "a capture is not mistaken for a kill");
}

void fuzzhost() {
    Host host(28022, BattleMode::FreeForAll, 2);
    RawPeer member(28022), stranger(28022);
    member.join("MEMBER");
    host.admit(1);
    std::mt19937 rng(7);
    bool sane = true;
    for (int t = 0; t < 1500; ++t) {
        for (int i = 0; i < 4; ++i) {
            Bytes b = packet(static_cast<uint8_t>(rng() % 12));
            if (b[4] == DISCONNECT || (b[4] == JOIN_REQ && i % 2)) b[4] = INPUT;
            if (b[4] == JOIN_REQ) putText(b, NET_PROTOCOL_VERSION, 12);
            for (int n = static_cast<int>(rng() % 400); n > 0; --n) b.push_back(static_cast<uint8_t>(rng()));
            (i % 2 ? member : stranger).send(b);
        }
        host.tick(true);
        if (t % 4 == 3) nap(1);
        member.drain();
        stranger.drain();
        for (const auto& f : host.gs.bots) sane = sane && std::isfinite(length(f.pos)) && std::isfinite(length(f.vel));
        sane = sane && host.gs.bots.size() < 8;
        if (host.gs.screen == GameScreen::MatchOver) host.restart();
    }
    check(sane, "a host survives random packets");
}

void fuzzclient() {
    // Record a real host's join answer and snapshots, then play a hostile host with damaged copies of them
    Bytes ack;
    std::vector<Bytes> snaps;
    {
        Host host(28023, BattleMode::FreeForAll, 5);
        RawPeer p(28023);
        p.join("REC");
        host.admit(1);
        for (int t = 0; t < 400; ++t) {
            host.tick(true);
            if (t % 4 == 3) nap(1);
            p.drain();
            if (!p.lastSnapshot.empty()) snaps.push_back(p.lastSnapshot);
        }
        ack = p.lastJoinAck;
    }
    check(!ack.empty() && snaps.size() > 50, "recorded a real session");

    RawPeer evil(0, 28024);
    GameState gs;
    gs.map = buildArenaMap(MapId::Foundry);
    initMatch(gs);
    gs.screen = GameScreen::Servers;
    NetManager net;
    net.initSockets();
    net.connectToServer(gs, "127.0.0.1", 28024);
    std::mt19937 rng(9);
    bool sane = true, played = false;
    uint32_t seq = 1000;
    for (int t = 0; t < 2000 && sane; ++t) {
        Bytes in;
        while (evil.receive(in)) {
            evil.to = evil.from;
            if (in.size() > 4 && in[4] == JOIN_REQ) evil.send(ack);
        }
        for (int i = 0; i < 2; ++i) {
            Bytes b = snaps[rng() % snaps.size()];
            seq += 1;
            std::memcpy(&b[5], &seq, 4);
            if (t > 50) {
                for (int n = static_cast<int>(rng() % 6); n > 0; --n) {
                    const size_t at = 9 + rng() % (b.size() - 13);
                    const float odd[] = {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), 1e30f, -1e30f};
                    if (rng() % 2) b[at] = static_cast<uint8_t>(rng());
                    else std::memcpy(&b[at], &odd[rng() % 4], 4);
                }
                if (rng() % 10 == 0) b.resize(5 + rng() % (b.size() - 5));
            }
            evil.send(b);
        }
        PlayerInput pi;
        pi.moveForward = 1.0f;
        if (net.clientUpdate(gs, pi, FIXED_SIM_DT)) gs.map = buildArenaMap(gs.selectedMap);
        gs.soundQueue.clear();
        if (t % 4 == 3) nap(1);
        played = played || gs.screen == GameScreen::Playing;
        sane = std::isfinite(length(gs.player.pos)) && std::isfinite(length(gs.player.vel)) && std::isfinite(gs.matchTime);
        for (const auto& f : gs.bots) sane = sane && std::isfinite(length(f.pos)) && std::isfinite(length(f.vel));
    }
    check(played, "client entered the fake host's match");
    check(sane, "a client survives a host sending damaged snapshots");
}

struct Test { const char* name; std::function<void()> run; };
const Test TESTS[] = {
    {"speed", speed}, {"hiccup", hiccup}, {"botcap", botcap}, {"names", names}, {"rejoin", rejoin},
    {"spectate", spectate}, {"lms", lms}, {"chat", chat}, {"xp", xp}, {"ctf", ctf},
    {"fuzzhost", fuzzhost}, {"fuzzclient", fuzzclient},
};

} // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef _WIN32
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
    int ran = 0;
    for (const auto& t : TESTS) {
        bool wanted = argc < 2;
        for (int i = 1; i < argc; ++i) wanted = wanted || std::strcmp(argv[i], t.name) == 0;
        if (!wanted) continue;
        std::printf("[NET] --- %s\n", t.name);
        t.run();
        ++ran;
    }
    if (ran == 0) { std::printf("[NET] no such test\n"); return 2; }
    std::printf("[NET] %s\n", failures ? "FAILED" : "PASS");
    return failures ? 1 : 0;
}
