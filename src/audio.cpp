#include "audio.h"

#include <SDL2/SDL.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace rf {

namespace {

constexpr int SAMPLE_RATE = 44100;
constexpr float INV_SR = 1.0f / static_cast<float>(SAMPLE_RATE);
constexpr int MAX_VOICES = 40;
constexpr int SOUND_COUNT = static_cast<int>(SoundId::COUNT);

struct Rng {
    uint32_t s = 0x5A17C93Du;
    explicit Rng(uint32_t seed) : s(seed ? seed : 0x5A17C93Du) {}
    float nextSigned() {
        uint32_t x = s;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        s = x;
        return (static_cast<float>(x & 0x00FFFFFFu) / 8388608.0f) - 1.0f;
    }
};

inline float fastTri(float phase) {
    float p = phase - std::floor(phase);
    return 4.0f * std::abs(p - 0.5f) - 1.0f;
}

inline float fastSaw(float phase) {
    float p = phase - std::floor(phase);
    return 2.0f * p - 1.0f;
}

inline float fastSquare(float phase) {
    float p = phase - std::floor(phase);
    return p < 0.5f ? 1.0f : -1.0f;
}

inline float softClip(float x) {
    return std::tanh(x);
}

// Subtle PS1-era 12-bit/13-bit quantization grit + saturation
inline float retroCrunch(float x, float drive = 1.15f, float levels = 2048.0f) {
    float y = std::tanh(x * drive);
    return std::round(y * levels) / levels;
}

inline float envAR(float t, float attack, float dur, float decayPow = 1.5f) {
    if (t < 0.0f || t >= dur) return 0.0f;
    float a = attack > 1e-5f ? clampf(t / attack, 0.0f, 1.0f) : 1.0f;
    float r = clampf(1.0f - (t - attack) / std::max(1e-5f, dur - attack), 0.0f, 1.0f);
    return a * std::pow(r, decayPow);
}

inline float midiToHz(int midi) {
    return 440.0f * std::pow(2.0f, static_cast<float>(midi - 69) / 12.0f);
}

void normalizePeak(std::vector<float>& buf, float targetPeak = 0.92f) {
    float peak = 0.0f;
    for (float s : buf) {
        peak = std::max(peak, std::abs(s));
    }
    if (peak > 1e-5f) {
        float g = targetPeak / peak;
        for (float& s : buf) {
            s *= g;
        }
    }
    // Gentle 3ms tail fadeout to guarantee zero clicks
    int fadeN = std::min(static_cast<int>(buf.size()), 128);
    for (int i = 0; i < fadeN; ++i) {
        float f = static_cast<float>(fadeN - 1 - i) / static_cast<float>(fadeN);
        buf[buf.size() - static_cast<size_t>(fadeN - i)] *= f;
    }
}

// ============================================================================
// Formant-Synthesized PS2 Robotic/Vocoder Voice Engine
// ============================================================================

struct BiquadBandpass {
    float b0 = 0.0f, b1 = 0.0f, b2 = 0.0f;
    float a1 = 0.0f, a2 = 0.0f;
    float x1 = 0.0f, x2 = 0.0f;
    float y1 = 0.0f, y2 = 0.0f;

    void setFreqQ(float fc, float q) {
        float f = clampf(fc, 65.0f, 11500.0f);
        float qq = clampf(q, 0.7f, 24.0f);
        float w0 = TWO_PI * f * INV_SR;
        float cosW = std::cos(w0);
        float sinW = std::sin(w0);
        float alpha = sinW / (2.0f * qq);
        float invA0 = 1.0f / (1.0f + alpha);
        b0 = alpha * invA0;
        b1 = 0.0f;
        b2 = -alpha * invA0;
        a1 = (-2.0f * cosW) * invA0;
        a2 = (1.0f - alpha) * invA0;
    }

    inline float process(float x) {
        float y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
        x2 = x1;
        x1 = x;
        y2 = y1;
        y1 = y;
        return y;
    }
};

struct VocoderSyllable {
    float startTime = 0.0f;
    float duration = 0.25f;
    float pitchStart = 120.0f;
    float pitchEnd = 100.0f;
    float f1Start = 600.0f;
    float f1End = 550.0f;
    float f2Start = 1400.0f;
    float f2End = 1300.0f;
    float f3 = 2600.0f;
    float leadNoiseDur = 0.025f;
    float leadNoiseHz = 2400.0f;
    float tailNoiseDur = 0.0f;
    float tailNoiseHz = 3200.0f;
    float gain = 1.0f;
};

struct VocoderVoiceProfile {
    float q1 = 5.5f;
    float q2 = 7.2f;
    float q3 = 9.0f;
    float subOctave = 0.36f;
    float ringModHz = 0.0f;
    float ringModMix = 0.0f;
    float pulseWidth = 0.30f;
    float noiseBreath = 0.08f;
    float chorusMix = 0.30f;
    float chorusDelayMs = 11.0f;
    float reverbMix = 0.26f;
    float reverbDelayMs = 64.0f;
    float drive = 1.65f;
    float quantLevels = 1024.0f;
};

std::vector<float> synthVocoderPhrase(float totalSeconds,
                                      const std::vector<VocoderSyllable>& syllables,
                                      const VocoderVoiceProfile& prof,
                                      Rng& rng) {
    size_t numSamples = static_cast<size_t>(std::max(1, static_cast<int>(totalSeconds * SAMPLE_RATE)));
    std::vector<float> dry(numSamples, 0.0f);

    float glottalPh = 0.0f;
    float subPh = 0.0f;
    float ringPh = 0.0f;
    float chestLp = 0.0f;

    BiquadBandpass bp1, bp2, bp3, bpCons;
    bp1.setFreqQ(550.0f, prof.q1);
    bp2.setFreqQ(1450.0f, prof.q2);
    bp3.setFreqQ(2650.0f, prof.q3);
    bpCons.setFreqQ(2600.0f, 2.2f);

    for (size_t i = 0; i < numSamples; ++i) {
        float t = static_cast<float>(i) * INV_SR;
        float n = rng.nextSigned();

        // Find active syllable (if any)
        const VocoderSyllable* active = nullptr;
        float localT = 0.0f;
        float u = 0.0f;
        for (const auto& syl : syllables) {
            if (t >= syl.startTime && t < syl.startTime + syl.duration) {
                active = &syl;
                localT = t - syl.startTime;
                u = clampf(localT / std::max(1e-4f, syl.duration), 0.0f, 1.0f);
                break;
            }
        }

        float f0 = 110.0f;
        float f1 = 550.0f, f2 = 1450.0f, f3 = 2650.0f;
        float voiceEnv = 0.0f;
        float consEnv = 0.0f;
        float consHz = 2600.0f;
        float sylGain = 1.0f;

        if (active) {
            // Smooth S-curve pitch & formant glides
            float uSmooth = u * u * (3.0f - 2.0f * u);
            float microVib = 1.0f + 0.008f * std::sin(TWO_PI * 5.8f * t);
            f0 = (active->pitchStart + (active->pitchEnd - active->pitchStart) * uSmooth) * microVib;
            f1 = active->f1Start + (active->f1End - active->f1Start) * uSmooth;
            f2 = active->f2Start + (active->f2End - active->f2Start) * uSmooth;
            f3 = active->f3;
            sylGain = active->gain;

            // Voiced envelope starts slightly after lead consonant onset
            float voiceDelay = active->leadNoiseDur * 0.45f;
            float voiceDur = std::max(0.02f, active->duration - voiceDelay - active->tailNoiseDur * 0.35f);
            float vt = localT - voiceDelay;
            if (vt >= 0.0f && vt < voiceDur) {
                float atk = clampf(vt / 0.014f, 0.0f, 1.0f);
                float rel = clampf((voiceDur - vt) / 0.032f, 0.0f, 1.0f);
                voiceEnv = atk * std::pow(rel, 0.75f);
            }

            // Lead consonant noise burst (F, S, K, T, D, SH, V, B)
            if (active->leadNoiseDur > 1e-4f && localT < active->leadNoiseDur) {
                consEnv = envAR(localT, 0.003f, active->leadNoiseDur, 1.4f) * 0.85f;
                consHz = active->leadNoiseHz;
            }
            // Tail consonant noise burst (-T, -D, -ST, -K)
            if (active->tailNoiseDur > 1e-4f) {
                float tailStart = active->duration - active->tailNoiseDur;
                if (localT >= tailStart) {
                    float tt = localT - tailStart;
                    float te = envAR(tt, 0.002f, active->tailNoiseDur, 1.6f) * 0.75f;
                    if (te > consEnv) {
                        consEnv = te;
                        consHz = active->tailNoiseHz;
                    }
                }
            }
        }

        // Update formant biquad coefficients every 8 samples (fast & smooth)
        if ((i & 7u) == 0u) {
            bp1.setFreqQ(f1, prof.q1);
            bp2.setFreqQ(f2, prof.q2);
            bp3.setFreqQ(f3, prof.q3);
            bpCons.setFreqQ(consHz, 2.0f);
        }

        // Glottal sawtooth + pulse carrier
        glottalPh += f0 * INV_SR;
        if (glottalPh >= 1.0f) glottalPh -= std::floor(glottalPh);
        subPh += (f0 * 0.5f) * INV_SR;
        if (subPh >= 1.0f) subPh -= std::floor(subPh);

        float saw = fastSaw(glottalPh);
        float pulse = (glottalPh < prof.pulseWidth) ? 1.0f : -1.0f;
        float glottal = (saw * 0.62f + pulse * 0.38f + n * prof.noiseBreath) * voiceEnv;

        if (prof.ringModHz > 1.0f && prof.ringModMix > 1e-4f) {
            ringPh += prof.ringModHz * INV_SR;
            if (ringPh >= 1.0f) ringPh -= std::floor(ringPh);
            float rm = std::sin(ringPh * TWO_PI);
            glottal = glottal * (1.0f - prof.ringModMix) + (glottal * rm) * prof.ringModMix;
        }

        // Parallel 3-band formant resonator + sub-octave chest presence
        float formants = bp1.process(glottal) * 2.2f +
                         bp2.process(glottal) * 1.75f +
                         bp3.process(glottal) * 1.15f;

        float subRaw = (std::sin(subPh * TWO_PI) * 0.7f + fastSaw(subPh) * 0.3f) * voiceEnv;
        chestLp += (subRaw - chestLp) * 0.08f;
        float consonant = bpCons.process(n) * consEnv * 1.9f;

        dry[i] = (formants + chestLp * prof.subOctave + consonant) * sylGain;
    }

    // Metallic PS2 radio chorus + arena PA slapback reverb
    std::vector<float> out(numSamples, 0.0f);
    size_t maxDelay = static_cast<size_t>(SAMPLE_RATE * 0.30f);
    std::vector<float> chorusBuf(maxDelay, 0.0f);
    std::vector<float> revBuf(maxDelay, 0.0f);
    size_t writeIdx = 0;
    float revLp = 0.0f;

    float baseChorusSamp = clampf(prof.chorusDelayMs * 0.001f * SAMPLE_RATE, 32.0f, static_cast<float>(maxDelay - 16));
    size_t tap1 = static_cast<size_t>(clampf(prof.reverbDelayMs * 0.001f * SAMPLE_RATE, 64.0f, static_cast<float>(maxDelay - 16)));
    size_t tap2 = static_cast<size_t>(clampf(prof.reverbDelayMs * 1.47f * 0.001f * SAMPLE_RATE, 64.0f, static_cast<float>(maxDelay - 16)));
    size_t tap3 = static_cast<size_t>(clampf(prof.reverbDelayMs * 2.09f * 0.001f * SAMPLE_RATE, 64.0f, static_cast<float>(maxDelay - 16)));

    for (size_t i = 0; i < numSamples; ++i) {
        float t = static_cast<float>(i) * INV_SR;
        float x = dry[i];

        // Metallic radio chorus with subtle LFO modulation
        float modDelay = baseChorusSamp + std::sin(TWO_PI * 5.6f * t) * (1.7f * 0.001f * SAMPLE_RATE);
        size_t dInt = static_cast<size_t>(clampf(modDelay, 16.0f, static_cast<float>(maxDelay - 4)));
        size_t rIdx = (writeIdx + maxDelay - dInt) % maxDelay;
        float cSample = chorusBuf[rIdx];
        chorusBuf[writeIdx] = x + cSample * 0.28f;
        float chorused = x + cSample * prof.chorusMix;

        // Multi-tap damped arena PA echo
        float r1 = revBuf[(writeIdx + maxDelay - tap1) % maxDelay];
        float r2 = revBuf[(writeIdx + maxDelay - tap2) % maxDelay];
        float r3 = revBuf[(writeIdx + maxDelay - tap3) % maxDelay];
        float revTap = r1 * 0.56f + r2 * 0.34f + r3 * 0.22f;
        revLp += (revTap - revLp) * 0.36f;
        revBuf[writeIdx] = chorused + revLp * 0.38f;

        writeIdx = (writeIdx + 1) % maxDelay;

        float wet = chorused + revLp * prof.reverbMix;
        out[i] = retroCrunch(wet, prof.drive, prof.quantLevels);
    }

    return out;
}

// ============================================================================
// Spoken English Voice WAV Loader (SDL_LoadWAV + SDL_BuildAudioCVT)
// ============================================================================

struct VoiceWavMapping {
    SoundId id;
    const char* filename;
};

constexpr VoiceWavMapping VOICE_WAV_TABLE[] = {
    {SoundId::AnnounceFight,        "fight.wav"},
    {SoundId::AnnounceFirstBlood,   "first_blood.wav"},
    {SoundId::AnnounceDoubleKill,   "double_kill.wav"},
    {SoundId::AnnounceTripleKill,   "triple_kill.wav"},
    {SoundId::AnnounceMultiKill,    "multi_kill.wav"},
    {SoundId::AnnounceAirshot,      "airshot.wav"},
    {SoundId::AnnounceCoreNuke,     "core_nuke.wav"},
    {SoundId::AnnounceHeadshot,     "headshot.wav"},
    {SoundId::AnnounceSlideKill,    "slide_kill.wav"},
    {SoundId::AnnounceRevenge,      "revenge.wav"},
    {SoundId::AnnounceUnstoppable,  "unstoppable.wav"},
    {SoundId::AnnounceGodlike,      "godlike.wav"},
    {SoundId::AnnounceMatchPoint,   "match_point.wav"},
    {SoundId::AnnounceFlagTaken,    "flag_taken.wav"},
    {SoundId::AnnounceFlagCaptured, "flag_captured.wav"},
    {SoundId::AnnounceFlagReturned, "flag_returned.wav"},
    {SoundId::AnnounceKillingSpree, "killing_spree.wav"},
    {SoundId::AnnounceRampage,      "rampage.wav"},
    {SoundId::AnnounceComeback,     "comeback.wav"},
    {SoundId::AnnounceOneMinute,    "one_minute.wav"},
    {SoundId::AnnounceFinalKill,    "final_kill.wav"},
    {SoundId::AnnounceWhatAFinish,  "what_a_finish.wav"},
    {SoundId::AnnounceVictory,      "victory.wav"},
    {SoundId::AnnounceDefeat,       "defeat.wav"},
    {SoundId::BotVoiceVex,          "bot_vex.wav"},
    {SoundId::BotVoiceKraken,       "bot_kraken.wav"},
    {SoundId::BotVoiceNyx,          "bot_nyx.wav"},
    {SoundId::BotVoiceVolt,         "bot_volt.wav"},
    {SoundId::BotVoiceTitan,        "bot_titan.wav"},
    {SoundId::PlayerTaunt,          "player_taunt.wav"}
};

inline bool isAnnouncerSound(SoundId id) {
    return id >= SoundId::AnnounceFight && id <= SoundId::AnnounceDefeat;
}

inline bool isVoiceSound(SoundId id) {
    return id >= SoundId::AnnounceFight && id <= SoundId::PlayerTaunt;
}

const char* voiceWavFilename(SoundId id) {
    for (const auto& entry : VOICE_WAV_TABLE) {
        if (entry.id == id) {
            return entry.filename;
        }
    }
    return nullptr;
}

bool loadVoiceWav(const char* filename, std::vector<float>& outSamples) {
    outSamples.clear();
    if (!filename || !filename[0]) return false;

    std::vector<std::string> candidates;
    std::string baseDir;
    char* basePath = SDL_GetBasePath();
    if (basePath) {
        baseDir = basePath;
        SDL_free(basePath);
        candidates.push_back(baseDir + "assets/voices/" + filename);
    }
    candidates.push_back(std::string("assets/voices/") + filename);
    if (!baseDir.empty()) {
        candidates.push_back(baseDir + "../assets/voices/" + filename);
    }

    SDL_AudioSpec spec{};
    Uint8* wavBuf = nullptr;
    Uint32 wavLen = 0;

    for (const auto& path : candidates) {
        if (SDL_LoadWAV(path.c_str(), &spec, &wavBuf, &wavLen) != nullptr) {
            break;
        }
        wavBuf = nullptr;
        wavLen = 0;
    }

    if (!wavBuf || wavLen == 0) {
        if (wavBuf) SDL_FreeWAV(wavBuf);
        return false;
    }

    SDL_AudioCVT cvt{};
    int buildRes = SDL_BuildAudioCVT(&cvt,
                                     spec.format, spec.channels, spec.freq,
                                     AUDIO_F32SYS, 1, SAMPLE_RATE);
    if (buildRes < 0) {
        SDL_FreeWAV(wavBuf);
        return false;
    }

    if (buildRes == 0) {
        // Already 44100Hz F32 mono
        size_t numFloats = static_cast<size_t>(wavLen) / sizeof(float);
        outSamples.resize(numFloats);
        if (numFloats > 0) {
            std::memcpy(outSamples.data(), wavBuf, numFloats * sizeof(float));
        }
        SDL_FreeWAV(wavBuf);
    } else {
        size_t mult = static_cast<size_t>(std::max(1, cvt.len_mult));
        std::vector<Uint8> convBuf(static_cast<size_t>(wavLen) * mult);
        std::memcpy(convBuf.data(), wavBuf, wavLen);
        SDL_FreeWAV(wavBuf);

        cvt.buf = convBuf.data();
        cvt.len = static_cast<int>(wavLen);
        if (SDL_ConvertAudio(&cvt) != 0 || cvt.len_cvt <= 0) {
            return false;
        }

        size_t numFloats = static_cast<size_t>(cvt.len_cvt) / sizeof(float);
        outSamples.resize(numFloats);
        std::memcpy(outSamples.data(), cvt.buf, numFloats * sizeof(float));
    }

    if (outSamples.empty()) {
        return false;
    }

    normalizePeak(outSamples, 0.98f);
    return true;
}

// ============================================================================
// Procedural Retro SFX Synthesizer (All SoundIds + Formant Voice Fallbacks)
// ============================================================================

std::vector<float> synthSound(SoundId id) {
    Rng rng(0x99100001u + static_cast<uint32_t>(id) * 7919u);

    auto makeBuf = [](float seconds) {
        return std::vector<float>(static_cast<size_t>(std::max(1, static_cast<int>(seconds * SAMPLE_RATE))), 0.0f);
    };

    switch (id) {
        case SoundId::ShotgunFire: {
            auto buf = makeBuf(0.46f);
            float thumpPh = 0.0f;
            float lp = 0.0f;
            float hpPrev = 0.0f, hpOut = 0.0f;
            float pumpLp = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float n = rng.nextSigned();

                // Massive low-end cannon thump (155Hz -> 36Hz)
                float fThump = 36.0f + 125.0f * std::exp(-t * 32.0f);
                thumpPh += fThump * INV_SR;
                float thump = std::sin(thumpPh * TWO_PI) * std::exp(-t * 16.0f) * 1.15f;

                // Filtered explosive white-noise blast + sharp crack transient
                float cutoff = 0.08f + 0.55f * std::exp(-t * 14.0f);
                lp += (n - lp) * cutoff;
                float blast = lp * envAR(t, 0.002f, 0.24f, 1.8f) * 1.25f;
                float crack = n * std::exp(-t * 95.0f) * 0.9f;

                // Crisp mechanical pump-action CHICK-CHACK at 0.22s & 0.31s
                float pump = 0.0f;
                hpOut = 0.72f * (hpOut + n - hpPrev);
                hpPrev = n;
                pumpLp += (hpOut - pumpLp) * 0.35f;

                if (t >= 0.22f && t < 0.295f) {
                    float pt = t - 0.22f;
                    float clickEnv = envAR(pt, 0.002f, 0.07f, 2.2f);
                    float metal = std::sin(TWO_PI * 1950.0f * pt) * 0.35f + pumpLp * 0.85f;
                    pump += metal * clickEnv * 0.62f;
                }
                if (t >= 0.305f && t < 0.39f) {
                    float pt = t - 0.305f;
                    float clickEnv = envAR(pt, 0.002f, 0.08f, 2.0f);
                    float metal = std::sin(TWO_PI * 1480.0f * pt) * 0.4f + pumpLp * 0.9f;
                    pump += metal * clickEnv * 0.68f;
                }

                buf[i] = retroCrunch(thump + blast + crack + pump, 1.55f, 1024.0f);
            }
            normalizePeak(buf, 0.96f);
            return buf;
        }

        case SoundId::PulseFire: {
            // Crisp punchy high-rate sci-fi carbine TAK-ZAP (~0.095s)
            auto buf = makeBuf(0.095f);
            float bodyPh = 0.0f;
            float zapPh = 0.0f;
            float modPh = 0.0f;
            float hpPrev = 0.0f, hpOut = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float n = rng.nextSigned();
                hpOut = 0.80f * (hpOut + n - hpPrev);
                hpPrev = n;

                // Snappy mechanical TAK body transient
                float fBody = 76.0f + 185.0f * std::exp(-t * 78.0f);
                bodyPh += fBody * INV_SR;
                float takBody = std::sin(bodyPh * TWO_PI) * envAR(t, 0.001f, 0.052f, 2.2f) * 0.95f;
                float takClick = (hpOut * 0.85f + std::sin(TWO_PI * 2280.0f * t) * 0.45f) *
                                 std::exp(-t * 145.0f) * 0.90f;

                // Tight crisp sci-fi carbine ZAP chirp (1720Hz -> 310Hz)
                float fZap = 310.0f + 1410.0f * std::exp(-t * 42.0f);
                zapPh += fZap * INV_SR;
                modPh += (fZap * 1.5f) * INV_SR;
                float zap = std::sin(zapPh * TWO_PI + 1.45f * std::sin(modPh * TWO_PI) * std::exp(-t * 28.0f)) *
                            envAR(t, 0.0015f, 0.092f, 1.85f) * 0.82f;

                buf[i] = retroCrunch(takBody + takClick + zap, 1.42f, 1536.0f);
            }
            normalizePeak(buf, 0.88f);
            return buf;
        }

