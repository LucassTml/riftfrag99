#include "net.h"
#include "joincode.h"
#include "map_arena.h"
#include "physics.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <thread>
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
    return (ip >> 24) == 127 || (ip >> 24) == 10 || (ip >> 20) == 0xAC1 /*172.16/12*/ || (ip >> 16) == 0xC0A8;
}

// Virtual LANs: Radmin (26/8), Hamachi (25/8), Tailscale (100.64/10)
bool isVpnLan(uint32_t ip) {
    return (ip >> 24) == 26 || (ip >> 24) == 25 || (ip >> 22) == (0x64400000u >> 22);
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

// Game addresses are always kept in IPv6 form; IPv4 peers appear as ::ffff:a.b.c.d.
using NetAddr = sockaddr_in6;

// Set when the OS has no IPv6 at all and the game socket had to be opened as plain IPv4.
std::atomic<bool> g_gameSocketIsV4{false};

joincode::Endpoint toEndpoint(const NetAddr& a) {
    joincode::Endpoint e;
    std::memcpy(e.ip.data(), &a.sin6_addr, 16);
    e.port = ntohs(a.sin6_port);
    return e;
}

NetAddr toNetAddr(const joincode::Endpoint& e) {
    NetAddr a{};
    a.sin6_family = AF_INET6;
    a.sin6_port = htons(e.port);
    std::memcpy(&a.sin6_addr, e.ip.data(), 16);
    return a;
}

NetAddr toNetAddr(const sockaddr_in& v4) {
    return toNetAddr(joincode::makeV4(reinterpret_cast<const uint8_t*>(&v4.sin_addr), ntohs(v4.sin_port)));
}

bool rawSendTo(SocketHandle sock, const void* data, size_t len, const sockaddr* dst, size_t dstLen) {
    if (sock == INVALID_SOCK) return false;
#ifdef _WIN32
    int sent = sendto(sock, reinterpret_cast<const char*>(data), static_cast<int>(len), 0,
                      dst, static_cast<int>(dstLen));
    return sent == static_cast<int>(len);
#else
    ssize_t sent = sendto(sock, data, len, 0, dst, static_cast<socklen_t>(dstLen));
    return sent == static_cast<ssize_t>(len);
#endif
}

// For the IPv4-only LAN beacon sockets
bool udpSendTo(SocketHandle sock, const void* data, size_t len, const sockaddr_in& dst) {
    return rawSendTo(sock, data, len, reinterpret_cast<const sockaddr*>(&dst), sizeof(dst));
}

// For the game socket
bool udpSendTo(SocketHandle sock, const void* data, size_t len, const NetAddr& dst) {
    if (g_gameSocketIsV4) {
        joincode::Endpoint e = toEndpoint(dst);
        if (!e.isV4()) return false;
        sockaddr_in v4{};
        v4.sin_family = AF_INET;
        v4.sin_port = dst.sin6_port;
        std::memcpy(&v4.sin_addr, e.ip.data() + 12, 4);
        return udpSendTo(sock, data, len, v4);
    }
    return rawSendTo(sock, data, len, reinterpret_cast<const sockaddr*>(&dst), sizeof(dst));
}

int udpRecvFrom(SocketHandle sock, void* buf, size_t maxLen, NetAddr& outFrom) {
    if (sock == INVALID_SOCK) return -1;
    std::memset(&outFrom, 0, sizeof(outFrom));
    sockaddr_storage from{};
#ifdef _WIN32
    int fromLen = static_cast<int>(sizeof(from));
    int n = recvfrom(sock, reinterpret_cast<char*>(buf), static_cast<int>(maxLen), 0,
                     reinterpret_cast<sockaddr*>(&from), &fromLen);
    if (n <= 0) {
        int err = WSAGetLastError();
        if (err == WSAEWOULDBLOCK || err == WSAECONNRESET) return 0;
        return -1;
    }
#else
    socklen_t fromLen = static_cast<socklen_t>(sizeof(from));
    ssize_t got = recvfrom(sock, buf, maxLen, 0, reinterpret_cast<sockaddr*>(&from), &fromLen);
    if (got < 0) {
        if (errno == EWOULDBLOCK || errno == EAGAIN) return 0;
        return -1;
    }
    int n = static_cast<int>(got);
#endif
    if (from.ss_family == AF_INET6) std::memcpy(&outFrom, &from, sizeof(outFrom));
    else outFrom = toNetAddr(reinterpret_cast<const sockaddr_in&>(from));
    return n;
}

bool sockaddrEqual(const NetAddr& a, const NetAddr& b) {
    return toEndpoint(a) == toEndpoint(b);
}

std::string sockaddrToIp(const NetAddr& addr) {
    char buf[INET6_ADDRSTRLEN] = {};
    joincode::Endpoint e = toEndpoint(addr);
    const char* res = e.isV4() ? inet_ntop(AF_INET, e.ip.data() + 12, buf, sizeof(buf))
                               : inet_ntop(AF_INET6, e.ip.data(), buf, sizeof(buf));
    return res ? std::string(res) : std::string("0.0.0.0");
}

// True for home-network and VPN peers (IPv6: link-local fe80::/10 and unique-local fc00::/7).
bool isNearbyPeer(const NetAddr& a) {
    joincode::Endpoint e = toEndpoint(a);
    if (e.isV4()) {
        uint32_t ip = (static_cast<uint32_t>(e.ip[12]) << 24) | (static_cast<uint32_t>(e.ip[13]) << 16) |
                      (static_cast<uint32_t>(e.ip[14]) << 8) | e.ip[15];
        return isPrivateLan(ip) || isVpnLan(ip);
    }
    return (e.ip[0] & 0xFE) == 0xFC || (e.ip[0] == 0xFE && (e.ip[1] & 0xC0) == 0x80);
}

// UDP socket that talks both IPv4 and IPv6 (IPv4 only if the system has no IPv6).
// port 0 picks any free port. Returns INVALID_SOCK on failure; bindFailed tells which step.
SocketHandle openGameSocket(uint16_t port, bool& bindFailed) {
    bindFailed = false;
    SocketHandle sock = socket(AF_INET6, SOCK_DGRAM, IPPROTO_UDP);
    if (sock != INVALID_SOCK) {
        int no = 0;
        setsockopt(sock, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char*>(&no), sizeof(no));
        sockaddr_in6 any{};
        any.sin6_family = AF_INET6;
        any.sin6_port = htons(port);
        if (bind(sock, reinterpret_cast<const sockaddr*>(&any), sizeof(any)) == 0) {
            g_gameSocketIsV4 = false;
            return sock;
        }
        closeSocket(sock);
    }
    sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock == INVALID_SOCK) return INVALID_SOCK;
    sockaddr_in any4{};
    any4.sin_family = AF_INET;
    any4.sin_port = htons(port);
    any4.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(sock, reinterpret_cast<const sockaddr*>(&any4), sizeof(any4)) != 0) {
        bindFailed = true;
        closeSocket(sock);
        return INVALID_SOCK;
    }
    g_gameSocketIsV4 = true;
    return sock;
}

uint16_t localPortOf(SocketHandle sock) {
    sockaddr_storage st{};
#ifdef _WIN32
    int len = static_cast<int>(sizeof(st));
#else
    socklen_t len = static_cast<socklen_t>(sizeof(st));
#endif
    if (getsockname(sock, reinterpret_cast<sockaddr*>(&st), &len) != 0) return 0;
    if (st.ss_family == AF_INET6) return ntohs(reinterpret_cast<sockaddr_in6&>(st).sin6_port);
    return ntohs(reinterpret_cast<sockaddr_in&>(st).sin_port);
}

// The STUN servers are looked up on a side thread so a slow DNS never freezes the menu.
struct StunLookup {
    std::mutex mutex;
    std::vector<NetAddr> servers;
};

