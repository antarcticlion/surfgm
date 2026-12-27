// SURFGM_R1 ("表" / Surface) - Phase 3: System Effects & Master Bus DSP
// Reverb (GS/XG macros), Chorus, Variation/Insertion Multi-EFX, Master EQ & Limiter.
// 100% RT-safe after prepare(): zero heap allocations, denormal-safe.
// License: MIT
#pragma once

#include "../protocol/midi_protocol.hpp"
#include <array>
#include <cstdint>
#include <vector>

namespace surfgm {

// ============================================================================
// 1. Stereo Algorithmic Reverb (GS Reverb Macro / XG Reverb Type)
// ============================================================================
class SurfReverb {
public:
    void prepare(double sampleRate);
    void reset() noexcept;
    void applyState(const SystemEffectState& fx) noexcept;

    // Adds wet stereo reverb return into outL/outR from send buffers inL/inR
    void processAdd(const float* inL, const float* inR,
                    float* outL, float* outR,
                    uint32_t numFrames) noexcept;

private:
    static constexpr uint32_t kNumCombs = 8;
    static constexpr uint32_t kNumAllpasses = 4;

    struct CombFilter {
        std::vector<float> buf;
        uint32_t idx = 0;
        float filterStore = 0.0f;

        void resize(uint32_t len) {
            buf.assign(len > 0 ? len : 1, 0.0f);
            idx = 0;
            filterStore = 0.0f;
        }
        void clear() noexcept {
            std::fill(buf.begin(), buf.end(), 0.0f);
            idx = 0;
            filterStore = 0.0f;
        }
        inline float process(float x, float feedback, float damp1, float damp2) noexcept {
            const float out = buf[idx];
            filterStore = (out * damp2) + (filterStore * damp1);
            buf[idx] = x + (filterStore * feedback);
            if (++idx >= buf.size()) idx = 0;
            return out;
        }
    };

    struct AllpassFilter {
        std::vector<float> buf;
        uint32_t idx = 0;

        void resize(uint32_t len) {
            buf.assign(len > 0 ? len : 1, 0.0f);
            idx = 0;
        }
        void clear() noexcept {
            std::fill(buf.begin(), buf.end(), 0.0f);
            idx = 0;
        }
        inline float process(float x) noexcept {
            const float bufOut = buf[idx];
            const float out = -x + bufOut;
            buf[idx] = x + (bufOut * 0.5f);
            if (++idx >= buf.size()) idx = 0;
            return out;
        }
    };

    double sampleRate_ = 44100.0;
    ReverbMacro macro_ = ReverbMacro::Hall1;
    float feedback_    = 0.84f;
    float damp1_       = 0.25f;
    float damp2_       = 0.75f;
    float returnGain_  = 0.5f;
    uint32_t preDelaySamples_ = 441;
    bool delayMode_    = false;
    bool panDelayMode_ = false;
    float delayFeedback_ = 0.45f;
    uint32_t delaySamplesL_ = 11025;
    uint32_t delaySamplesR_ = 13230;

    std::vector<float> preDelayL_;
    std::vector<float> preDelayR_;
    uint32_t preDelayWrite_ = 0;

    std::array<CombFilter, kNumCombs> combL_{};
    std::array<CombFilter, kNumCombs> combR_{};
    std::array<AllpassFilter, kNumAllpasses> apL_{};
    std::array<AllpassFilter, kNumAllpasses> apR_{};

    // Dedicated long delay lines for GS Reverb Macros 6 (Delay) & 7 (PanDelay)
    std::vector<float> echoBufL_;
    std::vector<float> echoBufR_;
    uint32_t echoWrite_ = 0;
};

// ============================================================================
// 2. Stereo Modulated Chorus / Celeste / Flanger / Short Delay
// ============================================================================
class SurfChorus {
public:
    void prepare(double sampleRate);
    void reset() noexcept;
    void applyState(const SystemEffectState& fx) noexcept;

    void processAdd(const float* inL, const float* inR,
                    float* outL, float* outR,
                    uint32_t numFrames) noexcept;

private:
    static float readFractional(const std::vector<float>& buf, uint32_t writeIdx, float delaySamples) noexcept;

    double sampleRate_ = 44100.0;
    ChorusMacro macro_ = ChorusMacro::Chorus1;
    float rateHz_      = 0.8f;
    float depthMs_     = 3.5f;
    float baseDelayMs_ = 12.0f;
    float feedback_    = 0.12f;
    float returnGain_  = 0.5f;
    float lfoPhase_    = 0.0f;
    float dampL_       = 0.0f;
    float dampR_       = 0.0f;