        case SoundId::RocketFire: {
            auto buf = makeBuf(0.56f);
            float ph = 0.0f;
            float lp1 = 0.0f, lp2 = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float n = rng.nextSigned();

                // Tube launch THOOMP
                float f = 46.0f + 165.0f * std::exp(-t * 24.0f);
                ph += f * INV_SR;
                float thoomp = (std::sin(ph * TWO_PI) * 0.75f + fastTri(ph) * 0.35f) *
                               envAR(t, 0.003f, 0.18f, 1.6f);

                // Roaring rocket motor whoosh with resonant sweep & flutter
                float cut = 0.06f + 0.38f * std::exp(-std::abs(t - 0.12f) * 6.0f);
                lp1 += (n - lp1) * cut;
                lp2 += (lp1 - lp2) * (cut * 0.85f);
                float flutter = 0.82f + 0.18f * std::sin(TWO_PI * 38.0f * t);
                float whoosh = (lp1 - lp2 * 0.45f) * envAR(t, 0.025f, 0.55f, 1.35f) * flutter * 2.1f;

                buf[i] = retroCrunch(thoomp * 1.1f + whoosh, 1.45f, 1024.0f);
            }
            normalizePeak(buf, 0.92f);
            return buf;
        }

        case SoundId::RocketExplode: {
            auto buf = makeBuf(0.95f);
            float subPh = 0.0f;
            float lpLow = 0.0f;
            float lpMid = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float n = rng.nextSigned();

                // Resonant sub-bass seismic boom (115Hz -> 24Hz)
                float fSub = 24.0f + 92.0f * std::exp(-t * 12.0f);
                subPh += fSub * INV_SR;
                float sub = std::sin(subPh * TWO_PI) * envAR(t, 0.004f, 0.75f, 1.5f) * 1.35f;

                // Heavy rolling explosion roar
                float cLow = 0.03f + 0.18f * std::exp(-t * 5.0f);
                lpLow += (n - lpLow) * cLow;
                float roar = lpLow * envAR(t, 0.005f, 0.92f, 1.6f) * 2.8f;

                // Crackling debris & shockwave burst
                lpMid += (n - lpMid) * 0.48f;
                float crackleGate = (std::abs(n) > 0.78f) ? 1.0f : 0.2f;
                float debris = (n - lpMid) * crackleGate * envAR(t, 0.002f, 0.55f, 1.9f) * 0.85f;
                float shock = n * std::exp(-t * 55.0f) * 1.0f;

                buf[i] = retroCrunch(sub + roar + debris + shock, 1.85f, 1024.0f);
            }
            normalizePeak(buf, 0.98f);
            return buf;
        }

        case SoundId::RailFire: {
            auto buf = makeBuf(0.68f);
            float ph = 0.0f;
            float subPh = 0.0f;
            float modPh = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float n = rng.nextSigned();

                // High-voltage electromagnetic CRACK at ignition
                float crack = (n * 0.85f + fastSquare(t * 920.0f) * 0.45f) * std::exp(-t * 48.0f);

                // Descending iconic sci-fi coil whine (2650Hz -> 210Hz) with FM bite
                float f = 210.0f + 2440.0f * std::exp(-t * 6.2f);
                ph += f * INV_SR;
                modPh += (f * 0.505f) * INV_SR;
                float fm = std::sin(ph * TWO_PI + std::sin(modPh * TWO_PI) * (2.4f * std::exp(-t * 3.0f)));
                float whine = (fm * 0.7f + fastSaw(ph) * 0.3f) * envAR(t, 0.003f, 0.66f, 1.4f);

                // Deep rail discharge punch
                float fSub = 55.0f + 140.0f * std::exp(-t * 18.0f);
                subPh += fSub * INV_SR;
                float punch = std::sin(subPh * TWO_PI) * std::exp(-t * 12.0f) * 0.75f;

                buf[i] = retroCrunch(crack * 1.15f + whine * 0.85f + punch, 1.55f, 1024.0f);
            }
            normalizePeak(buf, 0.94f);
            return buf;
        }

        case SoundId::PlasmaFire: {
            auto buf = makeBuf(0.18f);
            float ph = 0.0f;
            float modPh = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float f = 260.0f + 1320.0f * std::exp(-t * 28.0f);
                ph += f * INV_SR;
                modPh += (f * 1.5f) * INV_SR;
                float zap = std::sin(ph * TWO_PI + 1.8f * std::sin(modPh * TWO_PI) * std::exp(-t * 18.0f));
                float pulse = fastSaw(ph * 0.5f) * 0.28f;
                float pop = rng.nextSigned() * std::exp(-t * 140.0f) * 0.5f;
                float env = envAR(t, 0.0015f, 0.175f, 1.7f);
                buf[i] = retroCrunch((zap * 0.75f + pulse) * env + pop, 1.35f, 2048.0f);
            }
            normalizePeak(buf, 0.86f);
            return buf;
        }

        case SoundId::PlasmaBounce: {
            auto buf = makeBuf(0.16f);
            float ph1 = 0.0f, ph2 = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float f1 = 1120.0f + 680.0f * std::exp(-t * 32.0f);
                float f2 = f1 * 1.618f;
                ph1 += f1 * INV_SR;
                ph2 += f2 * INV_SR;
                float ping = std::sin(ph1 * TWO_PI + 0.9f * std::sin(ph2 * TWO_PI)) * 0.75f +
                             fastTri(ph2) * 0.25f;
                buf[i] = retroCrunch(ping * envAR(t, 0.001f, 0.155f, 2.2f), 1.15f, 2048.0f);
            }
            normalizePeak(buf, 0.78f);
            return buf;
        }

        case SoundId::LightningHum: {
            // Iconic Q3-style electric high-voltage arc buzz/crackle (~0.15s)
            auto buf = makeBuf(0.15f);
            float phBase = 0.0f;
            float phHarm = 0.0f;
            float phMod = 0.0f;
            float hpPrev = 0.0f, hpOut = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float n = rng.nextSigned();

                // Smooth loop-friendly envelope (short 8ms fade-in, gentle 24ms fade-out)
                float fadeIn = clampf(t / 0.008f, 0.0f, 1.0f);
                float fadeOut = clampf((0.15f - t) / 0.024f, 0.0f, 1.0f);
                float env = fadeIn * fadeOut;

                // Electric 180Hz / 540Hz arc core with slight voltage jitter
                float jitter = 1.0f + 0.025f * std::sin(TWO_PI * 63.0f * t) + 0.015f * n;
                float fBase = 180.0f * jitter;
                float fHarm = 540.0f * jitter;
                phBase += fBase * INV_SR;
                phHarm += fHarm * INV_SR;
                phMod += 120.0f * INV_SR;

                float fm = std::sin(phBase * TWO_PI + 1.9f * std::sin(phHarm * TWO_PI) +
                                    0.7f * std::sin(phMod * TWO_PI));
                float sawBuzz = fastSaw(phBase) * 0.42f + fastSquare(phHarm) * 0.30f;
                float arcFlutter = 0.78f + 0.22f * std::sin(TWO_PI * 96.0f * t);
                float buzz = (fm * 0.58f + sawBuzz) * arcFlutter;

                // Crisp high-voltage static crackle spikes
                hpOut = 0.85f * (hpOut + n - hpPrev);
                hpPrev = n;
                float spark = (std::abs(n) > 0.74f) ? (hpOut * 2.4f) : (hpOut * 0.42f);
                float highZap = std::sin(TWO_PI * 1620.0f * t + 2.2f * hpOut) * 0.16f;

                buf[i] = retroCrunch((buzz * 0.88f + spark * 0.62f + highZap) * env, 1.50f, 1536.0f);
            }
            normalizePeak(buf, 0.86f);
            return buf;
        }

        case SoundId::FlakFire: {
            // Heavy mechanical pneumatic KA-CHUNK + metallic shrapnel spray burst
            auto buf = makeBuf(0.42f);
            float thumpPh = 0.0f;
            float lp = 0.0f;
            float hpPrev = 0.0f, hpOut = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float n = rng.nextSigned();

                hpOut = 0.80f * (hpOut + n - hpPrev);
                hpPrev = n;

                // Pneumatic bolt KA- clack at ignition (0..0.045s)
                float kaEnv = envAR(t, 0.001f, 0.042f, 2.4f);
                float kaClack = (std::sin(TWO_PI * 1380.0f * t) * 0.55f +
                                 std::sin(TWO_PI * 2240.0f * t) * 0.40f + hpOut * 0.9f) * kaEnv * 0.95f;

                // Heavy CHUNK cannon breech punch (starts at t=0.014s)
                float chunk = 0.0f;
                if (t >= 0.014f) {
                    float ct = t - 0.014f;
                    float fThump = 42.0f + 158.0f * std::exp(-ct * 28.0f);
                    thumpPh += fThump * INV_SR;
                    float sub = (std::sin(thumpPh * TWO_PI) * 0.85f + fastTri(thumpPh) * 0.35f) *
                                std::exp(-ct * 15.0f) * 1.35f;

                    float cut = 0.10f + 0.52f * std::exp(-ct * 14.0f);
                    lp += (n - lp) * cut;
                    float blast = lp * envAR(ct, 0.002f, 0.22f, 1.7f) * 1.45f;
                    chunk = sub + blast;
                }

                // Metallic shrapnel spray scatter (staggered hot-metal shard pings + hiss)
                float spray = 0.0f;
                if (t >= 0.018f) {
                    float st = t - 0.018f;
                    float shards = (std::sin(TWO_PI * 1920.0f * st) * 0.32f +
                                    std::sin(TWO_PI * 2780.0f * st) * 0.28f +
                                    std::sin(TWO_PI * 3640.0f * st) * 0.22f) *
                                   envAR(st, 0.004f, 0.19f, 2.1f);
                    float grit = hpOut * envAR(st, 0.003f, 0.26f, 1.8f) * 0.85f;
                    spray = shards + grit;
                }

                // Pneumatic chamber vent / reload hiss-clack tail (0.21..0.37s)
                float vent = 0.0f;
                if (t >= 0.21f) {
                    float vt = t - 0.21f;
                    float vClick = (std::sin(TWO_PI * 1160.0f * vt) * 0.35f + hpOut * 0.70f) *
                                   envAR(vt, 0.002f, 0.095f, 2.2f);
                    vent = vClick * 0.55f;
                }

                buf[i] = retroCrunch(kaClack + chunk + spray + vent, 1.65f, 1024.0f);
            }
            normalizePeak(buf, 0.95f);
            return buf;
        }

        case SoundId::FlakBounce: {
            // Sharp high-pitched metallic TING-CLINK shrapnel ricochet
            auto buf = makeBuf(0.20f);
            float ph1 = 0.0f, ph2 = 0.0f, ph3 = 0.0f;
            float hpPrev = 0.0f, hpOut = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float n = rng.nextSigned();
                hpOut = 0.86f * (hpOut + n - hpPrev);
                hpPrev = n;

                // Primary TING with fast ricochet pitch-bend
                float bend = 1.0f + 0.14f * std::exp(-t * 65.0f);
                ph1 += (2240.0f * bend) * INV_SR;
                ph2 += (3410.0f * bend) * INV_SR;
                ph3 += (4890.0f * bend) * INV_SR;

                float ting = (std::sin(ph1 * TWO_PI) * 0.55f +
                              std::sin(ph2 * TWO_PI) * 0.42f +
                              std::sin(ph3 * TWO_PI) * 0.28f) *
                             envAR(t, 0.0008f, 0.17f, 2.5f);

                // Spark impact click
                float spark = hpOut * std::exp(-t * 165.0f) * 0.75f;

                // Crisp secondary micro-CLINK at 30ms
                float clink = 0.0f;
                if (t >= 0.030f) {
                    float ct = t - 0.030f;
                    clink = (std::sin(TWO_PI * 2890.0f * ct) * 0.45f +
                             std::sin(TWO_PI * 4320.0f * ct) * 0.35f) *
                            envAR(ct, 0.0008f, 0.12f, 2.8f) * 0.65f;
                }

                buf[i] = retroCrunch(ting + spark + clink, 1.25f, 2048.0f);
            }
            normalizePeak(buf, 0.80f);
            return buf;
        }

        case SoundId::GrenadeFire: {
            // Deep hollow metallic tube THOOMP (~0.24s)
            auto buf = makeBuf(0.24f);
            float tubePh = 0.0f;
            float ringPh = 0.0f;
            float lp = 0.0f;
            float hpPrev = 0.0f, hpOut = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float n = rng.nextSigned();
                hpOut = 0.78f * (hpOut + n - hpPrev);
                hpPrev = n;

                // Iconic hollow cylindrical mortar/grenade tube THOOMP (225Hz -> 62Hz)
                float fTube = 62.0f + 163.0f * std::exp(-t * 26.0f);
                tubePh += fTube * INV_SR;
                float thoomp = (std::sin(tubePh * TWO_PI) * 0.90f + fastTri(tubePh) * 0.32f) *
                               envAR(t, 0.0025f, 0.21f, 1.65f) * 1.25f;

                // Hollow metallic barrel resonance overtone (515Hz -> 240Hz)
                float fRing = 240.0f + 275.0f * std::exp(-t * 19.0f);
                ringPh += fRing * INV_SR;
                float hollowRing = (std::sin(ringPh * TWO_PI) * 0.55f +
                                    std::sin(TWO_PI * 760.0f * t) * 0.22f * std::exp(-t * 28.0f)) *
                                   envAR(t, 0.002f, 0.16f, 2.0f) * 0.72f;

                // Compressed propellant air pop + mechanical spring bolt click
                float cut = 0.09f + 0.42f * std::exp(-t * 28.0f);
                lp += (n - lp) * cut;
                float airPop = lp * envAR(t, 0.0015f, 0.12f, 1.9f) * 1.15f;
                float boltClick = (hpOut * 0.55f + std::sin(TWO_PI * 1340.0f * t) * 0.35f) *
                                  std::exp(-t * 110.0f) * 0.65f;

                buf[i] = retroCrunch(thoomp + hollowRing + airPop + boltClick, 1.48f, 1024.0f);
            }
            normalizePeak(buf, 0.94f);
            return buf;
        }

        case SoundId::GrenadeBounce: {
            // Heavy hollow metal CLANK-BONK (~0.16s)
            auto buf = makeBuf(0.16f);
            float bonkPh = 0.0f;
            float hpPrev = 0.0f, hpOut = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float n = rng.nextSigned();
                hpOut = 0.76f * (hpOut + n - hpPrev);
                hpPrev = n;

                // Weighty low steel canister BONK (205Hz -> 108Hz)
                float fBonk = 108.0f + 97.0f * std::exp(-t * 48.0f);
                bonkPh += fBonk * INV_SR;
                float bonk = std::sin(bonkPh * TWO_PI) * envAR(t, 0.001f, 0.115f, 2.1f) * 0.92f;

                // Thick hollow metal CLANK modes (inharmonic steel shell)
                float clank = (std::sin(TWO_PI * 495.0f * t) * 0.52f +
                               std::sin(TWO_PI * 842.0f * t) * 0.40f +
                               std::sin(TWO_PI * 1315.0f * t) * 0.28f) *
                              envAR(t, 0.0008f, 0.145f, 2.4f);

                // Sharp steel impact knock + tiny secondary floor rattle at 44ms
                float impact = hpOut * std::exp(-t * 150.0f) * 0.65f;
                float rattle = 0.0f;
                if (t >= 0.044f) {
                    float rt = t - 0.044f;
                    rattle = (std::sin(TWO_PI * 620.0f * rt) * 0.42f +
                              std::sin(TWO_PI * 1060.0f * rt) * 0.30f) *
                             envAR(rt, 0.001f, 0.085f, 2.6f) * 0.52f;
                }

                buf[i] = retroCrunch(bonk + clank + impact + rattle, 1.38f, 1536.0f);
            }
            normalizePeak(buf, 0.84f);
            return buf;
        }

        case SoundId::IonLanceFire: {
            // Razor-sharp burning solar laser crack + high harmonic sear (~0.28s)
            auto buf = makeBuf(0.28f);
            float beamPh = 0.0f;
            float searPh = 0.0f;
            float modPh = 0.0f;
            float punchPh = 0.0f;
            float hpPrev = 0.0f, hpOut = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float n = rng.nextSigned();
                hpOut = 0.87f * (hpOut + n - hpPrev);
                hpPrev = n;

                // Blistering ignition crack
                float crack = (hpOut * 0.95f + fastSquare(t * 1480.0f) * 0.40f) *
                              std::exp(-t * 72.0f) * 1.15f;

                // Razor-sharp solar laser sweep (3600Hz -> 920Hz)
                float fBeam = 920.0f + 2680.0f * std::exp(-t * 14.0f);
                beamPh += fBeam * INV_SR;
                modPh += (fBeam * 1.505f) * INV_SR;
                float laser = std::sin(beamPh * TWO_PI + 2.1f * std::sin(modPh * TWO_PI) * std::exp(-t * 7.5f)) *
                              envAR(t, 0.0015f, 0.25f, 1.55f) * 0.90f;

                // High harmonic burning thermal sear
                float fSear = 1760.0f + 420.0f * std::sin(TWO_PI * 22.0f * t);
                searPh += fSear * INV_SR;
                float sear = (std::sin(searPh * TWO_PI) * 0.40f +
                              fastSaw(searPh * 0.5f) * 0.26f +
                              hpOut * 0.36f) * envAR(t, 0.004f, 0.275f, 1.75f) * 0.72f;

                // Tight focused mid-bass kick
                float fPunch = 85.0f + 175.0f * std::exp(-t * 34.0f);
                punchPh += fPunch * INV_SR;
                float punch = std::sin(punchPh * TWO_PI) * std::exp(-t * 24.0f) * 0.65f;

                buf[i] = retroCrunch(crack + laser + sear + punch, 1.50f, 1536.0f);
            }
            normalizePeak(buf, 0.93f);
            return buf;
        }

        case SoundId::NovaFire: {
            // Deep sci-fi BFG/gravity-cannon bass charge-and-release BWWOOOM-ZAP
            auto buf = makeBuf(0.78f);
            float chargePh = 0.0f;
            float subPh = 0.0f;
            float zapPh = 0.0f;
            float modPh = 0.0f;
            float lp = 0.0f;
            float hpPrev = 0.0f, hpOut = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float n = rng.nextSigned();
                hpOut = 0.82f * (hpOut + n - hpPrev);
                hpPrev = n;

                // Phase 1: Tight gravity-capacitor charge sweep (0.00..0.13s)
                float charge = 0.0f;
                if (t < 0.14f) {
                    float u = clampf(t / 0.12f, 0.0f, 1.0f);
                    float fc = 150.0f + 920.0f * (u * u);
                    chargePh += fc * INV_SR;
                    float cEnv = envAR(t, 0.008f, 0.14f, 1.1f);
                    charge = (std::sin(chargePh * TWO_PI) * 0.55f + fastSaw(chargePh * 0.5f) * 0.40f +
                              hpOut * 0.25f) * cEnv * 0.85f;
                }

                // Phase 2: Colossal BWWOOOM-ZAP gravity release (starts at 0.105s)
                float release = 0.0f;
                if (t >= 0.105f) {
                    float rt = t - 0.105f;
                    // Deep BWWOOOM sub-bass drop (165Hz -> 30Hz) with gravity wobble
                    float fSub = 30.0f + 135.0f * std::exp(-rt * 8.5f);
                    subPh += fSub * INV_SR;
                    float wobble = 0.82f + 0.18f * std::sin(TWO_PI * 19.0f * rt);
                    float sub = (std::sin(subPh * TWO_PI) * 0.95f + fastSaw(subPh) * 0.35f) *
                                envAR(rt, 0.004f, 0.66f, 1.35f) * wobble * 1.35f;

                    // High-energy sci-fi ZAP discharge whip (2350Hz -> 220Hz)
                    float fZap = 220.0f + 2130.0f * std::exp(-rt * 11.0f);
                    zapPh += fZap * INV_SR;
                    modPh += (fZap * 0.75f) * INV_SR;
                    float zap = std::sin(zapPh * TWO_PI + 2.6f * std::sin(modPh * TWO_PI) * std::exp(-rt * 4.5f)) *
                                envAR(rt, 0.002f, 0.42f, 1.6f) * 0.92f;

                    // Filtered plasma blast roar + electric fizz
                    float cut = 0.05f + 0.36f * std::exp(-rt * 6.0f);
                    lp += (n - lp) * cut;
                    float roar = lp * envAR(rt, 0.003f, 0.58f, 1.7f) * 1.45f;
                    float spark = hpOut * ((std::abs(n) > 0.78f) ? 1.4f : 0.3f) *
                                  envAR(rt, 0.002f, 0.45f, 1.8f) * 0.55f;

                    release = sub + zap + roar + spark;
                }

                buf[i] = retroCrunch(charge + release, 1.75f, 1024.0f);
            }
            normalizePeak(buf, 0.96f);
            return buf;
        }

        case SoundId::NovaExplode: {
            // Colossal resonant sub-bass singularity shockwave + electric crackle tail
            auto buf = makeBuf(1.25f);
            float subPh = 0.0f;
            float harmPh = 0.0f;
            float arcPh = 0.0f;
            float lpLow = 0.0f;
            float lpMid = 0.0f;
            float hpPrev = 0.0f, hpOut = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float n = rng.nextSigned();
                hpOut = 0.85f * (hpOut + n - hpPrev);
                hpPrev = n;

                // Brief 30ms singularity implosion suck-in before shockwave detonation
                float implosion = 0.0f;
                if (t < 0.036f) {
                    float u = clampf(t / 0.034f, 0.0f, 1.0f);
                    float fImp = 90.0f + 560.0f * (u * u);
                    implosion = (std::sin(TWO_PI * fImp * t) * 0.55f + n * 0.45f) * u * 0.85f;
                }

                float shockwave = 0.0f;
                if (t >= 0.028f) {
                    float et = t - 0.028f;
                    // Colossal sub-bass singularity boom (145Hz -> 20Hz) with resonant throb
                    float fSub = 20.0f + 125.0f * std::exp(-et * 7.2f);
                    subPh += fSub * INV_SR;
                    harmPh += (fSub * 2.01f) * INV_SR;
                    float throb = 0.85f + 0.15f * std::sin(TWO_PI * 11.5f * et);
                    float sub = (std::sin(subPh * TWO_PI) * 1.15f +
                                 std::sin(harmPh * TWO_PI + 1.4f * std::sin(subPh * TWO_PI)) * 0.45f) *
                                envAR(et, 0.004f, 1.15f, 1.35f) * throb * 1.45f;

                    // Massive rolling resonant shockwave roar
                    float cLow = 0.025f + 0.22f * std::exp(-et * 3.8f);
                    lpLow += (n - lpLow) * cLow;
                    float roar = lpLow * envAR(et, 0.005f, 1.18f, 1.45f) * 3.1f;

                    // Initial plasma blast crack
                    float blastCrack = n * std::exp(-et * 48.0f) * 1.15f;

                    // Electric singularity crackle tail (spiky arcs & static sizzle)
                    lpMid += (n - lpMid) * 0.40f;
                    float fArc = 420.0f + 980.0f * (0.5f + 0.5f * std::sin(TWO_PI * 17.0f * et));
                    arcPh += fArc * INV_SR;
                    float spikeGate = (std::abs(n) > 0.76f) ? 1.85f : 0.18f;
                    float crackleTail = (hpOut * 0.85f + fastSquare(arcPh) * 0.28f * (n - lpMid)) *
                                        spikeGate * envAR(et, 0.04f, 1.20f, 1.55f) * 0.85f;

                    shockwave = sub + roar + blastCrack + crackleTail;
                }

                buf[i] = retroCrunch(implosion + shockwave, 1.92f, 1024.0f);
            }
            normalizePeak(buf, 0.98f);
            return buf;
        }

        case SoundId::DeagleFire: {
            // Iconic thunderous .50 AE hand-cannon (~0.42s):
            // supersonic crack + 90Hz->42Hz chest-thumping cannon boom + steel slide CLACK-SHINK at 0.08s + indoor reverb tail
            auto buf = makeBuf(0.42f);
            std::vector<float> dryBlast(buf.size(), 0.0f);
            std::vector<float> dryMech(buf.size(), 0.0f);

            float boomPh = 0.0f;
            float boomHarmPh = 0.0f;
            float crackPh = 0.0f;
            float breechPh = 0.0f;
            float lpBlast = 0.0f;
            float hpPrev = 0.0f, hpOut = 0.0f;

            BiquadBandpass bpBark;
            bpBark.setFreqQ(1150.0f, 1.6f);
            BiquadBandpass bpRail;
            bpRail.setFreqQ(3600.0f, 3.2f);

            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float n = rng.nextSigned();
                hpOut = 0.84f * (hpOut + n - hpPrev);
                hpPrev = n;

                if ((i & 7u) == 0u) {
                    float barkHz = 320.0f + 980.0f * std::exp(-t * 22.0f);
                    bpBark.setFreqQ(barkHz, 1.55f);
                }

                // 1. Massive tight .50 AE supersonic crack transient (0..22ms)
                float fCrack = 320.0f + 1950.0f * std::exp(-t * 210.0f);
                crackPh += fCrack * INV_SR;
                float crackNoise = (n * 0.65f + hpOut * 0.95f) * std::exp(-t * 140.0f);
                float crackSnap = std::sin(crackPh * TWO_PI) * std::exp(-t * 165.0f) * 0.85f;
                float supersonic = std::tanh((crackNoise + crackSnap) * 2.4f) * 1.45f;

                // 2. Deep punchy chest-thumping 90Hz -> 42Hz hand-cannon boom + warm 2nd harmonic
                float fBoom = 42.0f + 48.0f * std::exp(-t * 15.0f) + 52.0f * std::exp(-t * 160.0f);
                boomPh += fBoom * INV_SR;
                boomHarmPh += (fBoom * 2.0f) * INV_SR;
                float boomEnv = envAR(t, 0.0012f, 0.24f, 1.75f);
                float boom = (std::sin(boomPh * TWO_PI) * 1.35f +
                              std::sin(boomHarmPh * TWO_PI) * 0.42f * std::exp(-t * 22.0f) +
                              fastTri(boomPh) * 0.24f) * boomEnv;

                // 3. Explosive .50 AE muzzle pressure bark & gunpowder roar
                float cutBlast = 0.06f + 0.56f * std::exp(-t * 17.0f);
                lpBlast += (n - lpBlast) * cutBlast;
                float roar = lpBlast * envAR(t, 0.0015f, 0.21f, 1.65f) * 1.85f;
                float bark = bpBark.process(n) * envAR(t, 0.0008f, 0.14f, 1.85f) * 2.35f;

                dryBlast[i] = supersonic + boom + roar + bark;

                // 4. Crisp mechanical heavy steel slide-blowback CLACK-SHINK at 0.08s
                float mech = 0.0f;
                if (t >= 0.078f && t < 0.145f) {
                    float ct = t - 0.078f;
                    float clackEnv = envAR(ct, 0.0008f, 0.055f, 2.5f);
                    float steelClack = (std::sin(TWO_PI * 1360.0f * ct) * 0.48f +
                                        std::sin(TWO_PI * 2290.0f * ct) * 0.42f +
                                        std::sin(TWO_PI * 3580.0f * ct) * 0.34f +
                                        std::sin(TWO_PI * 4920.0f * ct) * 0.22f) * clackEnv;
                    float snap = hpOut * std::exp(-ct * 180.0f) * 0.78f;
                    mech += (steelClack + snap) * 0.92f;
                }
                if (t >= 0.118f && t < 0.225f) {
                    float st = t - 0.118f;
                    float shinkEnv = envAR(st, 0.0010f, 0.085f, 2.3f);
                    float fBreech = 160.0f + 170.0f * std::exp(-st * 65.0f);
                    breechPh += fBreech * INV_SR;
                    float breechThud = std::sin(breechPh * TWO_PI) * envAR(st, 0.001f, 0.040f, 2.2f) * 0.45f;
                    float steelShink = (std::sin(TWO_PI * 1780.0f * st) * 0.46f +
                                        std::sin(TWO_PI * 2840.0f * st) * 0.40f +
                                        std::sin(TWO_PI * 4210.0f * st) * 0.32f +
                                        std::sin(TWO_PI * 5680.0f * st) * 0.20f) * shinkEnv;
                    float railZing = bpRail.process(n) * envAR(st, 0.0015f, 0.048f, 2.0f) * 1.15f;
                    mech += (breechThud + steelShink + railZing) * 0.88f;
                }
                dryMech[i] = mech;
            }

            // 5. Gritty indoor concrete/steel arena reverberant tail (multi-tap early + damped feedback tank)
            constexpr size_t MAX_DEL = 8192;
            std::vector<float> revA(MAX_DEL, 0.0f);
            std::vector<float> revB(MAX_DEL, 0.0f);
            size_t wIdx = 0;
            float lpA = 0.0f, lpB = 0.0f;

            constexpr size_t tap1 = 838;   // ~19ms early wall slap
            constexpr size_t tap2 = 1499;  // ~34ms ceiling bounce
            constexpr size_t tap3 = 2337;  // ~53ms opposite wall
            constexpr size_t tap4 = 3484;  // ~79ms hall reflection
            constexpr size_t tap5 = 4939;  // ~112ms diffuse tail
            constexpr size_t tap6 = 6659;  // ~151ms gritty arena decay

            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float x = dryBlast[i] + dryMech[i] * 0.22f;

                float r1 = revA[(wIdx + MAX_DEL - tap1) % MAX_DEL];
                float r2 = revA[(wIdx + MAX_DEL - tap2) % MAX_DEL];
                float r3 = revA[(wIdx + MAX_DEL - tap3) % MAX_DEL];
                float early = r1 * 0.44f + r2 * 0.34f + r3 * 0.26f;

                float r4 = revB[(wIdx + MAX_DEL - tap4) % MAX_DEL];
                float r5 = revB[(wIdx + MAX_DEL - tap5) % MAX_DEL];
                float r6 = revB[(wIdx + MAX_DEL - tap6) % MAX_DEL];
                float late = r4 * 0.42f + r5 * 0.30f + r6 * 0.22f;

                lpA += (early - lpA) * 0.34f;
                lpB += (late - lpB) * 0.22f;

                revA[wIdx] = x + lpB * 0.34f;
                revB[wIdx] = lpA * 0.85f + lpB * 0.44f;
                wIdx = (wIdx + 1) % MAX_DEL;

                float tailEnv = clampf(1.0f - (t - 0.34f) / 0.08f, 0.0f, 1.0f);
                float wetTail = (lpA * 0.46f + lpB * 0.52f) * tailEnv;

                float mix = dryBlast[i] * 0.95f + dryMech[i] * 0.92f + wetTail * 0.62f;
                buf[i] = retroCrunch(mix, 1.72f, 1024.0f);
            }
            normalizePeak(buf, 0.98f);
            return buf;
        }

        case SoundId::SwordSlash: {
            // Sharp, sleek cyber-katana blade slice (~0.24s):
            // high-velocity sweeping resonant air whoosh + shimmering metallic plasma blade ZING-SHHHK
            auto buf = makeBuf(0.24f);
            float zingPh1 = 0.0f, zingPh2 = 0.0f, zingPh3 = 0.0f;
            float plasmaPh = 0.0f, modPh = 0.0f;
            float hpPrev = 0.0f, hpOut = 0.0f;

            BiquadBandpass bpAir, bpEdge;
            bpAir.setFreqQ(900.0f, 2.4f);
            bpEdge.setFreqQ(2600.0f, 4.4f);

            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float n = rng.nextSigned();
                hpOut = 0.88f * (hpOut + n - hpPrev);
                hpPrev = n;

                // Slash velocity curve: sharp acceleration peaking near t = 0.072s, sleek follow-through
                float u = clampf(t / 0.24f, 0.0f, 1.0f);
                float velArc = std::sin(std::pow(u, 0.68f) * PI);

                if ((i & 7u) == 0u) {
                    float fAir = 520.0f + 2750.0f * velArc;
                    float fEdge = 1750.0f + 4100.0f * velArc;
                    bpAir.setFreqQ(fAir, 2.35f);
                    bpEdge.setFreqQ(fEdge, 4.5f);
                }

                // 1. High-velocity sweeping resonant air whoosh + razor wind edge
                float airWhoosh = bpAir.process(n) * envAR(t, 0.012f, 0.235f, 1.45f) * (1.2f + 1.8f * velArc);
                float edgeCut = bpEdge.process(n) * envAR(t, 0.018f, 0.195f, 1.75f) * (1.5f * velArc);

                // 2. Crisp hilt unsheathe / blade-whip transient at onset
                float flick = (hpOut * 0.70f + std::sin(TWO_PI * 3180.0f * t) * 0.45f) *
                              std::exp(-t * 145.0f) * 0.78f;

                // 3. Shimmering metallic plasma blade ZING (Doppler-bent steel overtones)
                float doppler = 0.90f + 0.26f * velArc;
                zingPh1 += (1520.0f * doppler) * INV_SR;
                zingPh2 += (2460.0f * doppler) * INV_SR;
                zingPh3 += (3980.0f * doppler) * INV_SR;
                float zingEnv = envAR(t, 0.006f, 0.215f, 1.85f);
                float zing = (std::sin(zingPh1 * TWO_PI + 0.85f * std::sin(zingPh2 * TWO_PI)) * 0.50f +
                              std::sin(zingPh2 * TWO_PI) * 0.36f +
                              std::sin(zingPh3 * TWO_PI) * 0.24f * std::exp(-t * 10.0f)) * zingEnv * 0.95f;

                // 4. Cyber-plasma blade edge SHHHK + hum whip
                float fPlasma = 340.0f + 680.0f * velArc;
                plasmaPh += fPlasma * INV_SR;
                modPh += (fPlasma * 2.01f) * INV_SR;
                float plasmaEdge = std::sin(plasmaPh * TWO_PI + 1.4f * std::sin(modPh * TWO_PI)) *
                                   envAR(t, 0.010f, 0.22f, 1.6f) * 0.42f;
                float shhhk = hpOut * (0.65f + 0.35f * std::sin(TWO_PI * 58.0f * t)) *
                              envAR(t, 0.025f, 0.18f, 1.75f) * velArc * 0.95f;

                buf[i] = retroCrunch(airWhoosh + edgeCut + flick + zing + plasmaEdge + shhhk, 1.32f, 2048.0f);
            }
            normalizePeak(buf, 0.90f);
            return buf;
        }

        case SoundId::SwordHit: {
            // Visceral steel-meets-cyber-armor cleave (~0.28s):
            // crisp metallic clang + energetic plasma discharge crunch + sub-bass impact thump
            auto buf = makeBuf(0.28f);
            float subPh = 0.0f;
            float zapPh = 0.0f, modPh = 0.0f;
            float mPh1 = 0.0f, mPh2 = 0.0f, mPh3 = 0.0f, mPh4 = 0.0f;
            float hpPrev = 0.0f, hpOut = 0.0f;

            BiquadBandpass bpCrunch;
            bpCrunch.setFreqQ(1500.0f, 1.8f);

            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float n = rng.nextSigned();
                hpOut = 0.87f * (hpOut + n - hpPrev);
                hpPrev = n;

                if ((i & 7u) == 0u) {
                    bpCrunch.setFreqQ(520.0f + 1180.0f * std::exp(-t * 16.0f), 1.85f);
                }

                // 1. Sub-bass impact thump (155Hz -> 44Hz) for visceral cleave weight
                float fSub = 44.0f + 111.0f * std::exp(-t * 36.0f);
                subPh += fSub * INV_SR;
                float thump = (std::sin(subPh * TWO_PI) * 1.15f + fastTri(subPh) * 0.32f) *
                              envAR(t, 0.0012f, 0.145f, 1.85f);

                // 2. Crisp steel-meets-cyber-armor metallic CLANG (inharmonic forged steel + titanium plate)
                float bend = 1.0f + 0.11f * std::exp(-t * 72.0f);
                mPh1 += (790.0f * bend) * INV_SR;
                mPh2 += (1340.0f * bend) * INV_SR;
                mPh3 += (2165.0f * bend) * INV_SR;
                mPh4 += (3420.0f * bend) * INV_SR;
                float clang = (std::sin(mPh1 * TWO_PI) * 0.50f * envAR(t, 0.0006f, 0.25f, 2.0f) +
                               std::sin(mPh2 * TWO_PI) * 0.46f * envAR(t, 0.0006f, 0.26f, 2.1f) +
                               std::sin(mPh3 * TWO_PI) * 0.38f * envAR(t, 0.0006f, 0.22f, 2.3f) +
                               std::sin(mPh4 * TWO_PI) * 0.28f * envAR(t, 0.0006f, 0.17f, 2.5f) +
                               std::sin(TWO_PI * 5180.0f * t) * 0.18f * std::exp(-t * 34.0f)) * 1.25f;

                // Secondary armor-plate shear shimmer at 18ms
                float shear = 0.0f;
                if (t >= 0.018f) {
                    float st = t - 0.018f;
                    shear = (std::sin(TWO_PI * 1690.0f * st) * 0.35f +
                             std::sin(TWO_PI * 2910.0f * st) * 0.30f) *
                            envAR(st, 0.001f, 0.16f, 2.4f) * 0.65f;
                }

                // 3. Energetic plasma discharge crunch & electric armor-spark sizzle
                float fZap = 440.0f + 2150.0f * std::exp(-t * 24.0f);
                zapPh += fZap * INV_SR;
                modPh += (fZap * 1.414f) * INV_SR;
                float plasmaZap = std::sin(zapPh * TWO_PI + 2.2f * std::sin(modPh * TWO_PI) * std::exp(-t * 10.0f)) *
                                  envAR(t, 0.0012f, 0.19f, 1.85f) * 0.78f;

                float sparkGate = (std::abs(n) > 0.66f) ? 2.1f : 0.35f;
                float crunch = (bpCrunch.process(n) * 1.65f + hpOut * sparkGate * 0.72f) *
                               envAR(t, 0.0008f, 0.21f, 2.0f);
                float strikeClick = hpOut * std::exp(-t * 190.0f) * 1.05f;

                buf[i] = retroCrunch(thump + clang + shear + plasmaZap + crunch + strikeClick, 1.65f, 1024.0f);
            }
            normalizePeak(buf, 0.96f);
            return buf;
        }

        case SoundId::GrappleFire: {
            // Snappy pneumatic grapple launcher & high-tension cable zip (~0.32s):
            // metallic bolt launch THWACK + rapid rising mechanical winch whine + solid anchor lock CLINK
            auto buf = makeBuf(0.32f);
            float thwackPh = 0.0f;
            float winchPh = 0.0f;
            float modPh = 0.0f;
            float lockPh = 0.0f;
            float hpPrev = 0.0f, hpOut = 0.0f;

            BiquadBandpass bpAir, bpCable;
            bpAir.setFreqQ(1550.0f, 2.0f);
            bpCable.setFreqQ(2200.0f, 3.8f);

            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float n = rng.nextSigned();
                hpOut = 0.85f * (hpOut + n - hpPrev);
                hpPrev = n;

                // 1. Pneumatic metallic bolt launch THWACK (0.00..0.072s)
                float thwack = 0.0f;
                if (t < 0.075f) {
                    float fTh = 68.0f + 165.0f * std::exp(-t * 58.0f);
                    thwackPh += fTh * INV_SR;
                    float body = (std::sin(thwackPh * TWO_PI) * 0.95f + fastTri(thwackPh) * 0.28f) *
                                 envAR(t, 0.001f, 0.068f, 2.1f);
                    float pneuAir = bpAir.process(n) * envAR(t, 0.001f, 0.055f, 2.2f) * 1.45f;
                    float boltSnap = (std::sin(TWO_PI * 1540.0f * t) * 0.45f +
                                      std::sin(TWO_PI * 2680.0f * t) * 0.35f +
                                      hpOut * 0.85f) * std::exp(-t * 115.0f);
                    thwack = (body + pneuAir + boltSnap) * 1.05f;
                }

                // 2. Rapid rising mechanical winch whine + high-tension steel cable zip (0.022..0.228s)
                float zip = 0.0f;
                if (t >= 0.022f && t < 0.232f) {
                    float zt = t - 0.022f;
                    float u = clampf(zt / 0.205f, 0.0f, 1.0f);
                    if ((i & 7u) == 0u) {
                        bpCable.setFreqQ(1350.0f + 3550.0f * (u * u), 3.6f);
                    }

                    // Rising servo/winch whine with accelerating ratchet teeth
                    float fWinch = 360.0f + 1840.0f * std::pow(u, 1.25f);
                    winchPh += fWinch * INV_SR;
                    modPh += (fWinch * 1.50f) * INV_SR;
                    float ratchetRate = 65.0f + 95.0f * u;
                    float ratchet = 0.68f + 0.32f * fastSquare(ratchetRate * zt);
                    float winchTone = (std::sin(winchPh * TWO_PI + 1.1f * std::sin(modPh * TWO_PI)) * 0.58f +
                                       fastSaw(winchPh * 0.5f) * 0.28f) * ratchet;
                    float cableAir = bpCable.process(n) * 1.55f;
                    float zEnv = envAR(zt, 0.008f, 0.205f, 1.15f);
                    zip = (winchTone * 0.72f + cableAir * 0.65f) * zEnv;
                }

                // 3. Solid metallic anchor lock CLINK + taut cable twang (0.202..0.32s)
                float anchor = 0.0f;
                if (t >= 0.202f) {
                    float at = t - 0.202f;
                    float fLock = 112.0f + 155.0f * std::exp(-at * 64.0f);
                    lockPh += fLock * INV_SR;
                    float clawThud = std::sin(lockPh * TWO_PI) * envAR(at, 0.001f, 0.055f, 2.2f) * 0.68f;
                    float clink = (std::sin(TWO_PI * 1940.0f * at) * 0.52f +
                                   std::sin(TWO_PI * 3160.0f * at) * 0.44f +
                                   std::sin(TWO_PI * 4680.0f * at) * 0.32f +
                                   std::sin(TWO_PI * 6120.0f * at) * 0.18f) *
                                  envAR(at, 0.0007f, 0.112f, 2.4f);
                    float twang = std::sin(TWO_PI * 485.0f * at) * envAR(at, 0.002f, 0.105f, 2.2f) * 0.34f;
                    float biteClick = hpOut * std::exp(-at * 180.0f) * 0.85f;
                    anchor = (clawThud + clink + twang + biteClick) * 1.15f;
                }

                buf[i] = retroCrunch(thwack + zip + anchor, 1.42f, 1536.0f);
            }
            normalizePeak(buf, 0.92f);
            return buf;
        }

        case SoundId::DoubleJumpBoost: {
            // Punchy twin cyber-thruster mid-air burst (~0.26s):
            // explosive filtered jet whoosh + ascending sci-fi turbine chirp
            auto buf = makeBuf(0.26f);
            float kickPh = 0.0f;
            float turbPh1 = 0.0f, turbPh2 = 0.0f, modPh = 0.0f;
            float lpJet = 0.0f;
            float hpPrev = 0.0f, hpOut = 0.0f;

            BiquadBandpass bpJet;
            bpJet.setFreqQ(650.0f, 1.85f);

            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float n = rng.nextSigned();
                hpOut = 0.84f * (hpOut + n - hpPrev);
                hpPrev = n;

                float u = clampf(t / 0.255f, 0.0f, 1.0f);
                if ((i & 7u) == 0u) {
                    float fJet = 380.0f + 2250.0f * std::sin(std::pow(u, 0.62f) * PI);
                    bpJet.setFreqQ(fJet, 1.85f);
                }

                // 1. Explosive twin-nozzle ignition sub-kick + micro-staggered second boot jet at 11ms
                float fKick = 52.0f + 128.0f * std::exp(-t * 42.0f);
                kickPh += fKick * INV_SR;
                float kick = (std::sin(kickPh * TWO_PI) * 1.10f + fastTri(kickPh) * 0.28f) *
                             envAR(t, 0.0015f, 0.115f, 1.9f);
                float ignPop = (n * 0.55f + hpOut * 0.85f) * std::exp(-t * 95.0f) * 0.95f;
                float twinPop = 0.0f;
                if (t >= 0.011f) {
                    float tt = t - 0.011f;
                    twinPop = (hpOut * 0.72f + std::sin(TWO_PI * 195.0f * tt) * 0.50f) *
                              std::exp(-tt * 110.0f) * 0.65f;
                }

                // 2. Explosive filtered jet whoosh with afterburner flutter
                float flutter = 0.82f + 0.18f * std::sin(TWO_PI * 44.0f * t);
                float cutJet = 0.08f + 0.44f * std::exp(-t * 7.5f);
                lpJet += (n - lpJet) * cutJet;
                float jetRoar = (lpJet * 1.45f + bpJet.process(n) * 1.85f + hpOut * 0.35f) *
                                flutter * envAR(t, 0.004f, 0.252f, 1.45f);

                // 3. Ascending sci-fi twin-turbine chirp (340Hz -> 1720Hz + harmonic fifth)
                float fTurb = 340.0f + 1380.0f * std::pow(u, 1.15f);
                turbPh1 += fTurb * INV_SR;
                turbPh2 += (fTurb * 1.503f) * INV_SR;
                modPh += (fTurb * 2.0f) * INV_SR;
                float chirpEnv = envAR(t, 0.008f, 0.240f, 1.50f);
                float turbine = (std::sin(turbPh1 * TWO_PI + 0.95f * std::sin(modPh * TWO_PI) * (1.0f - 0.5f * u)) * 0.62f +
                                 std::sin(turbPh2 * TWO_PI) * 0.36f +
                                 fastTri(turbPh1 * 2.0f) * 0.20f) * chirpEnv * 0.82f;

                buf[i] = retroCrunch(kick + ignPop + twinPop + jetRoar + turbine, 1.40f, 1536.0f);
            }
            normalizePeak(buf, 0.92f);
            return buf;
        }

        case SoundId::CoreNukeExplode: {
            // Seismic nuclear bass detonation + blinding white-hot ring crackle + deep shockwave tail (~1.65s)
            auto buf = makeBuf(1.65f);
            float subPh = 0.0f;
            float tectPh = 0.0f;
            float ringPh1 = 0.0f, ringPh2 = 0.0f, ringPh3 = 0.0f;
            float lpLow1 = 0.0f, lpLow2 = 0.0f;
            float hpPrev = 0.0f, hpOut = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float n = rng.nextSigned();
                hpOut = 0.88f * (hpOut + n - hpPrev);
                hpPrev = n;

                // 1. Blinding 38ms fission vacuum-snap flash before detonation wave
                float flash = 0.0f;
                if (t < 0.042f) {
                    float u = clampf(t / 0.038f, 0.0f, 1.0f);
                    float fFlash = 340.0f + 2400.0f * (u * u);
                    flash = (std::sin(TWO_PI * fFlash * t) * 0.50f + hpOut * 0.65f) * u * 1.15f;
                }

                float det = 0.0f;
                if (t >= 0.032f) {
                    float et = t - 0.032f;

                    // 2. Seismic nuclear sub-bass detonation (175Hz -> 18Hz) with tectonic rumble
                    float fSub = 18.0f + 157.0f * std::exp(-et * 6.4f);
                    subPh += fSub * INV_SR;
                    tectPh += (fSub * 1.505f) * INV_SR;
                    float pulse = 0.82f + 0.18f * std::sin(TWO_PI * 7.5f * et);
                    float sub = (std::sin(subPh * TWO_PI) * 1.35f +
                                 std::sin(tectPh * TWO_PI + 1.85f * std::sin(subPh * TWO_PI)) * 0.55f +
                                 fastSaw(subPh * 0.5f) * 0.28f) *
                                envAR(et, 0.004f, 1.56f, 1.25f) * pulse * 1.55f;

                    // 3. Blinding white-hot plasma ring crackle & shock flash
                    float ringSweep = 1.0f + 0.35f * std::exp(-et * 11.0f);
                    ringPh1 += (1180.0f * ringSweep) * INV_SR;
                    ringPh2 += (1895.0f * ringSweep) * INV_SR;
                    ringPh3 += (2790.0f * ringSweep) * INV_SR;
                    float ringMetal = (std::sin(ringPh1 * TWO_PI) * 0.45f +
                                       std::sin(ringPh2 * TWO_PI) * 0.36f +
                                       std::sin(ringPh3 * TWO_PI) * 0.25f) *
                                      envAR(et, 0.002f, 0.78f, 1.95f);

                    float spikeGate = (std::abs(n) > 0.72f) ? 2.4f : 0.22f;
                    float whiteCrackle = (hpOut * 1.05f + n * std::exp(-et * 36.0f) * 1.4f) *
                                         spikeGate * envAR(et, 0.0015f, 1.12f, 1.65f) * 0.78f;

                    // 4. Deep cavernous rolling shockwave tail (2-stage swept lowpass)
                    float cLow = 0.018f + 0.24f * std::exp(-et * 2.9f);
                    lpLow1 += (n - lpLow1) * cLow;
                    lpLow2 += (lpLow1 - lpLow2) * (cLow * 0.88f);
                    float shockTail = (lpLow1 * 0.55f + lpLow2 * 1.45f) *
                                      envAR(et, 0.008f, 1.60f, 1.35f) * 3.4f;

                    det = sub + ringMetal * 0.85f + whiteCrackle + shockTail;
                }

                buf[i] = retroCrunch(flash + det, 2.05f, 1024.0f);
            }
            normalizePeak(buf, 0.99f);
            return buf;
        }

        case SoundId::SlideStart: {
            // Snappy kinetic floor-slide whoosh + subtle metallic grind scrape (~0.24s)
            auto buf = makeBuf(0.24f);
            float thumpPh = 0.0f;
            float lp1 = 0.0f, lp2 = 0.0f;
            float hpPrev = 0.0f, hpOut = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float n = rng.nextSigned();

                // Snappy kinetic low-mid boost kick-in
                float fThump = 72.0f + 125.0f * std::exp(-t * 36.0f);
                thumpPh += fThump * INV_SR;
                float kick = std::sin(thumpPh * TWO_PI) * envAR(t, 0.002f, 0.075f, 2.0f) * 0.70f;

                // Sweeping bandpass kinetic air whoosh
                float cut = 0.09f + 0.42f * std::sin(clampf(t / 0.24f, 0.0f, 1.0f) * PI);
                lp1 += (n - lp1) * cut;
                lp2 += (lp1 - lp2) * (cut * 0.65f);
                float whoosh = (lp1 - lp2 * 0.55f) * envAR(t, 0.012f, 0.235f, 1.45f) * 2.15f;

                // Subtle metallic armor-boot floor grind scrape
                hpOut = 0.84f * (hpOut + n - hpPrev);
                hpPrev = n;
                float gritFlutter = 0.72f + 0.28f * std::sin(TWO_PI * 46.0f * t);
                float metalRes = (std::sin(TWO_PI * 820.0f * t) * 0.30f +
                                  std::sin(TWO_PI * 1410.0f * t) * 0.25f +
                                  std::sin(TWO_PI * 2260.0f * t) * 0.18f) * (0.45f + 0.55f * std::abs(hpOut));
                float scrape = (hpOut * 0.42f + metalRes * 0.58f) * gritFlutter *
                               envAR(t, 0.018f, 0.225f, 1.7f) * 0.72f;

                buf[i] = retroCrunch(kick + whoosh + scrape, 1.25f, 2048.0f);
            }
            normalizePeak(buf, 0.84f);
            return buf;
        }

        case SoundId::WallKick: {
            // Crisp snappy boot-off-metal thud + upward air-whoosh (~0.18s)
            auto buf = makeBuf(0.18f);
            float thudPh = 0.0f;
            float airPh = 0.0f;
            float lp1 = 0.0f, lp2 = 0.0f;
            float hpPrev = 0.0f, hpOut = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float n = rng.nextSigned();
                hpOut = 0.84f * (hpOut + n - hpPrev);
                hpPrev = n;

                // 1. Snappy boot-sole impact thud (195Hz -> 54Hz)
                float fThud = 54.0f + 141.0f * std::exp(-t * 46.0f);
                thudPh += fThud * INV_SR;
                float thud = (std::sin(thudPh * TWO_PI) * 0.95f + fastTri(thudPh) * 0.25f) *
                             envAR(t, 0.0012f, 0.068f, 2.2f) * 1.20f;

                // 2. Crisp metal wall-plate kick-clack
                float clack = (std::sin(TWO_PI * 960.0f * t) * 0.44f +
                               std::sin(TWO_PI * 1680.0f * t) * 0.34f +
                               hpOut * 0.95f) * std::exp(-t * 92.0f) * 0.88f;

                // 3. Upward kinetic air-whoosh launch sweep
                float u = clampf(t / 0.175f, 0.0f, 1.0f);
                float cut = 0.08f + 0.48f * std::pow(u, 0.75f);
                lp1 += (n - lp1) * cut;
                lp2 += (lp1 - lp2) * (cut * 0.62f);
                float whoosh = (lp1 - lp2 * 0.58f) * envAR(t, 0.010f, 0.175f, 1.35f) * 2.15f;

                float fAir = 240.0f + 560.0f * (u * u);
                airPh += fAir * INV_SR;
                float liftTone = std::sin(airPh * TWO_PI) * envAR(t, 0.012f, 0.165f, 1.6f) * 0.32f;

                buf[i] = retroCrunch(thud + clack + whoosh + liftTone, 1.38f, 2048.0f);
            }
            normalizePeak(buf, 0.88f);
            return buf;
        }

        case SoundId::PickupWeapon: {
            // Unmistakable triumphant retro cyber-reload CLACK-CHIME ascending 2-note metallic lock
            auto buf = makeBuf(0.42f);
            float clackPh = 0.0f;
            float hpPrev = 0.0f, hpOut = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float n = rng.nextSigned();
                hpOut = 0.80f * (hpOut + n - hpPrev);
                hpPrev = n;

                // 1. Heavy mechanical cyber-reload CLACK (0.00..0.095s)
                float fClack = 115.0f + 165.0f * std::exp(-t * 42.0f);
                clackPh += fClack * INV_SR;
                float clack = (std::sin(clackPh * TWO_PI) * 0.65f +
                               std::sin(TWO_PI * 1540.0f * t) * 0.42f +
                               hpOut * 0.85f) * envAR(t, 0.0015f, 0.085f, 2.3f) * 0.95f;

                // 2. First ascending metallic lock chime (A5 = 880Hz, starts at 0.060s)
                float chime1 = 0.0f;
                if (t >= 0.060f) {
                    float t1 = t - 0.060f;
                    float env1 = envAR(t1, 0.002f, 0.19f, 2.0f);
                    float latch = hpOut * std::exp(-t1 * 130.0f) * 0.45f;
                    chime1 = (std::sin(TWO_PI * 880.0f * t1) * 0.62f +
                              fastTri(1760.0f * t1) * 0.28f +
                              std::sin(TWO_PI * 2642.0f * t1) * 0.18f * std::exp(-t1 * 18.0f)) * env1 + latch;
                }

                // 3. Second triumphant ascending lock chime (E6 = 1318.51Hz + warm fifth, starts at 0.145s)
                float chime2 = 0.0f;
                if (t >= 0.145f) {
                    float t2 = t - 0.145f;
                    float env2 = envAR(t2, 0.0025f, 0.27f, 1.85f);
                    float lockSnap = hpOut * std::exp(-t2 * 140.0f) * 0.35f;
                    chime2 = (std::sin(TWO_PI * 1318.51f * t2) * 0.62f +
                              std::sin(TWO_PI * 659.25f * t2) * 0.30f +
                              fastTri(2637.02f * t2) * 0.24f * std::exp(-t2 * 12.0f)) * env2 + lockSnap;
                }

                buf[i] = retroCrunch(clack + chime1 * 0.85f + chime2 * 0.95f, 1.22f, 2048.0f);
            }
            normalizePeak(buf, 0.90f);
            return buf;
        }

        case SoundId::PickupActive: {
            // Glowing tech-module power-up sweep + chime (~0.36s)
            auto buf = makeBuf(0.36f);
            float sweepPh = 0.0f;
            float hpPrev = 0.0f, hpOut = 0.0f;
            constexpr float notes[3] = {1046.50f, 1567.98f, 2093.00f}; // C6, G6, C7
            constexpr float starts[3] = {0.055f, 0.115f, 0.175f};
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float n = rng.nextSigned();
                hpOut = 0.82f * (hpOut + n - hpPrev);
                hpPrev = n;

                // Rising sci-fi module capacitor sweep
                float u = clampf(t / 0.24f, 0.0f, 1.0f);
                float fSw = 260.0f + 1020.0f * (u * u);
                sweepPh += fSw * INV_SR;
                float sweep = (std::sin(sweepPh * TWO_PI) * 0.60f + fastTri(sweepPh * 2.0f) * 0.25f) *
                              envAR(t, 0.006f, 0.28f, 1.4f) * 0.65f;

                // Crisp module socket snap
                float latch = hpOut * std::exp(-t * 140.0f) * 0.45f;

                // Glowing futuristic 3-note tech chime
                float chimes = 0.0f;
                for (int k = 0; k < 3; ++k) {
                    if (t >= starts[k]) {
                        float nt = t - starts[k];
                        float env = envAR(nt, 0.002f, 0.18f, 2.0f);
                        float f = notes[k];
                        chimes += (std::sin(TWO_PI * f * nt) * 0.65f +
                                   fastTri(f * 0.5f * nt) * 0.28f +
                                   std::sin(TWO_PI * (f * 1.5f) * nt) * 0.18f * std::exp(-nt * 18.0f)) * env;
                    }
                }

                buf[i] = retroCrunch(sweep + latch + chimes * 0.65f, 1.18f, 2048.0f);
            }
            normalizePeak(buf, 0.88f);
            return buf;
        }

        case SoundId::ShieldActivate: {
            // Deep harmonic energy barrier hum-up VWWOOOM-SHING (~0.45s)
            auto buf = makeBuf(0.45f);
            float basePh = 0.0f;
            float fifthPh = 0.0f;
            float octPh = 0.0f;
            float lp = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float n = rng.nextSigned();

                // Rising deep harmonic barrier VWWOOOM (92Hz -> 228Hz)
                float u = clampf(t / 0.34f, 0.0f, 1.0f);
                float fBase = 92.0f + 136.0f * std::pow(u, 0.85f);
                float pulse = 0.86f + 0.14f * std::sin(TWO_PI * 22.0f * t);
                basePh += fBase * INV_SR;
                fifthPh += (fBase * 1.50f) * INV_SR;
                octPh += (fBase * 2.01f) * INV_SR;

                float hum = (std::sin(basePh * TWO_PI) * 0.80f +
                             fastSaw(basePh) * 0.22f +
                             std::sin(fifthPh * TWO_PI) * 0.45f +
                             std::sin(octPh * TWO_PI) * 0.32f) *
                            pulse * envAR(t, 0.020f, 0.44f, 1.35f);

                // Filtered energy field whoosh
                lp += (n - lp) * (0.06f + 0.22f * u);
                float fieldAir = lp * envAR(t, 0.015f, 0.32f, 1.6f) * 0.70f;

                // Crystalline energy-shell lock SHING at 0.21s
                float shing = 0.0f;
                if (t >= 0.21f) {
                    float st = t - 0.21f;
                    float sEnv = envAR(st, 0.002f, 0.235f, 2.0f);
                    shing = (std::sin(TWO_PI * 1318.51f * st) * 0.50f +
                             std::sin(TWO_PI * 1975.53f * st) * 0.38f +
                             std::sin(TWO_PI * 2960.00f * st) * 0.26f * std::exp(-st * 12.0f)) * sEnv * 0.95f;
                }

                buf[i] = retroCrunch(hum + fieldAir + shing, 1.35f, 2048.0f);
            }
            normalizePeak(buf, 0.92f);
            return buf;
        }

        case SoundId::ChronoDomeDrop: {
            // Resonant bass drop + shimmering clock-tick time-bubble deploy (~0.55s)
            auto buf = makeBuf(0.55f);
            float subPh = 0.0f;
            float shimPh = 0.0f;
            float modPh = 0.0f;
            // Decelerating clock ticks as time slows inside the dome
            constexpr float tickStarts[4] = {0.065f, 0.155f, 0.265f, 0.395f};
            constexpr float tickFreqs[4]  = {2093.0f, 1864.7f, 1568.0f, 1318.5f};
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;

                // Resonant bass drop (165Hz -> 30Hz)
                float fSub = 30.0f + 135.0f * std::exp(-t * 9.0f);
                subPh += fSub * INV_SR;
                float sub = (std::sin(subPh * TWO_PI) * 1.05f + fastTri(subPh * 2.0f) * 0.25f) *
                            envAR(t, 0.004f, 0.50f, 1.35f);

                // Shimmering downward time-bubble harmonic field
                float fShim = 520.0f + 460.0f * std::exp(-t * 4.5f);
                shimPh += fShim * INV_SR;
                modPh += (fShim * 1.618f) * INV_SR;
                float bubble = std::sin(shimPh * TWO_PI + 1.5f * std::sin(modPh * TWO_PI)) *
                               envAR(t, 0.015f, 0.54f, 1.45f) * 0.52f;

                // Crisp metallic clock-tick chimes
                float ticks = 0.0f;
                for (int k = 0; k < 4; ++k) {
                    if (t >= tickStarts[k]) {
                        float kt = t - tickStarts[k];
                        float f = tickFreqs[k];
                        float tk = (std::sin(TWO_PI * f * kt) * 0.65f +
                                    std::sin(TWO_PI * (f * 2.41f) * kt) * 0.35f) *
                                   envAR(kt, 0.0008f, 0.11f, 2.8f);
                        ticks += tk * 0.68f;
                    }
                }

                buf[i] = retroCrunch(sub + bubble + ticks, 1.38f, 2048.0f);
            }
            normalizePeak(buf, 0.92f);
            return buf;
        }

        case SoundId::HitBeepLow:
        case SoundId::HitBeepMid:
        case SoundId::HitBeepHigh: {
            float freq = 440.0f;
            float dur = 0.095f;
            if (id == SoundId::HitBeepMid)  { freq = 660.0f; dur = 0.085f; }
            if (id == SoundId::HitBeepHigh) { freq = 920.0f; dur = 0.075f; }
            auto buf = makeBuf(dur);
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float env = envAR(t, 0.0018f, dur, 1.9f);
                float s = std::sin(TWO_PI * freq * t) * 0.62f +
                          fastTri(freq * t) * 0.30f +
                          std::sin(TWO_PI * freq * 2.0f * t) * 0.14f * std::exp(-t * 35.0f);
                buf[i] = softClip(s * env * 1.25f);
            }
            normalizePeak(buf, 0.85f);
            return buf;
        }

        case SoundId::KillConfirmPopup: {
            // Crisp Quake/UT-style kill confirm crunch + bright ascending double-chime (~0.24s)
            auto buf = makeBuf(0.24f);
            float thumpPh = 0.0f;
            float hpPrev = 0.0f, hpOut = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float n = rng.nextSigned();
                hpOut = 0.82f * (hpOut + n - hpPrev);
                hpPrev = n;

                // Visceral crisp kill-confirm impact crunch (0..0.065s)
                float fThump = 52.0f + 135.0f * std::exp(-t * 48.0f);
                thumpPh += fThump * INV_SR;
                float thump = std::sin(thumpPh * TWO_PI) * std::exp(-t * 28.0f) * 0.82f;
                float crunch = (hpOut * 0.85f + std::sin(TWO_PI * 2450.0f * t) * 0.40f) *
                               std::exp(-t * 115.0f) * 0.85f;

                // Bright ascending double-chime (D6 -> A6 + D7 sparkle)
                float chime = 0.0f;
                if (t >= 0.012f) {
                    float t1 = t - 0.012f;
                    chime += (std::sin(TWO_PI * 1174.66f * t1) * 0.65f +
                              fastTri(2349.32f * t1) * 0.25f) *
                             envAR(t1, 0.0015f, 0.11f, 2.2f) * 0.85f;
                }
                if (t >= 0.072f) {
                    float t2 = t - 0.072f;
                    chime += (std::sin(TWO_PI * 1760.00f * t2) * 0.62f +
                              std::sin(TWO_PI * 2349.32f * t2) * 0.42f +
                              fastTri(3520.00f * t2) * 0.18f * std::exp(-t2 * 18.0f)) *
                             envAR(t2, 0.0018f, 0.165f, 1.9f) * 1.05f;
                }

                buf[i] = retroCrunch(thump + crunch + chime, 1.28f, 2048.0f);
            }
            normalizePeak(buf, 0.94f);
            return buf;
        }

        case SoundId::AirshotChime: {
            auto buf = makeBuf(0.52f);
            constexpr float notes[4] = {880.0f, 1108.73f, 1318.51f, 1760.0f};
            constexpr float starts[4] = {0.0f, 0.045f, 0.090f, 0.135f};
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float sum = 0.0f;
                for (int k = 0; k < 4; ++k) {
                    if (t >= starts[k]) {
                        float nt = t - starts[k];
                        float env = envAR(nt, 0.003f, 0.36f, 2.0f);
                        float f = notes[k];
                        float bell = std::sin(TWO_PI * f * nt) * 0.65f +
                                     std::sin(TWO_PI * (f * 2.003f) * nt) * 0.25f * std::exp(-nt * 12.0f) +
                                     fastTri(f * 0.5f * nt) * 0.18f;
                        sum += bell * env;
                    }
                }
                buf[i] = softClip(sum * 0.65f);
            }
            normalizePeak(buf, 0.92f);
            return buf;
        }

        case SoundId::PhaseBlink: {
            auto buf = makeBuf(0.30f);
            float ph = 0.0f;
            float hpPrev = 0.0f, hpOut = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float n = rng.nextSigned();
                hpOut = 0.86f * (hpOut + n - hpPrev);
                hpPrev = n;

                // Sharp upward high-pass ZIP + phase-shift whoosh
                float f = 280.0f + 3100.0f * std::pow(clampf(t / 0.22f, 0.0f, 1.0f), 1.6f);
                ph += f * INV_SR;
                float zip = (std::sin(ph * TWO_PI) * 0.6f + fastSaw(ph * 0.5f) * 0.3f) *
                            envAR(t, 0.008f, 0.24f, 1.4f);
                float air = hpOut * envAR(t, 0.004f, 0.29f, 1.8f) * 0.9f;
                buf[i] = retroCrunch(zip + air, 1.35f, 2048.0f);
            }
            normalizePeak(buf, 0.88f);
            return buf;
        }

        case SoundId::GravSlam: {
            auto buf = makeBuf(0.80f);
            float subPh = 0.0f;
            float lp = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float n = rng.nextSigned();

                // Titanic seismic bass drop (175Hz -> 22Hz)
                float fSub = 22.0f + 155.0f * std::exp(-t * 14.0f);
                subPh += fSub * INV_SR;
                float sub = std::sin(subPh * TWO_PI) * envAR(t, 0.003f, 0.72f, 1.35f) * 1.45f;

                // Heavy metallic anvil shockwave clang
                float clang = (std::sin(TWO_PI * 420.0f * t) +
                               std::sin(TWO_PI * 695.0f * t) * 0.7f +
                               std::sin(TWO_PI * 1140.0f * t) * 0.5f) *
                              std::exp(-t * 15.0f) * 0.55f;

                // Shockwave debris sweep
                float cut = 0.05f + 0.42f * std::exp(-t * 7.0f);
                lp += (n - lp) * cut;
                float shock = lp * envAR(t, 0.002f, 0.76f, 1.8f) * 1.8f;

                buf[i] = retroCrunch(sub + clang + shock, 1.8f, 1024.0f);
            }
            normalizePeak(buf, 0.98f);
            return buf;
        }

        case SoundId::RepulsorReflect: {
            auto buf = makeBuf(0.36f);
            float ph = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                // Bright magnetic parry CLANG
                float clang = (std::sin(TWO_PI * 1180.0f * t) * 0.55f +
                               std::sin(TWO_PI * 1845.0f * t) * 0.45f +
                               std::sin(TWO_PI * 2710.0f * t) * 0.35f) *
                              envAR(t, 0.001f, 0.28f, 2.2f);
                // Magnetic WHOOSH rise
                float f = 260.0f + 1350.0f * clampf(t / 0.25f, 0.0f, 1.0f);
                ph += f * INV_SR;
                float whoosh = (std::sin(ph * TWO_PI) * 0.5f + rng.nextSigned() * 0.25f) *
                               envAR(t, 0.01f, 0.35f, 1.5f);
                buf[i] = retroCrunch(clang * 1.25f + whoosh * 0.75f, 1.4f, 2048.0f);
            }
            normalizePeak(buf, 0.92f);
            return buf;
        }

        case SoundId::ChronoStart: {
            auto buf = makeBuf(0.66f);
            float ph1 = 0.0f, ph2 = 0.0f, ph3 = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float u = clampf(t / 0.64f, 0.0f, 1.0f);
                // Dramatic tape-stop slowdown curve
                float rate = 1.0f - 0.82f * std::pow(u, 0.65f);
                ph1 += (220.0f * rate) * INV_SR;
                ph2 += (330.0f * rate) * INV_SR;
                ph3 += (440.0f * rate) * INV_SR;

                float chord = (fastSaw(ph1) * 0.5f + std::sin(ph1 * TWO_PI) * 0.5f) * 0.65f +
                              std::sin(ph2 * TWO_PI) * 0.45f +
                              fastTri(ph3) * 0.35f;
                float env = envAR(t, 0.015f, 0.65f, 1.15f);
                buf[i] = retroCrunch(chord * env, 1.3f, 2048.0f);
            }
            normalizePeak(buf, 0.90f);
            return buf;
        }

        case SoundId::ChronoEnd: {
            auto buf = makeBuf(0.46f);
            float ph1 = 0.0f, ph2 = 0.0f, ph3 = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float u = clampf(t / 0.44f, 0.0f, 1.0f);
                // Reverse tape speed-up + bright snap chime at top
                float rate = 0.22f + 1.08f * (u * u);
                ph1 += (220.0f * rate) * INV_SR;
                ph2 += (330.0f * rate) * INV_SR;
                ph3 += (660.0f * rate) * INV_SR;

                float s = (std::sin(ph1 * TWO_PI) * 0.5f + fastTri(ph2) * 0.4f + std::sin(ph3 * TWO_PI) * 0.35f) *
                          envAR(t, 0.01f, 0.45f, 1.2f);
                if (t > 0.32f) {
                    float ct = t - 0.32f;
                    s += std::sin(TWO_PI * 1320.0f * ct) * std::exp(-ct * 26.0f) * 0.5f;
                }
                buf[i] = retroCrunch(s, 1.2f, 2048.0f);
            }
            normalizePeak(buf, 0.88f);
            return buf;
        }

        case SoundId::Jump: {
            auto buf = makeBuf(0.14f);
            float ph = 0.0f;
            float lp = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float f = 105.0f + 155.0f * clampf(t / 0.11f, 0.0f, 1.0f);
                ph += f * INV_SR;
                float hop = std::sin(ph * TWO_PI) * envAR(t, 0.003f, 0.135f, 1.8f);
                lp += (rng.nextSigned() - lp) * 0.25f;
                float puff = lp * envAR(t, 0.002f, 0.08f, 2.0f) * 0.35f;
                buf[i] = softClip((hop * 0.85f + puff) * 1.15f);
            }
            normalizePeak(buf, 0.72f);
            return buf;
        }

        case SoundId::JumpPad: {
            auto buf = makeBuf(0.52f);
            float ph = 0.0f;
            float lp = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                // Classic Quake rising resonant BOING-WHOOSH
                float baseF = 165.0f + 690.0f * std::pow(clampf(t / 0.46f, 0.0f, 1.0f), 0.75f);
                float wobble = 1.0f + 0.14f * std::sin(TWO_PI * 24.0f * t) * std::exp(-t * 3.5f);
                ph += (baseF * wobble) * INV_SR;
                float boing = (std::sin(ph * TWO_PI) * 0.65f + fastTri(ph * 2.0f) * 0.30f) *
                              envAR(t, 0.006f, 0.50f, 1.35f);

                float cut = 0.08f + 0.45f * clampf(t / 0.35f, 0.0f, 1.0f);
                lp += (rng.nextSigned() - lp) * cut;
                float air = lp * envAR(t, 0.015f, 0.48f, 1.5f) * 0.65f;

                buf[i] = retroCrunch(boing + air, 1.3f, 2048.0f);
            }
            normalizePeak(buf, 0.90f);
            return buf;
        }

        case SoundId::Teleport: {
            auto buf = makeBuf(0.55f);
            float ph = 0.0f;
            float modPh = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                // Shimmering FM sci-fi warp
                float sweep = 360.0f + 540.0f * std::sin(TWO_PI * 3.8f * t) + 520.0f * (t / 0.55f);
                ph += sweep * INV_SR;
                modPh += (sweep * 2.02f) * INV_SR;
                float fm = std::sin(ph * TWO_PI + 2.8f * std::sin(modPh * TWO_PI));
                float shimmer = std::sin(TWO_PI * (1480.0f + 600.0f * t) * t) * 0.25f;
                float env = envAR(t, 0.012f, 0.54f, 1.4f);
                buf[i] = retroCrunch((fm * 0.78f + shimmer) * env, 1.25f, 2048.0f);
            }
            normalizePeak(buf, 0.88f);
            return buf;
        }

        case SoundId::PickupHealth: {
            auto buf = makeBuf(0.28f);
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float s = 0.0f;
                if (t < 0.16f) {
                    s += (std::sin(TWO_PI * 523.25f * t) * 0.7f + fastTri(1046.5f * t) * 0.25f) *
                         envAR(t, 0.004f, 0.16f, 1.8f);
                }
                if (t >= 0.075f) {
                    float t2 = t - 0.075f;
                    s += (std::sin(TWO_PI * 783.99f * t2) * 0.7f + fastTri(1567.98f * t2) * 0.25f) *
                         envAR(t2, 0.004f, 0.20f, 1.8f);
                }
                buf[i] = softClip(s * 0.95f);
            }
            normalizePeak(buf, 0.82f);
            return buf;
        }

        case SoundId::PickupArmor: {
            auto buf = makeBuf(0.30f);
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float clink1 = (std::sin(TWO_PI * 587.33f * t) +
                                std::sin(TWO_PI * 1244.5f * t) * 0.5f) *
                               envAR(t, 0.002f, 0.14f, 2.2f);
                float clink2 = 0.0f;
                if (t >= 0.075f) {
                    float t2 = t - 0.075f;
                    clink2 = (std::sin(TWO_PI * 880.0f * t2) +
                              std::sin(TWO_PI * 1765.0f * t2) * 0.45f) *
                             envAR(t2, 0.002f, 0.22f, 2.0f);
                }
                float lockClick = rng.nextSigned() * std::exp(-t * 140.0f) * 0.35f;
                buf[i] = retroCrunch((clink1 + clink2) * 0.75f + lockClick, 1.2f, 2048.0f);
            }
            normalizePeak(buf, 0.84f);
            return buf;
        }

        case SoundId::PickupAmmo: {
            auto buf = makeBuf(0.20f);
            float hpPrev = 0.0f, hpOut = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float n = rng.nextSigned();
                hpOut = 0.78f * (hpOut + n - hpPrev);
                hpPrev = n;

                float s = 0.0f;
                if (t < 0.09f) {
                    s += (hpOut * 0.65f + std::sin(TWO_PI * 1320.0f * t) * 0.4f) *
                         envAR(t, 0.0015f, 0.085f, 2.4f);
                }
                if (t >= 0.075f) {
                    float t2 = t - 0.075f;
                    s += (hpOut * 0.75f + std::sin(TWO_PI * 1720.0f * t2) * 0.45f) *
                         envAR(t2, 0.0015f, 0.11f, 2.2f);
                }
                buf[i] = retroCrunch(s * 1.15f, 1.25f, 2048.0f);
            }
            normalizePeak(buf, 0.82f);
            return buf;
        }

        case SoundId::PickupQuad: {
            auto buf = makeBuf(0.95f);
            // Ominous heroic D-power chord (D2, A2, D3, A3, D4) with detuned growl
            constexpr float freqs[5] = {73.42f, 110.0f, 146.83f, 220.0f, 293.66f};
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float env = envAR(t, 0.03f, 0.94f, 1.35f);
                float chord = 0.0f;
                for (int k = 0; k < 5; ++k) {
                    float f = freqs[k];
                    float a = fastSaw(f * t);
                    float b = fastSaw((f * 1.007f) * t);
                    float w = (k == 0) ? 0.50f : (0.34f / (1.0f + 0.15f * k));
                    chord += (a + b) * 0.5f * w;
                }
                // Heroic rising harmonic gleam
                float gleam = std::sin(TWO_PI * (587.33f + 120.0f * t) * t) *
                              envAR(t, 0.08f, 0.80f, 1.6f) * 0.28f;
                buf[i] = retroCrunch((chord + gleam) * env, 1.85f, 1024.0f);
            }
            normalizePeak(buf, 0.94f);
            return buf;
        }

        case SoundId::PlayerHurt: {
            auto buf = makeBuf(0.24f);
            float ph = 0.0f;
            float lp = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float f = 72.0f + 95.0f * std::exp(-t * 18.0f);
                ph += f * INV_SR;
                float grunt = (fastSaw(ph) * 0.55f + std::sin(ph * TWO_PI) * 0.55f) *
                              envAR(t, 0.004f, 0.22f, 1.7f);
                lp += (rng.nextSigned() - lp) * 0.28f;
                float crunch = lp * std::exp(-t * 28.0f) * 0.9f;
                buf[i] = retroCrunch(grunt + crunch, 1.65f, 1024.0f);
            }
            normalizePeak(buf, 0.90f);
            return buf;
        }

        case SoundId::FragKill: {
            auto buf = makeBuf(0.36f);
            float subPh = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                // Sub impact punch
                float fSub = 58.0f + 110.0f * std::exp(-t * 28.0f);
                subPh += fSub * INV_SR;
                float punch = std::sin(subPh * TWO_PI) * std::exp(-t * 18.0f) * 0.75f;

                // Crisp two-step metallic stinger (E5 -> B5 + E6)
                float stinger = 0.0f;
                if (t < 0.16f) {
                    stinger += (std::sin(TWO_PI * 659.25f * t) * 0.6f + fastTri(1318.5f * t) * 0.35f) *
                               envAR(t, 0.002f, 0.15f, 2.0f);
                }
                if (t >= 0.065f) {
                    float t2 = t - 0.065f;
                    stinger += (std::sin(TWO_PI * 987.77f * t2) * 0.55f +
                                std::sin(TWO_PI * 1318.5f * t2) * 0.45f) *
                               envAR(t2, 0.002f, 0.28f, 1.8f);
                }
                buf[i] = retroCrunch(punch + stinger, 1.35f, 2048.0f);
            }
            normalizePeak(buf, 0.92f);
            return buf;
        }

        case SoundId::FragDeath: {
            auto buf = makeBuf(0.68f);
            float ph = 0.0f;
            float lp = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float f = 38.0f + 230.0f * std::exp(-t * 5.2f);
                ph += f * INV_SR;
                float drop = (fastSaw(ph) * 0.55f + fastSquare(ph * 0.5f) * 0.45f) *
                             envAR(t, 0.005f, 0.66f, 1.35f);
                lp += (rng.nextSigned() - lp) * 0.16f;
                float rumble = lp * envAR(t, 0.003f, 0.50f, 1.7f) * 1.1f;
                buf[i] = retroCrunch(drop + rumble, 1.75f, 1024.0f);
            }
            normalizePeak(buf, 0.92f);
            return buf;
        }

        case SoundId::SurgeAnnounce: {
            auto buf = makeBuf(0.95f);
            // Dramatic dual-pulse industrial Rift Surge klaxon horn
            float ph1 = 0.0f, ph2 = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                // Two ominous swells (0..0.44s and 0.46..0.94s)
                float pulseT = (t < 0.45f) ? t : (t - 0.45f);
                float env = envAR(pulseT, 0.045f, 0.43f, 1.25f);
                float bend = 1.0f + 0.08f * std::sin(TWO_PI * 2.2f * pulseT);
                float f1 = 146.83f * bend; // D3
                float f2 = 155.56f * bend; // Eb3 ominous Phrygian minor-second clash
                ph1 += f1 * INV_SR;
                ph2 += f2 * INV_SR;

                float horn = fastSaw(ph1) * 0.48f + fastSaw(ph2) * 0.42f +
                             std::sin(ph1 * 0.5f * TWO_PI) * 0.55f;
                buf[i] = retroCrunch(horn * env, 1.9f, 1024.0f);
            }
            normalizePeak(buf, 0.92f);
            return buf;
        }

        case SoundId::CinematicIntroSting: {
            // Dramatic PS2 arena synth brass/horn chord swell + industrial sub-impact (~1.4s)
            auto buf = makeBuf(1.40f);
            // Epic dark D-minor heroic arena brass stack: D2, A2, D3, F3, A3, D4
            constexpr float freqs[6] = {73.42f, 110.00f, 146.83f, 174.61f, 220.00f, 293.66f};
            float subPh = 0.0f;
            float risePh = 0.0f;
            float lpBrass1 = 0.0f, lpBrass2 = 0.0f;
            float lpNoise = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float n = rng.nextSigned();

                // 1. Pre-impact tension riser (0.00..0.34s)
                float riser = 0.0f;
                if (t < 0.36f) {
                    float u = clampf(t / 0.34f, 0.0f, 1.0f);
                    float fR = 110.0f + 540.0f * (u * u);
                    risePh += fR * INV_SR;
                    riser = (fastSaw(risePh) * 0.45f + n * 0.25f) * (u * u) * 0.55f;
                }

                // 2. Massive industrial sub-impact + anvil clang at t = 0.30s
                float impact = 0.0f;
                if (t >= 0.30f) {
                    float it = t - 0.30f;
                    float fSub = 26.0f + 118.0f * std::exp(-it * 10.5f);
                    subPh += fSub * INV_SR;
                    float sub = std::sin(subPh * TWO_PI) * envAR(it, 0.004f, 0.82f, 1.45f) * 1.35f;
                    float anvil = (std::sin(TWO_PI * 392.0f * it) * 0.45f +
                                   std::sin(TWO_PI * 645.0f * it) * 0.35f +
                                   std::sin(TWO_PI * 1085.0f * it) * 0.25f) *
                                  std::exp(-it * 14.0f) * 0.65f;
                    lpNoise += (n - lpNoise) * (0.04f + 0.30f * std::exp(-it * 6.0f));
                    float boom = lpNoise * envAR(it, 0.003f, 0.70f, 1.7f) * 1.45f;
                    impact = sub + anvil + boom;
                }

                // 3. Dramatic PS2 arena synth brass chord swell (0.26..1.39s)
                float brass = 0.0f;
                if (t >= 0.26f) {
                    float bt = t - 0.26f;
                    float bEnv = envAR(bt, 0.14f, 1.13f, 1.25f);
                    float rawChord = 0.0f;
                    for (int k = 0; k < 6; ++k) {
                        float f = freqs[k];
                        float w = (k == 0) ? 0.46f : (0.32f / (1.0f + 0.12f * static_cast<float>(k)));
                        rawChord += (fastSaw(f * bt) + fastSaw((f * 1.006f) * bt) +
                                     fastSaw((f * 0.994f) * bt)) * (0.333f * w);
                    }
                    // Resonant brass filter opens during swell
                    float cut = clampf(0.06f + 0.34f * std::sin(clampf(bt / 0.85f, 0.0f, 1.0f) * PI), 0.05f, 0.48f);
                    lpBrass1 += (rawChord - lpBrass1) * cut;
                    lpBrass2 += (lpBrass1 - lpBrass2) * (cut * 0.9f);
                    brass = lpBrass2 * bEnv * 1.85f;
                }

                buf[i] = retroCrunch(riser + impact + brass, 1.65f, 1024.0f);
            }
            normalizePeak(buf, 0.96f);
            return buf;
        }

        // ====================================================================
        // Formant-Synthesized PS2 Robotic/Vocoder Announcer Voices
        // ====================================================================

        case SoundId::AnnounceFight: {
            // Punchy 1-syllable commanding metallic shout "FIGHT!" + horn hit (~0.55s)
            VocoderVoiceProfile prof;
            prof.subOctave = 0.48f;
            prof.ringModHz = 55.0f;
            prof.ringModMix = 0.18f;
            prof.chorusMix = 0.35f;
            prof.reverbMix = 0.30f;
            prof.reverbDelayMs = 62.0f;
            prof.drive = 1.85f;

            std::vector<VocoderSyllable> syls = {
                {0.02f, 0.36f, 134.0f, 94.0f, 760.0f, 360.0f, 1140.0f, 2220.0f, 2700.0f, 0.048f, 2900.0f, 0.045f, 3600.0f, 1.15f}
            };
            auto buf = synthVocoderPhrase(0.55f, syls, prof, rng);

            // Commanding arena horn stab + sub hit layered underneath
            float subPh = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float fSub = 44.0f + 96.0f * std::exp(-t * 16.0f);
                subPh += fSub * INV_SR;
                float hit = std::sin(subPh * TWO_PI) * envAR(t, 0.004f, 0.30f, 1.6f) * 0.45f;
                float horn = (fastSaw(146.83f * t) * 0.5f + fastSaw(220.0f * t) * 0.4f +
                              fastSaw(293.66f * t) * 0.3f) * envAR(t, 0.01f, 0.46f, 1.7f) * 0.24f;
                buf[i] = softClip(buf[i] * 0.92f + hit + horn);
            }
            normalizePeak(buf, 0.95f);
            return buf;
        }

        case SoundId::AnnounceFirstBlood: {
            // Dramatic 2-syllable heavy drop-pitch robotic announcer "FIRST BLOOD!" (~0.85s)
            VocoderVoiceProfile prof;
            prof.subOctave = 0.56f;
            prof.ringModHz = 42.0f;
            prof.ringModMix = 0.22f;
            prof.chorusMix = 0.34f;
            prof.reverbMix = 0.34f;
            prof.reverbDelayMs = 70.0f;
            prof.drive = 1.90f;

            std::vector<VocoderSyllable> syls = {
                {0.02f, 0.32f, 120.0f, 108.0f, 520.0f, 460.0f, 1380.0f, 1260.0f, 2480.0f, 0.052f, 2700.0f, 0.060f, 4000.0f, 1.00f},
                {0.37f, 0.38f, 114.0f,  74.0f, 660.0f, 560.0f, 1180.0f, 1020.0f, 2400.0f, 0.025f, 1000.0f, 0.032f, 1750.0f, 1.18f}
            };
            auto buf = synthVocoderPhrase(0.85f, syls, prof, rng);

            // Heavy crimson sub-drop accent on "BLOOD"
            float subPh = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                if (t >= 0.36f) {
                    float st = t - 0.36f;
                    float fSub = 34.0f + 85.0f * std::exp(-st * 12.0f);
                    subPh += fSub * INV_SR;
                    float sub = std::sin(subPh * TWO_PI) * envAR(st, 0.005f, 0.42f, 1.5f) * 0.42f;
                    buf[i] = softClip(buf[i] * 0.92f + sub);
                }
            }
            normalizePeak(buf, 0.95f);
            return buf;
        }

        case SoundId::AnnounceDoubleKill: {
            // Crisp rhythmic 3-syllable ascending announcer "DOU-BLE KILL!" (~0.85s)
            VocoderVoiceProfile prof;
            prof.subOctave = 0.40f;
            prof.ringModHz = 50.0f;
            prof.ringModMix = 0.16f;
            prof.chorusMix = 0.32f;
            prof.reverbMix = 0.28f;
            prof.reverbDelayMs = 60.0f;
            prof.drive = 1.75f;

            std::vector<VocoderSyllable> syls = {
                {0.02f, 0.19f, 122.0f, 132.0f, 650.0f, 600.0f, 1220.0f, 1160.0f, 2550.0f, 0.022f, 1550.0f, 0.000f, 2600.0f, 0.96f},
                {0.23f, 0.17f, 134.0f, 144.0f, 500.0f, 440.0f, 1420.0f, 1240.0f, 2500.0f, 0.020f, 1100.0f, 0.000f, 2400.0f, 0.92f},
                {0.43f, 0.34f, 156.0f, 124.0f, 400.0f, 460.0f, 2060.0f, 1320.0f, 2780.0f, 0.036f, 2500.0f, 0.000f, 2800.0f, 1.18f}
            };
            auto buf = synthVocoderPhrase(0.85f, syls, prof, rng);
            normalizePeak(buf, 0.94f);
            return buf;
        }

        case SoundId::AnnounceTripleKill: {
            // Intense 3-syllable higher-energy announcer "TRI-PLE KILL!" (~0.90s)
            VocoderVoiceProfile prof;
            prof.subOctave = 0.38f;
            prof.ringModHz = 62.0f;
            prof.ringModMix = 0.20f;
            prof.chorusMix = 0.36f;
            prof.reverbMix = 0.32f;
            prof.reverbDelayMs = 66.0f;
            prof.drive = 1.85f;

            std::vector<VocoderSyllable> syls = {
                {0.02f, 0.20f, 144.0f, 160.0f, 410.0f, 450.0f, 2060.0f, 1880.0f, 2800.0f, 0.032f, 2950.0f, 0.000f, 2800.0f, 1.00f},
                {0.24f, 0.18f, 158.0f, 170.0f, 500.0f, 430.0f, 1420.0f, 1220.0f, 2580.0f, 0.024f, 1850.0f, 0.000f, 2500.0f, 0.95f},
                {0.45f, 0.37f, 188.0f, 142.0f, 400.0f, 470.0f, 2120.0f, 1340.0f, 2880.0f, 0.038f, 2600.0f, 0.000f, 3000.0f, 1.22f}
            };
            auto buf = synthVocoderPhrase(0.90f, syls, prof, rng);

            // Energetic synth gleam accent on the climax syllable
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                if (t >= 0.45f) {
                    float st = t - 0.45f;
                    float gleam = (std::sin(TWO_PI * 880.0f * st) * 0.5f +
                                   std::sin(TWO_PI * 1318.51f * st) * 0.4f) *
                                  envAR(st, 0.005f, 0.38f, 2.0f) * 0.24f;
                    buf[i] = softClip(buf[i] * 0.92f + gleam);
                }
            }
            normalizePeak(buf, 0.95f);
            return buf;
        }

        case SoundId::AnnounceMultiKill: {
            // Blistering 3-syllable high-voltage announcer "MUL-TI KILL!" (~0.92s)
            VocoderVoiceProfile prof;
            prof.subOctave = 0.44f;
            prof.ringModHz = 68.0f;
            prof.ringModMix = 0.22f;
            prof.chorusMix = 0.38f;
            prof.reverbMix = 0.35f;
            prof.reverbDelayMs = 70.0f;
            prof.drive = 1.92f;

            std::vector<VocoderSyllable> syls = {
                {0.02f, 0.20f, 148.0f, 166.0f, 620.0f, 540.0f, 1180.0f, 1120.0f, 2550.0f, 0.020f, 1200.0f, 0.000f, 2400.0f, 1.00f},
                {0.24f, 0.19f, 168.0f, 184.0f, 340.0f, 310.0f, 2240.0f, 2360.0f, 2950.0f, 0.024f, 3100.0f, 0.000f, 2800.0f, 1.02f},
                {0.46f, 0.38f, 204.0f, 148.0f, 400.0f, 480.0f, 2140.0f, 1340.0f, 2900.0f, 0.036f, 2650.0f, 0.000f, 3000.0f, 1.25f}
            };
            auto buf = synthVocoderPhrase(0.92f, syls, prof, rng);
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                if (t >= 0.46f) {
                    float st = t - 0.46f;
                    float stab = (std::sin(TWO_PI * 1046.50f * st) * 0.45f +
                                  std::sin(TWO_PI * 1567.98f * st) * 0.38f) *
                                 envAR(st, 0.004f, 0.38f, 1.8f) * 0.24f;
                    buf[i] = softClip(buf[i] * 0.90f + stab);
                }
            }
            normalizePeak(buf, 0.95f);
            return buf;
        }

        case SoundId::AnnounceAirshot: {
            // Euphoric 2-syllable soaring cyber-announcer "AIR-SHOT!" + chime (~0.80s)
            VocoderVoiceProfile prof;
            prof.q1 = 6.2f;
            prof.q2 = 8.0f;
            prof.subOctave = 0.30f;
            prof.ringModHz = 74.0f;
            prof.ringModMix = 0.14f;
            prof.chorusMix = 0.38f;
            prof.reverbMix = 0.30f;
            prof.reverbDelayMs = 58.0f;
            prof.drive = 1.65f;

            std::vector<VocoderSyllable> syls = {
                {0.02f, 0.29f, 148.0f, 192.0f, 590.0f, 460.0f, 1860.0f, 1520.0f, 2750.0f, 0.016f, 2300.0f, 0.000f, 2600.0f, 1.05f},
                {0.34f, 0.34f, 196.0f, 152.0f, 740.0f, 670.0f, 1140.0f, 1050.0f, 2600.0f, 0.068f, 3450.0f, 0.032f, 3300.0f, 1.15f}
            };
            auto buf = synthVocoderPhrase(0.80f, syls, prof, rng);

            // Euphoric ascending cyber-chime sparkle
            constexpr float chimeNotes[3] = {1174.66f, 1567.98f, 2349.32f};
            constexpr float chimeStarts[3] = {0.06f, 0.18f, 0.34f};
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float shimmer = 0.0f;
                for (int k = 0; k < 3; ++k) {
                    if (t >= chimeStarts[k]) {
                        float nt = t - chimeStarts[k];
                        shimmer += (std::sin(TWO_PI * chimeNotes[k] * nt) * 0.65f +
                                    fastTri(chimeNotes[k] * 0.5f * nt) * 0.25f) *
                                   envAR(nt, 0.003f, 0.36f, 2.0f) * 0.22f;
                    }
                }
                buf[i] = softClip(buf[i] * 0.90f + shimmer);
            }
            normalizePeak(buf, 0.94f);
            return buf;
        }

        case SoundId::AnnounceCoreNuke: {
            // Seismic 2-syllable heavy bass announcer "CORE NUKE!" (~0.88s)
            VocoderVoiceProfile prof;
            prof.subOctave = 0.65f;
            prof.ringModHz = 40.0f;
            prof.ringModMix = 0.26f;
            prof.chorusMix = 0.36f;
            prof.reverbMix = 0.38f;
            prof.reverbDelayMs = 76.0f;
            prof.drive = 2.05f;

            std::vector<VocoderSyllable> syls = {
                {0.02f, 0.28f, 118.0f, 110.0f, 540.0f, 470.0f,  960.0f, 1080.0f, 2400.0f, 0.036f, 2400.0f, 0.000f, 2200.0f, 1.05f},
                {0.34f, 0.42f, 126.0f,  72.0f, 340.0f, 300.0f, 1680.0f,  980.0f, 2450.0f, 0.022f, 1500.0f, 0.036f, 2700.0f, 1.24f}
            };
            auto buf = synthVocoderPhrase(0.88f, syls, prof, rng);
            float subPh = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                if (t >= 0.33f) {
                    float st = t - 0.33f;
                    float fSub = 28.0f + 96.0f * std::exp(-st * 11.0f);
                    subPh += fSub * INV_SR;
                    float sub = std::sin(subPh * TWO_PI) * envAR(st, 0.005f, 0.48f, 1.4f) * 0.44f;
                    buf[i] = softClip(buf[i] * 0.90f + sub);
                }
            }
            normalizePeak(buf, 0.96f);
            return buf;
        }

        case SoundId::AnnounceHeadshot: {
            // Razor-sharp 2-syllable announcer "HEAD-SHOT!" + precision ping (~0.76s)
            VocoderVoiceProfile prof;
            prof.q1 = 6.2f;
            prof.q2 = 7.8f;
            prof.subOctave = 0.36f;
            prof.ringModHz = 58.0f;
            prof.ringModMix = 0.16f;
            prof.chorusMix = 0.34f;
            prof.reverbMix = 0.28f;
            prof.reverbDelayMs = 56.0f;
            prof.drive = 1.75f;

            std::vector<VocoderSyllable> syls = {
                {0.02f, 0.24f, 144.0f, 162.0f, 560.0f, 510.0f, 1840.0f, 1740.0f, 2680.0f, 0.038f, 2600.0f, 0.022f, 1800.0f, 1.02f},
                {0.29f, 0.34f, 176.0f, 130.0f, 740.0f, 660.0f, 1140.0f, 1060.0f, 2600.0f, 0.064f, 3600.0f, 0.032f, 3400.0f, 1.18f}
            };
            auto buf = synthVocoderPhrase(0.76f, syls, prof, rng);
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float ping = std::sin(TWO_PI * 1760.0f * t) * envAR(t, 0.002f, 0.18f, 2.2f) * 0.22f;
                buf[i] = softClip(buf[i] * 0.92f + ping);
            }
            normalizePeak(buf, 0.94f);
            return buf;
        }

        case SoundId::AnnounceSlideKill: {
            // Kinetic 2-syllable announcer "SLIDE KILL!" (~0.78s)
            VocoderVoiceProfile prof;
            prof.subOctave = 0.36f;
            prof.ringModHz = 60.0f;
            prof.ringModMix = 0.18f;
            prof.chorusMix = 0.34f;
            prof.reverbMix = 0.28f;
            prof.reverbDelayMs = 56.0f;
            prof.drive = 1.78f;

            std::vector<VocoderSyllable> syls = {
                {0.02f, 0.30f, 140.0f, 172.0f, 740.0f, 360.0f, 1180.0f, 2180.0f, 2750.0f, 0.062f, 4300.0f, 0.024f, 1900.0f, 1.02f},
                {0.35f, 0.32f, 180.0f, 134.0f, 400.0f, 470.0f, 2080.0f, 1320.0f, 2820.0f, 0.034f, 2600.0f, 0.000f, 2800.0f, 1.18f}
            };
            auto buf = synthVocoderPhrase(0.78f, syls, prof, rng);
            normalizePeak(buf, 0.94f);
            return buf;
        }

        case SoundId::AnnounceRevenge: {
            // Gritty dramatic 2-syllable announcer "RE-VENGE!" (~0.80s)
            VocoderVoiceProfile prof;
            prof.subOctave = 0.50f;
            prof.ringModHz = 46.0f;
            prof.ringModMix = 0.22f;
            prof.chorusMix = 0.34f;
            prof.reverbMix = 0.34f;
            prof.reverbDelayMs = 68.0f;
            prof.drive = 1.88f;

            std::vector<VocoderSyllable> syls = {
                {0.02f, 0.22f, 128.0f, 118.0f, 380.0f, 340.0f, 2020.0f, 2120.0f, 2680.0f, 0.022f, 1700.0f, 0.000f, 2400.0f, 0.96f},
                {0.26f, 0.42f, 136.0f,  88.0f, 560.0f, 500.0f, 1820.0f, 1620.0f, 2620.0f, 0.044f, 2400.0f, 0.056f, 3400.0f, 1.20f}
            };
            auto buf = synthVocoderPhrase(0.80f, syls, prof, rng);
            normalizePeak(buf, 0.95f);
            return buf;
        }

        case SoundId::AnnounceUnstoppable: {
            // Epic 4-syllable booming reverb announcer "UN-STOP-PA-BLE!" (~1.05s)
            VocoderVoiceProfile prof;
            prof.subOctave = 0.60f;
            prof.ringModHz = 48.0f;
            prof.ringModMix = 0.22f;
            prof.chorusMix = 0.38f;
            prof.reverbMix = 0.44f;
            prof.reverbDelayMs = 82.0f;
            prof.drive = 1.92f;

            std::vector<VocoderSyllable> syls = {
                {0.02f, 0.16f, 110.0f, 118.0f, 620.0f, 580.0f, 1220.0f, 1180.0f, 2460.0f, 0.012f, 1300.0f, 0.000f, 2200.0f, 0.92f},
                {0.20f, 0.26f, 142.0f, 130.0f, 750.0f, 700.0f, 1120.0f, 1080.0f, 2520.0f, 0.056f, 4100.0f, 0.024f, 1750.0f, 1.22f},
                {0.48f, 0.17f, 122.0f, 114.0f, 620.0f, 560.0f, 1320.0f, 1260.0f, 2480.0f, 0.020f, 1650.0f, 0.000f, 2300.0f, 0.95f},
                {0.67f, 0.28f, 112.0f,  84.0f, 500.0f, 430.0f, 1400.0f, 1150.0f, 2400.0f, 0.020f, 1050.0f, 0.000f, 2200.0f, 1.08f}
            };
            auto buf = synthVocoderPhrase(1.05f, syls, prof, rng);

            // Booming arena power swell underneath
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float pad = (std::sin(TWO_PI * 73.42f * t) * 0.55f +
                             fastSaw(146.83f * t) * 0.22f +
                             fastSaw(220.00f * t) * 0.18f) *
                            envAR(t, 0.08f, 1.02f, 1.4f) * 0.28f;
                buf[i] = softClip(buf[i] * 0.90f + pad);
            }
            normalizePeak(buf, 0.96f);
            return buf;
        }

        case SoundId::AnnounceGodlike: {
            // Colossal cathedral-reverb 2-syllable announcer "GOD-LIKE!" (~1.05s)
            VocoderVoiceProfile prof;
            prof.subOctave = 0.68f;
            prof.ringModHz = 44.0f;
            prof.ringModMix = 0.20f;
            prof.chorusMix = 0.42f;
            prof.reverbMix = 0.48f;
            prof.reverbDelayMs = 88.0f;
            prof.drive = 1.95f;

            std::vector<VocoderSyllable> syls = {
                {0.03f, 0.34f, 116.0f, 104.0f, 740.0f, 660.0f, 1120.0f, 1040.0f, 2450.0f, 0.028f, 1550.0f, 0.026f, 1750.0f, 1.15f},
                {0.40f, 0.44f, 134.0f,  90.0f, 760.0f, 380.0f, 1160.0f, 2180.0f, 2760.0f, 0.024f, 1400.0f, 0.040f, 2900.0f, 1.24f}
            };
            auto buf = synthVocoderPhrase(1.05f, syls, prof, rng);
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float choir = (std::sin(TWO_PI * 146.83f * t) * 0.45f +
                               fastSaw(220.00f * t) * 0.22f +
                               std::sin(TWO_PI * 293.66f * t) * 0.30f +
                               std::sin(TWO_PI * 440.00f * t) * 0.20f) *
                              envAR(t, 0.06f, 1.02f, 1.35f) * 0.30f;
                buf[i] = softClip(buf[i] * 0.88f + choir);
            }
            normalizePeak(buf, 0.96f);
            return buf;
        }

        case SoundId::AnnounceMatchPoint: {
            // Urgent commanding 2-syllable announcer "MATCH POINT!" + klaxon (~0.88s)
            VocoderVoiceProfile prof;
            prof.subOctave = 0.48f;
            prof.ringModHz = 56.0f;
            prof.ringModMix = 0.20f;
            prof.chorusMix = 0.35f;
            prof.reverbMix = 0.34f;
            prof.reverbDelayMs = 68.0f;
            prof.drive = 1.88f;

            std::vector<VocoderSyllable> syls = {
                {0.02f, 0.30f, 134.0f, 146.0f, 680.0f, 620.0f, 1740.0f, 1660.0f, 2600.0f, 0.022f, 1200.0f, 0.056f, 3400.0f, 1.05f},
                {0.35f, 0.38f, 158.0f, 114.0f, 520.0f, 380.0f,  940.0f, 2060.0f, 2660.0f, 0.028f, 2100.0f, 0.044f, 3600.0f, 1.20f}
            };
            auto buf = synthVocoderPhrase(0.88f, syls, prof, rng);
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float horn = (fastSaw(146.83f * t) * 0.45f + fastSaw(293.66f * t) * 0.30f) *
                             envAR(t, 0.015f, 0.78f, 1.5f) * 0.22f;
                buf[i] = softClip(buf[i] * 0.90f + horn);
            }
            normalizePeak(buf, 0.95f);
            return buf;
        }

        case SoundId::AnnounceFlagTaken: {
            // Urgent 3-syllable CTF announcer "FLAG TA-KEN!" (~0.84s)
            VocoderVoiceProfile prof;
            prof.subOctave = 0.40f;
            prof.ringModHz = 64.0f;
            prof.ringModMix = 0.18f;
            prof.chorusMix = 0.34f;
            prof.reverbMix = 0.30f;
            prof.reverbDelayMs = 60.0f;
            prof.drive = 1.78f;

            std::vector<VocoderSyllable> syls = {
                {0.02f, 0.24f, 136.0f, 152.0f, 680.0f, 620.0f, 1720.0f, 1620.0f, 2620.0f, 0.046f, 2800.0f, 0.020f, 1800.0f, 1.05f},
                {0.29f, 0.20f, 160.0f, 174.0f, 480.0f, 390.0f, 2080.0f, 2240.0f, 2820.0f, 0.028f, 3200.0f, 0.000f, 2600.0f, 1.05f},
                {0.51f, 0.22f, 164.0f, 128.0f, 500.0f, 450.0f, 1460.0f, 1340.0f, 2550.0f, 0.028f, 2500.0f, 0.000f, 2400.0f, 1.02f}
            };
            auto buf = synthVocoderPhrase(0.84f, syls, prof, rng);
            normalizePeak(buf, 0.94f);
            return buf;
        }

        case SoundId::AnnounceFlagCaptured: {
            // Triumphant 3-syllable CTF announcer "FLAG CAP-TURED!" + fanfare chime (~0.94s)
            VocoderVoiceProfile prof;
            prof.subOctave = 0.42f;
            prof.ringModHz = 56.0f;
            prof.ringModMix = 0.16f;
            prof.chorusMix = 0.36f;
            prof.reverbMix = 0.36f;
            prof.reverbDelayMs = 68.0f;
            prof.drive = 1.76f;

            std::vector<VocoderSyllable> syls = {
                {0.02f, 0.24f, 138.0f, 156.0f, 680.0f, 620.0f, 1720.0f, 1620.0f, 2620.0f, 0.046f, 2800.0f, 0.000f, 2200.0f, 1.04f},
                {0.29f, 0.22f, 162.0f, 176.0f, 680.0f, 640.0f, 1740.0f, 1640.0f, 2660.0f, 0.032f, 2600.0f, 0.000f, 2200.0f, 1.12f},
                {0.53f, 0.28f, 182.0f, 142.0f, 520.0f, 460.0f, 1440.0f, 1320.0f, 2560.0f, 0.052f, 3400.0f, 0.024f, 1800.0f, 1.16f}
            };
            auto buf = synthVocoderPhrase(0.94f, syls, prof, rng);
            constexpr float notes[3] = {587.33f, 880.00f, 1174.66f};
            constexpr float starts[3] = {0.06f, 0.24f, 0.46f};
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float fanfare = 0.0f;
                for (int k = 0; k < 3; ++k) {
                    if (t >= starts[k]) {
                        float nt = t - starts[k];
                        fanfare += (std::sin(TWO_PI * notes[k] * nt) * 0.6f + fastTri(notes[k] * 0.5f * nt) * 0.3f) *
                                   envAR(nt, 0.005f, 0.40f, 1.7f) * 0.20f;
                    }
                }
                buf[i] = softClip(buf[i] * 0.90f + fanfare);
            }
            normalizePeak(buf, 0.95f);
            return buf;
        }

        case SoundId::AnnounceFlagReturned: {
            // Crisp 3-syllable CTF announcer "FLAG RE-TURNED!" (~0.88s)
            VocoderVoiceProfile prof;
            prof.subOctave = 0.40f;
            prof.ringModHz = 54.0f;
            prof.ringModMix = 0.16f;
            prof.chorusMix = 0.34f;
            prof.reverbMix = 0.30f;
            prof.reverbDelayMs = 60.0f;
            prof.drive = 1.74f;

            std::vector<VocoderSyllable> syls = {
                {0.02f, 0.22f, 132.0f, 144.0f, 680.0f, 620.0f, 1720.0f, 1620.0f, 2600.0f, 0.044f, 2800.0f, 0.000f, 2200.0f, 1.02f},
                {0.27f, 0.17f, 144.0f, 152.0f, 380.0f, 340.0f, 2060.0f, 2140.0f, 2720.0f, 0.020f, 1750.0f, 0.000f, 2400.0f, 0.96f},
                {0.46f, 0.30f, 160.0f, 122.0f, 520.0f, 460.0f, 1380.0f, 1260.0f, 2500.0f, 0.030f, 3100.0f, 0.024f, 1800.0f, 1.14f}
            };
            auto buf = synthVocoderPhrase(0.88f, syls, prof, rng);
            normalizePeak(buf, 0.94f);
            return buf;
        }

        case SoundId::AnnounceVictory: {
            // Triumphant 3-syllable announcer "VIC-TO-RY!" + heroic brass chord (~1.25s)
            VocoderVoiceProfile prof;
            prof.subOctave = 0.44f;
            prof.ringModHz = 54.0f;
            prof.ringModMix = 0.15f;
            prof.chorusMix = 0.36f;
            prof.reverbMix = 0.38f;
            prof.reverbDelayMs = 74.0f;
            prof.drive = 1.70f;

            std::vector<VocoderSyllable> syls = {
                {0.04f, 0.23f, 136.0f, 154.0f, 400.0f, 420.0f, 2020.0f, 1860.0f, 2750.0f, 0.036f, 2200.0f, 0.024f, 2500.0f, 1.02f},
                {0.30f, 0.20f, 160.0f, 168.0f, 520.0f, 490.0f,  980.0f,  920.0f, 2520.0f, 0.026f, 3150.0f, 0.000f, 2600.0f, 1.00f},
                {0.53f, 0.42f, 182.0f, 170.0f, 310.0f, 290.0f, 2260.0f, 2400.0f, 3000.0f, 0.022f, 1650.0f, 0.000f, 2800.0f, 1.22f}
            };
            auto buf = synthVocoderPhrase(1.25f, syls, prof, rng);

            // Heroic D-major PS2 brass fanfare chord (D3, A3, D4, F#4, A4)
            constexpr float brassF[5] = {146.83f, 220.00f, 293.66f, 369.99f, 440.00f};
            float lpBrass = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float raw = 0.0f;
                for (int k = 0; k < 5; ++k) {
                    float f = brassF[k];
                    raw += (fastSaw(f * t) + fastSaw((f * 1.005f) * t)) * 0.11f;
                }
                lpBrass += (raw - lpBrass) * (0.09f + 0.18f * envAR(t, 0.10f, 1.22f, 1.2f));
                float chord = lpBrass * envAR(t, 0.06f, 1.24f, 1.3f) * 0.62f;
                buf[i] = softClip(buf[i] * 0.86f + chord);
            }
            normalizePeak(buf, 0.96f);
            return buf;
        }

        case SoundId::AnnounceDefeat: {
            // Ominous descending 2-syllable announcer "DE-FEAT..." + low synth drone (~1.10s)
            VocoderVoiceProfile prof;
            prof.subOctave = 0.58f;
            prof.ringModHz = 38.0f;
            prof.ringModMix = 0.24f;
            prof.chorusMix = 0.32f;
            prof.reverbMix = 0.42f;
            prof.reverbDelayMs = 80.0f;
            prof.drive = 1.85f;

            std::vector<VocoderSyllable> syls = {
                {0.04f, 0.26f, 118.0f,  98.0f, 340.0f, 310.0f, 2140.0f, 2020.0f, 2720.0f, 0.025f, 1450.0f, 0.000f, 2400.0f, 0.98f},
                {0.33f, 0.48f,  96.0f,  64.0f, 310.0f, 285.0f, 2220.0f, 2000.0f, 2680.0f, 0.056f, 2900.0f, 0.042f, 3550.0f, 1.15f}
            };
            auto buf = synthVocoderPhrase(1.10f, syls, prof, rng);

            // Ominous dark low synth drone (D1 + D2 + Ab2 tritone clash)
            float lpDrone = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float raw = std::sin(TWO_PI * 36.71f * t) * 0.65f +
                            fastSaw(73.42f * t) * 0.38f +
                            fastSaw(103.83f * t) * 0.30f;
                lpDrone += (raw - lpDrone) * 0.07f;
                float drone = lpDrone * envAR(t, 0.08f, 1.09f, 1.35f) * 0.72f;
                buf[i] = softClip(buf[i] * 0.86f + drone);
            }
            normalizePeak(buf, 0.94f);
            return buf;
        }

        // ====================================================================
        // 5 Distinct CPU Personality Voice Barks
        // ====================================================================

        case SoundId::BotVoiceVex: {
            // VEX-99 (Tactician): deep raspy cyber-baritone (~105Hz carrier, gritty ring-mod)
            VocoderVoiceProfile prof;
            prof.q1 = 5.2f;
            prof.q2 = 6.8f;
            prof.subOctave = 0.42f;
            prof.ringModHz = 47.0f;
            prof.ringModMix = 0.44f;
            prof.pulseWidth = 0.28f;
            prof.noiseBreath = 0.14f;
            prof.chorusMix = 0.28f;
            prof.chorusDelayMs = 9.5f;
            prof.reverbMix = 0.18f;
            prof.reverbDelayMs = 46.0f;
            prof.drive = 1.95f;
            prof.quantLevels = 768.0f;

            // Calculated 2-syllable tactical bark ("TAR-GET" / "LOCK-ON")
            std::vector<VocoderSyllable> syls = {
                {0.035f, 0.16f, 108.0f, 102.0f, 700.0f, 620.0f, 1180.0f, 1120.0f, 2450.0f, 0.024f, 2500.0f, 0.018f, 2200.0f, 1.00f},
                {0.215f, 0.20f, 112.0f,  92.0f, 560.0f, 480.0f, 1480.0f, 1280.0f, 2500.0f, 0.020f, 1750.0f, 0.028f, 3100.0f, 1.08f}
            };
            auto buf = synthVocoderPhrase(0.46f, syls, prof, rng);

            // Crisp tactical radio squelch pip at start
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                if (t < 0.038f) {
                    float squelch = std::sin(TWO_PI * 1440.0f * t) * envAR(t, 0.002f, 0.035f, 1.8f) * 0.36f;
                    buf[i] = softClip(buf[i] + squelch);
                }
            }
            normalizePeak(buf, 0.90f);
            return buf;
        }

        case SoundId::BotVoiceKraken: {
            // KRAKEN-02 (Berserker): aggressive snarling distorted bass growl (~85Hz, heavy clip)
            VocoderVoiceProfile prof;
            prof.q1 = 4.2f;
            prof.q2 = 5.5f;
            prof.subOctave = 0.62f;
            prof.ringModHz = 33.0f;
            prof.ringModMix = 0.34f;
            prof.pulseWidth = 0.22f;
            prof.noiseBreath = 0.26f;
            prof.chorusMix = 0.24f;
            prof.chorusDelayMs = 14.0f;
            prof.reverbMix = 0.22f;
            prof.reverbDelayMs = 54.0f;
            prof.drive = 2.95f;
            prof.quantLevels = 512.0f;

            // Aggressive snarling double-bark growl
            std::vector<VocoderSyllable> syls = {
                {0.015f, 0.16f, 92.0f, 76.0f, 640.0f, 520.0f, 1080.0f,  920.0f, 2250.0f, 0.030f, 1650.0f, 0.000f, 2000.0f, 1.12f},
                {0.195f, 0.24f, 88.0f, 66.0f, 680.0f, 440.0f, 1040.0f,  840.0f, 2180.0f, 0.025f, 1400.0f, 0.035f, 2400.0f, 1.25f}
            };
            auto buf = synthVocoderPhrase(0.48f, syls, prof, rng);
            normalizePeak(buf, 0.94f);
            return buf;
        }

        case SoundId::BotVoiceNyx: {
            // NYX-77 (Sniper): cold, crisp high-pitched icy vocoder (~245Hz, clean metallic shimmer)
            VocoderVoiceProfile prof;
            prof.q1 = 8.0f;
            prof.q2 = 10.5f;
            prof.q3 = 12.0f;
            prof.subOctave = 0.12f;
            prof.ringModHz = 112.0f;
            prof.ringModMix = 0.16f;
            prof.pulseWidth = 0.42f;
            prof.noiseBreath = 0.06f;
            prof.chorusMix = 0.42f;
            prof.chorusDelayMs = 8.2f;
            prof.reverbMix = 0.30f;
            prof.reverbDelayMs = 68.0f;
            prof.drive = 1.32f;
            prof.quantLevels = 2048.0f;

            // Cool, detached 2-syllable icy vocalization
            std::vector<VocoderSyllable> syls = {
                {0.02f, 0.16f, 248.0f, 242.0f, 360.0f, 330.0f, 2240.0f, 2320.0f, 3050.0f, 0.032f, 4200.0f, 0.000f, 3800.0f, 0.96f},
                {0.20f, 0.19f, 256.0f, 224.0f, 420.0f, 340.0f, 2120.0f, 2380.0f, 3150.0f, 0.022f, 3600.0f, 0.030f, 4500.0f, 1.05f}
            };
            auto buf = synthVocoderPhrase(0.44f, syls, prof, rng);

            // Icy crystalline harmonic shimmer
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float ice = std::sin(TWO_PI * 2960.0f * t) * envAR(t, 0.015f, 0.38f, 2.2f) * 0.14f;
                buf[i] = softClip(buf[i] * 0.94f + ice);
            }
            normalizePeak(buf, 0.88f);
            return buf;
        }

        case SoundId::BotVoiceVolt: {
            // VOLT-04 (Speed Demon): fast energetic staccato high-tech chirp-voice (~195Hz, quick double-burst)
            VocoderVoiceProfile prof;
            prof.q1 = 6.5f;
            prof.q2 = 8.2f;
            prof.subOctave = 0.18f;
            prof.ringModHz = 95.0f;
            prof.ringModMix = 0.24f;
            prof.pulseWidth = 0.36f;
            prof.noiseBreath = 0.09f;
            prof.chorusMix = 0.34f;
            prof.chorusDelayMs = 6.8f;
            prof.reverbMix = 0.16f;
            prof.reverbDelayMs = 40.0f;
            prof.drive = 1.55f;
            prof.quantLevels = 1536.0f;

            // Rapid staccato high-energy double-burst chirp-voice
            std::vector<VocoderSyllable> syls = {
                {0.010f, 0.095f, 185.0f, 232.0f, 520.0f, 420.0f, 1850.0f, 2240.0f, 2900.0f, 0.016f, 3500.0f, 0.000f, 3400.0f, 1.00f},
                {0.120f, 0.090f, 198.0f, 248.0f, 600.0f, 460.0f, 1720.0f, 2180.0f, 2950.0f, 0.014f, 3200.0f, 0.000f, 3400.0f, 1.05f},
                {0.225f, 0.115f, 212.0f, 276.0f, 460.0f, 350.0f, 2050.0f, 2450.0f, 3100.0f, 0.018f, 3800.0f, 0.016f, 4200.0f, 1.12f}
            };
            auto buf = synthVocoderPhrase(0.36f, syls, prof, rng);

            // Zippy electric spark FM chirp accent
            float zPh = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float fZ = 980.0f + 1650.0f * clampf(t / 0.34f, 0.0f, 1.0f);
                zPh += fZ * INV_SR;
                float spark = std::sin(zPh * TWO_PI) * envAR(t, 0.005f, 0.34f, 1.8f) * 0.14f;
                buf[i] = softClip(buf[i] * 0.94f + spark);
            }
            normalizePeak(buf, 0.90f);
            return buf;
        }

        case SoundId::BotVoiceTitan: {
            // TITAN-X (Juggernaut): colossal booming sub-bass mech voice (~68Hz, heavy sub-octave + cave echo)
            VocoderVoiceProfile prof;
            prof.q1 = 4.6f;
            prof.q2 = 6.0f;
            prof.q3 = 7.5f;
            prof.subOctave = 0.78f;
            prof.ringModHz = 28.0f;
            prof.ringModMix = 0.28f;
            prof.pulseWidth = 0.26f;
            prof.noiseBreath = 0.12f;
            prof.chorusMix = 0.36f;
            prof.chorusDelayMs = 15.5f;
            prof.reverbMix = 0.46f;
            prof.reverbDelayMs = 76.0f;
            prof.drive = 2.05f;
            prof.quantLevels = 768.0f;

            // Colossal slow heavy 2-syllable mech bellow
            std::vector<VocoderSyllable> syls = {
                {0.02f, 0.22f, 72.0f, 64.0f, 520.0f, 460.0f, 1020.0f,  920.0f, 2150.0f, 0.028f, 1400.0f, 0.000f, 1800.0f, 1.05f},
                {0.27f, 0.29f, 68.0f, 52.0f, 580.0f, 420.0f,  980.0f,  820.0f, 2050.0f, 0.024f, 1150.0f, 0.032f, 1650.0f, 1.22f}
            };
            auto buf = synthVocoderPhrase(0.62f, syls, prof, rng);

            // Deep 34Hz mech chassis sub-rumble
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float rumble = std::sin(TWO_PI * 34.0f * t) * envAR(t, 0.02f, 0.58f, 1.5f) * 0.36f;
                buf[i] = softClip(buf[i] * 0.90f + rumble);
            }
            normalizePeak(buf, 0.95f);
            return buf;
        }

        case SoundId::PlayerTaunt: {
            // Cocky cyber-gladiator 2-syllable battle taunt ("COME ON!" / "TOO SLOW!") (~0.56s)
            VocoderVoiceProfile prof;
            prof.q1 = 5.6f;
            prof.q2 = 7.4f;
            prof.subOctave = 0.34f;
            prof.ringModHz = 60.0f;
            prof.ringModMix = 0.18f;
            prof.pulseWidth = 0.32f;
            prof.noiseBreath = 0.10f;
            prof.chorusMix = 0.32f;
            prof.chorusDelayMs = 8.8f;
            prof.reverbMix = 0.24f;
            prof.reverbDelayMs = 52.0f;
            prof.drive = 1.75f;
            prof.quantLevels = 1024.0f;

            std::vector<VocoderSyllable> syls = {
                {0.02f, 0.18f, 136.0f, 152.0f, 640.0f, 560.0f, 1220.0f, 1140.0f, 2520.0f, 0.030f, 2550.0f, 0.000f, 2400.0f, 1.02f},
                {0.23f, 0.24f, 162.0f, 118.0f, 720.0f, 600.0f, 1120.0f, 1020.0f, 2580.0f, 0.020f, 1600.0f, 0.026f, 2300.0f, 1.18f}
            };
            auto buf = synthVocoderPhrase(0.56f, syls, prof, rng);
            normalizePeak(buf, 0.92f);
            return buf;
        }

        case SoundId::MenuClick: {
            auto buf = makeBuf(0.06f);
            float ph = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float f = 620.0f + 680.0f * std::exp(-t * 75.0f);
                ph += f * INV_SR;
                float s = (std::sin(ph * TWO_PI) * 0.65f + fastTri(ph) * 0.35f) *
                          envAR(t, 0.001f, 0.055f, 2.2f);
                buf[i] = softClip(s * 1.1f);
            }
            normalizePeak(buf, 0.76f);
            return buf;
        }

        case SoundId::WeaponSwitch: {
            auto buf = makeBuf(0.14f);
            float hpPrev = 0.0f, hpOut = 0.0f;
            for (size_t i = 0; i < buf.size(); ++i) {
                float t = static_cast<float>(i) * INV_SR;
                float n = rng.nextSigned();
                hpOut = 0.80f * (hpOut + n - hpPrev);
                hpPrev = n;
                float slide = hpOut * envAR(t, 0.002f, 0.075f, 1.8f) * 0.55f;
                float tick = 0.0f;
                if (t >= 0.055f) {
                    float t2 = t - 0.055f;
                    tick = (std::sin(TWO_PI * 1650.0f * t2) * 0.5f + hpOut * 0.6f) *
                           envAR(t2, 0.0015f, 0.075f, 2.4f);
                }
                buf[i] = retroCrunch(slide + tick, 1.25f, 2048.0f);
            }
            normalizePeak(buf, 0.78f);
            return buf;
        }

        case SoundId::COUNT:
        default:
            return makeBuf(0.05f);
    }
}

