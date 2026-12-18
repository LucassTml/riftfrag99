#include "net.h"
#include "map_arena.h"
#include "physics.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <winsock2.h>
    #include <ws2tcpip.h>
    #include <windows.h>
    #ifdef _MSC_VER
        #pragma comment(lib, "ws2_32.lib")
    #endif
#else
    #include <arpa/inet.h>
    #include <ifaddrs.h>
    #include <net/if.h>
    #include <cerrno>
    #include <fcntl.h>
    #include <netdb.h>
    #include <netinet/in.h>
    #include <signal.h>
    #include <sys/socket.h>
    #include <sys/types.h>
    #include <sys/wait.h>
    #include <unistd.h>
#endif

namespace rf {

namespace {

// ============================================================================
// Cross-Platform Socket Abstraction (Linux POSIX + Windows Winsock2)
// ============================================================================

#ifdef _WIN32
using SocketHandle = SOCKET;
constexpr SocketHandle INVALID_SOCK = INVALID_SOCKET;
#else
using SocketHandle = int;
constexpr SocketHandle INVALID_SOCK = -1;
#endif

void closeSocket(SocketHandle& sock) {
    if (sock == INVALID_SOCK) return;
#ifdef _WIN32
    closesocket(sock);
#else
    close(sock);
#endif
    sock = INVALID_SOCK;
}

bool setNonBlocking(SocketHandle sock) {
#ifdef _WIN32
    u_long mode = 1;
    return ioctlsocket(sock, FIONBIO, &mode) == 0;
#else
    int flags = fcntl(sock, F_GETFL, 0);
    if (flags < 0) return false;
    return fcntl(sock, F_SETFL, flags | O_NONBLOCK) == 0;
#endif
}

void enableReuseAddr(SocketHandle sock, bool allowReusePort) {
    int yes = 1;
#ifdef _WIN32
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof(yes));
    (void)allowReusePort;
#else
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    #ifdef SO_REUSEPORT
    if (allowReusePort) {
        setsockopt(sock, SOL_SOCKET, SO_REUSEPORT, &yes, sizeof(yes));
    }
    #else
    (void)allowReusePort;
    #endif
#endif
}

void enableBroadcast(SocketHandle sock) {
    int yes = 1;
#ifdef _WIN32
    setsockopt(sock, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&yes), sizeof(yes));
#else
    setsockopt(sock, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes));
#endif
}


// Disable Windows' "ICMP port unreachable -> WSAECONNRESET on next recvfrom" behaviour,
// which otherwise makes a UDP host drop reads whenever any peer/beacon target is closed.
void disableUdpConnReset(SocketHandle sock) {
#ifdef _WIN32
    #ifndef SIO_UDP_CONNRESET
        #define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
    #endif
    DWORD bytes = 0;
    BOOL newBehavior = FALSE;
    WSAIoctl(sock, SIO_UDP_CONNRESET, &newBehavior, sizeof(newBehavior), nullptr, 0, &bytes, nullptr, nullptr);
#else
    (void)sock;
#endif
}

struct LocalIface {
    uint32_t ip = 0;        // host byte order
    uint32_t broadcast = 0; // host byte order directed broadcast
};

// Enumerates active, non-loopback IPv4 interfaces (with directed broadcast addresses).
std::vector<LocalIface> listLocalIfaces(SocketHandle probeSock) {
    std::vector<LocalIface> out;
#ifdef _WIN32
    INTERFACE_INFO info[32];
    DWORD bytes = 0;
    if (probeSock != INVALID_SOCK &&
        WSAIoctl(probeSock, SIO_GET_INTERFACE_LIST, nullptr, 0, info, sizeof(info), &bytes, nullptr, nullptr) == 0) {
        size_t n = bytes / sizeof(INTERFACE_INFO);
        for (size_t i = 0; i < n; ++i) {
            if (!(info[i].iiFlags & IFF_UP) || (info[i].iiFlags & IFF_LOOPBACK)) continue;
            if (info[i].iiAddress.Address.sa_family != AF_INET) continue;
            uint32_t ip = ntohl(info[i].iiAddress.AddressIn.sin_addr.s_addr);
            uint32_t mask = ntohl(info[i].iiNetmask.AddressIn.sin_addr.s_addr);
            if (ip == 0 || (ip >> 16) == 0xA9FE) continue; // skip 169.254.x.x link-local
            if (mask >= 0xFFFFFFFEu) continue; // /31,/32 (e.g. VPN tunnels) have no broadcast domain
            out.push_back({ip, (ip & mask) | ~mask});
        }
    }
#else
    (void)probeSock;
    ifaddrs* ifa = nullptr;
    if (getifaddrs(&ifa) == 0) {
        for (ifaddrs* it = ifa; it; it = it->ifa_next) {
            if (!it->ifa_addr || it->ifa_addr->sa_family != AF_INET) continue;
            if (!(it->ifa_flags & IFF_UP) || (it->ifa_flags & IFF_LOOPBACK)) continue;
            uint32_t ip = ntohl(reinterpret_cast<sockaddr_in*>(it->ifa_addr)->sin_addr.s_addr);
            uint32_t mask = it->ifa_netmask ? ntohl(reinterpret_cast<sockaddr_in*>(it->ifa_netmask)->sin_addr.s_addr) : 0xFFFFFF00u;
            if (ip == 0 || (ip >> 16) == 0xA9FE) continue;
            if (mask >= 0xFFFFFFFEu) continue; // /31,/32 (e.g. VPN tunnels) have no broadcast domain
            out.push_back({ip, (ip & mask) | ~mask});
        }
        freeifaddrs(ifa);
    }
#endif
    return out;
}

std::string ipv4ToString(uint32_t hostOrderIp) {
    return std::to_string((hostOrderIp >> 24) & 255) + "." + std::to_string((hostOrderIp >> 16) & 255) + "." +
           std::to_string((hostOrderIp >> 8) & 255) + "." + std::to_string(hostOrderIp & 255);
}

bool isPrivateLan(uint32_t ip) {
    return (ip >> 24) == 10 || (ip >> 20) == 0xAC1 /*172.16/12*/ || (ip >> 16) == 0xC0A8;
}

// Human readable list of this machine's addresses, LAN addresses first (what a friend types to join).
std::string localAddressSummary(SocketHandle probeSock, uint16_t port) {
    auto ifs = listLocalIfaces(probeSock);
    std::stable_sort(ifs.begin(), ifs.end(), [](const LocalIface& a, const LocalIface& b) {
        return isPrivateLan(a.ip) > isPrivateLan(b.ip);
    });
    std::string out;
    for (size_t i = 0; i < ifs.size() && i < 3; ++i) {
        if (!out.empty()) out += " / ";
        out += ipv4ToString(ifs[i].ip) + ":" + std::to_string(port);
    }
    return out;
}

bool udpSendTo(SocketHandle sock, const void* data, size_t len, const sockaddr_in& dst) {
    if (sock == INVALID_SOCK) return false;
#ifdef _WIN32
    int sent = sendto(sock, reinterpret_cast<const char*>(data), static_cast<int>(len), 0,
                      reinterpret_cast<const sockaddr*>(&dst), static_cast<int>(sizeof(dst)));
    return sent == static_cast<int>(len);
#else
    ssize_t sent = sendto(sock, data, len, 0,
                          reinterpret_cast<const sockaddr*>(&dst), static_cast<socklen_t>(sizeof(dst)));
    return sent == static_cast<ssize_t>(len);
#endif
}

int udpRecvFrom(SocketHandle sock, void* buf, size_t maxLen, sockaddr_in& outFrom) {
    if (sock == INVALID_SOCK) return -1;
    std::memset(&outFrom, 0, sizeof(outFrom));
#ifdef _WIN32
    int fromLen = static_cast<int>(sizeof(outFrom));
    int n = recvfrom(sock, reinterpret_cast<char*>(buf), static_cast<int>(maxLen), 0,
                     reinterpret_cast<sockaddr*>(&outFrom), &fromLen);
    if (n <= 0) {
        int err = WSAGetLastError();
        if (err == WSAEWOULDBLOCK || err == WSAECONNRESET) return 0;
        return -1;
    }
    return n;
#else
    socklen_t fromLen = static_cast<socklen_t>(sizeof(outFrom));
    ssize_t n = recvfrom(sock, buf, maxLen, 0,
                         reinterpret_cast<sockaddr*>(&outFrom), &fromLen);
    if (n < 0) {
        if (errno == EWOULDBLOCK || errno == EAGAIN) return 0;
        return -1;
    }
    return static_cast<int>(n);
#endif
}

bool sockaddrEqual(const sockaddr_in& a, const sockaddr_in& b) {
    return a.sin_addr.s_addr == b.sin_addr.s_addr && a.sin_port == b.sin_port;
}

std::string sockaddrToIp(const sockaddr_in& addr) {
    char buf[INET_ADDRSTRLEN] = {};
    const char* res = inet_ntop(AF_INET, &addr.sin_addr, buf, sizeof(buf));
    return res ? std::string(res) : std::string("0.0.0.0");
}

std::string trimString(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n')) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n')) {
        --end;
    }
    return s.substr(start, end - start);
}

