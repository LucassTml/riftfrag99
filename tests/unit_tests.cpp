// Fast checks for join codes, STUN parsing and safe file writing. No SDL, window or network needed.

#include "joincode.h"
#include "safe_file.h"

#include <cstdio>
#include <iterator>
#include <random>

using namespace rf;

namespace {

int failures = 0;
void check(bool ok, const char* what) {
    std::printf("[UNIT] %s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++failures;
}

std::string readAll(const char* path) {
    std::ifstream in(path);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void joinCodes() {
    std::mt19937 rng(1);
    bool same = true, typoCaught = true;
    int undetected = 0;
    for (int i = 0; i < 5000; ++i) {
        joincode::Code code;
        code.isReply = (rng() & 1) != 0;
        const size_t n = 1 + rng() % joincode::MAX_ENDPOINTS;
        for (size_t e = 0; e < n; ++e) {
            joincode::Endpoint ep;
            if (rng() & 1) {
                const uint8_t ip[4] = {uint8_t(rng()), uint8_t(rng()), uint8_t(rng()), uint8_t(rng())};
                ep = joincode::makeV4(ip, 0);
            } else {
                for (auto& b : ep.ip) b = static_cast<uint8_t>(rng());
            }
            ep.port = static_cast<uint16_t>(1 + rng() % 65535);
            code.endpoints.push_back(ep);
        }
        std::string text = joincode::encode(code);
        joincode::Code back;
        same = same && joincode::decode("hey, paste this: " + text + " thanks!", back) &&
               back.isReply == code.isReply && back.endpoints == code.endpoints;

        const size_t at = 4 + rng() % (text.size() - 4);
        text[at] = joincode::ALPHABET[rng() % 64];
        if (joincode::decode(text, back) && !(back.endpoints == code.endpoints)) ++undetected;
    }
    typoCaught = undetected < 5000 / 100;
    check(same, "join codes survive a round trip inside chat text");
    check(typoCaught, "a mistyped character is caught by the checksum");
}

void garbage() {
    std::mt19937 rng(2);
    joincode::StunId id{};
    for (int i = 0; i < 200000; ++i) {
        std::string text = "RF1-";
        for (int n = static_cast<int>(rng() % 90); n > 0; --n) text.push_back(static_cast<char>(rng()));
        joincode::Code c;
        joincode::decode(text, c);

        std::vector<uint8_t> p(20 + rng() % 60);
        for (auto& b : p) b = static_cast<uint8_t>(rng());
        const uint8_t head[8] = {0x01, 0x01, p[2], p[3], 0x21, 0x12, 0xA4, 0x42};
        std::copy(head, head + 8, p.begin());
        std::fill(p.begin() + 8, p.begin() + 20, uint8_t(0));
        if (p.size() > 24) { p[20] = 0; p[21] = 0x20; p[22] = 0; }
        joincode::Endpoint ep;
        joincode::parseStunResponse(p.data(), static_cast<int>(p.size()), id, ep);
    }
    check(true, "random codes and STUN replies are handled without a crash");
}

void safeFiles() {
    const char* path = "unit_test_save.cfg";
    const std::string tmp = std::string(path) + ".tmp";
    check(writeFileSafely(path, "level=1\n") && readAll(path) == "level=1\n", "a new save is written");
    check(writeFileSafely(path, "level=2\n") && readAll(path) == "level=2\n", "an existing save is replaced");
    check(!std::filesystem::exists(tmp), "no temporary file is left behind");
    // A folder in the way makes the first step fail, like a full disk would
    std::filesystem::create_directory(tmp);
    check(!writeFileSafely(path, "level=3\n") && readAll(path) == "level=2\n", "a failed write keeps the old save");
    std::filesystem::remove(tmp);
    std::filesystem::remove(path);
}

} // namespace

int main() {
    joinCodes();
    garbage();
    safeFiles();
    std::printf("[UNIT] %s\n", failures ? "FAILED" : "PASS");
    return failures ? 1 : 0;
}