// ============================================================================
// Active Voice & Procedural 136 BPM Industrial Quake Synth Music State
// ============================================================================

struct Voice {
    bool active = false;
    SoundId id = SoundId::MenuClick;
    double pos = 0.0;
    float pitch = 1.0f;
    float gainL = 1.0f;
    float gainR = 1.0f;
    uint64_t age = 0;
};

struct SongDef {
    const char* name;
    float bpm;
    int bass[64];
    int lead[64];
    uint8_t kick[16];
    uint8_t snare[16];
    uint8_t hat[16];
    int stabSteps[5];
    int stabs[5][3];
};

const SongDef SONGS[] = {
    {"RIFT INDUSTRIAL", 136.0f,
     {26,0,26,26,29,0,26,0,27,0,26,26,31,0,29,27,26,0,26,26,33,0,31,0,29,0,27,26,24,0,27,0,26,0,26,26,29,0,26,0,34,0,33,31,29,0,27,26,31,0,29,0,27,0,26,26,33,31,29,27,26,0,24,27},
     {62,69,74,69,65,69,74,69,63,69,75,69,67,74,65,63,62,69,74,77,74,69,67,69,65,69,63,62,60,63,67,63,62,74,69,74,65,74,69,74,70,74,69,67,65,69,63,62,67,74,65,74,63,74,62,74,69,70,74,75,74,72,69,63},
     {1,0,0,1,0,0,1,0,1,0,1,0,0,0,1,0}, {0,0,0,0,1,0,0,0,0,0,0,0,1,0,0,1}, {2,1,2,1,2,1,3,1,2,1,2,1,2,1,3,1},
     {0,16,32,42,56}, {{50,57,65},{50,57,63},{50,57,65},{46,53,62},{51,57,62}}},
    {"NEON DRIVE", 118.0f,
     {33,0,45,0,33,0,45,0,33,0,45,0,33,0,45,0,29,0,41,0,29,0,41,0,29,0,41,0,29,0,41,0,36,0,48,0,36,0,48,0,36,0,48,0,36,0,48,0,31,0,43,0,31,0,43,0,31,0,43,0,31,0,43,0},
     {69,72,76,72,69,72,76,72,69,72,76,72,69,72,76,72,65,69,72,69,65,69,72,69,65,69,72,69,65,69,72,69,67,72,76,72,67,72,76,72,67,72,76,72,67,72,76,72,67,71,74,71,67,71,74,71,67,71,74,71,67,71,74,71},
     {1,0,0,0,1,0,0,0,1,0,0,0,1,0,0,0}, {0,0,0,0,1,0,0,0,0,0,0,0,1,0,0,0}, {0,0,2,0,0,0,2,0,0,0,2,0,0,0,2,0},
     {0,16,32,48,60}, {{57,60,64},{53,57,60},{48,55,64},{55,59,62},{55,59,62}}},
    {"CRYO PULSE", 128.0f,
     {28,0,0,28,0,0,40,0,28,0,0,28,0,40,0,28,24,0,0,24,0,0,36,0,24,0,0,24,0,36,0,24,26,0,0,26,0,0,38,0,26,0,0,26,0,38,0,26,23,0,0,23,0,0,35,0,23,0,0,23,0,35,0,23},
     {64,67,71,76,76,71,67,64,64,67,71,76,76,71,67,64,60,64,67,72,72,67,64,60,60,64,67,72,72,67,64,60,62,66,69,74,74,69,66,62,62,66,69,74,74,69,66,62,59,62,66,71,71,66,62,59,59,62,66,71,71,66,62,59},
     {1,0,0,0,0,0,1,0,1,0,0,0,0,0,0,0}, {0,0,0,0,1,0,0,0,0,0,0,0,1,0,0,0}, {1,1,2,1,1,1,2,1,1,1,2,1,1,1,2,1},
     {0,16,32,48,56}, {{52,55,59},{48,52,55},{50,54,57},{47,50,54},{47,50,54}}},
    {"TEMPLE DOOM", 96.0f,
     {25,0,25,0,26,0,25,0,29,0,28,26,25,0,0,0,25,0,25,0,26,0,29,0,30,0,29,28,26,0,25,0,25,0,25,0,26,0,25,0,32,0,30,29,28,0,26,0,33,0,32,0,30,0,29,0,28,26,25,0,25,0,0,0},
     {61,0,62,0,65,0,66,0,68,0,66,65,62,0,61,0,61,0,62,0,65,0,68,0,69,0,68,66,65,0,62,0,73,0,71,0,69,0,68,0,66,0,65,62,61,0,62,0,65,66,68,69,71,69,68,66,65,62,61,0,61,0,0,0},
     {1,0,0,0,0,0,0,1,1,0,0,0,0,0,0,0}, {0,0,0,0,0,0,0,0,1,0,0,0,0,0,0,0}, {2,0,1,0,2,0,1,0,2,0,1,0,2,0,1,0},
     {0,16,32,48,60}, {{49,56,61},{50,56,62},{49,56,61},{53,57,61},{49,53,56}}},
    {"RIFT RUNNER", 172.0f,
     {30,0,0,0,0,0,30,0,0,0,33,0,0,0,0,0,26,0,0,0,0,0,26,0,0,0,29,0,0,0,0,0,33,0,0,0,0,0,33,0,0,0,29,0,0,0,0,0,28,0,0,0,0,0,28,0,0,0,31,0,0,0,0,0},
     {66,69,73,78,66,69,73,78,66,69,73,78,66,69,73,78,62,66,69,74,62,66,69,74,62,66,69,74,62,66,69,74,61,64,69,73,61,64,69,73,61,64,69,73,61,64,69,73,64,68,71,76,64,68,71,76,64,68,71,76,64,68,71,76},
     {1,0,0,0,0,0,0,0,0,0,1,0,0,0,0,0}, {0,0,0,0,1,0,0,0,0,0,0,0,1,0,0,0}, {2,0,1,0,2,0,1,0,2,0,1,0,2,0,1,0},
     {0,16,32,48,62}, {{54,57,61},{50,54,57},{57,61,64},{52,56,59},{52,56,59}}},
};
constexpr int SONG_COUNT = static_cast<int>(sizeof(SONGS) / sizeof(SONGS[0]));