std::string toLowerCopy(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

std::string stripAnsiCodes(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    size_t i = 0;
    while (i < raw.size()) {
        unsigned char ch = static_cast<unsigned char>(raw[i]);
        if (ch == 0x1B && i + 1 < raw.size() && raw[i + 1] == '[') {
            i += 2;
            while (i < raw.size()) {
                unsigned char c = static_cast<unsigned char>(raw[i]);
                ++i;
                if (c >= 0x40 && c <= 0x7E) break;
            }
            continue;
        }
        if (ch == '\r') {
            out.push_back('\n');
        } else if (ch == '\n' || ch == '\t' || (ch >= 0x20 && ch <= 0x7E)) {
            out.push_back(static_cast<char>(ch));
        }
        ++i;
    }
    return out;
}

bool isHostnameChar(char c) {
    unsigned char uc = static_cast<unsigned char>(c);
    return std::isalnum(uc) != 0 || c == '-' || c == '.';
}

bool isUrlChar(char c) {
    unsigned char uc = static_cast<unsigned char>(c);
    return std::isalnum(uc) != 0 || c == '-' || c == '_' || c == '.' ||
           c == '/' || c == ':' || c == '?' || c == '=' || c == '&' || c == '%';
}

// Extracts the latest "*.ply.gg:<port>" or "*.playit.gg:<port>" tunnel endpoint from playit CLI output.
std::string extractPlayitAddress(const std::string& cleanText) {
    std::string lower = toLowerCopy(cleanText);
    const char* suffixes[2] = {".ply.gg:", ".playit.gg:"};
    std::string bestAddr;
    size_t bestPos = 0;

    for (const char* suffix : suffixes) {
        size_t sLen = std::strlen(suffix);
        size_t searchPos = 0;
        while (true) {
            size_t hit = lower.find(suffix, searchPos);
            if (hit == std::string::npos) break;
            searchPos = hit + sLen;

            // Walk backwards to find full hostname before suffix
            size_t start = hit;
            while (start > 0 && isHostnameChar(cleanText[start - 1])) {
                --start;
            }
            while (start < hit && (cleanText[start] == '.' || cleanText[start] == '-')) {
                ++start;
            }
            if (start >= hit) continue;

            // Walk forwards after ':' to parse port digits
            size_t portStart = hit + sLen;
            size_t portEnd = portStart;
            while (portEnd < cleanText.size() &&
                   std::isdigit(static_cast<unsigned char>(cleanText[portEnd])) != 0) {
                ++portEnd;
            }
            if (portEnd == portStart) continue;

            std::string portStr = cleanText.substr(portStart, portEnd - portStart);
            long portVal = std::strtol(portStr.c_str(), nullptr, 10);
            if (portVal <= 0 || portVal > 65535) continue;

            if (bestAddr.empty() || hit >= bestPos) {
                bestPos = hit;
                bestAddr = cleanText.substr(start, portEnd - start);
            }
        }
    }
    return bestAddr;
}

// Extracts the latest "https://playit.gg/claim/..." link printed during first-time playit agent setup.
std::string extractPlayitClaimUrl(const std::string& cleanText) {
    std::string lower = toLowerCopy(cleanText);
    const std::string needle = "https://playit.gg/claim/";
    size_t pos = lower.rfind(needle);
    if (pos == std::string::npos) return {};
    size_t end = pos + needle.size();
    while (end < cleanText.size() && isUrlChar(cleanText[end])) {
        ++end;
    }
    if (end <= pos + needle.size()) return {};
    return cleanText.substr(pos, end - pos);
}

// Supports IPv4 ("127.0.0.1"), hostnames ("myfriend.gl.at.ply.gg"),
// optional "riftfrag://" invite links, and inline ":port" syntax.
bool resolveHostIPv4(const std::string& rawHost, uint16_t defaultPort,
                     sockaddr_in& outAddr, std::string& outCleanHost, uint16_t& outPort) {
    uint16_t fallbackPort = (defaultPort == 0) ? 27960 : defaultPort;
    std::string parsedHost;
    uint16_t parsedPort = fallbackPort;

    // Parse invite link prefix and optional :port cleanly
    std::string s = trimString(rawHost);
    std::string lower = toLowerCopy(s);
    const std::string prefix = "riftfrag://";
    if (lower.rfind(prefix, 0) == 0) {
        s = trimString(s.substr(prefix.size()));
    }
    while (!s.empty() && s.back() == '/') {
        s.pop_back();
    }
    s = trimString(s);

    size_t firstColon = s.find(':');
    if (firstColon != std::string::npos && s.find(':', firstColon + 1) == std::string::npos) {
        parsedHost = trimString(s.substr(0, firstColon));
        std::string portPart = trimString(s.substr(firstColon + 1));
        if (!portPart.empty()) {
            long parsed = std::strtol(portPart.c_str(), nullptr, 10);
            if (parsed > 0 && parsed <= 65535) {
                parsedPort = static_cast<uint16_t>(parsed);
            }
        }
    } else {
        parsedHost = s;
    }
    if (parsedHost.empty()) parsedHost = "127.0.0.1";

    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_protocol = IPPROTO_UDP;

    std::string portStr = std::to_string(parsedPort);
    addrinfo* res = nullptr;
    if (getaddrinfo(parsedHost.c_str(), portStr.c_str(), &hints, &res) != 0 || !res) {
        return false;
    }

    std::memset(&outAddr, 0, sizeof(outAddr));
    std::memcpy(&outAddr, res->ai_addr, sizeof(sockaddr_in));
    outCleanHost = parsedHost;
    outPort = parsedPort;
    freeaddrinfo(res);
    return true;
}

double monotonicSeconds() {
    using Clock = std::chrono::steady_clock;
    static const Clock::time_point t0 = Clock::now();
    return std::chrono::duration<double>(Clock::now() - t0).count();
}

uint32_t monotonicMs() {
    return static_cast<uint32_t>(monotonicSeconds() * 1000.0);
}

// ============================================================================
// Math & Serialization Helpers
// ============================================================================

float wrapAngle(float a) {
    while (a > PI) a -= TWO_PI;
    while (a < -PI) a += TWO_PI;
    return a;
}

float lerpAngle(float a, float b, float t) {
    return wrapAngle(a + wrapAngle(b - a) * t);
}

void copyStrFixed(char* dst, size_t dstSize, const std::string& src) {
    if (dstSize == 0) return;
    std::memset(dst, 0, dstSize);
    size_t n = std::min(src.size(), dstSize - 1);
    if (n > 0) std::memcpy(dst, src.data(), n);
}

std::string readStrFixed(const char* src, size_t maxLen) {
    size_t len = 0;
    while (len < maxLen && src[len] != '\0') ++len;
    return std::string(src, len);
}

uint8_t packColor(float v) {
    return static_cast<uint8_t>(clampf(v, 0.0f, 1.0f) * 255.0f + 0.5f);
}

float unpackColor(uint8_t b) {
    return static_cast<float>(b) / 255.0f;
}

SoundId weaponFireSound(WeaponType w) {
    switch (w) {
        case WeaponType::Shotgun:    return SoundId::ShotgunFire;
        case WeaponType::PulseRifle: return SoundId::PulseFire;
        case WeaponType::Rocket:     return SoundId::RocketFire;
        case WeaponType::Railgun:    return SoundId::RailFire;
        case WeaponType::Plasma:     return SoundId::PlasmaFire;
        case WeaponType::Lightning:  return SoundId::LightningHum;
        case WeaponType::Flak:       return SoundId::FlakFire;
        case WeaponType::Grenade:    return SoundId::GrenadeFire;
        case WeaponType::IonLance:   return SoundId::IonLanceFire;
        case WeaponType::Nova:       return SoundId::NovaFire;
        case WeaponType::DesertEagle: return SoundId::RailFire;
        default:                     return SoundId::PulseFire;
    }
}

SoundId pickupCollectSound(PickupType t) {
    if (isWeaponPickup(t)) return SoundId::PickupWeapon;
    if (isActivePickup(t)) return SoundId::PickupActive;
    switch (t) {
        case PickupType::HealthSmall:
        case PickupType::MegaHealth:  return SoundId::PickupHealth;
        case PickupType::ArmorShard:
        case PickupType::MegaArmor:   return SoundId::PickupArmor;
        case PickupType::AmmoPack:    return SoundId::PickupAmmo;
        case PickupType::QuadDamage:  return SoundId::PickupQuad;
        default:                      return SoundId::PickupAmmo;
    }
}

float projectileVisualRadius(WeaponType w) {
    switch (w) {
        case WeaponType::Rocket:  return 0.24f;
        case WeaponType::Plasma:  return 0.16f;
        case WeaponType::Flak:    return 0.12f;
        case WeaponType::Grenade: return 0.20f;
        case WeaponType::Nova:    return 0.42f;
        default:                  return 0.20f;
    }
}

// ============================================================================
// Wire Protocol Structs (V4 Compact Little-Endian Packed Binary, Magic "RF99")
// ============================================================================

// Protocol v5 (lobby + melee + chat + tour). Bumped so older builds never mis-parse packets.
constexpr uint8_t NET_MAGIC[4] = {'R', 'F', '9', 'B'};
constexpr uint16_t LAN_BEACON_PORT = 27961;
constexpr int MAX_NET_FIGHTERS = 8;
constexpr int MAX_NET_PROJECTILES = 32;
constexpr int MAX_NET_DOMES = 4;
constexpr float SNAPSHOT_INTERVAL = 1.0f / 60.0f; // LAN peers get 60 Hz, internet peers every other tick (30 Hz)
constexpr float INPUT_INTERVAL = 1.0f / 60.0f;
constexpr float BEACON_INTERVAL = 1.0f;
constexpr double PEER_TIMEOUT_SEC = 6.0;
constexpr float CONNECT_RETRY_INTERVAL = 0.35f;
constexpr float CONNECT_TIMEOUT_SEC = 4.0f;
constexpr float LAN_EXPIRE_SEC = 4.0f;

enum MsgType : uint8_t {
    PKT_LAN_BEACON = 1,
    PKT_JOIN_REQ   = 2,
    PKT_JOIN_ACK   = 3,
    PKT_INPUT      = 4,
    PKT_SNAPSHOT   = 5,
    PKT_DISCONNECT = 6,
    PKT_CHAT       = 7
};

enum InputBtnBits : uint16_t {
    BTN_JUMP_HELD      = 1u << 0,
    BTN_JUMP_PRESSED   = 1u << 1,
    BTN_CROUCH_HELD    = 1u << 2,
    BTN_CROUCH_PRESSED = 1u << 3,
    BTN_FIRE_HELD      = 1u << 4,
    BTN_FIRE_PRESSED   = 1u << 5,
    BTN_BLINK_PRESSED  = 1u << 6,
    BTN_ACTIVE_PRESSED = 1u << 7,
    BTN_QUICK_SWAP     = 1u << 8,
    BTN_ZOOM_HELD      = 1u << 9,
    BTN_TAUNT_PRESSED  = 1u << 10,
    BTN_MELEE_PRESSED  = 1u << 11
};

enum FighterFlagBits : uint8_t {
    FFLAG_ALIVE          = 1u << 0,
    FFLAG_IS_BOT         = 1u << 1,
    FFLAG_IS_REMOTE      = 1u << 2,
    FFLAG_ON_GROUND      = 1u << 3,
    FFLAG_IS_SLIDING     = 1u << 4,
    FFLAG_LIGHTNING      = 1u << 5,
    FFLAG_HIT_FLASH      = 1u << 6,
    FFLAG_MUZZLE_FLASH   = 1u << 7
};

enum ProjFlagBits : uint8_t {
    PFLAG_BOOSTED_QUAD = 1u << 0,
    PFLAG_REFLECTED    = 1u << 1
};

#pragma pack(push, 1)

struct PktLanBeacon {
    uint8_t magic[4];
    uint8_t msgType;
    char serverName[32];
    uint16_t gamePort;
    uint8_t mapId;
    uint8_t playerCount;
    uint8_t maxPlayers;
};

struct PktJoinReq {
    uint8_t magic[4];
    uint8_t msgType;
    char callsign[16];
    uint8_t chassisStyle;
    uint8_t visorStyle;
    uint8_t armorColorIdx;
    uint8_t visorColorIdx;
    uint8_t auraStyle;
    uint8_t flags; // bit0: auto-switch to picked-up weapons
};

struct PktChat {
    uint8_t magic[4];
    uint8_t msgType;
    char name[16];
    char text[72];
    uint8_t color[3];
};

struct NetTourEntry {
    char name[16];
    int16_t total;
    int16_t round;
};

struct PktJoinAck {
    uint8_t magic[4];
    uint8_t msgType;
    int8_t playerId; // 1..7, or -1 if rejected (server full)
    uint8_t mapId;
    uint8_t battleMode;
    uint8_t mutatorMode;
    uint16_t fragLimit;
    uint8_t ctfCaptureLimit;
    char serverName[32];
};

struct PktInput {
    uint8_t magic[4];
    uint8_t msgType;
    uint32_t seq;
    uint32_t clientTimeMs;
    float moveForward;
    float moveRight;
    float yaw;
    float pitch;
    uint16_t buttons;
    int8_t weaponSelect;
    int8_t weaponWheel;
};

struct PktDisconnect {
    uint8_t magic[4];
    uint8_t msgType;
    uint8_t reason; // 0 = graceful, 1 = server full, 2 = host closing
};

struct NetFlagState {
    float pos[3];
    int8_t carrierId;
    uint8_t atHome;
    float dropReturnTimer;
};

struct PktSnapshotHeader {
    uint8_t magic[4];
    uint8_t msgType;
    uint32_t snapSeq;
    uint32_t echoClientTimeMs;
    float matchTime;
    uint8_t mapId;
    uint8_t screen;
    float introTimer;
    uint8_t battleMode;
    uint8_t mutatorMode;
    uint8_t activeMutator;
    float mutatorTimer;
    uint16_t fragLimit;
    uint8_t ctfCaptureLimit;
    uint8_t teamScore[2];
    NetFlagState flags[2];
    uint8_t musicIntensity; // quantized 0..255 -> 0..1
    uint8_t playerWon;
    char winnerName[16];
    uint8_t numFighters;
    uint8_t numProjectiles;
    uint8_t numDomes;
    uint64_t activePickupsMask;
    uint32_t recipientDamageDealt;
    // Monotonic transient event slots (feed, rail beam, kill popup, taunt)
    uint32_t feedSeq;
    char feedText[64];
    uint8_t feedColor[3];
    uint32_t beamSeq;
    float beamStart[3];
    float beamEnd[3];
    uint8_t beamColor[3];
    uint32_t killSeq;
    int8_t killKillerId;
    char killVictim[16];
    char killWeapon[8];
    char killMedalLabel[20];
    uint8_t killMedalType;
    uint8_t killMedalColor[3];
    uint16_t killFrags;
    uint32_t tauntSeq;
    int8_t tauntFighterId;
    char tauntText[32];
    uint32_t recipientHeadshots;
    uint8_t tourRound;
    uint8_t tourFinished;
    uint8_t tourCount;
    NetTourEntry tour[8];
};

struct NetFighterState {
    int8_t id;
    uint8_t flags;
    uint8_t team;
    char name[16];
    uint8_t chassisStyle;
    uint8_t visorStyle;
    uint8_t armorColorIdx;
    uint8_t visorColorIdx;
    uint8_t auraStyle;
    uint8_t archetype;
    float pos[3];
    float vel[3];
    float yaw;
    float pitch;
    float eyeHeight;
    int16_t health;
    int16_t armor;
    int16_t shieldHP;
    int16_t frags;
    int16_t deaths;
    uint8_t weapon;
    uint16_t hasWeaponMask;
    uint16_t ammo[static_cast<int>(WeaponType::COUNT)];
    float blinkCooldown;
    uint8_t heldActive;
    uint8_t activeCharges;
    float quadTimer;
    float lightningEnd[3];
};

struct NetProjState {
    int8_t ownerId;
    uint8_t type;
    uint8_t flags;
    float pos[3];
    float vel[3];
};

struct NetDomeState {
    int8_t ownerId;
    float pos[3];
    float radius;
    float life;
};

#pragma pack(pop)

inline void fillMagic(uint8_t dst[4]) {
    dst[0] = NET_MAGIC[0];
    dst[1] = NET_MAGIC[1];
    dst[2] = NET_MAGIC[2];
    dst[3] = NET_MAGIC[3];
}

inline bool hasValidMagic(const uint8_t* data, int len) {
    return len >= 5 &&
           data[0] == NET_MAGIC[0] &&
           data[1] == NET_MAGIC[1] &&
           data[2] == NET_MAGIC[2] &&
           data[3] == NET_MAGIC[3];
}

struct ClientPeer {
    sockaddr_in addr{};
    bool autoSwitch = true;
    int fighterId = -1;
    int team = 0;
    CharacterConfig config;
    double lastRecvTime = 0.0;
    bool hasInput = false;
    uint32_t lastInputSeq = 0;
    uint32_t lastClientTimeMs = 0;
    PlayerInput pendingInput{};
    bool hasTargetAngles = false;
    float targetYaw = 0.0f;
    float targetPitch = 0.0f;
};

} // namespace

// ============================================================================
// NetManager::Impl
// ============================================================================

struct NetManager::Impl {
    bool socketsReady = false;
    SocketHandle gameSock = INVALID_SOCK;
    SocketHandle discoverySock = INVALID_SOCK;

    NetRole netRole = NetRole::Offline;
    std::string status = "OFFLINE";

    // Built-in 1-click playit.gg child process state
#ifdef _WIN32
    HANDLE playitProcess = nullptr;
    HANDLE playitReadPipe = nullptr;
#else
    pid_t playitPid = -1;
    int playitReadFd = -1;
#endif
    bool playitActive = false;
    std::string playitLogBuffer;
    std::string playitDetectedAddr;
    std::string playitClaimUrl;

    // Host state
    uint16_t hostPort = 27960;
    std::string serverName = "RIFTFRAG ARENA";
    std::vector<ClientPeer> clients;
    uint32_t snapSeq = 0;
    float snapshotTimer = 0.0f;
    float beaconTimer = 0.0f;

    // Host transient event tracking
    uint32_t hostFeedSeq = 0;
    std::string hostLatestFeedText;
    Vec3 hostLatestFeedColor = {1.0f, 1.0f, 1.0f};
    std::string hostObservedFeedText;
    float hostObservedFeedTimer = 0.0f;

    uint32_t hostBeamSeq = 0;
    Vec3 hostLatestBeamStart{};
    Vec3 hostLatestBeamEnd{};
    Vec3 hostLatestBeamColor = {0.76f, 0.28f, 1.0f};
    Vec3 hostObservedBeamStart{};
    Vec3 hostObservedBeamEnd{};

    uint32_t hostKillSeq = 0;
    int hostKillKillerId = -1;
    std::string hostKillVictim;
    std::string hostKillWeapon;
    std::string hostKillMedalLabel;
    MedalType hostKillMedalType = MedalType::None;
    Vec3 hostKillMedalColor = {1.0f, 0.85f, 0.2f};
    int hostKillFrags = 0;
    float hostObservedPopupTimer = 0.0f;
    std::unordered_map<int, int> hostPrevFrags;
    std::unordered_map<int, int> hostPrevDeaths;

    uint32_t hostTauntSeq = 0;
    int hostTauntFighterId = -1;
    std::string hostTauntText;
    std::unordered_map<int, float> hostPrevTauntTimer;

    // Client state
    sockaddr_in serverAddr{};
    std::string serverIpStr;
    uint16_t serverPort = 27960;
    bool connecting = false;
    bool connected = false;
    float connectElapsed = 0.0f;
    float joinRetryTimer = 0.0f;
    double lastServerRecvTime = 0.0;
    uint32_t inputSeq = 0;
    float inputSendTimer = 0.0f;
    PlayerInput clientAccumInput{};

    bool hasReceivedSnap = false;
    uint32_t lastSnapSeq = 0;
    int pingMs = 0;

    // Client local state tracking for audio/VFX deltas
    bool hasAppliedLocal = false;
    uint32_t clientLastFeedSeq = 0;
    uint32_t clientLastBeamSeq = 0;
    uint32_t clientLastKillSeq = 0;
    uint32_t clientLastTauntSeq = 0;
    uint32_t prevLocalDamageDealt = 0;
    uint32_t prevLocalHeadshots = 0;
    uint32_t snapTick = 0;
    uint32_t hostChatSentSeq = 0;
    int prevLocalHealth = 100;
    int prevLocalArmor = 50;
    int prevLocalFrags = 0;
    bool prevLocalAlive = true;
    bool prevLocalSliding = false;
    float prevLocalBlinkCd = 0.0f;
    WeaponType prevLocalWeapon = WeaponType::PulseRifle;
    std::array<int, static_cast<int>(WeaponType::COUNT)> prevLocalAmmo = {};
    std::vector<Projectile> prevExplosiveProjs;
    int prevTeamScore[2] = {0, 0};
    int prevFlagCarrier[2] = {-1, -1};
    bool prevFlagAtHome[2] = {true, true};

    // Discovery clock
    float discoveryClock = 0.0f;
    std::string localAddrText;
    float localAddrClock = 0.0f;

    void stopPlayitInternal() {
#ifdef _WIN32
        if (playitProcess != nullptr) {
            TerminateProcess(playitProcess, 0);
            WaitForSingleObject(playitProcess, 250);
            CloseHandle(playitProcess);
            playitProcess = nullptr;
        }
        if (playitReadPipe != nullptr) {
            CloseHandle(playitReadPipe);
            playitReadPipe = nullptr;
        }
#else
        if (playitPid > 0) {
            kill(playitPid, SIGTERM);
            bool reaped = false;
            for (int attempt = 0; attempt < 10; ++attempt) {
                int wstatus = 0;
                pid_t r = waitpid(playitPid, &wstatus, WNOHANG);
                if (r == playitPid || r < 0) {
                    reaped = true;
                    break;
                }
                usleep(10000);
            }
            if (!reaped) {
                kill(playitPid, SIGKILL);
                waitpid(playitPid, nullptr, 0);
            }
            playitPid = -1;
        }
        if (playitReadFd >= 0) {
            close(playitReadFd);
            playitReadFd = -1;
        }
#endif
        playitActive = false;
        playitLogBuffer.clear();
        playitDetectedAddr.clear();
        playitClaimUrl.clear();
    }

    int chooseBalancedTeam(const GameState& gs) const {
        if (gs.battleMode != BattleMode::CaptureTheFlag) return 0;
        int redCount = (gs.player.team == 1) ? 1 : 0;
        int blueCount = (gs.player.team == 2) ? 1 : 0;
        for (const auto& b : gs.bots) {
            if (b.team == 1) ++redCount;
            else if (b.team == 2) ++blueCount;
        }
        return (redCount <= blueCount) ? 1 : 2;
    }

    // Helper: create fighter for a remote human peer and insert into gs.bots/botBrains
    void ensurePeerFighterInGameState(GameState& gs, ClientPeer& peer) {
        if (Fighter* existing = gs.getFighterById(peer.fighterId)) {
            existing->autoSwitchPickup = peer.autoSwitch;   // survives match restarts
            if (gs.battleMode == BattleMode::CaptureTheFlag && existing->team == 0) {
                peer.team = chooseBalancedTeam(gs);
                existing->team = peer.team;
            }
            return;
        }
        Fighter f;
        f.id = peer.fighterId;
        f.isBot = false;
        f.isRemoteHuman = true;
        if (gs.battleMode == BattleMode::CaptureTheFlag) {
            if (peer.team != 1 && peer.team != 2) {
                peer.team = chooseBalancedTeam(gs);
            }
            f.team = peer.team;
        } else {
            f.team = 0;
        }
        f.archetype = BotArchetype::Tactician;
        f.custom = peer.config;
        f.name = peer.config.callsign.empty() ? "RIVAL" : peer.config.callsign;
        f.accentColor = f.custom.armorColor();
        f.autoSwitchPickup = peer.autoSwitch;
        gs.bots.push_back(f);
        gs.botBrains.emplace_back();
        respawnFighter(gs, gs.bots.back());
    }

    int findFreeFighterId(const GameState& gs) const {
        for (int candidate = 1; candidate < MAX_NET_FIGHTERS; ++candidate) {
            bool used = (gs.player.id == candidate);
            if (!used) {
                for (const auto& b : gs.bots) {
                    if (b.id == candidate) {
                        used = true;
                        break;
                    }
                }
            }
            if (!used) return candidate;
        }
        return -1;
    }

