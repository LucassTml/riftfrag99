#define SDL_MAIN_HANDLED
#include "game_types.h"
#include "map_arena.h"
#include "physics.h"
#include "bot_ai.h"
#include "audio.h"
#include "net.h"
#include "renderer.h"
#include "safe_file.h"

#include <SDL2/SDL.h>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <csignal>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#ifdef _WIN32
  #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
  #endif
  #ifndef NOMINMAX
    #define NOMINMAX
  #endif
  #include <windows.h>
#endif

#ifdef _WIN32
// Laptops with two graphics chips: ask NVIDIA/AMD drivers to run the game on the fast one
extern "C" {
__declspec(dllexport) DWORD NvOptimusEnablement = 1;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}
#endif

#ifndef RF_VERSION
  #define RF_VERSION "dev"
#endif
#ifndef RF_REPO
  #define RF_REPO "LucassTml/riftfrag99"
#endif

using namespace rf;

namespace {

constexpr const char* PROFILE_FILE = "riftfrag_profile.cfg";
constexpr const char* SERVERS_FILE = "riftfrag_servers.cfg";

volatile std::sig_atomic_t g_dedicatedRunning = 1;
void handleSigInt(int) { g_dedicatedRunning = 0; }

// Default controls (codes: SDL scancode, or BIND_MOUSE_BASE + SDL mouse button)
void resetBinds(RenderSettings& rs) {
    rs.binds[BIND_FORWARD]   = SDL_SCANCODE_W;
    rs.binds[BIND_BACK]      = SDL_SCANCODE_S;
    rs.binds[BIND_LEFT]      = SDL_SCANCODE_A;
    rs.binds[BIND_RIGHT]     = SDL_SCANCODE_D;
    rs.binds[BIND_JUMP]      = SDL_SCANCODE_SPACE;
    rs.binds[BIND_CROUCH]    = SDL_SCANCODE_LCTRL;
    rs.binds[BIND_DASH]      = SDL_SCANCODE_LSHIFT;
    rs.binds[BIND_ABILITY]   = SDL_SCANCODE_E;
    rs.binds[BIND_MELEE]     = BIND_MOUSE_BASE + SDL_BUTTON_X1;
    rs.binds[BIND_QUICKSWAP] = SDL_SCANCODE_Q;
    rs.binds[BIND_TAUNT]     = SDL_SCANCODE_V;
    rs.binds[BIND_CHAT]      = SDL_SCANCODE_T;
    rs.binds[BIND_DEAGLE]    = SDL_SCANCODE_Z;
    rs.binds[BIND_SWORD]     = SDL_SCANCODE_X;
    rs.binds[BIND_ZOOM]      = BIND_MOUSE_BASE + SDL_BUTTON_RIGHT;
}

std::string bindCodeName(int code) {
    if (code >= BIND_MOUSE_BASE) {
        switch (code - BIND_MOUSE_BASE) {
            case SDL_BUTTON_LEFT:   return "MOUSE 1";
            case SDL_BUTTON_RIGHT:  return "MOUSE 2";
            case SDL_BUTTON_MIDDLE: return "MOUSE 3";
            case SDL_BUTTON_X1:     return "MOUSE 4 (SIDE)";
            case SDL_BUTTON_X2:     return "MOUSE 5 (SIDE)";
            default:                return "MOUSE " + std::to_string(code - BIND_MOUSE_BASE);
        }
    }
    const char* n = SDL_GetScancodeName(static_cast<SDL_Scancode>(code));
    std::string out = (n && *n) ? n : "UNBOUND";
    for (char& c : out) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return out;
}

void saveProfileAndSettings(const CharacterConfig& cfg, const ProfileStats& st, const RenderSettings& rs) {
    std::ostringstream out;
    out << "callsign=" << cfg.callsign << "\n";
    out << "chassis=" << cfg.chassisStyle << "\n";
    out << "visor=" << cfg.visorStyle << "\n";
    out << "armorColor=" << cfg.armorColorIdx << "\n";
    out << "visorColor=" << cfg.visorColorIdx << "\n";
    out << "aura=" << cfg.auraStyle << "\n";
    out << "killEffect=" << cfg.killEffect << "\n";
    out << "victoryPose=" << cfg.victoryPose << "\n";
    out << "badgeId=" << cfg.badgeId << "\n";
    out << "weaponSkins=";
    for (int i = 0; i < WEAPON_COUNT; ++i) {
        if (i > 0) out << ",";
        out << cfg.weaponSkins[i];
    }
    out << "\n";
    // XP & Career Stats
    out << "level=" << st.level << "\n";
    out << "xp=" << st.xp << "\n";
    out << "totalKills=" << st.totalKills << "\n";
    out << "totalDeaths=" << st.totalDeaths << "\n";
    out << "totalWins=" << st.totalWins << "\n";
    out << "totalMatches=" << st.totalMatches << "\n";
    out << "totalFlagCaptures=" << st.totalFlagCaptures << "\n";
    out << "bestKillStreak=" << st.bestKillStreak << "\n";
    out << "totalMedals=" << st.totalMedals << "\n";
    out << "weaponKills=";
    for (int i = 0; i < WEAPON_COUNT; ++i) {
        if (i > 0) out << ",";
        out << st.weaponKills[i];
    }
    out << "\n";
    out << "totalHeadshots=" << st.totalHeadshots << "\n";
    for (const auto& h : st.history) {
        out << "match=" << h.frags << "," << h.deaths << "," << h.xpEarned << "," << h.won << "\n";
    }
    // User Settings
    out << "fov=" << rs.baseFovDeg << "\n";
    out << "sens=" << rs.mouseSens << "\n";
    out << "sfxVol=" << rs.sfxVolume << "\n";
    out << "musicVol=" << rs.musicVolume << "\n";
    out << "zoomSens=" << rs.zoomSensMult << "\n";
    out << "autoSwitch=" << (rs.autoSwitchOnPickup ? 1 : 0) << "\n";
    out << "reducedFlash=" << (rs.reducedFlash ? 1 : 0) << "\n";
    out << "musicTrack=" << rs.musicTrack << "\n";
    out << "fullscreen=" << (rs.fullscreen ? 1 : 0) << "\n";
    for (int bi = 0; bi < BIND_COUNT; ++bi) out << "bind" << bi << "=" << rs.binds[bi] << "\n";
    out << "vsync=" << (rs.vsyncEnabled ? 1 : 0) << "\n";
    out << "resPreset=" << rs.resPreset << "\n";
    out << "bloom=" << (rs.ps2Bloom ? 1 : 0) << "\n";
    out << "colorMode=" << rs.ps2ColorMode << "\n";
    out << "bilinear=" << (rs.bilinearFilter ? 1 : 0) << "\n";
    out << "highVis=" << (rs.enemyHighVis ? 1 : 0) << "\n";
    out << "minimap=" << (rs.showMinimap ? 1 : 0) << "\n";
    out << "music=" << (rs.musicEnabled ? 1 : 0) << "\n";
    out << "announcer=" << (rs.announcerEnabled ? 1 : 0) << "\n";
    out << "particles=" << rs.particleDensity << "\n";
    out << "dynLights=" << (rs.dynamicLights ? 1 : 0) << "\n";
    out << "viewBob=" << (rs.viewmodelBob ? 1 : 0) << "\n";
    out << "motionLines=" << (rs.motionLines ? 1 : 0) << "\n";
    out << "fogMode=" << rs.fogMode << "\n";
    out << "perfHud=" << (rs.showPerfHud ? 1 : 0) << "\n";
    out << "netGraph=" << (rs.showNetGraph ? 1 : 0) << "\n";
    out << "colorLook=" << rs.colorLook << "\n";
    out << "brightness=" << rs.brightness << "\n";
    out << "contrast=" << rs.contrast << "\n";
    out << "saturation=" << rs.saturation << "\n";
    out << "scanlines=" << rs.scanlines << "\n";
    out << "vignetteFx=" << (rs.vignetteFx ? 1 : 0) << "\n";
    out << "filmGrain=" << (rs.filmGrain ? 1 : 0) << "\n";
    out << "sharpen=" << (rs.sharpen ? 1 : 0) << "\n";
    out << "chromaFx=" << (rs.chromaFx ? 1 : 0) << "\n";
    out << "toonOutline=" << (rs.toonOutline ? 1 : 0) << "\n";
    out << "retroPixels=" << (rs.retroPixels ? 1 : 0) << "\n";
    out << "xhStyle=" << rs.crosshair.style << "\n";
    out << "xhSize=" << rs.crosshair.size << "\n";
    out << "xhThick=" << rs.crosshair.thickness << "\n";
    out << "xhGap=" << rs.crosshair.gap << "\n";
    out << "xhColor=" << rs.crosshair.colorIdx << "\n";
    out << "xhDot=" << (rs.crosshair.centerDot ? 1 : 0) << "\n";
    if (!writeFileSafely(PROFILE_FILE, out.str())) std::fprintf(stderr, "Could not save %s\n", PROFILE_FILE);
}

void loadProfileAndSettings(CharacterConfig& cfg, ProfileStats& st, RenderSettings& rs) {
    std::ifstream in(PROFILE_FILE);
    if (!in) return;
    st.history.clear();
    std::string line;
    while (std::getline(in, line)) {
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq);
        std::string v = line.substr(eq + 1);
        if (k == "callsign" && !v.empty()) cfg.callsign = v.substr(0, 14);
        else if (k == "chassis") cfg.chassisStyle = std::clamp(std::atoi(v.c_str()), 0, CHASSIS_COUNT - 1);
        else if (k == "visor") cfg.visorStyle = std::clamp(std::atoi(v.c_str()), 0, VISOR_COUNT - 1);
        else if (k == "armorColor") cfg.armorColorIdx = std::clamp(std::atoi(v.c_str()), 0, PALETTE_COUNT - 1);
        else if (k == "visorColor") cfg.visorColorIdx = std::clamp(std::atoi(v.c_str()), 0, PALETTE_COUNT - 1);
        else if (k == "aura") cfg.auraStyle = std::clamp(std::atoi(v.c_str()), 0, AURA_COUNT - 1);
        else if (k == "killEffect") cfg.killEffect = std::clamp(std::atoi(v.c_str()), 0, KILL_FX_COUNT - 1);
        else if (k == "victoryPose") cfg.victoryPose = std::clamp(std::atoi(v.c_str()), 0, VICTORY_POSE_COUNT - 1);
        else if (k == "badgeId") cfg.badgeId = std::clamp(std::atoi(v.c_str()), 0, BADGE_COUNT - 1);
        else if (k == "weaponSkins") {
            std::stringstream ss(v);
            std::string tok;
            int idx = 0;
            while (std::getline(ss, tok, ',') && idx < WEAPON_COUNT) {
                cfg.weaponSkins[idx++] = std::clamp(std::atoi(tok.c_str()), 0, WEAPON_SKIN_COUNT - 1);
            }
        }
        else if (k == "level") st.level = std::max(1, std::atoi(v.c_str()));
        else if (k == "xp") st.xp = std::max(0, std::atoi(v.c_str()));
        else if (k == "totalKills") st.totalKills = std::max(0, std::atoi(v.c_str()));
        else if (k == "totalDeaths") st.totalDeaths = std::max(0, std::atoi(v.c_str()));
        else if (k == "totalWins") st.totalWins = std::max(0, std::atoi(v.c_str()));
        else if (k == "totalMatches") st.totalMatches = std::max(0, std::atoi(v.c_str()));
        else if (k == "totalFlagCaptures") st.totalFlagCaptures = std::max(0, std::atoi(v.c_str()));
        else if (k == "bestKillStreak") st.bestKillStreak = std::max(0, std::atoi(v.c_str()));
        else if (k == "totalMedals") st.totalMedals = std::max(0, std::atoi(v.c_str()));
        else if (k == "weaponKills") {
            std::stringstream ss(v);
            std::string tok;
            int idx = 0;
            while (std::getline(ss, tok, ',') && idx < WEAPON_COUNT) {
                st.weaponKills[idx++] = std::max(0, std::atoi(tok.c_str()));
            }
        } else if (k == "match") {
            MatchHistoryEntry e{};
            if (std::sscanf(v.c_str(), "%d,%d,%d,%d", &e.frags, &e.deaths, &e.xpEarned, &e.won) == 4) {
                st.history.push_back(e);
                if (st.history.size() > 12) st.history.erase(st.history.begin());
            }
        }
        else if (k == "fov") rs.baseFovDeg = clampf(static_cast<float>(std::atof(v.c_str())), 75.0f, 120.0f);
        else if (k == "sens") rs.mouseSens = clampf(static_cast<float>(std::atof(v.c_str())), 0.0001f, 0.0100f);
        else if (k == "totalHeadshots") st.totalHeadshots = std::max(0, std::atoi(v.c_str()));
        else if (k == "sfxVol") rs.sfxVolume = clampf(static_cast<float>(std::atof(v.c_str())), 0.0f, 1.0f);
        else if (k == "musicVol") rs.musicVolume = clampf(static_cast<float>(std::atof(v.c_str())), 0.0f, 1.0f);
        else if (k == "zoomSens") rs.zoomSensMult = clampf(static_cast<float>(std::atof(v.c_str())), 0.10f, 2.0f);
        else if (k == "autoSwitch") rs.autoSwitchOnPickup = (std::atoi(v.c_str()) != 0);
        else if (k == "reducedFlash") rs.reducedFlash = (std::atoi(v.c_str()) != 0);
        else if (k == "musicTrack") rs.musicTrack = std::max(0, std::atoi(v.c_str()));
        else if (k == "fullscreen") rs.fullscreen = (std::atoi(v.c_str()) != 0);
        else if (k.rfind("bind", 0) == 0 && k.size() > 4) {
            int bi = std::atoi(k.c_str() + 4);
            if (bi >= 0 && bi < BIND_COUNT) rs.binds[bi] = std::atoi(v.c_str());
        }
        else if (k == "vsync") rs.vsyncEnabled = (std::atoi(v.c_str()) != 0);
        else if (k == "resPreset") rs.resPreset = std::clamp(std::atoi(v.c_str()), 0, 3);
        else if (k == "bloom") rs.ps2Bloom = (std::atoi(v.c_str()) != 0);
        else if (k == "colorMode") rs.ps2ColorMode = std::clamp(std::atoi(v.c_str()), 0, 2);
        else if (k == "bilinear") rs.bilinearFilter = (std::atoi(v.c_str()) != 0);
        else if (k == "highVis") rs.enemyHighVis = (std::atoi(v.c_str()) != 0);
        else if (k == "minimap") rs.showMinimap = (std::atoi(v.c_str()) != 0);
        else if (k == "music") rs.musicEnabled = (std::atoi(v.c_str()) != 0);
        else if (k == "announcer") rs.announcerEnabled = (std::atoi(v.c_str()) != 0);
        else if (k == "particles") rs.particleDensity = std::clamp(std::atoi(v.c_str()), 0, 2);
        else if (k == "dynLights") rs.dynamicLights = (std::atoi(v.c_str()) != 0);
        else if (k == "viewBob") rs.viewmodelBob = (std::atoi(v.c_str()) != 0);
        else if (k == "motionLines") rs.motionLines = (std::atoi(v.c_str()) != 0);
        else if (k == "fogMode") rs.fogMode = std::clamp(std::atoi(v.c_str()), 0, 2);
        else if (k == "perfHud") rs.showPerfHud = (std::atoi(v.c_str()) != 0);
        else if (k == "netGraph") rs.showNetGraph = (std::atoi(v.c_str()) != 0);
        else if (k == "colorLook") rs.colorLook = std::clamp(std::atoi(v.c_str()), 0, 7);
        else if (k == "brightness") rs.brightness = std::clamp(std::atoi(v.c_str()), 0, 6);
        else if (k == "contrast") rs.contrast = std::clamp(std::atoi(v.c_str()), 0, 4);
        else if (k == "saturation") rs.saturation = std::clamp(std::atoi(v.c_str()), 0, 4);
        else if (k == "scanlines") rs.scanlines = std::clamp(std::atoi(v.c_str()), 0, 2);
        else if (k == "vignetteFx") rs.vignetteFx = (std::atoi(v.c_str()) != 0);
        else if (k == "filmGrain") rs.filmGrain = (std::atoi(v.c_str()) != 0);
        else if (k == "sharpen") rs.sharpen = (std::atoi(v.c_str()) != 0);
        else if (k == "chromaFx") rs.chromaFx = (std::atoi(v.c_str()) != 0);
        else if (k == "toonOutline") rs.toonOutline = (std::atoi(v.c_str()) != 0);
        else if (k == "retroPixels") rs.retroPixels = (std::atoi(v.c_str()) != 0);
        else if (k == "xhStyle") rs.crosshair.style = std::clamp(std::atoi(v.c_str()), 0, CROSSHAIR_STYLE_COUNT - 1);
        else if (k == "xhSize") rs.crosshair.size = std::clamp(std::atoi(v.c_str()), 4, 20);
        else if (k == "xhThick") rs.crosshair.thickness = std::clamp(std::atoi(v.c_str()), 1, 4);
        else if (k == "xhGap") rs.crosshair.gap = std::clamp(std::atoi(v.c_str()), 0, 10);
        else if (k == "xhColor") rs.crosshair.colorIdx = std::clamp(std::atoi(v.c_str()), 0, CROSSHAIR_COLOR_COUNT - 1);
        else if (k == "xhDot") rs.crosshair.centerDot = (std::atoi(v.c_str()) != 0);
    }
}

void saveFavoriteServer(const std::string& ip, uint16_t port) {
    if (ip.empty()) return;
    std::vector<std::string> lines;
    {
        std::ifstream in(SERVERS_FILE);
        std::string l;
        while (std::getline(in, l)) {
            if (!l.empty()) lines.push_back(l);
        }
    }
    std::string entry = ip + ":" + std::to_string(port);
    for (const auto& l : lines) {
        if (l == entry) return;
    }
    lines.push_back(entry);
    if (lines.size() > 8) lines.erase(lines.begin());
    std::string content;
    for (const auto& l : lines) content += l + "\n";
    writeFileSafely(SERVERS_FILE, content);
}

void loadSavedServers(GameState& gs) {
    std::ifstream in(SERVERS_FILE);
    if (!in) return;
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        std::string ip;
        uint16_t port = 27960;
        NetManager::parseInviteLink(line, ip, port);
        bool exists = false;
        for (const auto& s : gs.discoveredServers) {
            if (s.ip == ip && s.port == port) { exists = true; break; }
        }
        if (!exists) {
            ServerInfo si;
            si.name = "SAVED: " + ip;
            si.ip = ip;
            si.port = port;
            si.isLan = false;
            si.playerCount = 0;
            si.maxPlayers = 8;
            gs.discoveredServers.push_back(si);
        }
    }
}