struct MusicSynth {
    int song = 0;
    int pendingSong = 0;
    float stepsPerSec() const { return (SONGS[song].bpm / 60.0f) * 4.0f; } // 16th-note grid

    double stepAccum = 0.0;
    int step = 0;
    bool subTickFired = false;

    // Bass synth (distorted dual-saw + sub square)
    float bassPhase1 = 0.0f;
    float bassPhase2 = 0.0f;
    float bassSubPhase = 0.0f;
    float bassFreq = 36.71f; // D1
    float bassEnv = 0.0f;
    float bassFilterEnv = 0.0f;
    float bassLp1 = 0.0f;
    float bassLp2 = 0.0f;

    // Drum voices
    float kickPhase = 0.0f;
    float kickEnv = 0.0f;
    float kickPitchEnv = 0.0f;

    float snareTonePhase = 0.0f;
    float snareEnv = 0.0f;
    float snareHpPrev = 0.0f;
    float snareHpOut = 0.0f;

    float hatEnv = 0.0f;
    float hatDecay = 0.0007f;
    float hatHpPrev = 0.0f;
    float hatHpOut = 0.0f;

    // Dark industrial synth stab (3-voice minor/Phrygian power chord)
    float stabPh[3] = {0.0f, 0.0f, 0.0f};
    float stabFreq[3] = {146.83f, 220.0f, 311.13f}; // D3, A3, Eb4
    float stabEnv = 0.0f;
    float stabLpL = 0.0f;
    float stabLpR = 0.0f;