    void removeFighterById(GameState& gs, int fid, std::vector<PlayerInput>* otherInputs = nullptr) {
        // Drop CTF flag if this disconnecting player was carrying one
        for (int fi = 0; fi < 2; ++fi) {
            if (gs.flags[fi].carrierId == fid) {
                gs.flags[fi].carrierId = -1;
                gs.flags[fi].dropReturnTimer = 20.0f;
            }
        }
        for (size_t i = 0; i < gs.bots.size(); ++i) {
            if (gs.bots[i].id == fid) {
                gs.bots.erase(gs.bots.begin() + static_cast<std::ptrdiff_t>(i));
                if (i < gs.botBrains.size()) {
                    gs.botBrains.erase(gs.botBrains.begin() + static_cast<std::ptrdiff_t>(i));
                }
                if (otherInputs && i < otherInputs->size()) {
                    otherInputs->erase(otherInputs->begin() + static_cast<std::ptrdiff_t>(i));
                }
                break;
            }
        }
    }

    void sendJoinAck(const GameState& gs, const sockaddr_in& dst, int8_t assignedId) {
        PktJoinAck ack{};
        fillMagic(ack.magic);
        ack.msgType = PKT_JOIN_ACK;
        ack.playerId = assignedId;
        ack.mapId = static_cast<uint8_t>(gs.selectedMap);
        ack.battleMode = static_cast<uint8_t>(gs.battleMode);
        ack.mutatorMode = static_cast<uint8_t>(gs.mutatorMode);
        ack.fragLimit = static_cast<uint16_t>(std::clamp(gs.fragLimit, 1, 999));
        ack.ctfCaptureLimit = static_cast<uint8_t>(std::clamp(gs.ctfCaptureLimit, 1, 99));
        copyStrFixed(ack.serverName, sizeof(ack.serverName), serverName);
        udpSendTo(gameSock, &ack, sizeof(ack), dst);
    }

    void sendJoinRequest(const GameState& gs) {
        PktJoinReq req{};
        fillMagic(req.magic);
        req.msgType = PKT_JOIN_REQ;
        std::string cs = trimString(gs.playerProfile.callsign);
        if (cs.empty()) cs = "PLAYER";
        copyStrFixed(req.callsign, sizeof(req.callsign), cs);
        req.chassisStyle = static_cast<uint8_t>(std::clamp(gs.playerProfile.chassisStyle, 0, CHASSIS_COUNT - 1));
        req.visorStyle = static_cast<uint8_t>(std::clamp(gs.playerProfile.visorStyle, 0, VISOR_COUNT - 1));
        req.armorColorIdx = static_cast<uint8_t>(std::clamp(gs.playerProfile.armorColorIdx, 0, PALETTE_COUNT - 1));
        req.visorColorIdx = static_cast<uint8_t>(std::clamp(gs.playerProfile.visorColorIdx, 0, PALETTE_COUNT - 1));
        req.auraStyle = static_cast<uint8_t>(std::clamp(gs.playerProfile.auraStyle, 0, AURA_COUNT - 1));
        req.flags = gs.player.autoSwitchPickup ? 1 : 0;
        udpSendTo(gameSock, &req, sizeof(req), serverAddr);
    }

    void sendDisconnectPkt(const sockaddr_in& dst, uint8_t reason) {
        PktDisconnect pkt{};
        fillMagic(pkt.magic);
        pkt.msgType = PKT_DISCONNECT;
        pkt.reason = reason;
        udpSendTo(gameSock, &pkt, sizeof(pkt), dst);
    }

    void packFighterState(const Fighter& f, NetFighterState& out) {
        std::memset(&out, 0, sizeof(out));
        out.id = static_cast<int8_t>(f.id);
        uint8_t fl = 0;
        if (f.alive)                    fl |= FFLAG_ALIVE;
        if (f.isBot)                    fl |= FFLAG_IS_BOT;
        if (f.isRemoteHuman)            fl |= FFLAG_IS_REMOTE;
        if (f.onGround)                 fl |= FFLAG_ON_GROUND;
        if (f.isSliding)                fl |= FFLAG_IS_SLIDING;
        if (f.lightningActive)          fl |= FFLAG_LIGHTNING;
        if (f.hitFlashTimer > 0.01f)    fl |= FFLAG_HIT_FLASH;
        if (f.muzzleFlashTimer > 0.01f) fl |= FFLAG_MUZZLE_FLASH;
        out.flags = fl;
        out.team = static_cast<uint8_t>(std::clamp(f.team, 0, 2));
        copyStrFixed(out.name, sizeof(out.name), f.name);
        out.chassisStyle = static_cast<uint8_t>(std::clamp(f.custom.chassisStyle, 0, CHASSIS_COUNT - 1));
        out.visorStyle = static_cast<uint8_t>(std::clamp(f.custom.visorStyle, 0, VISOR_COUNT - 1));
        out.armorColorIdx = static_cast<uint8_t>(std::clamp(f.custom.armorColorIdx, 0, PALETTE_COUNT - 1));
        out.visorColorIdx = static_cast<uint8_t>(std::clamp(f.custom.visorColorIdx, 0, PALETTE_COUNT - 1));
        out.auraStyle = static_cast<uint8_t>(std::clamp(f.custom.auraStyle, 0, AURA_COUNT - 1));
        out.archetype = static_cast<uint8_t>(f.archetype);
        out.pos[0] = f.pos.x; out.pos[1] = f.pos.y; out.pos[2] = f.pos.z;
        out.vel[0] = f.vel.x; out.vel[1] = f.vel.y; out.vel[2] = f.vel.z;
        out.yaw = f.yaw;
        out.pitch = f.pitch;
        out.eyeHeight = f.eyeHeightCurrent;
        out.health = static_cast<int16_t>(std::clamp(f.health, -1000, 1000));
        out.armor = static_cast<int16_t>(std::clamp(f.armor, 0, 1000));
        out.shieldHP = static_cast<int16_t>(std::clamp(f.shieldHP, 0, 1000));
        out.frags = static_cast<int16_t>(std::clamp(f.frags, -1000, 10000));
        out.deaths = static_cast<int16_t>(std::clamp(f.deaths, 0, 10000));
        out.weapon = static_cast<uint8_t>(f.weapon);
        uint16_t wMask = 0;
        for (int w = 0; w < static_cast<int>(WeaponType::COUNT); ++w) {
            if (f.hasWeapon[w]) wMask |= static_cast<uint16_t>(1u << w);
            out.ammo[w] = static_cast<uint16_t>(std::clamp(f.ammo[w], 0, 65535));
        }
        out.hasWeaponMask = wMask;
        out.blinkCooldown = f.blinkCooldown;
        out.heldActive = static_cast<uint8_t>(f.heldActive);
        out.activeCharges = static_cast<uint8_t>(std::clamp(f.activeCharges, 0, 255));
        out.quadTimer = f.quadTimer;
        out.lightningEnd[0] = f.lightningEnd.x;
        out.lightningEnd[1] = f.lightningEnd.y;
        out.lightningEnd[2] = f.lightningEnd.z;
    }

    void observeHostEvents(const GameState& gs) {
        // 1. Track latest feed line
        if (!gs.feed.empty()) {
            const FeedEvent& latest = gs.feed.back();
            if (latest.text != hostObservedFeedText || latest.timer > hostObservedFeedTimer + 0.15f) {
                ++hostFeedSeq;
                hostLatestFeedText = latest.text;
                hostLatestFeedColor = latest.color;
            }
            hostObservedFeedText = latest.text;
            hostObservedFeedTimer = latest.timer;
        }

        // 2. Track latest rail/ion beam
        if (!gs.railBeams.empty()) {
            const RailBeam& b = gs.railBeams.back();
            bool diffStart = lengthSq(b.start - hostObservedBeamStart) > 0.01f;
            bool diffEnd = lengthSq(b.end - hostObservedBeamEnd) > 0.01f;
            if ((diffStart || diffEnd) && b.life >= b.maxLife - 0.12f) {
                ++hostBeamSeq;
                hostLatestBeamStart = b.start;
                hostLatestBeamEnd = b.end;
                hostLatestBeamColor = b.color;
                hostObservedBeamStart = b.start;
                hostObservedBeamEnd = b.end;
            }
        }

        // 3. Track kills for host and remote human clients so clients get juicy kill popups!
        if (gs.killPopup.timer > hostObservedPopupTimer + 0.15f) {
            ++hostKillSeq;
            hostKillKillerId = gs.player.id;
            hostKillVictim = gs.killPopup.victimName;
            hostKillWeapon = gs.killPopup.weaponShort;
            hostKillMedalLabel = gs.killPopup.medalLabel;
            hostKillMedalType = gs.killPopup.medal;
            hostKillMedalColor = gs.killPopup.medalColor;
            hostKillFrags = gs.killPopup.killNumber;
        }
        hostObservedPopupTimer = gs.killPopup.timer;

        // Detect kills scored by remote human players
        int newVictimId = -1;
        std::string newVictimName = "RIVAL";
        auto checkVictim = [&](const Fighter& f) {
            auto it = hostPrevDeaths.find(f.id);
            if (it != hostPrevDeaths.end() && f.deaths > it->second) {
                newVictimId = f.id;
                newVictimName = f.name;
            }
            hostPrevDeaths[f.id] = f.deaths;
        };
        checkVictim(gs.player);
        for (const auto& b : gs.bots) checkVictim(b);

        for (const auto& b : gs.bots) {
            auto it = hostPrevFrags.find(b.id);
            if (b.isRemoteHuman && it != hostPrevFrags.end() && b.frags > it->second) {
                ++hostKillSeq;
                hostKillKillerId = b.id;
                hostKillVictim = (newVictimId != -1 && newVictimId != b.id) ? newVictimName : "ENEMY";
                int wIdx = std::clamp(static_cast<int>(b.weapon), 0, static_cast<int>(WeaponType::COUNT) - 1);
                hostKillWeapon = WEAPON_TABLE[wIdx].shortName;
                if (b.multiKillCount >= 3) {
                    hostKillMedalType = MedalType::TripleKill;
                    hostKillMedalLabel = "TRIPLE KILL";
                    hostKillMedalColor = {1.0f, 0.35f, 0.95f};
                } else if (b.multiKillCount == 2) {
                    hostKillMedalType = MedalType::DoubleKill;
                    hostKillMedalLabel = "DOUBLE KILL";
                    hostKillMedalColor = {1.0f, 0.85f, 0.20f};
                } else if (b.isSliding) {
                    hostKillMedalType = MedalType::SlideKill;
                    hostKillMedalLabel = "SLIDE FRAG";
                    hostKillMedalColor = {0.20f, 0.92f, 1.0f};
                } else if (b.killStreak >= 5) {
                    hostKillMedalType = MedalType::Unstoppable;
                    hostKillMedalLabel = "UNSTOPPABLE";
                    hostKillMedalColor = {1.0f, 0.30f, 0.20f};
                } else {
                    hostKillMedalType = MedalType::None;
                    hostKillMedalLabel.clear();
                    hostKillMedalColor = {1.0f, 0.85f, 0.20f};
                }
                hostKillFrags = b.frags;
            }
            hostPrevFrags[b.id] = b.frags;
        }
        hostPrevFrags[gs.player.id] = gs.player.frags;

        // 4. Track taunt triggers for all fighters (host, bots, and remote humans)
        auto checkTaunt = [&](const Fighter& f) {
            float prevT = 0.0f;
            auto it = hostPrevTauntTimer.find(f.id);
            if (it != hostPrevTauntTimer.end()) prevT = it->second;
            if (f.tauntBubbleTimer > prevT + 0.15f && !f.tauntText.empty()) {
                ++hostTauntSeq;
                hostTauntFighterId = f.id;
                hostTauntText = f.tauntText;
            }
            hostPrevTauntTimer[f.id] = f.tauntBubbleTimer;
        };
        checkTaunt(gs.player);
        for (const auto& b : gs.bots) checkTaunt(b);
    }