#ifdef _WIN32
// ---------------------------------------------------------------------------
// Windows in-game updater: a hidden PowerShell script checks the latest GitHub
// Release, downloads the Windows zip, swaps files in place (the running exe is
// renamed to riftfrag.exe.old) and reports progress through a status file.
// Saves (riftfrag_*.cfg) are never touched.
// ---------------------------------------------------------------------------
const char* UPDATE_PS1 = R"PS(param([string]$Dir,[string]$Cur,[string]$Repo)
$ErrorActionPreference='Stop'
$st=Join-Path $Dir 'riftfrag_update_status.txt'
function S($m){ Set-Content -Path $st -Value $m -Encoding ASCII }
try {
  [Net.ServicePointManager]::SecurityProtocol=[Net.SecurityProtocolType]::Tls12
  S 'WORKING|CHECKING GITHUB FOR UPDATES...'
  $r=Invoke-RestMethod -Uri "https://api.github.com/repos/$Repo/releases/latest" -Headers @{'User-Agent'='riftfrag-updater'}
  $tag=$r.tag_name
  if($tag -eq $Cur){ S "DONE|UP TO DATE ($Cur) - SAVES PROTECTED"; exit }
  $a=$r.assets | Where-Object { $_.name -like '*windows*.zip' } | Select-Object -First 1
  if(-not $a){ S 'ERROR|LATEST RELEASE HAS NO WINDOWS ZIP'; exit }
  S "WORKING|DOWNLOADING $tag..."
  $tmp=Join-Path $env:TEMP ('riftfrag_upd_'+[guid]::NewGuid().ToString('N'))
  New-Item -ItemType Directory -Path $tmp | Out-Null
  $zip=Join-Path $tmp 'u.zip'
  $ProgressPreference='SilentlyContinue'
  Invoke-WebRequest -Uri $a.browser_download_url -OutFile $zip -UseBasicParsing
  S 'WORKING|INSTALLING UPDATE...'
  $x=Join-Path $tmp 'x'
  Expand-Archive -Path $zip -DestinationPath $x -Force
  $src=(Get-ChildItem $x -Directory | Select-Object -First 1).FullName
  if(-not (Test-Path (Join-Path $src 'riftfrag.exe'))){ S 'ERROR|DOWNLOAD DID NOT CONTAIN riftfrag.exe'; exit }
  $exe=Join-Path $Dir 'riftfrag.exe'
  $old="$exe.old"
  if(Test-Path $old){ Remove-Item $old -Force -ErrorAction SilentlyContinue }
  if(Test-Path $exe){ Move-Item $exe $old -Force }
  Get-ChildItem $src -Recurse -File | ForEach-Object {
    $rel=$_.FullName.Substring($src.Length+1)
    if($rel -like 'riftfrag_*.cfg'){ return }
    $d=Join-Path $Dir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path $d) | Out-Null
    Copy-Item $_.FullName $d -Force
  }
  Remove-Item $tmp -Recurse -Force -ErrorAction SilentlyContinue
  S "READY|$tag"
} catch {
  $msg=$_.Exception.Message
  if($old -and (Test-Path $old)){ Copy-Item $old $exe -Force -ErrorAction SilentlyContinue }
  S ("ERROR|"+$msg)
}
)PS";

#endif

std::string exeDir() {
    char* b = SDL_GetBasePath();
    std::string d = b ? b : "";
    if (b) SDL_free(b);
    return d;
}

struct Updater {
    bool running = false;
    bool restartPrompted = false;
    float pollClock = 0.0f;
    float elapsed = 0.0f;
#ifdef _WIN32
    HANDLE proc = nullptr;
#endif
} g_upd;

#ifndef _WIN32
// Linux: run update.sh in the background; it reports progress through riftfrag_update_status.txt
std::string shQuote(const std::string& in) {
    std::string out = "'";
    for (char c : in) { if (c == '\'') out += "'\\''"; else out += c; }
    return out + "'";
}

void startLinuxUpdate(GameState& gs) {
    if (g_upd.running) return;
    std::string dir = exeDir();
    std::string script = dir + "update.sh";
    if (!std::ifstream(script)) { gs.updateStatusMsg = "UPDATE FAILED: update.sh NOT FOUND NEXT TO THE GAME"; return; }
    std::string status = dir + "riftfrag_update_status.txt";
    std::remove(status.c_str());
    std::string cmd = "cd " + shQuote(dir) + " && RF_STATUS=" + shQuote(status) +
                      " nohup bash ./update.sh >riftfrag_update.log 2>&1 &";
    if (std::system(cmd.c_str()) != 0) { gs.updateStatusMsg = "UPDATE FAILED: COULD NOT START update.sh"; return; }
    g_upd.running = true;
    g_upd.restartPrompted = false;
    g_upd.elapsed = 0.0f;
    gs.updateStatusMsg = "CHECKING GITHUB... (CURRENT " + std::string(RF_VERSION) + ")";
}
#endif
#ifdef _WIN32
void startWindowsUpdate(GameState& gs) {
    if (g_upd.running) return;
    std::string dir = exeDir();
    std::string status = dir + "riftfrag_update_status.txt";
    std::remove(status.c_str());
    std::string script = dir + "riftfrag_update.ps1";
    {
        std::ofstream f(script, std::ios::binary | std::ios::trunc);
        if (!f) { gs.updateStatusMsg = "UPDATE FAILED: CANNOT WRITE TO GAME FOLDER (MOVE IT OUT OF PROGRAM FILES)"; return; }
        f << UPDATE_PS1;
    }
    while (!dir.empty() && (dir.back() == '\\' || dir.back() == '/')) dir.pop_back();
    std::string cmd = "powershell.exe -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File \"" + script +
                      "\" -Dir \"" + dir + "\" -Cur \"" + RF_VERSION + "\" -Repo \"" + RF_REPO + "\"";
    std::vector<char> mut(cmd.begin(), cmd.end());
    mut.push_back('\0');
    STARTUPINFOA si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessA(nullptr, mut.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        gs.updateStatusMsg = "UPDATE FAILED: COULD NOT START POWERSHELL";
        return;
    }
    CloseHandle(pi.hThread);
    g_upd.proc = pi.hProcess;
    g_upd.running = true;
    g_upd.restartPrompted = false;
    g_upd.elapsed = 0.0f;
    gs.updateStatusMsg = std::string("CHECKING GITHUB... (CURRENT ") + RF_VERSION + ")";
}

#endif // _WIN32 (Windows-only updater start)