    // Overdrive Momentum PS2 Industrial Lead Synth (D Phrygian arpeggiated melody)
    float leadPhase1 = 0.0f;
    float leadPhase2 = 0.0f;
    float leadSubPhase = 0.0f;
    float leadFreq = 293.66f; // D4
    float leadTargetFreq = 293.66f;
    float leadEnv = 0.0f;
    float leadFilterEnv = 0.0f;
    float leadLp1 = 0.0f;
    float leadLp2 = 0.0f;
    float leadPan = 0.0f;

    uint32_t noiseState = 0xDEADBEEFu;

    inline float nextNoise() {
        uint32_t x = noiseState;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        noiseState = x;
        return (static_cast<float>(x & 0x00FFFFFFu) / 8388608.0f) - 1.0f;
    }

    void triggerStep(int s, float intensity) {
        // Switch songs only on a bar-loop boundary so changes stay on-beat
        if (s == 0 && pendingSong != song) song = pendingSong;
        const SongDef& sd = SONGS[song];
        const int* BASS_RIFF = sd.bass;
        const int* LEAD_ARP = sd.lead;
        const uint8_t* KICK_PAT = sd.kick;
        const uint8_t* SNARE_PAT = sd.snare;
        const uint8_t* HAT_PAT = sd.hat;

        float overdrive = clampf((intensity - 0.35f) / 0.65f, 0.0f, 1.0f);

        int note = BASS_RIFF[s & 63];
        if (note > 0) {
            bassFreq = midiToHz(note);
            bassEnv = 1.0f;
            bassFilterEnv = 1.0f;
        }

        // Always track lead arpeggiator phase so fading overdrive in is seamlessly on-beat
        int leadNote = LEAD_ARP[s & 63];
        if (leadNote > 0) {
            leadTargetFreq = midiToHz(leadNote);
            leadEnv = (s & 3) == 0 ? 1.0f : 0.84f;
            leadFilterEnv = (s & 3) == 0 ? 1.0f : 0.78f;
            leadPan = ((s & 1) == 0) ? -0.34f : 0.34f;
        }

        int subStep = s & 15;
        int bar = (s >> 4) & 3;

        if (KICK_PAT[subStep] || (bar == 3 && subStep == 14) ||
            (overdrive > 0.45f && subStep == 11)) {
            kickEnv = 1.0f;
            kickPitchEnv = 1.0f;
            kickPhase = 0.0f;
        }

        if (SNARE_PAT[subStep] && !(subStep == 15 && bar != 3)) {
            snareEnv = (subStep == 15) ? 0.65f : 1.0f;
            snareTonePhase = 0.0f;
        } else if (bar == 3 && subStep == 14) {
            snareEnv = 0.55f;
        }

        uint8_t h = HAT_PAT[subStep];
        if (h > 0) {
            float baseHat = (h == 1) ? 0.36f : (h == 2 ? 0.72f : 0.90f);
            // Energetic boosted 16th hi-hats during Overdrive Momentum
            hatEnv = std::min(1.08f, baseHat + overdrive * (h == 1 ? 0.44f : 0.20f));
            hatDecay = (h == 3) ? (0.00022f - overdrive * 0.00004f) : (0.00095f - overdrive * 0.00018f);
        }

        // Moody synth stabs on key bar accents
        for (int k = 0; k < 5; ++k) {
            if (s == sd.stabSteps[k]) {
                stabFreq[0] = midiToHz(sd.stabs[k][0]);
                stabFreq[1] = midiToHz(sd.stabs[k][1]);
                stabFreq[2] = midiToHz(sd.stabs[k][2]);
                stabEnv = 1.0f;
                break;
            }
        }
    }