    void broadcastSnapshots(const GameState& gs) {
        if (clients.empty()) return;

        ++snapSeq;

        // Collect fighters (host + bots/remote humans, up to MAX_NET_FIGHTERS)
        std::array<NetFighterState, MAX_NET_FIGHTERS> fighterBuf{};
        int numFighters = 0;
        packFighterState(gs.player, fighterBuf[numFighters++]);
        for (const auto& b : gs.bots) {
            if (numFighters >= MAX_NET_FIGHTERS) break;
            packFighterState(b, fighterBuf[numFighters++]);
        }

        // Collect projectiles (up to MAX_NET_PROJECTILES)
        std::array<NetProjState, MAX_NET_PROJECTILES> projBuf{};
        int numProjs = 0;
        for (const auto& p : gs.projectiles) {
            if (numProjs >= MAX_NET_PROJECTILES) break;
            NetProjState& np = projBuf[numProjs++];
            np.ownerId = static_cast<int8_t>(p.ownerId);
            np.type = static_cast<uint8_t>(p.type);
            uint8_t pf = 0;
            if (p.boostedQuad) pf |= PFLAG_BOOSTED_QUAD;
            if (p.reflected)   pf |= PFLAG_REFLECTED;
            np.flags = pf;
            np.pos[0] = p.pos.x; np.pos[1] = p.pos.y; np.pos[2] = p.pos.z;
            np.vel[0] = p.vel.x; np.vel[1] = p.vel.y; np.vel[2] = p.vel.z;
        }

        // Collect Chrono Domes (up to MAX_NET_DOMES)
        std::array<NetDomeState, MAX_NET_DOMES> domeBuf{};
        int numDomes = 0;
        for (const auto& d : gs.chronoDomes) {
            if (numDomes >= MAX_NET_DOMES) break;
            NetDomeState& nd = domeBuf[numDomes++];
            nd.ownerId = static_cast<int8_t>(d.ownerId);
            nd.pos[0] = d.pos.x; nd.pos[1] = d.pos.y; nd.pos[2] = d.pos.z;
            nd.radius = d.radius;
            nd.life = d.life;
        }

        // Build active pickups 64-bit mask covering all map pickups cleanly
        uint64_t pickupMask = 0;
        size_t maxPick = std::min<size_t>(gs.map.pickups.size(), 64);
        for (size_t i = 0; i < maxPick; ++i) {
            if (gs.map.pickups[i].active) {
                pickupMask |= (1ULL << i);
            }
        }

        // Assemble shared V4 snapshot header
        PktSnapshotHeader hdr{};
        fillMagic(hdr.magic);
        hdr.msgType = PKT_SNAPSHOT;
        hdr.snapSeq = snapSeq;
        hdr.matchTime = gs.matchTime;
        hdr.mapId = static_cast<uint8_t>(gs.selectedMap);
        hdr.screen = static_cast<uint8_t>(gs.screen);
        hdr.introTimer = gs.introTimer;
        hdr.battleMode = static_cast<uint8_t>(gs.battleMode);
        hdr.mutatorMode = static_cast<uint8_t>(gs.mutatorMode);
        hdr.activeMutator = static_cast<uint8_t>(gs.activeMutator);
        hdr.mutatorTimer = gs.mutatorTimer;
        hdr.fragLimit = static_cast<uint16_t>(std::clamp(gs.fragLimit, 1, 999));
        hdr.ctfCaptureLimit = static_cast<uint8_t>(std::clamp(gs.ctfCaptureLimit, 1, 99));
        hdr.teamScore[0] = static_cast<uint8_t>(std::clamp(gs.teamScore[0], 0, 255));
        hdr.teamScore[1] = static_cast<uint8_t>(std::clamp(gs.teamScore[1], 0, 255));
        for (int fi = 0; fi < 2; ++fi) {
            hdr.flags[fi].pos[0] = gs.flags[fi].pos.x;
            hdr.flags[fi].pos[1] = gs.flags[fi].pos.y;
            hdr.flags[fi].pos[2] = gs.flags[fi].pos.z;
            hdr.flags[fi].carrierId = static_cast<int8_t>(gs.flags[fi].carrierId);
            hdr.flags[fi].atHome = gs.flags[fi].atHome ? 1 : 0;
            hdr.flags[fi].dropReturnTimer = gs.flags[fi].dropReturnTimer;
        }
        hdr.musicIntensity = packColor(gs.musicIntensity);
        hdr.playerWon = gs.playerWon ? 1 : 0;
        copyStrFixed(hdr.winnerName, sizeof(hdr.winnerName), gs.winnerName);
        hdr.numFighters = static_cast<uint8_t>(numFighters);
        hdr.numProjectiles = static_cast<uint8_t>(numProjs);
        hdr.numDomes = static_cast<uint8_t>(numDomes);
        hdr.activePickupsMask = pickupMask;

        hdr.feedSeq = hostFeedSeq;
        copyStrFixed(hdr.feedText, sizeof(hdr.feedText), hostLatestFeedText);
        hdr.feedColor[0] = packColor(hostLatestFeedColor.x);
        hdr.feedColor[1] = packColor(hostLatestFeedColor.y);
        hdr.feedColor[2] = packColor(hostLatestFeedColor.z);

        hdr.beamSeq = hostBeamSeq;
        hdr.beamStart[0] = hostLatestBeamStart.x;
        hdr.beamStart[1] = hostLatestBeamStart.y;
        hdr.beamStart[2] = hostLatestBeamStart.z;
        hdr.beamEnd[0] = hostLatestBeamEnd.x;
        hdr.beamEnd[1] = hostLatestBeamEnd.y;
        hdr.beamEnd[2] = hostLatestBeamEnd.z;
        hdr.beamColor[0] = packColor(hostLatestBeamColor.x);
        hdr.beamColor[1] = packColor(hostLatestBeamColor.y);
        hdr.beamColor[2] = packColor(hostLatestBeamColor.z);

        hdr.killSeq = hostKillSeq;
        hdr.killKillerId = static_cast<int8_t>(hostKillKillerId);
        copyStrFixed(hdr.killVictim, sizeof(hdr.killVictim), hostKillVictim);
        copyStrFixed(hdr.killWeapon, sizeof(hdr.killWeapon), hostKillWeapon);
        copyStrFixed(hdr.killMedalLabel, sizeof(hdr.killMedalLabel), hostKillMedalLabel);
        hdr.killMedalType = static_cast<uint8_t>(hostKillMedalType);
        hdr.killMedalColor[0] = packColor(hostKillMedalColor.x);
        hdr.killMedalColor[1] = packColor(hostKillMedalColor.y);
        hdr.killMedalColor[2] = packColor(hostKillMedalColor.z);
        hdr.killFrags = static_cast<uint16_t>(std::clamp(hostKillFrags, 0, 65535));

        hdr.tauntSeq = hostTauntSeq;
        hdr.tauntFighterId = static_cast<int8_t>(hostTauntFighterId);
        copyStrFixed(hdr.tauntText, sizeof(hdr.tauntText), hostTauntText);

        hdr.tourRound = static_cast<uint8_t>(std::clamp(gs.tourRound, 0, 255));
        hdr.tourFinished = gs.tourFinished ? 1 : 0;
        hdr.tourCount = static_cast<uint8_t>(std::min<size_t>(gs.tourPoints.size(), 8));
        for (int ti = 0; ti < hdr.tourCount; ++ti) {
            copyStrFixed(hdr.tour[ti].name, sizeof(hdr.tour[ti].name), gs.tourPoints[ti].first);
            hdr.tour[ti].total = static_cast<int16_t>(std::clamp(gs.tourPoints[ti].second, -999, 9999));
            int rp = 0;
            for (const auto& rr : gs.tourRoundResult) if (rr.first == gs.tourPoints[ti].first) rp = rr.second;
            hdr.tour[ti].round = static_cast<int16_t>(std::clamp(rp, -999, 9999));
        }

        // Write shared variable payload after header
        uint8_t pktBuf[4096];
        size_t offset = sizeof(PktSnapshotHeader);
        if (numFighters > 0) {
            size_t bytes = static_cast<size_t>(numFighters) * sizeof(NetFighterState);
            std::memcpy(pktBuf + offset, fighterBuf.data(), bytes);
            offset += bytes;
        }
        if (numProjs > 0) {
            size_t bytes = static_cast<size_t>(numProjs) * sizeof(NetProjState);
            std::memcpy(pktBuf + offset, projBuf.data(), bytes);
            offset += bytes;
        }
        if (numDomes > 0) {
            size_t bytes = static_cast<size_t>(numDomes) * sizeof(NetDomeState);
            std::memcpy(pktBuf + offset, domeBuf.data(), bytes);
            offset += bytes;
        }

        ++snapTick;
        // Customize per-client RTT echo & damageDealt counter and send
        for (const auto& peer : clients) {
            if (!isPrivateLan(ntohl(peer.addr.sin_addr.s_addr)) && (snapTick & 1u)) continue;
            hdr.echoClientTimeMs = peer.lastClientTimeMs;
            const Fighter* pf = gs.getFighterById(peer.fighterId);
            hdr.recipientDamageDealt = pf ? static_cast<uint32_t>(std::max(0, pf->damageDealt)) : 0u;
            hdr.recipientHeadshots = pf ? static_cast<uint32_t>(std::max(0, pf->headshotHits)) : 0u;
            // Peers that are not on a private LAN (internet / playit tunnel shows up as 127.0.0.1)
            // get snapshots kept under the ~1472-byte UDP payload limit to avoid IP fragmentation,
            // which many routers/tunnels drop. We shed projectiles first (visual only).
            uint32_t peerIp = ntohl(peer.addr.sin_addr.s_addr);
            constexpr size_t SAFE_UDP_PAYLOAD = 1400;
            if (offset > SAFE_UDP_PAYLOAD && !isPrivateLan(peerIp)) {
                size_t fixed = sizeof(PktSnapshotHeader) + static_cast<size_t>(numFighters) * sizeof(NetFighterState) +
                               static_cast<size_t>(numDomes) * sizeof(NetDomeState);
                size_t room = (SAFE_UDP_PAYLOAD > fixed) ? (SAFE_UDP_PAYLOAD - fixed) / sizeof(NetProjState) : 0;
                size_t keep = std::min<size_t>(static_cast<size_t>(numProjs), room);
                PktSnapshotHeader h2 = hdr;
                h2.numProjectiles = static_cast<uint8_t>(keep);
                uint8_t small[SAFE_UDP_PAYLOAD + 64];
                size_t o2 = 0;
                std::memcpy(small, &h2, sizeof(h2)); o2 += sizeof(h2);
                std::memcpy(small + o2, fighterBuf.data(), static_cast<size_t>(numFighters) * sizeof(NetFighterState));
                o2 += static_cast<size_t>(numFighters) * sizeof(NetFighterState);
                std::memcpy(small + o2, projBuf.data(), keep * sizeof(NetProjState));
                o2 += keep * sizeof(NetProjState);
                std::memcpy(small + o2, domeBuf.data(), static_cast<size_t>(numDomes) * sizeof(NetDomeState));
                o2 += static_cast<size_t>(numDomes) * sizeof(NetDomeState);
                udpSendTo(gameSock, small, o2, peer.addr);
                continue;
            }
            std::memcpy(pktBuf, &hdr, sizeof(PktSnapshotHeader));
            udpSendTo(gameSock, pktBuf, offset, peer.addr);
        }
    }

    void broadcastLanBeacon(const GameState& gs) {
        PktLanBeacon beacon{};
        fillMagic(beacon.magic);
        beacon.msgType = PKT_LAN_BEACON;
        copyStrFixed(beacon.serverName, sizeof(beacon.serverName), serverName);
        beacon.gamePort = hostPort;
        beacon.mapId = static_cast<uint8_t>(gs.selectedMap);
        int totalHumans = 1 + static_cast<int>(clients.size());
        beacon.playerCount = static_cast<uint8_t>(std::clamp(totalHumans, 1, MAX_NET_FIGHTERS));
        beacon.maxPlayers = static_cast<uint8_t>(MAX_NET_FIGHTERS);

        auto sendFrom = [&](uint32_t srcIp, uint32_t dstIp) {
            SocketHandle t = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
            if (t == INVALID_SOCK) return false;
            enableBroadcast(t);
            sockaddr_in src{};
            src.sin_family = AF_INET;
            src.sin_addr.s_addr = htonl(srcIp);
            sockaddr_in dst{};
            dst.sin_family = AF_INET;
            dst.sin_port = htons(LAN_BEACON_PORT);
            dst.sin_addr.s_addr = htonl(dstIp);
            bool ok = bind(t, reinterpret_cast<const sockaddr*>(&src), sizeof(src)) == 0 &&
                      udpSendTo(t, &beacon, sizeof(beacon), dst);
            closeSocket(t);
            return ok;
        };

        // One beacon per adapter, sent FROM that adapter's own IP to its directed broadcast address.
        // (A single 255.255.255.255 send leaves through only one adapter and carries that adapter's
        // source IP - e.g. a VPN/Tailscale/Hyper-V address - so other PCs would list an unreachable IP.)
        auto ifs = listLocalIfaces(gameSock);
        bool any = false;
        for (const auto& f : ifs) any |= sendFrom(f.ip, f.broadcast);
        // Loopback so a second window on this same PC can also see the server.
        (void)any;
        sendFrom(0x7F000001u, 0x7F000001u);
    }

