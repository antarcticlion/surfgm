// SURFGM_R1 ("表" / Surface) - Phase 3: System Effects & Master Bus DSP Implementation
// License: MIT
#include "system_fx.hpp"

#include <algorithm>
#include <cmath>

namespace surfgm {
namespace {

constexpr float kPi    = 3.14159265358979323846f;
constexpr float kTwoPi = 6.28318530717958647692f;
constexpr float kDenormBias = 1.0e-20f;

inline float flushDenorm(float x) noexcept {
    return (std::fabs(x) < 1.0e-18f) ? 0.0f : x;
}

inline float clampSafe(float x, float lo, float hi) noexcept {
    if (!std::isfinite(x)) return 0.0f;
    return std::clamp(x, lo, hi);
}

} // namespace

// ============================================================================
// 1. SurfReverb
// ============================================================================

void SurfReverb::prepare(double sampleRate) {
    sampleRate_ = (sampleRate >= 8000.0) ? sampleRate : 44100.0;
    const double scale = sampleRate_ / 44100.0;

    // Schroeder / Freeverb tuned prime-like comb lengths (at 44.1 kHz)
    static constexpr uint32_t kCombLens[kNumCombs] = {
        1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617
    };
    static constexpr uint32_t kAllpassLens[kNumAllpasses] = {
        556, 441, 341, 225
    };
    static constexpr uint32_t kStereoSpread = 23;

    for (uint32_t i = 0; i < kNumCombs; ++i) {
        const uint32_t lenL = std::max<uint32_t>(16, static_cast<uint32_t>(std::llround(kCombLens[i] * scale)));
        const uint32_t lenR = std::max<uint32_t>(16, static_cast<uint32_t>(std::llround((kCombLens[i] + kStereoSpread) * scale)));
        combL_[i].resize(lenL);
        combR_[i].resize(lenR);
    }
    for (uint32_t i = 0; i < kNumAllpasses; ++i) {
        const uint32_t lenL = std::max<uint32_t>(8, static_cast<uint32_t>(std::llround(kAllpassLens[i] * scale)));
        const uint32_t lenR = std::max<uint32_t>(8, static_cast<uint32_t>(std::llround((kAllpassLens[i] + kStereoSpread) * scale)));
        apL_[i].resize(lenL);
        apR_[i].resize(lenR);
    }

    // Pre-delay buffer up to 120 ms
    const uint32_t maxPre = std::max<uint32_t>(64, static_cast<uint32_t>(sampleRate_ * 0.12));
    preDelayL_.assign(maxPre, 0.0f);
    preDelayR_.assign(maxPre, 0.0f);
    preDelayWrite_ = 0;

    // Echo delay lines up to 1.0 sec (for Delay / PanDelay reverb macros)
    const uint32_t maxEcho = std::max<uint32_t>(256, static_cast<uint32_t>(sampleRate_ * 1.0));
    echoBufL_.assign(maxEcho, 0.0f);
    echoBufR_.assign(maxEcho, 0.0f);
    echoWrite_ = 0;

    SystemEffectState def{};
    applyState(def);
    reset();
}

void SurfReverb::reset() noexcept {
    for (auto& c : combL_) c.clear();
    for (auto& c : combR_) c.clear();
    for (auto& a : apL_)   a.clear();
    for (auto& a : apR_)   a.clear();
    std::fill(preDelayL_.begin(), preDelayL_.end(), 0.0f);
    std::fill(preDelayR_.begin(), preDelayR_.end(), 0.0f);
    std::fill(echoBufL_.begin(), echoBufL_.end(), 0.0f);
    std::fill(echoBufR_.begin(), echoBufR_.end(), 0.0f);
    preDelayWrite_ = 0;
    echoWrite_ = 0;
}

void SurfReverb::applyState(const SystemEffectState& fx) noexcept {
    macro_ = fx.reverbMacro;
    const float t = std::clamp(fx.reverbTime, 0.0f, 1.0f);
    returnGain_ = std::clamp(fx.reverbLevel, 0.0f, 1.0f);
    delayMode_ = false;
    panDelayMode_ = false;

    float baseFb = 0.80f;
    float baseDamp = 0.28f;
    float preMs = 15.0f;

    switch (macro_) {
        case ReverbMacro::Room1:    baseFb = 0.68f; baseDamp = 0.42f; preMs = 6.0f;  break;
        case ReverbMacro::Room2:    baseFb = 0.74f; baseDamp = 0.35f; preMs = 10.0f; break;
        case ReverbMacro::Room3:    baseFb = 0.79f; baseDamp = 0.28f; preMs = 14.0f; break;
        case ReverbMacro::Hall1:    baseFb = 0.84f; baseDamp = 0.24f; preMs = 20.0f; break;
        case ReverbMacro::Hall2:    baseFb = 0.88f; baseDamp = 0.20f; preMs = 28.0f; break;
        case ReverbMacro::Plate:    baseFb = 0.85f; baseDamp = 0.14f; preMs = 5.0f;  break;
        case ReverbMacro::Stage:    baseFb = 0.81f; baseDamp = 0.22f; preMs = 24.0f; break;
        case ReverbMacro::Delay:
            delayMode_ = true;
            delayFeedback_ = 0.25f + t * 0.45f;
            delaySamplesL_ = static_cast<uint32_t>(sampleRate_ * (0.18 + t * 0.22));
            delaySamplesR_ = static_cast<uint32_t>(sampleRate_ * (0.21 + t * 0.22));
            break;
        case ReverbMacro::PanDelay:
            delayMode_ = true;
            panDelayMode_ = true;
            delayFeedback_ = 0.30f + t * 0.45f;
            delaySamplesL_ = static_cast<uint32_t>(sampleRate_ * (0.16 + t * 0.24));
            delaySamplesR_ = static_cast<uint32_t>(sampleRate_ * (0.24 + t * 0.24));
            break;
    }

    // Modulate decay time cleanly within stable range [0.55, 0.94]
    feedback_ = std::clamp(baseFb + (t - 0.5f) * 0.16f, 0.50f, 0.94f);
    damp1_    = std::clamp(baseDamp, 0.05f, 0.80f);
    damp2_    = 1.0f - damp1_;

    const uint32_t maxPre = preDelayL_.empty() ? 1u : static_cast<uint32_t>(preDelayL_.size() - 1);
    preDelaySamples_ = std::clamp<uint32_t>(static_cast<uint32_t>(sampleRate_ * preMs * 0.001), 1u, maxPre);

    const uint32_t maxEcho = echoBufL_.empty() ? 1u : static_cast<uint32_t>(echoBufL_.size() - 1);
    delaySamplesL_ = std::clamp<uint32_t>(delaySamplesL_, 16u, maxEcho);
    delaySamplesR_ = std::clamp<uint32_t>(delaySamplesR_, 16u, maxEcho);
}

void SurfReverb::processAdd(const float* inL, const float* inR,
                            float* outL, float* outR,
                            uint32_t numFrames) noexcept {
    if (!inL || !inR || !outL || !outR || numFrames == 0 || preDelayL_.empty()) return;
    if (returnGain_ <= 1.0e-5f) return;

    if (delayMode_) {
        const uint32_t echoSize = static_cast<uint32_t>(echoBufL_.size());
        for (uint32_t i = 0; i < numFrames; ++i) {
            const uint32_t rL = (echoWrite_ + echoSize - delaySamplesL_) % echoSize;
            const uint32_t rR = (echoWrite_ + echoSize - delaySamplesR_) % echoSize;
            const float tapL = echoBufL_[rL];
            const float tapR = echoBufR_[rR];

            if (panDelayMode_) {
                echoBufL_[echoWrite_] = flushDenorm(inL[i] + tapR * delayFeedback_);
                echoBufR_[echoWrite_] = flushDenorm(inR[i] + tapL * delayFeedback_);
            } else {
                echoBufL_[echoWrite_] = flushDenorm(inL[i] + tapL * delayFeedback_);
                echoBufR_[echoWrite_] = flushDenorm(inR[i] + tapR * delayFeedback_);
            }
            if (++echoWrite_ >= echoSize) echoWrite_ = 0;

            outL[i] += tapL * returnGain_;
            outR[i] += tapR * returnGain_;
        }
        return;
    }

    const uint32_t preSize = static_cast<uint32_t>(preDelayL_.size());
    constexpr float kInputGain = 0.034f;
    const float wetScale = returnGain_ * 1.15f;

    for (uint32_t i = 0; i < numFrames; ++i) {
        const uint32_t preRead = (preDelayWrite_ + preSize - preDelaySamples_) % preSize;
        const float preL = preDelayL_[preRead];
        const float preR = preDelayR_[preRead];
        preDelayL_[preDelayWrite_] = inL[i];
        preDelayR_[preDelayWrite_] = inR[i];
        if (++preDelayWrite_ >= preSize) preDelayWrite_ = 0;

        // Cross-coupled mono-ish diffuse feed preserving stereo width
        const float feedL = (preL * 0.7f + preR * 0.3f) * kInputGain + kDenormBias;
        const float feedR = (preR * 0.7f + preL * 0.3f) * kInputGain + kDenormBias;

        float accL = 0.0f;
        float accR = 0.0f;
        for (uint32_t c = 0; c < kNumCombs; ++c) {
            accL += combL_[c].process(feedL, feedback_, damp1_, damp2_);
            accR += combR_[c].process(feedR, feedback_, damp1_, damp2_);
        }

        for (uint32_t a = 0; a < kNumAllpasses; ++a) {
            accL = apL_[a].process(accL);
            accR = apR_[a].process(accR);
        }

        outL[i] += flushDenorm(accL) * wetScale;
        outR[i] += flushDenorm(accR) * wetScale;
    }
}

// ============================================================================
// 2. SurfChorus
// ============================================================================

void SurfChorus::prepare(double sampleRate) {
    sampleRate_ = (sampleRate >= 8000.0) ? sampleRate : 44100.0;
    // 100 ms max delay buffer
    const uint32_t maxSamples = std::max<uint32_t>(256, static_cast<uint32_t>(sampleRate_ * 0.10));
    bufL_.assign(maxSamples, 0.0f);
    bufR_.assign(maxSamples, 0.0f);
    writeIdx_ = 0;
    lfoPhase_ = 0.0f;
    dampL_ = dampR_ = 0.0f;

    SystemEffectState def{};
    applyState(def);
    reset();
}

void SurfChorus::reset() noexcept {
    std::fill(bufL_.begin(), bufL_.end(), 0.0f);
    std::fill(bufR_.begin(), bufR_.end(), 0.0f);
    writeIdx_ = 0;
    lfoPhase_ = 0.0f;
    dampL_ = dampR_ = 0.0f;
}

void SurfChorus::applyState(const SystemEffectState& fx) noexcept {
    macro_ = fx.chorusMacro;
    returnGain_ = std::clamp(fx.chorusLevel, 0.0f, 1.0f);

    float r = std::clamp(fx.chorusRate, 0.0f, 1.0f);
    float d = std::clamp(fx.chorusDepth, 0.0f, 1.0f);
    float f = std::clamp(fx.chorusFeedback, 0.0f, 1.0f);

    switch (macro_) {
        case ChorusMacro::Chorus1:        baseDelayMs_ = 12.0f; rateHz_ = 0.4f + r * 1.6f; depthMs_ = 1.5f + d * 3.0f; feedback_ = f * 0.25f; break;
        case ChorusMacro::Chorus2:        baseDelayMs_ = 15.0f; rateHz_ = 0.6f + r * 2.0f; depthMs_ = 2.0f + d * 4.0f; feedback_ = f * 0.30f; break;
        case ChorusMacro::Chorus3:        baseDelayMs_ = 18.0f; rateHz_ = 0.8f + r * 2.2f; depthMs_ = 2.5f + d * 5.0f; feedback_ = f * 0.35f; break;
        case ChorusMacro::Chorus4:        baseDelayMs_ = 14.0f; rateHz_ = 1.1f + r * 2.5f; depthMs_ = 3.0f + d * 5.5f; feedback_ = f * 0.30f; break;
        case ChorusMacro::FeedbackChorus: baseDelayMs_ = 10.0f; rateHz_ = 0.5f + r * 1.8f; depthMs_ = 2.0f + d * 3.5f; feedback_ = 0.35f + f * 0.40f; break;
        case ChorusMacro::Flanger:        baseDelayMs_ = 3.5f;  rateHz_ = 0.25f + r * 1.5f; depthMs_ = 1.0f + d * 2.5f; feedback_ = 0.45f + f * 0.35f; break;
        case ChorusMacro::ShortDelay:     baseDelayMs_ = 35.0f; rateHz_ = 0.1f; depthMs_ = 0.2f; feedback_ = 0.20f + f * 0.45f; break;
        case ChorusMacro::Celeste:        baseDelayMs_ = 20.0f; rateHz_ = 0.7f + r * 2.0f; depthMs_ = 2.5f + d * 4.5f; feedback_ = f * 0.15f; break;
    }
    feedback_ = std::clamp(feedback_, 0.0f, 0.82f);
}

float SurfChorus::readFractional(const std::vector<float>& buf, uint32_t writeIdx, float delaySamples) noexcept {
    const uint32_t sz = static_cast<uint32_t>(buf.size());
    const float clamped = std::clamp(delaySamples, 1.0f, static_cast<float>(sz - 2));
    float readPos = static_cast<float>(writeIdx) - clamped;
    while (readPos < 0.0f) readPos += static_cast<float>(sz);
    const uint32_t i0 = static_cast<uint32_t>(readPos) % sz;
    const uint32_t i1 = (i0 + 1u) % sz;
    const float frac = readPos - std::floor(readPos);
    return buf[i0] + (buf[i1] - buf[i0]) * frac;
}

void SurfChorus::processAdd(const float* inL, const float* inR,
                            float* outL, float* outR,
                            uint32_t numFrames) noexcept {
    if (!inL || !inR || !outL || !outR || numFrames == 0 || bufL_.empty()) return;
    if (returnGain_ <= 1.0e-5f) return;

    const uint32_t sz = static_cast<uint32_t>(bufL_.size());
    const float sr = static_cast<float>(sampleRate_);
    const float phaseInc = rateHz_ / sr;
    const float baseSmp = baseDelayMs_ * 0.001f * sr;
    const float depthSmp = depthMs_ * 0.001f * sr;

    for (uint32_t i = 0; i < numFrames; ++i) {
        const float lfoL = std::sin(lfoPhase_ * kTwoPi);
        const float lfoR = std::cos(lfoPhase_ * kTwoPi); // 90-deg quadrature stereo
        lfoPhase_ += phaseInc;
        if (lfoPhase_ >= 1.0f) lfoPhase_ -= 1.0f;

        const float dL = std::max(1.0f, baseSmp + lfoL * depthSmp);
        const float dR = std::max(1.0f, baseSmp + lfoR * depthSmp);

        const float wetL = readFractional(bufL_, writeIdx_, dL);
        const float wetR = readFractional(bufR_, writeIdx_, dR);

        // Gentle feedback lowpass to prevent metallic buildup
        dampL_ = dampL_ * 0.35f + wetL * 0.65f;
        dampR_ = dampR_ * 0.35f + wetR * 0.65f;

        bufL_[writeIdx_] = flushDenorm(clampSafe(inL[i] + dampL_ * feedback_, -4.0f, 4.0f));
        bufR_[writeIdx_] = flushDenorm(clampSafe(inR[i] + dampR_ * feedback_, -4.0f, 4.0f));
        if (++writeIdx_ >= sz) writeIdx_ = 0;

        outL[i] += wetL * returnGain_;
        outR[i] += wetR * returnGain_;
    }
}

// ============================================================================
// 3. SurfVariationEfx (11 Effect Algorithms)
// ============================================================================

void SurfVariationEfx::prepare(double sampleRate) {
    sampleRate_ = (sampleRate >= 8000.0) ? sampleRate : 44100.0;
    const uint32_t maxSamples = std::max<uint32_t>(512, static_cast<uint32_t>(sampleRate_ * 1.0));
    delayL_.assign(maxSamples, 0.0f);
    delayR_.assign(maxSamples, 0.0f);
    reset();
    SystemEffectState def{};
    applyState(def);
}

void SurfVariationEfx::reset() noexcept {
    std::fill(delayL_.begin(), delayL_.end(), 0.0f);
    std::fill(delayR_.begin(), delayR_.end(), 0.0f);
    delayWrite_ = 0;
    lfoPhase_ = 0.0f;
    envFollower_ = 0.0f;
    phaserL_.fill(0.0f);
    phaserR_.fill(0.0f);
    phaserFbL_ = phaserFbR_ = 0.0f;
    svfLowL_ = svfBandL_ = 0.0f;
    svfLowR_ = svfBandR_ = 0.0f;
    toneLpL_ = toneLpR_ = 0.0f;
    holdL_ = holdR_ = 0.0f;
    holdCounter_ = 0;
}

void SurfVariationEfx::applyState(const SystemEffectState& fx) noexcept {
    type_       = fx.variationType;
    returnGain_ = std::clamp(fx.variationReturn, 0.0f, 1.0f);
    param1_     = std::clamp(fx.variationParam1, 0.0f, 1.0f);
    param2_     = std::clamp(fx.variationParam2, 0.0f, 1.0f);
}

float SurfVariationEfx::readDelay(const std::vector<float>& buf, uint32_t writeIdx, float delaySamples) noexcept {
    const uint32_t sz = static_cast<uint32_t>(buf.size());
    const float clamped = std::clamp(delaySamples, 1.0f, static_cast<float>(sz - 2));
    float readPos = static_cast<float>(writeIdx) - clamped;
    while (readPos < 0.0f) readPos += static_cast<float>(sz);
    const uint32_t i0 = static_cast<uint32_t>(readPos) % sz;
    const uint32_t i1 = (i0 + 1u) % sz;
    const float frac = readPos - std::floor(readPos);
    return buf[i0] + (buf[i1] - buf[i0]) * frac;
}

void SurfVariationEfx::processSamplePair(float inL, float inR, float& wetL, float& wetR) noexcept {
    const float sr = static_cast<float>(sampleRate_);
    const uint32_t sz = static_cast<uint32_t>(delayL_.size());

    switch (type_) {
        case VariationEffectType::Thru:
            wetL = inL;
            wetR = inR;
            break;

        case VariationEffectType::DelayLCR: {
            const float dL = sr * (0.18f + param1_ * 0.14f);
            const float dC = sr * (0.27f + param1_ * 0.18f);
            const float dR = sr * (0.36f + param1_ * 0.22f);
            const float tapL = readDelay(delayL_, delayWrite_, dL);
            const float tapC = 0.5f * (readDelay(delayL_, delayWrite_, dC) + readDelay(delayR_, delayWrite_, dC));
            const float tapR = readDelay(delayR_, delayWrite_, dR);
            const float fb = 0.25f + param2_ * 0.35f;
            delayL_[delayWrite_] = flushDenorm(inL + tapC * fb);
            delayR_[delayWrite_] = flushDenorm(inR + tapC * fb);
            if (++delayWrite_ >= sz) delayWrite_ = 0;
            wetL = tapL * 0.7f + tapC * 0.5f;
            wetR = tapR * 0.7f + tapC * 0.5f;
            break;
        }

        case VariationEffectType::StereoDelay: {
            const float dL = sr * (0.20f + param1_ * 0.20f);
            const float dR = sr * (0.30f + param1_ * 0.20f);
            const float tapL = readDelay(delayL_, delayWrite_, dL);
            const float tapR = readDelay(delayR_, delayWrite_, dR);
            const float fb = 0.25f + param2_ * 0.45f;
            // Cross-feedback ping-pong
            delayL_[delayWrite_] = flushDenorm(inL + tapR * fb);
            delayR_[delayWrite_] = flushDenorm(inR + tapL * fb);
            if (++delayWrite_ >= sz) delayWrite_ = 0;
            wetL = tapL;
            wetR = tapR;
            break;
        }

        case VariationEffectType::Chorus:
        case VariationEffectType::Flanger: {
            const bool isFlang = (type_ == VariationEffectType::Flanger);
            const float rate = isFlang ? (0.3f + param1_ * 1.2f) : (0.6f + param1_ * 2.0f);
            const float baseMs = isFlang ? 2.5f : 14.0f;
            const float depthMs = isFlang ? (1.2f + param2_ * 1.8f) : (2.5f + param2_ * 4.0f);
            const float fb = isFlang ? (0.45f + param2_ * 0.30f) : 0.15f;

            const float lfoL = std::sin(lfoPhase_ * kTwoPi);
            const float lfoR = std::cos(lfoPhase_ * kTwoPi);
            lfoPhase_ += rate / sr;
            if (lfoPhase_ >= 1.0f) lfoPhase_ -= 1.0f;

            const float tapL = readDelay(delayL_, delayWrite_, std::max(1.0f, (baseMs + lfoL * depthMs) * 0.001f * sr));
            const float tapR = readDelay(delayR_, delayWrite_, std::max(1.0f, (baseMs + lfoR * depthMs) * 0.001f * sr));
            delayL_[delayWrite_] = flushDenorm(clampSafe(inL + tapL * fb, -4.0f, 4.0f));
            delayR_[delayWrite_] = flushDenorm(clampSafe(inR + tapR * fb, -4.0f, 4.0f));
            if (++delayWrite_ >= sz) delayWrite_ = 0;
            wetL = 0.5f * inL + 0.7f * tapL;
            wetR = 0.5f * inR + 0.7f * tapR;
            break;
        }

        case VariationEffectType::Phaser: {
            const float rate = 0.3f + param1_ * 2.5f;
            const float lfoL = 0.5f + 0.5f * std::sin(lfoPhase_ * kTwoPi);
            const float lfoR = 0.5f + 0.5f * std::cos(lfoPhase_ * kTwoPi);
            lfoPhase_ += rate / sr;
            if (lfoPhase_ >= 1.0f) lfoPhase_ -= 1.0f;

            auto runPhaser = [&](float x, std::array<float, 4>& st, float& fb, float mod) -> float {
                const float fc = 250.0f + mod * 2400.0f;
                const float tanW = std::tan(kPi * std::min(fc, sr * 0.4f) / sr);
                const float a = (tanW - 1.0f) / (tanW + 1.0f);
                float y = x + fb * (0.35f + param2_ * 0.35f);
                for (int s = 0; s < 4; ++s) {
                    const float apOut = -a * y + st[s];
                    st[s] = flushDenorm(y + a * apOut);
                    y = apOut;
                }
                fb = flushDenorm(clampSafe(y, -2.0f, 2.0f));
                return 0.5f * (x + y);
            };
            wetL = runPhaser(inL, phaserL_, phaserFbL_, lfoL);
            wetR = runPhaser(inR, phaserR_, phaserFbR_, lfoR);
            break;
        }

        case VariationEffectType::AutoWah: {
            const float mag = 0.5f * (std::fabs(inL) + std::fabs(inR));
            const float envCoef = (mag > envFollower_) ? 0.04f : 0.002f;
            envFollower_ += (mag - envFollower_) * envCoef;
            const float fc = std::clamp(320.0f + envFollower_ * 5500.0f * (0.5f + param1_), 250.0f, sr * 0.35f);
            const float f = std::min(1.2f, 2.0f * std::sin(kPi * fc / sr));
            const float q = 0.25f + (1.0f - param2_) * 0.35f; // damping (smaller = higher Q)

            auto runSvf = [&](float x, float& low, float& band) -> float {
                low = flushDenorm(low + f * band);
                const float high = x - low - q * band;
                band = flushDenorm(band + f * high);
                return band * 0.85f + low * 0.35f;
            };
            wetL = runSvf(inL, svfLowL_, svfBandL_);
            wetR = runSvf(inR, svfLowR_, svfBandR_);
            break;
        }

        case VariationEffectType::Distortion:
        case VariationEffectType::Overdrive: {
            const bool isDist = (type_ == VariationEffectType::Distortion);
            const float drive = isDist ? (10.0f + param1_ * 18.0f) : (3.0f + param1_ * 6.0f);
            const float outTrim = isDist ? 0.42f : 0.62f;
            const float lpCoef = isDist ? 0.48f : 0.58f; // Guitar cabinet rolloff (~4-5 kHz)

            auto sat = [&](float x, float& lp) -> float {
                float d = x * drive;
                // Mild asymmetric clipping for even+odd harmonics
                float s = (d >= 0.0f) ? std::tanh(d) : std::tanh(d * 0.85f) * 0.95f;
                lp = flushDenorm(lp + lpCoef * (s - lp));
                return lp * outTrim;
            };
            wetL = sat(inL, toneLpL_);
            wetR = sat(inR, toneLpR_);
            break;
        }

        case VariationEffectType::Rotary: {
            const float rate = 1.2f + param1_ * 5.5f; // Slow/Fast Leslie speed
            const float sL = std::sin(lfoPhase_ * kTwoPi);
            const float sR = std::sin((lfoPhase_ + 0.5f) * kTwoPi);
            lfoPhase_ += rate / sr;
            if (lfoPhase_ >= 1.0f) lfoPhase_ -= 1.0f;

            const float mono = 0.5f * (inL + inR);
            const float tapL = readDelay(delayL_, delayWrite_, (4.0f + sL * 1.8f) * 0.001f * sr);
            const float tapR = readDelay(delayR_, delayWrite_, (4.0f + sR * 1.8f) * 0.001f * sr);
            delayL_[delayWrite_] = mono;
            delayR_[delayWrite_] = mono;
            if (++delayWrite_ >= sz) delayWrite_ = 0;

            wetL = tapL * (0.70f + 0.30f * sL);
            wetR = tapR * (0.70f + 0.30f * sR);
            break;
        }

        case VariationEffectType::LoFiEq: {
            const uint32_t decimate = 2u + static_cast<uint32_t>(param1_ * 4.0f);
            if (++holdCounter_ >= decimate) {
                holdCounter_ = 0;
                // Gentle 8-bit style quantization
                constexpr float qSteps = 128.0f;
                holdL_ = std::round(inL * qSteps) / qSteps;
                holdR_ = std::round(inR * qSteps) / qSteps;
            }
            const float f = std::min(1.0f, 2.0f * std::sin(kPi * 1400.0f / sr));
            svfLowL_  = flushDenorm(svfLowL_ + f * svfBandL_);
            svfBandL_ = flushDenorm(svfBandL_ + f * (holdL_ - svfLowL_ - 0.65f * svfBandL_));
            svfLowR_  = flushDenorm(svfLowR_ + f * svfBandR_);
            svfBandR_ = flushDenorm(svfBandR_ + f * (holdR_ - svfLowR_ - 0.65f * svfBandR_));
            wetL = svfBandL_;
            wetR = svfBandR_;
            break;
        }
    }
}

void SurfVariationEfx::processSendAdd(const float* inL, const float* inR,
                                      float* outL, float* outR,
                                      uint32_t numFrames) noexcept {
    if (!inL || !inR || !outL || !outR || numFrames == 0 || delayL_.empty()) return;
    if (type_ == VariationEffectType::Thru || returnGain_ <= 1.0e-5f) return;

    for (uint32_t i = 0; i < numFrames; ++i) {
        float wL = 0.0f, wR = 0.0f;
        processSamplePair(inL[i], inR[i], wL, wR);
        outL[i] += wL * returnGain_;
        outR[i] += wR * returnGain_;
    }
}

void SurfVariationEfx::processInsertionAdd(const float* inL, const float* inR,
                                           float* outL, float* outR,
                                           uint32_t numFrames) noexcept {
    if (!inL || !inR || !outL || !outR || numFrames == 0 || delayL_.empty()) return;

    for (uint32_t i = 0; i < numFrames; ++i) {
        float wL = 0.0f, wR = 0.0f;
        processSamplePair(inL[i], inR[i], wL, wR);
        outL[i] += wL;
        outR[i] += wR;
    }
}

// ============================================================================
// 4. MasterBusProcessor (DC Blocker + 2-Band EQ + Soft Limiter)
// ============================================================================

void MasterBusProcessor::prepare(double sampleRate) {
    sampleRate_ = (sampleRate >= 8000.0) ? sampleRate : 44100.0;
    const float sr = static_cast<float>(sampleRate_);

    // 10 Hz DC blocker pole
    dcR_ = std::exp(-kTwoPi * 10.0f / sr);
    // Limiter attack 0.5 ms, release 80 ms
    limAttackCoef_  = std::exp(-1.0f / (sr * 0.0005f));
    limReleaseCoef_ = std::exp(-1.0f / (sr * 0.080f));

    updateEqCoeffs();
    reset();
}

void MasterBusProcessor::reset() noexcept {
    dcPrevInL_ = dcPrevOutL_ = 0.0f;
    dcPrevInR_ = dcPrevOutR_ = 0.0f;
    lowEqL_.reset();
    lowEqR_.reset();
    highEqL_.reset();
    highEqR_.reset();
    limEnv_ = 0.0f;
    meters_ = MasterMeters{};
}

void MasterBusProcessor::setEqDb(float lowShelfDb, float highShelfDb) noexcept {
    lowShelfDb_  = std::clamp(lowShelfDb, -12.0f, 12.0f);
    highShelfDb_ = std::clamp(highShelfDb, -12.0f, 12.0f);
    updateEqCoeffs();
}

void MasterBusProcessor::updateEqCoeffs() noexcept {
    const float sr = static_cast<float>(sampleRate_);

    auto calcShelf = [&](Biquad& bqL, Biquad& bqR, float fcHz, float dbGain, bool highShelf) {
        if (std::fabs(dbGain) < 0.05f) {
            bqL.active = bqR.active = false;
            return;
        }
        const float A = std::pow(10.0f, dbGain / 40.0f);
        const float w0 = kTwoPi * std::min(fcHz, sr * 0.4f) / sr;
        const float cosw = std::cos(w0);
        const float sinw = std::sin(w0);
        const float alpha = sinw * 0.70710678f; // S = 1 shelf slope
        const float twoSqrtA = 2.0f * std::sqrt(A) * alpha;

        float b0, b1, b2, a0, a1, a2;
        if (!highShelf) {
            b0 = A * ((A + 1.0f) - (A - 1.0f) * cosw + twoSqrtA);
            b1 = 2.0f * A * ((A - 1.0f) - (A + 1.0f) * cosw);
            b2 = A * ((A + 1.0f) - (A - 1.0f) * cosw - twoSqrtA);
            a0 = (A + 1.0f) + (A - 1.0f) * cosw + twoSqrtA;
            a1 = -2.0f * ((A - 1.0f) + (A + 1.0f) * cosw);
            a2 = (A + 1.0f) + (A - 1.0f) * cosw - twoSqrtA;
        } else {
            b0 = A * ((A + 1.0f) + (A - 1.0f) * cosw + twoSqrtA);
            b1 = -2.0f * A * ((A - 1.0f) + (A + 1.0f) * cosw);
            b2 = A * ((A + 1.0f) + (A - 1.0f) * cosw - twoSqrtA);
            a0 = (A + 1.0f) - (A - 1.0f) * cosw + twoSqrtA;
            a1 = 2.0f * ((A - 1.0f) - (A + 1.0f) * cosw);
            a2 = (A + 1.0f) - (A - 1.0f) * cosw - twoSqrtA;
        }
        const float invA0 = 1.0f / a0;
        bqL.b0 = bqR.b0 = b0 * invA0;
        bqL.b1 = bqR.b1 = b1 * invA0;
        bqL.b2 = bqR.b2 = b2 * invA0;
        bqL.a1 = bqR.a1 = a1 * invA0;
        bqL.a2 = bqR.a2 = a2 * invA0;
        bqL.active = bqR.active = true;
    };

    calcShelf(lowEqL_, lowEqR_, 100.0f, lowShelfDb_, false);
    calcShelf(highEqL_, highEqR_, 8000.0f, highShelfDb_, true);
}

void MasterBusProcessor::processInPlace(float* outL, float* outR, uint32_t numFrames) noexcept {
    if (!outL || !outR || numFrames == 0) return;

    float pkL = 0.0f;
    float pkR = 0.0f;
    float minGain = 1.0f;

    for (uint32_t i = 0; i < numFrames; ++i) {
        float xL = std::isfinite(outL[i]) ? outL[i] : 0.0f;
        float xR = std::isfinite(outR[i]) ? outR[i] : 0.0f;

        // 1. DC Blocker: y[n] = x[n] - x[n-1] + R * y[n-1]
        const float yL = flushDenorm(xL - dcPrevInL_ + dcR_ * dcPrevOutL_);
        const float yR = flushDenorm(xR - dcPrevInR_ + dcR_ * dcPrevOutR_);
        dcPrevInL_ = xL; dcPrevOutL_ = yL;
        dcPrevInR_ = xR; dcPrevOutR_ = yR;

        // 2. 2-Band Master EQ
        float sL = highEqL_.process(lowEqL_.process(yL));
        float sR = highEqR_.process(lowEqR_.process(yR));

        // 3. Stereo-linked soft-knee peak limiter + safety ceiling
        if (limiterEnabled_) {
            const float peak = std::max(std::fabs(sL), std::fabs(sR));
            if (peak > limEnv_) {
                limEnv_ = limAttackCoef_ * limEnv_ + (1.0f - limAttackCoef_) * peak;
            } else {
                limEnv_ = limReleaseCoef_ * limEnv_ + (1.0f - limReleaseCoef_) * peak;
            }

            float gain = 1.0f;
            if (limEnv_ > limThreshold_) {
                gain = limThreshold_ / limEnv_;
            }
            if (gain < minGain) minGain = gain;

            sL *= gain;
            sR *= gain;

            // Smooth ceiling soft-clipper guarantees |out| <= limCeiling_ (< 1.0)
            const float headRoom = limCeiling_ - limThreshold_;
            auto softCeiling = [&](float v) noexcept -> float {
                const float av = std::fabs(v);
                if (av <= limThreshold_) return v;
                const float excess = av - limThreshold_;
                const float shaped = limThreshold_ + headRoom * std::tanh(excess / std::max(headRoom, 0.01f));
                return (v >= 0.0f) ? shaped : -shaped;
            };
            sL = softCeiling(sL);
            sR = softCeiling(sR);
        }

        outL[i] = sL;
        outR[i] = sR;

        const float aL = std::fabs(sL);
        const float aR = std::fabs(sR);
        if (aL > pkL) pkL = aL;
        if (aR > pkR) pkR = aR;
    }

    meters_.peakL = pkL;
    meters_.peakR = pkR;
    meters_.gainReductionDb = (minGain < 0.9999f) ? (20.0f * std::log10(std::max(minGain, 1.0e-5f))) : 0.0f;
}

} // namespace surfgm