    void renderSample(float warp, float intensity, float& outL, float& outR) {
        float inten = clampf(intensity, 0.0f, 1.0f);
        float overdrive = clampf((inten - 0.35f) / 0.65f, 0.0f, 1.0f);

        // Step sequencer advances proportional to time-warp
        stepAccum += static_cast<double>(stepsPerSec() * warp) * static_cast<double>(INV_SR);

        // Double-time energetic hi-hat off-tick when Overdrive Momentum is active
        if (!subTickFired && stepAccum >= 0.5) {
            subTickFired = true;
            if (overdrive > 0.01f) {
                float doubleHat = 0.54f * overdrive;
                if (doubleHat > hatEnv) {
                    hatEnv = doubleHat;
                    hatDecay = 0.00145f;
                }
            }
        }

        while (stepAccum >= 1.0) {
            stepAccum -= 1.0;
            subTickFired = false;
            triggerStep(step, inten);
            step = (step + 1) & 63;
        }

        float n = nextNoise();

        // 1. Driving Distorted Sawtooth Bassline (D Phrygian) + overdrive bass punch
        float bSample = 0.0f;
        if (bassEnv > 1e-4f) {
            float bf = bassFreq * warp;
            bassPhase1 += bf * INV_SR;
            bassPhase2 += (bf * 1.008f) * INV_SR;
            bassSubPhase += (bf * 0.5f) * INV_SR;
            if (bassPhase1 >= 1.0f) bassPhase1 -= 1.0f;
            if (bassPhase2 >= 1.0f) bassPhase2 -= 1.0f;
            if (bassSubPhase >= 1.0f) bassSubPhase -= 1.0f;

            float raw = fastSaw(bassPhase1) * 0.45f +
                        fastSaw(bassPhase2) * 0.45f +
                        fastSquare(bassSubPhase) * (0.35f + 0.12f * inten);

            // Resonant-style 2-stage lowpass sweep + intensity-driven industrial overdrive
            float cut = clampf((0.055f + 0.10f * inten + (0.32f + 0.08f * inten) * bassFilterEnv) *
                               (0.45f + 0.55f * warp), 0.02f, 0.78f);
            bassLp1 += (raw - bassLp1) * cut;
            bassLp2 += (bassLp1 - bassLp2) * cut;
            float bassDrive = 2.8f + 1.55f * inten;
            bSample = std::tanh(bassLp2 * bassDrive) * bassEnv * (0.42f + 0.08f * inten);

            bassEnv *= (1.0f - 0.00018f * warp);
            bassFilterEnv *= (1.0f - 0.00048f * warp);
        }

        // 2. Punchy Synthesized Kick
        float kSample = 0.0f;
        if (kickEnv > 1e-4f) {
            float kf = (42.0f + 128.0f * kickPitchEnv) * warp;
            kickPhase += kf * INV_SR;
            if (kickPhase >= 1.0f) kickPhase -= 1.0f;
            float click = n * kickPitchEnv * kickPitchEnv * (0.35f + 0.12f * inten);
            kSample = std::tanh((std::sin(kickPhase * TWO_PI) * 1.25f + click) * kickEnv * (1.4f + 0.25f * inten)) *
                      (0.52f + 0.06f * inten);
            kickEnv *= (1.0f - 0.00032f * warp);
            kickPitchEnv *= (1.0f - 0.0016f * warp);
        }

        // 3. Industrial Snare
        float sSample = 0.0f;
        if (snareEnv > 1e-4f) {
            snareTonePhase += (195.0f * warp) * INV_SR;
            if (snareTonePhase >= 1.0f) snareTonePhase -= 1.0f;
            snareHpOut = 0.74f * (snareHpOut + n - snareHpPrev);
            snareHpPrev = n;
            float body = std::sin(snareTonePhase * TWO_PI) * snareEnv * snareEnv * 0.55f;
            float wires = snareHpOut * snareEnv * 0.85f;
            sSample = std::tanh((body + wires) * (1.45f + 0.25f * inten)) * 0.36f;
            snareEnv *= (1.0f - 0.00046f * warp);
        }

        // 4. Crisp 16th / Double-Time Hi-Hat
        float hSample = 0.0f;
        if (hatEnv > 1e-4f) {
            hatHpOut = 0.88f * (hatHpOut + n - hatHpPrev);
            hatHpPrev = n;
            hSample = hatHpOut * hatEnv * (0.22f + 0.07f * overdrive);
            hatEnv *= (1.0f - hatDecay * warp);
        }

        // 5. Moody Dark Stereo Synth Stabs
        float stL = 0.0f, stR = 0.0f;
        if (stabEnv > 1e-4f) {
            float mixL = 0.0f, mixR = 0.0f;
            for (int k = 0; k < 3; ++k) {
                float sf = stabFreq[k] * warp;
                stabPh[k] += sf * INV_SR;
                if (stabPh[k] >= 1.0f) stabPh[k] -= 1.0f;
                float oscA = fastSaw(stabPh[k]);
                float oscB = fastSaw(stabPh[k] + 0.017f * static_cast<float>(k + 1));
                mixL += (k == 1 ? oscB : oscA) * 0.33f;
                mixR += (k == 1 ? oscA : oscB) * 0.33f;
            }
            float cut = clampf((0.04f + 0.22f * stabEnv) * (0.4f + 0.6f * warp), 0.015f, 0.55f);
            stabLpL += (mixL - stabLpL) * cut;
            stabLpR += (mixR - stabLpR) * cut;
            stL = std::tanh(stabLpL * 1.9f) * stabEnv * 0.24f;
            stR = std::tanh(stabLpR * 1.9f) * stabEnv * 0.24f;
            stabEnv *= (1.0f - 0.000075f * warp);
        }

        // 6. Overdrive Momentum Distorted PS2 Industrial Lead Synth Riff (layers in when intensity > 0.35)
        float ldL = 0.0f, ldR = 0.0f;
        if (overdrive > 1e-4f && leadEnv > 1e-4f) {
            // Snappy acid-industrial portamento glide
            leadFreq += (leadTargetFreq - leadFreq) * 0.045f;
            float lf = leadFreq * warp;
            leadPhase1 += lf * INV_SR;
            leadPhase2 += (lf * 1.007f) * INV_SR;
            leadSubPhase += (lf * 0.5f) * INV_SR;
            if (leadPhase1 >= 1.0f) leadPhase1 -= 1.0f;
            if (leadPhase2 >= 1.0f) leadPhase2 -= 1.0f;
            if (leadSubPhase >= 1.0f) leadSubPhase -= 1.0f;

            float pulse = (leadPhase1 < 0.28f) ? 1.0f : -1.0f;
            float leadRaw = fastSaw(leadPhase1) * 0.44f +
                            fastSaw(leadPhase2) * 0.36f +
                            pulse * 0.32f +
                            fastSquare(leadSubPhase) * 0.22f;

            float lCut = clampf((0.09f + 0.42f * leadFilterEnv) * (0.45f + 0.55f * warp), 0.03f, 0.78f);
            leadLp1 += (leadRaw - leadLp1) * lCut;
            leadLp2 += (leadLp1 - leadLp2) * lCut;

            // Aggressive PS2 industrial distortion + subtle 11-bit grit
            float leadDist = std::tanh(leadLp2 * (2.6f + 1.8f * overdrive));
            float leadOut = leadDist * leadEnv * overdrive * 0.30f;

            ldL = leadOut * (1.0f - leadPan * 0.45f);
            ldR = leadOut * (1.0f + leadPan * 0.45f);

            leadEnv *= (1.0f - 0.00038f * warp);
            leadFilterEnv *= (1.0f - 0.00085f * warp);
        }

        // Clean, non-fatiguing music mix (~0.18..0.21) with electric overdrive presence
        float musicGain = 0.18f + 0.032f * overdrive;
        float monoCore = bSample + kSample + sSample;
        outL = (monoCore + hSample * 0.88f + stL + ldL) * musicGain;
        outR = (monoCore + hSample * 1.12f + stR + ldR) * musicGain;
    }
};

} // namespace