    bool applySnapshotOnClient(GameState& gs, const uint8_t* data, int len) {
        if (len < static_cast<int>(sizeof(PktSnapshotHeader))) return false;

        PktSnapshotHeader hdr{};
        std::memcpy(&hdr, data, sizeof(hdr));

        if (hdr.numFighters > MAX_NET_FIGHTERS ||
            hdr.numProjectiles > MAX_NET_PROJECTILES ||
            hdr.numDomes > MAX_NET_DOMES) {
            return false;
        }

        size_t expectedSize = sizeof(PktSnapshotHeader) +
                              static_cast<size_t>(hdr.numFighters) * sizeof(NetFighterState) +
                              static_cast<size_t>(hdr.numProjectiles) * sizeof(NetProjState) +
                              static_cast<size_t>(hdr.numDomes) * sizeof(NetDomeState);
        if (static_cast<size_t>(len) < expectedSize) return false;

        // Ignore out-of-order / duplicate snapshots
        if (hasReceivedSnap && static_cast<int32_t>(hdr.snapSeq - lastSnapSeq) <= 0) {
            return false;
        }
        hasReceivedSnap = true;
        lastSnapSeq = hdr.snapSeq;
        lastServerRecvTime = monotonicSeconds();

        // Update RTT ping from echoed client timestamp and sync to gs.currentPingMs
        if (hdr.echoClientTimeMs != 0) {
            uint32_t nowM = monotonicMs();
            uint32_t rtt = nowM - hdr.echoClientTimeMs;
            if (rtt < 2500u) {
                pingMs = (pingMs == 0) ? static_cast<int>(rtt)
                                       : static_cast<int>(pingMs * 0.80f + static_cast<float>(rtt) * 0.20f);
            }
        }
        gs.currentPingMs = pingMs;

        bool mapChanged = false;
        MapId srvMap = static_cast<MapId>(std::clamp<int>(hdr.mapId, 0, static_cast<int>(MapId::COUNT) - 1));
        if (gs.selectedMap != srvMap || gs.map.id != srvMap || gs.map.brushes.empty()) {
            gs.selectedMap = srvMap;
            gs.map = buildArenaMap(srvMap);
            mapChanged = true;
        }

        gs.matchTime = hdr.matchTime;
        gs.introTimer = hdr.introTimer;
        gs.battleMode = static_cast<BattleMode>(std::clamp<int>(hdr.battleMode, 0, static_cast<int>(BattleMode::CaptureTheFlag)));
        gs.mutatorMode = static_cast<MutatorMode>(std::clamp<int>(hdr.mutatorMode, 0, static_cast<int>(MutatorMode::COUNT) - 1));
        gs.activeMutator = static_cast<MutatorType>(std::clamp<int>(hdr.activeMutator, 0, 3));
        gs.mutatorTimer = hdr.mutatorTimer;
        gs.fragLimit = std::max<int>(1, hdr.fragLimit);
        gs.ctfCaptureLimit = std::max<int>(1, static_cast<int>(hdr.ctfCaptureLimit));
        gs.musicIntensity = unpackColor(hdr.musicIntensity);
        gs.winnerName = readStrFixed(hdr.winnerName, sizeof(hdr.winnerName));

        // Sync CTF Flag states & team scores with client-side announcer cues
        bool anyCaptureThisSnap = false;
        for (int fi = 0; fi < 2; ++fi) {
            int newScore = static_cast<int>(hdr.teamScore[fi]);
            if (hasAppliedLocal && gs.battleMode == BattleMode::CaptureTheFlag && newScore > prevTeamScore[fi]) {
                anyCaptureThisSnap = true;
            }
            gs.teamScore[fi] = newScore;
            prevTeamScore[fi] = newScore;
        }
        if (anyCaptureThisSnap) {
            gs.pushSound(SoundId::AnnounceFlagCaptured, 0.95f);
        }

        for (int fi = 0; fi < 2; ++fi) {
            gs.flags[fi].team = fi + 1;
            gs.flags[fi].homePos = (fi == 0) ? gs.map.redFlagPos : gs.map.blueFlagPos;
            gs.flags[fi].pos = {hdr.flags[fi].pos[0], hdr.flags[fi].pos[1], hdr.flags[fi].pos[2]};
            int newCarrier = static_cast<int>(hdr.flags[fi].carrierId);
            bool newAtHome = (hdr.flags[fi].atHome != 0);
            gs.flags[fi].carrierId = newCarrier;
            gs.flags[fi].atHome = newAtHome;
            gs.flags[fi].dropReturnTimer = hdr.flags[fi].dropReturnTimer;

            if (hasAppliedLocal && gs.battleMode == BattleMode::CaptureTheFlag && !anyCaptureThisSnap) {
                if (prevFlagCarrier[fi] == -1 && newCarrier != -1) {
                    gs.pushSound(SoundId::AnnounceFlagTaken, 0.90f);
                } else if (!prevFlagAtHome[fi] && newAtHome) {
                    gs.pushSound(SoundId::AnnounceFlagReturned, 0.85f);
                }
            }
            prevFlagCarrier[fi] = newCarrier;
            prevFlagAtHome[fi] = newAtHome;
        }

        // Sync match screen cleanly without overriding local Pause during active play
        GameScreen srvScreen = static_cast<GameScreen>(std::clamp<int>(hdr.screen, 0, static_cast<int>(GameScreen::Lobby)));
        if (srvScreen == GameScreen::Lobby) {
            if (gs.screen == GameScreen::Servers || gs.screen == GameScreen::Lobby || gs.screen == GameScreen::Title) {
                gs.screen = GameScreen::Lobby;
            }
        } else if (srvScreen == GameScreen::MatchOver) {
            gs.screen = GameScreen::MatchOver;
        } else if (srvScreen == GameScreen::IntroCinematic || srvScreen == GameScreen::Playing) {
            if (gs.screen != GameScreen::Paused || srvScreen == GameScreen::IntroCinematic) {
                gs.screen = srvScreen;
            }
        }

        // Sync map pickups 64-bit bitmask & play local pickup sounds on nearby collection
        uint64_t pickupMask = hdr.activePickupsMask;
        size_t maxPick = std::min<size_t>(gs.map.pickups.size(), 64);
        for (size_t i = 0; i < maxPick; ++i) {
            bool nowActive = ((pickupMask >> i) & 1ULL) != 0;
            if (hasAppliedLocal && gs.map.pickups[i].active && !nowActive) {
                float d = length(gs.map.pickups[i].pos - gs.player.pos);
                if (d < 3.2f) {
                    gs.pushSound(pickupCollectSound(gs.map.pickups[i].type), 0.85f);
                }
            }
            gs.map.pickups[i].active = nowActive;
        }

        // Parse fighters
        size_t offset = sizeof(PktSnapshotHeader);
        std::vector<Fighter> updatedBots;
        updatedBots.reserve(hdr.numFighters);

        auto copyCommonFighterFields = [](Fighter& dst, const NetFighterState& nf) {
            dst.id = nf.id;
            dst.team = std::clamp<int>(nf.team, 0, 2);
            dst.alive = (nf.flags & FFLAG_ALIVE) != 0;
            dst.isBot = (nf.flags & FFLAG_IS_BOT) != 0;
            dst.isRemoteHuman = (nf.flags & FFLAG_IS_REMOTE) != 0;
            dst.onGround = (nf.flags & FFLAG_ON_GROUND) != 0;
            dst.isSliding = (nf.flags & FFLAG_IS_SLIDING) != 0;
            dst.lightningActive = (nf.flags & FFLAG_LIGHTNING) != 0;
            dst.name = readStrFixed(nf.name, sizeof(nf.name));
            dst.custom.callsign = dst.name;
            dst.custom.chassisStyle = std::clamp<int>(nf.chassisStyle, 0, CHASSIS_COUNT - 1);
            dst.custom.visorStyle = std::clamp<int>(nf.visorStyle, 0, VISOR_COUNT - 1);
            dst.custom.armorColorIdx = std::clamp<int>(nf.armorColorIdx, 0, PALETTE_COUNT - 1);
            dst.custom.visorColorIdx = std::clamp<int>(nf.visorColorIdx, 0, PALETTE_COUNT - 1);
            dst.custom.auraStyle = std::clamp<int>(nf.auraStyle, 0, AURA_COUNT - 1);
            dst.accentColor = dst.custom.armorColor();
            dst.archetype = static_cast<BotArchetype>(std::clamp<int>(nf.archetype, 0, 4));
            dst.vel = {nf.vel[0], nf.vel[1], nf.vel[2]};
            dst.eyeHeightCurrent = nf.eyeHeight;
            dst.health = nf.health;
            dst.armor = nf.armor;
            dst.shieldHP = nf.shieldHP;
            dst.frags = nf.frags;
            dst.deaths = nf.deaths;
            dst.weapon = static_cast<WeaponType>(std::clamp<int>(nf.weapon, 0, static_cast<int>(WeaponType::COUNT) - 1));
            for (int w = 0; w < static_cast<int>(WeaponType::COUNT); ++w) {
                dst.hasWeapon[w] = ((nf.hasWeaponMask >> w) & 1u) != 0;
                dst.ammo[w] = static_cast<int>(nf.ammo[w]);
            }
            dst.blinkCooldown = nf.blinkCooldown;
            dst.heldActive = static_cast<ActiveAbilityType>(std::clamp<int>(nf.heldActive, 0, static_cast<int>(ActiveAbilityType::COUNT) - 1));
            dst.activeCharges = nf.activeCharges;
            dst.quadTimer = nf.quadTimer;
            dst.lightningEnd = {nf.lightningEnd[0], nf.lightningEnd[1], nf.lightningEnd[2]};
        };

        for (int i = 0; i < hdr.numFighters; ++i) {
            NetFighterState nf{};
            std::memcpy(&nf, data + offset, sizeof(nf));
            offset += sizeof(nf);

            Vec3 srvPos = {nf.pos[0], nf.pos[1], nf.pos[2]};
            bool nowAlive = (nf.flags & FFLAG_ALIVE) != 0;
            bool nowHitFlash = (nf.flags & FFLAG_HIT_FLASH) != 0;
            bool nowMuzzle = (nf.flags & FFLAG_MUZZLE_FLASH) != 0;

            if (nf.id == gs.localPlayerId) {
                Fighter& lp = gs.player;
                bool respawned = (!prevLocalAlive && nowAlive);
                float posErr = length(srvPos - lp.pos);

                if (!hasAppliedLocal || respawned || posErr > 4.5f) {
                    lp.pos = srvPos;
                    if (!hasAppliedLocal || respawned) {
                        lp.yaw = nf.yaw;
                        lp.pitch = clampf(nf.pitch, -1.48f, 1.48f);
                    }
                } else {
                    lp.pos = lerp(lp.pos, srvPos, 0.45f);
                }

                copyCommonFighterFields(lp, nf);
                lp.isBot = false;
                lp.isRemoteHuman = false;
                if (nowHitFlash) lp.hitFlashTimer = std::max(lp.hitFlashTimer, 0.14f);

                // Trigger responsive local audio & HUD feedback from authoritative deltas
                if (hasAppliedLocal) {
                    int wIdx = static_cast<int>(lp.weapon);
                    if (lp.weapon != prevLocalWeapon) {
                        lp.weaponSwitchAnim = 1.0f;
                        gs.pushSound(SoundId::WeaponSwitch, 0.6f);
                    } else if ((lp.ammo[wIdx] < prevLocalAmmo[wIdx]) || (nowMuzzle && lp.muzzleFlashTimer <= 0.0f)) {
                        lp.weaponRecoil = 0.28f;
                        lp.muzzleFlashTimer = 0.06f;
                        gs.pushSound(weaponFireSound(lp.weapon), 0.85f);
                    }

                    if (nowAlive && (lp.health < prevLocalHealth || lp.armor < prevLocalArmor)) {
                        lp.hurtFlashTimer = 0.30f;
                        gs.screenShake = std::max(gs.screenShake, 0.16f);
                        gs.pushSound(SoundId::PlayerHurt, 0.85f);
                    }
                    if (prevLocalAlive && !nowAlive) {
                        gs.screenShake = std::max(gs.screenShake, 0.35f);
                        gs.pushSound(SoundId::FragDeath, 0.90f);
                    }
                    if (lp.frags > prevLocalFrags) {
                        gs.hitmarkerTimer = 0.32f;
                        gs.hitmarkerKill = true;
                        gs.pushSound(SoundId::FragKill, 0.90f);
                    } else if (hdr.recipientDamageDealt > prevLocalDamageDealt) {
                        uint32_t delta = hdr.recipientDamageDealt - prevLocalDamageDealt;
                        gs.hitmarkerTimer = 0.22f;
                        gs.hitmarkerKill = false;
                        SoundId beep = (delta >= 60u) ? SoundId::HitBeepHigh
                                     : (delta >= 20u) ? SoundId::HitBeepMid
                                                      : SoundId::HitBeepLow;
                        gs.pushSound(beep, 0.80f);
                    }
                    if (lp.blinkCooldown > prevLocalBlinkCd + 1.0f) {
                        gs.pushSound(SoundId::PhaseBlink, 0.85f);
                    }
                    if (lp.isSliding && !prevLocalSliding) {
                        gs.pushSound(SoundId::SlideStart, 0.72f);
                    }
                }

                if (hasAppliedLocal && hdr.recipientHeadshots > prevLocalHeadshots) {
                    gs.headshotMarkerTimer = 0.55f;
                    gs.pushSound(SoundId::HitBeepHigh, 0.75f, 1.35f);
                }
                prevLocalHeadshots = hdr.recipientHeadshots;
                hasAppliedLocal = true;
                prevLocalDamageDealt = hdr.recipientDamageDealt;
                prevLocalHealth = lp.health;
                prevLocalArmor = lp.armor;
                prevLocalFrags = lp.frags;
                prevLocalAlive = nowAlive;
                prevLocalSliding = lp.isSliding;
                prevLocalBlinkCd = lp.blinkCooldown;
                prevLocalWeapon = lp.weapon;
                prevLocalAmmo = lp.ammo;
            } else {
                // Find existing entry in gs.bots to preserve smooth interpolation & taunt bubbles
                const Fighter* existing = nullptr;
                for (const auto& ob : gs.bots) {
                    if (ob.id == nf.id) {
                        existing = &ob;
                        break;
                    }
                }

                Fighter rfFighter = existing ? *existing : Fighter{};
                bool prevAlive = existing ? existing->alive : false;
                float prevMuzzle = existing ? existing->muzzleFlashTimer : 0.0f;

                if (!existing || (!prevAlive && nowAlive) || length(srvPos - rfFighter.pos) > 5.5f) {
                    rfFighter.pos = srvPos;
                    rfFighter.yaw = nf.yaw;
                    rfFighter.pitch = clampf(nf.pitch, -1.48f, 1.48f);
                } else {
                    rfFighter.pos = lerp(rfFighter.pos, srvPos, 0.35f);
                    rfFighter.yaw = lerpAngle(rfFighter.yaw, nf.yaw, 0.40f);
                    rfFighter.pitch = rfFighter.pitch + (clampf(nf.pitch, -1.48f, 1.48f) - rfFighter.pitch) * 0.40f;
                }

                copyCommonFighterFields(rfFighter, nf);
                // Any non-bot fighter in gs.bots on a client (including the Host id=0!) is a remote human
                if (!rfFighter.isBot) rfFighter.isRemoteHuman = true;

                if (nowHitFlash) rfFighter.hitFlashTimer = std::max(rfFighter.hitFlashTimer, 0.14f);
                if (nowMuzzle && prevMuzzle <= 0.0f) {
                    rfFighter.muzzleFlashTimer = 0.07f;
                    float dist = length(rfFighter.pos - gs.player.pos);
                    if (dist < 48.0f) {
                        float vol = clampf(1.0f - dist / 48.0f, 0.08f, 0.65f);
                        gs.pushSound(weaponFireSound(rfFighter.weapon), vol, 1.0f,
                                     computeAudioPan(gs.player, rfFighter.pos));
                    }
                }
                updatedBots.push_back(rfFighter);
            }
        }

        gs.bots = std::move(updatedBots);
        gs.botBrains.resize(gs.bots.size());

        // Compute client-local playerWon accuracy (supports FFA, 1vBots, and CTF teams)
        if (gs.battleMode == BattleMode::CaptureTheFlag && (gs.player.team == 1 || gs.player.team == 2)) {
            int myScore = gs.teamScore[gs.player.team - 1];
            int enemyScore = gs.teamScore[2 - gs.player.team];
            gs.playerWon = (myScore > enemyScore);
        } else {
            gs.playerWon = (!gs.winnerName.empty() && gs.winnerName == gs.player.name);
        }

        // Parse projectiles and detect explosive detonations for local juice
        std::vector<Projectile> newProjs;
        newProjs.reserve(hdr.numProjectiles);
        std::vector<Projectile> newExplosives;

        for (int i = 0; i < hdr.numProjectiles; ++i) {
            NetProjState np{};
            std::memcpy(&np, data + offset, sizeof(np));
            offset += sizeof(np);

            Projectile p{};
            p.ownerId = np.ownerId;
            p.type = static_cast<WeaponType>(std::clamp<int>(np.type, 0, static_cast<int>(WeaponType::COUNT) - 1));
            p.pos = {np.pos[0], np.pos[1], np.pos[2]};
            p.vel = {np.vel[0], np.vel[1], np.vel[2]};
            p.radius = projectileVisualRadius(p.type);
            p.boostedQuad = (np.flags & PFLAG_BOOSTED_QUAD) != 0;
            p.reflected = (np.flags & PFLAG_REFLECTED) != 0;
            newProjs.push_back(p);

            if (p.type == WeaponType::Rocket || p.type == WeaponType::Grenade || p.type == WeaponType::Nova) {
                newExplosives.push_back(p);
            }
        }

        // If an explosive projectile vanished between snapshots, spawn local shockwave & spatial boom
        for (const auto& oldP : prevExplosiveProjs) {
            bool stillAlive = false;
            for (const auto& curP : newExplosives) {
                if (curP.ownerId == oldP.ownerId && curP.type == oldP.type &&
                    length(curP.pos - oldP.pos) < 5.0f) {
                    stillAlive = true;
                    break;
                }
            }
            if (!stillAlive) {
                bool isNova = (oldP.type == WeaponType::Nova);
                Vec3 col = isNova ? Vec3{1.0f, 0.22f, 0.70f} : Vec3{1.0f, 0.52f, 0.14f};
                gs.shockwaves.push_back({oldP.pos, {0.0f, 1.0f, 0.0f}, col, 0.4f,
                                         isNova ? 8.5f : 5.2f, 0.36f, 0.36f});
                float dist = length(oldP.pos - gs.player.pos);
                if (dist < 56.0f) {
                    float vol = clampf(1.0f - dist / 56.0f, 0.12f, 0.90f);
                    gs.pushSound(isNova ? SoundId::NovaExplode : SoundId::RocketExplode,
                                 vol, 1.0f, computeAudioPan(gs.player, oldP.pos));
                }
            }
        }
        prevExplosiveProjs = std::move(newExplosives);
        gs.projectiles = std::move(newProjs);

        // Parse Chrono Domes
        gs.chronoDomes.clear();
        gs.playerInsideEnemyChrono = false;
        for (int i = 0; i < hdr.numDomes; ++i) {
            NetDomeState nd{};
            std::memcpy(&nd, data + offset, sizeof(nd));
            offset += sizeof(nd);

            ChronoDome d{};
            d.ownerId = nd.ownerId;
            d.pos = {nd.pos[0], nd.pos[1], nd.pos[2]};
            d.radius = nd.radius;
            d.life = nd.life;
            d.maxLife = DUR_CHRONO_DOME;
            gs.chronoDomes.push_back(d);

            if (d.ownerId != gs.localPlayerId &&
                length(gs.player.centerPos() - d.pos) <= d.radius) {
                gs.playerInsideEnemyChrono = true;
            }
        }

        // Apply transient events (feed, rail beam, kill popup, taunt)
        if (hdr.feedSeq > clientLastFeedSeq) {
            clientLastFeedSeq = hdr.feedSeq;
            std::string ft = readStrFixed(hdr.feedText, sizeof(hdr.feedText));
            if (!ft.empty()) {
                Vec3 fc = {unpackColor(hdr.feedColor[0]),
                           unpackColor(hdr.feedColor[1]),
                           unpackColor(hdr.feedColor[2])};
                gs.pushFeed(ft, fc);
            }
        }

        if (hdr.beamSeq > clientLastBeamSeq) {
            clientLastBeamSeq = hdr.beamSeq;
            RailBeam rb{};
            rb.start = {hdr.beamStart[0], hdr.beamStart[1], hdr.beamStart[2]};
            rb.end = {hdr.beamEnd[0], hdr.beamEnd[1], hdr.beamEnd[2]};
            rb.color = {unpackColor(hdr.beamColor[0]),
                        unpackColor(hdr.beamColor[1]),
                        unpackColor(hdr.beamColor[2])};
            rb.life = 0.85f;
            rb.maxLife = 0.85f;
            gs.railBeams.push_back(rb);
        }

        if (hdr.killSeq > clientLastKillSeq) {
            clientLastKillSeq = hdr.killSeq;
            if (hdr.killKillerId == gs.localPlayerId) {
                std::string victim = readStrFixed(hdr.killVictim, sizeof(hdr.killVictim));
                std::string wep = readStrFixed(hdr.killWeapon, sizeof(hdr.killWeapon));
                std::string mLabel = readStrFixed(hdr.killMedalLabel, sizeof(hdr.killMedalLabel));
                Vec3 mCol = {unpackColor(hdr.killMedalColor[0]),
                             unpackColor(hdr.killMedalColor[1]),
                             unpackColor(hdr.killMedalColor[2])};
                MedalType mType = static_cast<MedalType>(std::clamp<int>(hdr.killMedalType, 0, static_cast<int>(MedalType::Godlike)));
                gs.triggerKillPopup(victim, wep, mType, mLabel, mCol, static_cast<int>(hdr.killFrags));
                gs.pushSound(SoundId::KillConfirmPopup, 0.88f);
            }
        }

        if (hdr.tauntSeq > clientLastTauntSeq) {
            clientLastTauntSeq = hdr.tauntSeq;
            gs.tourRound = hdr.tourRound;
            gs.tourFinished = hdr.tourFinished != 0;
            gs.tourPoints.clear();
            gs.tourRoundResult.clear();
            for (int ti = 0; ti < std::min<int>(hdr.tourCount, 8); ++ti) {
                std::string nm = readStrFixed(hdr.tour[ti].name, sizeof(hdr.tour[ti].name));
                gs.tourPoints.push_back({nm, hdr.tour[ti].total});
                gs.tourRoundResult.push_back({nm, hdr.tour[ti].round});
            }
            std::string tText = readStrFixed(hdr.tauntText, sizeof(hdr.tauntText));
            Fighter* tf = gs.getFighterById(static_cast<int>(hdr.tauntFighterId));
            if (tf) {
                tf->tauntText = tText.empty() ? "COME GET SOME!" : tText;
                tf->tauntBubbleTimer = 2.6f;
                if (tf->id == gs.localPlayerId) {
                    gs.pushSound(SoundId::PlayerTaunt, 0.90f, 1.0f, 0.0f);
                } else {
                    float dist = length(tf->pos - gs.player.pos);
                    if (dist < 54.0f) {
                        float vol = clampf(1.0f - dist / 54.0f, 0.14f, 0.85f);
                        SoundId snd = tf->isBot ? botVoiceForArchetype(tf->archetype) : SoundId::PlayerTaunt;
                        gs.pushSound(snd, vol, 1.0f, computeAudioPan(gs.player, tf->pos));
                    }
                }
            }
        }

        return mapChanged;
    }