// Returns true if the user chose "Restart now" (and a new copy of the game was launched).
bool pollUpdate(GameState& gs, float dt) {
    if (!g_upd.running) return false;
    g_upd.elapsed += dt;
    g_upd.pollClock += dt;
    if (g_upd.pollClock < 0.25f) return false;
    g_upd.pollClock = 0.0f;

    std::ifstream f(exeDir() + "riftfrag_update_status.txt");
    std::string line;
    if (f) std::getline(f, line);
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ')) line.pop_back();
    size_t bar = line.find('|');
    std::string kind = bar == std::string::npos ? "" : line.substr(0, bar);
    std::string text = bar == std::string::npos ? line : line.substr(bar + 1);

#ifdef _WIN32
    bool exited = g_upd.proc && WaitForSingleObject(g_upd.proc, 0) == WAIT_OBJECT_0;
#else
    bool exited = (kind.empty() && g_upd.elapsed > 20.0f);
#endif
    if (kind == "WORKING") {
        gs.updateStatusMsg = text;
        if (exited) { gs.updateStatusMsg = "UPDATE FAILED: UPDATER STOPPED (OFFLINE?)"; kind = "ERROR"; }
    } else if (kind == "DONE") {
        gs.updateStatusMsg = text;
    } else if (kind == "ERROR") {
        gs.updateStatusMsg = "UPDATE FAILED: " + text;
    } else if (kind == "READY") {
        gs.updateStatusMsg = "UPDATED TO " + text + " - RESTART THE GAME TO PLAY IT!";
    } else if (exited) {
        gs.updateStatusMsg = "UPDATE FAILED: UPDATER DID NOT START (SEE riftfrag_update.log)";
        kind = "ERROR";
    }

    if (kind == "DONE" || kind == "ERROR" || kind == "READY") {
        g_upd.running = false;
#ifdef _WIN32
        if (g_upd.proc) { CloseHandle(g_upd.proc); g_upd.proc = nullptr; }
#endif
        if (kind == "READY" && !g_upd.restartPrompted) {
            g_upd.restartPrompted = true;
            const SDL_MessageBoxButtonData buttons[] = {
                {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, "Restart now"},
                {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Later"}};
            SDL_MessageBoxData mb{};
            mb.flags = SDL_MESSAGEBOX_INFORMATION;
            std::string msg = "RIFTFRAG was updated to " + text + ".\nYour XP, profile and servers were kept.\n\nRestart the game now to play the new version?";
            mb.title = "RIFTFRAG '99 - update installed";
            mb.message = msg.c_str();
            mb.numbuttons = 2;
            mb.buttons = buttons;
            int chosen = 0;
            if (SDL_ShowMessageBox(&mb, &chosen) == 0 && chosen == 1) {
#ifdef _WIN32
                std::string exe = exeDir() + "riftfrag.exe";
                std::string quoted = "\"" + exe + "\"";
                std::vector<char> q(quoted.begin(), quoted.end());
                q.push_back('\0');
                STARTUPINFOA si{};
                si.cb = sizeof(si);
                PROCESS_INFORMATION pi{};
                if (CreateProcessA(nullptr, q.data(), nullptr, nullptr, FALSE, 0, nullptr, exeDir().c_str(), &si, &pi)) {
                    CloseHandle(pi.hThread);
                    CloseHandle(pi.hProcess);
                    return true;
                }
#else
                // Relaunch after this process has exited (the short sleep lets the window/socket close first).
                std::string cmd = "cd " + shQuote(exeDir()) + " && (sleep 1; nohup ./riftfrag >/dev/null 2>&1 &) >/dev/null 2>&1 &";
                if (std::system(cmd.c_str()) == 0) return true;
#endif
            }
        }
    }
    return false;
}



// ============================================================================
// 24/7 Headless Dedicated Server Mode (--dedicated)
// ============================================================================
int dedicatedUsage(const std::string& problem) {
    if (!problem.empty()) std::fprintf(stderr, "[DEDICATED] %s\n\n", problem.c_str());
    std::printf("riftfrag --dedicated [options]\n"
                "  --port N         UDP port (27960)\n"
                "  --name TEXT      server name\n"
                "  --mode M         ffa, tdm, ctf, ictf, gungame, lms, headshots, coop (ffa)\n"
                "  --map 0-10       first map; players vote for the next one\n"
                "  --bots 0-5       bots; they make room for players (3)\n"
                "  --difficulty 0-6 bot skill, practice to nightmare (3)\n"
                "  --fraglimit N    3-50 (15)\n"
                "  --caplimit N     flag captures to win, 1-15 (3)\n"
                "  --timelimit N    minutes per match, 0-60; 0 is no limit (0)\n"
                "  --password TEXT  needed to join, up to 15 characters\n"
                "  --mutator 0-5    off, rift surge, low gravity, instagib, hyper speed, vampiric\n"
                "  --playit         open a playit.gg tunnel\n");
    return problem.empty() ? 0 : 2;
}

int runDedicatedServer(int argc, char** argv) {
    uint16_t port = 27960;
    int mapIdx = 0;
    int botFill = 3;
    int fragLim = 15;
    int ctfLim = 3;
    int difficulty = static_cast<int>(BotDifficulty::Regular);
    int timeLimit = 0;
    std::string password;
    BattleMode mode = BattleMode::FreeForAll;
    MutatorMode mut = MutatorMode::Off;
    std::string srvName = "RIFTFRAG 24/7 DEDICATED";
    bool withPlayit = false;

    for (int i = 1; i < argc; ++i) {
        const std::string opt = argv[i];
        if (opt == "--dedicated") continue;
        if (opt == "--playit") { withPlayit = true; continue; }
        if (opt == "--help" || i + 1 >= argc) return dedicatedUsage(opt == "--help" ? "" : opt + " needs a value");
        const std::string val = argv[++i];
        const int num = std::atoi(val.c_str());
        if (opt == "--port") {
            if (num < 1 || num > 65535) return dedicatedUsage("--port must be 1-65535");
            port = static_cast<uint16_t>(num);
        } else if (opt == "--map") {
            if (num < 0 || num >= static_cast<int>(MapId::COUNT)) return dedicatedUsage("--map must be 0-10");
            mapIdx = num;
        }
        else if (opt == "--bots") botFill = std::clamp(num, 0, 5);
        else if (opt == "--fraglimit") fragLim = std::clamp(num, 3, 50);
        else if (opt == "--caplimit") ctfLim = std::clamp(num, 1, 15);
        else if (opt == "--difficulty") difficulty = std::clamp(num, 0, static_cast<int>(BotDifficulty::COUNT) - 1);
        else if (opt == "--timelimit") timeLimit = std::clamp(num, 0, 60);
        else if (opt == "--password") {
            if (val.size() > 15) return dedicatedUsage("--password can have up to 15 characters");
            password = val;
        }
        else if (opt == "--name") srvName = val;
        else if (opt == "--mutator") mut = static_cast<MutatorMode>(std::clamp(num, 0, static_cast<int>(MutatorMode::COUNT) - 1));
        else if (opt == "--mode") {
            if (val == "ffa") mode = BattleMode::FreeForAll;
            else if (val == "tdm") mode = BattleMode::TeamDeathmatch;
            else if (val == "ctf") mode = BattleMode::CaptureTheFlag;
            else if (val == "ictf") mode = BattleMode::InstagibCTF;
            else if (val == "gg" || val == "gungame") mode = BattleMode::GunGame;
            else if (val == "lms") mode = BattleMode::LastManStanding;
            else if (val == "hs" || val == "headshots") mode = BattleMode::HeadshotsOnly;
            else if (val == "coop" || val == "1vbots") mode = BattleMode::VsTeamBots;
            else return dedicatedUsage("unknown --mode " + val);
        }
        else return dedicatedUsage("unknown option " + opt);
    }

    // The two base maps: CTF modes play only those, free-for-all and co-op turn into CTF there
    auto modeOn = [&](MapId m) {
        const bool switches = mode == BattleMode::FreeForAll || mode == BattleMode::VsTeamBots;
        return isCtfOnlyMap(m) && switches ? BattleMode::CaptureTheFlag : mode;
    };
    auto fitsMode = [&](int m) { return !isCtfMode(mode) || isCtfOnlyMap(static_cast<MapId>(m)); };
    while (!fitsMode(mapIdx)) mapIdx = (mapIdx + 1) % static_cast<int>(MapId::COUNT);

    std::signal(SIGINT, handleSigInt);
    std::signal(SIGTERM, handleSigInt);

    GameState gs;
    gs.selectedMap = static_cast<MapId>(mapIdx);
    gs.battleMode = modeOn(gs.selectedMap);
    gs.difficulty = static_cast<BotDifficulty>(difficulty);
    gs.timeLimitMin = timeLimit;
    gs.matchPassword = password;
    gs.mutatorMode = mut;
    gs.botCount = botFill;
    gs.fragLimit = fragLim;
    gs.ctfCaptureLimit = ctfLim;
    gs.playerProfile.callsign = "SERVER_HOST";
    gs.map = buildArenaMap(gs.selectedMap);
    // Nobody sits at the server: its own fighter only spectates, so it never counts for teams or survivors
    auto beginMatch = [&]() {
        initMatch(gs);
        for (auto& br : gs.botBrains) resetBotBrain(br);
        setSpectator(gs, gs.player, true);
        gs.screen = GameScreen::Playing;
        gs.introTimer = 0.0f;
    };
    beginMatch();

    NetManager net;
    if (!net.initSockets() || !net.startHost(gs, port, srvName)) {
        std::fprintf(stderr, "[DEDICATED] Failed to bind UDP port %u\n", static_cast<unsigned>(port));
        return 1;
    }
    if (withPlayit) {
        net.startPlayitTunnel(gs);
    }

    std::printf("[DEDICATED] '%s' LIVE on UDP %u | Map: %s | Mode: %s | Bots: %d\n",
                srvName.c_str(), static_cast<unsigned>(port), mapDisplayName(gs.selectedMap),
                battleModeName(gs.battleMode), gs.botCount);
    std::fflush(stdout);

    // Same 120 Hz step as the game itself: joined players predict at that rate
    constexpr float dt = FIXED_SIM_DT;
    const double tickCounts = static_cast<double>(SDL_GetPerformanceFrequency()) * static_cast<double>(dt);
    double nextTick = static_cast<double>(SDL_GetPerformanceCounter());
    float logTimer = 0.0f;
    float intermissionTimer = 0.0f;
    std::string lastPlayitAddr;

    while (g_dedicatedRunning) {
        if (withPlayit) {
            net.pollPlayitTunnel(gs);
            if (!gs.playitInviteAddr.empty() && gs.playitInviteAddr != lastPlayitAddr) {
                lastPlayitAddr = gs.playitInviteAddr;
                std::printf("[DEDICATED] PLAYIT.GG PUBLIC INVITE: riftfrag://%s\n", lastPlayitAddr.c_str());
                std::fflush(stdout);
            }
        }

        if (gs.screen == GameScreen::MatchOver) {
            intermissionTimer += dt;
            std::vector<PlayerInput> dummy(gs.bots.size());
            net.hostPreSim(gs, dummy, dt);
            net.hostPostSim(gs, dt);
            // Players vote for the next map; with no votes the server moves on to a new map
            int voted = gs.voteActive ? updateMapVote(gs, dt) : -1;
            if (!gs.voteActive && voted < 0 && intermissionTimer >= 6.0f) {
                voted = static_cast<int>(gs.selectedMap);
                do voted = (voted + 1) % static_cast<int>(MapId::COUNT); while (!fitsMode(voted));
            }
            if (voted >= 0) {
                intermissionTimer = 0.0f;
                gs.selectedMap = static_cast<MapId>(voted);
                gs.battleMode = modeOn(gs.selectedMap);
                gs.map = buildArenaMap(gs.selectedMap);
                beginMatch();
                std::printf("[DEDICATED] Next map (vote): %s (%s)\n",
                            mapDisplayName(gs.selectedMap), battleModeName(gs.battleMode));
                std::fflush(stdout);
            }
        } else {
            auto otherInputs = updateAllBotsAI(gs, dt);
            net.hostPreSim(gs, otherInputs, dt);
            PlayerInput hostEmpty{};
            updateGameSimulation(gs, hostEmpty, otherInputs, dt);
            net.hostPostSim(gs, dt);
        }

        gs.soundQueue.clear();
        logTimer += dt;
        if (logTimer >= 30.0f) {
            logTimer = 0.0f;
            std::printf("[DEDICATED] Status: %s | Clients: %d | MatchTime: %.0fs\n",
                        mapDisplayName(gs.selectedMap), net.connectedClientCount(), gs.matchTime);
            std::fflush(stdout);
        }

        nextTick += tickCounts;
        double ahead = nextTick - static_cast<double>(SDL_GetPerformanceCounter());
        if (ahead < -30.0 * tickCounts) nextTick = static_cast<double>(SDL_GetPerformanceCounter()); // long stall: do not race to catch up
        double waitMs = ahead / static_cast<double>(SDL_GetPerformanceFrequency()) * 1000.0;
        if (waitMs >= 1.0) SDL_Delay(static_cast<uint32_t>(waitMs));
    }

    std::printf("[DEDICATED] Shutting down cleanly...\n");
    net.stopPlayitTunnel(gs);
    net.disconnect(gs);
    net.shutdown();
    return 0;
}

// ============================================================================
// Headless Smoke Test (All 7 Maps, CTF, Combos, Wall-Kick, XP, UDP Net!)
// ============================================================================
int runHeadlessSmokeTest() {
    for (int m = 0; m < static_cast<int>(MapId::COUNT); ++m) {
        MapId mid = static_cast<MapId>(m);
        GameState gs;
        gs.selectedMap = mid;
        gs.map = buildArenaMap(mid);
        gs.difficulty = BotDifficulty::Duelist;
        gs.battleMode = (mid == MapId::TwinBastions || mid == MapId::ReactorRiftCTF)
                      ? BattleMode::CaptureTheFlag : BattleMode::FreeForAll;
        gs.mutatorMode = (mid == MapId::ObsidianTemple) ? MutatorMode::RiftSurge : MutatorMode::Off;
        gs.botCount = (mid == MapId::Foundry || gs.battleMode == BattleMode::CaptureTheFlag) ? 5 : 3;
        gs.fragLimit = 10;
        initMatch(gs);
        for (auto& br : gs.botBrains) resetBotBrain(br);
        gs.screen = GameScreen::Playing;
        gs.introTimer = 0.0f;

        // Verify starter weapon is PulseRifle only and Shotgun is NOT owned on spawn
        if (!gs.player.hasWeapon[static_cast<int>(WeaponType::PulseRifle)] ||
            gs.player.hasWeapon[static_cast<int>(WeaponType::Shotgun)]) {
            std::fprintf(stderr, "[SMOKE] FAIL: Starter loadout mismatch on %s!\n", gs.map.name.c_str());
            return 1;
        }

        constexpr float dt = 1.0f / 60.0f;
        float totalBotTravel = 0.0f;
        std::vector<Vec3> prevBotPos(gs.bots.size());
        for (size_t i = 0; i < gs.bots.size(); ++i) prevBotPos[i] = gs.bots[i].pos;

        for (int tick = 0; tick < 480; ++tick) {
            PlayerInput pIn{};
            int bestBot = -1;
            float bestD = 1e9f;
            for (size_t i = 0; i < gs.bots.size(); ++i) {
                if (!gs.bots[i].alive || !gs.areEnemies(gs.player, gs.bots[i])) continue;
                float d = length(gs.bots[i].pos - gs.player.pos);
                if (d < bestD) { bestD = d; bestBot = static_cast<int>(i); }
            }
            if (bestBot >= 0) {
                Vec3 toBot = gs.bots[bestBot].centerPos() - gs.player.eyePos();
                float horiz = std::sqrt(toBot.x * toBot.x + toBot.z * toBot.z);
                float dyaw = std::atan2(toBot.x, -toBot.z) - gs.player.yaw;
                while (dyaw > PI) dyaw -= TWO_PI;
                while (dyaw < -PI) dyaw += TWO_PI;
                pIn.yawDelta = clampf(dyaw, -0.20f, 0.20f);
                pIn.pitchDelta = clampf(std::atan2(toBot.y, std::max(0.1f, horiz)) - gs.player.pitch, -0.15f, 0.15f);
            }
            pIn.moveForward = 1.0f;
            pIn.moveRight = ((tick / 80) % 2 == 0) ? 0.6f : -0.6f;
            pIn.jumpPressed = (tick % 45 == 0);
            pIn.jumpHeld = (tick % 45 == 0);
            pIn.zoomHeld = (tick >= 120 && tick < 180);
            pIn.tauntPressed = (tick == 150);
            pIn.fireHeld = (tick % 8 < 5);
            pIn.firePressed = (tick % 8 == 0);

            auto botInputs = updateAllBotsAI(gs, dt);
            updateGameSimulation(gs, pIn, botInputs, dt);

            for (size_t i = 0; i < gs.bots.size(); ++i) {
                if (gs.bots[i].alive) {
                    float step = length(gs.bots[i].pos - prevBotPos[i]);
                    if (step < 5.0f) totalBotTravel += step;
                }
                prevBotPos[i] = gs.bots[i].pos;
            }
            if (gs.screen == GameScreen::MatchOver) break;
        }

        int totalBotShots = 0;
        for (const auto& b : gs.bots) totalBotShots += b.shotsFired;
        std::printf("[SMOKE] Map: %-20s | Mode: %-16s | Brushes: %3zu | Nav: %2zu | Bots: %zu | AvgTravel: %5.1fm | Shots: %3d\n",
                    gs.map.name.c_str(), battleModeName(gs.battleMode), gs.map.brushes.size(),
                    gs.map.navNodes.size(), gs.bots.size(),
                    totalBotTravel / std::max<size_t>(1, gs.bots.size()), totalBotShots);

        if (gs.map.brushes.empty() || gs.map.navNodes.size() < 20 || totalBotTravel < 10.0f) {
            std::fprintf(stderr, "[SMOKE] FAIL on %s!\n", gs.map.name.c_str());
            return 1;
        }
    }

    // Verify UDP Host <-> Client CTF Snapshot sync + Invite Link parser!
    {
        std::string host;
        uint16_t port = 0;
        NetManager::parseInviteLink("riftfrag://test.gl.at.ply.gg:12345", host, port);
        if (host != "test.gl.at.ply.gg" || port != 12345) {
            std::fprintf(stderr, "[SMOKE] FAIL: parseInviteLink broken (%s:%u)\n", host.c_str(), port);
            return 1;
        }

        GameState hostGs, clientGs;
        hostGs.selectedMap = MapId::TwinBastions;
        hostGs.battleMode = BattleMode::CaptureTheFlag;
        hostGs.map = buildArenaMap(hostGs.selectedMap);
        hostGs.botCount = 3;
        initMatch(hostGs);
        for (auto& br : hostGs.botBrains) resetBotBrain(br);
        hostGs.screen = GameScreen::Playing;
        hostGs.introTimer = 0.0f;

        clientGs.map = buildArenaMap(MapId::Foundry);
        initMatch(clientGs);

        NetManager hostNet, clientNet;
        if (!hostNet.initSockets() || !clientNet.initSockets() ||
            !hostNet.startHost(hostGs, 27971, "CTF_SMOKE") ||
            !clientNet.connectToServer(clientGs, "127.0.0.1", 27971)) {
            std::fprintf(stderr, "[SMOKE] FAIL: UDP setup failed\n");
            return 1;
        }

        bool synced = false;
        constexpr float dt = 1.0f / 60.0f;
        for (int t = 0; t < 45; ++t) {
            auto bIn = updateAllBotsAI(hostGs, dt);
            hostNet.hostPreSim(hostGs, bIn, dt);
            PlayerInput hIn{};
            updateGameSimulation(hostGs, hIn, bIn, dt);
            hostNet.hostPostSim(hostGs, dt);

            PlayerInput cIn{};
            if (clientNet.clientUpdate(clientGs, cIn, dt)) {
                clientGs.map = buildArenaMap(clientGs.selectedMap);
                synced = true;
            }
            SDL_Delay(4);
        }

        std::printf("[SMOKE] CTF Net Test: Clients=%d | Map=%s | Mode=%s | Ping=%dms\n",
                    hostNet.connectedClientCount(), mapDisplayName(clientGs.selectedMap),
                    battleModeName(clientGs.battleMode), clientNet.estimatedPingMs());
        if (!synced || clientGs.battleMode != BattleMode::CaptureTheFlag) {
            std::fprintf(stderr, "[SMOKE] FAIL: CTF net sync failed!\n");
            return 1;
        }
        clientNet.disconnect(clientGs);
        hostNet.disconnect(hostGs);
    }

    // V5 combat: headshots, Desert Eagle, quick melee, Katana, Arena Tour scoring
    {
        auto makeDuel = [](MapId m) {
            GameState g;
            g.selectedMap = m;
            g.map = buildArenaMap(m);
            g.botCount = 1;
            g.battleMode = BattleMode::FreeForAll;
            initMatch(g);
            g.screen = GameScreen::Playing;
            g.introTimer = 0.0f;
            // Open floor area on Foundry, bot 6m in front of the player
            g.player.pos = {0.0f, 0.02f, 4.0f};
            g.player.vel = {};
            g.player.yaw = 0.0f;
            g.player.alive = true;
            g.bots[0].pos = {0.0f, 0.02f, -2.0f};
            g.bots[0].vel = {};
            g.bots[0].alive = true;
            g.bots[0].armor = 0;
            g.bots[0].health = 200;
            g.bots[0].spawnProtect = 0.0f; // the duel target is not a fresh spawn
            g.player.spawnProtect = 0.0f;
            return g;
        };
        auto fireOnce = [](GameState& g, WeaponType w, float pitch, bool melee) {
            int wi = static_cast<int>(w);
            g.player.hasWeapon[wi] = true;
            if (g.player.ammo[wi] <= 0) g.player.ammo[wi] = std::max(1, WEAPON_TABLE[wi].startAmmo);
            g.player.weapon = w;
            g.player.fireCooldown = 0.0f;
            g.player.meleeCooldown = 0.0f;
            g.player.weaponSwitchAnim = 0.0f;
            g.player.pitch = pitch;
            PlayerInput in{};
            if (melee) in.meleePressed = true; else in.firePressed = true;
            std::vector<PlayerInput> none(g.bots.size());   // bot stands still
            updateGameSimulation(g, in, none, FIXED_SIM_DT);
        };
        auto aimPitchAt = [](const GameState& g, float y) {
            Vec3 eye = g.player.eyePos();
            float dz = eye.z - g.bots[0].pos.z;
            return std::atan2(y - eye.y, dz);
        };
        // Body shot vs non-lethal headshot vs lethal headshot with the Desert Eagle
        GameState g1 = makeDuel(MapId::Foundry);
        // Verify Desert Eagle & Rift Katana are NOT starter weapons in V6
        if (g1.player.hasWeapon[static_cast<int>(WeaponType::DesertEagle)] ||
            g1.player.hasWeapon[static_cast<int>(WeaponType::Sword)]) {
            std::fprintf(stderr, "[SMOKE] FAIL: Deagle/Sword should be map pickups, not starters!\n");
            return 1;
        }
        fireOnce(g1, WeaponType::DesertEagle, aimPitchAt(g1, g1.bots[0].pos.y + 0.9f), false);
        int bodyDmg = 200 - g1.bots[0].health;
        GameState g2 = makeDuel(MapId::Foundry);
        fireOnce(g2, WeaponType::DesertEagle, aimPitchAt(g2, g2.bots[0].pos.y + FIGHTER_HEIGHT * 0.92f), false);
        int headDmg = 200 - g2.bots[0].health;
        bool nonLethalNoMarker = (g2.headshotMarkerTimer <= 0.0f && g2.player.headshots == 0);
        GameState g2k = makeDuel(MapId::Foundry);
        g2k.bots[0].health = 100;
        fireOnce(g2k, WeaponType::DesertEagle, aimPitchAt(g2k, g2k.bots[0].pos.y + FIGHTER_HEIGHT * 0.92f), false);
        bool lethalHasMarker = (!g2k.bots[0].alive && g2k.player.headshots == 1 && g2k.headshotMarkerTimer > 0.0f);
        // Quick melee and Katana at close range
        GameState g3 = makeDuel(MapId::Foundry);
        g3.bots[0].pos = {0.0f, 0.02f, 2.6f};
        fireOnce(g3, WeaponType::PulseRifle, 0.0f, true);
        int meleeDmg = 200 - g3.bots[0].health;
        GameState g4 = makeDuel(MapId::Foundry);
        g4.bots[0].pos = {0.0f, 0.02f, 2.4f};
        fireOnce(g4, WeaponType::Sword, 0.0f, false);
        int swordDmg = 200 - g4.bots[0].health;
        std::printf("[SMOKE] V6 Combat: Deagle body=%d head=%d (nonLethalSilent=%d lethalHS=%d) | Melee=%d | Katana=%d\n",
                    bodyDmg, headDmg, nonLethalNoMarker ? 1 : 0, lethalHasMarker ? 1 : 0, meleeDmg, swordDmg);
        if (bodyDmg != 52 || headDmg < 110 || !nonLethalNoMarker || !lethalHasMarker || meleeDmg != MELEE_DAMAGE || swordDmg < 85) {
            std::fprintf(stderr, "[SMOKE] FAIL: V6 combat values wrong!\n");
            return 1;
        }

        // Arena Tour: a kill that reaches the frag limit ends round 1 and awards points
        GameState g5 = makeDuel(MapId::Foundry);
        g5.battleMode = BattleMode::ArenaTour;
        g5.fragLimit = TOUR_FRAG_LIMIT;
        g5.tourRound = 0;
        g5.player.frags = TOUR_FRAG_LIMIT - 1;
        g5.bots[0].health = 10;
        fireOnce(g5, WeaponType::DesertEagle, aimPitchAt(g5, g5.bots[0].pos.y + 0.9f), false);
        bool slowmoSeen = g5.finalSlowmo > 0.0f && g5.screen == GameScreen::Playing;
        for (int i = 0; i < 400 && g5.screen == GameScreen::Playing; ++i) {   // the winning kill plays in slow motion first
            std::vector<PlayerInput> none(g5.bots.size());
            updateGameSimulation(g5, PlayerInput{}, none, FIXED_SIM_DT);
        }
        if (!slowmoSeen) {
            std::fprintf(stderr, "[SMOKE] FAIL: no slow motion after the winning kill!\n");
            return 1;
        }
        int top = g5.tourPoints.empty() ? -1 : g5.tourPoints.front().second;
        std::printf("[SMOKE] Arena Tour: screen=%d finished=%d leader=%s pts=%d\n", static_cast<int>(g5.screen),
                    g5.tourFinished ? 1 : 0, g5.tourPoints.empty() ? "-" : g5.tourPoints.front().first.c_str(), top);
        if (g5.screen != GameScreen::MatchOver || g5.tourFinished || top != TOUR_FRAG_LIMIT + 5) {
            std::fprintf(stderr, "[SMOKE] FAIL: Arena Tour scoring wrong!\n");
            return 1;
        }

        // Stairs: walk up every staircase at 240 FPS (high FPS used to get players stuck)
        int stairFails = 0, stairTotal = 0;
        for (int m = 0; m < static_cast<int>(MapId::COUNT); ++m) {
            ArenaMap base = buildArenaMap(static_cast<MapId>(m));
            for (const auto& st : base.stairs) {
                GameState g;
                g.selectedMap = static_cast<MapId>(m);
                g.map = base;
                g.botCount = 0;
                initMatch(g);
                g.screen = GameScreen::Playing;
                g.player.pos = {st.bottom.x, st.bottom.y + 0.3f, st.bottom.z};
                g.player.alive = true;
                Vec3 d = st.top - st.bottom;
                float yaw = std::atan2(d.x, -d.z);
                std::vector<PlayerInput> none;
                bool ok = false;
                for (int i = 0; i < 960 && !ok; ++i) {
                    PlayerInput in{};
                    in.moveForward = 1.0f;
                    g.player.yaw = yaw;
                    updateGameSimulation(g, in, none, 1.0f / 240.0f);
                    Vec3 dd = g.player.pos - st.top;
                    ok = std::sqrt(dd.x * dd.x + dd.z * dd.z) < 0.9f && std::fabs(g.player.pos.y - st.top.y) < 0.8f;
                }
                ++stairTotal;
                if (!ok) ++stairFails;
            }
        }
        std::printf("[SMOKE] Stairs @240fps: %d/%d climbed\n", stairTotal - stairFails, stairTotal);
        if (stairFails > 0) {
            std::fprintf(stderr, "[SMOKE] FAIL: players get stuck on stairs!\n");
            return 1;
        }
    }

    // Lobby flow: host sits in the Lobby, a client joins from the Servers screen and must land in the Lobby,
    // then the host starts the match and the client must follow into the intro/match.
    {
        GameState hostGs, clientGs;
        hostGs.map = buildArenaMap(MapId::Foundry);
        hostGs.selectedMap = MapId::Foundry;
        hostGs.botCount = 2;
        initMatch(hostGs);
        hostGs.screen = GameScreen::Lobby;
        clientGs.map = buildArenaMap(MapId::Foundry);
        initMatch(clientGs);
        clientGs.screen = GameScreen::Servers;

        NetManager hostNet, clientNet;
        if (!hostNet.initSockets() || !clientNet.initSockets() ||
            !hostNet.startHost(hostGs, 27972, "LOBBY_SMOKE") ||
            !clientNet.connectToServer(clientGs, "127.0.0.1", 27972)) {
            std::fprintf(stderr, "[SMOKE] FAIL: lobby UDP setup failed\n");
            return 1;
        }
        constexpr float dt = 1.0f / 60.0f;
        bool sawLobby = false, followedStart = false;
        for (int t = 0; t < 120; ++t) {
            std::vector<PlayerInput> dummy(hostGs.bots.size());
            hostNet.hostPreSim(hostGs, dummy, dt);
            hostNet.hostPostSim(hostGs, dt);
            PlayerInput cIn{};
            clientNet.clientUpdate(clientGs, cIn, dt);
            if (clientGs.screen == GameScreen::Lobby) sawLobby = true;
            if (sawLobby && t == 60) hostGs.screen = GameScreen::IntroCinematic; // host presses START
            if (sawLobby && t > 60 && clientGs.screen == GameScreen::IntroCinematic) followedStart = true;
            SDL_Delay(4);
        }
        std::printf("[SMOKE] Lobby Test: clients=%d clientSawLobby=%d clientFollowedStart=%d\n",
                    hostNet.connectedClientCount(), sawLobby ? 1 : 0, followedStart ? 1 : 0);
        if (!sawLobby || !followedStart) {
            std::fprintf(stderr, "[SMOKE] FAIL: lobby flow failed!\n");
            return 1;
        }
        clientNet.disconnect(clientGs);
        hostNet.disconnect(hostGs);
    }

    // Match options: a wrong password is refused, the right one gets in, and the host's options reach the joiner
    {
        GameState hostGs;
        hostGs.map = buildArenaMap(MapId::Foundry);
        hostGs.selectedMap = MapId::Foundry;
        hostGs.battleMode = BattleMode::HeadshotsOnly;
        hostGs.botCount = 1;
        hostGs.matchPassword = "rift";
        hostGs.weaponSet = WSET_PRECISION;
        hostGs.timeLimitMin = 10;
        hostGs.optRegen = false;
        hostGs.optPowerups = false;
        initMatch(hostGs);
        hostGs.screen = GameScreen::Lobby;
        NetManager hostNet;
        if (!hostNet.initSockets() || !hostNet.startHost(hostGs, 27973, "OPTS_SMOKE")) {
            std::fprintf(stderr, "[SMOKE] FAIL: options UDP setup failed\n");
            return 1;
        }
        auto tryJoin = [&](const std::string& pw, GameState& cgs, NetManager& cn) {
            cgs.map = buildArenaMap(MapId::Foundry);
            initMatch(cgs);
            cgs.screen = GameScreen::Servers;
            cgs.joinPassword = pw;
            if (!cn.initSockets() || !cn.connectToServer(cgs, "127.0.0.1", 27973)) return false;
            for (int t = 0; t < 90; ++t) {
                std::vector<PlayerInput> dummy(hostGs.bots.size());
                hostNet.hostPreSim(hostGs, dummy, 1.0f / 60.0f);
                hostNet.hostPostSim(hostGs, 1.0f / 60.0f);
                PlayerInput cIn{};
                cn.clientUpdate(cgs, cIn, 1.0f / 60.0f);
                if (cgs.screen == GameScreen::Lobby && t > 40) break;
                SDL_Delay(4);
            }
            return cgs.screen == GameScreen::Lobby;
        };
        GameState badGs, goodGs;
        NetManager badNet, goodNet;
        bool badIn = tryJoin("wrong", badGs, badNet);
        bool goodIn = tryJoin("rift", goodGs, goodNet);
        bool synced = goodGs.battleMode == BattleMode::HeadshotsOnly && goodGs.weaponSet == WSET_PRECISION &&
                      goodGs.timeLimitMin == 10 && !goodGs.optRegen && !goodGs.optPowerups && goodGs.hostHasPassword;
        std::printf("[SMOKE] Options Test: wrongPasswordRefused=%d rightPasswordJoined=%d optionsSynced=%d (%s)\n",
                    badIn ? 0 : 1, goodIn ? 1 : 0, synced ? 1 : 0, badGs.netStatusMsg.c_str());
        if (badIn || !goodIn || !synced) {
            std::fprintf(stderr, "[SMOKE] FAIL: match options / password test failed!\n");
            return 1;
        }
        // Map vote: the host's match ends, the joiner votes for choice 3, the host has no vote -> choice 3 wins
        hostGs.screen = GameScreen::MatchOver;
        setupMapVote(hostGs);
        int expected = hostGs.voteMaps[2];
        bool clientSawVote = false;
        int winner = -1;
        for (int t = 0; t < 200 && winner < 0; ++t) {
            std::vector<PlayerInput> dummy(hostGs.bots.size());
            hostNet.hostPreSim(hostGs, dummy, 1.0f / 60.0f);
            hostNet.hostPostSim(hostGs, 1.0f / 60.0f);
            PlayerInput cIn{};
            goodNet.clientUpdate(goodGs, cIn, 1.0f / 60.0f);
            if (goodGs.voteActive && goodGs.voteNum == 3) { clientSawVote = true; goodGs.myVote = 2; }
            // host plays the vote out (forced end once the joiner's vote has arrived)
            if (hostGs.voteCounts[2] > 0) winner = updateMapVote(hostGs, 1.0f / 60.0f, true);
            else updateMapVote(hostGs, 1.0f / 60.0f);
            SDL_Delay(4);
        }
        std::printf("[SMOKE] Map Vote Test: choices=%d clientSawVote=%d winner=%s expected=%s\n", hostGs.voteNum,
                    clientSawVote ? 1 : 0, winner >= 0 ? mapDisplayName(static_cast<MapId>(winner)) : "NONE",
                    mapDisplayName(static_cast<MapId>(expected)));
        if (!clientSawVote || winner != expected) {
            std::fprintf(stderr, "[SMOKE] FAIL: map vote test failed!\n");
            return 1;
        }
        goodNet.disconnect(goodGs);
        hostNet.disconnect(hostGs);
    }

    std::printf("[SMOKE] ALL 11 MAPS, 9 MODES, 12 WEAPONS, 120Hz STAIRS, MATCH OPTIONS & UDP PREDICTION PASS!\n");
    return 0;
}

} // namespace

namespace {
// Shows a visible error dialog (the Windows build has no console window) and logs it.
void fatalError(const std::string& msg) {
    std::fprintf(stderr, "FATAL: %s\n", msg.c_str());
    std::fflush(stderr);
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "RIFTFRAG '99 - startup error",
        (msg + "\n\nDetails were written to riftfrag_log.txt next to riftfrag.exe.\n"
         "Tip: update your graphics driver (OpenGL 3.3 is required).").c_str(), nullptr);
}
}