// ============================================================================
// AudioEngine::Impl & Public API
// ============================================================================

struct AudioEngine::Impl {
    SDL_AudioDeviceID deviceId = 0;
    std::array<std::vector<float>, SOUND_COUNT> sounds;
    std::array<Voice, MAX_VOICES> voices;
    uint64_t nextVoiceAge = 1;

    MusicSynth music;
    bool musicEnabled = true;
    bool announcerEnabled = true;
    float sfxVolume = 0.8f;
    float musicVolume = 0.6f;
    float targetTimeWarp = 1.0f;
    float currentTimeWarp = 1.0f;
    float targetMusicIntensity = 0.0f;
    float currentMusicIntensity = 0.0f;

    void spawnVoice(const SoundRequest& req) {
        int idx = static_cast<int>(req.id);
        if (idx < 0 || idx >= SOUND_COUNT) return;
        if (!announcerEnabled && isAnnouncerSound(req.id)) return;
        if (sounds[static_cast<size_t>(idx)].empty()) return;

        // Find free slot or steal oldest active voice
        int slot = -1;
        uint64_t oldestAge = UINT64_MAX;
        int oldestSlot = 0;
        for (int i = 0; i < MAX_VOICES; ++i) {
            if (!voices[static_cast<size_t>(i)].active) {
                slot = i;
                break;
            }
            if (voices[static_cast<size_t>(i)].age < oldestAge) {
                oldestAge = voices[static_cast<size_t>(i)].age;
                oldestSlot = i;
            }
        }
        if (slot < 0) slot = oldestSlot;

        float baseScale = 0.58f;
        if (isAnnouncerSound(req.id)) {
            baseScale = 0.78f;
        } else if (isVoiceSound(req.id)) {
            baseScale = 0.68f;
        }
        float vol = clampf(req.volume, 0.0f, 2.0f) * baseScale * (sfxVolume / 0.8f);
        float pan = clampf(req.pan, -1.0f, 1.0f);
        float angle = (pan + 1.0f) * 0.25f * PI; // equal-power pan law
        float gL = std::cos(angle) * vol;
        float gR = std::sin(angle) * vol;

        Voice& v = voices[static_cast<size_t>(slot)];
        v.active = true;
        v.id = req.id;
        v.pos = 0.0;
        v.pitch = clampf(req.pitch, 0.25f, 3.0f);
        v.gainL = gL;
        v.gainR = gR;
        v.age = nextVoiceAge++;
    }