    void tickClientVisuals(GameState& gs, const PlayerInput& localInput, float dt, bool gotSnapThisFrame) {
        // Extrapolate projectiles smoothly between 30Hz snapshots
        for (auto& p : gs.projectiles) {
            p.pos += p.vel * dt;
        }

        // Smooth local camera, RMB precision zoom & walk/bob/recoil animations + gentle inter-snapshot motion
        if (gs.player.alive) {
            if (!gotSnapThisFrame) {
                Vec3 step = gs.player.vel * (dt * 0.9f);   // fuller extrapolation: smoother between 60 Hz snapshots
                if (lengthSq(step) < 0.35f * 0.35f) {
                    gs.player.pos += step;
                }
            }
            float spdXZ = lengthXZ(gs.player.vel);
            if (gs.player.onGround && spdXZ > 0.6f && !gs.player.isSliding) {
                gs.player.bobPhase += dt * (4.0f + spdXZ * 0.52f);
                gs.player.animWalkPhase += dt * (3.5f + spdXZ * 0.6f);
            }
            float targetRoll = clampf(-localInput.moveRight * 0.025f, -0.04f, 0.04f);
            gs.player.strafeRoll += (targetRoll - gs.player.strafeRoll) * std::min(1.0f, dt * 10.0f);

            float targetZoom = (gs.screen == GameScreen::Playing && localInput.zoomHeld) ? 1.0f : 0.0f;
            gs.player.zoomFactor += (targetZoom - gs.player.zoomFactor) * std::min(1.0f, dt * 14.0f);
        } else {
            gs.player.zoomFactor = std::max(0.0f, gs.player.zoomFactor - dt * 8.0f);
        }
        gs.player.weaponRecoil = std::max(0.0f, gs.player.weaponRecoil - dt * 2.4f);
        gs.player.muzzleFlashTimer = std::max(0.0f, gs.player.muzzleFlashTimer - dt);
        gs.player.weaponSwitchAnim = std::max(0.0f, gs.player.weaponSwitchAnim - dt * 4.5f);
        gs.player.hurtFlashTimer = std::max(0.0f, gs.player.hurtFlashTimer - dt);
        gs.player.hitFlashTimer = std::max(0.0f, gs.player.hitFlashTimer - dt);
        gs.player.tauntBubbleTimer = std::max(0.0f, gs.player.tauntBubbleTimer - dt);

        // Animate remote fighters & softly dead-reckon between 30Hz snapshots
        for (auto& b : gs.bots) {
            if (b.alive) {
                float spdXZ = lengthXZ(b.vel);
                if (spdXZ > 0.5f) {
                    b.animWalkPhase += dt * (3.5f + spdXZ * 0.55f);
                }
                b.pos += b.vel * (dt * 0.8f);
            }
            b.muzzleFlashTimer = std::max(0.0f, b.muzzleFlashTimer - dt);
            b.hitFlashTimer = std::max(0.0f, b.hitFlashTimer - dt);
            b.tauntBubbleTimer = std::max(0.0f, b.tauntBubbleTimer - dt);
        }

        // Decay HUD & transient VFX timers
        gs.hitmarkerTimer = std::max(0.0f, gs.hitmarkerTimer - dt);
        gs.killPopup.timer = std::max(0.0f, gs.killPopup.timer - dt);
        gs.centerBannerTimer = std::max(0.0f, gs.centerBannerTimer - dt);
        gs.screenShake = std::max(0.0f, gs.screenShake - dt * 1.6f);

        for (auto it = gs.railBeams.begin(); it != gs.railBeams.end(); ) {
            it->life -= dt;
            if (it->life <= 0.0f) it = gs.railBeams.erase(it);
            else ++it;
        }
        for (auto it = gs.lightningArcs.begin(); it != gs.lightningArcs.end(); ) {
            it->life -= dt;
            if (it->life <= 0.0f) it = gs.lightningArcs.erase(it);
            else ++it;
        }
        for (auto it = gs.shockwaves.begin(); it != gs.shockwaves.end(); ) {
            it->life -= dt;
            float t = 1.0f - clampf(it->life / std::max(0.01f, it->maxLife), 0.0f, 1.0f);
            it->radius = 0.3f + (it->maxRadius - 0.3f) * t;
            if (it->life <= 0.0f) it = gs.shockwaves.erase(it);
            else ++it;
        }
        for (auto it = gs.particles.begin(); it != gs.particles.end(); ) {
            it->life -= dt;
            it->vel.y -= BASE_GRAVITY * it->gravityScale * dt;
            it->pos += it->vel * dt;
            if (it->life <= 0.0f) it = gs.particles.erase(it);
            else ++it;
        }
        for (auto it = gs.feed.begin(); it != gs.feed.end(); ) {
            it->timer -= dt;
            if (it->timer <= 0.0f) it = gs.feed.erase(it);
            else ++it;
        }
    }
};

// ============================================================================
// NetManager Public Methods
// ============================================================================

NetManager::NetManager() : impl_(new Impl()) {}

NetManager::~NetManager() {
    shutdown();
    delete impl_;
    impl_ = nullptr;
}

bool NetManager::initSockets() {
    if (impl_->socketsReady) return true;
#ifdef _WIN32
    WSADATA wsaData{};
    if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) {
        impl_->status = "WINSOCK INIT FAILED";
        return false;
    }
#endif
    impl_->socketsReady = true;
    return true;
}

void NetManager::shutdown() {
    if (!impl_) return;
    impl_->stopPlayitInternal();
    closeSocket(impl_->gameSock);
    closeSocket(impl_->discoverySock);
    impl_->clients.clear();
    impl_->netRole = NetRole::Offline;
    impl_->connecting = false;
    impl_->connected = false;
    impl_->pingMs = 0;
    impl_->status = "OFFLINE";
#ifdef _WIN32
    if (impl_->socketsReady) {
        WSACleanup();
    }
#endif
    impl_->socketsReady = false;
}

// ============================================================================
// Invite Link Parser (riftfrag://host:port, host:port, or bare host/IP)
// ============================================================================

void NetManager::parseInviteLink(const std::string& raw, std::string& outHost, uint16_t& outPort) {
    outPort = 27960;
    std::string s = trimString(raw);

    // Strip optional case-insensitive "riftfrag://" prefix
    std::string lower = toLowerCopy(s);
    const std::string prefix = "riftfrag://";
    if (lower.rfind(prefix, 0) == 0) {
        s = trimString(s.substr(prefix.size()));
    }

    // Strip any trailing slashes or whitespace
    while (!s.empty() && s.back() == '/') {
        s.pop_back();
    }
    s = trimString(s);

    // Parse optional single ":port"
    size_t firstColon = s.find(':');
    if (firstColon != std::string::npos && s.find(':', firstColon + 1) == std::string::npos) {
        outHost = trimString(s.substr(0, firstColon));
        std::string portPart = trimString(s.substr(firstColon + 1));
        if (!portPart.empty()) {
            long parsed = std::strtol(portPart.c_str(), nullptr, 10);
            if (parsed > 0 && parsed <= 65535) {
                outPort = static_cast<uint16_t>(parsed);
            }
        }
    } else {
        outHost = s;
    }

    if (outHost.empty()) {
        outHost = "127.0.0.1";
    }
}

// ============================================================================
// Built-In 1-Click playit.gg Internet Tunnel Integration
// ============================================================================

bool NetManager::startPlayitTunnel(GameState& gs) {
    if (!impl_) return false;
    if (impl_->playitActive) {
        gs.playitRunning = true;
        return true;
    }

#ifdef _WIN32
    std::string exePath;
    if (GetFileAttributesA("playit.exe") != INVALID_FILE_ATTRIBUTES) {
        exePath = "playit.exe";
    } else {
        char foundPath[MAX_PATH] = {};
        if (SearchPathA(nullptr, "playit.exe", nullptr, MAX_PATH, foundPath, nullptr) > 0) {
            exePath = foundPath;
        }
    }

    if (exePath.empty()) {
        gs.playitRunning = false;
        gs.playitInviteAddr.clear();
        impl_->status = "PLAYIT NOT FOUND - RUN setup_playit.bat (WINDOWS) / ./setup_playit.sh (LINUX)";
        gs.netStatusMsg = impl_->status;
        return false;
    }

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE readPipe = nullptr;
    HANDLE writePipe = nullptr;
    if (!CreatePipe(&readPipe, &writePipe, &sa, 0)) {
        impl_->status = "PLAYIT PIPE CREATION FAILED";
        gs.netStatusMsg = impl_->status;
        return false;
    }
    SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOA si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = writePipe;
    si.hStdError = writePipe;
    si.hStdInput = nullptr;

    PROCESS_INFORMATION pi{};
    std::string cmdLine = "\"" + exePath + "\"";
    std::vector<char> mutableCmd(cmdLine.begin(), cmdLine.end());
    mutableCmd.push_back('\0');

    BOOL ok = CreateProcessA(nullptr, mutableCmd.data(), nullptr, nullptr, TRUE,
                             CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(writePipe);

    if (!ok) {
        CloseHandle(readPipe);
        gs.playitRunning = false;
        impl_->status = "FAILED TO START PLAYIT.EXE";
        gs.netStatusMsg = impl_->status;
        return false;
    }

    CloseHandle(pi.hThread);
    impl_->playitProcess = pi.hProcess;
    impl_->playitReadPipe = readPipe;
    impl_->playitActive = true;
    impl_->playitLogBuffer.clear();
    impl_->playitDetectedAddr.clear();
    impl_->playitClaimUrl.clear();

    gs.playitRunning = true;
    gs.playitInviteAddr.clear();
    impl_->status = "PLAYIT.GG TUNNEL STARTING... CHECK CLAIM LINK OR WAIT FOR ADDRESS";
    gs.netStatusMsg = impl_->status;
    return true;
#else
    // Search for local ./playit binary first, then PATH via `which playit`
    std::string exePath;
    if (access("./playit", X_OK) == 0) {
        exePath = "./playit";
    } else if (access("../playit", X_OK) == 0) {
        exePath = "../playit";
    } else {
        FILE* fp = popen("which playit 2>/dev/null", "r");
        if (fp) {
            char line[512] = {};
            if (std::fgets(line, sizeof(line), fp) != nullptr) {
                std::string candidate = trimString(line);
                if (!candidate.empty() && access(candidate.c_str(), X_OK) == 0) {
                    exePath = candidate;
                }
            }
            pclose(fp);
        }
    }

    if (exePath.empty()) {
        gs.playitRunning = false;
        gs.playitInviteAddr.clear();
        impl_->status = "PLAYIT NOT FOUND - RUN setup_playit.bat (WINDOWS) / ./setup_playit.sh (LINUX)";
        gs.netStatusMsg = impl_->status;
        return false;
    }

    int pipefd[2] = {-1, -1};
    if (pipe(pipefd) != 0) {
        gs.playitRunning = false;
        impl_->status = "PLAYIT PIPE CREATION FAILED";
        gs.netStatusMsg = impl_->status;
        return false;
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        gs.playitRunning = false;
        impl_->status = "FAILED TO SPAWN PLAYIT PROCESS";
        gs.netStatusMsg = impl_->status;
        return false;
    }

    if (pid == 0) {
        // Child process: redirect stdout & stderr into the pipe and exec playit
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        dup2(pipefd[1], STDERR_FILENO);
        close(pipefd[1]);

        int devNull = open("/dev/null", O_RDONLY);
        if (devNull >= 0) {
            dup2(devNull, STDIN_FILENO);
            close(devNull);
        }

        const char* argv[] = {exePath.c_str(), nullptr};
        execvp(exePath.c_str(), const_cast<char* const*>(argv));
        _exit(127);
    }

    // Parent process: make read end non-blocking
    close(pipefd[1]);
    int flags = fcntl(pipefd[0], F_GETFL, 0);
    if (flags >= 0) {
        fcntl(pipefd[0], F_SETFL, flags | O_NONBLOCK);
    }

    impl_->playitPid = pid;
    impl_->playitReadFd = pipefd[0];
    impl_->playitActive = true;
    impl_->playitLogBuffer.clear();
    impl_->playitDetectedAddr.clear();
    impl_->playitClaimUrl.clear();

    gs.playitRunning = true;
    gs.playitInviteAddr.clear();
    impl_->status = "PLAYIT.GG TUNNEL STARTING... CHECK CLAIM LINK OR WAIT FOR ADDRESS";
    gs.netStatusMsg = impl_->status;
    return true;
#endif
}

void NetManager::stopPlayitTunnel(GameState& gs) {
    if (!impl_) return;
    bool wasRunning = impl_->playitActive || gs.playitRunning;
    impl_->stopPlayitInternal();
    gs.playitRunning = false;
    gs.playitInviteAddr.clear();
    if (wasRunning) {
        if (impl_->netRole == NetRole::Host) {
            impl_->status = "HOSTING UDP " + std::to_string(impl_->hostPort) +
                            " (" + std::to_string(impl_->clients.size()) + " CLIENTS)";
        } else {
            impl_->status = "PLAYIT TUNNEL STOPPED";
        }
        gs.netStatusMsg = impl_->status;
    }
}

void NetManager::pollPlayitTunnel(GameState& gs) {
    if (!impl_) return;
    if (!impl_->playitActive) {
        gs.playitRunning = false;
        return;
    }

    bool gotNewOutput = false;
    bool processExited = false;

#ifdef _WIN32
    if (impl_->playitReadPipe != nullptr) {
        char buf[1024];
        for (int iter = 0; iter < 16; ++iter) {
            DWORD avail = 0;
            if (!PeekNamedPipe(impl_->playitReadPipe, nullptr, 0, nullptr, &avail, nullptr) || avail == 0) {
                break;
            }
            DWORD toRead = std::min<DWORD>(avail, static_cast<DWORD>(sizeof(buf)));
            DWORD bytesRead = 0;
            if (!ReadFile(impl_->playitReadPipe, buf, toRead, &bytesRead, nullptr) || bytesRead == 0) {
                break;
            }
            impl_->playitLogBuffer.append(buf, static_cast<size_t>(bytesRead));
            gotNewOutput = true;
        }
    }
    if (impl_->playitProcess != nullptr) {
        if (WaitForSingleObject(impl_->playitProcess, 0) == WAIT_OBJECT_0) {
            processExited = true;
        }
    }
#else
    if (impl_->playitReadFd >= 0) {
        char buf[1024];
        for (int iter = 0; iter < 16; ++iter) {
            ssize_t n = read(impl_->playitReadFd, buf, sizeof(buf));
            if (n > 0) {
                impl_->playitLogBuffer.append(buf, static_cast<size_t>(n));
                gotNewOutput = true;
            } else {
                break;
            }
        }
    }
    if (impl_->playitPid > 0) {
        int wstatus = 0;
        pid_t r = waitpid(impl_->playitPid, &wstatus, WNOHANG);
        if (r == impl_->playitPid || r < 0) {
            processExited = true;
        }
    }
#endif

    if (gotNewOutput) {
        if (impl_->playitLogBuffer.size() > 16384) {
            impl_->playitLogBuffer.erase(0, impl_->playitLogBuffer.size() - 8192);
        }

        std::string clean = stripAnsiCodes(impl_->playitLogBuffer);
        std::string addr = extractPlayitAddress(clean);
        if (!addr.empty()) {
            impl_->playitDetectedAddr = addr;
            gs.playitInviteAddr = addr;
            impl_->status = "PLAYIT LIVE! SHARE: riftfrag://" + gs.playitInviteAddr;
            gs.netStatusMsg = impl_->status;
        } else {
            std::string claim = extractPlayitClaimUrl(clean);
            if (!claim.empty()) {
                impl_->playitClaimUrl = claim;
                impl_->status = "OPEN IN BROWSER TO LINK PLAYIT: " + claim;
                gs.netStatusMsg = impl_->status;
            }
        }
    }

    if (processExited) {
        std::string lastAddr = impl_->playitDetectedAddr;
        impl_->stopPlayitInternal();
        gs.playitRunning = false;
        gs.playitInviteAddr.clear();
        if (lastAddr.empty()) {
            impl_->status = "PLAYIT PROCESS EXITED - CHECK PLAYIT.GG SETUP";
            gs.netStatusMsg = impl_->status;
        }
    }
}

// ============================================================================
// Hosting, Connecting & LAN Discovery
// ============================================================================

bool NetManager::startHost(GameState& gs, uint16_t port, const std::string& serverName) {
    if (!initSockets()) {
        gs.netStatusMsg = impl_->status;
        return false;
    }

    if (impl_->netRole != NetRole::Offline) {
        disconnect(gs);
    }

    uint16_t bindPort = (port == 0) ? 27960 : port;
    SocketHandle sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock == INVALID_SOCK) {
        impl_->status = "FAILED TO CREATE UDP SOCKET";
        gs.netStatusMsg = impl_->status;
        return false;
    }

    enableReuseAddr(sock, false);
    enableBroadcast(sock);
    disableUdpConnReset(sock);
    if (!setNonBlocking(sock)) {
        closeSocket(sock);
        impl_->status = "FAILED TO SET NON-BLOCKING";
        gs.netStatusMsg = impl_->status;
        return false;
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(bindPort);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);

    if (bind(sock, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        closeSocket(sock);
        impl_->status = "PORT " + std::to_string(bindPort) + " ALREADY IN USE";
        gs.netStatusMsg = impl_->status;
        return false;
    }

    impl_->gameSock = sock;
    impl_->hostPort = bindPort;
    std::string cleanName = trimString(serverName);
    impl_->serverName = cleanName.empty() ? "RIFTFRAG ARENA" : cleanName;
    impl_->clients.clear();
    impl_->snapSeq = 0;
    impl_->snapshotTimer = 0.0f;
    impl_->beaconTimer = BEACON_INTERVAL; // send first LAN beacon immediately
    impl_->hostFeedSeq = 0;
    impl_->hostBeamSeq = 0;
    impl_->hostKillSeq = 0;
    impl_->hostTauntSeq = 0;
    impl_->hostObservedFeedText.clear();
    impl_->hostObservedFeedTimer = 0.0f;
    impl_->hostObservedPopupTimer = 0.0f;
    impl_->hostPrevFrags.clear();
    impl_->hostPrevDeaths.clear();
    impl_->hostPrevTauntTimer.clear();

    impl_->netRole = NetRole::Host;
    impl_->hostChatSentSeq = gs.chatSeq;
    gs.netRole = NetRole::Host;
    gs.localPlayerId = 0;
    gs.player.id = 0;
    gs.currentPingMs = 0;

    if (impl_->playitActive && !gs.playitInviteAddr.empty()) {
        impl_->status = "PLAYIT LIVE! SHARE: riftfrag://" + gs.playitInviteAddr;
    } else if (impl_->playitActive && !impl_->playitClaimUrl.empty()) {
        impl_->status = "OPEN IN BROWSER TO LINK PLAYIT: " + impl_->playitClaimUrl;
    } else {
        std::string ips = localAddressSummary(impl_->gameSock, bindPort);
        impl_->status = "HOSTING - FRIENDS JOIN: " + (ips.empty() ? "UDP " + std::to_string(bindPort) : ips);
    }
    gs.netStatusMsg = impl_->status;
    return true;
}

bool NetManager::connectToServer(GameState& gs, const std::string& ip, uint16_t port) {
    if (!initSockets()) {
        gs.netStatusMsg = impl_->status;
        return false;
    }

    if (impl_->netRole != NetRole::Offline) {
        disconnect(gs);
    }

    sockaddr_in targetAddr{};
    std::string cleanHost;
    uint16_t resolvedPort = port;
    if (!resolveHostIPv4(ip, port, targetAddr, cleanHost, resolvedPort)) {
        impl_->status = "CANNOT RESOLVE HOST: " + trimString(ip);
        gs.netStatusMsg = impl_->status;
        return false;
    }

    SocketHandle sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock == INVALID_SOCK) {
        impl_->status = "FAILED TO CREATE CLIENT SOCKET";
        gs.netStatusMsg = impl_->status;
        return false;
    }

    if (!setNonBlocking(sock)) {
        closeSocket(sock);
        impl_->status = "FAILED TO SET NON-BLOCKING";
        gs.netStatusMsg = impl_->status;
        return false;
    }

    disableUdpConnReset(sock);
    sockaddr_in localAddr{};
    localAddr.sin_family = AF_INET;
    localAddr.sin_port = htons(0);
    localAddr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(sock, reinterpret_cast<const sockaddr*>(&localAddr), sizeof(localAddr)) != 0) {
        closeSocket(sock);
        impl_->status = "CLIENT SOCKET BIND FAILED";
        gs.netStatusMsg = impl_->status;
        return false;
    }

    impl_->gameSock = sock;
    impl_->serverAddr = targetAddr;
    impl_->serverIpStr = sockaddrToIp(targetAddr);
    impl_->serverPort = resolvedPort;
    impl_->connecting = true;
    impl_->connected = false;
    impl_->connectElapsed = 0.0f;
    impl_->joinRetryTimer = 0.0f;
    impl_->lastServerRecvTime = monotonicSeconds();
    impl_->inputSeq = 0;
    impl_->inputSendTimer = 0.0f;
    impl_->clientAccumInput = PlayerInput{};
    impl_->hasReceivedSnap = false;
    impl_->lastSnapSeq = 0;
    impl_->pingMs = 0;
    impl_->hasAppliedLocal = false;
    impl_->clientLastFeedSeq = 0;
    impl_->clientLastBeamSeq = 0;
    impl_->clientLastKillSeq = 0;
    impl_->clientLastTauntSeq = 0;
    impl_->prevLocalDamageDealt = 0;
    impl_->prevLocalHealth = 100;
    impl_->prevLocalArmor = 50;
    impl_->prevLocalFrags = 0;
    impl_->prevLocalAlive = true;
    impl_->prevLocalSliding = false;
    impl_->prevLocalBlinkCd = 0.0f;
    impl_->prevLocalAmmo.fill(0);
    impl_->prevExplosiveProjs.clear();
    impl_->prevTeamScore[0] = 0;
    impl_->prevTeamScore[1] = 0;
    impl_->prevFlagCarrier[0] = -1;
    impl_->prevFlagCarrier[1] = -1;
    impl_->prevFlagAtHome[0] = true;
    impl_->prevFlagAtHome[1] = true;

    impl_->netRole = NetRole::Client;
    gs.netRole = NetRole::Client;
    gs.currentPingMs = 0;

    impl_->sendJoinRequest(gs);

    impl_->status = "CONNECTING TO " + cleanHost + ":" + std::to_string(resolvedPort) + "...";
    gs.netStatusMsg = impl_->status;
    return true;
}