std::shared_ptr<StunLookup> startStunLookup() {
    auto result = std::make_shared<StunLookup>();
    std::thread([result] {
        const std::pair<const char*, const char*> hosts[] = {
            {"stun.l.google.com", "19302"}, {"stun.cloudflare.com", "3478"}};
        for (const auto& h : hosts) {
            for (int family : {AF_INET, AF_INET6}) {
                addrinfo hints{};
                hints.ai_family = family;
                hints.ai_socktype = SOCK_DGRAM;
                addrinfo* res = nullptr;
                if (getaddrinfo(h.first, h.second, &hints, &res) != 0 || !res) continue;
                NetAddr a{};
                if (family == AF_INET6) std::memcpy(&a, res->ai_addr, sizeof(a));
                else a = toNetAddr(*reinterpret_cast<sockaddr_in*>(res->ai_addr));
                freeaddrinfo(res);
                std::lock_guard<std::mutex> lock(result->mutex);
                result->servers.push_back(a);
            }
        }
    }).detach();
    return result;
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

// Supports IPv4 ("127.0.0.1"), IPv6 ("[2001:db8::1]:27960"), hostnames ("myfriend.gl.at.ply.gg"),
// optional "riftfrag://" invite links, and inline ":port" syntax.
bool resolveHost(const std::string& rawHost, uint16_t defaultPort,
                 NetAddr& outAddr, std::string& outCleanHost, uint16_t& outPort) {
    uint16_t fallbackPort = (defaultPort == 0) ? 27960 : defaultPort;
    std::string parsedHost;
    uint16_t parsedPort = fallbackPort;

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
    size_t closeBracket = s.find(']');
    if (!s.empty() && s[0] == '[' && closeBracket != std::string::npos) {
        parsedHost = s.substr(1, closeBracket - 1);
        if (closeBracket + 2 < s.size() && s[closeBracket + 1] == ':') {
            long parsed = std::strtol(s.c_str() + closeBracket + 2, nullptr, 10);
            if (parsed > 0 && parsed <= 65535) parsedPort = static_cast<uint16_t>(parsed);
        }
    } else if (firstColon != std::string::npos && s.find(':', firstColon + 1) == std::string::npos) {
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

    std::string portStr = std::to_string(parsedPort);
    addrinfo* res = nullptr;
    for (int family : {AF_INET, AF_INET6}) {
        addrinfo hints{};
        hints.ai_family = family;
        hints.ai_socktype = SOCK_DGRAM;
        hints.ai_protocol = IPPROTO_UDP;
        if (getaddrinfo(parsedHost.c_str(), portStr.c_str(), &hints, &res) == 0 && res) break;
        res = nullptr;
    }
    if (!res) return false;

    if (res->ai_family == AF_INET6) std::memcpy(&outAddr, res->ai_addr, sizeof(outAddr));
    else outAddr = toNetAddr(*reinterpret_cast<sockaddr_in*>(res->ai_addr));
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
// Math, Movement Multipliers & Compact Serialization Helpers
// ============================================================================

float wrapAngle(float a) {
    while (a > PI) a -= TWO_PI;
    while (a < -PI) a += TWO_PI;
    return a;
}

float lerpAngle(float a, float b, float t) {
    return wrapAngle(a + wrapAngle(b - a) * t);
}

inline float computeGravScale(const GameState& gs) {
    bool lowGrav = (gs.mutatorMode == MutatorMode::LowGravity) ||
                   (gs.mutatorMode == MutatorMode::RiftSurge && gs.activeMutator == MutatorType::LowGravity);
    return lowGrav ? 0.48f : 1.0f;
}

inline float computeSpeedMult(const GameState& gs) {
    bool hyper = (gs.mutatorMode == MutatorMode::HyperSpeed) ||
                 (gs.mutatorMode == MutatorMode::RiftSurge && gs.activeMutator == MutatorType::OverclockHaste);
    return hyper ? 1.32f : 1.0f;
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
    std::string out(src, len);
    // Text from other machines: keep only what the game font can draw
    for (char& c : out) if (c < 32 || c > 126) c = '?';
    return out;
}

uint8_t packColor(float v) {
    return static_cast<uint8_t>(clampf(v, 0.0f, 1.0f) * 255.0f + 0.5f);
}

float unpackColor(uint8_t b) {
    return static_cast<float>(b) / 255.0f;
}

int16_t packCoord64(float v) {
    float scaled = std::round(clampf(v, -511.9f, 511.9f) * 64.0f);
    return static_cast<int16_t>(clampf(scaled, -32767.0f, 32767.0f));
}

float unpackCoord64(int16_t q) {
    return static_cast<float>(q) / 64.0f;
}

int16_t packYaw(float yaw) {
    float norm = clampf(wrapAngle(yaw) / PI, -1.0f, 1.0f);
    return static_cast<int16_t>(std::round(norm * 32767.0f));
}

float unpackYaw(int16_t q) {
    return (static_cast<float>(q) / 32767.0f) * PI;
}

int16_t packPitch(float pitch) {
    float norm = clampf(pitch / (PI * 0.5f), -1.0f, 1.0f);
    return static_cast<int16_t>(std::round(norm * 32767.0f));
}

float unpackPitch(int16_t q) {
    return clampf((static_cast<float>(q) / 32767.0f) * (PI * 0.5f), -1.48f, 1.48f);
}

uint8_t packU8Scale(float v, float scale) {
    return static_cast<uint8_t>(std::round(clampf(v * scale, 0.0f, 255.0f)));
}

uint16_t packU16Scale(float v, float scale) {
    return static_cast<uint16_t>(std::round(clampf(v * scale, 0.0f, 65535.0f)));
}

uint64_t packWeaponSkins(const std::array<int, 12>& skins) {
    uint64_t bits = 0;
    for (int i = 0; i < 12; ++i) {
        uint64_t v = static_cast<uint64_t>(std::clamp(skins[i], 0, WEAPON_SKIN_COUNT - 1)) & 0x7ULL;
        bits |= (v << (i * 3));
    }
    return bits;
}

void unpackWeaponSkins(uint64_t bits, std::array<int, 12>& out) {
    for (int i = 0; i < 12; ++i) {
        int v = static_cast<int>((bits >> (i * 3)) & 0x7ULL);
        out[i] = std::clamp(v, 0, WEAPON_SKIN_COUNT - 1);
    }
}

SoundId weaponFireSound(WeaponType w) {
    switch (w) {
        case WeaponType::Shotgun:     return SoundId::ShotgunFire;
        case WeaponType::PulseRifle:  return SoundId::PulseFire;
        case WeaponType::Rocket:      return SoundId::RocketFire;
        case WeaponType::Railgun:     return SoundId::RailFire;
        case WeaponType::Plasma:      return SoundId::PlasmaFire;
        case WeaponType::Lightning:   return SoundId::LightningHum;
        case WeaponType::Flak:        return SoundId::FlakFire;
        case WeaponType::Grenade:     return SoundId::GrenadeFire;
        case WeaponType::IonLance:    return SoundId::IonLanceFire;
        case WeaponType::Nova:        return SoundId::NovaFire;
        case WeaponType::DesertEagle: return SoundId::DeagleFire;
        case WeaponType::Sword:       return SoundId::SwordSlash;
        default:                      return SoundId::PulseFire;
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
// Wire Protocol Structs (V6.0 Compact MTU-Safe Binary, Magic "RF9C")
// ============================================================================

// Protocol v6.0 (version check + 120Hz client prediction + full V6 state + admin kick, <= 1200B MTU).
constexpr uint8_t NET_MAGIC[4] = {'R', 'F', '9', 'C'};
constexpr uint16_t LAN_BEACON_PORT = 27961;
constexpr int MAX_NET_FIGHTERS = MAX_FIGHTERS;
constexpr int MAX_NET_PROJECTILES = 32;
constexpr int MAX_NET_DOMES = 4;
constexpr size_t SAFE_UDP_PAYLOAD = 1200; // Strictly under IPv4/tunnel MTU on all peers!
constexpr float SNAPSHOT_INTERVAL = 1.0f / 60.0f; // LAN peers get 60 Hz, internet peers 30 Hz
constexpr float INPUT_INTERVAL = 1.0f / 60.0f;
constexpr float BEACON_INTERVAL = 1.0f;
constexpr double PEER_TIMEOUT_SEC = 6.0;
constexpr double REJOIN_REPLACE_SEC = 2.5; // silent this long + same name rejoined = the old one is gone
// A joined player's own machine decides how many input steps it sends, so the host budgets them: real time
// plus a little for clock drift, with enough saved up to catch up after a short network hiccup.
constexpr float STEP_CREDIT_PER_TICK = 1.05f;
constexpr float STEP_CREDIT_MAX = 36.0f;          // 300 ms
constexpr size_t MAX_QUEUED_CMDS = 120;           // 1 s of input; older steps are dropped
constexpr float CHAT_CREDIT_PER_SEC = 1.0f;
constexpr float CHAT_CREDIT_MAX = 4.0f;           // lines in quick succession before the host ignores more
constexpr float CONNECT_RETRY_INTERVAL = 0.35f;
constexpr float CONNECT_TIMEOUT_SEC = 4.0f;
constexpr float CODE_WAIT_TIMEOUT_SEC = 300.0f;   // friend waits this long for the host to paste their code
constexpr float PUNCH_INTERVAL = 0.25f;
constexpr double HOST_PUNCH_SECONDS = 90.0;
constexpr double STUN_KEEPALIVE_SECONDS = 15.0;   // keeps the router mapping behind our code alive
constexpr size_t MAX_CANDIDATES = 8;
constexpr float LAN_EXPIRE_SEC = 4.0f;

enum MsgType : uint8_t {
    PKT_LAN_BEACON  = 1,
    PKT_JOIN_REQ    = 2,
    PKT_PUNCH       = 200, // "can you hear me?" sent to open routers for join codes
    PKT_PUNCH_ACK   = 201,
    PKT_JOIN_ACK    = 3,
    PKT_INPUT       = 4,
    PKT_SNAPSHOT    = 5,
    PKT_DISCONNECT  = 6,
    PKT_CHAT        = 7,
    PKT_JOIN_REJECT = 8,
    PKT_PING        = 9,
    PKT_PONG        = 10,
    PKT_VOTE        = 11
};

enum InputBtnBits : uint16_t {
    BTN_JUMP_HELD       = 1u << 0,
    BTN_JUMP_PRESSED    = 1u << 1,
    BTN_CROUCH_HELD     = 1u << 2,
    BTN_CROUCH_PRESSED  = 1u << 3,
    BTN_FIRE_HELD       = 1u << 4,
    BTN_FIRE_PRESSED    = 1u << 5,
    BTN_BLINK_PRESSED   = 1u << 6,
    BTN_ACTIVE_PRESSED  = 1u << 7,
    BTN_QUICK_SWAP      = 1u << 8,
    BTN_ZOOM_HELD       = 1u << 9,
    BTN_TAUNT_PRESSED   = 1u << 10,
    BTN_MELEE_PRESSED   = 1u << 11,
    BTN_INSPECT_PRESSED = 1u << 12,
    BTN_TOGGLE_SPECTATE = 1u << 13
};

enum FighterFlagBits : uint16_t {
    FFLAG_ALIVE          = 1u << 0,
    FFLAG_IS_BOT         = 1u << 1,
    FFLAG_IS_REMOTE      = 1u << 2,
    FFLAG_ON_GROUND      = 1u << 3,
    FFLAG_IS_SLIDING     = 1u << 4,
    FFLAG_LIGHTNING      = 1u << 5,
    FFLAG_HIT_FLASH      = 1u << 6,
    FFLAG_MUZZLE_FLASH   = 1u << 7,
    FFLAG_IS_SPECTATOR   = 1u << 8,
    FFLAG_IS_WALL_RIDING = 1u << 9,
    FFLAG_GRAPPLE_ACTIVE = 1u << 10,
    FFLAG_IS_SLAMMING    = 1u << 11,
    FFLAG_SPAWN_PROTECT  = 1u << 12
};

enum ProjFlagBits : uint8_t {
    PFLAG_BOOSTED_QUAD = 1u << 0,
    PFLAG_REFLECTED    = 1u << 1
};

enum SnapEventBits : uint8_t {
    EV_FEED       = 1u << 0,
    EV_BEAM       = 1u << 1,
    EV_KILL       = 1u << 2,
    EV_TAUNT      = 1u << 3,
    EV_WINNER_CFG = 1u << 4
};

#pragma pack(push, 1)

struct PktPingPong {
    uint8_t magic[4];
    uint8_t msgType;
    uint32_t clientTimeMs;
};

inline uint8_t packMatchOpts(const GameState& gs) {
    return static_cast<uint8_t>((gs.optRegen ? 1 : 0) | (gs.optPowerups ? 2 : 0) | (gs.matchPassword.empty() ? 0 : 4) | (gs.finalSlowmo > 0.0f ? 8 : 0) |
                                ((std::clamp(gs.weaponSet, 0, WSET_COUNT - 1) & 15) << 4));
}
inline void unpackMatchOpts(GameState& gs, uint8_t o, uint8_t timeLimit) {
    gs.optRegen = (o & 1) != 0;
    gs.optPowerups = (o & 2) != 0;
    gs.hostHasPassword = (o & 4) != 0;
    gs.finalSlowmo = (o & 8) ? 1.0f : 0.0f;
    gs.weaponSet = std::clamp<int>(o >> 4, 0, WSET_COUNT - 1);
    gs.timeLimitMin = timeLimit;
}

struct PktLanBeacon {
    uint8_t magic[4];
    uint8_t msgType;
    char version[12];
    char serverName[32];
    uint16_t gamePort;
    uint8_t mapId;
    uint8_t playerCount;
    uint8_t maxPlayers;
    uint8_t locked;
};

struct PktJoinReq {
    uint8_t magic[4];
    uint8_t msgType;
    char version[12];
    char callsign[16];
    uint8_t chassisStyle;
    uint8_t visorStyle;
    uint8_t armorColorIdx;
    uint8_t visorColorIdx;
    uint8_t auraStyle;
    uint8_t badgeId;
    uint8_t killEffect;
    uint8_t victoryPose;
    uint64_t weaponSkins; // 12 x 3-bit skins
    uint8_t flags;        // bit0: auto-switch to picked-up weapons
    char password[16];
};

struct PktJoinAck {
    uint8_t magic[4];
    uint8_t msgType;
    char version[12];
    int8_t playerId; // 1..7, or -1 if rejected (server full)
    uint8_t mapId;
    uint8_t battleMode;
    uint8_t mutatorMode;
    uint16_t fragLimit;
    uint8_t ctfCaptureLimit;
    char serverName[32];
    uint8_t matchOpts;    // bit0 regen, bit1 power-ups, bit2 password, bits 4-7 weapon set
    uint8_t timeLimitMin;
};

struct PktJoinReject {
    uint8_t magic[4];
    uint8_t msgType;
    char reason[96];
};

struct PktVote {
    uint8_t magic[4];
    uint8_t msgType;
    int8_t choice;
};

struct PktChat {
    uint8_t magic[4];
    uint8_t msgType;
    char name[16];
    char text[72];
    uint8_t color[3];
};

// One 120 Hz simulation step of a joined player's input.
struct NetCmd {
    uint16_t buttons;
    int8_t forwardQ; // x100
    int8_t rightQ;   // x100
    int16_t yawQ;
    int16_t pitchQ;
    int8_t weaponSelect;
    int8_t weaponWheel;
};

constexpr int MAX_CMDS_PER_PACKET = 30; // 250 ms of input: a lost packet is fully covered by the next one

// Header followed by numCmds NetCmd entries with consecutive seqs ending at newestSeq (oldest first).
struct PktInput {
    uint8_t magic[4];
    uint8_t msgType;
    uint32_t newestSeq;
    uint32_t clientTimeMs;
    uint32_t viewTime;      // host time (0.1 ms units) at which the client is drawing other fighters
    uint16_t reportedPingMs;
    uint8_t numCmds;
};

struct PktDisconnect {
    uint8_t magic[4];
    uint8_t msgType;
    uint8_t reason; // 0 = graceful, 1 = server full, 2 = host closing
};

struct NetFlagState {
    int16_t posQ[3];
    int8_t carrierId;
    uint8_t atHome;
    uint16_t dropReturnTimerCs;
};

struct NetTourEntry {
    char name[16];
    int16_t total;
    int16_t round;
};

struct NetEventFeed {
    uint32_t seq;
    char text[64];
    uint8_t color[3];
};

struct NetEventBeam {
    uint32_t seq;
    int16_t startQ[3];
    int16_t endQ[3];
    uint8_t color[3];
};

struct NetEventKill {
    uint32_t seq;
    int8_t killerId;
    char victim[16];
    char weapon[8];
    char medalLabel[20];
    uint8_t medalType;
    uint8_t medalColor[3];
    uint16_t frags;
};

struct NetEventTaunt {
    uint32_t seq;
    int8_t fighterId;
    char text[32];
};

struct NetWinnerConfig {
    char callsign[16];
    uint8_t chassisStyle;
    uint8_t visorStyle;
    uint8_t armorColorIdx;
    uint8_t visorColorIdx;
    uint8_t auraStyle;
    uint8_t killEffect;
    uint8_t victoryPose;
    uint8_t badgeId;
    uint64_t weaponSkins;
};

struct PktSnapshotHeader {
    uint8_t magic[4];
    uint8_t msgType;
    uint32_t snapSeq;
    uint32_t hostTime;        // host simulation clock, 0.1 ms units
    uint32_t lastAckInputSeq; // last input step the host actually SIMULATED
    uint32_t echoClientTimeMs;
    float matchTime;
    uint8_t mapId;
    uint8_t screen;
    uint16_t introTimerCs;
    uint8_t battleMode;
    uint8_t mutatorMode;
    uint8_t activeMutator;
    uint16_t mutatorTimerCs;
    uint16_t fragLimit;
    uint8_t ctfCaptureLimit;
    uint8_t teamScore[2];
    NetFlagState flags[2];
    uint8_t musicIntensity; // quantized 0..255 -> 0..1
    uint8_t playerWon;
    int8_t winnerFighterId;
    char winnerName[16];
    uint8_t numFighters;
    uint8_t numProjectiles;
    uint8_t numDomes;
    uint8_t numTour;
    uint8_t tourRound;
    uint8_t tourFinished;
    uint8_t eventFlags;
    uint8_t matchOpts;
    uint8_t timeLimitMin;
    uint8_t voteNum;       // 0 = no vote running
    uint8_t voteMaps[3];
    uint8_t voteCounts[3];
    uint8_t voteTimerS;
    uint64_t activePickupsMask;
    uint32_t recipientDamageDealt;
    uint16_t recipientHeadshots;
};

struct NetFighterState {
    int8_t id;
    uint16_t flags;
    uint8_t teamAndMeta; // bits 0..1 team (0..2), bits 2..4 archetype (0..4), bits 5..7 livesLeft (0..7)
    char name[16];
    uint8_t styleA;      // bits 0..3 chassisStyle (0..5), bits 4..7 visorStyle (0..8)
    uint8_t armorColorIdx;
    uint8_t visorColorIdx;
    uint8_t styleB;      // bits 0..3 auraStyle (0..6), bits 4..7 badgeId (0..7)
    uint8_t styleC;      // bits 0..3 killEffect (0..4), bits 4..7 victoryPose (0..4)
    uint64_t weaponSkins;// 12 x 3-bit skins
    float pos[3];
    float vel[3];
    int16_t yawQ;
    int16_t pitchQ;
    uint8_t eyeHeightQ;
    uint8_t slideTimerCs;
    uint8_t wallRideTimerCs;
    uint8_t grappleTimerCs;
    int16_t health;
    int16_t armor;
    uint8_t shieldHP;
    int16_t frags;
    int16_t deaths;
    uint8_t weaponAndTier; // bits 0..3 weapon (0..11), bits 4..7 gunGameTier (0..11)
    uint16_t hasWeaponMask;
    uint8_t ammo[static_cast<int>(WeaponType::COUNT)];
    uint8_t blinkCooldownQ;
    uint8_t heldActiveAndCharges; // bits 0..3 heldActive, bits 4..7 activeCharges
    uint8_t quadTimerDs;
    uint16_t pingMs;
    int16_t lightningEndQ[3];
    int16_t grapplePointQ[3];
};

struct NetProjState {
    int8_t ownerId;
    uint8_t type;
    uint8_t flags;
    int16_t posQ[3];
    int16_t velQ[3];
};

struct NetDomeState {
    int8_t ownerId;
    int16_t posQ[3];
    uint8_t radiusQ;
    uint16_t lifeCs;
};

#pragma pack(pop)

// Compile-time MTU invariants: base snapshot + 8 fighters + 4 domes always leaves plenty of headroom <= 1200B
static_assert(sizeof(PktSnapshotHeader) <= 116, "PktSnapshotHeader grew unexpectedly");
static_assert(sizeof(NetFighterState) <= 108, "NetFighterState grew unexpectedly");
static_assert(sizeof(PktSnapshotHeader) +
              MAX_NET_FIGHTERS * sizeof(NetFighterState) +
              MAX_NET_DOMES * sizeof(NetDomeState) <= 1024,
              "Base snapshot exceeds safe MTU budget");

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

// ============================================================================
// Client-Side Prediction Ring Buffer (120 Hz)
// ============================================================================

// Everything the shared movement step reads or writes, so the client can compare and rewind exactly.
struct MoveState {
    Vec3 pos, vel;
    bool onGround = false;
    float timeOffGround = 0.0f;
    bool isSliding = false;
    float slideTimer = 0.0f, slideCooldown = 0.0f;
    Vec3 slideDir;
    float eyeHeight = FIGHTER_EYE_H;
    int wallKicksLeft = 2;
    float wallKickCooldown = 0.0f;
    bool isWallRiding = false;
    float wallRideTimer = 0.0f;
    Vec3 wallRideNormal;
    bool grappleActive = false;
    Vec3 grapplePoint;
    float grappleTimer = 0.0f;
    bool isSlamming = false;
    float jumpPadCooldown = 0.0f, teleportCooldown = 0.0f;
    float blinkCooldown = 0.0f, blinkActiveTimer = 0.0f;

    static MoveState from(const Fighter& f) {
        MoveState m;
        m.pos = f.pos; m.vel = f.vel; m.onGround = f.onGround; m.timeOffGround = f.timeOffGround;
        m.isSliding = f.isSliding; m.slideTimer = f.slideTimer; m.slideCooldown = f.slideCooldown; m.slideDir = f.slideDir;
        m.eyeHeight = f.eyeHeightCurrent; m.wallKicksLeft = f.wallKicksLeft; m.wallKickCooldown = f.wallKickCooldown;
        m.isWallRiding = f.isWallRiding; m.wallRideTimer = f.wallRideTimer; m.wallRideNormal = f.wallRideNormal;
        m.grappleActive = f.grappleActive; m.grapplePoint = f.grapplePoint; m.grappleTimer = f.grappleTimer;
        m.isSlamming = f.isSlamming; m.jumpPadCooldown = f.jumpPadCooldown; m.teleportCooldown = f.teleportCooldown;
        m.blinkCooldown = f.blinkCooldown; m.blinkActiveTimer = f.blinkActiveTimer;
        return m;
    }
    void applyTo(Fighter& f) const {
        f.pos = pos; f.vel = vel; f.onGround = onGround; f.timeOffGround = timeOffGround;
        f.isSliding = isSliding; f.slideTimer = slideTimer; f.slideCooldown = slideCooldown; f.slideDir = slideDir;
        f.eyeHeightCurrent = eyeHeight; f.wallKicksLeft = wallKicksLeft; f.wallKickCooldown = wallKickCooldown;
        f.isWallRiding = isWallRiding; f.wallRideTimer = wallRideTimer; f.wallRideNormal = wallRideNormal;
        f.grappleActive = grappleActive; f.grapplePoint = grapplePoint; f.grappleTimer = grappleTimer;
        f.isSlamming = isSlamming; f.jumpPadCooldown = jumpPadCooldown; f.teleportCooldown = teleportCooldown;
        f.blinkCooldown = blinkCooldown; f.blinkActiveTimer = blinkActiveTimer;
    }
};

inline void decodeCmd(const NetCmd& c, PlayerInput& in, float& yaw, float& pitch) {
    in = PlayerInput{};
    in.moveForward = clampf(static_cast<float>(c.forwardQ) / 100.0f, -1.0f, 1.0f);
    in.moveRight = clampf(static_cast<float>(c.rightQ) / 100.0f, -1.0f, 1.0f);
    in.jumpHeld = (c.buttons & BTN_JUMP_HELD) != 0;
    in.jumpPressed = (c.buttons & BTN_JUMP_PRESSED) != 0;
    in.crouchHeld = (c.buttons & BTN_CROUCH_HELD) != 0;
    in.crouchPressed = (c.buttons & BTN_CROUCH_PRESSED) != 0;
    in.fireHeld = (c.buttons & BTN_FIRE_HELD) != 0;
    in.firePressed = (c.buttons & BTN_FIRE_PRESSED) != 0;
    in.blinkPressed = (c.buttons & BTN_BLINK_PRESSED) != 0;
    in.activePressed = (c.buttons & BTN_ACTIVE_PRESSED) != 0;
    in.quickSwap = (c.buttons & BTN_QUICK_SWAP) != 0;
    in.zoomHeld = (c.buttons & BTN_ZOOM_HELD) != 0;
    in.tauntPressed = (c.buttons & BTN_TAUNT_PRESSED) != 0;
    in.meleePressed = (c.buttons & BTN_MELEE_PRESSED) != 0;
    in.inspectPressed = (c.buttons & BTN_INSPECT_PRESSED) != 0;
    if (c.weaponSelect >= 0 && c.weaponSelect < WEAPON_COUNT) in.weaponSelect = c.weaponSelect;
    if (c.weaponWheel != 0) in.weaponWheel = (c.weaponWheel > 0) ? 1 : -1;
    yaw = wrapAngle(unpackYaw(c.yawQ));
    pitch = clampf(unpackPitch(c.pitchQ), -1.48f, 1.48f);
}

struct PendingInput {
    uint32_t seq = 0;
    float dt = FIXED_SIM_DT;
    NetCmd cmd{};
    MoveState after;        // predicted state after this step
    bool predicted = false;
};

struct PendingInputRing {
    static constexpr size_t CAPACITY = 160;
    std::array<PendingInput, CAPACITY> buf{};
    size_t head = 0;
    size_t count = 0;

    void clear() {
        head = 0;
        count = 0;
    }

    bool empty() const { return count == 0; }
    size_t size() const { return count; }

    void push(const PendingInput& item) {
        if (count == CAPACITY) {
            head = (head + 1) % CAPACITY;
            --count;
        }
        buf[(head + count) % CAPACITY] = item;
        ++count;
    }

    void dropUpTo(uint32_t ackSeq) {
        while (count > 0 && static_cast<int32_t>(buf[head].seq - ackSeq) <= 0) {
            head = (head + 1) % CAPACITY;
            --count;
        }
    }

    PendingInput& at(size_t i) {
        return buf[(head + i) % CAPACITY];
    }
};

// Receives on its own thread so packets are timestamped on arrival and pings are answered at once,
// instead of both waiting for the next rendered frame.
struct RxPacket {
    double time = 0.0;
    NetAddr from{};
    std::vector<uint8_t> data;
};

class NetReceiver {
public:
    ~NetReceiver() { stop(); }

    void start(SocketHandle s) {
        stop();
        sock_ = s;
        running_ = true;
        thread_ = std::thread([this] { loop(); });
    }

    void stop() {
        running_ = false;
        if (thread_.joinable()) thread_.join();
        std::lock_guard<std::mutex> lock(mutex_);
        queue_.clear();
    }

    bool pop(RxPacket& out) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (queue_.empty()) return false;
        out = std::move(queue_.front());
        queue_.pop_front();
        return true;
    }

private:
    void loop() {
        std::vector<uint8_t> buf(4096);
        while (running_) {
            fd_set rd;
            FD_ZERO(&rd);
            FD_SET(sock_, &rd);
            timeval tv{};
            tv.tv_usec = 20000;
            if (select(static_cast<int>(sock_) + 1, &rd, nullptr, nullptr, &tv) <= 0) continue;
            for (int i = 0; i < 64; ++i) {
                NetAddr from{};
                int n = udpRecvFrom(sock_, buf.data(), buf.size(), from);
                if (n <= 0) break;
                const bool stun = joincode::isStunResponse(buf.data(), n);
                if (!stun && !hasValidMagic(buf.data(), n)) continue;
                RxPacket p;
                p.time = monotonicSeconds();
                p.from = from;
                p.data.assign(buf.begin(), buf.begin() + n);
                if (!stun && buf[4] == PKT_PING && n >= static_cast<int>(sizeof(PktPingPong))) {
                    buf[4] = PKT_PONG;
                    udpSendTo(sock_, buf.data(), sizeof(PktPingPong), from);
                }
                std::lock_guard<std::mutex> lock(mutex_);
                if (queue_.size() < 2048) queue_.push_back(std::move(p));
            }
        }
    }

    SocketHandle sock_ = INVALID_SOCK;
    std::atomic<bool> running_{false};
    std::thread thread_;
    std::mutex mutex_;
    std::deque<RxPacket> queue_;
};

// Ask the OS / Wi-Fi for low-latency priority (honoured on Linux; harmless no-op elsewhere).
void setLowLatency(SocketHandle sock) {
    int tos = 0xB8; // DSCP EF
    setsockopt(sock, IPPROTO_IP, IP_TOS, reinterpret_cast<const char*>(&tos), sizeof(tos));
#ifdef IPV6_TCLASS
    setsockopt(sock, IPPROTO_IPV6, IPV6_TCLASS, reinterpret_cast<const char*>(&tos), sizeof(tos));
#endif
}

struct QueuedCmd {
    uint32_t seq = 0;
    uint32_t viewTime = 0;
    NetCmd cmd{};
};

// Positions of other fighters, stamped with the host clock and drawn slightly in the past so that
// uneven packet arrival never shows up as uneven motion.
struct InterpSample {
    double t = 0.0;
    Vec3 pos, vel;
    float yaw = 0.0f, pitch = 0.0f;
};

struct InterpTrack {
    std::deque<InterpSample> samples;
    Vec3 blend{};       // leftover error after running out of data, faded out
    Vec3 lastOut{};
    Vec3 lastVel{};
    bool wasAhead = false;
    bool hasOut = false;
};

struct ClientPeer {
    NetAddr addr{};
    bool autoSwitch = true;
    int fighterId = -1;
    int team = 0;
    int pingMs = 0;
    CharacterConfig config;
    std::string requestedName;   // before it was made unique; recognises someone who reconnects
    double joinTime = 0.0;
    double lastRecvTime = 0.0;
    float stepCredit = 0.0f;
    float chatCredit = CHAT_CREDIT_MAX;
    bool hasInput = false;
    uint32_t lastQueuedSeq = 0;  // newest input step received
    uint32_t lastInputSeq = 0;   // newest input step simulated (this is what gets acknowledged)
    uint32_t lastClientTimeMs = 0;
    std::deque<QueuedCmd> cmds;
    int starvedTicks = 0;
    int windowTicks = 0;
    int windowMinDepth = 1000;
    int excessCmds = 0;
};

} // namespace

// ============================================================================
// NetManager::Impl
// ============================================================================

struct NetManager::Impl {
    bool socketsReady = false;
    SocketHandle gameSock = INVALID_SOCK;
    NetReceiver rx;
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
    double hostClock = 0.0; // simulated seconds

    // Recent fighter positions for lag compensation (what a joined player saw when they fired)
    struct PoseFrame {
        double t = 0.0;
        std::vector<std::pair<int, Vec3>> poses;
    };
    std::deque<PoseFrame> poseHistory;

    // Host transient event tracking (repeated briefly for UDP packet-loss resilience)
    uint32_t hostFeedSeq = 0;
    float hostFeedSendTimer = 0.0f;
    std::string hostLatestFeedText;
    Vec3 hostLatestFeedColor = {1.0f, 1.0f, 1.0f};
    std::string hostObservedFeedText;
    float hostObservedFeedTimer = 0.0f;

    uint32_t hostBeamSeq = 0;
    float hostBeamSendTimer = 0.0f;
    Vec3 hostLatestBeamStart{};
    Vec3 hostLatestBeamEnd{};
    Vec3 hostLatestBeamColor = {0.76f, 0.28f, 1.0f};
    Vec3 hostObservedBeamStart{};
    Vec3 hostObservedBeamEnd{};

    uint32_t hostKillSeq = 0;
    float hostKillSendTimer = 0.0f;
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
    std::unordered_map<int, int> hostPrevCaptures;

    uint32_t hostTauntSeq = 0;
    float hostTauntSendTimer = 0.0f;
    int hostTauntFighterId = -1;
    std::string hostTauntText;
    std::unordered_map<int, float> hostPrevTauntTimer;

    // Join codes (direct connections through home routers)
    std::shared_ptr<StunLookup> stunLookup;   // non-null while a code is wanted
    joincode::StunId stunId{};
    std::vector<joincode::Endpoint> publicEndpoints; // what STUN servers see: at most one v4 and one v6
    double codeStarted = 0.0;
    double lastStunSend = 0.0;
    struct PunchTarget { std::vector<NetAddr> addrs; double until = 0.0; bool reached = false; };
    std::vector<PunchTarget> punchTargets;    // host: friends being let in
    std::vector<NetAddr> candidates;          // friend: the host's possible addresses
    bool probing = false;
    double lastPunchSend = 0.0;
    std::string notice;
    double noticeUntil = 0.0;

    void setNotice(const std::string& text, double seconds) {
        notice = text;
        noticeUntil = monotonicSeconds() + seconds;
    }

    void resetCodeState() {
        stunLookup.reset();
        publicEndpoints.clear();
        punchTargets.clear();
        candidates.clear();
        probing = false;
        notice.clear();
    }

    void beginCode() {
        if (stunLookup) return;
        std::random_device rd;
        for (auto& b : stunId) b = static_cast<uint8_t>(rd());
        stunLookup = startStunLookup();
        codeStarted = monotonicSeconds();
        lastStunSend = 0.0;
    }

    void tickStun() {
        if (!stunLookup) return;
        const double now = monotonicSeconds();
        const bool gathering = now - codeStarted < 3.0;
        if (now - lastStunSend < (gathering ? 0.4 : STUN_KEEPALIVE_SECONDS)) return;
        std::vector<NetAddr> servers;
        {
            std::lock_guard<std::mutex> lock(stunLookup->mutex);
            servers = stunLookup->servers;
        }
        if (servers.empty()) return;
        lastStunSend = now;
        const auto req = joincode::stunRequest(stunId);
        for (const auto& server : servers) udpSendTo(gameSock, req.data(), req.size(), server);
    }

    void onStunResponse(const uint8_t* data, int n) {
        joincode::Endpoint e;
        if (!stunLookup || !joincode::parseStunResponse(data, n, stunId, e)) return;
        for (auto& have : publicEndpoints) {
            if (have.isV4() == e.isV4()) return;
        }
        publicEndpoints.push_back(e);
    }

    // The code is shown once both address families answered, or after a short wait for whichever did.
    std::string currentCode() {
        if (!stunLookup || gameSock == INVALID_SOCK) return {};
        const double waited = monotonicSeconds() - codeStarted;
        if (publicEndpoints.size() < 2 && waited < 2.5) return {};
        joincode::Code code;
        code.isReply = netRole == NetRole::Client;
        code.endpoints = publicEndpoints;
        std::vector<LocalIface> ifs = listLocalIfaces(gameSock); // same-house friends use this one
        if (!ifs.empty()) {
            uint32_t be = htonl(ifs[0].ip);
            code.endpoints.push_back(joincode::makeV4(reinterpret_cast<const uint8_t*>(&be), localPortOf(gameSock)));
        }
        if (code.endpoints.empty()) return {};
        return joincode::encode(code);
    }

    void sendPunch(const NetAddr& dst, uint8_t type) {
        uint8_t pkt[6] = {};
        fillMagic(pkt);
        pkt[4] = type;
        udpSendTo(gameSock, pkt, sizeof(pkt), dst);
    }

    void tickPunch() {
        const double now = monotonicSeconds();
        if (now - lastPunchSend < PUNCH_INTERVAL) return;
        lastPunchSend = now;
        if (probing) {
            for (const auto& a : candidates) sendPunch(a, PKT_PUNCH);
        }
        for (auto it = punchTargets.begin(); it != punchTargets.end();) {
            if (now < it->until) {
                for (const auto& a : it->addrs) sendPunch(a, PKT_PUNCH);
                ++it;
                continue;
            }
            if (!it->reached) setNotice("COULD NOT REACH THAT FRIEND - THEIR ROUTER OR YOURS IS BLOCKING IT", 12.0);
            it = punchTargets.erase(it);
        }
    }

    // Client state
    NetAddr serverAddr{};
    std::string serverIpStr;
    uint16_t serverPort = 27960;
    bool connecting = false;
    bool connected = false;
    float connectElapsed = 0.0f;
    float joinRetryTimer = 0.0f;
    double lastServerRecvTime = 0.0;
    float voteSendClock = 0.0f;
    uint32_t inputSeq = 0;
    uint32_t lastSentInputSeq = 0;
    float inputSendTimer = 0.0f;
    PlayerInput clientAccumInput{};

    // Client-side prediction & quiet reconciliation (120 Hz)
    PendingInputRing pendingInputs;
    float predAccum = 0.0f;
    Vec3 predSmoothOffset = {0.0f, 0.0f, 0.0f};
    bool predOffsetApplied = false;
    Vec3 predSimPos{};              // exact simulated position while gs.player.pos holds the drawn one
    Vec3 predPrevTickPos{};
    MoveState ackedState;
    uint32_t ackedSeq = 0;
    bool hasAckedState = false;
    bool serverPlaying = false;
    float predFireCooldown = 0.0f;
    double lastPredictedShot = -10.0;
    uint32_t weaponPredictSeq = 0;
    bool weaponPredicted = false;

    // Snapshot interpolation clock
    std::unordered_map<int, InterpTrack> tracks;
    std::deque<std::pair<double, double>> clockSamples; // (arrival time, host time - arrival time)
    double clockOffset = 0.0;
    double interpDelay = 0.05;
    double renderTime = 0.0;
    double presentTime = 0.0;
    double lastSnapHostTime = 0.0;
    double lastFrameTime = 0.0;
    bool clockReady = false;

    void resetClientSync() {
        pendingInputs.clear();
        predAccum = 0.0f;
        predSmoothOffset = {0.0f, 0.0f, 0.0f};
        predOffsetApplied = false;
        hasAckedState = false;
        ackedSeq = 0;
        serverPlaying = false;
        predFireCooldown = 0.0f;
        lastPredictedShot = -10.0;
        weaponPredicted = false;
        tracks.clear();
        tally = MatchTally{};
        clockSamples.clear();
        clockReady = false;
        lastSnapHostTime = 0.0;
        interpDelay = 0.05;
    }

    void noteSnapshotTime(double hostT, double arrival) {
        if (clockReady && std::fabs(hostT - lastSnapHostTime) > 2.0) {
            clockSamples.clear();
            tracks.clear();
            clockReady = false;
        }
        double interval = clockReady ? std::max(0.0, hostT - lastSnapHostTime) : 0.0;
        lastSnapHostTime = hostT;
        clockSamples.push_back({arrival, hostT - arrival});
        while (clockSamples.size() > 2 && arrival - clockSamples.front().first > 3.0) clockSamples.pop_front();

        // The least-delayed packet tells us the host's "now"; everyone else's lateness is the jitter.
        double best = clockSamples.front().second;
        for (const auto& c : clockSamples) best = std::max(best, c.second);
        clockOffset = best;
        std::vector<double> late;
        late.reserve(clockSamples.size());
        for (const auto& c : clockSamples) late.push_back(best - c.second);
        size_t k = std::min(late.size() - 1, late.size() * 97 / 100);
        std::nth_element(late.begin(), late.begin() + static_cast<long>(k), late.end());
        snapInterval += (std::min(interval, 0.1) - snapInterval) * 0.05;
        interpDelay = std::clamp(late[k] + std::max(snapInterval, 1.0 / 60.0) * 1.25 + 0.004, 0.025, 0.16);
        if (!clockReady) {
            presentTime = arrival + clockOffset;
            renderTime = presentTime - interpDelay;
            clockReady = true;
        }
    }
    double snapInterval = 1.0 / 60.0;

    // Advance both clocks at (almost) real speed, easing toward their targets so motion never hitches.
    void advanceClocks(double nowS) {
        double step = std::clamp(nowS - lastFrameTime, 0.0, 0.25);
        lastFrameTime = nowS;
        if (!clockReady) return;
        auto ease = [step](double& v, double target) {
            double err = target - v;
            if (std::fabs(err) > 0.3) v = target;
            else v += step * (1.0 + std::clamp(err * 3.0, -0.10, 0.10));
        };
        ease(presentTime, nowS + clockOffset);
        ease(renderTime, nowS + clockOffset - interpDelay);
    }

    void pushTrackSample(int id, const InterpSample& smp, bool reset) {
        InterpTrack& tr = tracks[id];
        if (reset) tr = InterpTrack{};
        if (!tr.samples.empty() && smp.t <= tr.samples.back().t) tr.samples.back() = smp;
        else tr.samples.push_back(smp);
        while (tr.samples.size() > 64) tr.samples.pop_front();
    }

    void interpolateRemoteFighters(GameState& gs, float dt) {
        if (!clockReady) return;
        for (auto& b : gs.bots) {
            auto it = tracks.find(b.id);
            if (it == tracks.end() || it->second.samples.empty()) continue;
            InterpTrack& tr = it->second;
            auto& q = tr.samples;
            while (q.size() > 2 && q[1].t <= renderTime) q.pop_front();

            const InterpSample& a = q.front();
            Vec3 pos = a.pos;
            Vec3 vel = a.vel;
            bool ahead = false;
            if (q.size() >= 2 && renderTime < q[1].t) {
                const InterpSample& c = q[1];
                double span = c.t - a.t;
                float k = clampf(static_cast<float>((renderTime - a.t) / std::max(span, 1e-6)), 0.0f, 1.0f);
                bool warped = length(c.pos - a.pos) > 2.5f + 45.0f * static_cast<float>(span);
                pos = warped ? (k < 0.5f ? a.pos : c.pos) : lerp(a.pos, c.pos, k);
                vel = lerp(a.vel, c.vel, k);
                b.yaw = lerpAngle(a.yaw, c.yaw, k);
                b.pitch = a.pitch + (c.pitch - a.pitch) * k;
            } else {
                const InterpSample& l = q.back();
                float over = clampf(static_cast<float>(renderTime - l.t), 0.0f, 0.12f);
                ahead = renderTime > l.t;
                pos = l.pos + l.vel * over;
                vel = l.vel;
                b.yaw = l.yaw;
                b.pitch = l.pitch;
            }
            if (tr.wasAhead && tr.hasOut) {
                // Data resumed (or changed) after guessing: fade the difference out instead of jumping
                tr.blend = tr.lastOut + tr.lastVel * dt - pos;
                if (lengthSq(tr.blend) > 9.0f) tr.blend = {0.0f, 0.0f, 0.0f};
            }
            tr.blend *= std::exp(-14.0f * dt);
            pos += tr.blend;
            tr.wasAhead = ahead;
            tr.lastOut = pos;
            tr.lastVel = vel;
            tr.hasOut = true;
            b.pos = pos;
        }
    }

    void predictStep(GameState& gs, Fighter& lp, const PendingInput& pi) {
        PlayerInput in;
        decodeCmd(pi.cmd, in, lp.yaw, lp.pitch);
        simulateFighterMovementOnly(gs.map, lp, in, pi.dt, computeGravScale(gs), computeSpeedMult(gs));
    }
    float localSlideSoundCooldown = 0.0f;
    bool prevLocalSpectator = false;
    bool pendingSpectateToggle = false;

    bool hasReceivedSnap = false;
    uint32_t lastSnapSeq = 0;
    int pingMs = 0;
    bool hasDirectPong = false;
    float pingSendTimer = 0.0f;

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
        if (!isTeamMode(gs.battleMode)) return 0;
        const bool hostPlays = !gs.player.isSpectator; // a dedicated server's host only watches
        int redCount = (hostPlays && gs.player.team == 1) ? 1 : 0;
        int blueCount = (hostPlays && gs.player.team == 2) ? 1 : 0;
        for (const auto& b : gs.bots) {
            if (b.team == 1) ++redCount;
            else if (b.team == 2) ++blueCount;
        }
        return (redCount <= blueCount) ? 1 : 2;
    }

    // Helper: create fighter for a remote human peer and insert into gs.bots/botBrains
    void ensurePeerFighterInGameState(GameState& gs, ClientPeer& peer) {
        if (Fighter* existing = gs.getFighterById(peer.fighterId)) {
            existing->autoSwitchPickup = peer.autoSwitch; // survives match restarts
            existing->pingMs = peer.pingMs;
            if (isTeamMode(gs.battleMode) && existing->team == 0) {
                peer.team = chooseBalancedTeam(gs);
                existing->team = peer.team;
            } else if (!isTeamMode(gs.battleMode) && existing->team != 0) {
                peer.team = 0;
                existing->team = 0;
            }
            return;
        }
        Fighter f;
        f.id = peer.fighterId;
        f.isBot = false;
        f.isRemoteHuman = true;
        f.pingMs = peer.pingMs;
        if (isTeamMode(gs.battleMode)) {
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
        f.livesLeft = LMS_START_LIVES;
        f.gunGameTier = 0;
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
        // Drop CTF flag if this disconnecting/kicked player was carrying one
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

    // Removes player bodies nobody controls (left over from another server or a lost connection)
    void removeOrphanedPlayers(GameState& gs, std::vector<PlayerInput>* otherInputs = nullptr) {
        for (int i = static_cast<int>(gs.bots.size()) - 1; i >= 0; --i) {
            if (!gs.bots[i].isRemoteHuman) continue;
            int fid = gs.bots[i].id;
            bool owned = std::any_of(clients.begin(), clients.end(),
                                     [fid](const ClientPeer& c) { return c.fighterId == fid; });
            if (!owned) removeFighterById(gs, fid, otherInputs);
        }
    }

    void sendJoinAck(const GameState& gs, const NetAddr& dst, int8_t assignedId) {
        PktJoinAck ack{};
        fillMagic(ack.magic);
        ack.msgType = PKT_JOIN_ACK;
        copyStrFixed(ack.version, sizeof(ack.version), NET_PROTOCOL_VERSION);
        ack.playerId = assignedId;
        ack.mapId = static_cast<uint8_t>(gs.selectedMap);
        ack.battleMode = static_cast<uint8_t>(gs.battleMode);
        ack.mutatorMode = static_cast<uint8_t>(gs.mutatorMode);
        ack.fragLimit = static_cast<uint16_t>(std::clamp(gs.fragLimit, 1, 999));
        ack.ctfCaptureLimit = static_cast<uint8_t>(std::clamp(gs.ctfCaptureLimit, 1, 99));
        copyStrFixed(ack.serverName, sizeof(ack.serverName), serverName);
        ack.matchOpts = packMatchOpts(gs);
        ack.timeLimitMin = static_cast<uint8_t>(std::clamp(gs.timeLimitMin, 0, 255));
        udpSendTo(gameSock, &ack, sizeof(ack), dst);
    }

    void sendJoinReject(const NetAddr& dst, const std::string& reason) {
        PktJoinReject rej{};
        fillMagic(rej.magic);
        rej.msgType = PKT_JOIN_REJECT;
        copyStrFixed(rej.reason, sizeof(rej.reason), reason);
        udpSendTo(gameSock, &rej, sizeof(rej), dst);
    }

    void sendJoinRequest(const GameState& gs) {
        PktJoinReq req{};
        fillMagic(req.magic);
        req.msgType = PKT_JOIN_REQ;
        copyStrFixed(req.version, sizeof(req.version), NET_PROTOCOL_VERSION);
        std::string cs = trimString(gs.playerProfile.callsign);
        if (cs.empty()) cs = "PLAYER";
        copyStrFixed(req.callsign, sizeof(req.callsign), cs);
        req.chassisStyle = static_cast<uint8_t>(std::clamp(gs.playerProfile.chassisStyle, 0, CHASSIS_COUNT - 1));
        req.visorStyle = static_cast<uint8_t>(std::clamp(gs.playerProfile.visorStyle, 0, VISOR_COUNT - 1));
        req.armorColorIdx = static_cast<uint8_t>(std::clamp(gs.playerProfile.armorColorIdx, 0, PALETTE_COUNT - 1));
        req.visorColorIdx = static_cast<uint8_t>(std::clamp(gs.playerProfile.visorColorIdx, 0, PALETTE_COUNT - 1));
        req.auraStyle = static_cast<uint8_t>(std::clamp(gs.playerProfile.auraStyle, 0, AURA_COUNT - 1));
        req.badgeId = static_cast<uint8_t>(std::clamp(gs.playerProfile.badgeId, 0, BADGE_COUNT - 1));
        req.killEffect = static_cast<uint8_t>(std::clamp(gs.playerProfile.killEffect, 0, KILL_FX_COUNT - 1));
        req.victoryPose = static_cast<uint8_t>(std::clamp(gs.playerProfile.victoryPose, 0, VICTORY_POSE_COUNT - 1));
        req.weaponSkins = packWeaponSkins(gs.playerProfile.weaponSkins);
        req.flags = gs.player.autoSwitchPickup ? 1 : 0;
        copyStrFixed(req.password, sizeof(req.password), gs.joinPassword);
        udpSendTo(gameSock, &req, sizeof(req), serverAddr);
    }

    void sendDisconnectPkt(const NetAddr& dst, uint8_t reason) {
        PktDisconnect pkt{};
        fillMagic(pkt.magic);
        pkt.msgType = PKT_DISCONNECT;
        pkt.reason = reason;
        udpSendTo(gameSock, &pkt, sizeof(pkt), dst);
    }

    void packFighterState(const Fighter& f, NetFighterState& out) {
        std::memset(&out, 0, sizeof(out));
        out.id = static_cast<int8_t>(f.id);

        uint16_t fl = 0;
        if (f.alive)                    fl |= FFLAG_ALIVE;
        if (f.isBot)                    fl |= FFLAG_IS_BOT;
        if (f.isRemoteHuman)            fl |= FFLAG_IS_REMOTE;
        if (f.onGround)                 fl |= FFLAG_ON_GROUND;
        if (f.isSliding)                fl |= FFLAG_IS_SLIDING;
        if (f.lightningActive)          fl |= FFLAG_LIGHTNING;
        if (f.hitFlashTimer > 0.01f)    fl |= FFLAG_HIT_FLASH;
        if (f.muzzleFlashTimer > 0.01f) fl |= FFLAG_MUZZLE_FLASH;
        if (f.isSpectator)              fl |= FFLAG_IS_SPECTATOR;
        if (f.isWallRiding)             fl |= FFLAG_IS_WALL_RIDING;
        if (f.grappleActive)            fl |= FFLAG_GRAPPLE_ACTIVE;
        if (f.isSlamming)               fl |= FFLAG_IS_SLAMMING;
        if (f.spawnProtect > 0.0f)      fl |= FFLAG_SPAWN_PROTECT;
        out.flags = fl;

        uint8_t teamBits = static_cast<uint8_t>(std::clamp(f.team, 0, 2)) & 0x03u;
        uint8_t archBits = static_cast<uint8_t>(std::clamp(static_cast<int>(f.archetype), 0, 4)) & 0x07u;
        uint8_t livesBits = static_cast<uint8_t>(std::clamp(f.livesLeft, 0, 7)) & 0x07u;
        out.teamAndMeta = static_cast<uint8_t>(teamBits | (archBits << 2) | (livesBits << 5));

        copyStrFixed(out.name, sizeof(out.name), f.name);

        uint8_t ch = static_cast<uint8_t>(std::clamp(f.custom.chassisStyle, 0, CHASSIS_COUNT - 1)) & 0x0Fu;
        uint8_t vi = static_cast<uint8_t>(std::clamp(f.custom.visorStyle, 0, VISOR_COUNT - 1)) & 0x0Fu;
        out.styleA = static_cast<uint8_t>(ch | (vi << 4));
        out.armorColorIdx = static_cast<uint8_t>(std::clamp(f.custom.armorColorIdx, 0, PALETTE_COUNT - 1));
        out.visorColorIdx = static_cast<uint8_t>(std::clamp(f.custom.visorColorIdx, 0, PALETTE_COUNT - 1));

        uint8_t au = static_cast<uint8_t>(std::clamp(f.custom.auraStyle, 0, AURA_COUNT - 1)) & 0x0Fu;
        uint8_t bg = static_cast<uint8_t>(std::clamp(f.custom.badgeId, 0, BADGE_COUNT - 1)) & 0x0Fu;
        out.styleB = static_cast<uint8_t>(au | (bg << 4));

        uint8_t kf = static_cast<uint8_t>(std::clamp(f.custom.killEffect, 0, KILL_FX_COUNT - 1)) & 0x0Fu;
        uint8_t vp = static_cast<uint8_t>(std::clamp(f.custom.victoryPose, 0, VICTORY_POSE_COUNT - 1)) & 0x0Fu;
        out.styleC = static_cast<uint8_t>(kf | (vp << 4));

        out.weaponSkins = packWeaponSkins(f.custom.weaponSkins);

        out.pos[0] = f.pos.x; out.pos[1] = f.pos.y; out.pos[2] = f.pos.z;
        out.vel[0] = f.vel.x; out.vel[1] = f.vel.y; out.vel[2] = f.vel.z;
        out.yawQ = packYaw(f.yaw);
        out.pitchQ = packPitch(f.pitch);
        out.eyeHeightQ = packU8Scale(f.eyeHeightCurrent, 100.0f);
        out.slideTimerCs = packU8Scale(f.slideTimer, 100.0f);
        out.wallRideTimerCs = packU8Scale(f.wallRideTimer, 100.0f);
        out.grappleTimerCs = packU8Scale(f.grappleTimer, 100.0f);

        out.health = static_cast<int16_t>(std::clamp(f.health, -1000, 1000));
        out.armor = static_cast<int16_t>(std::clamp(f.armor, 0, 1000));
        out.shieldHP = static_cast<uint8_t>(std::clamp(f.shieldHP, 0, 255));
        out.frags = static_cast<int16_t>(std::clamp(f.frags, -1000, 10000));
        out.deaths = static_cast<int16_t>(std::clamp(f.deaths, 0, 10000));

        uint8_t wep = static_cast<uint8_t>(std::clamp(static_cast<int>(f.weapon), 0, WEAPON_COUNT - 1)) & 0x0Fu;
        uint8_t tier = static_cast<uint8_t>(std::clamp(f.gunGameTier, 0, WEAPON_COUNT - 1)) & 0x0Fu;
        out.weaponAndTier = static_cast<uint8_t>(wep | (tier << 4));

        uint16_t wMask = 0;
        for (int w = 0; w < WEAPON_COUNT; ++w) {
            if (f.hasWeapon[w]) wMask |= static_cast<uint16_t>(1u << w);
            out.ammo[w] = static_cast<uint8_t>(std::clamp(f.ammo[w], 0, 255));
        }
        out.hasWeaponMask = wMask;
        out.blinkCooldownQ = packU8Scale(f.blinkCooldown, 50.0f);

        uint8_t act = static_cast<uint8_t>(std::clamp(static_cast<int>(f.heldActive), 0, static_cast<int>(ActiveAbilityType::COUNT) - 1)) & 0x0Fu;
        uint8_t chg = static_cast<uint8_t>(std::clamp(f.activeCharges, 0, 15)) & 0x0Fu;
        out.heldActiveAndCharges = static_cast<uint8_t>(act | (chg << 4));

        out.quadTimerDs = packU8Scale(f.quadTimer, 10.0f);
        out.pingMs = static_cast<uint16_t>(std::clamp(f.pingMs, 0, 9999));

        out.lightningEndQ[0] = packCoord64(f.lightningEnd.x);
        out.lightningEndQ[1] = packCoord64(f.lightningEnd.y);
        out.lightningEndQ[2] = packCoord64(f.lightningEnd.z);

        out.grapplePointQ[0] = packCoord64(f.grapplePoint.x);
        out.grapplePointQ[1] = packCoord64(f.grapplePoint.y);
        out.grapplePointQ[2] = packCoord64(f.grapplePoint.z);
    }

    void observeHostEvents(const GameState& gs, float dt) {
        hostFeedSendTimer = std::max(0.0f, hostFeedSendTimer - dt);
        hostBeamSendTimer = std::max(0.0f, hostBeamSendTimer - dt);
        hostKillSendTimer = std::max(0.0f, hostKillSendTimer - dt);
        hostTauntSendTimer = std::max(0.0f, hostTauntSendTimer - dt);

        // 1. Track latest feed line
        if (!gs.feed.empty()) {
            const FeedEvent& latest = gs.feed.back();
            if (latest.text != hostObservedFeedText || latest.timer > hostObservedFeedTimer + 0.15f) {
                ++hostFeedSeq;
                hostFeedSendTimer = 0.65f;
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
                hostBeamSendTimer = 0.45f;
                hostLatestBeamStart = b.start;
                hostLatestBeamEnd = b.end;
                hostLatestBeamColor = b.color;
                hostObservedBeamStart = b.start;
                hostObservedBeamEnd = b.end;
            }
        }

        // 3. Track kills for host and remote human clients so clients get juicy kill popups
        if (gs.killPopup.timer > hostObservedPopupTimer + 0.15f) {
            ++hostKillSeq;
            hostKillSendTimer = 0.75f;
            hostKillKillerId = gs.player.id;
            hostKillVictim = gs.killPopup.victimName;
            hostKillWeapon = gs.killPopup.weaponShort;
            hostKillMedalLabel = gs.killPopup.medalLabel;
            hostKillMedalType = gs.killPopup.medal;
            hostKillMedalColor = gs.killPopup.medalColor;
            hostKillFrags = gs.killPopup.killNumber;
        }
        hostObservedPopupTimer = gs.killPopup.timer;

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
                hostKillSendTimer = 0.75f;
                hostKillKillerId = b.id;
                hostKillVictim = (newVictimId != -1 && newVictimId != b.id) ? newVictimName : "ENEMY";
                int wIdx = std::clamp(static_cast<int>(b.weapon), 0, WEAPON_COUNT - 1);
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
                auto cap = hostPrevCaptures.find(b.id);
                if (cap != hostPrevCaptures.end() && b.flagCaptures > cap->second) {
                    hostKillVictim = "THE FLAG";
                    hostKillWeapon = "CTF";
                    hostKillMedalType = MedalType::FlagCapture;
                    hostKillMedalLabel = "FLAG CAPTURED!";
                    hostKillMedalColor = {1.00f, 0.86f, 0.18f};
                }
            }
            hostPrevFrags[b.id] = b.frags;
            hostPrevCaptures[b.id] = b.flagCaptures;
        }
        hostPrevFrags[gs.player.id] = gs.player.frags;

        // 4. Track taunt triggers for all fighters (host, bots, and remote humans)
        auto checkTaunt = [&](const Fighter& f) {
            float prevT = 0.0f;
            auto it = hostPrevTauntTimer.find(f.id);
            if (it != hostPrevTauntTimer.end()) prevT = it->second;
            if (f.tauntBubbleTimer > prevT + 0.15f && !f.tauntText.empty()) {
                ++hostTauntSeq;
                hostTauntSendTimer = 0.65f;
                hostTauntFighterId = f.id;
                hostTauntText = f.tauntText;
            }
            hostPrevTauntTimer[f.id] = f.tauntBubbleTimer;
        };
        checkTaunt(gs.player);
        for (const auto& b : gs.bots) checkTaunt(b);
    }

    void recordPoses(const GameState& gs) {
        PoseFrame fr;
        fr.t = hostClock;
        if (gs.player.alive) fr.poses.push_back({gs.player.id, gs.player.pos});
        for (const auto& b : gs.bots) if (b.alive) fr.poses.push_back({b.id, b.pos});
        poseHistory.push_back(std::move(fr));
        while (poseHistory.size() > 48) poseHistory.pop_front(); // 0.4 s at 120 Hz
    }

    bool poseAt(int id, double t, Vec3& out) const {
        const Vec3* prev = nullptr;
        double prevT = 0.0;
        for (const auto& fr : poseHistory) {
            const Vec3* cur = nullptr;
            for (const auto& p : fr.poses) if (p.first == id) { cur = &p.second; break; }
            if (!cur) { prev = nullptr; continue; }
            if (fr.t >= t) {
                if (!prev || length(*cur - *prev) > 2.0f) out = *cur;
                else out = lerp(*prev, *cur, static_cast<float>((t - prevT) / std::max(fr.t - prevT, 1e-6)));
                return true;
            }
            prev = cur;
            prevT = fr.t;
        }
        return false;
    }

    // Executes one input step of a joined player. While they attack, the others are put back where that
    // player saw them, so aiming straight at a target hits it despite the network delay.
    void runOneCommand(GameState& gs, ClientPeer& peer, size_t botIdx, const PlayerInput& in, uint32_t viewTime) {
        Fighter& pf = gs.bots[botIdx];
        struct Moved { Fighter* f; Vec3 real, seen; };
        std::vector<Moved> moved;
        if ((in.fireHeld || in.firePressed || in.meleePressed) && pf.alive && viewTime != 0) {
            double t = std::clamp(static_cast<double>(viewTime) / 10000.0, hostClock - 0.30, hostClock);
            auto rewind = [&](Fighter& f) {
                Vec3 seen;
                if (f.id == peer.fighterId || !f.alive || !poseAt(f.id, t, seen)) return;
                moved.push_back({&f, f.pos, seen});
                f.pos = seen;
            };
            rewind(gs.player);
            for (auto& b : gs.bots) rewind(b);
        }
        runNetFighterCommand(gs, pf, in, gs.finalSlowmo > 0.0f ? FIXED_SIM_DT * FINAL_SLOWMO_SPEED : FIXED_SIM_DT);
        for (auto& m : moved) m.f->pos = m.real;
    }

    void toggleSpectate(GameState& gs, Fighter& pf) { setSpectator(gs, pf, !pf.isSpectator); }

    // Names identify players in scores, tour points and /kick, so no two may be the same.
    std::string uniqueCallsign(const GameState& gs, const std::string& wanted) const {
        auto taken = [&](const std::string& n) {
            if (gs.player.name == n) return true;
            for (const auto& b : gs.bots) if (b.name == n) return true;
            return false;
        };
        constexpr size_t MAX_LEN = sizeof(PktJoinReq::callsign) - 1;
        std::string name = wanted;
        for (int i = 2; taken(name) && i < 100; ++i) {
            const std::string suffix = "-" + std::to_string(i);
            name = wanted.substr(0, MAX_LEN - suffix.size()) + suffix;
        }
        return name;
    }

    // Called once per 120 Hz host tick. Plays the player's own steps back one by one, so the host ends up
    // exactly where the player's machine predicted. The queue absorbs uneven packet arrival.
    void runPeerCommands(GameState& gs, ClientPeer& peer, size_t botIdx) {
        if (gs.screen != GameScreen::Playing) {
            for (const auto& qc : peer.cmds) {
                if (qc.cmd.buttons & BTN_TOGGLE_SPECTATE) toggleSpectate(gs, gs.bots[botIdx]);
            }
            peer.cmds.clear();
            peer.lastInputSeq = peer.lastQueuedSeq;
            peer.starvedTicks = 0;
            return;
        }

        peer.stepCredit = std::min(STEP_CREDIT_MAX, peer.stepCredit + STEP_CREDIT_PER_TICK);

        constexpr int IDLE_AFTER_TICKS = 30; // 250 ms of silence
        if (peer.cmds.empty()) {
            if (++peer.starvedTicks > IDLE_AFTER_TICKS) {
                runOneCommand(gs, peer, botIdx, PlayerInput{}, 0); // keep falling / respawning
                peer.stepCredit = std::max(0.0f, peer.stepCredit - 1.0f);
            }
            return;
        }
        if (peer.starvedTicks > IDLE_AFTER_TICKS) {
            // We already simulated that time without them; do not fast-forward through the backlog
            while (peer.cmds.size() > 6) {
                peer.lastInputSeq = peer.cmds.front().seq;
                peer.cmds.pop_front();
            }
        }
        peer.starvedTicks = 0;

        // Trim leftover delay once the connection has been calmer for a few seconds
        int depth = static_cast<int>(peer.cmds.size());
        peer.windowMinDepth = std::min(peer.windowMinDepth, depth - 1);
        if (++peer.windowTicks >= 360) {
            peer.excessCmds = std::max(0, peer.windowMinDepth - 1);
            peer.windowTicks = 0;
            peer.windowMinDepth = 1000;
        }
        int steps = 1;
        if (depth > 36) {
            steps = 3;
        } else if (peer.excessCmds > 0 && depth > 1 && (peer.windowTicks % 8) == 0) {
            steps = 2;
            --peer.excessCmds;
        }
        for (int i = 0; i < steps && peer.stepCredit >= 1.0f && !peer.cmds.empty() &&
                        gs.screen == GameScreen::Playing; ++i) {
            peer.stepCredit -= 1.0f;
            QueuedCmd qc = peer.cmds.front();
            peer.cmds.pop_front();
            peer.lastInputSeq = qc.seq;
            Fighter& pf = gs.bots[botIdx];
            if (qc.cmd.buttons & BTN_TOGGLE_SPECTATE) toggleSpectate(gs, pf);
            PlayerInput in;
            float yaw = 0.0f, pitch = 0.0f;
            decodeCmd(qc.cmd, in, yaw, pitch);
            pf.yaw = yaw;
            pf.pitch = pitch;
            runOneCommand(gs, peer, botIdx, in, qc.viewTime);
        }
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
            np.posQ[0] = packCoord64(p.pos.x);
            np.posQ[1] = packCoord64(p.pos.y);
            np.posQ[2] = packCoord64(p.pos.z);
            np.velQ[0] = packCoord64(p.vel.x);
            np.velQ[1] = packCoord64(p.vel.y);
            np.velQ[2] = packCoord64(p.vel.z);
        }

        // Collect Chrono Domes (up to MAX_NET_DOMES)
        std::array<NetDomeState, MAX_NET_DOMES> domeBuf{};
        int numDomes = 0;
        for (const auto& d : gs.chronoDomes) {
            if (numDomes >= MAX_NET_DOMES) break;
            NetDomeState& nd = domeBuf[numDomes++];
            nd.ownerId = static_cast<int8_t>(d.ownerId);
            nd.posQ[0] = packCoord64(d.pos.x);
            nd.posQ[1] = packCoord64(d.pos.y);
            nd.posQ[2] = packCoord64(d.pos.z);
            nd.radiusQ = packU8Scale(d.radius, 10.0f);
            nd.lifeCs = packU16Scale(d.life, 100.0f);
        }

        // Collect Arena Tour standings ONLY when playing ArenaTour
        std::array<NetTourEntry, 8> tourBuf{};
        int numTour = 0;
        if (gs.battleMode == BattleMode::ArenaTour) {
            numTour = static_cast<int>(std::min<size_t>(gs.tourPoints.size(), 8));
            for (int ti = 0; ti < numTour; ++ti) {
                copyStrFixed(tourBuf[ti].name, sizeof(tourBuf[ti].name), gs.tourPoints[ti].first);
                tourBuf[ti].total = static_cast<int16_t>(std::clamp(gs.tourPoints[ti].second, -999, 9999));
                int rp = 0;
                for (const auto& rr : gs.tourRoundResult) {
                    if (rr.first == gs.tourPoints[ti].first) rp = rr.second;
                }
                tourBuf[ti].round = static_cast<int16_t>(std::clamp(rp, -999, 9999));
            }
        }

        // Prepare optional event blocks
        NetEventFeed evFeed{};
        evFeed.seq = hostFeedSeq;
        copyStrFixed(evFeed.text, sizeof(evFeed.text), hostLatestFeedText);
        evFeed.color[0] = packColor(hostLatestFeedColor.x);
        evFeed.color[1] = packColor(hostLatestFeedColor.y);
        evFeed.color[2] = packColor(hostLatestFeedColor.z);

        NetEventBeam evBeam{};
        evBeam.seq = hostBeamSeq;
        evBeam.startQ[0] = packCoord64(hostLatestBeamStart.x);
        evBeam.startQ[1] = packCoord64(hostLatestBeamStart.y);
        evBeam.startQ[2] = packCoord64(hostLatestBeamStart.z);
        evBeam.endQ[0] = packCoord64(hostLatestBeamEnd.x);
        evBeam.endQ[1] = packCoord64(hostLatestBeamEnd.y);
        evBeam.endQ[2] = packCoord64(hostLatestBeamEnd.z);
        evBeam.color[0] = packColor(hostLatestBeamColor.x);
        evBeam.color[1] = packColor(hostLatestBeamColor.y);
        evBeam.color[2] = packColor(hostLatestBeamColor.z);

        NetEventKill evKill{};
        evKill.seq = hostKillSeq;
        evKill.killerId = static_cast<int8_t>(hostKillKillerId);
        copyStrFixed(evKill.victim, sizeof(evKill.victim), hostKillVictim);
        copyStrFixed(evKill.weapon, sizeof(evKill.weapon), hostKillWeapon);
        copyStrFixed(evKill.medalLabel, sizeof(evKill.medalLabel), hostKillMedalLabel);
        evKill.medalType = static_cast<uint8_t>(hostKillMedalType);
        evKill.medalColor[0] = packColor(hostKillMedalColor.x);
        evKill.medalColor[1] = packColor(hostKillMedalColor.y);
        evKill.medalColor[2] = packColor(hostKillMedalColor.z);
        evKill.frags = static_cast<uint16_t>(std::clamp(hostKillFrags, 0, 65535));

        NetEventTaunt evTaunt{};
        evTaunt.seq = hostTauntSeq;
        evTaunt.fighterId = static_cast<int8_t>(hostTauntFighterId);
        copyStrFixed(evTaunt.text, sizeof(evTaunt.text), hostTauntText);

        NetWinnerConfig evWin{};
        std::string winName = gs.winnerConfig.callsign.empty() ? gs.winnerName : gs.winnerConfig.callsign;
        copyStrFixed(evWin.callsign, sizeof(evWin.callsign), winName);
        evWin.chassisStyle = static_cast<uint8_t>(std::clamp(gs.winnerConfig.chassisStyle, 0, CHASSIS_COUNT - 1));
        evWin.visorStyle = static_cast<uint8_t>(std::clamp(gs.winnerConfig.visorStyle, 0, VISOR_COUNT - 1));
        evWin.armorColorIdx = static_cast<uint8_t>(std::clamp(gs.winnerConfig.armorColorIdx, 0, PALETTE_COUNT - 1));
        evWin.visorColorIdx = static_cast<uint8_t>(std::clamp(gs.winnerConfig.visorColorIdx, 0, PALETTE_COUNT - 1));
        evWin.auraStyle = static_cast<uint8_t>(std::clamp(gs.winnerConfig.auraStyle, 0, AURA_COUNT - 1));
        evWin.killEffect = static_cast<uint8_t>(std::clamp(gs.winnerConfig.killEffect, 0, KILL_FX_COUNT - 1));
        evWin.victoryPose = static_cast<uint8_t>(std::clamp(gs.winnerConfig.victoryPose, 0, VICTORY_POSE_COUNT - 1));
        evWin.badgeId = static_cast<uint8_t>(std::clamp(gs.winnerConfig.badgeId, 0, BADGE_COUNT - 1));
        evWin.weaponSkins = packWeaponSkins(gs.winnerConfig.weaponSkins);

        // Enforce strict SAFE_UDP_PAYLOAD (<= 1200 bytes) budget in priority order:
        // 1. Header + Fighters + Domes
        // 2. Active optional events (WinnerConfig, Kill, Feed, Beam, Taunt)
        // 3. Arena Tour entries (when in ArenaTour)
        // 4. Projectiles (shed excess visual projectiles first to stay strictly <= 1200B!)
        size_t fighterBytes = static_cast<size_t>(numFighters) * sizeof(NetFighterState);
        size_t domeBytes = static_cast<size_t>(numDomes) * sizeof(NetDomeState);
        size_t usedBytes = sizeof(PktSnapshotHeader) + fighterBytes + domeBytes;

        uint8_t evFlags = 0;
        if (gs.screen == GameScreen::MatchOver && usedBytes + sizeof(NetWinnerConfig) <= SAFE_UDP_PAYLOAD) {
            evFlags |= EV_WINNER_CFG;
            usedBytes += sizeof(NetWinnerConfig);
        }
        if (hostKillSendTimer > 0.0f && hostKillSeq > 0 && usedBytes + sizeof(NetEventKill) <= SAFE_UDP_PAYLOAD) {
            evFlags |= EV_KILL;
            usedBytes += sizeof(NetEventKill);
        }
        if (hostFeedSendTimer > 0.0f && hostFeedSeq > 0 && usedBytes + sizeof(NetEventFeed) <= SAFE_UDP_PAYLOAD) {
            evFlags |= EV_FEED;
            usedBytes += sizeof(NetEventFeed);
        }
        if (hostBeamSendTimer > 0.0f && hostBeamSeq > 0 && usedBytes + sizeof(NetEventBeam) <= SAFE_UDP_PAYLOAD) {
            evFlags |= EV_BEAM;
            usedBytes += sizeof(NetEventBeam);
        }
        if (hostTauntSendTimer > 0.0f && hostTauntSeq > 0 && usedBytes + sizeof(NetEventTaunt) <= SAFE_UDP_PAYLOAD) {
            evFlags |= EV_TAUNT;
            usedBytes += sizeof(NetEventTaunt);
        }

        int packedTour = 0;
        if (numTour > 0 && usedBytes + static_cast<size_t>(numTour) * sizeof(NetTourEntry) <= SAFE_UDP_PAYLOAD) {
            packedTour = numTour;
            usedBytes += static_cast<size_t>(packedTour) * sizeof(NetTourEntry);
        }

        size_t projRoom = (SAFE_UDP_PAYLOAD > usedBytes) ? (SAFE_UDP_PAYLOAD - usedBytes) / sizeof(NetProjState) : 0;
        int packedProjs = static_cast<int>(std::min<size_t>(static_cast<size_t>(numProjs), projRoom));

        // Build active pickups 64-bit mask covering all map pickups cleanly
        uint64_t pickupMask = 0;
        size_t maxPick = std::min<size_t>(gs.map.pickups.size(), 64);
        for (size_t i = 0; i < maxPick; ++i) {
            if (gs.map.pickups[i].active) {
                pickupMask |= (1ULL << i);
            }
        }

        // Assemble shared V6 snapshot header
        PktSnapshotHeader hdr{};
        fillMagic(hdr.magic);
        hdr.msgType = PKT_SNAPSHOT;
        hdr.snapSeq = snapSeq;
        hdr.hostTime = static_cast<uint32_t>(static_cast<uint64_t>(hostClock * 10000.0 + 0.5));
        hdr.matchTime = gs.matchTime;
        hdr.mapId = static_cast<uint8_t>(gs.selectedMap);
        // The host opening its own menu must not pause or confuse the other players
        bool hostInMenu = gs.screen == GameScreen::Paused ||
                          (gs.screen == GameScreen::Options && gs.optionsReturnScreen == GameScreen::Paused);
        hdr.screen = static_cast<uint8_t>(hostInMenu ? GameScreen::Playing : gs.screen);
        hdr.introTimerCs = packU16Scale(gs.introTimer, 100.0f);
        hdr.battleMode = static_cast<uint8_t>(gs.battleMode);
        hdr.mutatorMode = static_cast<uint8_t>(gs.mutatorMode);
        hdr.activeMutator = static_cast<uint8_t>(gs.activeMutator);
        hdr.mutatorTimerCs = packU16Scale(gs.mutatorTimer, 100.0f);
        hdr.fragLimit = static_cast<uint16_t>(std::clamp(gs.fragLimit, 1, 999));
        hdr.matchOpts = packMatchOpts(gs);
        hdr.timeLimitMin = static_cast<uint8_t>(std::clamp(gs.timeLimitMin, 0, 255));
        hdr.voteNum = gs.voteActive ? static_cast<uint8_t>(gs.voteNum) : 0;
        for (int vi = 0; vi < 3; ++vi) {
            hdr.voteMaps[vi] = static_cast<uint8_t>(gs.voteMaps[vi]);
            hdr.voteCounts[vi] = static_cast<uint8_t>(std::clamp(gs.voteCounts[vi], 0, 255));
        }
        hdr.voteTimerS = static_cast<uint8_t>(std::clamp(static_cast<int>(std::ceil(gs.voteTimer)), 0, 255));
        hdr.ctfCaptureLimit = static_cast<uint8_t>(std::clamp(gs.ctfCaptureLimit, 1, 99));
        hdr.teamScore[0] = static_cast<uint8_t>(std::clamp(gs.teamScore[0], 0, 255));
        hdr.teamScore[1] = static_cast<uint8_t>(std::clamp(gs.teamScore[1], 0, 255));
        for (int fi = 0; fi < 2; ++fi) {
            hdr.flags[fi].posQ[0] = packCoord64(gs.flags[fi].pos.x);
            hdr.flags[fi].posQ[1] = packCoord64(gs.flags[fi].pos.y);
            hdr.flags[fi].posQ[2] = packCoord64(gs.flags[fi].pos.z);
            hdr.flags[fi].carrierId = static_cast<int8_t>(gs.flags[fi].carrierId);
            hdr.flags[fi].atHome = gs.flags[fi].atHome ? 1 : 0;
            hdr.flags[fi].dropReturnTimerCs = packU16Scale(gs.flags[fi].dropReturnTimer, 100.0f);
        }
        hdr.musicIntensity = packColor(gs.musicIntensity);
        hdr.playerWon = gs.playerWon ? 1 : 0;
        hdr.winnerFighterId = static_cast<int8_t>(std::clamp(gs.winnerFighterId, -1, 127));
        copyStrFixed(hdr.winnerName, sizeof(hdr.winnerName), gs.winnerName);
        hdr.numFighters = static_cast<uint8_t>(numFighters);
        hdr.numProjectiles = static_cast<uint8_t>(packedProjs);
        hdr.numDomes = static_cast<uint8_t>(numDomes);
        hdr.numTour = static_cast<uint8_t>(packedTour);
        hdr.tourRound = static_cast<uint8_t>(std::clamp(gs.tourRound, 0, 255));
        hdr.tourFinished = gs.tourFinished ? 1 : 0;
        hdr.eventFlags = evFlags;
        hdr.activePickupsMask = pickupMask;

        // Write shared variable payload after header (strictly <= SAFE_UDP_PAYLOAD = 1200 bytes)
        uint8_t pktBuf[SAFE_UDP_PAYLOAD + 16];
        size_t offset = sizeof(PktSnapshotHeader);
        if (fighterBytes > 0) {
            std::memcpy(pktBuf + offset, fighterBuf.data(), fighterBytes);
            offset += fighterBytes;
        }
        if (packedProjs > 0) {
            size_t bytes = static_cast<size_t>(packedProjs) * sizeof(NetProjState);
            std::memcpy(pktBuf + offset, projBuf.data(), bytes);
            offset += bytes;
        }
        if (domeBytes > 0) {
            std::memcpy(pktBuf + offset, domeBuf.data(), domeBytes);
            offset += domeBytes;
        }
        if (packedTour > 0) {
            size_t bytes = static_cast<size_t>(packedTour) * sizeof(NetTourEntry);
            std::memcpy(pktBuf + offset, tourBuf.data(), bytes);
            offset += bytes;
        }
        if (evFlags & EV_FEED) {
            std::memcpy(pktBuf + offset, &evFeed, sizeof(evFeed));
            offset += sizeof(evFeed);
        }
        if (evFlags & EV_BEAM) {
            std::memcpy(pktBuf + offset, &evBeam, sizeof(evBeam));
            offset += sizeof(evBeam);
        }
        if (evFlags & EV_KILL) {
            std::memcpy(pktBuf + offset, &evKill, sizeof(evKill));
            offset += sizeof(evKill);
        }
        if (evFlags & EV_TAUNT) {
            std::memcpy(pktBuf + offset, &evTaunt, sizeof(evTaunt));
            offset += sizeof(evTaunt);
        }
        if (evFlags & EV_WINNER_CFG) {
            std::memcpy(pktBuf + offset, &evWin, sizeof(evWin));
            offset += sizeof(evWin);
        }

        ++snapTick;
        // Customize per-client input ACK, RTT echo & combat counters and send
        for (const auto& peer : clients) {
            // LAN and VPN (Radmin etc.) peers get full 60 Hz snapshots; other internet peers get 30 Hz
            if (!isNearbyPeer(peer.addr) && (snapTick & 1u)) continue;
            hdr.lastAckInputSeq = peer.lastInputSeq;
            hdr.echoClientTimeMs = peer.lastClientTimeMs;
            const Fighter* pf = gs.getFighterById(peer.fighterId);
            hdr.recipientDamageDealt = pf ? static_cast<uint32_t>(std::max(0, pf->damageDealt)) : 0u;
            hdr.recipientHeadshots = pf ? static_cast<uint16_t>(std::clamp(pf->headshots, 0, 65535)) : 0u;
            std::memcpy(pktBuf, &hdr, sizeof(PktSnapshotHeader));
            udpSendTo(gameSock, pktBuf, offset, peer.addr);
        }
    }

    void broadcastLanBeacon(const GameState& gs) {
        PktLanBeacon beacon{};
        fillMagic(beacon.magic);
        beacon.msgType = PKT_LAN_BEACON;
        copyStrFixed(beacon.version, sizeof(beacon.version), NET_PROTOCOL_VERSION);
        copyStrFixed(beacon.serverName, sizeof(beacon.serverName), serverName);
        beacon.gamePort = hostPort;
        beacon.mapId = static_cast<uint8_t>(gs.selectedMap);
        int totalHumans = 1 + static_cast<int>(clients.size());
        beacon.playerCount = static_cast<uint8_t>(std::clamp(totalHumans, 1, MAX_NET_FIGHTERS));
        beacon.maxPlayers = static_cast<uint8_t>(std::clamp(gs.maxPlayers, 1, MAX_NET_FIGHTERS));
        beacon.locked = gs.matchPassword.empty() ? 0 : 1;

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
        (void)any;
        // Loopback so a second window on this same PC can also see the server.
        sendFrom(0x7F000001u, 0x7F000001u);
    }

    // Career progress of a joined player. The host only knows its own profile, so each client adds up its
    // match from what the snapshots say and records it when the results screen appears.
    struct MatchTally {
        bool active = false; // we actually played in this match
        int streak = 0, bestStreak = 0;
        int medals = 0, captures = 0;
        int bonusXp = 0;     // medals and captures
    } tally;

    void tallyKill(GameState& gs, const std::string& victim, const std::string& weapon, MedalType medal) {
        if (medal == MedalType::FlagCapture) {
            ++tally.captures;
            ++tally.medals;
            tally.bonusXp += 250;
            return;
        }
        if (victim == "ENEMY") return; // what older hosts send for a flag capture
        for (int w = 0; w < WEAPON_COUNT; ++w) {
            if (weapon == WEAPON_TABLE[w].shortName) ++gs.profileStats.weaponKills[w];
        }
        tally.bestStreak = std::max(tally.bestStreak, ++tally.streak);
        if (medal != MedalType::None) ++tally.medals;
        if (medal == MedalType::DoubleKill || medal == MedalType::SlideKill) tally.bonusXp += 75;
        if (medal == MedalType::TripleKill || medal == MedalType::Unstoppable) tally.bonusXp += 125;
    }

    void finishClientMatch(GameState& gs) {
        Fighter& lp = gs.player;
        const int kills = std::clamp(lp.frags - 2 * tally.captures, 0, 500); // a capture also counts as 2 frags
        int winXp = 0;
        if (gs.playerWon) winXp = gs.battleMode != BattleMode::ArenaTour ? 300 : gs.tourFinished ? 500 : 100;
        lp.xpEarnedMatch = kills * 100 + tally.bonusXp + winXp;
        lp.flagCaptures = tally.captures;
        lp.medalsEarned = tally.medals;
        lp.killStreak = tally.bestStreak;
        gs.profileStats.totalHeadshots += prevLocalHeadshots;
        recordMatchResult(gs, gs.playerWon);
        lp.killStreak = 0;
        tally = MatchTally{};

        const std::string xp = " (+" + std::to_string(lp.xpEarnedMatch) + " XP)";
        if (gs.playerWon) gs.setBanner("VICTORY!" + xp, {0.25f, 1.0f, 0.55f}, 6.0f);
        else gs.setBanner("DEFEATED BY " + gs.winnerName + xp, {1.0f, 0.42f, 0.25f}, 6.0f);
        gs.pushSound(gs.playerWon ? SoundId::AnnounceVictory : SoundId::AnnounceDefeat);
    }

    bool applySnapshotOnClient(GameState& gs, const uint8_t* data, int len, double arrival) {
        if (len < static_cast<int>(sizeof(PktSnapshotHeader))) return false;

        PktSnapshotHeader hdr{};
        std::memcpy(&hdr, data, sizeof(hdr));

        if (hdr.numFighters > MAX_NET_FIGHTERS ||
            hdr.numProjectiles > MAX_NET_PROJECTILES ||
            hdr.numDomes > MAX_NET_DOMES ||
            hdr.numTour > 8) {
            return false;
        }

        size_t expectedSize = sizeof(PktSnapshotHeader) +
                              static_cast<size_t>(hdr.numFighters) * sizeof(NetFighterState) +
                              static_cast<size_t>(hdr.numProjectiles) * sizeof(NetProjState) +
                              static_cast<size_t>(hdr.numDomes) * sizeof(NetDomeState) +
                              static_cast<size_t>(hdr.numTour) * sizeof(NetTourEntry);
        if (hdr.eventFlags & EV_FEED)       expectedSize += sizeof(NetEventFeed);
        if (hdr.eventFlags & EV_BEAM)       expectedSize += sizeof(NetEventBeam);
        if (hdr.eventFlags & EV_KILL)       expectedSize += sizeof(NetEventKill);
        if (hdr.eventFlags & EV_TAUNT)      expectedSize += sizeof(NetEventTaunt);
        if (hdr.eventFlags & EV_WINNER_CFG) expectedSize += sizeof(NetWinnerConfig);
        if (static_cast<size_t>(len) < expectedSize) return false;

        // The only raw floats on the wire: anything not finite would spread through prediction and rendering
        if (!std::isfinite(hdr.matchTime)) return false;
        for (int i = 0; i < hdr.numFighters; ++i) {
            NetFighterState nf{};
            std::memcpy(&nf, data + sizeof(PktSnapshotHeader) + static_cast<size_t>(i) * sizeof(nf), sizeof(nf));
            for (int k = 0; k < 3; ++k) {
                if (!(std::fabs(nf.pos[k]) < 1e4f) || !(std::fabs(nf.vel[k]) < 1e4f)) return false;
            }
        }

        // Ignore out-of-order / duplicate snapshots
        if (hasReceivedSnap && static_cast<int32_t>(hdr.snapSeq - lastSnapSeq) <= 0) {
            return false;
        }
        hasReceivedSnap = true;
        lastSnapSeq = hdr.snapSeq;
        lastServerRecvTime = monotonicSeconds();
        const double hostT = static_cast<double>(hdr.hostTime) / 10000.0;
        noteSnapshotTime(hostT, arrival);

        // Fallback RTT from snapshot echo only until direct PKT_PING/PKT_PONG responds
        if (!hasDirectPong && hdr.echoClientTimeMs != 0) {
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
            tracks.clear();
        }

        gs.matchTime = hdr.matchTime;
        gs.introTimer = static_cast<float>(hdr.introTimerCs) / 100.0f;
        gs.battleMode = static_cast<BattleMode>(std::clamp<int>(hdr.battleMode, 0, static_cast<int>(BattleMode::COUNT) - 1));
        gs.mutatorMode = static_cast<MutatorMode>(std::clamp<int>(hdr.mutatorMode, 0, static_cast<int>(MutatorMode::COUNT) - 1));
        gs.activeMutator = static_cast<MutatorType>(std::clamp<int>(hdr.activeMutator, 0, 3));
        gs.mutatorTimer = static_cast<float>(hdr.mutatorTimerCs) / 100.0f;
        gs.fragLimit = std::max<int>(1, hdr.fragLimit);
        unpackMatchOpts(gs, hdr.matchOpts, hdr.timeLimitMin);
        {
            bool wasVoting = gs.voteActive;
            gs.voteActive = hdr.voteNum > 0;
            gs.voteNum = std::clamp<int>(hdr.voteNum, 0, 3);
            for (int vi = 0; vi < 3; ++vi) {
                gs.voteMaps[vi] = std::clamp<int>(hdr.voteMaps[vi], 0, static_cast<int>(MapId::COUNT) - 1);
                gs.voteCounts[vi] = hdr.voteCounts[vi];
            }
            gs.voteTimer = static_cast<float>(hdr.voteTimerS);
            if (!gs.voteActive || !wasVoting) {
                if (!wasVoting && gs.voteActive) gs.myVote = -1;   // a new vote started
                if (!gs.voteActive) gs.myVote = -1;
            }
        }
        gs.ctfCaptureLimit = std::max<int>(1, static_cast<int>(hdr.ctfCaptureLimit));
        gs.musicIntensity = unpackColor(hdr.musicIntensity);
        gs.winnerFighterId = static_cast<int>(hdr.winnerFighterId);
        gs.winnerName = readStrFixed(hdr.winnerName, sizeof(hdr.winnerName));
        gs.tourRound = hdr.tourRound;
        gs.tourFinished = hdr.tourFinished != 0;

        // Sync CTF/Team scores & Flag states with client-side announcer cues
        bool anyCaptureThisSnap = false;
        for (int fi = 0; fi < 2; ++fi) {
            int newScore = static_cast<int>(hdr.teamScore[fi]);
            if (hasAppliedLocal && isCtfMode(gs.battleMode) && newScore > prevTeamScore[fi]) {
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
            gs.flags[fi].pos = {
                unpackCoord64(hdr.flags[fi].posQ[0]),
                unpackCoord64(hdr.flags[fi].posQ[1]),
                unpackCoord64(hdr.flags[fi].posQ[2])
            };
            int newCarrier = static_cast<int>(hdr.flags[fi].carrierId);
            bool newAtHome = (hdr.flags[fi].atHome != 0);
            gs.flags[fi].carrierId = newCarrier;
            gs.flags[fi].atHome = newAtHome;
            gs.flags[fi].dropReturnTimer = static_cast<float>(hdr.flags[fi].dropReturnTimerCs) / 100.0f;

            if (hasAppliedLocal && isCtfMode(gs.battleMode) && !anyCaptureThisSnap) {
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
        serverPlaying = (srvScreen == GameScreen::Playing);
        if (srvScreen == GameScreen::Lobby) {
            if (gs.screen == GameScreen::Servers || gs.screen == GameScreen::Lobby ||
                gs.screen == GameScreen::Title || gs.screen == GameScreen::MatchOver ||
                gs.screen == GameScreen::Playing || gs.screen == GameScreen::IntroCinematic) {
                gs.screen = GameScreen::Lobby;
            }
        } else if (srvScreen == GameScreen::MatchOver) {
            gs.screen = GameScreen::MatchOver;
        } else if (srvScreen == GameScreen::IntroCinematic || srvScreen == GameScreen::Playing) {
            // A joined player may sit in the menu (or its Options page) while the match goes on
            bool inMenu = gs.screen == GameScreen::Paused ||
                          (gs.screen == GameScreen::Options && gs.optionsReturnScreen == GameScreen::Paused);
            if (!inMenu || srvScreen == GameScreen::IntroCinematic) {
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

        // Look up what we predicted for the step the host just confirmed, then drop confirmed steps
        for (size_t ri = 0; ri < pendingInputs.size(); ++ri) {
            const PendingInput& pi = pendingInputs.at(ri);
            if (pi.seq == hdr.lastAckInputSeq) {
                ackedSeq = pi.seq;
                ackedState = pi.after;
                hasAckedState = pi.predicted;
                break;
            }
        }
        if (ackedSeq != hdr.lastAckInputSeq) hasAckedState = false;
        pendingInputs.dropUpTo(hdr.lastAckInputSeq);

        // Parse fighters
        size_t offset = sizeof(PktSnapshotHeader);
        std::vector<Fighter> updatedBots;
        updatedBots.reserve(hdr.numFighters);

        auto copyCommonFighterFields = [](Fighter& dst, const NetFighterState& nf) {
            dst.id = nf.id;
            dst.alive = (nf.flags & FFLAG_ALIVE) != 0;
            dst.isBot = (nf.flags & FFLAG_IS_BOT) != 0;
            dst.isRemoteHuman = (nf.flags & FFLAG_IS_REMOTE) != 0;
            dst.onGround = (nf.flags & FFLAG_ON_GROUND) != 0;
            dst.isSliding = (nf.flags & FFLAG_IS_SLIDING) != 0;
            dst.lightningActive = (nf.flags & FFLAG_LIGHTNING) != 0;
            dst.isSpectator = (nf.flags & FFLAG_IS_SPECTATOR) != 0;
            dst.isWallRiding = (nf.flags & FFLAG_IS_WALL_RIDING) != 0;
            dst.grappleActive = (nf.flags & FFLAG_GRAPPLE_ACTIVE) != 0;
            dst.isSlamming = (nf.flags & FFLAG_IS_SLAMMING) != 0;
            dst.spawnProtect = (nf.flags & FFLAG_SPAWN_PROTECT) ? 1.0f : 0.0f;

            dst.team = std::clamp<int>(nf.teamAndMeta & 0x03u, 0, 2);
            dst.archetype = static_cast<BotArchetype>(std::clamp<int>((nf.teamAndMeta >> 2) & 0x07u, 0, 4));
            dst.livesLeft = static_cast<int>((nf.teamAndMeta >> 5) & 0x07u);

            dst.name = readStrFixed(nf.name, sizeof(nf.name));
            dst.custom.callsign = dst.name;
            dst.custom.chassisStyle = std::clamp<int>(nf.styleA & 0x0Fu, 0, CHASSIS_COUNT - 1);
            dst.custom.visorStyle = std::clamp<int>((nf.styleA >> 4) & 0x0Fu, 0, VISOR_COUNT - 1);
            dst.custom.armorColorIdx = std::clamp<int>(nf.armorColorIdx, 0, PALETTE_COUNT - 1);
            dst.custom.visorColorIdx = std::clamp<int>(nf.visorColorIdx, 0, PALETTE_COUNT - 1);
            dst.custom.auraStyle = std::clamp<int>(nf.styleB & 0x0Fu, 0, AURA_COUNT - 1);
            dst.custom.badgeId = std::clamp<int>((nf.styleB >> 4) & 0x0Fu, 0, BADGE_COUNT - 1);
            dst.custom.killEffect = std::clamp<int>(nf.styleC & 0x0Fu, 0, KILL_FX_COUNT - 1);
            dst.custom.victoryPose = std::clamp<int>((nf.styleC >> 4) & 0x0Fu, 0, VICTORY_POSE_COUNT - 1);
            unpackWeaponSkins(nf.weaponSkins, dst.custom.weaponSkins);
            dst.accentColor = dst.custom.armorColor();

            dst.vel = {nf.vel[0], nf.vel[1], nf.vel[2]};
            dst.eyeHeightCurrent = static_cast<float>(nf.eyeHeightQ) / 100.0f;
            dst.slideTimer = static_cast<float>(nf.slideTimerCs) / 100.0f;
            dst.wallRideTimer = static_cast<float>(nf.wallRideTimerCs) / 100.0f;
            dst.grappleTimer = static_cast<float>(nf.grappleTimerCs) / 100.0f;
            dst.health = nf.health;
            dst.armor = nf.armor;
            dst.shieldHP = nf.shieldHP;
            dst.frags = nf.frags;
            dst.deaths = nf.deaths;

            dst.weapon = static_cast<WeaponType>(std::clamp<int>(nf.weaponAndTier & 0x0Fu, 0, WEAPON_COUNT - 1));
            dst.gunGameTier = std::clamp<int>((nf.weaponAndTier >> 4) & 0x0Fu, 0, WEAPON_COUNT - 1);
            for (int w = 0; w < WEAPON_COUNT; ++w) {
                dst.hasWeapon[w] = ((nf.hasWeaponMask >> w) & 1u) != 0;
                dst.ammo[w] = static_cast<int>(nf.ammo[w]);
            }
            dst.blinkCooldown = static_cast<float>(nf.blinkCooldownQ) / 50.0f;
            dst.heldActive = static_cast<ActiveAbilityType>(std::clamp<int>(
                nf.heldActiveAndCharges & 0x0Fu, 0, static_cast<int>(ActiveAbilityType::COUNT) - 1));
            dst.activeCharges = static_cast<int>((nf.heldActiveAndCharges >> 4) & 0x0Fu);
            dst.quadTimer = static_cast<float>(nf.quadTimerDs) / 10.0f;
            dst.pingMs = static_cast<int>(nf.pingMs);
            dst.lightningEnd = {
                unpackCoord64(nf.lightningEndQ[0]),
                unpackCoord64(nf.lightningEndQ[1]),
                unpackCoord64(nf.lightningEndQ[2])
            };
            dst.grapplePoint = {
                unpackCoord64(nf.grapplePointQ[0]),
                unpackCoord64(nf.grapplePointQ[1]),
                unpackCoord64(nf.grapplePointQ[2])
            };
        };

        for (int i = 0; i < hdr.numFighters; ++i) {
            NetFighterState nf{};
            std::memcpy(&nf, data + offset, sizeof(nf));
            offset += sizeof(nf);

            Vec3 srvPos = {nf.pos[0], nf.pos[1], nf.pos[2]};
            float srvYaw = unpackYaw(nf.yawQ);
            float srvPitch = unpackPitch(nf.pitchQ);
            bool nowAlive = (nf.flags & FFLAG_ALIVE) != 0;
            bool nowHitFlash = (nf.flags & FFLAG_HIT_FLASH) != 0;
            bool nowMuzzle = (nf.flags & FFLAG_MUZZLE_FLASH) != 0;
            bool srvSliding = (nf.flags & FFLAG_IS_SLIDING) != 0;

            if (nf.id == gs.localPlayerId) {
                Fighter& lp = gs.player;
                bool respawned = (!prevLocalAlive && nowAlive);

                const MoveState predicted = MoveState::from(lp);
                const Vec3 drawnPos = lp.pos + predSmoothOffset;
                const float savedYaw = lp.yaw;
                const float savedPitch = lp.pitch;
                const WeaponType localWeapon = lp.weapon;

                // Apply authoritative Host state
                copyCommonFighterFields(lp, nf);
                lp.pos = srvPos;
                lp.isBot = false;
                lp.isRemoteHuman = false;
                lp.pingMs = pingMs;
                prevLocalSpectator = lp.isSpectator;

                // Keep a locally predicted weapon until the host has processed that key press
                if (weaponPredicted) {
                    if (static_cast<int32_t>(hdr.lastAckInputSeq - weaponPredictSeq) >= 0 || !nowAlive) {
                        weaponPredicted = false;
                    } else if (lp.hasWeapon[static_cast<int>(localWeapon)]) {
                        lp.weapon = localWeapon;
                    }
                }

                bool fresh = !hasAppliedLocal || respawned || mapChanged;
                if (!nowAlive || lp.isSpectator || !serverPlaying) {
                    predSmoothOffset = {0.0f, 0.0f, 0.0f};
                    predPrevTickPos = lp.pos;
                    hasAckedState = false;
                    gs.clientPredErr = 0.0f;
                    if (fresh) {
                        lp.yaw = srvYaw;
                        lp.pitch = srvPitch;
                    }
                } else {
                    const MoveState server = MoveState::from(lp);
                    bool agrees = !fresh && hasAckedState &&
                                  length(server.pos - ackedState.pos) < 0.01f &&
                                  length(server.vel - ackedState.vel) < 0.05f &&
                                  server.onGround == ackedState.onGround &&
                                  server.isSliding == ackedState.isSliding &&
                                  server.isWallRiding == ackedState.isWallRiding &&
                                  server.grappleActive == ackedState.grappleActive &&
                                  server.isSlamming == ackedState.isSlamming;
                    if (agrees) {
                        // Prediction was right: keep it untouched
                        predicted.applyTo(lp);
                        gs.clientPredErr = 0.0f;
                    } else {
                        // Something we could not foresee (knockback, bumping a player): rewind to the
                        // confirmed step, adopt the host's result and replay the steps still in flight.
                        if (!fresh && hasAckedState) {
                            bool keepSlide = server.isSliding && ackedState.isSliding;
                            MoveState base = ackedState;
                            base.pos = server.pos;
                            base.vel = server.vel;
                            base.onGround = server.onGround;
                            base.isSliding = server.isSliding;
                            if (!keepSlide) base.slideTimer = server.slideTimer;
                            base.isWallRiding = server.isWallRiding;
                            base.wallRideTimer = server.wallRideTimer;
                            base.grappleActive = server.grappleActive;
                            base.grapplePoint = server.grapplePoint;
                            base.grappleTimer = server.grappleTimer;
                            base.isSlamming = server.isSlamming;
                            base.blinkCooldown = server.blinkCooldown;
                            base.applyTo(lp);
                        } else if (lp.onGround) {
                            lp.wallKicksLeft = 2;
                        }
                        ackedState = MoveState::from(lp);
                        ackedSeq = hdr.lastAckInputSeq;
                        hasAckedState = true;

                        predPrevTickPos = lp.pos;
                        const float bob = lp.bobPhase, walk = lp.animWalkPhase, dip = lp.landDip;
                        for (size_t ri = 0; ri < pendingInputs.size(); ++ri) {
                            PendingInput& pi = pendingInputs.at(ri);
                            predPrevTickPos = lp.pos;
                            predictStep(gs, lp, pi);
                            pi.after = MoveState::from(lp);
                            pi.predicted = true;
                        }
                        lp.bobPhase = bob;
                        lp.animWalkPhase = walk;
                        lp.landDip = dip;

                        if (fresh) {
                            lp.yaw = srvYaw;
                            lp.pitch = srvPitch;
                            predSmoothOffset = {0.0f, 0.0f, 0.0f};
                            gs.clientPredErr = 0.0f;
                        } else {
                            // Fade the correction in over a few frames; snap only on real teleports
                            gs.clientPredErr = length(lp.pos - predicted.pos);
                            Vec3 diff = drawnPos - lp.pos;
                            predSmoothOffset = (length(diff) < 2.2f) ? diff : Vec3{0.0f, 0.0f, 0.0f};
                        }
                        if (length(lp.pos - predPrevTickPos) > 1.5f) predPrevTickPos = lp.pos;
                    }
                    if (!fresh) {
                        lp.yaw = savedYaw;
                        lp.pitch = savedPitch;
                    }
                }

                if (nowHitFlash) lp.hitFlashTimer = std::max(lp.hitFlashTimer, 0.14f);

                // Trigger responsive local audio & HUD feedback from authoritative deltas
                if (hasAppliedLocal) {
                    int wIdx = static_cast<int>(lp.weapon);
                    if (lp.weapon != prevLocalWeapon) {
                        lp.weaponSwitchAnim = 1.0f;
                        gs.pushSound(SoundId::WeaponSwitch, 0.6f);
                    } else if (((lp.ammo[wIdx] < prevLocalAmmo[wIdx]) || (nowMuzzle && lp.muzzleFlashTimer <= 0.0f)) &&
                               monotonicSeconds() - lastPredictedShot > 0.25 + static_cast<double>(pingMs) / 1000.0) {
                        // (skipped when the shot was already shown the moment the trigger was pulled)
                        lp.weaponRecoil = 0.28f;
                        lp.muzzleFlashTimer = 0.06f;
                        if (lp.weapon == WeaponType::DesertEagle) lp.slideBlowback = 1.0f;
                        gs.pushSound(weaponFireSound(lp.weapon), 0.85f);
                    }

                    // Health above 100 ticks down by 1 per second; that is not a hit, so no flash or sound
                    bool overhealDecay = prevLocalHealth > 100 && lp.health == prevLocalHealth - 1 &&
                                         lp.armor >= prevLocalArmor && !nowHitFlash;
                    if (nowAlive && !overhealDecay &&
                        (lp.health < prevLocalHealth || lp.armor < prevLocalArmor)) {
                        lp.hurtFlashTimer = 0.30f;
                        gs.screenShake = std::max(gs.screenShake, 0.16f);
                        gs.pushSound(SoundId::PlayerHurt, 0.85f);
                    }
                    if (prevLocalAlive && !nowAlive) {
                        tally.streak = 0;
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
                    if (srvSliding && !prevLocalSliding && localSlideSoundCooldown <= 0.0f) {
                        gs.pushSound(SoundId::SlideStart, 0.72f);
                        localSlideSoundCooldown = 0.35f;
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
                prevLocalSliding = srvSliding;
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

                bool resetTrack = !existing || (!prevAlive && nowAlive);
                if (resetTrack) {
                    rfFighter.pos = srvPos;
                    rfFighter.yaw = srvYaw;
                    rfFighter.pitch = srvPitch;
                }
                pushTrackSample(nf.id, {hostT, srvPos, {nf.vel[0], nf.vel[1], nf.vel[2]}, srvYaw, srvPitch}, resetTrack);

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

        // Compute client-local playerWon accuracy (supports FFA, 1vBots, TDM, CTF, InstagibCTF, GunGame, LMS)
        if (isTeamMode(gs.battleMode) && (gs.player.team == 1 || gs.player.team == 2)) {
            int myScore = gs.teamScore[gs.player.team - 1];
            int enemyScore = gs.teamScore[2 - gs.player.team];
            gs.playerWon = (myScore > enemyScore);
        } else {
            gs.playerWon = (!gs.winnerName.empty() && gs.winnerName == gs.player.name);
            if (gs.battleMode == BattleMode::VsTeamBots) {
                const Fighter* winner = gs.getFighterById(gs.winnerFighterId); // humans win together
                gs.playerWon = gs.playerWon || (winner && !winner->isBot);
            }
        }
        if (serverPlaying && hasAppliedLocal && !gs.player.isSpectator) tally.active = true;
        if (srvScreen == GameScreen::Lobby || srvScreen == GameScreen::IntroCinematic) tally = MatchTally{};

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
            p.type = static_cast<WeaponType>(std::clamp<int>(np.type, 0, WEAPON_COUNT - 1));
            p.pos = {unpackCoord64(np.posQ[0]), unpackCoord64(np.posQ[1]), unpackCoord64(np.posQ[2])};
            p.vel = {unpackCoord64(np.velQ[0]), unpackCoord64(np.velQ[1]), unpackCoord64(np.velQ[2])};
            p.radius = projectileVisualRadius(p.type);
            p.boostedQuad = (np.flags & PFLAG_BOOSTED_QUAD) != 0;
            p.reflected = (np.flags & PFLAG_REFLECTED) != 0;
            // Place it where it is on the host's clock right now, not where it was when the packet left
            p.pos += p.vel * clampf(static_cast<float>(presentTime - hostT), 0.0f, 0.15f);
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
                                         isNova ? 8.5f : WEAPON_TABLE[static_cast<int>(WeaponType::Rocket)].splashRadius, 0.36f, 0.36f});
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
            d.pos = {unpackCoord64(nd.posQ[0]), unpackCoord64(nd.posQ[1]), unpackCoord64(nd.posQ[2])};
            d.radius = static_cast<float>(nd.radiusQ) / 10.0f;
            d.life = static_cast<float>(nd.lifeCs) / 100.0f;
            d.maxLife = DUR_CHRONO_DOME;
            gs.chronoDomes.push_back(d);

            if (d.ownerId != gs.localPlayerId &&
                length(gs.player.centerPos() - d.pos) <= d.radius) {
                gs.playerInsideEnemyChrono = true;
            }
        }

        // Parse Arena Tour standings (always synced when present, independent of taunts!)
        if (hdr.numTour > 0) {
            gs.tourPoints.clear();
            gs.tourRoundResult.clear();
            for (int ti = 0; ti < hdr.numTour; ++ti) {
                NetTourEntry te{};
                std::memcpy(&te, data + offset, sizeof(te));
                offset += sizeof(te);
                std::string nm = readStrFixed(te.name, sizeof(te.name));
                gs.tourPoints.push_back({nm, te.total});
                gs.tourRoundResult.push_back({nm, te.round});
            }
        }

        // Parse optional transient events in strict bit order
        if (hdr.eventFlags & EV_FEED) {
            NetEventFeed ev{};
            std::memcpy(&ev, data + offset, sizeof(ev));
            offset += sizeof(ev);
            if (ev.seq > clientLastFeedSeq) {
                clientLastFeedSeq = ev.seq;
                std::string ft = readStrFixed(ev.text, sizeof(ev.text));
                if (!ft.empty()) {
                    Vec3 fc = {unpackColor(ev.color[0]), unpackColor(ev.color[1]), unpackColor(ev.color[2])};
                    gs.pushFeed(ft, fc);
                }
            }
        }

        if (hdr.eventFlags & EV_BEAM) {
            NetEventBeam ev{};
            std::memcpy(&ev, data + offset, sizeof(ev));
            offset += sizeof(ev);
            if (ev.seq > clientLastBeamSeq) {
                clientLastBeamSeq = ev.seq;
                RailBeam rb{};
                rb.start = {unpackCoord64(ev.startQ[0]), unpackCoord64(ev.startQ[1]), unpackCoord64(ev.startQ[2])};
                rb.end = {unpackCoord64(ev.endQ[0]), unpackCoord64(ev.endQ[1]), unpackCoord64(ev.endQ[2])};
                rb.color = {unpackColor(ev.color[0]), unpackColor(ev.color[1]), unpackColor(ev.color[2])};
                rb.life = 0.85f;
                rb.maxLife = 0.85f;
                gs.railBeams.push_back(rb);
            }
        }

        if (hdr.eventFlags & EV_KILL) {
            NetEventKill ev{};
            std::memcpy(&ev, data + offset, sizeof(ev));
            offset += sizeof(ev);
            if (ev.seq > clientLastKillSeq) {
                clientLastKillSeq = ev.seq;
                if (ev.killerId == gs.localPlayerId) {
                    std::string victim = readStrFixed(ev.victim, sizeof(ev.victim));
                    std::string wep = readStrFixed(ev.weapon, sizeof(ev.weapon));
                    std::string mLabel = readStrFixed(ev.medalLabel, sizeof(ev.medalLabel));
                    Vec3 mCol = {unpackColor(ev.medalColor[0]), unpackColor(ev.medalColor[1]), unpackColor(ev.medalColor[2])};
                    MedalType mType = static_cast<MedalType>(std::clamp<int>(ev.medalType, 0, static_cast<int>(MedalType::Comeback)));
                    gs.triggerKillPopup(victim, wep, mType, mLabel, mCol, static_cast<int>(ev.frags));
                    tallyKill(gs, victim, wep, mType);
                    gs.pushSound(SoundId::KillConfirmPopup, 0.88f);
                }
            }
        }

        if (hdr.eventFlags & EV_TAUNT) {
            NetEventTaunt ev{};
            std::memcpy(&ev, data + offset, sizeof(ev));
            offset += sizeof(ev);
            if (ev.seq > clientLastTauntSeq) {
                clientLastTauntSeq = ev.seq;
                std::string tText = readStrFixed(ev.text, sizeof(ev.text));
                Fighter* tf = gs.getFighterById(static_cast<int>(ev.fighterId));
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
        }

        if (hdr.eventFlags & EV_WINNER_CFG) {
            NetWinnerConfig wc{};
            std::memcpy(&wc, data + offset, sizeof(wc));
            offset += sizeof(wc);
            gs.winnerConfig.callsign = readStrFixed(wc.callsign, sizeof(wc.callsign));
            if (gs.winnerConfig.callsign.empty()) gs.winnerConfig.callsign = gs.winnerName;
            gs.winnerConfig.chassisStyle = std::clamp<int>(wc.chassisStyle, 0, CHASSIS_COUNT - 1);
            gs.winnerConfig.visorStyle = std::clamp<int>(wc.visorStyle, 0, VISOR_COUNT - 1);
            gs.winnerConfig.armorColorIdx = std::clamp<int>(wc.armorColorIdx, 0, PALETTE_COUNT - 1);
            gs.winnerConfig.visorColorIdx = std::clamp<int>(wc.visorColorIdx, 0, PALETTE_COUNT - 1);
            gs.winnerConfig.auraStyle = std::clamp<int>(wc.auraStyle, 0, AURA_COUNT - 1);
            gs.winnerConfig.killEffect = std::clamp<int>(wc.killEffect, 0, KILL_FX_COUNT - 1);
            gs.winnerConfig.victoryPose = std::clamp<int>(wc.victoryPose, 0, VICTORY_POSE_COUNT - 1);
            gs.winnerConfig.badgeId = std::clamp<int>(wc.badgeId, 0, BADGE_COUNT - 1);
            unpackWeaponSkins(wc.weaponSkins, gs.winnerConfig.weaponSkins);
        }

        if (srvScreen == GameScreen::MatchOver && tally.active) finishClientMatch(gs);

        return mapChanged;
    }

    bool canPredict(const GameState& gs) const {
        return hasAppliedLocal && serverPlaying && gs.player.alive && !gs.player.isSpectator &&
               !gs.map.brushes.empty();
    }

    void clientTick(GameState& gs) {
        Fighter& lp = gs.player;
        PlayerInput& in = clientAccumInput;
        bool canAct = (gs.screen == GameScreen::Playing && !lp.isSpectator);

        NetCmd cmd{};
        uint16_t btns = 0;
        if (canAct) {
            cmd.forwardQ = static_cast<int8_t>(std::lround(clampf(in.moveForward, -1.0f, 1.0f) * 100.0f));
            cmd.rightQ = static_cast<int8_t>(std::lround(clampf(in.moveRight, -1.0f, 1.0f) * 100.0f));
            if (in.jumpHeld)       btns |= BTN_JUMP_HELD;
            if (in.jumpPressed)    btns |= BTN_JUMP_PRESSED;
            if (in.crouchHeld)     btns |= BTN_CROUCH_HELD;
            if (in.crouchPressed)  btns |= BTN_CROUCH_PRESSED;
            if (in.fireHeld)       btns |= BTN_FIRE_HELD;
            if (in.firePressed)    btns |= BTN_FIRE_PRESSED;
            if (in.blinkPressed)   btns |= BTN_BLINK_PRESSED;
            if (in.activePressed)  btns |= BTN_ACTIVE_PRESSED;
            if (in.quickSwap)      btns |= BTN_QUICK_SWAP;
            if (in.zoomHeld)       btns |= BTN_ZOOM_HELD;
            if (in.tauntPressed)   btns |= BTN_TAUNT_PRESSED;
            if (in.meleePressed)   btns |= BTN_MELEE_PRESSED;
            if (in.inspectPressed) btns |= BTN_INSPECT_PRESSED;
            cmd.weaponSelect = static_cast<int8_t>(in.weaponSelect);
            cmd.weaponWheel = static_cast<int8_t>(in.weaponWheel);
        } else {
            cmd.weaponSelect = -1;
        }
        if (pendingSpectateToggle) {
            btns |= BTN_TOGGLE_SPECTATE;
            pendingSpectateToggle = false;
        }
        cmd.buttons = btns;
        cmd.yawQ = packYaw(lp.yaw);
        cmd.pitchQ = packPitch(lp.pitch);

        // Key presses belong to exactly one step
        in.jumpPressed = in.crouchPressed = in.firePressed = in.blinkPressed = in.activePressed = false;
        in.quickSwap = in.tauntPressed = in.meleePressed = in.inspectPressed = false;
        in.weaponSelect = -1;
        in.weaponWheel = 0;

        PendingInput pi;
        pi.seq = ++inputSeq;
        pi.dt = gs.playerInsideEnemyChrono ? (FIXED_SIM_DT * 0.55f) : FIXED_SIM_DT;
        if (gs.finalSlowmo > 0.0f) pi.dt *= FINAL_SLOWMO_SPEED;   // the host slows everyone after the winning kill
        pi.cmd = cmd;
        if (canPredict(gs)) {
            const float aimYaw = lp.yaw, aimPitch = lp.pitch;
            const bool wasSliding = lp.isSliding;
            const float blinkBefore = lp.blinkCooldown;
            predPrevTickPos = lp.pos;

            PlayerInput step;
            float qYaw = 0.0f, qPitch = 0.0f;
            decodeCmd(cmd, step, qYaw, qPitch);
            predictStep(gs, lp, pi);
            // Keep the unrounded aim, unless the step itself turned us (teleporter exit)
            if (std::fabs(wrapAngle(lp.yaw - qYaw)) < 1e-4f) lp.yaw = aimYaw;
            lp.pitch = aimPitch;
            if (length(lp.pos - predPrevTickPos) > 1.5f) predPrevTickPos = lp.pos;

            if (!wasSliding && lp.isSliding && localSlideSoundCooldown <= 0.0f) {
                gs.pushSound(SoundId::SlideStart, 0.72f);
                localSlideSoundCooldown = 0.35f;
            }
            if (lp.blinkCooldown > blinkBefore + 1.0f) gs.pushSound(SoundId::PhaseBlink, 0.85f);
            predictCombatFeedback(gs, lp, step, pi.seq);
            pi.after = MoveState::from(lp);
            pi.predicted = true;
        }
        pendingInputs.push(pi);
    }

    // Weapon switch, muzzle flash, recoil and gun sound react to the trigger instantly.
    // Ammo, hits and damage still come only from the host.
    void predictCombatFeedback(GameState& gs, Fighter& lp, const PlayerInput& in, uint32_t seq) {
        predFireCooldown = std::max(0.0f, predFireCooldown - FIXED_SIM_DT);
        WeaponType before = lp.weapon;
        predictWeaponSwitch(gs, lp, in);
        if (lp.weapon != before) {
            weaponPredicted = true;
            weaponPredictSeq = seq;
            prevLocalWeapon = lp.weapon;
            prevLocalAmmo = lp.ammo;
            predFireCooldown = std::max(predFireCooldown, 0.14f);
        }
        if (!(in.fireHeld || in.firePressed) || predFireCooldown > 0.0f || lp.weapon == WeaponType::Lightning) return;
        const int w = static_cast<int>(lp.weapon);
        const WeaponStats& ws = WEAPON_TABLE[w];
        if (!lp.hasWeapon[w] || lp.ammo[w] < ws.ammoPerShot) return;
        predFireCooldown = ws.fireInterval / (computeSpeedMult(gs) > 1.05f ? 1.32f : 1.0f);
        if (isMeleeWeapon(lp.weapon)) {
            lp.meleeAnim = 1.0f;
            return;
        }
        lp.weaponRecoil = 0.28f;
        lp.muzzleFlashTimer = 0.06f;
        if (lp.weapon == WeaponType::DesertEagle) lp.slideBlowback = 1.0f;
        gs.pushSound(weaponFireSound(lp.weapon), 0.85f);
        lastPredictedShot = monotonicSeconds();
    }

    // Sends every step the host has not confirmed yet, so a lost packet costs nothing.
    void sendInputPacket() {
        uint8_t out[sizeof(PktInput) + MAX_CMDS_PER_PACKET * sizeof(NetCmd)];
        size_t total = pendingInputs.size();
        size_t count = std::min<size_t>(total, MAX_CMDS_PER_PACKET);
        PktInput pkt{};
        fillMagic(pkt.magic);
        pkt.msgType = PKT_INPUT;
        pkt.newestSeq = pendingInputs.at(total - 1).seq;
        pkt.clientTimeMs = monotonicMs();
        pkt.viewTime = clockReady ? static_cast<uint32_t>(std::max(0.0, renderTime) * 10000.0) : 0u;
        pkt.reportedPingMs = static_cast<uint16_t>(std::clamp(pingMs, 0, 9999));
        pkt.numCmds = static_cast<uint8_t>(count);
        std::memcpy(out, &pkt, sizeof(pkt));
        for (size_t i = 0; i < count; ++i) {
            std::memcpy(out + sizeof(PktInput) + i * sizeof(NetCmd), &pendingInputs.at(total - count + i).cmd, sizeof(NetCmd));
        }
        udpSendTo(gameSock, out, sizeof(PktInput) + count * sizeof(NetCmd), serverAddr);
    }

    void tickClientVisuals(GameState& gs, const PlayerInput& localInput, float dt) {
        // Extrapolate projectiles smoothly between snapshots
        for (auto& p : gs.projectiles) {
            p.pos += p.vel * dt;
        }

        // Smooth local camera, RMB precision zoom & walk/bob/recoil animations
        // (Local position is driven by 120 Hz client-side prediction + quiet reconciliation!)
        if (gs.player.alive && !gs.player.isSpectator) {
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
        gs.player.meleeAnim = std::max(0.0f, gs.player.meleeAnim - dt * 3.8f);
        gs.player.inspectAnim = std::max(0.0f, gs.player.inspectAnim - dt * 1.15f);
        gs.player.slideBlowback = std::max(0.0f, gs.player.slideBlowback - dt * 6.5f);
        gs.player.landDip = std::max(0.0f, gs.player.landDip - dt * 6.0f);
        gs.player.wallKickRoll *= std::exp(-8.0f * dt);

        // Animate remote fighters (their positions come from interpolateRemoteFighters)
        for (auto& b : gs.bots) {
            if (b.alive && !b.isSpectator) {
                float spdXZ = lengthXZ(b.vel);
                if (spdXZ > 0.5f) {
                    b.animWalkPhase += dt * (3.5f + spdXZ * 0.55f);
                }
            }
            b.muzzleFlashTimer = std::max(0.0f, b.muzzleFlashTimer - dt);
            b.hitFlashTimer = std::max(0.0f, b.hitFlashTimer - dt);
            b.tauntBubbleTimer = std::max(0.0f, b.tauntBubbleTimer - dt);
        }

        // Decay HUD & transient VFX timers
        gs.headshotMarkerTimer = std::max(0.0f, gs.headshotMarkerTimer - dt);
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
    // Closing the game must tell the other side, or our body stays behind until it times out
    if (impl_->gameSock != INVALID_SOCK) {
        for (int i = 0; i < 2; ++i) {
            if (impl_->netRole == NetRole::Client) {
                impl_->sendDisconnectPkt(impl_->serverAddr, 0);
            } else if (impl_->netRole == NetRole::Host) {
                for (const auto& peer : impl_->clients) impl_->sendDisconnectPkt(peer.addr, 2);
            }
        }
    }
    impl_->stopPlayitInternal();
    impl_->rx.stop();
    closeSocket(impl_->gameSock);
    closeSocket(impl_->discoverySock);
    impl_->clients.clear();
    impl_->pendingInputs.clear();
    impl_->predSmoothOffset = {0.0f, 0.0f, 0.0f};
    impl_->predOffsetApplied = false;
    impl_->netRole = NetRole::Offline;
    impl_->connecting = false;
    impl_->connected = false;
    impl_->pingMs = 0;
    impl_->hasDirectPong = false;
    impl_->pingSendTimer = 0.35f;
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
    size_t closeBracket = s.find(']');
    if (!s.empty() && s[0] == '[' && closeBracket != std::string::npos) {
        outHost = s.substr(1, closeBracket - 1);
        if (closeBracket + 2 < s.size() && s[closeBracket + 1] == ':') {
            long parsed = std::strtol(s.c_str() + closeBracket + 2, nullptr, 10);
            if (parsed > 0 && parsed <= 65535) outPort = static_cast<uint16_t>(parsed);
        }
    } else if (firstColon != std::string::npos && s.find(':', firstColon + 1) == std::string::npos) {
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
// Host Admin Kick Helper
// ============================================================================

bool NetManager::kickClientByName(GameState& gs, const std::string& name) {
    if (!impl_ || impl_->netRole != NetRole::Host || impl_->gameSock == INVALID_SOCK) return false;
    std::string needle = toLowerCopy(trimString(name));
    if (needle.empty()) return false;

    int matchIdx = -1;
    // Prefer exact case-insensitive match first
    for (size_t i = 0; i < impl_->clients.size(); ++i) {
        if (toLowerCopy(impl_->clients[i].config.callsign) == needle) {
            matchIdx = static_cast<int>(i);
            break;
        }
    }
    // Fall back to case-insensitive substring match
    if (matchIdx < 0) {
        for (size_t i = 0; i < impl_->clients.size(); ++i) {
            if (toLowerCopy(impl_->clients[i].config.callsign).find(needle) != std::string::npos) {
                matchIdx = static_cast<int>(i);
                break;
            }
        }
    }
    if (matchIdx < 0) return false;

    const ClientPeer peer = impl_->clients[static_cast<size_t>(matchIdx)];
    std::string kickedName = peer.config.callsign;
    // Send PKT_JOIN_REJECT twice for UDP reliability
    impl_->sendJoinReject(peer.addr, "KICKED BY SERVER ADMIN");
    impl_->sendJoinReject(peer.addr, "KICKED BY SERVER ADMIN");
    impl_->removeFighterById(gs, peer.fighterId);
    impl_->clients.erase(impl_->clients.begin() + matchIdx);

    gs.pushFeed("ADMIN KICKED " + kickedName, {1.00f, 0.32f, 0.28f});
    gs.pushSound(SoundId::MenuClick, 0.75f, 0.85f);
    return true;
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
    bool bindFailed = false;
    SocketHandle sock = openGameSocket(bindPort, bindFailed);
    if (sock == INVALID_SOCK) {
        impl_->status = bindFailed ? "PORT " + std::to_string(bindPort) + " ALREADY IN USE"
                                   : std::string("FAILED TO CREATE UDP SOCKET");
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

    setLowLatency(sock);
    impl_->gameSock = sock;
    impl_->rx.start(sock);
    impl_->hostClock = 0.0;
    impl_->poseHistory.clear();
    impl_->hostPort = bindPort;
    std::string cleanName = trimString(serverName);
    impl_->serverName = cleanName.empty() ? "RIFTFRAG ARENA" : cleanName;
    impl_->clients.clear();
    impl_->snapSeq = 0;
    impl_->snapshotTimer = 0.0f;
    impl_->beaconTimer = BEACON_INTERVAL; // send first LAN beacon immediately
    impl_->hostFeedSeq = 0;
    impl_->hostFeedSendTimer = 0.0f;
    impl_->hostBeamSeq = 0;
    impl_->hostBeamSendTimer = 0.0f;
    impl_->hostKillSeq = 0;
    impl_->hostKillSendTimer = 0.0f;
    impl_->hostTauntSeq = 0;
    impl_->hostTauntSendTimer = 0.0f;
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
    gs.player.pingMs = 0;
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
    joincode::Code code;
    const bool byCode = joincode::looksLikeCode(ip);
    if (byCode && (!joincode::decode(ip, code) || code.isReply)) {
        impl_->status = code.isReply ? "THAT IS A FRIEND'S REPLY CODE - ONLY THE HOST PASTES IT"
                                     : "THAT CODE IS DAMAGED OR INCOMPLETE - COPY IT AGAIN";
        gs.netStatusMsg = impl_->status;
        return false;
    }
    if (!initSockets()) {
        gs.netStatusMsg = impl_->status;
        return false;
    }

    if (impl_->netRole != NetRole::Offline) {
        disconnect(gs);
    }

    NetAddr targetAddr{};
    std::string cleanHost;
    uint16_t resolvedPort = port;
    if (!byCode && !resolveHost(ip, port, targetAddr, cleanHost, resolvedPort)) {
        impl_->status = "CANNOT RESOLVE HOST: " + trimString(ip);
        gs.netStatusMsg = impl_->status;
        return false;
    }

    bool bindFailed = false;
    SocketHandle sock = openGameSocket(0, bindFailed);
    if (sock == INVALID_SOCK) {
        impl_->status = bindFailed ? "CLIENT SOCKET BIND FAILED" : "FAILED TO CREATE CLIENT SOCKET";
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

    setLowLatency(sock);
    impl_->gameSock = sock;
    impl_->rx.start(sock);
    impl_->serverAddr = targetAddr;
    impl_->serverIpStr = sockaddrToIp(targetAddr);
    impl_->serverPort = resolvedPort;
    impl_->connecting = true;
    impl_->connected = false;
    impl_->connectElapsed = 0.0f;
    impl_->joinRetryTimer = 0.0f;
    impl_->lastServerRecvTime = monotonicSeconds();
    impl_->inputSeq = 0;
    impl_->lastSentInputSeq = 0;
    impl_->inputSendTimer = 0.0f;
    impl_->clientAccumInput = PlayerInput{};
    impl_->pendingInputs.clear();
    impl_->predAccum = 0.0f;
    impl_->predSmoothOffset = {0.0f, 0.0f, 0.0f};
    impl_->predOffsetApplied = false;
    impl_->resetClientSync();
    impl_->localSlideSoundCooldown = 0.0f;
    impl_->prevLocalSpectator = false;
    impl_->pendingSpectateToggle = false;
    impl_->hasReceivedSnap = false;
    impl_->lastSnapSeq = 0;
    impl_->pingMs = 0;
    impl_->hasDirectPong = false;
    impl_->pingSendTimer = 0.35f;
    impl_->hasAppliedLocal = false;
    impl_->clientLastFeedSeq = 0;
    impl_->clientLastBeamSeq = 0;
    impl_->clientLastKillSeq = 0;
    impl_->clientLastTauntSeq = 0;
    impl_->prevLocalDamageDealt = 0;
    impl_->prevLocalHeadshots = 0;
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
    gs.clientPredErr = 0.0f;

    if (byCode) {
        for (const auto& e : code.endpoints) impl_->candidates.push_back(toNetAddr(e));
        impl_->probing = true;
        impl_->beginCode();
        impl_->status = "PREPARING YOUR REPLY CODE...";
        gs.netStatusMsg = impl_->status;
        return true;
    }
    impl_->sendJoinRequest(gs);

    impl_->status = "CONNECTING TO " + cleanHost + ":" + std::to_string(resolvedPort) + "...";
    gs.netStatusMsg = impl_->status;
    return true;
}

void NetManager::disconnect(GameState& gs) {
    if (!impl_) return;

    if (impl_->predOffsetApplied) {
        gs.player.pos = impl_->predSimPos;
        impl_->predOffsetApplied = false;
    }

    if (impl_->netRole == NetRole::Client && impl_->gameSock != INVALID_SOCK) {
        impl_->sendDisconnectPkt(impl_->serverAddr, 0);
        impl_->sendDisconnectPkt(impl_->serverAddr, 0);
    } else if (impl_->netRole == NetRole::Host && impl_->gameSock != INVALID_SOCK) {
        for (const auto& peer : impl_->clients) {
            impl_->sendDisconnectPkt(peer.addr, 2);
            impl_->removeFighterById(gs, peer.fighterId);
        }
    }

    // Forget the players of the match we are leaving, so they cannot reappear in our next one
    impl_->clients.clear();
    impl_->removeOrphanedPlayers(gs);

    // Cleanly stop any running playit.gg tunnel process on disconnect
    impl_->stopPlayitInternal();
    gs.playitRunning = false;
    gs.playitInviteAddr.clear();

    impl_->rx.stop();
    closeSocket(impl_->gameSock);
    impl_->resetCodeState();
    impl_->clients.clear();
    impl_->pendingInputs.clear();
    impl_->predAccum = 0.0f;
    impl_->predSmoothOffset = {0.0f, 0.0f, 0.0f};
    impl_->predOffsetApplied = false;
    impl_->resetClientSync();
    impl_->pendingSpectateToggle = false;
    impl_->netRole = NetRole::Offline;
    impl_->connecting = false;
    impl_->connected = false;
    impl_->hasReceivedSnap = false;
    impl_->hasAppliedLocal = false;
    impl_->pingMs = 0;
    impl_->hasDirectPong = false;
    impl_->pingSendTimer = 0.35f;
    impl_->status = "OFFLINE";

    gs.netRole = NetRole::Offline;
    gs.localPlayerId = 0;
    gs.player.id = 0;
    gs.player.isSpectator = false;
    gs.currentPingMs = 0;
    gs.clientPredErr = 0.0f;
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
        NetAddr from{};
        for (int iter = 0; iter < 64; ++iter) {
            int n = udpRecvFrom(impl_->discoverySock, buf, sizeof(buf), from);
            if (n <= 0) break;
            if (!hasValidMagic(buf, n)) continue;
            if (buf[4] != PKT_LAN_BEACON || n < static_cast<int>(sizeof(PktLanBeacon))) continue;

            PktLanBeacon beacon{};
            std::memcpy(&beacon, buf, sizeof(beacon));
            std::string senderIp = sockaddrToIp(from);
            std::string ver = trimString(readStrFixed(beacon.version, sizeof(beacon.version)));
            if (ver.empty()) ver = "?";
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
                    srv.locked = beacon.locked != 0;
                    srv.lastSeenTime = impl_->discoveryClock;
                    srv.version = ver;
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
                info.locked = beacon.locked != 0;
                info.pingMs = 1;
                info.isLan = true;
                info.lastSeenTime = impl_->discoveryClock;
                info.version = ver;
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
    if (impl_->netRole != NetRole::Host || impl_->gameSock == INVALID_SOCK) return;

    double now = monotonicSeconds();
    impl_->recordPoses(gs);
    impl_->hostClock += dt;
    gs.player.pingMs = 0;

    // Ensure every connected client has a live fighter slot (even after host restarts match)
    for (auto& peer : impl_->clients) {
        peer.chatCredit = std::min(CHAT_CREDIT_MAX, peer.chatCredit + CHAT_CREDIT_PER_SEC * dt);
        impl_->ensurePeerFighterInGameState(gs, peer);
    }

    impl_->tickStun();
    impl_->tickPunch();

    // Drain incoming packets from remote clients
    RxPacket rxPkt;
    for (int iter = 0; iter < 256 && impl_->rx.pop(rxPkt); ++iter) {
        const uint8_t* buf = rxPkt.data.data();
        const int n = static_cast<int>(rxPkt.data.size());
        const NetAddr& from = rxPkt.from;

        if (joincode::isStunResponse(buf, n)) {
            impl_->onStunResponse(buf, n);
            continue;
        }

        uint8_t msgType = buf[4];

        if (msgType == PKT_PUNCH) {
            impl_->sendPunch(from, PKT_PUNCH_ACK);
        } else if (msgType == PKT_PUNCH_ACK) {
            for (auto& t : impl_->punchTargets) {
                for (const auto& a : t.addrs) {
                    if (sockaddrEqual(a, from) && !t.reached) {
                        t.reached = true;
                        impl_->setNotice("FRIEND REACHED - THEY ARE JOINING", 6.0);
                    }
                }
            }
        } else if (msgType == PKT_JOIN_REQ && n >= 5 + 12) {
            // Check protocol version BEFORE parsing the rest of the join struct
            std::string reqVer = trimString(readStrFixed(reinterpret_cast<const char*>(buf + 5), 12));
            if (reqVer != NET_PROTOCOL_VERSION) {
                std::string shownVer = reqVer.empty() ? "UNKNOWN" : reqVer;
                std::string reason = std::string("VERSION MISMATCH: HOST IS ") + NET_PROTOCOL_VERSION +
                                     " (YOU HAVE " + shownVer + ") - CLICK UPDATE!";
                impl_->sendJoinReject(from, reason);
                continue;
            }
            if (n < static_cast<int>(sizeof(PktJoinReq))) continue;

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
                // A rejoin through the same address starts its input numbering over
                existing->hasInput = false;
                existing->cmds.clear();
                impl_->sendJoinAck(gs, from, static_cast<int8_t>(existing->fighterId));
                continue;
            }

            // Host options: password and human player limit
            if (!gs.matchPassword.empty()) {
                std::string given = readStrFixed(req.password, sizeof(req.password));
                if (given != gs.matchPassword) {
                    impl_->sendJoinReject(from, given.empty() ? "THIS SERVER HAS A PASSWORD - TYPE IT IN THE PASSWORD BOX"
                                                              : "WRONG PASSWORD");
                    continue;
                }
            }
            if (static_cast<int>(1 + impl_->clients.size()) >= std::clamp(gs.maxPlayers, 2, MAX_NET_FIGHTERS)) {
                impl_->sendJoinReject(from, "SERVER FULL (HOST LIMIT " + std::to_string(gs.maxPlayers) + " PLAYERS)");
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
            peer.joinTime = peer.lastRecvTime = now;
            std::string cs = trimString(readStrFixed(req.callsign, sizeof(req.callsign)));
            peer.requestedName = cs.empty() ? ("PLAYER" + std::to_string(newId)) : cs;
            peer.config.callsign = impl_->uniqueCallsign(gs, peer.requestedName);
            peer.config.chassisStyle = std::clamp<int>(req.chassisStyle, 0, CHASSIS_COUNT - 1);
            peer.config.visorStyle = std::clamp<int>(req.visorStyle, 0, VISOR_COUNT - 1);
            peer.config.armorColorIdx = std::clamp<int>(req.armorColorIdx, 0, PALETTE_COUNT - 1);
            peer.config.visorColorIdx = std::clamp<int>(req.visorColorIdx, 0, PALETTE_COUNT - 1);
            peer.config.auraStyle = std::clamp<int>(req.auraStyle, 0, AURA_COUNT - 1);
            peer.config.badgeId = std::clamp<int>(req.badgeId, 0, BADGE_COUNT - 1);
            peer.config.killEffect = std::clamp<int>(req.killEffect, 0, KILL_FX_COUNT - 1);
            peer.config.victoryPose = std::clamp<int>(req.victoryPose, 0, VICTORY_POSE_COUNT - 1);
            unpackWeaponSkins(req.weaponSkins, peer.config.weaponSkins);
            peer.autoSwitch = (req.flags & 1) != 0;

            impl_->ensurePeerFighterInGameState(gs, peer);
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

                int count = std::min<int>(pkt.numCmds, MAX_CMDS_PER_PACKET);
                if (n < static_cast<int>(sizeof(PktInput) + static_cast<size_t>(count) * sizeof(NetCmd))) break;
                if (!peer.hasInput) {
                    peer.hasInput = true;
                    peer.lastQueuedSeq = peer.lastInputSeq = pkt.newestSeq - static_cast<uint32_t>(count);
                }
                if (static_cast<int32_t>(pkt.newestSeq - peer.lastQueuedSeq) <= 0) break;
                peer.lastClientTimeMs = pkt.clientTimeMs;
                peer.pingMs = std::clamp<int>(pkt.reportedPingMs, 0, 9999);
                for (int ci = 0; ci < count; ++ci) {
                    uint32_t behind = static_cast<uint32_t>(count - 1 - ci);
                    uint32_t seq = pkt.newestSeq - behind;
                    if (static_cast<int32_t>(seq - peer.lastQueuedSeq) <= 0) continue;
                    QueuedCmd qc;
                    qc.seq = seq;
                    qc.viewTime = pkt.viewTime - behind * 83u;
                    std::memcpy(&qc.cmd, buf + sizeof(PktInput) + static_cast<size_t>(ci) * sizeof(NetCmd), sizeof(NetCmd));
                    peer.cmds.push_back(qc);
                    peer.lastQueuedSeq = seq;
                    if (peer.cmds.size() > MAX_QUEUED_CMDS) {
                        peer.lastInputSeq = peer.cmds.front().seq;
                        peer.cmds.pop_front();
                    }
                }
                break;
            }
        } else if (msgType == PKT_PING && n >= static_cast<int>(sizeof(PktPingPong))) {
            // (already answered by the receive thread)
            for (auto& peer : impl_->clients) {
                if (sockaddrEqual(peer.addr, from)) { peer.lastRecvTime = now; break; }
            }
        } else if (msgType == PKT_VOTE && n >= static_cast<int>(sizeof(PktVote))) {
            PktVote pv{};
            std::memcpy(&pv, buf, sizeof(pv));
            for (auto& peer : impl_->clients) {
                if (!sockaddrEqual(peer.addr, from)) continue;
                peer.lastRecvTime = now;
                if (gs.voteActive && peer.fighterId >= 0 && peer.fighterId < 8 && pv.choice >= 0 && pv.choice < gs.voteNum) {
                    gs.fighterVote[peer.fighterId] = pv.choice;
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
                if (!text.empty() && peer.chatCredit >= 1.0f) {
                    peer.chatCredit -= 1.0f;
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

    // Someone who lost connection and came back: drop the silent old body, keep their score
    for (size_t oi = 0; oi < impl_->clients.size();) {
        const ClientPeer old = impl_->clients[oi];
        size_t ni = impl_->clients.size();
        if (now - old.lastRecvTime >= REJOIN_REPLACE_SEC) {
            for (ni = oi + 1; ni < impl_->clients.size(); ++ni) {
                const ClientPeer& c = impl_->clients[ni];
                // Joined after the old one went quiet: the same person, not just someone with the same name
                if (c.requestedName == old.requestedName && c.joinTime > old.lastRecvTime &&
                    now - c.lastRecvTime < 1.0) break;
            }
        }
        if (ni >= impl_->clients.size()) {
            ++oi;
            continue;
        }
        const Fighter* oldBody = gs.getFighterById(old.fighterId);
        Fighter* newBody = gs.getFighterById(impl_->clients[ni].fighterId);
        if (oldBody && newBody) {
            newBody->frags += oldBody->frags;
            newBody->deaths += oldBody->deaths;
            impl_->clients[ni].config.callsign = old.config.callsign;
            newBody->name = newBody->custom.callsign = old.config.callsign;
        }
        impl_->removeFighterById(gs, old.fighterId, &otherInputs);
        impl_->clients.erase(impl_->clients.begin() + static_cast<std::ptrdiff_t>(oi));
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

    impl_->removeOrphanedPlayers(gs, &otherInputs);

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

            Fighter& pf = gs.bots[idx];
            pf.pingMs = peer.pingMs;

            otherInputs[idx] = PlayerInput{};
            pf.netDriven = true;
            impl_->runPeerCommands(gs, peer, idx);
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

    impl_->observeHostEvents(gs, dt);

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
    if (impl_->snapshotTimer >= SNAPSHOT_INTERVAL - 0.002f) { // tolerance: a 60 FPS host must not skip every other one
        impl_->snapshotTimer = std::min(impl_->snapshotTimer - SNAPSHOT_INTERVAL, SNAPSHOT_INTERVAL);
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
    if (monotonicSeconds() < impl_->noticeUntil) impl_->status = impl_->notice;
    gs.netStatusMsg = impl_->status;
}

// ============================================================================
// Client Update Loop (120 Hz Client-Side Prediction + Quiet Reconciliation!)
// ============================================================================

bool NetManager::clientUpdate(GameState& gs, const PlayerInput& localInput, float dt) {
    if (impl_->netRole != NetRole::Client || impl_->gameSock == INVALID_SOCK) return false;

    bool mapChanged = false;
    float frameDt = clampf(dt, 0.0f, 0.05f);
    double now = monotonicSeconds();

    // 1. Connection handshake retries
    impl_->tickStun();
    if (impl_->connecting && !impl_->connected && impl_->probing) {
        // Joining by code: knock on every address until the host answers (after pasting our code)
        impl_->connectElapsed += frameDt;
        impl_->tickPunch();
        impl_->status = impl_->currentCode().empty()
                            ? "PREPARING YOUR REPLY CODE..."
                            : "REPLY CODE COPIED - SEND IT TO THE HOST AND WAIT ON THIS SCREEN";
        gs.netStatusMsg = impl_->status;
        if (impl_->connectElapsed >= CODE_WAIT_TIMEOUT_SEC) {
            disconnect(gs);
            impl_->status = "COULD NOT CONNECT DIRECTLY - TRY NEW CODES, OR USE TAILSCALE";
            gs.netStatusMsg = impl_->status;
            return false;
        }
    } else if (impl_->connecting && !impl_->connected) {
        impl_->connectElapsed += frameDt;
        impl_->joinRetryTimer += frameDt;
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

    // 2. Local prediction (120 Hz) + zero-latency mouse look + 60 Hz PKT_INPUT
    if (impl_->connected) {
        // Recover the exact simulated position (gs.player.pos holds the smoothed, drawn one between frames)
        if (impl_->predOffsetApplied) {
            gs.player.pos = impl_->predSimPos;
            impl_->predOffsetApplied = false;
        }

        // Detect local UI spectator toggle requests and forward to Host
        if (impl_->hasAppliedLocal && gs.player.isSpectator != impl_->prevLocalSpectator) {
            impl_->pendingSpectateToggle = true;
            impl_->prevLocalSpectator = gs.player.isSpectator;
        }

        // Apply local yaw/pitch immediately for zero-latency mouse look
        if (gs.screen == GameScreen::Playing && gs.player.alive && !gs.player.isSpectator) {
            gs.player.yaw = wrapAngle(gs.player.yaw + localInput.yawDelta);
            gs.player.pitch = clampf(gs.player.pitch + localInput.pitchDelta, -1.48f, 1.48f);

            if (localInput.inspectPressed && gs.player.inspectAnim <= 0.05f) {
                gs.player.inspectAnim = 1.0f;
            }
            if (localInput.meleePressed && gs.player.meleeCooldown <= 0.0f) {
                gs.player.meleeAnim = 1.0f;
            }
        }

        impl_->localSlideSoundCooldown = std::max(0.0f, impl_->localSlideSoundCooldown - frameDt);

        // Accumulate continuous + edge-triggered inputs between 60 Hz sends
        impl_->clientAccumInput.moveForward = localInput.moveForward;
        impl_->clientAccumInput.moveRight = localInput.moveRight;
        impl_->clientAccumInput.jumpHeld = localInput.jumpHeld;
        impl_->clientAccumInput.crouchHeld = localInput.crouchHeld;
        impl_->clientAccumInput.fireHeld = localInput.fireHeld;
        impl_->clientAccumInput.zoomHeld = localInput.zoomHeld;
        if (localInput.jumpPressed)    impl_->clientAccumInput.jumpPressed = true;
        if (localInput.crouchPressed)  impl_->clientAccumInput.crouchPressed = true;
        if (localInput.firePressed)    impl_->clientAccumInput.firePressed = true;
        if (localInput.blinkPressed)   impl_->clientAccumInput.blinkPressed = true;
        if (localInput.activePressed)  impl_->clientAccumInput.activePressed = true;
        if (localInput.quickSwap)      impl_->clientAccumInput.quickSwap = true;
        if (localInput.tauntPressed)   impl_->clientAccumInput.tauntPressed = true;
        if (localInput.meleePressed)   impl_->clientAccumInput.meleePressed = true;
        if (localInput.inspectPressed) impl_->clientAccumInput.inspectPressed = true;
        if (localInput.weaponSelect >= 0) impl_->clientAccumInput.weaponSelect = localInput.weaponSelect;
        if (localInput.weaponWheel != 0)  impl_->clientAccumInput.weaponWheel = localInput.weaponWheel;

        // Every 120 Hz step is recorded, predicted here at once, and later replayed identically by the host
        impl_->predAccum += frameDt;
        while (impl_->predAccum >= FIXED_SIM_DT) {
            impl_->predAccum -= FIXED_SIM_DT;
            impl_->clientTick(gs);
        }

        impl_->inputSendTimer += frameDt;
        if (impl_->inputSendTimer >= INPUT_INTERVAL - 0.001f && !impl_->pendingInputs.empty()) {
            impl_->inputSendTimer = std::min(std::max(impl_->inputSendTimer - INPUT_INTERVAL, 0.0f), INPUT_INTERVAL);
            impl_->sendInputPacket();
        }
    }

    // Direct lightweight RTT ping every 0.35s (avoids snapshot-tick queueing inflation!)
    if (impl_->connected) {
        impl_->pingSendTimer += frameDt;
        if (impl_->pingSendTimer >= 0.35f) {
            impl_->pingSendTimer = 0.0f;
            PktPingPong pp{};
            fillMagic(pp.magic);
            pp.msgType = PKT_PING;
            pp.clientTimeMs = monotonicMs();
            udpSendTo(impl_->gameSock, &pp, sizeof(pp), impl_->serverAddr);
        }
    }

    // Map vote: keep telling the host our choice while the vote runs
    if (impl_->connected && gs.voteActive && gs.myVote >= 0) {
        impl_->voteSendClock += dt;
        if (impl_->voteSendClock >= 0.25f) {
            impl_->voteSendClock = 0.0f;
            PktVote pv{};
            fillMagic(pv.magic);
            pv.msgType = PKT_VOTE;
            pv.choice = static_cast<int8_t>(gs.myVote);
            udpSendTo(impl_->gameSock, &pv, sizeof(pv), impl_->serverAddr);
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

    // 3. Process packets from the authoritative Host (timestamped on arrival by the receive thread)
    impl_->advanceClocks(now);
    RxPacket rxPkt;
    for (int iter = 0; iter < 256 && impl_->rx.pop(rxPkt); ++iter) {
        const uint8_t* buf = rxPkt.data.data();
        const int n = static_cast<int>(rxPkt.data.size());
        if (joincode::isStunResponse(buf, n)) {
            impl_->onStunResponse(buf, n);
            continue;
        }
        if (buf[4] == PKT_PUNCH || buf[4] == PKT_PUNCH_ACK) {
            if (buf[4] == PKT_PUNCH) {
                impl_->sendPunch(rxPkt.from, PKT_PUNCH_ACK);
                // The host may reach us from an address its code did not list: try that one too
                bool known = false;
                for (const auto& a : impl_->candidates) known = known || sockaddrEqual(a, rxPkt.from);
                if (impl_->probing && !known && impl_->candidates.size() < MAX_CANDIDATES) {
                    impl_->candidates.push_back(rxPkt.from);
                }
            } else if (impl_->probing) {
                // First address that answered us wins; join through it like a normal address
                for (const auto& a : impl_->candidates) {
                    if (!sockaddrEqual(a, rxPkt.from)) continue;
                    impl_->serverAddr = rxPkt.from;
                    impl_->serverIpStr = sockaddrToIp(rxPkt.from);
                    impl_->serverPort = ntohs(rxPkt.from.sin6_port);
                    impl_->probing = false;
                    impl_->connectElapsed = 0.0f;
                    impl_->joinRetryTimer = 0.0f;
                    impl_->sendJoinRequest(gs);
                    impl_->status = "HOST FOUND - JOINING...";
                    gs.netStatusMsg = impl_->status;
                    break;
                }
            }
            continue;
        }
        if (impl_->probing || !sockaddrEqual(rxPkt.from, impl_->serverAddr)) continue;

        uint8_t msgType = buf[4];
        if (msgType == PKT_JOIN_REJECT && n >= 6) {
            size_t reasonLen = std::min<size_t>(static_cast<size_t>(n - 5), sizeof(PktJoinReject::reason));
            std::string reason = trimString(readStrFixed(reinterpret_cast<const char*>(buf + 5), reasonLen));
            if (reason.empty()) reason = "CONNECTION REJECTED BY HOST";
            disconnect(gs);
            impl_->status = reason;
            gs.netStatusMsg = reason;
            gs.screen = GameScreen::Servers;
            return mapChanged;
        } else if (msgType == PKT_JOIN_ACK && n >= static_cast<int>(sizeof(PktJoinAck))) {
            PktJoinAck ack{};
            std::memcpy(&ack, buf, sizeof(ack));

            std::string ackVer = trimString(readStrFixed(ack.version, sizeof(ack.version)));
            if (ackVer != NET_PROTOCOL_VERSION) {
                std::string shown = ackVer.empty() ? "OLD" : ackVer;
                std::string reason = std::string("VERSION MISMATCH: HOST IS ") + shown +
                                     " (YOU HAVE " + NET_PROTOCOL_VERSION + ") - CLICK UPDATE!";
                disconnect(gs);
                impl_->status = reason;
                gs.netStatusMsg = reason;
                gs.screen = GameScreen::Servers;
                return mapChanged;
            }

            if (ack.playerId < 0) {
                disconnect(gs);
                impl_->status = "SERVER FULL (MAX 8 PLAYERS)";
                gs.netStatusMsg = impl_->status;
                gs.screen = GameScreen::Servers;
                return false;
            }

            impl_->connecting = false;
            impl_->connected = true;
            impl_->lastServerRecvTime = now;
            gs.netRole = NetRole::Client;
            gs.localPlayerId = ack.playerId;
            gs.player.id = ack.playerId;
            gs.battleMode = static_cast<BattleMode>(std::clamp<int>(ack.battleMode, 0, static_cast<int>(BattleMode::COUNT) - 1));
            gs.mutatorMode = static_cast<MutatorMode>(std::clamp<int>(ack.mutatorMode, 0, static_cast<int>(MutatorMode::COUNT) - 1));
            gs.fragLimit = std::max<int>(1, static_cast<int>(ack.fragLimit));
            gs.ctfCaptureLimit = std::max<int>(1, static_cast<int>(ack.ctfCaptureLimit));
            unpackMatchOpts(gs, ack.matchOpts, ack.timeLimitMin);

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
        } else if (msgType == PKT_PONG && n >= static_cast<int>(sizeof(PktPingPong))) {
            PktPingPong pp{};
            std::memcpy(&pp, buf, sizeof(pp));
            uint32_t rtt = static_cast<uint32_t>(rxPkt.time * 1000.0) - pp.clientTimeMs;
            if (rtt < 2500u) {
                impl_->pingMs = !impl_->hasDirectPong
                    ? static_cast<int>(rtt)
                    : static_cast<int>(std::round(impl_->pingMs * 0.70f + static_cast<float>(rtt) * 0.30f));
                impl_->hasDirectPong = true;
                gs.currentPingMs = impl_->pingMs;
                gs.player.pingMs = impl_->pingMs;
            }
        } else if (msgType == PKT_SNAPSHOT) {
            if (impl_->connected) {
                if (impl_->applySnapshotOnClient(gs, buf, n, rxPkt.time)) {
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

    // 5. Smooth exponential decay of quiet reconciliation offset & VFX tick
    if (impl_->connected) {
        if (impl_->canPredict(gs)) {
            impl_->predSmoothOffset *= std::exp(-14.0f * frameDt);
            if (lengthSq(impl_->predSmoothOffset) < 1e-6f) impl_->predSmoothOffset = {0.0f, 0.0f, 0.0f};
            // Draw between the last two 120 Hz steps, so motion is even at any frame rate
            float k = clampf(impl_->predAccum / FIXED_SIM_DT, 0.0f, 1.0f);
            impl_->predSimPos = gs.player.pos;
            gs.player.pos = lerp(impl_->predPrevTickPos, gs.player.pos, k) + impl_->predSmoothOffset;
            impl_->predOffsetApplied = true;
        } else {
            impl_->predSmoothOffset = {0.0f, 0.0f, 0.0f};
            impl_->predOffsetApplied = false;
        }
        impl_->interpolateRemoteFighters(gs, frameDt);

        impl_->tickClientVisuals(gs, localInput, frameDt);
        gs.currentPingMs = estimatedPingMs();
        impl_->status = "ONLINE // PING " + std::to_string(impl_->pingMs) + "MS";
        gs.netStatusMsg = impl_->status;
    }

    return mapChanged;
}

void NetManager::beginJoinCode() {
    if (impl_->netRole == NetRole::Host && impl_->gameSock != INVALID_SOCK) impl_->beginCode();
}

std::string NetManager::joinCode() const {
    return impl_ ? impl_->currentCode() : std::string();
}

bool NetManager::addFriendCode(GameState& gs, const std::string& text) {
    joincode::Code code;
    if (impl_->netRole != NetRole::Host) return false;
    const bool ok = joincode::decode(text, code);
    if (!ok || !code.isReply) {
        impl_->setNotice(ok ? "THAT IS YOUR OWN JOIN CODE - PASTE THE REPLY CODE YOUR FRIEND SENT"
                            : "NO VALID CODE IN THE CLIPBOARD - COPY YOUR FRIEND'S CODE FIRST", 8.0);
        gs.netStatusMsg = impl_->notice;
        return false;
    }
    impl_->beginCode();
    Impl::PunchTarget target;
    for (const auto& e : code.endpoints) target.addrs.push_back(toNetAddr(e));
    target.until = monotonicSeconds() + HOST_PUNCH_SECONDS;
    if (impl_->punchTargets.size() >= MAX_CANDIDATES) impl_->punchTargets.erase(impl_->punchTargets.begin());
    impl_->punchTargets.push_back(std::move(target));
    impl_->setNotice("CONNECTING YOUR FRIEND...", 6.0);
    gs.netStatusMsg = impl_->notice;
    return true;
}

void NetManager::showNotice(GameState& gs, const std::string& text) {
    impl_->setNotice(text, 6.0);
    gs.netStatusMsg = text;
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