    static void audioCallback(void* userdata, Uint8* stream, int len) {
        auto* self = static_cast<Impl*>(userdata);
        if (!self || !stream || len <= 0) return;

        auto* out = reinterpret_cast<float*>(stream);
        int frames = len / static_cast<int>(sizeof(float) * 2);

        for (int f = 0; f < frames; ++f) {
            // Smooth tape-style slew for Chrono-Overdrive time warp & Overdrive music intensity
            self->currentTimeWarp += (self->targetTimeWarp - self->currentTimeWarp) * 0.0012f;
            float warp = clampf(self->currentTimeWarp, 0.25f, 2.0f);

            self->currentMusicIntensity += (self->targetMusicIntensity - self->currentMusicIntensity) * 0.00035f;
            float intensity = clampf(self->currentMusicIntensity, 0.0f, 1.0f);

            float sumL = 0.0f;
            float sumR = 0.0f;

            if (self->musicEnabled && self->musicVolume > 0.001f) {
                float mL = 0.0f, mR = 0.0f;
                self->music.renderSample(warp, intensity, mL, mR);
                float mv = self->musicVolume / 0.6f;
                sumL += mL * mv;
                sumR += mR * mv;
            }

            for (int i = 0; i < MAX_VOICES; ++i) {
                Voice& v = self->voices[static_cast<size_t>(i)];
                if (!v.active) continue;

                int vidx = static_cast<int>(v.id);
                if (vidx < 0 || vidx >= SOUND_COUNT) {
                    v.active = false;
                    continue;
                }
                const auto& buf = self->sounds[static_cast<size_t>(vidx)];
                size_t lenSamples = buf.size();
                size_t i0 = static_cast<size_t>(v.pos);
                if (i0 >= lenSamples) {
                    v.active = false;
                    continue;
                }

                float frac = static_cast<float>(v.pos - static_cast<double>(i0));
                float s0 = buf[i0];
                float s1 = (i0 + 1 < lenSamples) ? buf[i0 + 1] : 0.0f;
                float sample = s0 + (s1 - s0) * frac;

                sumL += sample * v.gainL;
                sumR += sample * v.gainR;

                v.pos += static_cast<double>(v.pitch * warp);
                if (v.pos >= static_cast<double>(lenSamples)) {
                    v.active = false;
                }
            }

            // Gentle master soft-limiter prevents harsh digital clipping during chaotic fights
            out[f * 2 + 0] = std::tanh(sumL * 0.95f);
            out[f * 2 + 1] = std::tanh(sumR * 0.95f);
        }
    }
};

AudioEngine::~AudioEngine() {
    shutdown();
}

bool AudioEngine::init() {
    if (impl_) {
        shutdown();
    }

    impl_ = new Impl();

    // Load real spoken English PS2 voice WAVs from assets/voices/*.wav (falling back to formant synth if missing)
    // and pre-synthesize all procedural retro SFX waveforms
    for (int i = 0; i < SOUND_COUNT; ++i) {
        SoundId sid = static_cast<SoundId>(i);
        const char* wavName = voiceWavFilename(sid);
        std::vector<float> wavSamples;
        if (wavName && loadVoiceWav(wavName, wavSamples)) {
            impl_->sounds[static_cast<size_t>(i)] = std::move(wavSamples);
        } else {
            impl_->sounds[static_cast<size_t>(i)] = synthSound(sid);
        }
    }

    // Initialize SDL audio subsystem safely
    if ((SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO) == 0) {
        if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
            std::fprintf(stderr, "[AudioEngine] Warning: SDL_InitSubSystem(AUDIO) failed (%s); running silent.\n",
                         SDL_GetError());
            return true;
        }
    }

    SDL_AudioSpec want{};
    SDL_AudioSpec have{};
    want.freq = SAMPLE_RATE;
    want.format = AUDIO_F32SYS;
    want.channels = 2;
    want.samples = 1024;
    want.callback = &Impl::audioCallback;
    want.userdata = impl_;

    impl_->deviceId = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
    if (impl_->deviceId == 0) {
        std::fprintf(stderr, "[AudioEngine] Warning: SDL_OpenAudioDevice failed (%s); running silent.\n",
                     SDL_GetError());
        return true;
    }

    SDL_PauseAudioDevice(impl_->deviceId, 0);
    return true;
}

void AudioEngine::shutdown() {
    if (!impl_) return;
    if (impl_->deviceId != 0) {
        SDL_CloseAudioDevice(impl_->deviceId);
        impl_->deviceId = 0;
    }
    delete impl_;
    impl_ = nullptr;
}

void AudioEngine::play(const SoundRequest& req) {
    if (!impl_ || impl_->deviceId == 0) return;
    SDL_LockAudioDevice(impl_->deviceId);
    impl_->spawnVoice(req);
    SDL_UnlockAudioDevice(impl_->deviceId);
}

void AudioEngine::flushQueue(GameState& gs) {
    if (gs.soundQueue.empty()) return;
    if (!impl_ || impl_->deviceId == 0) {
        gs.soundQueue.clear();
        return;
    }
    SDL_LockAudioDevice(impl_->deviceId);
    for (const auto& req : gs.soundQueue) {
        impl_->spawnVoice(req);
    }
    SDL_UnlockAudioDevice(impl_->deviceId);
    gs.soundQueue.clear();
}

void AudioEngine::setMusicEnabled(bool enabled) {
    if (!impl_) return;
    if (impl_->deviceId != 0) {
        SDL_LockAudioDevice(impl_->deviceId);
        impl_->musicEnabled = enabled;
        SDL_UnlockAudioDevice(impl_->deviceId);
    } else {
        impl_->musicEnabled = enabled;
    }
}

void AudioEngine::setAnnouncerEnabled(bool enabled) {
    if (!impl_) return;
    if (impl_->deviceId != 0) {
        SDL_LockAudioDevice(impl_->deviceId);
        impl_->announcerEnabled = enabled;
        SDL_UnlockAudioDevice(impl_->deviceId);
    } else {
        impl_->announcerEnabled = enabled;
    }
}

void AudioEngine::setTimeWarpFactor(float factor) {
    if (!impl_) return;
    float clamped = clampf(factor, 0.25f, 2.0f);
    if (impl_->deviceId != 0) {
        SDL_LockAudioDevice(impl_->deviceId);
        impl_->targetTimeWarp = clamped;
        SDL_UnlockAudioDevice(impl_->deviceId);
    } else {
        impl_->targetTimeWarp = clamped;
    }
}

void AudioEngine::setVolumes(float sfx, float music) {
    if (!impl_) return;
    impl_->sfxVolume = clampf(sfx, 0.0f, 1.0f);
    impl_->musicVolume = clampf(music, 0.0f, 1.0f);
}

void AudioEngine::setMusicTrack(int song) {
    if (!impl_) return;
    impl_->music.pendingSong = std::clamp(song, 0, SONG_COUNT - 1);
}

int AudioEngine::songCount() { return SONG_COUNT; }

const char* AudioEngine::songName(int song) { return SONGS[std::clamp(song, 0, SONG_COUNT - 1)].name; }

void AudioEngine::setMusicIntensity(float intensity) {
    if (!impl_) return;
    float clamped = clampf(intensity, 0.0f, 1.0f);
    if (impl_->deviceId != 0) {
        SDL_LockAudioDevice(impl_->deviceId);
        impl_->targetMusicIntensity = clamped;
        SDL_UnlockAudioDevice(impl_->deviceId);
    } else {
        impl_->targetMusicIntensity = clamped;
    }
}

} // namespace rf