void NetManager::disconnect(GameState& gs) {
    if (!impl_) return;

    if (impl_->netRole == NetRole::Client && impl_->gameSock != INVALID_SOCK) {
        impl_->sendDisconnectPkt(impl_->serverAddr, 0);
        impl_->sendDisconnectPkt(impl_->serverAddr, 0);
    } else if (impl_->netRole == NetRole::Host && impl_->gameSock != INVALID_SOCK) {
        for (const auto& peer : impl_->clients) {
            impl_->sendDisconnectPkt(peer.addr, 2);
            impl_->removeFighterById(gs, peer.fighterId);
        }
    }

    // Cleanly stop any running playit.gg tunnel process on disconnect
    impl_->stopPlayitInternal();
    gs.playitRunning = false;
    gs.playitInviteAddr.clear();

    closeSocket(impl_->gameSock);
    impl_->clients.clear();
    impl_->netRole = NetRole::Offline;
    impl_->connecting = false;
    impl_->connected = false;
    impl_->hasReceivedSnap = false;
    impl_->hasAppliedLocal = false;
    impl_->pingMs = 0;
    impl_->status = "OFFLINE";

    gs.netRole = NetRole::Offline;
    gs.localPlayerId = 0;
    gs.player.id = 0;
    gs.currentPingMs = 0;
    gs.netStatusMsg = impl_->status;
}