    std::vector<float> bufL_;
    std::vector<float> bufR_;
    uint32_t writeIdx_ = 0;
};

// ============================================================================
// 3. Variation / Insertion Multi-EFX (11 Effect Modes)
// ============================================================================
class SurfVariationEfx {
public:
    void prepare(double sampleRate);
    void reset() noexcept;
    void applyState(const SystemEffectState& fx) noexcept;

    // System send mode: processes inL/inR and ADDS scaled wet return into outL/outR
    void processSendAdd(const float* inL, const float* inR,
                        float* outL, float* outR,
                        uint32_t numFrames) noexcept;

    // Insertion serial mode: processes inL/inR and ADDS full wet+dry output into outL/outR
    void processInsertionAdd(const float* inL, const float* inR,
                             float* outL, float* outR,
                             uint32_t numFrames) noexcept;

private:
    void processSamplePair(float inL, float inR, float& wetL, float& wetR) noexcept;
    static float readDelay(const std::vector<float>& buf, uint32_t writeIdx, float delaySamples) noexcept;

    double sampleRate_ = 44100.0;
    VariationEffectType type_ = VariationEffectType::DelayLCR;
    float returnGain_ = 0.5f;
    float param1_     = 0.5f;
    float param2_     = 0.5f;

    // Delay lines (up to 1.0 second)
    std::vector<float> delayL_;
    std::vector<float> delayR_;
    uint32_t delayWrite_ = 0;

    // LFO / modulation state
    float lfoPhase_ = 0.0f;
    float envFollower_ = 0.0f;

    // 4-stage allpass phaser state per channel
    std::array<float, 4> phaserL_{};
    std::array<float, 4> phaserR_{};
    float phaserFbL_ = 0.0f;
    float phaserFbR_ = 0.0f;

    // SVF state (AutoWah / Distortion Cab / LoFi)
    float svfLowL_ = 0.0f, svfBandL_ = 0.0f;
    float svfLowR_ = 0.0f, svfBandR_ = 0.0f;
    float toneLpL_ = 0.0f, toneLpR_ = 0.0f;

    // LoFi sample-and-hold state
    float holdL_ = 0.0f, holdR_ = 0.0f;
    uint32_t holdCounter_ = 0;
};

// ============================================================================
// 4. Master Output Bus: DC Blocker + 2-Band Master EQ + Soft Limiter
// ============================================================================
struct MasterMeters {
    float peakL          = 0.0f;
    float peakR          = 0.0f;
    float gainReductionDb = 0.0f; // <= 0.0 dB
};

class MasterBusProcessor {
public:
    void prepare(double sampleRate);
    void reset() noexcept;

    void setEqDb(float lowShelfDb, float highShelfDb) noexcept;
    void setLimiterEnabled(bool enabled) noexcept { limiterEnabled_ = enabled; }
    bool limiterEnabled() const noexcept { return limiterEnabled_; }

    void processInPlace(float* outL, float* outR, uint32_t numFrames) noexcept;
    MasterMeters meters() const noexcept { return meters_; }

private:
    struct Biquad {
        float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f;
        float a1 = 0.0f, a2 = 0.0f;
        float z1 = 0.0f, z2 = 0.0f;
        bool active = false;

        void reset() noexcept { z1 = z2 = 0.0f; }
        inline float process(float x) noexcept {
            if (!active) return x;
            const float y = b0 * x + z1;
            z1 = b1 * x - a1 * y + z2;
            z2 = b2 * x - a2 * y;
            return y;
        }
    };

    void updateEqCoeffs() noexcept;

    double sampleRate_ = 44100.0;

    // DC blocker state (1-pole HPF at ~10 Hz)
    float dcR_ = 0.9985f;
    float dcPrevInL_ = 0.0f, dcPrevOutL_ = 0.0f;
    float dcPrevInR_ = 0.0f, dcPrevOutR_ = 0.0f;

    // Master shelving EQ
    float lowShelfDb_  = 0.0f;
    float highShelfDb_ = 0.0f;
    Biquad lowEqL_{}, lowEqR_{};
    Biquad highEqL_{}, highEqR_{};

    // Stereo-linked soft limiter
    bool limiterEnabled_ = true;
    float limEnv_        = 0.0f;
    float limAttackCoef_ = 0.9f;
    float limReleaseCoef_= 0.999f;
    float limThreshold_  = 0.85f; // -1.4 dBFS onset
    float limCeiling_    = 0.966f; // -0.3 dBFS hard ceiling

    MasterMeters meters_{};
};

} // namespace surfgm