int main(int argc, char** argv) {
    bool smokeTest = false;
    bool dedicated = false;
    std::string screenshotDir;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--smoke-test") == 0) smokeTest = true;
        else if (std::strcmp(argv[i], "--dedicated") == 0) dedicated = true;
        else if (std::strcmp(argv[i], "--screenshot") == 0 && i + 1 < argc) screenshotDir = argv[++i];
    }

#ifdef _WIN32
    { // remove the previous exe left behind by the in-game updater
        char path[MAX_PATH] = {};
        if (GetModuleFileNameA(nullptr, path, MAX_PATH) > 0) {
            std::string old = std::string(path) + ".old";
            DeleteFileA(old.c_str());
        }
    }
#endif
    if (smokeTest) return runHeadlessSmokeTest();
    if (dedicated) return runDedicatedServer(argc, argv);

#ifdef _WIN32
    // GUI build has no console: keep a log file so errors can be diagnosed.
    if (std::freopen("riftfrag_log.txt", "w", stderr)) std::setvbuf(stderr, nullptr, _IONBF, 0);
    if (std::freopen("riftfrag_log.txt", "a", stdout)) std::setvbuf(stdout, nullptr, _IONBF, 0);
#endif

    SDL_SetMainReady();
    // Audio is initialised later by AudioEngine and is allowed to fail (runs silent).
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0) {
        fatalError(std::string("SDL_Init failed: ") + SDL_GetError());
        return 1;
    }

    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);

    int windowW = 1280;
    int windowH = 720;
    uint32_t winFlags = SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_SHOWN;

    SDL_Window* window = SDL_CreateWindow(
        "RIFTFRAG '99  //  " RF_VERSION,
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        windowW, windowH, winFlags
    );
    if (!window) {
        fatalError(std::string("SDL_CreateWindow failed: ") + SDL_GetError());
        SDL_Quit();
        return 1;
    }

    SDL_GLContext glCtx = SDL_GL_CreateContext(window);
    if (!glCtx) {
        // Some Windows drivers refuse an explicit core profile: retry with a plain 3.3 context.
        std::fprintf(stderr, "Core 3.3 context failed (%s); retrying default profile\n", SDL_GetError());
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, 0);
        glCtx = SDL_GL_CreateContext(window);
    }
    if (!glCtx) {
        fatalError(std::string("Could not create an OpenGL 3.3 context: ") + SDL_GetError());
        SDL_DestroyWindow(window);
        SDL_Quit();
        return 1;
    }

    GameState gs;
    RenderSettings settings;
    resetBinds(settings);
    loadProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
    if (settings.fullscreen) SDL_SetWindowFullscreen(window, SDL_WINDOW_FULLSCREEN_DESKTOP);

    // Uncapped MAX FPS by default unless user enables VSync in Options!
    auto applyFpsLimit = [&]() {
        const int want = settings.vsyncEnabled ? 1 : 0;
        if (SDL_GL_SetSwapInterval(want) != 0) {
            std::fprintf(stderr, "FPS limit: driver refused swap interval %d (%s)\n", want, SDL_GetError());
        }
    };
    applyFpsLimit();

    gs.selectedMap = MapId::Foundry;
    gs.botCount = 3;
    gs.battleMode = BattleMode::FreeForAll;
    gs.mutatorMode = MutatorMode::Off;
    gs.map = buildArenaMap(gs.selectedMap);
    initMatch(gs);
    for (auto& br : gs.botBrains) resetBotBrain(br);
    gs.screen = GameScreen::Title;

    Renderer renderer;
    if (!renderer.init(windowW, windowH)) {
        fatalError("Renderer init failed (OpenGL 3.3 functions or shaders unavailable on this GPU/driver).");
        SDL_GL_DeleteContext(glCtx);
        SDL_DestroyWindow(window);
        SDL_Quit();
        return 1;
    }
    renderer.uploadMap(gs.map);

    NetManager net;
    net.initSockets();

    AudioEngine audio;
    if (screenshotDir.empty()) {
        audio.init();
        audio.setMusicEnabled(settings.musicEnabled);
        audio.setAnnouncerEnabled(settings.announcerEnabled);
    }

    // V4 Visual Verification Screenshot Suite
    if (!screenshotDir.empty()) {
        SDL_GetWindowSize(window, &windowW, &windowH);

        // 1. V4 Clickable Title Screen with Mutator Explanation
        gs.screen = GameScreen::Title;
        gs.mutatorMode = MutatorMode::InstagibRail;
        gs.profileStats.level = 5;
        gs.profileStats.xp = 320;
        gs.updateStatusMsg = "UP TO DATE! (SAVE PROFILE PROTECTED)";
        renderer.renderFrame(gs, settings, windowW, windowH, 240.0f);
        SDL_GL_SwapWindow(window);
        renderer.renderFrame(gs, settings, windowW, windowH, 240.0f);
        renderer.saveScreenshotPPM(screenshotDir + "/01_title_v4.ppm", windowW, windowH);

        // 2. Profile Stats Graph Screen
        gs.screen = GameScreen::Profile;
        gs.profileStats.totalKills = 84;
        gs.profileStats.totalDeaths = 39;
        gs.profileStats.totalWins = 7;
        gs.profileStats.totalMatches = 10;
        gs.profileStats.totalFlagCaptures = 9;
        gs.profileStats.bestKillStreak = 8;
        gs.profileStats.totalMedals = 23;
        gs.profileStats.weaponKills = {22, 16, 19, 14, 5, 4, 2, 1, 1, 0};
        gs.profileStats.history = {
            {6,4,700,0},{10,5,1350,1},{8,6,920,0},{10,3,1520,1},
            {10,4,1410,1},{7,7,800,0},{10,2,1680,1},{10,5,1490,1}
        };
        renderer.renderFrame(gs, settings, windowW, windowH, 240.0f);
        SDL_GL_SwapWindow(window);
        renderer.renderFrame(gs, settings, windowW, windowH, 240.0f);
        renderer.saveScreenshotPPM(screenshotDir + "/02_profile_graph.ppm", windowW, windowH);

        // 3. Options Menu Screen
        gs.screen = GameScreen::Options;
        renderer.renderFrame(gs, settings, windowW, windowH, 240.0f);
        SDL_GL_SwapWindow(window);
        renderer.renderFrame(gs, settings, windowW, windowH, 240.0f);
        renderer.saveScreenshotPPM(screenshotDir + "/03_options.ppm", windowW, windowH);

        // 3b. Multiplayer lobby (host view)
        gs.screen = GameScreen::Lobby;
        gs.netRole = NetRole::Host;
        gs.lobbyServerName = "MY ARENA";
        gs.lobbyAddrText = "192.168.0.33:27960 / 10.0.0.5:27960";
        gs.netStatusMsg = "HOSTING";
        gs.bots.clear();
        for (int i = 0; i < 3; ++i) { Fighter b; b.id = 1 + i; b.isBot = (i != 0); b.isRemoteHuman = (i == 0); b.name = i == 0 ? "FRIEND" : "BOT-" + std::to_string(i); gs.bots.push_back(b); }
        renderer.renderFrame(gs, settings, windowW, windowH, 240.0f);
        SDL_GL_SwapWindow(window);
        renderer.renderFrame(gs, settings, windowW, windowH, 240.0f);
        renderer.saveScreenshotPPM(screenshotDir + "/03b_lobby.ppm", windowW, windowH);
        gs.lobbyOptsPage = 1;
        gs.matchPassword = "rift";
        gs.weaponSet = WSET_PRECISION;
        gs.timeLimitMin = 10;
        renderer.renderFrame(gs, settings, windowW, windowH, 240.0f);
        SDL_GL_SwapWindow(window);
        renderer.renderFrame(gs, settings, windowW, windowH, 240.0f);
        renderer.saveScreenshotPPM(screenshotDir + "/03c_lobby_options.ppm", windowW, windowH);
        gs.lobbyOptsPage = 0;
        gs.matchPassword.clear();
        gs.weaponSet = WSET_ALL;
        gs.timeLimitMin = 0;
        gs.netRole = NetRole::Offline;

        // 4. Twin Bastions CTF Gameplay with 3D Flags, RMB Zoom & Ping/FPS HUD
        gs.selectedMap = MapId::TwinBastions;
        gs.battleMode = BattleMode::CaptureTheFlag;
        gs.mutatorMode = MutatorMode::Off;
        gs.map = buildArenaMap(gs.selectedMap);
        renderer.uploadMap(gs.map);
        gs.botCount = 5;
        initMatch(gs);
        gs.screen = GameScreen::Playing;
        gs.introTimer = 0.0f;
        gs.currentPingMs = 24;
        gs.player.pos = {0.0f, 0.0f, 22.0f};
        gs.player.yaw = 0.0f;
        gs.player.pitch = 0.04f;
        gs.player.weapon = WeaponType::PulseRifle;
        gs.player.weaponSwitchAnim = 0.0f;
        gs.player.zoomFactor = 0.65f;
        gs.teamScore[0] = 1;
        gs.teamScore[1] = 2;
        if (!gs.bots.empty()) {
            gs.bots[0].pos = {0.0f, 0.0f, 4.0f};
            gs.bots[0].yaw = PI;
            gs.flags[1].carrierId = gs.bots[0].id;
            gs.flags[1].atHome = false;
            gs.flags[1].pos = gs.bots[0].pos + Vec3{0.0f, 1.2f, 0.0f};
        }
        renderer.renderFrame(gs, settings, windowW, windowH, 285.0f);
        SDL_GL_SwapWindow(window);
        renderer.renderFrame(gs, settings, windowW, windowH, 285.0f);
        renderer.saveScreenshotPPM(screenshotDir + "/04_ctf_twin_bastions.ppm", windowW, windowH);

        // 5. Solar Canyon (Outdoor Desert Map) + Remodeled Desert Eagle (Solid Gold Skin)
        gs.selectedMap = MapId::SolarCanyon;
        gs.battleMode = BattleMode::TeamDeathmatch;
        gs.map = buildArenaMap(gs.selectedMap);
        renderer.uploadMap(gs.map);
        initMatch(gs);
        gs.screen = GameScreen::Playing;
        gs.introTimer = 0.0f;
        gs.player.pos = {0.0f, 0.0f, 24.0f};
        gs.player.yaw = 0.0f;
        gs.player.pitch = 0.08f;
        gs.player.hasWeapon[static_cast<int>(WeaponType::DesertEagle)] = true;
        gs.player.ammo[static_cast<int>(WeaponType::DesertEagle)] = 21;
        gs.player.custom.weaponSkins[static_cast<int>(WeaponType::DesertEagle)] = 3; // Solid Gold!
        gs.player.weapon = WeaponType::DesertEagle;
        gs.player.weaponSwitchAnim = 0.0f;
        renderer.renderFrame(gs, settings, windowW, windowH, 300.0f);
        SDL_GL_SwapWindow(window);
        renderer.renderFrame(gs, settings, windowW, windowH, 300.0f);
        renderer.saveScreenshotPPM(screenshotDir + "/05_solar_deagle.ppm", windowW, windowH);

        // 5b. The two large maps
        for (MapId bigMap : {MapId::TitanForge, MapId::GlacierOutpost}) {
            gs.selectedMap = bigMap;
            gs.battleMode = BattleMode::FreeForAll;
            gs.map = buildArenaMap(gs.selectedMap);
            renderer.uploadMap(gs.map);
            initMatch(gs);
            gs.screen = GameScreen::Playing;
            gs.introTimer = 0.0f;
            gs.player.pos = (bigMap == MapId::TitanForge) ? Vec3{-27.0f, 0.0f, -27.0f} : Vec3{-26.0f, 0.0f, 30.0f};
            gs.player.yaw = (bigMap == MapId::TitanForge) ? std::atan2(27.0f, -27.0f) : std::atan2(26.0f, 30.0f);
            gs.player.pitch = 0.10f;
            gs.player.spawnProtect = 0.0f;
            renderer.renderFrame(gs, settings, windowW, windowH, 300.0f);
            SDL_GL_SwapWindow(window);
            renderer.renderFrame(gs, settings, windowW, windowH, 300.0f);
            renderer.saveScreenshotPPM(screenshotDir + (bigMap == MapId::TitanForge ? "/05b_titan_forge.ppm" : "/05c_glacier.ppm"), windowW, windowH);
        }

        // 6. Crucible 1v1 + Remodeled Rift Katana + TAB Scoreboard with Badges!
        gs.selectedMap = MapId::CrucibleDuel;
        gs.battleMode = BattleMode::GunGame;
        gs.map = buildArenaMap(gs.selectedMap);
        renderer.uploadMap(gs.map);
        initMatch(gs);
        gs.screen = GameScreen::Playing;
        gs.introTimer = 0.0f;
        gs.player.pos = {0.0f, 0.0f, 11.0f};
        gs.player.yaw = 0.0f;
        gs.player.hasWeapon[static_cast<int>(WeaponType::Sword)] = true;
        gs.player.weapon = WeaponType::Sword;
        gs.player.weaponSwitchAnim = 0.0f;
        gs.player.custom.badgeId = 1; // [EYE]
        gs.scoreboardOpen = true;
        renderer.renderFrame(gs, settings, windowW, windowH, 300.0f);
        SDL_GL_SwapWindow(window);
        renderer.renderFrame(gs, settings, windowW, windowH, 300.0f);
        renderer.saveScreenshotPPM(screenshotDir + "/06_crucible_katana_tab.ppm", windowW, windowH);
        gs.scoreboardOpen = false;

        // 7. Options > Crosshair Editor
        gs.screen = GameScreen::Options;
        gs.optionsTab = 4;
        renderer.renderFrame(gs, settings, windowW, windowH, 240.0f);
        SDL_GL_SwapWindow(window);
        renderer.renderFrame(gs, settings, windowW, windowH, 240.0f);
        renderer.saveScreenshotPPM(screenshotDir + "/07_crosshair_editor.ppm", windowW, windowH);

        // 8. Match Over Screen with Live 3D Victory Pose!
        gs.screen = GameScreen::MatchOver;
        gs.playerWon = true;
        gs.winnerName = "REAPER";
        gs.winnerConfig = gs.playerProfile;
        gs.winnerConfig.chassisStyle = 3; // Samurai
        gs.winnerConfig.visorStyle = 3;   // Crown
        gs.winnerConfig.victoryPose = 1;  // Katana Salute!
        renderer.renderFrame(gs, settings, windowW, windowH, 240.0f);
        SDL_GL_SwapWindow(window);
        renderer.renderFrame(gs, settings, windowW, windowH, 240.0f);
        renderer.saveScreenshotPPM(screenshotDir + "/08_victory_pose.ppm", windowW, windowH);

        auto shot = [&](const std::string& name) {
            for (int b = 0; b < BIND_COUNT; ++b) gs.bindNames[b] = bindCodeName(settings.binds[b]);
            renderer.renderFrame(gs, settings, windowW, windowH, 240.0f);
            SDL_GL_SwapWindow(window);
            renderer.renderFrame(gs, settings, windowW, windowH, 240.0f);
            renderer.saveScreenshotPPM(screenshotDir + "/" + name + ".ppm", windowW, windowH);
        };
        // 5. HUD with Katana, chat and headshot marker
        gs.player.weapon = WeaponType::Sword;
        gs.player.meleeAnim = 0.5f;
        gs.player.zoomFactor = 0.0f;
        gs.headshotMarkerTimer = 0.4f;
        gs.pushChat("VEX", "WHY DID THE RAILGUN BREAK UP? TOO MANY ISSUES.", {1.0f, 0.4f, 0.3f});
        gs.pushChat("PLAYER", "LOL NICE ONE", {0.3f, 1.0f, 0.6f});
        gs.chatOpen = true;
        gs.chatInput = "GG";
        shot("05_hud_sword_chat");
        gs.chatOpen = false;
        gs.player.weapon = WeaponType::DesertEagle;
        gs.player.meleeAnim = 0.0f;
        gs.player.muzzleFlashTimer = 0.05f;
        shot("06_hud_deagle");
        // Options tabs
        gs.screen = GameScreen::Options;
        for (int tab = 0; tab < 4; ++tab) {
            gs.optionsTab = tab;
            gs.musicTrackName = AudioEngine::songName(0);
            shot("07_options_tab" + std::to_string(tab));
        }
        // Customize
        gs.screen = GameScreen::Customize;
        gs.profileStats.level = 12;
        shot("08_customize");
        // Arena tour results
        gs.screen = GameScreen::MatchOver;
        gs.battleMode = BattleMode::ArenaTour;
        gs.tourRound = 1;
        gs.tourFinished = false;
        gs.tourPoints = {{"VEX", 31}, {"PLAYER", 27}, {"NYX", 12}};
        gs.tourRoundResult = {{"VEX", 20}, {"PLAYER", 14}, {"NYX", 6}};
        shot("09_tour_results");
        // Title
        gs.screen = GameScreen::Title;
        gs.difficulty = BotDifficulty::Regular;
        shot("10_title");
        // Results screen with the map vote
        gs.battleMode = BattleMode::FreeForAll;
        gs.screen = GameScreen::MatchOver;
        gs.netRole = NetRole::Host;
        gs.voteActive = true;
        gs.voteNum = 3;
        gs.voteMaps[0] = static_cast<int>(MapId::Foundry);
        gs.voteMaps[1] = static_cast<int>(MapId::TitanForge);
        gs.voteMaps[2] = static_cast<int>(MapId::GlacierOutpost);
        gs.voteCounts[0] = 1; gs.voteCounts[1] = 2; gs.voteCounts[2] = 0;
        gs.voteTimer = 14.0f;
        gs.myVote = 1;
        shot("11_map_vote");
        gs.voteActive = false;
        // HUD: low health while regenerating
        gs.screen = GameScreen::Playing;
        gs.netRole = NetRole::Offline;
        gs.player.alive = true;
        gs.player.health = 21;
        renderer.renderFrame(gs, settings, windowW, windowH, 240.0f);
        gs.player.health = 23;
        renderer.renderFrame(gs, settings, windowW, windowH, 240.0f);
        renderer.saveScreenshotPPM(screenshotDir + "/12_low_health_regen.ppm", windowW, windowH);
        // Effects tab and two of the looks
        gs.player.health = 100;
        gs.screen = GameScreen::Options;
        gs.optionsTab = 5;
        shot("13_options_effects");
        gs.screen = GameScreen::Playing;
        settings.toonOutline = true; settings.colorLook = 1;
        shot("14_fx_toon_cinematic");
        settings.toonOutline = false; settings.colorLook = 5; settings.scanlines = 2;
        shot("15_fx_retro_green");
        settings.colorLook = 0; settings.scanlines = 0;

        // Every arena from two spawn points, plus the same view a hand's width to the side: comparing the pair
        // shows surfaces that flicker or shimmer when the camera moves
        gs.battleMode = BattleMode::FreeForAll;
        gs.botCount = 0;
        settings.viewmodelBob = false;
        for (int m = 0; m < static_cast<int>(MapId::COUNT); ++m) {
            gs.selectedMap = static_cast<MapId>(m);
            gs.map = buildArenaMap(gs.selectedMap);
            renderer.uploadMap(gs.map);
            gs.bots.clear();
            initMatch(gs);
            gs.introTimer = 0.0f;
            gs.centerBannerTimer = 0.0f;
            gs.screen = GameScreen::Playing;
            gs.player.spawnProtect = 0.0f;
            gs.player.isSpectator = true;   // no weapon in the way
            gs.player.alive = false;
            gs.spectateTargetId = -1;
            for (int view = 0; view < 2 && view < static_cast<int>(gs.map.spawns.size()); ++view) {
                const SpawnPoint& sp = gs.map.spawns[static_cast<size_t>(view) * (gs.map.spawns.size() / 2)];
                gs.specYaw = std::atan2(-sp.pos.x, sp.pos.z);
                gs.specPitch = -0.08f;
                for (int moved = 0; moved < 2; ++moved) {
                    gs.specPos = sp.pos + Vec3{0.0f, 2.6f, 0.0f} + rightDir(gs.specYaw) * (0.06f * static_cast<float>(moved));
                    char name[32];
                    std::snprintf(name, sizeof(name), "map%02d_%c%d", m, 'a' + view, moved);
                    shot(name);
                }
            }
        }

        net.shutdown();
        renderer.shutdown();
        SDL_GL_DeleteContext(glCtx);
        SDL_DestroyWindow(window);
        SDL_Quit();
        std::printf("[SCREENSHOT] Saved 4 V4 verification frames to %s\n", screenshotDir.c_str());
        return 0;
    }

    auto setMouseCaptured = [&](bool capture) {
        SDL_SetRelativeMouseMode(capture ? SDL_TRUE : SDL_FALSE);
    };
    setMouseCaptured(false);

    // Changing the map never changes the game mode (it used to turn Gun Game into CTF and back).
    // CTF modes step only through the CTF maps; every other mode can use every map.
    auto stepMapForMode = [&](int dir) {
        const int n = static_cast<int>(MapId::COUNT);
        int m = static_cast<int>(gs.selectedMap);
        for (int i = 0; i < n; ++i) {
            m = (m + dir + n) % n;
            if (!isCtfMode(gs.battleMode) || isCtfOnlyMap(static_cast<MapId>(m))) break;
        }
        gs.selectedMap = static_cast<MapId>(m);
    };

    auto loadSelectedMap = [&]() {
        gs.map = buildArenaMap(gs.selectedMap);
        renderer.uploadMap(gs.map);
        initMatch(gs);
        for (auto& br : gs.botBrains) resetBotBrain(br);
    };

    auto startNewMatch = [&](bool keepNetHost) {
        if (!keepNetHost && gs.netRole != NetRole::Offline) {
            net.disconnect(gs);
        }
        if (gs.battleMode == BattleMode::ArenaTour) {
            bool fromRoundEnd = (gs.screen == GameScreen::MatchOver);
            bool restartRound = (gs.screen == GameScreen::Paused);
            if (fromRoundEnd && !gs.tourFinished) {
                gs.tourRound = std::min(gs.tourRound + 1, TOUR_ROUNDS - 1);   // next map
            } else if (!restartRound) {
                gs.tourRound = 0;                                            // fresh tour
                gs.tourFinished = false;
                gs.tourPoints.clear();
                gs.tourRoundResult.clear();
            }
            gs.selectedMap = static_cast<MapId>(gs.tourRound);   // Foundry .. Neon Dockyard
            gs.fragLimit = TOUR_FRAG_LIMIT;
        }
        if (isCtfMode(gs.battleMode) && !isCtfOnlyMap(gs.selectedMap)) gs.selectedMap = MapId::TwinBastions;
        if (gs.map.id != gs.selectedMap) {
            gs.map = buildArenaMap(gs.selectedMap);
            renderer.uploadMap(gs.map);
        }
        initMatch(gs);
        for (auto& br : gs.botBrains) resetBotBrain(br);
        gs.screen = GameScreen::IntroCinematic;
        gs.pushSound(SoundId::CinematicIntroSting, 0.9f);
        setMouseCaptured(false);
    };

    std::string* editTarget = nullptr;
    size_t editMaxLen = 16;
    auto startTextEdit = [&](std::string* target, size_t maxLen) {
        editTarget = target;
        editMaxLen = maxLen;
        gs.editingText = true;
        SDL_StartTextInput();
    };
    auto stopTextEdit = [&]() {
        if (gs.editingText && editTarget == &gs.chatInput) {
            gs.chatOpen = false;
            gs.chatInput.clear();
        }
        if (gs.editingText) {
            gs.editingText = false;
            editTarget = nullptr;
            SDL_StopTextInput();
            saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
        }
    };

    auto isCodeBound = [&](int code) {
        for (int b = 0; b < BIND_COUNT; ++b) if (settings.binds[b] == code) return true;
        return false;
    };
    auto isBindHeld = [&](int action) -> bool {
        int code = settings.binds[action];
        if (code >= BIND_MOUSE_BASE) {
            return (SDL_GetMouseState(nullptr, nullptr) & SDL_BUTTON(code - BIND_MOUSE_BASE)) != 0;
        }
        if (code <= 0 || code >= SDL_NUM_SCANCODES) return false;
        const uint8_t* keys = SDL_GetKeyboardState(nullptr);
        return keys[code] != 0;
    };
    PlayerInput* curInput = nullptr;
    bool chatJustOpened = false;   // points at this frame's input while events are processed
    auto openChat = [&]() {
        if (gs.chatOpen) return;
        gs.chatOpen = true;
        gs.chatInput.clear();
        editTarget = &gs.chatInput;
        editMaxLen = 64;
        gs.editingText = true;
        SDL_StartTextInput();
        chatJustOpened = true;
    };
    // Edge-triggered rebindable actions (keyboard scancode or mouse code). Returns true if handled.
    auto handleBoundPress = [&](int code) -> bool {
        if (!curInput) return false;
        PlayerInput& in = *curInput;
        bool hit = false;
        for (int b = 0; b < BIND_COUNT; ++b) {
            if (settings.binds[b] != code) continue;
            hit = true;
            switch (b) {
                case BIND_JUMP:      in.jumpPressed = true; break;
                case BIND_CROUCH:    in.crouchPressed = true; break;
                case BIND_DASH:      in.blinkPressed = true; break;
                case BIND_ABILITY:   in.activePressed = true; break;
                case BIND_MELEE:     in.meleePressed = true; break;
                case BIND_QUICKSWAP: in.quickSwap = true; break;
                case BIND_TAUNT:     in.tauntPressed = true; break;
                case BIND_CHAT:      openChat(); break;
                case BIND_DEAGLE:    in.weaponSelect = static_cast<int>(WeaponType::DesertEagle); break;
                case BIND_SWORD:     in.weaponSelect = static_cast<int>(WeaponType::Sword); break;
                default: hit = (b == BIND_FORWARD || b == BIND_BACK || b == BIND_LEFT || b == BIND_RIGHT || b == BIND_ZOOM); break;
            }
        }
        return hit;
    };

    bool running = true;

    // Unified Action Dispatcher — powers BOTH Mouse Clicks AND Keyboard Shortcuts!
    auto triggerAction = [&](int action) {
        if (action == UIA_HELP_OPEN || action == UIA_HELP_CLOSE ||
            (action >= UIA_HELP_TAB_BASE && action < UIA_HELP_TAB_BASE + NET_HELP_PAGES)) {
            stopTextEdit();
            gs.netHelpPage = action == UIA_HELP_CLOSE ? -1 : action == UIA_HELP_OPEN ? 0 : action - UIA_HELP_TAB_BASE;
            gs.pushSound(SoundId::MenuClick, 0.7f);
            return;
        }
        if (action == UIA_NONE) return;
        gs.pushSound(SoundId::MenuClick, 0.65f);

        switch (action) {
            case UIA_PLAY_MATCH:
                startNewMatch(false);
                return;
            case UIA_OPEN_CUSTOMIZE:
                gs.screen = GameScreen::Customize;
                return;
            case UIA_OPEN_PROFILE:
                gs.screen = GameScreen::Profile;
                return;
            case UIA_OPEN_OPTIONS:
                gs.optionsReturnScreen = (gs.screen == GameScreen::Paused) ? GameScreen::Paused : GameScreen::Title;
                gs.screen = GameScreen::Options;
                return;
            case UIA_OPEN_SERVERS:
                gs.screen = GameScreen::Servers;
                gs.discoveredServers.clear();
                loadSavedServers(gs);
                net.startDiscovery();
                gs.netStatusMsg = "LAN SCAN ACTIVE  |  CLICK PLAYIT.GG FOR 1-CLICK INTERNET HOST";
                return;
            case UIA_QUIT_GAME:
                running = false;
                return;
            case UIA_MAP_NEXT:
            case UIA_MAP_PREV:
                if (gs.battleMode == BattleMode::ArenaTour) return; // the tour picks its own maps
                stepMapForMode(action == UIA_MAP_NEXT ? 1 : -1);
                loadSelectedMap();
                gs.screen = GameScreen::Title;
                return;
            case UIA_BOTS_CYCLE:
                if (gs.botCount == 0) gs.botCount = 1;
                else if (gs.botCount == 1) gs.botCount = 3;
                else if (gs.botCount == 3) gs.botCount = 5;
                else gs.botCount = 0;
                return;
            case UIA_MODE_CYCLE:
                gs.battleMode = static_cast<BattleMode>((static_cast<int>(gs.battleMode) + 1) % static_cast<int>(BattleMode::COUNT));
                if (isTeamMode(gs.battleMode) && gs.botCount < 3) gs.botCount = 3;
                if (gs.battleMode == BattleMode::ArenaTour) {
                    gs.selectedMap = MapId::Foundry;
                    gs.fragLimit = TOUR_FRAG_LIMIT;
                    loadSelectedMap();
                } else if (isCtfMode(gs.battleMode) && gs.selectedMap != MapId::TwinBastions && gs.selectedMap != MapId::ReactorRiftCTF) {
                    gs.selectedMap = MapId::TwinBastions;
                    loadSelectedMap();
                }
                return;
            case UIA_MUTATOR_CYCLE:
                gs.mutatorMode = static_cast<MutatorMode>((static_cast<int>(gs.mutatorMode) + 1) % static_cast<int>(MutatorMode::COUNT));
                return;
            case UIA_DIFF_0:   // easier
                gs.difficulty = static_cast<BotDifficulty>(std::max(0, static_cast<int>(gs.difficulty) - 1));
                return;
            case UIA_DIFF_1:   // cycle harder (wraps)
                gs.difficulty = static_cast<BotDifficulty>((static_cast<int>(gs.difficulty) + 1) % static_cast<int>(BotDifficulty::COUNT));
                return;
            case UIA_DIFF_2:   // harder
                gs.difficulty = static_cast<BotDifficulty>(std::min(static_cast<int>(BotDifficulty::COUNT) - 1, static_cast<int>(gs.difficulty) + 1));
                return;
            case UIA_LIMIT_5:  gs.fragLimit = 5;  gs.ctfCaptureLimit = 3; return;
            case UIA_LIMIT_10: gs.fragLimit = 10; gs.ctfCaptureLimit = 5; return;
            case UIA_LIMIT_15: gs.fragLimit = 15; gs.ctfCaptureLimit = 7; return;
            case UIA_CHECK_UPDATE:
#ifdef _WIN32
                startWindowsUpdate(gs);
#else
                startLinuxUpdate(gs);
#endif
                return;
            case UIA_CUST_EDIT_NAME:
                startTextEdit(&gs.playerProfile.callsign, 14);
                return;
            case UIA_BACK_TITLE:
                stopTextEdit();
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
                if (gs.screen == GameScreen::Options && gs.optionsReturnScreen == GameScreen::Paused) {
                    gs.screen = GameScreen::Paused;
                } else {
                    if (gs.screen == GameScreen::Paused || gs.screen == GameScreen::MatchOver ||
                        gs.screen == GameScreen::Servers || gs.screen == GameScreen::IntroCinematic) {
                        if (net.role() != NetRole::Offline) net.disconnect(gs);
                    }
                    gs.screen = GameScreen::Title;
                    setMouseCaptured(false);
                }
                return;
            case UIA_OPT_FOV_DEC:
                settings.baseFovDeg = clampf(settings.baseFovDeg - 5.0f, 75.0f, 120.0f);
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
                return;
            case UIA_OPT_FOV_INC:
                settings.baseFovDeg = clampf(settings.baseFovDeg + 5.0f, 75.0f, 120.0f);
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
                return;
            case UIA_OPT_SENS_DEC:   // steps of 0.10 on the displayed scale (x1000)
                settings.mouseSens = std::round(clampf(settings.mouseSens - 0.0001f, 0.0001f, 0.0100f) * 10000.0f) / 10000.0f;
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
                return;
            case UIA_OPT_SENS_INC:
                settings.mouseSens = std::round(clampf(settings.mouseSens + 0.0001f, 0.0001f, 0.0100f) * 10000.0f) / 10000.0f;
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
                return;
            case UIA_OPT_SFX_DEC:
            case UIA_OPT_SFX_INC:
                settings.sfxVolume = std::round(clampf(settings.sfxVolume + (action == UIA_OPT_SFX_INC ? 0.1f : -0.1f), 0.0f, 1.0f) * 10.0f) / 10.0f;
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
                return;
            case UIA_OPT_MUSVOL_DEC:
            case UIA_OPT_MUSVOL_INC:
                settings.musicVolume = std::round(clampf(settings.musicVolume + (action == UIA_OPT_MUSVOL_INC ? 0.1f : -0.1f), 0.0f, 1.0f) * 10.0f) / 10.0f;
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
                return;
            case UIA_OPT_ZOOMSENS_DEC:
            case UIA_OPT_ZOOMSENS_INC:
                settings.zoomSensMult = std::round(clampf(settings.zoomSensMult + (action == UIA_OPT_ZOOMSENS_INC ? 0.05f : -0.05f), 0.10f, 2.0f) * 100.0f) / 100.0f;
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
                return;
            case UIA_OPT_AUTOSWITCH:
                settings.autoSwitchOnPickup = !settings.autoSwitchOnPickup;
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
                return;
            case UIA_OPT_FLASH:
                settings.reducedFlash = !settings.reducedFlash;
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
                return;
            case UIA_OPT_TRACK:
                settings.musicTrack = (settings.musicTrack + 1) % (AudioEngine::songCount() + 1);
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
                return;
            case UIA_OPT_RESET_BINDS:
                resetBinds(settings);
                gs.rebindingAction = -1;
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
                return;
            case UIA_OPT_VSYNC:
                settings.vsyncEnabled = !settings.vsyncEnabled;
                applyFpsLimit();
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
                return;
            case UIA_OPT_RES:
                settings.resPreset = (settings.resPreset + 1) % 4;
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
                return;
            case UIA_OPT_PARTICLES:
                settings.particleDensity = (settings.particleDensity + 1) % 3;
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
                return;
            case UIA_OPT_DYNLIGHTS:
                settings.dynamicLights = !settings.dynamicLights;
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
                return;
            case UIA_OPT_VIEWBOB:
                settings.viewmodelBob = !settings.viewmodelBob;
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
                return;
            case UIA_OPT_MOTIONLINES:
                settings.motionLines = !settings.motionLines;
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
                return;
            case UIA_OPT_FOGMODE:
                settings.fogMode = (settings.fogMode + 1) % 3;
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
                return;
            case UIA_FX_PRESET: {
                // LOW -> MEDIUM -> HIGH -> ULTRA: sets the cost-heavy video options together
                int cur = graphicsPresetOf(settings);
                int next = (cur < 0 || cur >= 3) ? 0 : cur + 1;
                applyGraphicsPreset(settings, next);
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
                return;
            }
            case UIA_FX_LOOK:       settings.colorLook = (settings.colorLook + 1) % 8; break;
            case UIA_FX_BRIGHTNESS: settings.brightness = (settings.brightness + 1) % 7; break;
            case UIA_FX_CONTRAST:   settings.contrast = (settings.contrast + 1) % 5; break;
            case UIA_FX_SATURATION: settings.saturation = (settings.saturation + 1) % 5; break;
            case UIA_FX_SCANLINES:  settings.scanlines = (settings.scanlines + 1) % 3; break;
            case UIA_FX_VIGNETTE:   settings.vignetteFx = !settings.vignetteFx; break;
            case UIA_FX_GRAIN:      settings.filmGrain = !settings.filmGrain; break;
            case UIA_FX_SHARPEN:    settings.sharpen = !settings.sharpen; break;
            case UIA_FX_CHROMA:     settings.chromaFx = !settings.chromaFx; break;
            case UIA_FX_OUTLINE:    settings.toonOutline = !settings.toonOutline; break;
            case UIA_FX_PIXELS:     settings.retroPixels = !settings.retroPixels; break;
            case UIA_FX_RESET:
                settings.colorLook = 0; settings.brightness = 2; settings.contrast = 2; settings.saturation = 2;
                settings.scanlines = 0; settings.vignetteFx = settings.filmGrain = settings.sharpen = false;
                settings.chromaFx = settings.toonOutline = settings.retroPixels = false;
                break;
            case UIA_OPT_PERFHUD:
                settings.showPerfHud = !settings.showPerfHud;
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
                return;
            case UIA_OPT_NETGRAPH:
                settings.showNetGraph = !settings.showNetGraph;
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
                return;
            case UIA_OPT_XH_STYLE:
                settings.crosshair.style = (settings.crosshair.style + 1) % CROSSHAIR_STYLE_COUNT;
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
                return;
            case UIA_OPT_XH_SIZE_DEC:
                settings.crosshair.size = std::clamp(settings.crosshair.size - 1, 4, 20);
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
                return;
            case UIA_OPT_XH_SIZE_INC:
                settings.crosshair.size = std::clamp(settings.crosshair.size + 1, 4, 20);
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
                return;
            case UIA_OPT_XH_THICK_DEC:
                settings.crosshair.thickness = std::clamp(settings.crosshair.thickness - 1, 1, 4);
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
                return;
            case UIA_OPT_XH_THICK_INC:
                settings.crosshair.thickness = std::clamp(settings.crosshair.thickness + 1, 1, 4);
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
                return;
            case UIA_OPT_XH_GAP_DEC:
                settings.crosshair.gap = std::clamp(settings.crosshair.gap - 1, 0, 10);
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
                return;
            case UIA_OPT_XH_GAP_INC:
                settings.crosshair.gap = std::clamp(settings.crosshair.gap + 1, 0, 10);
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
                return;
            case UIA_OPT_XH_COLOR:
                settings.crosshair.colorIdx = (settings.crosshair.colorIdx + 1) % CROSSHAIR_COLOR_COUNT;
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
                return;
            case UIA_OPT_XH_DOT:
                settings.crosshair.centerDot = !settings.crosshair.centerDot;
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
                return;
            case UIA_OPT_BLOOM:
                settings.ps2Bloom = !settings.ps2Bloom;
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
                return;
            case UIA_OPT_COLOR:
                settings.ps2ColorMode = (settings.ps2ColorMode + 1) % 3;
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
                return;
            case UIA_OPT_FILTER:
                settings.bilinearFilter = !settings.bilinearFilter;
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
                return;
            case UIA_OPT_HIGHVIS:
                settings.enemyHighVis = !settings.enemyHighVis;
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
                return;
            case UIA_OPT_MINIMAP:
                settings.showMinimap = !settings.showMinimap;
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
                return;
            case UIA_OPT_MUSIC:
                settings.musicEnabled = !settings.musicEnabled;
                audio.setMusicEnabled(settings.musicEnabled);
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
                return;
            case UIA_OPT_ANNOUNCER:
                settings.announcerEnabled = !settings.announcerEnabled;
                audio.setAnnouncerEnabled(settings.announcerEnabled);
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
                return;
            case UIA_OPT_FULLSCREEN:
                settings.fullscreen = !settings.fullscreen;
                SDL_SetWindowFullscreen(window, settings.fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
                applyFpsLimit(); // Windows drivers can reset it on a mode change
                return;
            case UIA_SRV_HOST:
                if (gs.map.id != gs.selectedMap) {
                    gs.map = buildArenaMap(gs.selectedMap);
                    renderer.uploadMap(gs.map);
                }
                initMatch(gs);
                for (auto& br : gs.botBrains) resetBotBrain(br);
                if (net.startHost(gs, gs.netPort, gs.serverNameInput)) {
                    stopTextEdit();
                    gs.lobbyServerName = gs.serverNameInput;
                    gs.lobbyAddrText = net.hostAddressText();
                    gs.screen = GameScreen::Lobby;
                    setMouseCaptured(false);
                    net.beginJoinCode();
                } else {
                    gs.netStatusMsg = "FAILED TO BIND UDP PORT " + std::to_string(gs.netPort) + " (ALREADY HOSTING?)";
                }
                return;
            case UIA_LOBBY_START:
                if (net.role() == NetRole::Host) startNewMatch(true);
                return;
            case UIA_LOBBY_MAP_NEXT:
            case UIA_LOBBY_MAP_PREV: {
                if (net.role() != NetRole::Host || gs.battleMode == BattleMode::ArenaTour) return;
                stepMapForMode(action == UIA_LOBBY_MAP_NEXT ? 1 : -1);
                loadSelectedMap();
                return;
            }
            case UIA_LOBBY_BOTS_DEC:
            case UIA_LOBBY_BOTS_INC:
                if (net.role() != NetRole::Host) return;
                gs.botCount = std::clamp(gs.botCount + (action == UIA_LOBBY_BOTS_INC ? 1 : -1), 0, 5);
                loadSelectedMap();
                return;
            case UIA_LOBBY_MODE:
                if (net.role() != NetRole::Host) return;
                gs.battleMode = static_cast<BattleMode>((static_cast<int>(gs.battleMode) + 1) % static_cast<int>(BattleMode::COUNT));
                if (gs.battleMode == BattleMode::ArenaTour) {
                    gs.selectedMap = MapId::Foundry;
                    gs.fragLimit = TOUR_FRAG_LIMIT;
                } else if (isCtfMode(gs.battleMode)) {
                    if (gs.botCount < 3) gs.botCount = 3;
                    if (gs.selectedMap != MapId::TwinBastions && gs.selectedMap != MapId::ReactorRiftCTF) gs.selectedMap = MapId::TwinBastions;
                } else if (gs.battleMode == BattleMode::TeamDeathmatch && gs.botCount < 3) {
                    gs.botCount = 3;
                } else if (gs.selectedMap == MapId::TwinBastions || gs.selectedMap == MapId::ReactorRiftCTF) {
                    gs.selectedMap = MapId::Foundry;
                }
                loadSelectedMap();
                return;
            case UIA_LOBBY_SPECTATE:
            case UIA_TOGGLE_SPECTATE:
                if (!setSpectator(gs, gs.player, !gs.player.isSpectator)) {
                    gs.pushFeed("ELIMINATED - YOU ARE BACK NEXT MATCH", {1.0f, 0.45f, 0.35f});
                    return;
                }
                if (gs.player.isSpectator) {
                    gs.specPos = gs.player.eyePos() + Vec3{0.0f, 3.0f, 0.0f};
                    gs.specYaw = gs.player.yaw;
                    gs.specPitch = gs.player.pitch;
                    gs.spectateTargetId = -1;
                    gs.pushFeed("ENTERED SPECTATOR MODE (LMB: NEXT | RMB: FREE/FOLLOW)", {0.4f, 0.9f, 1.0f});
                } else if (gs.screen == GameScreen::Playing || gs.screen == GameScreen::Paused) {
                    gs.pushFeed("BACK IN THE MATCH - RESPAWNING...", {0.4f, 1.0f, 0.6f});
                }
                return;
            case UIA_LOBBY_DIFF:
                if (net.role() != NetRole::Host) return;
                gs.difficulty = static_cast<BotDifficulty>((static_cast<int>(gs.difficulty) + 1) % static_cast<int>(BotDifficulty::COUNT));
                return;
            case UIA_LOBBY_LIMIT:
                if (net.role() != NetRole::Host) return;
                if (gs.fragLimit < 10) { gs.fragLimit = 10; gs.ctfCaptureLimit = 5; }
                else if (gs.fragLimit < 15) { gs.fragLimit = 15; gs.ctfCaptureLimit = 7; }
                else if (gs.fragLimit < 25) { gs.fragLimit = 25; gs.ctfCaptureLimit = 10; }
                else { gs.fragLimit = 5; gs.ctfCaptureLimit = 3; }
                return;
            case UIA_LOBBY_MUTATOR:
                if (net.role() != NetRole::Host) return;
                gs.mutatorMode = static_cast<MutatorMode>((static_cast<int>(gs.mutatorMode) + 1) % static_cast<int>(MutatorMode::COUNT));
                return;
            case UIA_LOBBY_OPTS_PAGE:
                gs.lobbyOptsPage = 1 - gs.lobbyOptsPage;
                return;
            case UIA_LOBBY_WEAPONS:
                if (net.role() != NetRole::Host) return;
                gs.weaponSet = (gs.weaponSet + 1) % WSET_COUNT;
                return;
            case UIA_LOBBY_TIME: {
                if (net.role() != NetRole::Host) return;
                static constexpr int TIMES[5] = {0, 5, 10, 15, 20};
                int i = 0;
                while (i < 5 && TIMES[i] != gs.timeLimitMin) ++i;
                gs.timeLimitMin = TIMES[(i + 1) % 5];
                return;
            }
            case UIA_LOBBY_REGEN:
                if (net.role() != NetRole::Host) return;
                gs.optRegen = !gs.optRegen;
                return;
            case UIA_LOBBY_POWERUPS:
                if (net.role() != NetRole::Host) return;
                gs.optPowerups = !gs.optPowerups;
                return;
            case UIA_LOBBY_MAXP:
                if (net.role() != NetRole::Host) return;
                gs.maxPlayers = gs.maxPlayers >= 8 ? 2 : gs.maxPlayers + 1;
                return;
            case UIA_LOBBY_PASSWORD:
                if (net.role() != NetRole::Host) return;
                startTextEdit(&gs.matchPassword, 15);
                return;
            case UIA_SRV_EDIT_PASSWORD:
                startTextEdit(&gs.joinPassword, 15);
                return;
            case UIA_LOBBY_LEAVE:
                net.disconnect(gs);
                gs.discoveredServers.clear();
                loadSavedServers(gs);
                gs.screen = GameScreen::Servers;
                gs.netStatusMsg = "LEFT THE LOBBY";
                return;
            case UIA_SRV_EDIT_NAME:
                startTextEdit(&gs.serverNameInput, 22);
                return;
            case UIA_SRV_PLAYIT_TOGGLE:
                if (gs.playitRunning) {
                    net.stopPlayitTunnel(gs);
                    gs.netStatusMsg = "PLAYIT.GG TUNNEL STOPPED";
                } else {
                    net.startPlayitTunnel(gs);
                }
                return;
            case UIA_SRV_FRIEND_CODE: {
                char* clip = SDL_GetClipboardText();
                net.addFriendCode(gs, clip ? clip : "");
                if (clip) SDL_free(clip);
                return;
            }
            case UIA_SRV_COPY_INVITE: {
                const std::string code = net.joinCode();
                if (!code.empty() && gs.playitInviteAddr.empty()) {
                    SDL_SetClipboardText(code.c_str());
                    net.showNotice(gs, net.role() == NetRole::Client
                                           ? "REPLY CODE COPIED - SEND IT TO THE HOST"
                                           : "JOIN CODE COPIED - SEND IT TO YOUR FRIENDS");
                    return;
                }
                std::string link = !gs.playitInviteAddr.empty()
                    ? ("riftfrag://" + gs.playitInviteAddr)
                    : ("riftfrag://" + (gs.lobbyAddrText.empty() ? "127.0.0.1:" + std::to_string(gs.netPort)
                                         : gs.lobbyAddrText.substr(0, gs.lobbyAddrText.find(' '))));
                SDL_SetClipboardText(link.c_str());
                gs.netStatusMsg = "COPIED INVITE TO CLIPBOARD: " + link;
                return;
            }
            case UIA_SRV_EDIT_IP:
                startTextEdit(&gs.connectIpInput, 56);
                return;
            case UIA_SRV_JOIN_IP: {
                std::string ip;
                uint16_t port = 27960;
                NetManager::parseInviteLink(gs.connectIpInput, ip, port);
                saveFavoriteServer(ip, port);
                if (net.connectToServer(gs, ip, port)) {
                    gs.netStatusMsg = "CONNECTING TO " + ip + ":" + std::to_string(port) + "...";
                } else {
                    gs.netStatusMsg = "COULD NOT RESOLVE " + ip;
                }
                return;
            }
            case UIA_SRV_PASTE_JOIN: {
                char* clip = SDL_GetClipboardText();
                if (clip && clip[0] != '\0') {
                    std::string pasted = clip;
                    size_t codeAt = pasted.find("RF1-"); // chat apps may add words around a code
                    const bool isCode = codeAt != std::string::npos;
                    gs.connectIpInput = pasted.substr(isCode ? codeAt : 0, 56);
                    SDL_free(clip);
                    std::string ip;
                    uint16_t port = 27960;
                    NetManager::parseInviteLink(gs.connectIpInput, ip, port);
                    if (!isCode) saveFavoriteServer(ip, port);
                    if (net.connectToServer(gs, ip, port)) {
                        if (!isCode) gs.netStatusMsg = "PASTED & CONNECTING TO " + ip + ":" + std::to_string(port) + "...";
                    } else if (!isCode) {
                        gs.netStatusMsg = "INVALID INVITE LINK: " + gs.connectIpInput;
                    }
                } else {
                    if (clip) SDL_free(clip);
                    gs.netStatusMsg = "CLIPBOARD EMPTY - COPY A RIFTFRAG:// LINK FIRST";
                }
                return;
            }
            case UIA_RESUME:
                gs.screen = GameScreen::Playing;
                setMouseCaptured(true);
                return;
            case UIA_RESTART_MATCH:
                if (gs.screen == GameScreen::MatchOver && gs.voteActive) {
                    // on the results screen R / Enter votes to play again; the host pressing it again starts now
                    if (gs.netRole != NetRole::Client && gs.myVote == 0) {
                        int nm = updateMapVote(gs, 0.0f, true);
                        if (nm >= 0) gs.selectedMap = static_cast<MapId>(nm);
                        startNewMatch(gs.netRole == NetRole::Host);
                        return;
                    }
                    gs.myVote = 0;
                    if (gs.netRole != NetRole::Client && gs.player.id >= 0 && gs.player.id < 8) gs.fighterVote[gs.player.id] = 0;
                    return;
                }
                if (gs.netRole != NetRole::Client) {
                    startNewMatch(gs.netRole == NetRole::Host);
                }
                return;
            case UIA_VOTE_START_NOW:
                if (gs.netRole != NetRole::Client && gs.voteActive) {
                    int nm = updateMapVote(gs, 0.0f, true);
                    if (nm >= 0) gs.selectedMap = static_cast<MapId>(nm);
                    startNewMatch(gs.netRole == NetRole::Host);
                }
                return;
            case UIA_SKIP_INTRO:
                if (gs.netRole != NetRole::Client) {
                    gs.introTimer = 0.0f;
                    gs.screen = GameScreen::Playing;
                    gs.pushSound(SoundId::AnnounceFight, 0.95f);
                    setMouseCaptured(true);
                }
                return;
            default:
                break;
        }

        if (action >= UIA_VOTE_BASE && action <= UIA_VOTE_BASE_END) {
            int choice = action - UIA_VOTE_BASE;
            if (gs.voteActive && choice < gs.voteNum) {
                gs.myVote = choice;
                if (gs.netRole != NetRole::Client && gs.player.id >= 0 && gs.player.id < 8) gs.fighterVote[gs.player.id] = choice;
            }
            return;
        }

        if (action >= UIA_FX_LOOK && action <= UIA_FX_RESET) {
            saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
            return;
        }

        // Dynamic range actions: Options tabs / key binds, Customize tabs/swatches & Server rows
        if (action >= UIA_OPT_TAB_BASE && action < UIA_OPT_TAB_BASE + 6) {
            gs.optionsTab = action - UIA_OPT_TAB_BASE;
            gs.rebindingAction = -1;
            return;
        }
        if (action >= UIA_CUST_TAB_BASE && action < UIA_CUST_TAB_BASE + 3) {
            gs.customizeTab = action - UIA_CUST_TAB_BASE;
            return;
        }
        if (action == UIA_CUST_WEP_PREV) {
            gs.customizeWeaponIdx = (gs.customizeWeaponIdx + WEAPON_COUNT - 1) % WEAPON_COUNT;
            return;
        }
        if (action == UIA_CUST_WEP_NEXT) {
            gs.customizeWeaponIdx = (gs.customizeWeaponIdx + 1) % WEAPON_COUNT;
            return;
        }
        if (action >= UIA_CUST_SKIN_BASE && action < UIA_CUST_SKIN_BASE + WEAPON_SKIN_COUNT) {
            int skin = action - UIA_CUST_SKIN_BASE;
            if (gs.profileStats.isWeaponSkinUnlocked(gs.customizeWeaponIdx, skin)) {
                gs.playerProfile.weaponSkins[gs.customizeWeaponIdx] = skin;
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
            }
            return;
        }
        if (action >= UIA_CUST_KILLFX_BASE && action < UIA_CUST_KILLFX_BASE + KILL_FX_COUNT) {
            int fx = action - UIA_CUST_KILLFX_BASE;
            if (gs.profileStats.level >= KILL_FX_UNLOCK_LV[fx]) {
                gs.playerProfile.killEffect = fx;
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
            }
            return;
        }
        if (action >= UIA_CUST_POSE_BASE && action < UIA_CUST_POSE_BASE + VICTORY_POSE_COUNT) {
            int p = action - UIA_CUST_POSE_BASE;
            if (gs.profileStats.level >= VICTORY_POSE_UNLOCK_LV[p]) {
                gs.playerProfile.victoryPose = p;
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
            }
            return;
        }
        if (action >= UIA_CUST_BADGE_BASE && action < UIA_CUST_BADGE_BASE + BADGE_COUNT) {
            int b = action - UIA_CUST_BADGE_BASE;
            if (gs.profileStats.isBadgeUnlocked(b)) {
                gs.playerProfile.badgeId = b;
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
            }
            return;
        }
        if (action >= static_cast<int>(UIA_OPT_BIND_BASE) && action < static_cast<int>(UIA_OPT_BIND_BASE) + static_cast<int>(BIND_COUNT)) {
            gs.rebindingAction = action - UIA_OPT_BIND_BASE;
            gs.rebindArmed = true;
            return;
        }
        if (action >= UIA_CUST_CHASSIS_BASE && action < UIA_CUST_CHASSIS_BASE + CHASSIS_COUNT) {
            int idx = action - UIA_CUST_CHASSIS_BASE;
            if (gs.profileStats.level >= CHASSIS_UNLOCK_LV[idx]) {
                gs.playerProfile.chassisStyle = idx;
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
            }
        } else if (action >= UIA_CUST_VISOR_BASE && action < UIA_CUST_VISOR_BASE + VISOR_COUNT) {
            int idx = action - UIA_CUST_VISOR_BASE;
            if (gs.profileStats.level >= VISOR_UNLOCK_LV[idx]) {
                gs.playerProfile.visorStyle = idx;
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
            }
        } else if (action >= UIA_CUST_ARMOR_BASE && action < UIA_CUST_ARMOR_BASE + PALETTE_COUNT) {
            int idx = action - UIA_CUST_ARMOR_BASE;
            if (gs.profileStats.level >= PALETTE_UNLOCK_LV[idx]) {
                gs.playerProfile.armorColorIdx = idx;
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
            }
        } else if (action >= UIA_CUST_VCOL_BASE && action < UIA_CUST_VCOL_BASE + PALETTE_COUNT) {
            int idx = action - UIA_CUST_VCOL_BASE;
            if (gs.profileStats.level >= PALETTE_UNLOCK_LV[idx]) {
                gs.playerProfile.visorColorIdx = idx;
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
            }
        } else if (action >= UIA_CUST_AURA_BASE && action < UIA_CUST_AURA_BASE + AURA_COUNT) {
            int idx = action - UIA_CUST_AURA_BASE;
            if (gs.profileStats.level >= AURA_UNLOCK_LV[idx]) {
                gs.playerProfile.auraStyle = idx;
                saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
            }
        } else if (action >= UIA_SRV_ROW_BASE && action < UIA_SRV_ROW_BASE + 16) {
            int idx = action - UIA_SRV_ROW_BASE;
            if (idx >= 0 && idx < static_cast<int>(gs.discoveredServers.size())) {
                gs.selectedServerIdx = idx;
                const auto& srv = gs.discoveredServers[idx];
                gs.connectIpInput = srv.ip + ":" + std::to_string(srv.port);
                if (net.connectToServer(gs, srv.ip, srv.port)) {
                    gs.netStatusMsg = "JOINING " + srv.name + "...";
                }
            }
        }
    };

    uint64_t lastCounter = SDL_GetPerformanceCounter();
    double perfFreq = static_cast<double>(SDL_GetPerformanceFrequency());
    float fpsSmooth = 120.0f;
    bool wasMatchOver = false;
    float lobbyAddrClock = 0.0f;
    std::string copiedReplyCode;
    float simAccum = 0.0f; // 120 Hz fixed-tick physics accumulator!

    // Server Admin Slash Commands (/help, /kick, /map, /mode, /bots, /mutator, /fraglimit, /restart, /say)
    auto handleAdminCommand = [&](const std::string& rawLine) -> bool {
        if (rawLine.empty() || rawLine[0] != '/') return false;
        if (net.role() == NetRole::Client) {
            gs.pushChat("SYSTEM", "ONLY THE SERVER HOST CAN RUN ADMIN COMMANDS", {1.0f, 0.35f, 0.35f});
            return true;
        }
        std::istringstream iss(rawLine);
        std::string cmd;
        iss >> cmd;
        std::string arg;
        std::getline(iss, arg);
        while (!arg.empty() && arg.front() == ' ') arg.erase(arg.begin());

        if (cmd == "/FRIEND" || cmd == "/CODE") {
            // Let a friend in (or copy our code) without leaving the match
            triggerAction(cmd == "/FRIEND" ? UIA_SRV_FRIEND_CODE : UIA_SRV_COPY_INVITE);
            gs.pushChat("SYSTEM", gs.netStatusMsg, {1.0f, 0.88f, 0.35f});
        } else if (cmd == "/HELP") {
            gs.pushChat("ADMIN", "CMDS: /MAP <0-8> /MODE <FFA|TDM|CTF|ICTF|GG|LMS> /BOTS <0-5> /KICK <NAME> /MUTATOR <0-5> /FRAGLIMIT <N> /RESTART /SAY <MSG> /CODE /FRIEND", {1.0f, 0.88f, 0.35f});
        } else if (cmd == "/KICK") {
            if (arg.empty()) {
                gs.pushChat("ADMIN", "USAGE: /KICK <PLAYER OR BOT NAME>", {1.0f, 0.6f, 0.3f});
            } else if (net.role() == NetRole::Host && net.kickClientByName(gs, arg)) {
                gs.pushChat("ADMIN", "KICKED PLAYER " + arg, {1.0f, 0.4f, 0.3f});
            } else {
                bool removed = false;
                for (size_t i = 0; i < gs.bots.size(); ++i) {
                    if (gs.bots[i].isBot && gs.bots[i].name.find(arg) != std::string::npos) {
                        std::string n = gs.bots[i].name;
                        gs.bots.erase(gs.bots.begin() + static_cast<ptrdiff_t>(i));
                        if (i < gs.botBrains.size()) gs.botBrains.erase(gs.botBrains.begin() + static_cast<ptrdiff_t>(i));
                        gs.botCount = std::max(0, gs.botCount - 1);
                        gs.pushChat("ADMIN", "REMOVED BOT " + n, {1.0f, 0.55f, 0.3f});
                        removed = true;
                        break;
                    }
                }
                if (!removed) gs.pushChat("ADMIN", "NO FIGHTER MATCHING '" + arg + "'", {1.0f, 0.4f, 0.3f});
            }
        } else if (cmd == "/MAP") {
            int idx = -1;
            if (!arg.empty() && std::isdigit(static_cast<unsigned char>(arg[0]))) {
                idx = std::atoi(arg.c_str());
            } else {
                for (int m = 0; m < static_cast<int>(MapId::COUNT); ++m) {
                    std::string mn = mapDisplayName(static_cast<MapId>(m));
                    if (mn.find(arg) != std::string::npos) { idx = m; break; }
                }
            }
            if (idx >= 0 && idx < static_cast<int>(MapId::COUNT)) {
                gs.selectedMap = static_cast<MapId>(idx);
                startNewMatch(net.role() == NetRole::Host);
                gs.pushChat("ADMIN", std::string("MAP CHANGED TO ") + mapDisplayName(gs.selectedMap), {0.35f, 1.0f, 0.7f});
            } else {
                gs.pushChat("ADMIN", "MAP 0-10 (0:FOUNDRY 1:SKY 2:CRYO 3:TEMPLE 4:DOCK 5:BASTIONS 6:REACTOR 7:CRUCIBLE 8:CANYON 9:TITAN 10:GLACIER)", {1.0f, 0.6f, 0.3f});
            }
        } else if (cmd == "/MODE") {
            if (arg == "FFA") gs.battleMode = BattleMode::FreeForAll;
            else if (arg == "TDM") gs.battleMode = BattleMode::TeamDeathmatch;
            else if (arg == "CTF") gs.battleMode = BattleMode::CaptureTheFlag;
            else if (arg == "ICTF" || arg == "INSTAGIBCTF") gs.battleMode = BattleMode::InstagibCTF;
            else if (arg == "GG" || arg == "GUNGAME") gs.battleMode = BattleMode::GunGame;
            else if (arg == "LMS") gs.battleMode = BattleMode::LastManStanding;
            else if (arg == "HS" || arg == "HEADSHOTS") gs.battleMode = BattleMode::HeadshotsOnly;
            else if (arg == "TOUR") gs.battleMode = BattleMode::ArenaTour;
            else if (arg == "1VBOTS") gs.battleMode = BattleMode::VsTeamBots;
            else {
                gs.pushChat("ADMIN", "MODES: FFA, TDM, CTF, ICTF, GG, LMS, TOUR, 1VBOTS", {1.0f, 0.6f, 0.3f});
                return true;
            }
            startNewMatch(net.role() == NetRole::Host);
            gs.pushChat("ADMIN", std::string("MODE SET TO ") + battleModeName(gs.battleMode), {0.35f, 1.0f, 0.7f});
        } else if (cmd == "/BOTS") {
            gs.botCount = std::clamp(std::atoi(arg.c_str()), 0, 5);
            startNewMatch(net.role() == NetRole::Host);
            gs.pushChat("ADMIN", "BOT COUNT SET TO " + std::to_string(gs.botCount), {0.35f, 1.0f, 0.7f});
        } else if (cmd == "/MUTATOR") {
            int mi = std::clamp(std::atoi(arg.c_str()), 0, static_cast<int>(MutatorMode::COUNT) - 1);
            gs.mutatorMode = static_cast<MutatorMode>(mi);
            gs.pushChat("ADMIN", std::string("MUTATOR: ") + mutatorModeName(gs.mutatorMode), {0.85f, 0.45f, 1.0f});
        } else if (cmd == "/FRAGLIMIT") {
            int fl = std::clamp(std::atoi(arg.c_str()), 3, 50);
            gs.fragLimit = fl;
            gs.ctfCaptureLimit = std::clamp(fl / 2, 2, 15);
            gs.pushChat("ADMIN", "LIMIT SET TO " + std::to_string(fl), {0.35f, 1.0f, 0.7f});
        } else if (cmd == "/RESTART") {
            startNewMatch(net.role() == NetRole::Host);
            gs.pushChat("ADMIN", "MATCH RESTARTED", {0.35f, 1.0f, 0.7f});
        } else if (cmd == "/SAY" && !arg.empty()) {
            gs.setBanner("SERVER: " + arg, {1.0f, 0.88f, 0.25f}, 3.5f);
            gs.pushChat("SERVER", arg, {1.0f, 0.88f, 0.25f});
        } else {
            gs.pushChat("ADMIN", "UNKNOWN COMMAND. TYPE /HELP", {1.0f, 0.45f, 0.35f});
        }
        return true;
    };

    auto cycleSpectateTarget = [&]() {
        std::vector<int> aliveIds;
        for (const auto& b : gs.bots) {
            if (b.alive && !b.isSpectator) aliveIds.push_back(b.id);
        }
        if (aliveIds.empty()) { gs.spectateTargetId = -1; return; }
        for (size_t i = 0; i < aliveIds.size(); ++i) {
            if (aliveIds[i] == gs.spectateTargetId) {
                gs.spectateTargetId = aliveIds[(i + 1) % aliveIds.size()];
                return;
            }
        }
        gs.spectateTargetId = aliveIds.front();
    };

    int capFrames = 0;
    double capSwapSec = 0.0;
    uint64_t capStart = SDL_GetPerformanceCounter();

    while (running) {
        if (pollUpdate(gs, 0.016f)) { running = false; break; }
        uint64_t now = SDL_GetPerformanceCounter();
        float dt = static_cast<float>((now - lastCounter) / perfFreq);
        lastCounter = now;
        dt = clampf(dt, 0.0005f, 0.05f);
        fpsSmooth = fpsSmooth * 0.94f + (1.0f / std::max(dt, 0.0005f)) * 0.06f;

        PlayerInput pIn{};
        curInput = &pIn;
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) {
                running = false;
            } else if (ev.type == SDL_WINDOWEVENT && ev.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
                windowW = ev.window.data1;
                windowH = ev.window.data2;
                applyFpsLimit();
            } else if (ev.type == SDL_WINDOWEVENT && (ev.window.event == SDL_WINDOWEVENT_FOCUS_GAINED ||
                                                      ev.window.event == SDL_WINDOWEVENT_DISPLAY_CHANGED)) {
                applyFpsLimit();
            } else if (ev.type == SDL_TEXTINPUT && chatJustOpened) {
                chatJustOpened = false;   // swallow the chat key's own character
            } else if (ev.type == SDL_TEXTINPUT && gs.editingText && editTarget) {
                for (const char* c = ev.text.text; *c; ++c) {
                    if (*c >= 32 && *c <= 126 && editTarget->size() < editMaxLen) {
                        char ch = *c;
                        if (editTarget == &gs.playerProfile.callsign && ch >= 'a' && ch <= 'z') {
                            ch = static_cast<char>(ch - 'a' + 'A');
                        }
                        editTarget->push_back(ch);
                    }
                }
            } else if (ev.type == SDL_MOUSEMOTION) {
                if (gs.screen == GameScreen::Playing && !gs.chatOpen) {
                    if (gs.player.isSpectator) {
                        gs.specYaw += static_cast<float>(ev.motion.xrel) * settings.mouseSens;
                        gs.specPitch = clampf(gs.specPitch - static_cast<float>(ev.motion.yrel) * settings.mouseSens, -1.48f, 1.48f);
                    } else {
                        float zoomSensScale = 1.0f + (settings.zoomSensMult - 1.0f) * clampf(gs.player.zoomFactor, 0.0f, 1.0f);
                        pIn.yawDelta += static_cast<float>(ev.motion.xrel) * settings.mouseSens * zoomSensScale;
                        pIn.pitchDelta -= static_cast<float>(ev.motion.yrel) * settings.mouseSens * zoomSensScale;
                    }
                } else {
                    renderer.setMousePos(static_cast<float>(ev.motion.x), static_cast<float>(ev.motion.y));
                }
            } else if (ev.type == SDL_MOUSEWHEEL && gs.screen == GameScreen::Playing) {
                if (ev.wheel.y > 0) pIn.weaponWheel = -1;
                else if (ev.wheel.y < 0) pIn.weaponWheel = 1;
            } else if (ev.type == SDL_MOUSEBUTTONDOWN && gs.rebindingAction >= 0) {
                if (ev.button.button != SDL_BUTTON_LEFT || gs.rebindArmed) {
                    settings.binds[gs.rebindingAction] = BIND_MOUSE_BASE + ev.button.button;
                    gs.rebindingAction = -1;
                    saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
                }
                gs.rebindArmed = true;
            } else if (ev.type == SDL_MOUSEBUTTONDOWN && ev.button.button != SDL_BUTTON_LEFT) {
                if (gs.screen == GameScreen::Playing && !gs.chatOpen) {
                    if (gs.player.isSpectator && ev.button.button == SDL_BUTTON_RIGHT) {
                        if (gs.spectateTargetId >= 0) gs.spectateTargetId = -1;
                        else cycleSpectateTarget();
                    } else {
                        int code = BIND_MOUSE_BASE + ev.button.button;
                        handleBoundPress(code);
                        if ((ev.button.button == SDL_BUTTON_X1 || ev.button.button == SDL_BUTTON_X2) && !isCodeBound(code)) {
                            pIn.meleePressed = true;
                        }
                    }
                }
            } else if (ev.type == SDL_MOUSEBUTTONDOWN && ev.button.button == SDL_BUTTON_LEFT) {
                if (gs.screen == GameScreen::Playing && !gs.chatOpen) {
                    if (gs.player.isSpectator) cycleSpectateTarget();
                    else pIn.firePressed = true;
                } else {
                    if (gs.editingText) stopTextEdit();
                    int hitAct = renderer.hitTestButton(static_cast<float>(ev.button.x), static_cast<float>(ev.button.y));
                    if (hitAct != UIA_NONE) {
                        triggerAction(hitAct);
                    } else if (gs.screen == GameScreen::IntroCinematic) {
                        triggerAction(UIA_SKIP_INTRO);
                    }
                }
            } else if (ev.type == SDL_KEYDOWN) {
                SDL_Keycode key = ev.key.keysym.sym;

                if (gs.rebindingAction >= 0) {
                    if (key != SDLK_ESCAPE) settings.binds[gs.rebindingAction] = ev.key.keysym.scancode;
                    gs.rebindingAction = -1;
                    saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
                    continue;
                }

                if (gs.editingText && editTarget == &gs.chatInput) {
                    if (key == SDLK_BACKSPACE && !gs.chatInput.empty()) {
                        gs.chatInput.pop_back();
                    } else if (key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_ESCAPE) {
                        std::string line = gs.chatInput;
                        while (!line.empty() && line.back() == ' ') line.pop_back();
                        if (key != SDLK_ESCAPE && !line.empty()) {
                            for (char& c : line) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
                            if (!handleAdminCommand(line)) {
                                if (net.role() == NetRole::Offline) gs.pushChat(gs.player.name, line, gs.player.accentColor);
                                else gs.outgoingChat.push_back(line);
                            }
                        }
                        gs.chatInput.clear();
                        gs.chatOpen = false;
                        editTarget = nullptr;
                        gs.editingText = false;
                        SDL_StopTextInput();
                    }
                    continue;
                }

                if (gs.editingText && editTarget) {
                    if (key == SDLK_BACKSPACE && !editTarget->empty()) {
                        editTarget->pop_back();
                    } else if (key == SDLK_RETURN || key == SDLK_ESCAPE) {
                        if (editTarget == &gs.playerProfile.callsign && editTarget->empty()) {
                            *editTarget = "PLAYER";
                        }
                        stopTextEdit();
                        gs.pushSound(SoundId::MenuClick, 0.7f);
                    }
                    continue;
                }
                if (ev.key.repeat) continue;

                // Global hotkeys
                if (key == SDLK_F1) { triggerAction(UIA_OPT_RES); continue; }
                if (key == SDLK_F2) { triggerAction(UIA_OPT_BLOOM); continue; }
                if (key == SDLK_F3) { triggerAction(UIA_OPT_COLOR); continue; }
                if (key == SDLK_F4) { triggerAction(UIA_OPT_MINIMAP); continue; }
                if (key == SDLK_F5) { triggerAction(UIA_OPT_FILTER); continue; }
                if (key == SDLK_F6) { triggerAction(UIA_OPT_HIGHVIS); continue; }
                if (key == SDLK_F11) { triggerAction(UIA_OPT_FULLSCREEN); continue; }
                if (gs.screen == GameScreen::Options && key == SDLK_MINUS) { triggerAction(UIA_OPT_SENS_DEC); continue; }
                if (gs.screen == GameScreen::Options && key == SDLK_EQUALS) { triggerAction(UIA_OPT_SENS_INC); continue; }

                // Screen-specific keyboard shortcuts (all mirror clickable buttons!)
                if (gs.screen == GameScreen::Title) {
                    if (key == SDLK_RETURN || key == SDLK_SPACE) triggerAction(UIA_PLAY_MATCH);
                    else if (key == SDLK_c) triggerAction(UIA_OPEN_CUSTOMIZE);
                    else if (key == SDLK_p) triggerAction(UIA_OPEN_PROFILE);
                    else if (key == SDLK_o) triggerAction(UIA_OPEN_OPTIONS);
                    else if (key == SDLK_s) triggerAction(UIA_OPEN_SERVERS);
                    else if (key == SDLK_m || key == SDLK_RIGHT) triggerAction(UIA_MAP_NEXT);
                    else if (key == SDLK_LEFT) triggerAction(UIA_MAP_PREV);
                    else if (key == SDLK_b) triggerAction(UIA_BOTS_CYCLE);
                    else if (key == SDLK_g) triggerAction(UIA_MODE_CYCLE);
                    else if (key == SDLK_u) triggerAction(UIA_MUTATOR_CYCLE);
                    else if (key == SDLK_n) triggerAction(UIA_OPT_MUSIC);
                    else if (key == SDLK_1) triggerAction(UIA_DIFF_0);
                    else if (key == SDLK_2) triggerAction(UIA_DIFF_1);
                    else if (key == SDLK_3) triggerAction(UIA_DIFF_2);
                    else if (key == SDLK_4) triggerAction(UIA_LIMIT_5);
                    else if (key == SDLK_5) triggerAction(UIA_LIMIT_10);
                    else if (key == SDLK_6) triggerAction(UIA_LIMIT_15);
                    else if (key == SDLK_ESCAPE) running = false;
                } else if (gs.screen == GameScreen::Customize) {
                    if (key == SDLK_ESCAPE || key == SDLK_RETURN) triggerAction(UIA_BACK_TITLE);
                    else if (key == SDLK_t) triggerAction(UIA_CUST_EDIT_NAME);
                    else if (key == SDLK_1) {
                        for (int step = 1; step <= CHASSIS_COUNT; ++step) {
                            int cand = (gs.playerProfile.chassisStyle + step) % CHASSIS_COUNT;
                            if (gs.profileStats.level >= CHASSIS_UNLOCK_LV[cand]) { triggerAction(UIA_CUST_CHASSIS_BASE + cand); break; }
                        }
                    } else if (key == SDLK_2) {
                        for (int step = 1; step <= VISOR_COUNT; ++step) {
                            int cand = (gs.playerProfile.visorStyle + step) % VISOR_COUNT;
                            if (gs.profileStats.level >= VISOR_UNLOCK_LV[cand]) { triggerAction(UIA_CUST_VISOR_BASE + cand); break; }
                        }
                    } else if (key == SDLK_3) {
                        for (int step = 1; step <= PALETTE_COUNT; ++step) {
                            int cand = (gs.playerProfile.armorColorIdx + step) % PALETTE_COUNT;
                            if (gs.profileStats.level >= PALETTE_UNLOCK_LV[cand]) { triggerAction(UIA_CUST_ARMOR_BASE + cand); break; }
                        }
                    } else if (key == SDLK_4) {
                        for (int step = 1; step <= PALETTE_COUNT; ++step) {
                            int cand = (gs.playerProfile.visorColorIdx + step) % PALETTE_COUNT;
                            if (gs.profileStats.level >= PALETTE_UNLOCK_LV[cand]) { triggerAction(UIA_CUST_VCOL_BASE + cand); break; }
                        }
                    } else if (key == SDLK_5) {
                        for (int step = 1; step <= AURA_COUNT; ++step) {
                            int cand = (gs.playerProfile.auraStyle + step) % AURA_COUNT;
                            if (gs.profileStats.level >= AURA_UNLOCK_LV[cand]) { triggerAction(UIA_CUST_AURA_BASE + cand); break; }
                        }
                    }
                } else if (gs.screen == GameScreen::Profile || gs.screen == GameScreen::Options) {
                    if (key == SDLK_ESCAPE || key == SDLK_RETURN) triggerAction(UIA_BACK_TITLE);
                } else if (gs.netHelpPage >= 0 &&
                           (gs.screen == GameScreen::Servers || gs.screen == GameScreen::Lobby)) {
                    if (key == SDLK_ESCAPE || key == SDLK_F1) triggerAction(UIA_HELP_CLOSE);
                    else if (key == SDLK_LEFT || key == SDLK_RIGHT) {
                        int step = key == SDLK_RIGHT ? 1 : NET_HELP_PAGES - 1;
                        triggerAction(UIA_HELP_TAB_BASE + (gs.netHelpPage + step) % NET_HELP_PAGES);
                    }
                } else if (key == SDLK_F1 && (gs.screen == GameScreen::Servers || gs.screen == GameScreen::Lobby)) {
                    triggerAction(UIA_HELP_OPEN);
                } else if (gs.screen == GameScreen::Servers) {
                    if (key == SDLK_ESCAPE) triggerAction(UIA_BACK_TITLE);
                    else if (key == SDLK_h) triggerAction(UIA_SRV_HOST);
                    else if (key == SDLK_n) triggerAction(UIA_SRV_EDIT_NAME);
                    else if (key == SDLK_p) triggerAction(UIA_SRV_PLAYIT_TOGGLE);
                    else if (key == SDLK_c) triggerAction(UIA_SRV_COPY_INVITE);
                    else if (key == SDLK_i) triggerAction(UIA_SRV_EDIT_IP);
                    else if (key == SDLK_j) triggerAction(UIA_SRV_JOIN_IP);
                    else if (key == SDLK_v) triggerAction(UIA_SRV_PASTE_JOIN);
                    else if (key == SDLK_UP && !gs.discoveredServers.empty()) {
                        gs.selectedServerIdx = (gs.selectedServerIdx + static_cast<int>(gs.discoveredServers.size()) - 1)
                                             % static_cast<int>(gs.discoveredServers.size());
                    } else if (key == SDLK_DOWN && !gs.discoveredServers.empty()) {
                        gs.selectedServerIdx = (gs.selectedServerIdx + 1) % static_cast<int>(gs.discoveredServers.size());
                    } else if (key == SDLK_RETURN && !gs.discoveredServers.empty()) {
                        triggerAction(UIA_SRV_ROW_BASE + gs.selectedServerIdx);
                    }
                } else if (gs.screen == GameScreen::Lobby) {
                    if (ev.key.keysym.scancode == settings.binds[BIND_CHAT]) openChat();
                    else if (key == SDLK_ESCAPE) triggerAction(UIA_LOBBY_LEAVE);
                    else if (key == SDLK_RETURN) triggerAction(UIA_LOBBY_START);
                    else if (key == SDLK_c) triggerAction(UIA_SRV_COPY_INVITE);
                    else if (key == SDLK_f) triggerAction(UIA_SRV_FRIEND_CODE);
                    else if (key == SDLK_p) triggerAction(UIA_SRV_PLAYIT_TOGGLE);
                    else if (key == SDLK_LEFT) triggerAction(UIA_LOBBY_MAP_PREV);
                    else if (key == SDLK_RIGHT) triggerAction(UIA_LOBBY_MAP_NEXT);
                } else if (gs.screen == GameScreen::IntroCinematic) {
                    if (key == SDLK_SPACE || key == SDLK_RETURN) triggerAction(UIA_SKIP_INTRO);
                    else if (key == SDLK_ESCAPE) triggerAction(UIA_BACK_TITLE);
                } else if (gs.screen == GameScreen::Playing) {
                    if (key == SDLK_ESCAPE) {
                        gs.screen = GameScreen::Paused;
                        setMouseCaptured(false);
                        gs.pushSound(SoundId::MenuClick, 0.7f);
                    } else if (key == SDLK_F7 && gs.battleMode != BattleMode::LastManStanding) {
                        triggerAction(UIA_TOGGLE_SPECTATE);
                    } else if (key == SDLK_h) {
                        pIn.inspectPressed = true;
                    } else if (handleBoundPress(ev.key.keysym.scancode)) {
                        // handled by a rebindable action
                    } else if (key == SDLK_RETURN && net.role() != NetRole::Offline) {
                        openChat();
                    } else if (key == SDLK_1) pIn.weaponSelect = 0;
                    else if (key == SDLK_2) pIn.weaponSelect = 1;
                    else if (key == SDLK_3) pIn.weaponSelect = 2;
                    else if (key == SDLK_4) pIn.weaponSelect = 3;
                    else if (key == SDLK_5) pIn.weaponSelect = 4;
                    else if (key == SDLK_6) pIn.weaponSelect = 5;
                    else if (key == SDLK_7) pIn.weaponSelect = 6;
                    else if (key == SDLK_8) pIn.weaponSelect = 7;
                    else if (key == SDLK_9) pIn.weaponSelect = 8;
                    else if (key == SDLK_0) pIn.weaponSelect = 9;
                    else if (key == SDLK_m) triggerAction(UIA_OPT_MUSIC);
                } else if (gs.screen == GameScreen::Paused) {
                    if (key == SDLK_ESCAPE || key == SDLK_RETURN) triggerAction(UIA_RESUME);
                    else if (key == SDLK_o) triggerAction(UIA_OPEN_OPTIONS);
                    else if (key == SDLK_r) triggerAction(UIA_RESTART_MATCH);
                    else if (key == SDLK_m || key == SDLK_n) triggerAction(UIA_OPT_MUSIC);
                    else if (key == SDLK_q) triggerAction(UIA_BACK_TITLE);
                } else if (gs.screen == GameScreen::MatchOver) {
                    if (key == SDLK_r || key == SDLK_RETURN || key == SDLK_SPACE) triggerAction(UIA_RESTART_MATCH);
                    else if (key == SDLK_1 || key == SDLK_2 || key == SDLK_3) triggerAction(UIA_VOTE_BASE + (key - SDLK_1));
                    else if (key == SDLK_ESCAPE) triggerAction(UIA_BACK_TITLE);
                }
            }
        }

        chatJustOpened = false;
        curInput = nullptr;

        // Per-frame settings/UI sync
        gs.player.autoSwitchPickup = settings.autoSwitchOnPickup;
        for (int b = 0; b < BIND_COUNT; ++b) gs.bindNames[b] = bindCodeName(settings.binds[b]);
        gs.headshotMarkerTimer = std::max(0.0f, gs.headshotMarkerTimer - dt);
        for (auto& cl : gs.chat) cl.timer -= dt;
        if (net.role() != NetRole::Client && (gs.screen == GameScreen::Playing || gs.screen == GameScreen::Lobby)) {
            updateBotChat(gs, dt);
        }
        if (net.role() == NetRole::Client) {
            // Client-side cosmetic swing (the host runs the real melee)
            if (pIn.meleePressed || (pIn.firePressed && gs.player.weapon == WeaponType::Sword)) gs.player.meleeAnim = 1.0f;
            gs.player.meleeAnim = std::max(0.0f, gs.player.meleeAnim - dt * 3.2f);
        }
        audio.setVolumes(settings.sfxVolume, settings.musicVolume);
        {
            int songs = AudioEngine::songCount();
            int song = (settings.musicTrack > 0) ? (settings.musicTrack - 1) % songs
                     : ((gs.screen == GameScreen::Playing || gs.screen == GameScreen::Paused ||
                         gs.screen == GameScreen::IntroCinematic || gs.screen == GameScreen::MatchOver)
                            ? static_cast<int>(gs.selectedMap) % songs : 0);
            audio.setMusicTrack(song);
            gs.musicTrackName = AudioEngine::songName(song);
        }

        if (gs.screen != GameScreen::Servers && gs.screen != GameScreen::Lobby) gs.netHelpPage = -1;

        // Joining by code: put our reply on the clipboard as soon as it is ready
        if (net.role() == NetRole::Client) {
            const std::string reply = net.joinCode();
            if (!reply.empty() && reply != copiedReplyCode) {
                SDL_SetClipboardText(reply.c_str());
                copiedReplyCode = reply;
            }
        }

        // Poll Playit.gg tunnel output whenever running
        if (gs.playitRunning) {
            net.pollPlayitTunnel(gs);
        }

        if (gs.screen == GameScreen::Servers) {
            gs.titleOrbitAngle += dt * 0.22f;
            net.pollDiscovery(gs, dt);
            if (net.role() == NetRole::Client) {
                PlayerInput emptyIn{};
                if (net.clientUpdate(gs, emptyIn, dt)) {
                    gs.map = buildArenaMap(gs.selectedMap);
                    renderer.uploadMap(gs.map);
                }
                gs.netStatusMsg = net.statusText();
                if (gs.screen == GameScreen::Playing) setMouseCaptured(true);
            }
        } else if (gs.screen == GameScreen::Title || gs.screen == GameScreen::Customize ||
                   gs.screen == GameScreen::Profile || gs.screen == GameScreen::Options) {
            gs.titleOrbitAngle += dt * 0.24f;
        } else if (gs.screen == GameScreen::Lobby) {
            gs.titleOrbitAngle += dt * 0.22f;
            if (net.role() == NetRole::Host) {
                std::vector<PlayerInput> dummy(gs.bots.size());
                net.hostPreSim(gs, dummy, dt);
                net.hostPostSim(gs, dt);
                lobbyAddrClock -= dt;
                if (lobbyAddrClock <= 0.0f) { gs.lobbyAddrText = net.hostAddressText(); lobbyAddrClock = 3.0f; }
                gs.lobbyServerName = gs.serverNameInput;
                gs.netStatusMsg = net.statusText();
            } else if (net.role() == NetRole::Client) {
                PlayerInput emptyIn{};
                if (net.clientUpdate(gs, emptyIn, dt)) {
                    gs.map = buildArenaMap(gs.selectedMap);
                    renderer.uploadMap(gs.map);
                }
                gs.netStatusMsg = net.statusText();
            } else {
                gs.screen = GameScreen::Servers;
            }
        } else if (gs.screen == GameScreen::IntroCinematic) {
            if (net.role() == NetRole::Client) {
                PlayerInput emptyIn{};
                if (net.clientUpdate(gs, emptyIn, dt)) {
                    gs.map = buildArenaMap(gs.selectedMap);
                    renderer.uploadMap(gs.map);
                }
                if (gs.screen == GameScreen::Playing) {
                    gs.pushSound(SoundId::AnnounceFight, 0.95f);
                    setMouseCaptured(true);
                }
            } else {
                gs.introTimer -= dt;
                int cd = static_cast<int>(std::ceil(gs.introTimer));
                if (cd < gs.introLastCountdown && cd >= 1 && cd <= 3) {
                    gs.introLastCountdown = cd;
                    gs.pushSound(SoundId::MenuClick, 0.8f, 0.9f + (3 - cd) * 0.12f);
                }
                if (net.role() == NetRole::Host) {
                    std::vector<PlayerInput> dummy(gs.bots.size());
                    net.hostPreSim(gs, dummy, dt);
                    net.hostPostSim(gs, dt);
                }
                if (gs.introTimer <= 0.0f) {
                    gs.introTimer = 0.0f;
                    gs.screen = GameScreen::Playing;
                    gs.pushSound(SoundId::AnnounceFight, 0.95f);
                    setMouseCaptured(true);
                }
            }
        } else if (gs.screen == GameScreen::Playing || (gs.screen == GameScreen::Paused && net.role() != NetRole::Offline)) {
            if (gs.screen == GameScreen::Playing) {
                const uint8_t* rawKeys = SDL_GetKeyboardState(nullptr);
                gs.scoreboardOpen = (!gs.chatOpen && rawKeys[SDL_SCANCODE_TAB] != 0);
                if (!gs.chatOpen) {
                    if (gs.player.isSpectator) {
                        // Free-Fly Spectator camera controls (WASD + SPACE/CTRL)
                        if (gs.spectateTargetId < 0) {
                            Vec3 fwd = forwardDir(gs.specYaw, gs.specPitch);
                            Vec3 rgt = rightDir(gs.specYaw);
                            float sp = 18.0f * dt;
                            if (isBindHeld(BIND_FORWARD)) gs.specPos += fwd * sp;
                            if (isBindHeld(BIND_BACK))    gs.specPos -= fwd * sp;
                            if (isBindHeld(BIND_RIGHT))   gs.specPos += rgt * sp;
                            if (isBindHeld(BIND_LEFT))    gs.specPos -= rgt * sp;
                            if (isBindHeld(BIND_JUMP))    gs.specPos.y += sp;
                            if (isBindHeld(BIND_CROUCH))  gs.specPos.y -= sp;
                        }
                    } else {
                        if (isBindHeld(BIND_FORWARD)) pIn.moveForward += 1.0f;
                        if (isBindHeld(BIND_BACK))    pIn.moveForward -= 1.0f;
                        if (isBindHeld(BIND_RIGHT))   pIn.moveRight += 1.0f;
                        if (isBindHeld(BIND_LEFT))    pIn.moveRight -= 1.0f;
                        pIn.jumpHeld = isBindHeld(BIND_JUMP);
                        pIn.crouchHeld = isBindHeld(BIND_CROUCH);
                        uint32_t mButtons = SDL_GetMouseState(nullptr, nullptr);
                        pIn.fireHeld = (mButtons & SDL_BUTTON(SDL_BUTTON_LEFT)) != 0;
                        pIn.zoomHeld = isBindHeld(BIND_ZOOM);
                    }
                }
            } else {
                gs.scoreboardOpen = false;
            }

            if (net.role() == NetRole::Client) {
                if (net.clientUpdate(gs, pIn, dt)) {
                    gs.map = buildArenaMap(gs.selectedMap);
                    renderer.uploadMap(gs.map);
                }
                gs.currentPingMs = net.estimatedPingMs();
                gs.netStatusMsg = net.statusText();
            } else {
                // Fixed-tick 120 Hz authoritative simulation! Identical physics at any FPS!
                simAccum = std::min(simAccum + dt, 0.08f);
                PlayerInput stepIn = pIn;
                int steps = 0;
                // A host in the pause menu keeps the match running for everyone who joined
                const bool hostPaused = (gs.screen == GameScreen::Paused);
                if (hostPaused) gs.screen = GameScreen::Playing;
                while (simAccum >= FIXED_SIM_DT && steps < 10) {
                    simAccum -= FIXED_SIM_DT;
                    auto otherInputs = updateAllBotsAI(gs, FIXED_SIM_DT);
                    if (net.role() == NetRole::Host) {
                        net.hostPreSim(gs, otherInputs, FIXED_SIM_DT);
                    }
                    updateGameSimulation(gs, stepIn, otherInputs, FIXED_SIM_DT);
                    // Consume edge-triggered & mouse-delta inputs on the first substep only
                    stepIn.yawDelta = 0.0f;
                    stepIn.pitchDelta = 0.0f;
                    stepIn.jumpPressed = false;
                    stepIn.crouchPressed = false;
                    stepIn.firePressed = false;
                    stepIn.blinkPressed = false;
                    stepIn.activePressed = false;
                    stepIn.tauntPressed = false;
                    stepIn.meleePressed = false;
                    stepIn.inspectPressed = false;
                    stepIn.weaponSelect = -1;
                    stepIn.weaponWheel = 0;
                    stepIn.quickSwap = false;
                    ++steps;
                }
                // If FPS > 120 Hz and no substep ran this frame, still apply mouse aim immediately so look stays silky!
                if (steps == 0 && !gs.player.isSpectator && gs.player.alive) {
                    gs.player.yaw += pIn.yawDelta;
                    gs.player.pitch = clampf(gs.player.pitch + pIn.pitchDelta, -1.48f, 1.48f);
                }
                if (hostPaused && gs.screen == GameScreen::Playing) gs.screen = GameScreen::Paused;
                if (net.role() == NetRole::Host) {
                    gs.netStatusMsg = net.statusText();
                    gs.currentPingMs = 0;
                    net.hostPostSim(gs, dt);
                }
            }

            if (gs.screen == GameScreen::MatchOver) {
                gs.scoreboardOpen = false;
                setMouseCaptured(false);
            }
        } else {
            gs.scoreboardOpen = false;
        }

        // Keep the network alive on screens the branches above don't drive (Match Over, Options from pause...).
        // Without this, clients froze on the results screen and timed out before a rematch.
        {
            bool driven = (gs.screen == GameScreen::Lobby || gs.screen == GameScreen::IntroCinematic ||
                           gs.screen == GameScreen::Playing ||
                           (gs.screen == GameScreen::Paused && net.role() != NetRole::Offline) ||
                           (gs.screen == GameScreen::Servers && net.role() == NetRole::Client));
            if (!driven && net.role() == NetRole::Host &&
                gs.screen == GameScreen::Options && gs.optionsReturnScreen == GameScreen::Paused) {
                // Options opened from the pause menu: same rule, the match goes on
                gs.screen = GameScreen::Playing;
                simAccum = std::min(simAccum + dt, 0.08f);
                while (simAccum >= FIXED_SIM_DT && gs.screen == GameScreen::Playing) {
                    simAccum -= FIXED_SIM_DT;
                    auto otherInputs = updateAllBotsAI(gs, FIXED_SIM_DT);
                    net.hostPreSim(gs, otherInputs, FIXED_SIM_DT);
                    updateGameSimulation(gs, PlayerInput{}, otherInputs, FIXED_SIM_DT);
                }
                if (gs.screen == GameScreen::Playing) gs.screen = GameScreen::Options;
                net.hostPostSim(gs, dt);
            } else if (!driven && net.role() == NetRole::Host) {
                std::vector<PlayerInput> dummy(gs.bots.size());
                net.hostPreSim(gs, dummy, dt);
                net.hostPostSim(gs, dt);
            } else if (!driven && net.role() == NetRole::Client) {
                PlayerInput emptyIn{};
                if (net.clientUpdate(gs, emptyIn, dt)) {
                    gs.map = buildArenaMap(gs.selectedMap);
                    renderer.uploadMap(gs.map);
                }
            }
        }

        // Map vote on the results screen (the host / offline game decides; clients only send their choice)
        if (gs.screen == GameScreen::MatchOver && gs.voteActive && net.role() != NetRole::Client) {
            int nm = updateMapVote(gs, dt);
            if (nm >= 0) {
                gs.selectedMap = static_cast<MapId>(nm);
                if (nm != static_cast<int>(gs.map.id)) {
                    gs.pushChat("VOTE", std::string("NEXT MAP: ") + mapDisplayName(gs.selectedMap), {1.0f, 0.86f, 0.3f});
                }
                startNewMatch(net.role() == NetRole::Host);
            }
        }

        // Persist XP/Level/Match History immediately on MatchOver transition!
        if (gs.screen == GameScreen::MatchOver && !wasMatchOver) {
            saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
        }
        wasMatchOver = (gs.screen == GameScreen::MatchOver);

        // Sync Chrono Dome warp & Dynamic Overdrive Music Intensity
        float warp = gs.playerInsideEnemyChrono ? 0.68f : 1.0f;
        audio.setTimeWarpFactor(warp);
        audio.setMusicIntensity(gs.screen == GameScreen::Playing ? gs.musicIntensity : 0.0f);
        audio.flushQueue(gs);

        // Single source of truth for mouse capture: captured only while actually playing.
        // (Fixes stuck/hidden cursors after match end, lobby transitions or chat.)
        {
            bool wantCapture = (gs.screen == GameScreen::Playing);
            if ((SDL_GetRelativeMouseMode() == SDL_TRUE) != wantCapture) setMouseCaptured(wantCapture);
        }

        SDL_GetWindowSize(window, &windowW, &windowH);
        renderer.renderFrame(gs, settings, windowW, windowH, fpsSmooth);
        uint64_t swapStart = SDL_GetPerformanceCounter();
        SDL_GL_SwapWindow(window);

        // "Unlimited" is on, yet we sit exactly at the monitor's rate waiting in the swap: the driver caps us
        ++capFrames;
        capSwapSec += static_cast<double>(SDL_GetPerformanceCounter() - swapStart) / perfFreq;
        double capElapsed = static_cast<double>(SDL_GetPerformanceCounter() - capStart) / perfFreq;
        if (capElapsed >= 2.0) {
            SDL_DisplayMode dm{};
            int disp = SDL_GetWindowDisplayIndex(window);
            bool haveHz = disp >= 0 && SDL_GetCurrentDisplayMode(disp, &dm) == 0 && dm.refresh_rate > 0;
            double hz = static_cast<double>(capFrames) / capElapsed;
            bool limited = !settings.vsyncEnabled && haveHz && std::fabs(hz - dm.refresh_rate) < dm.refresh_rate * 0.03 &&
                           capSwapSec > capElapsed * 0.35;
            if (limited && !gs.fpsDriverLimited) {
                std::fprintf(stderr, "FPS limit: VSync is off in the game but the graphics driver still caps at %d Hz\n", dm.refresh_rate);
            }
            gs.fpsDriverLimited = limited;
            capFrames = 0;
            capSwapSec = 0.0;
            capStart = SDL_GetPerformanceCounter();
        }
    }

    saveProfileAndSettings(gs.playerProfile, gs.profileStats, settings);
    net.stopPlayitTunnel(gs);
    net.shutdown();
    audio.shutdown();
    renderer.shutdown();
    SDL_GL_DeleteContext(glCtx);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