void NetManager::startDiscovery() {
    if (!initSockets()) return;
    if (impl_->discoverySock != INVALID_SOCK) return;

    SocketHandle sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock == INVALID_SOCK) return;

    enableReuseAddr(sock, true);
    disableUdpConnReset(sock);
    if (!setNonBlocking(sock)) {
        closeSocket(sock);
        return;
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(LAN_BEACON_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);

    if (bind(sock, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        closeSocket(sock);
        return;
    }

    impl_->discoverySock = sock;
}

void NetManager::pollDiscovery(GameState& gs, float dt) {
    impl_->discoveryClock += dt;
    if (impl_->discoverySock == INVALID_SOCK) {
        startDiscovery();
    }

    if (impl_->discoverySock != INVALID_SOCK) {
        uint8_t buf[512];
        sockaddr_in from{};
        for (int iter = 0; iter < 64; ++iter) {
            int n = udpRecvFrom(impl_->discoverySock, buf, sizeof(buf), from);
            if (n <= 0) break;
            if (!hasValidMagic(buf, n)) continue;
            if (buf[4] != PKT_LAN_BEACON || n < static_cast<int>(sizeof(PktLanBeacon))) continue;

            PktLanBeacon beacon{};
            std::memcpy(&beacon, buf, sizeof(beacon));
            std::string senderIp = sockaddrToIp(from);
            std::string name = readStrFixed(beacon.serverName, sizeof(beacon.serverName));
            if (name.empty()) name = "RIFTFRAG ARENA";
            MapId mid = static_cast<MapId>(std::clamp<int>(beacon.mapId, 0, static_cast<int>(MapId::COUNT) - 1));

            bool found = false;
            for (auto& srv : gs.discoveredServers) {
                if (srv.isLan && srv.ip == senderIp && srv.port == beacon.gamePort) {
                    srv.name = name;
                    srv.mapId = mid;
                    srv.playerCount = std::clamp<int>(beacon.playerCount, 1, MAX_NET_FIGHTERS);
                    srv.maxPlayers = std::clamp<int>(beacon.maxPlayers, 1, MAX_NET_FIGHTERS);
                    srv.lastSeenTime = impl_->discoveryClock;
                    found = true;
                    break;
                }
            }
            if (!found) {
                ServerInfo info{};
                info.name = name;
                info.ip = senderIp;
                info.port = beacon.gamePort;
                info.mapId = mid;
                info.playerCount = std::clamp<int>(beacon.playerCount, 1, MAX_NET_FIGHTERS);
                info.maxPlayers = std::clamp<int>(beacon.maxPlayers, 1, MAX_NET_FIGHTERS);
                info.pingMs = 1;
                info.isLan = true;
                info.lastSeenTime = impl_->discoveryClock;
                gs.discoveredServers.push_back(info);
            }
        }
    }

    // Expire stale LAN servers after 4.0s (preserve non-LAN saved Internet entries)
    for (auto it = gs.discoveredServers.begin(); it != gs.discoveredServers.end(); ) {
        if (it->isLan && (impl_->discoveryClock - it->lastSeenTime > LAN_EXPIRE_SEC)) {
            it = gs.discoveredServers.erase(it);
        } else {
            ++it;
        }
    }
}

// ============================================================================
// Host Simulation Hooks
// ============================================================================

void NetManager::hostPreSim(GameState& gs, std::vector<PlayerInput>& otherInputs, float dt) {
    (void)dt;
    if (impl_->netRole != NetRole::Host || impl_->gameSock == INVALID_SOCK) return;

    double now = monotonicSeconds();

    // Ensure every connected client has a live fighter slot (even after host restarts match)
    for (auto& peer : impl_->clients) {
        impl_->ensurePeerFighterInGameState(gs, peer);
    }

    // Drain incoming packets from remote clients
    uint8_t buf[2048];
    sockaddr_in from{};
    for (int iter = 0; iter < 256; ++iter) {
        int n = udpRecvFrom(impl_->gameSock, buf, sizeof(buf), from);
        if (n <= 0) break;
        if (!hasValidMagic(buf, n)) continue;

        uint8_t msgType = buf[4];

        if (msgType == PKT_JOIN_REQ && n >= static_cast<int>(sizeof(PktJoinReq))) {
            PktJoinReq req{};
            std::memcpy(&req, buf, sizeof(req));

            // Check if this peer already joined (duplicate join retry)
            ClientPeer* existing = nullptr;
            for (auto& c : impl_->clients) {
                if (sockaddrEqual(c.addr, from)) {
                    existing = &c;
                    break;
                }
            }
            if (existing) {
                existing->lastRecvTime = now;
                impl_->sendJoinAck(gs, from, static_cast<int8_t>(existing->fighterId));
                continue;
            }

            // Enforce max 8 fighters total; evict an AI bot if full to make room for a human friend
            if (static_cast<int>(1 + gs.bots.size()) >= MAX_NET_FIGHTERS) {
                bool evictedBot = false;
                for (int bi = static_cast<int>(gs.bots.size()) - 1; bi >= 0; --bi) {
                    if (gs.bots[bi].isBot && !gs.bots[bi].isRemoteHuman) {
                        gs.bots.erase(gs.bots.begin() + bi);
                        if (bi < static_cast<int>(gs.botBrains.size())) {
                            gs.botBrains.erase(gs.botBrains.begin() + bi);
                        }
                        if (bi < static_cast<int>(otherInputs.size())) {
                            otherInputs.erase(otherInputs.begin() + bi);
                        }
                        evictedBot = true;
                        break;
                    }
                }
                if (!evictedBot) {
                    impl_->sendJoinAck(gs, from, -1);
                    impl_->sendDisconnectPkt(from, 1);
                    continue;
                }
            }

            int newId = impl_->findFreeFighterId(gs);
            if (newId < 0) {
                impl_->sendJoinAck(gs, from, -1);
                impl_->sendDisconnectPkt(from, 1);
                continue;
            }

            ClientPeer peer{};
            peer.addr = from;
            peer.fighterId = newId;
            peer.team = impl_->chooseBalancedTeam(gs);
            peer.lastRecvTime = now;
            std::string cs = trimString(readStrFixed(req.callsign, sizeof(req.callsign)));
            peer.config.callsign = cs.empty() ? ("PLAYER" + std::to_string(newId)) : cs;
            peer.config.chassisStyle = std::clamp<int>(req.chassisStyle, 0, CHASSIS_COUNT - 1);
            peer.config.visorStyle = std::clamp<int>(req.visorStyle, 0, VISOR_COUNT - 1);
            peer.config.armorColorIdx = std::clamp<int>(req.armorColorIdx, 0, PALETTE_COUNT - 1);
            peer.config.visorColorIdx = std::clamp<int>(req.visorColorIdx, 0, PALETTE_COUNT - 1);
            peer.config.auraStyle = std::clamp<int>(req.auraStyle, 0, AURA_COUNT - 1);
            peer.autoSwitch = (req.flags & 1) != 0;

            impl_->ensurePeerFighterInGameState(gs, peer);
            if (const Fighter* pf = gs.getFighterById(newId)) {
                peer.targetYaw = pf->yaw;
                peer.targetPitch = pf->pitch;
            }
            impl_->clients.push_back(peer);
            impl_->sendJoinAck(gs, from, static_cast<int8_t>(newId));

            gs.pushFeed(peer.config.callsign + " JOINED THE ARENA!", {0.30f, 1.00f, 0.55f});
            gs.pushSound(SoundId::MenuClick, 0.70f, 1.25f);
        } else if (msgType == PKT_INPUT && n >= static_cast<int>(sizeof(PktInput))) {
            PktInput pkt{};
            std::memcpy(&pkt, buf, sizeof(pkt));

            for (auto& peer : impl_->clients) {
                if (!sockaddrEqual(peer.addr, from)) continue;
                peer.lastRecvTime = now;

                if (!peer.hasInput || static_cast<int32_t>(pkt.seq - peer.lastInputSeq) > 0) {
                    peer.hasInput = true;
                    peer.lastInputSeq = pkt.seq;
                    peer.lastClientTimeMs = pkt.clientTimeMs;

                    peer.pendingInput.moveForward = clampf(pkt.moveForward, -1.0f, 1.0f);
                    peer.pendingInput.moveRight = clampf(pkt.moveRight, -1.0f, 1.0f);
                    peer.pendingInput.jumpHeld = (pkt.buttons & BTN_JUMP_HELD) != 0;
                    peer.pendingInput.crouchHeld = (pkt.buttons & BTN_CROUCH_HELD) != 0;
                    peer.pendingInput.fireHeld = (pkt.buttons & BTN_FIRE_HELD) != 0;
                    peer.pendingInput.zoomHeld = (pkt.buttons & BTN_ZOOM_HELD) != 0;

                    // Accumulate edge-triggered inputs so rapid presses between ticks are never dropped
                    if (pkt.buttons & BTN_JUMP_PRESSED)   peer.pendingInput.jumpPressed = true;
                    if (pkt.buttons & BTN_CROUCH_PRESSED) peer.pendingInput.crouchPressed = true;
                    if (pkt.buttons & BTN_FIRE_PRESSED)   peer.pendingInput.firePressed = true;
                    if (pkt.buttons & BTN_BLINK_PRESSED)  peer.pendingInput.blinkPressed = true;
                    if (pkt.buttons & BTN_ACTIVE_PRESSED) peer.pendingInput.activePressed = true;
                    if (pkt.buttons & BTN_QUICK_SWAP)     peer.pendingInput.quickSwap = true;
                    if (pkt.buttons & BTN_TAUNT_PRESSED)  peer.pendingInput.tauntPressed = true;
                    if (pkt.buttons & BTN_MELEE_PRESSED)  peer.pendingInput.meleePressed = true;

                    if (pkt.weaponSelect >= 0 && pkt.weaponSelect < static_cast<int>(WeaponType::COUNT)) {
                        peer.pendingInput.weaponSelect = pkt.weaponSelect;
                    }
                    if (pkt.weaponWheel != 0) {
                        peer.pendingInput.weaponWheel = (pkt.weaponWheel > 0) ? 1 : -1;
                    }

                    peer.hasTargetAngles = true;
                    peer.targetYaw = wrapAngle(pkt.yaw);
                    peer.targetPitch = clampf(pkt.pitch, -1.48f, 1.48f);
                }
                break;
            }
        } else if (msgType == PKT_CHAT && n >= static_cast<int>(sizeof(PktChat))) {
            PktChat pc{};
            std::memcpy(&pc, buf, sizeof(pc));
            for (auto& peer : impl_->clients) {
                if (!sockaddrEqual(peer.addr, from)) continue;
                peer.lastRecvTime = now;
                std::string text = trimString(readStrFixed(pc.text, sizeof(pc.text)));
                if (!text.empty()) {
                    gs.pushChat(peer.config.callsign, text, peer.config.armorColor());
                }
                break;
            }
        } else if (msgType == PKT_DISCONNECT) {
            for (auto it = impl_->clients.begin(); it != impl_->clients.end(); ++it) {
                if (sockaddrEqual(it->addr, from)) {
                    gs.pushFeed(it->config.callsign + " LEFT THE ARENA", {1.00f, 0.65f, 0.25f});
                    impl_->removeFighterById(gs, it->fighterId, &otherInputs);
                    impl_->clients.erase(it);
                    break;
                }
            }
        }
    }

    // Evict dropped/timed-out clients after 6.0s of silence
    for (auto it = impl_->clients.begin(); it != impl_->clients.end(); ) {
        if (now - it->lastRecvTime > PEER_TIMEOUT_SEC) {
            gs.pushFeed(it->config.callsign + " TIMED OUT", {1.00f, 0.55f, 0.25f});
            impl_->removeFighterById(gs, it->fighterId, &otherInputs);
            it = impl_->clients.erase(it);
        } else {
            ++it;
        }
    }

    // Align otherInputs with gs.bots and apply each remote client's input
    if (otherInputs.size() != gs.bots.size()) {
        otherInputs.resize(gs.bots.size());
    }
    if (gs.botBrains.size() != gs.bots.size()) {
        gs.botBrains.resize(gs.bots.size());
    }

    for (auto& peer : impl_->clients) {
        for (size_t idx = 0; idx < gs.bots.size(); ++idx) {
            if (gs.bots[idx].id != peer.fighterId) continue;

            PlayerInput applied = peer.pendingInput;
            if (peer.hasTargetAngles) {
                applied.yawDelta = wrapAngle(peer.targetYaw - gs.bots[idx].yaw);
                applied.pitchDelta = peer.targetPitch - gs.bots[idx].pitch;
            } else {
                applied.yawDelta = 0.0f;
                applied.pitchDelta = 0.0f;
            }
            otherInputs[idx] = applied;

            // Consume edge-triggered flags once applied
            peer.pendingInput.jumpPressed = false;
            peer.pendingInput.crouchPressed = false;
            peer.pendingInput.firePressed = false;
            peer.pendingInput.blinkPressed = false;
            peer.pendingInput.activePressed = false;
            peer.pendingInput.quickSwap = false;
            peer.pendingInput.tauntPressed = false;
            peer.pendingInput.weaponSelect = -1;
            peer.pendingInput.weaponWheel = 0;
            break;
        }
    }
}

void NetManager::hostPostSim(GameState& gs, float dt) {
    if (impl_->netRole != NetRole::Host || impl_->gameSock == INVALID_SOCK) return;

    // Keep draining playit.gg tunnel output even while actively hosting in-match
    if (impl_->playitActive) {
        pollPlayitTunnel(gs);
    }

    impl_->observeHostEvents(gs);

    // Chat: host's own typed lines, then relay every new chat line (players + bot banter) to all clients
    for (const auto& line : gs.outgoingChat) {
        gs.pushChat(gs.player.name, line, gs.player.accentColor);
    }
    gs.outgoingChat.clear();
    uint32_t newLines = gs.chatSeq - impl_->hostChatSentSeq;
    if (newLines > 0) {
        size_t count = std::min<size_t>(newLines, gs.chat.size());
        for (size_t ci = gs.chat.size() - count; ci < gs.chat.size(); ++ci) {
            const ChatLine& cl = gs.chat[ci];
            PktChat pc{};
            fillMagic(pc.magic);
            pc.msgType = PKT_CHAT;
            copyStrFixed(pc.name, sizeof(pc.name), cl.name);
            copyStrFixed(pc.text, sizeof(pc.text), cl.text);
            pc.color[0] = packColor(cl.color.x);
            pc.color[1] = packColor(cl.color.y);
            pc.color[2] = packColor(cl.color.z);
            for (const auto& peer : impl_->clients) udpSendTo(impl_->gameSock, &pc, sizeof(pc), peer.addr);
        }
        impl_->hostChatSentSeq = gs.chatSeq;
    }

    impl_->snapshotTimer += dt;
    if (impl_->snapshotTimer >= SNAPSHOT_INTERVAL) {
        impl_->snapshotTimer = std::fmod(impl_->snapshotTimer, SNAPSHOT_INTERVAL);
        impl_->broadcastSnapshots(gs);
    }

    impl_->beaconTimer += dt;
    if (impl_->beaconTimer >= BEACON_INTERVAL) {
        impl_->beaconTimer = 0.0f;
        impl_->broadcastLanBeacon(gs);
    }

    // Preserve active Playit invite/claim status banner when Playit tunnel is running
    if (impl_->playitActive) {
        if (!gs.playitInviteAddr.empty()) {
            impl_->status = "PLAYIT LIVE! SHARE: riftfrag://" + gs.playitInviteAddr;
        } else if (!impl_->playitClaimUrl.empty()) {
            impl_->status = "OPEN IN BROWSER TO LINK PLAYIT: " + impl_->playitClaimUrl;
        }
    } else {
        if (impl_->localAddrText.empty() || impl_->localAddrClock <= 0.0f) {
            impl_->localAddrText = localAddressSummary(impl_->gameSock, impl_->hostPort);
            impl_->localAddrClock = 5.0f;
        }
        impl_->localAddrClock -= dt;
        impl_->status = "HOSTING " + impl_->localAddrText + " (" + std::to_string(impl_->clients.size()) + " CLIENTS)";
    }
    gs.netStatusMsg = impl_->status;
}

// ============================================================================
// Client Update Loop
// ============================================================================

bool NetManager::clientUpdate(GameState& gs, const PlayerInput& localInput, float dt) {
    if (impl_->netRole != NetRole::Client || impl_->gameSock == INVALID_SOCK) return false;

    bool mapChanged = false;
    double now = monotonicSeconds();

    // 1. Connection handshake retries
    if (impl_->connecting && !impl_->connected) {
        impl_->connectElapsed += dt;
        impl_->joinRetryTimer += dt;
        if (impl_->joinRetryTimer >= CONNECT_RETRY_INTERVAL) {
            impl_->joinRetryTimer = 0.0f;
            impl_->sendJoinRequest(gs);
        }
        if (impl_->connectElapsed >= CONNECT_TIMEOUT_SEC) {
            disconnect(gs);
            impl_->status = "NO REPLY FROM HOST - HOST FIREWALL BLOCKING UDP 27960? (SEE LOBBY HELP)";
            gs.netStatusMsg = impl_->status;
            return false;
        }
    }

    // 2. Apply local mouse look immediately for 100% lag-free aiming & send 60Hz PKT_INPUT
    if (impl_->connected) {
        if (gs.screen == GameScreen::Playing && gs.player.alive) {
            gs.player.yaw = wrapAngle(gs.player.yaw + localInput.yawDelta);
            gs.player.pitch = clampf(gs.player.pitch + localInput.pitchDelta, -1.48f, 1.48f);
        }

        // Accumulate continuous + edge-triggered inputs between 60Hz sends
        impl_->clientAccumInput.moveForward = localInput.moveForward;
        impl_->clientAccumInput.moveRight = localInput.moveRight;
        impl_->clientAccumInput.jumpHeld = localInput.jumpHeld;
        impl_->clientAccumInput.crouchHeld = localInput.crouchHeld;
        impl_->clientAccumInput.fireHeld = localInput.fireHeld;
        impl_->clientAccumInput.zoomHeld = localInput.zoomHeld;
        if (localInput.jumpPressed)   impl_->clientAccumInput.jumpPressed = true;
        if (localInput.crouchPressed) impl_->clientAccumInput.crouchPressed = true;
        if (localInput.firePressed)   impl_->clientAccumInput.firePressed = true;
        if (localInput.blinkPressed)  impl_->clientAccumInput.blinkPressed = true;
        if (localInput.activePressed) impl_->clientAccumInput.activePressed = true;
        if (localInput.quickSwap)     impl_->clientAccumInput.quickSwap = true;
        if (localInput.tauntPressed)  impl_->clientAccumInput.tauntPressed = true;
        if (localInput.meleePressed)  impl_->clientAccumInput.meleePressed = true;
        if (localInput.weaponSelect >= 0) impl_->clientAccumInput.weaponSelect = localInput.weaponSelect;
        if (localInput.weaponWheel != 0)  impl_->clientAccumInput.weaponWheel = localInput.weaponWheel;

        impl_->inputSendTimer += dt;
        if (impl_->inputSendTimer >= INPUT_INTERVAL) {
            impl_->inputSendTimer = std::fmod(impl_->inputSendTimer, INPUT_INTERVAL);

            PktInput pkt{};
            fillMagic(pkt.magic);
            pkt.msgType = PKT_INPUT;
            pkt.seq = ++impl_->inputSeq;
            pkt.clientTimeMs = monotonicMs();

            bool canAct = (gs.screen == GameScreen::Playing);
            pkt.moveForward = canAct ? impl_->clientAccumInput.moveForward : 0.0f;
            pkt.moveRight = canAct ? impl_->clientAccumInput.moveRight : 0.0f;
            pkt.yaw = gs.player.yaw;
            pkt.pitch = gs.player.pitch;

            uint16_t btns = 0;
            if (canAct) {
                if (impl_->clientAccumInput.jumpHeld)      btns |= BTN_JUMP_HELD;
                if (impl_->clientAccumInput.jumpPressed)   btns |= BTN_JUMP_PRESSED;
                if (impl_->clientAccumInput.crouchHeld)    btns |= BTN_CROUCH_HELD;
                if (impl_->clientAccumInput.crouchPressed) btns |= BTN_CROUCH_PRESSED;
                if (impl_->clientAccumInput.fireHeld)      btns |= BTN_FIRE_HELD;
                if (impl_->clientAccumInput.firePressed)   btns |= BTN_FIRE_PRESSED;
                if (impl_->clientAccumInput.blinkPressed)  btns |= BTN_BLINK_PRESSED;
                if (impl_->clientAccumInput.activePressed) btns |= BTN_ACTIVE_PRESSED;
                if (impl_->clientAccumInput.quickSwap)     btns |= BTN_QUICK_SWAP;
                if (impl_->clientAccumInput.zoomHeld)      btns |= BTN_ZOOM_HELD;
                if (impl_->clientAccumInput.tauntPressed)  btns |= BTN_TAUNT_PRESSED;
                if (impl_->clientAccumInput.meleePressed)  btns |= BTN_MELEE_PRESSED;
            }
            pkt.buttons = btns;
            pkt.weaponSelect = canAct ? static_cast<int8_t>(impl_->clientAccumInput.weaponSelect) : -1;
            pkt.weaponWheel = canAct ? static_cast<int8_t>(impl_->clientAccumInput.weaponWheel) : 0;

            udpSendTo(impl_->gameSock, &pkt, sizeof(pkt), impl_->serverAddr);

            // Reset edge-triggered accumulator
            impl_->clientAccumInput.jumpPressed = false;
            impl_->clientAccumInput.crouchPressed = false;
            impl_->clientAccumInput.firePressed = false;
            impl_->clientAccumInput.blinkPressed = false;
            impl_->clientAccumInput.activePressed = false;
            impl_->clientAccumInput.quickSwap = false;
            impl_->clientAccumInput.tauntPressed = false;
            impl_->clientAccumInput.meleePressed = false;
            impl_->clientAccumInput.weaponSelect = -1;
            impl_->clientAccumInput.weaponWheel = 0;
        }
    }

    // Chat lines typed locally go to the host, which echoes them back to everyone
    if (impl_->connected) {
        for (const auto& line : gs.outgoingChat) {
            PktChat pc{};
            fillMagic(pc.magic);
            pc.msgType = PKT_CHAT;
            copyStrFixed(pc.name, sizeof(pc.name), gs.player.name);
            copyStrFixed(pc.text, sizeof(pc.text), line);
            udpSendTo(impl_->gameSock, &pc, sizeof(pc), impl_->serverAddr);
        }
    }
    gs.outgoingChat.clear();

    // 3. Drain incoming UDP packets from the authoritative Host
    bool gotSnapThisFrame = false;
    uint8_t buf[4096];
    sockaddr_in from{};
    for (int iter = 0; iter < 128; ++iter) {
        int n = udpRecvFrom(impl_->gameSock, buf, sizeof(buf), from);
        if (n <= 0) break;
        if (!hasValidMagic(buf, n)) continue;
        if (!sockaddrEqual(from, impl_->serverAddr)) continue;

        uint8_t msgType = buf[4];
        if (msgType == PKT_JOIN_ACK && n >= static_cast<int>(sizeof(PktJoinAck))) {
            PktJoinAck ack{};
            std::memcpy(&ack, buf, sizeof(ack));

            if (ack.playerId < 0) {
                disconnect(gs);
                impl_->status = "SERVER FULL (MAX 8 PLAYERS)";
                gs.netStatusMsg = impl_->status;
                return false;
            }

            impl_->connecting = false;
            impl_->connected = true;
            impl_->lastServerRecvTime = now;
            gs.netRole = NetRole::Client;
            gs.localPlayerId = ack.playerId;
            gs.player.id = ack.playerId;
            gs.battleMode = static_cast<BattleMode>(std::clamp<int>(ack.battleMode, 0, static_cast<int>(BattleMode::CaptureTheFlag)));
            gs.mutatorMode = static_cast<MutatorMode>(std::clamp<int>(ack.mutatorMode, 0, static_cast<int>(MutatorMode::COUNT) - 1));
            gs.fragLimit = std::max<int>(1, static_cast<int>(ack.fragLimit));
            gs.ctfCaptureLimit = std::max<int>(1, static_cast<int>(ack.ctfCaptureLimit));

            MapId srvMap = static_cast<MapId>(std::clamp<int>(ack.mapId, 0, static_cast<int>(MapId::COUNT) - 1));
            if (gs.selectedMap != srvMap || gs.map.id != srvMap || gs.map.brushes.empty()) {
                gs.selectedMap = srvMap;
                gs.map = buildArenaMap(srvMap);
                gs.flags[0].team = 1;
                gs.flags[0].homePos = gs.map.redFlagPos;
                gs.flags[0].pos = gs.map.redFlagPos;
                gs.flags[1].team = 2;
                gs.flags[1].homePos = gs.map.blueFlagPos;
                gs.flags[1].pos = gs.map.blueFlagPos;
                mapChanged = true;
            }

            std::string sname = readStrFixed(ack.serverName, sizeof(ack.serverName));
            if (sname.empty()) sname = impl_->serverIpStr;
            gs.lobbyServerName = sname;
            impl_->status = "CONNECTED TO " + sname;
            gs.netStatusMsg = impl_->status;
            gs.pushFeed("JOINED " + sname + "!", {0.25f, 0.95f, 1.0f});
            gs.pushSound(SoundId::MenuClick, 0.80f, 1.20f);
        } else if (msgType == PKT_SNAPSHOT) {
            if (impl_->connected) {
                gotSnapThisFrame = true;
                if (impl_->applySnapshotOnClient(gs, buf, n)) {
                    mapChanged = true;
                }
            }
        } else if (msgType == PKT_CHAT && n >= static_cast<int>(sizeof(PktChat))) {
            PktChat pc{};
            std::memcpy(&pc, buf, sizeof(pc));
            std::string who = readStrFixed(pc.name, sizeof(pc.name));
            std::string text = readStrFixed(pc.text, sizeof(pc.text));
            if (!text.empty()) {
                gs.pushChat(who, text, {pc.color[0] / 255.0f, pc.color[1] / 255.0f, pc.color[2] / 255.0f});
                gs.pushSound(SoundId::MenuClick, 0.45f, 1.5f);
            }
        } else if (msgType == PKT_DISCONNECT) {
            uint8_t reason = (n >= static_cast<int>(sizeof(PktDisconnect))) ? buf[5] : 0;
            disconnect(gs);
            impl_->status = (reason == 1) ? "SERVER FULL" : "DISCONNECTED BY HOST";
            gs.netStatusMsg = impl_->status;
            gs.screen = GameScreen::Servers;
            return mapChanged;
        }
    }

    // 4. Timeout check for silent/crashed Host
    if (impl_->connected && (now - impl_->lastServerRecvTime > PEER_TIMEOUT_SEC)) {
        disconnect(gs);
        impl_->status = "CONNECTION LOST (TIMEOUT)";
        gs.netStatusMsg = impl_->status;
        gs.screen = GameScreen::Servers;
        return mapChanged;
    }

    // 5. Smooth frame-rate visual interpolation & VFX decay between 30Hz snapshots
    if (impl_->connected) {
        impl_->tickClientVisuals(gs, localInput, dt, gotSnapThisFrame);
        gs.currentPingMs = estimatedPingMs();
        impl_->status = "ONLINE // PING " + std::to_string(impl_->pingMs) + "MS";
        gs.netStatusMsg = impl_->status;
    }

    return mapChanged;
}

NetRole NetManager::role() const {
    return impl_ ? impl_->netRole : NetRole::Offline;
}

std::string NetManager::hostAddressText() const {
    if (!impl_ || impl_->gameSock == INVALID_SOCK) return {};
    return localAddressSummary(impl_->gameSock, impl_->hostPort);
}

int NetManager::connectedClientCount() const {
    return impl_ ? static_cast<int>(impl_->clients.size()) : 0;
}

int NetManager::estimatedPingMs() const {
    return impl_ ? impl_->pingMs : 0;
}

std::string NetManager::statusText() const {
    return impl_ ? impl_->status : std::string("OFFLINE");
}

} // namespace rf
