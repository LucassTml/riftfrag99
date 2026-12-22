#pragma once

// "Join with code": the text friends send each other so two games can connect directly,
// plus the tiny part of STUN (RFC 5389) used to learn our own public address.
// Pure byte handling only; the sockets live in net.cpp.

#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace rf {
namespace joincode {

struct Endpoint {
    std::array<uint8_t, 16> ip{}; // IPv4 is stored as ::ffff:a.b.c.d
    uint16_t port = 0;            // host byte order

    bool isV4() const {
        static const uint8_t prefix[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF};
        return std::memcmp(ip.data(), prefix, 12) == 0;
    }
    bool operator==(const Endpoint& o) const { return ip == o.ip && port == o.port; }
};

inline Endpoint makeV4(const uint8_t* four, uint16_t port) {
    Endpoint e;
    e.ip[10] = 0xFF;
    e.ip[11] = 0xFF;
    std::memcpy(e.ip.data() + 12, four, 4);
    e.port = port;
    return e;
}

struct Code {
    bool isReply = false; // false: the host's code; true: a joining friend's answer
    std::vector<Endpoint> endpoints;
};

constexpr const char* PREFIX = "RF1-";
constexpr size_t MAX_ENDPOINTS = 3;
constexpr const char* ALPHABET = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

inline uint8_t checksum(const uint8_t* d, size_t n) {
    uint8_t c = 0x5A;
    for (size_t i = 0; i < n; ++i) {
        c ^= d[i];
        for (int b = 0; b < 8; ++b) c = static_cast<uint8_t>((c & 0x80) ? (c << 1) ^ 0x07 : c << 1);
    }
    return c;
}

// Layout: header byte (bit7 = reply, bits 3-5 = which entries are IPv6, bits 0-2 = count),
// then each entry as address (4 or 16 bytes) + port, then a checksum byte.
inline std::string encode(const Code& code) {
    std::vector<uint8_t> raw(1, static_cast<uint8_t>(code.isReply ? 0x80 : 0));
    size_t count = code.endpoints.size() < MAX_ENDPOINTS ? code.endpoints.size() : MAX_ENDPOINTS;
    raw[0] |= static_cast<uint8_t>(count);
    for (size_t i = 0; i < count; ++i) {
        const Endpoint& e = code.endpoints[i];
        if (e.isV4()) {
            raw.insert(raw.end(), e.ip.begin() + 12, e.ip.end());
        } else {
            raw[0] |= static_cast<uint8_t>(1u << (3 + i));
            raw.insert(raw.end(), e.ip.begin(), e.ip.end());
        }
        raw.push_back(static_cast<uint8_t>(e.port >> 8));
        raw.push_back(static_cast<uint8_t>(e.port & 0xFF));
    }
    raw.push_back(checksum(raw.data(), raw.size()));

    std::string out = PREFIX;
    uint32_t acc = 0;
    int bits = 0;
    for (uint8_t b : raw) {
        acc = (acc << 8) | b;
        bits += 8;
        while (bits >= 6) {
            bits -= 6;
            out.push_back(ALPHABET[(acc >> bits) & 63]);
        }
    }
    if (bits > 0) out.push_back(ALPHABET[(acc << (6 - bits)) & 63]);
    return out;
}

// True when the text is meant to be a code (it may still be damaged). Chat apps often add
// spaces or surrounding words, so the prefix is searched for.
inline bool looksLikeCode(const std::string& text) { return text.find(PREFIX) != std::string::npos; }

inline bool decode(const std::string& text, Code& out) {
    size_t pos = text.find(PREFIX);
    if (pos == std::string::npos) return false;
    std::vector<uint8_t> raw;
    uint32_t acc = 0;
    int bits = 0;
    for (size_t i = pos + 4; i < text.size(); ++i) {
        const char* hit = text[i] ? std::strchr(ALPHABET, text[i]) : nullptr;
        if (!hit) break;
        acc = (acc << 6) | static_cast<uint32_t>(hit - ALPHABET);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            raw.push_back(static_cast<uint8_t>((acc >> bits) & 0xFF));
        }
    }
    if (raw.size() < 2 || checksum(raw.data(), raw.size() - 1) != raw.back()) return false;
    const uint8_t head = raw[0];
    const size_t count = head & 7u;
    if (count == 0 || count > MAX_ENDPOINTS) return false;
    Code code;
    code.isReply = (head & 0x80) != 0;
    size_t at = 1;
    for (size_t i = 0; i < count; ++i) {
        const bool v6 = (head & (1u << (3 + i))) != 0;
        const size_t len = v6 ? 16 : 4;
        if (at + len + 2 > raw.size() - 1) return false;
        Endpoint e;
        if (v6) std::memcpy(e.ip.data(), raw.data() + at, 16);
        else e = makeV4(raw.data() + at, 0);
        at += len;
        e.port = static_cast<uint16_t>((raw[at] << 8) | raw[at + 1]);
        at += 2;
        if (e.port == 0) return false;
        code.endpoints.push_back(e);
    }
    if (at != raw.size() - 1) return false;
    out = code;
    return true;
}

// ---------------------------------------------------------------------------
// STUN binding request / response
// ---------------------------------------------------------------------------

using StunId = std::array<uint8_t, 12>;

inline std::array<uint8_t, 20> stunRequest(const StunId& id) {
    std::array<uint8_t, 20> p{};
    p[1] = 0x01; // binding request, no attributes
    p[4] = 0x21; p[5] = 0x12; p[6] = 0xA4; p[7] = 0x42;
    std::memcpy(p.data() + 8, id.data(), 12);
    return p;
}

inline bool isStunResponse(const uint8_t* d, int n) {
    return n >= 20 && d[0] == 0x01 && d[1] == 0x01 &&
           d[4] == 0x21 && d[5] == 0x12 && d[6] == 0xA4 && d[7] == 0x42;
}

// Reads XOR-MAPPED-ADDRESS from a reply to our request.
inline bool parseStunResponse(const uint8_t* d, int n, const StunId& id, Endpoint& out) {
    if (!isStunResponse(d, n) || std::memcmp(d + 8, id.data(), 12) != 0) return false;
    int at = 20;
    while (at + 4 <= n) {
        const int type = (d[at] << 8) | d[at + 1];
        const int len = (d[at + 2] << 8) | d[at + 3];
        if (at + 4 + len > n) return false;
        const uint8_t* v = d + at + 4;
        if (type == 0x0020 && len >= 8) {
            const uint16_t port = static_cast<uint16_t>(((v[2] << 8) | v[3]) ^ 0x2112);
            if (v[1] == 0x01) {
                uint8_t ip[4];
                for (int i = 0; i < 4; ++i) ip[i] = static_cast<uint8_t>(v[4 + i] ^ d[4 + i]);
                out = makeV4(ip, port);
                return true;
            }
            if (v[1] == 0x02 && len >= 20) {
                for (int i = 0; i < 16; ++i) out.ip[static_cast<size_t>(i)] = static_cast<uint8_t>(v[4 + i] ^ d[4 + i]);
                out.port = port;
                return true;
            }
        }
        at += 4 + ((len + 3) & ~3);
    }
    return false;
}

} // namespace joincode
} // namespace rf
