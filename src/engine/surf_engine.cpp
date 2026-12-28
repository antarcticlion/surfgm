// SURFGM_R1 ("表" / Surface) - Phase 1: Extended TinySoundFont-Based PCM Engine
// License: MIT
#include "surf_engine.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace surfgm {
namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 6.28318530717958647692f;
constexpr float kHalfPi = 1.57079632679489661923f;
constexpr float kEnvFloor = 1.0e-5f;       // -100 dB cutoff
constexpr float kDecayLogFactor = 11.51292546f; // ln(10^5) for 100 dB decay

inline float scaleTimeByTimecents(float baseSec, float offsetTc, float minSec, float maxSec) noexcept {
    if (baseSec <= 0.0f && offsetTc <= 0.0f) return 0.0f;
    float base = std::max(baseSec, 0.001f);
    float scaled = (offsetTc != 0.0f) ? (base * std::pow(2.0f, offsetTc / 1200.0f)) : baseSec;
    return std::clamp(scaled, minSec, maxSec);
}

} // namespace

// ============================================================================
// DahdsrEnv
// ============================================================================

void SurfEngine::DahdsrEnv::trigger(const EnvelopeParams& p, uint8_t key,
                                    float attackOffsetTc, float decayOffsetTc,
                                    float releaseOffsetTc, bool volEnv) noexcept {
    isVolumeEnv = volEnv;
    const float keyDelta = 60.0f - static_cast<float>(key);
    const float holdKeyScale  = (p.keynumToHold != 0.0f) ? std::pow(2.0f, (keyDelta * p.keynumToHold) / 1200.0f) : 1.0f;
    const float decayKeyScale = (p.keynumToDecay != 0.0f) ? std::pow(2.0f, (keyDelta * p.keynumToDecay) / 1200.0f) : 1.0f;

    delaySec     = p.delaySec;
    attackSec    = scaleTimeByTimecents(p.attackSec, attackOffsetTc, 0.0f, 30.0f);
    holdSec      = std::clamp(p.holdSec * holdKeyScale, 0.0f, 30.0f);
    decaySec     = scaleTimeByTimecents(p.decaySec * decayKeyScale, decayOffsetTc, 0.001f, 60.0f);
    releaseSec   = scaleTimeByTimecents(p.releaseSec, releaseOffsetTc, 0.002f, 60.0f);
    sustainLevel = std::clamp(p.sustain, 0.0f, 1.0f);

    stageTimer = 0.0f;
    if (delaySec > 0.0001f) {
        stage = EnvStage::Delay;
        level = 0.0f;
    } else if (attackSec > 0.0005f) {
        stage = EnvStage::Attack;
        level = 0.0f;
    } else {
        level = 1.0f;
        stage = (holdSec > 0.0001f) ? EnvStage::Hold : EnvStage::Decay;
    }
}

void SurfEngine::DahdsrEnv::release() noexcept {
    if (stage == EnvStage::Finished || stage == EnvStage::FastRelease) return;
    stage = EnvStage::Release;
    stageTimer = 0.0f;
}

void SurfEngine::DahdsrEnv::fastRelease(float sec) noexcept {
    if (stage == EnvStage::Finished) return;
    stage = EnvStage::FastRelease;
    float dur = std::max(sec, 0.001f);
    fastReleaseRate = std::max(level, 0.01f) / dur;
}

float SurfEngine::DahdsrEnv::advance(float dt) noexcept {
    switch (stage) {
        case EnvStage::Delay:
            stageTimer += dt;
            level = 0.0f;
            if (stageTimer >= delaySec) {
                stageTimer = 0.0f;
                if (attackSec > 0.0005f) {
                    stage = EnvStage::Attack;
                } else {
                    level = 1.0f;
                    stage = (holdSec > 0.0001f) ? EnvStage::Hold : EnvStage::Decay;
                }
            }
            break;

        case EnvStage::Attack:
            stageTimer += dt;
            if (attackSec <= 0.0005f || stageTimer >= attackSec) {
                level = 1.0f;
                stageTimer = 0.0f;
                stage = (holdSec > 0.0001f) ? EnvStage::Hold : EnvStage::Decay;
            } else {
                level = stageTimer / attackSec;
            }
            break;

        case EnvStage::Hold:
            stageTimer += dt;
            level = 1.0f;
            if (stageTimer >= holdSec) {
                stageTimer = 0.0f;
                stage = EnvStage::Decay;
            }
            break;

        case EnvStage::Decay:
            if (isVolumeEnv) {
                // SF2 linear-in-dB exponential decay
                const float mult = std::exp(-kDecayLogFactor * dt / std::max(decaySec, 0.001f));
                level *= mult;
                if (level <= sustainLevel) {
                    level = sustainLevel;
                    if (level <= kEnvFloor) {
                        level = 0.0f;
                        stage = EnvStage::Finished;
                    } else {
                        stage = EnvStage::Sustain;
                    }
                }
            } else {
                level -= dt / std::max(decaySec, 0.001f);
                if (level <= sustainLevel) {
                    level = sustainLevel;
                    stage = EnvStage::Sustain;
                }
            }
            break;

        case EnvStage::Sustain:
            level = sustainLevel;
            if (isVolumeEnv && level <= kEnvFloor) {
                level = 0.0f;
                stage = EnvStage::Finished;
            }
            break;

        case EnvStage::Release:
            if (isVolumeEnv) {
                const float mult = std::exp(-kDecayLogFactor * dt / std::max(releaseSec, 0.002f));
                level *= mult;
                if (level <= kEnvFloor) {
                    level = 0.0f;
                    stage = EnvStage::Finished;
                }
            } else {
                level -= dt / std::max(releaseSec, 0.002f);
                if (level <= 0.0f) {
                    level = 0.0f;
                    stage = EnvStage::Finished;
                }
            }
            break;

        case EnvStage::FastRelease:
            level -= fastReleaseRate * dt;
            if (level <= kEnvFloor) {
                level = 0.0f;
                stage = EnvStage::Finished;
            }
            break;

        case EnvStage::Finished:
            level = 0.0f;
            break;
    }
    return level;
}

// ============================================================================
// BiquadLpf
// ============================================================================

void SurfEngine::BiquadLpf::setCoeffs(float fcHz, float qCb, float sampleRate) noexcept {
    const float maxFc = sampleRate * 0.44f;
    if (fcHz >= maxFc && qCb <= 1.0f) {
        active = false;
        return;
    }

    const float clampedFc = std::clamp(fcHz, 20.0f, maxFc);
    const float qDb = std::clamp(qCb * 0.1f, 0.0f, 24.0f);
    // SF2 Q mapping: 0 dB -> Butterworth (0.7071), positive dB adds resonant peak
    const float Q = std::pow(10.0f, qDb * 0.05f) * 0.70710678f;
    // SF2 passband gain compensation (-qDb / 2) to prevent resonant overload
    const float gainComp = std::pow(10.0f, -qDb * 0.025f);

    const float w0 = kTwoPi * clampedFc / sampleRate;
    const float cosw = std::cos(w0);
    const float sinw = std::sin(w0);
    const float alpha = sinw / (2.0f * Q);
    const float invA0 = 1.0f / (1.0f + alpha);

    const float b = ((1.0f - cosw) * 0.5f) * gainComp * invA0;
    b0 = b;
    b1 = 2.0f * b;
    b2 = b;
    a1 = (-2.0f * cosw) * invA0;
    a2 = (1.0f - alpha) * invA0;
    active = true;
}

// ============================================================================
// SurfEngine Lifecycle & Lock-Free Bank Management
// ============================================================================

SurfEngine::SurfEngine() {
    prepare(EngineConfig{});
    resetAll(MidiStandard::GM);
}

SurfEngine::~SurfEngine() {
    activeSlot_.store(nullptr, std::memory_order_release);
    std::lock_guard<std::mutex> lock(loaderMutex_);
    retiredSlots_.clear();
    ownedActiveSlot_.reset();
}

void SurfEngine::prepare(const EngineConfig& config) {
    config_ = config;
    if (config_.sampleRate < 8000.0) config_.sampleRate = 44100.0;
    maxVoices_ = std::clamp<uint32_t>(config_.maxPolyphony, 1, kMaxVoicesHardLimit);
    config_.maxPolyphony = maxVoices_;
    masterGainLinear_ = decibelsToGain(config_.masterGainDb);
    killAllVoices();
}

void SurfEngine::swapBank(std::unique_ptr<SoundFontBank> newBank) {
    std::lock_guard<std::mutex> lock(loaderMutex_);

    auto newSlot = std::make_unique<BankSlot>();
    newSlot->bank = std::move(newBank);
    newSlot->gen  = nextGen_++;

    const BankSlot* rawNew = newSlot->bank ? newSlot.get() : nullptr;
    const uint64_t needGen = newSlot->gen;

    // Publish atomically to RT thread
    activeSlot_.store(rawNew, std::memory_order_release);

    // Move previous owned slot into retired queue (wait until RT observes needGen)
    if (ownedActiveSlot_) {
        retiredSlots_.push_back(RetiredSlot{ std::move(ownedActiveSlot_), needGen });
    }
    ownedActiveSlot_ = std::move(newSlot);

    // Opportunistically reclaim any already-safe retired slots
    const uint64_t ack = audioAckGen_.load(std::memory_order_acquire);
    auto it = std::remove_if(retiredSlots_.begin(), retiredSlots_.end(),
                             [ack](const RetiredSlot& r) { return ack >= r.needAckGen; });
    retiredSlots_.erase(it, retiredSlots_.end());
}

size_t SurfEngine::reclaimRetiredBanks() {
    std::lock_guard<std::mutex> lock(loaderMutex_);
    const uint64_t ack = audioAckGen_.load(std::memory_order_acquire);
    const size_t before = retiredSlots_.size();
    auto it = std::remove_if(retiredSlots_.begin(), retiredSlots_.end(),
                             [ack](const RetiredSlot& r) { return ack >= r.needAckGen; });
    retiredSlots_.erase(it, retiredSlots_.end());
    return before - retiredSlots_.size();
}

SurfEngine::LoadStatus SurfEngine::loadSoundFontFile(const std::string& path) {
    LoadStatus st;
    Sf2LoadResult res = Sf2Parser::loadFromFile(path);
    if (!res.ok()) {
        st.error = res.error;
        return st;
    }
    st.success     = true;
    st.loadedPath  = path;
    st.bankName    = res.bank->info.name.empty() ? path : res.bank->info.name;
    st.presetCount = static_cast<uint32_t>(res.bank->presets.size());
    swapBank(std::move(res.bank));
    return st;
}

SurfEngine::LoadStatus SurfEngine::loadDefaultSoundFont(const std::string& explicitPath,
                                                        const std::string& pluginDir) {
    LoadStatus st;
    const std::string found = BankResolver::findDefaultSoundFont(explicitPath, pluginDir);
    if (found.empty()) {
        st.error = std::string("Default SoundFont '") + BankResolver::kDefaultSoundFontFilename +
                   "' not found in search paths";
        return st;
    }
    return loadSoundFontFile(found);
}

void SurfEngine::syncBankOnAudioThread() noexcept {
    const BankSlot* published = activeSlot_.load(std::memory_order_acquire);
    if (published != audioSlot_) {
        killAllVoices();
        audioSlot_ = published;
        resolveAllChannelPresets();
    }
}

void SurfEngine::killAllVoices() noexcept {
    for (uint32_t i = 0; i < kMaxVoicesHardLimit; ++i) {
        voices_[i].active = false;
        voices_[i].region = nullptr;
        voices_[i].lastAmp = 0.0f;
    }
}

// ============================================================================
// Channel & Standard State
// ============================================================================

void SurfEngine::resetAll(MidiStandard standard) {
    syncBankOnAudioThread();
    killAllVoices();
    standard_ = standard;
    masterTuneCents_ = 0.0f;
    for (uint8_t ch = 0; ch < kNumChannels; ++ch) {
        channels_[ch].resetToDefault(ch);
    }
    resetDrumKeyParams();
    resolveAllChannelPresets();
}

void SurfEngine::setMidiStandard(MidiStandard standard) noexcept {
    syncBankOnAudioThread();
    standard_ = standard;
    resolveAllChannelPresets();
}

void SurfEngine::setMasterGainDb(float db) noexcept {
    config_.masterGainDb = std::clamp(db, -96.0f, 18.0f);
    masterGainLinear_ = decibelsToGain(config_.masterGainDb);
}

void SurfEngine::resolveChannelPreset(uint8_t ch) noexcept {
    ChannelState& c = channels_[ch & 0x0Fu];
    const SoundFontBank* bank = (audioSlot_ && audioSlot_->bank) ? audioSlot_->bank.get() : nullptr;
    c.resolution = resolver_.resolve(bank, standard_, c.isDrum, c.bankMsb, c.bankLsb, c.program);
}

void SurfEngine::resolveAllChannelPresets() noexcept {
    for (uint8_t ch = 0; ch < kNumChannels; ++ch) {
        resolveChannelPreset(ch);
    }
}

void SurfEngine::setChannelBankMsb(uint8_t ch, uint8_t msb) noexcept {
    channels_[ch & 0x0Fu].bankMsb = msb & 0x7Fu;
}

void SurfEngine::setChannelBankLsb(uint8_t ch, uint8_t lsb) noexcept {
    channels_[ch & 0x0Fu].bankLsb = lsb & 0x7Fu;
}

void SurfEngine::setChannelProgram(uint8_t ch, uint8_t program) noexcept {
    syncBankOnAudioThread();
    ChannelState& c = channels_[ch & 0x0Fu];
    c.program = program & 0x7Fu;
    resolveChannelPreset(ch);
}

void SurfEngine::setChannelDrumMode(uint8_t ch, bool isDrum) noexcept {
    syncBankOnAudioThread();
    ChannelState& c = channels_[ch & 0x0Fu];
    c.isDrum = isDrum;
    resolveChannelPreset(ch);
}

void SurfEngine::resetChannelControllers(uint8_t ch) noexcept {
    ChannelState& c = channels_[ch & 0x0Fu];
    c.expression = 1.0f;
    c.pitchBend = 0.0f;
    c.modWheel = 0.0f;
    c.sustainPedal = false;
    c.sostenutoPedal = false;
    c.softPedal = false;
    c.tvfCutoffOffsetCents = 0.0f;
    c.tvfResonanceOffsetCb = 0.0f;
    c.tvaAttackOffsetTc = 0.0f;
    c.tvaDecayOffsetTc = 0.0f;
    c.tvaReleaseOffsetTc = 0.0f;
    c.vibratoRateScale = 1.0f;
    c.vibratoDepthOffsetCents = 0.0f;
    c.vibratoDelayOffsetSec = 0.0f;

    // Release any sustained voices on this channel
    for (uint32_t i = 0; i < maxVoices_; ++i) {
        Voice& v = voices_[i];
        if (v.active && v.channel == (ch & 0x0Fu) && (v.sustainedByHold || v.sustainedBySostenuto)) {
            v.sustainedByHold = false;
            v.sustainedBySostenuto = false;
            v.releasing = true;
            v.volEnv.release();
            v.modEnv.release();
        }
    }
}

void SurfEngine::resetDrumKeyParams() noexcept {
    for (auto& dk : drumKeys_) {
        dk = DrumKeyParams{};
    }
}

void SurfEngine::setChannelVolume(uint8_t ch, float norm01) noexcept {
    channels_[ch & 0x0Fu].volume = std::clamp(norm01, 0.0f, 1.0f);
}

void SurfEngine::setChannelExpression(uint8_t ch, float norm01) noexcept {
    channels_[ch & 0x0Fu].expression = std::clamp(norm01, 0.0f, 1.0f);
}

void SurfEngine::setChannelPan(uint8_t ch, float panMinus1To1) noexcept {
    channels_[ch & 0x0Fu].pan = std::clamp(panMinus1To1, -1.0f, 1.0f);
}

void SurfEngine::setChannelPitchBend(uint8_t ch, float bendMinus1To1) noexcept {
    channels_[ch & 0x0Fu].pitchBend = std::clamp(bendMinus1To1, -1.0f, 1.0f);
}

void SurfEngine::setChannelPitchBendRange(uint8_t ch, float semitones) noexcept {
    channels_[ch & 0x0Fu].pitchBendRange = std::clamp(semitones, 0.0f, 24.0f);
}

void SurfEngine::setChannelModWheel(uint8_t ch, float norm01) noexcept {
    channels_[ch & 0x0Fu].modWheel = std::clamp(norm01, 0.0f, 1.0f);
}

void SurfEngine::setChannelModDepthRange(uint8_t ch, float cents) noexcept {
    channels_[ch & 0x0Fu].modDepthRangeCents = std::clamp(cents, 0.0f, 1200.0f);
}

void SurfEngine::setChannelSustain(uint8_t ch, bool down) noexcept {
    const uint8_t idx = ch & 0x0Fu;
    ChannelState& c = channels_[idx];
    const bool prev = c.sustainPedal;
    c.sustainPedal = down;
    if (prev && !down) {
        for (uint32_t i = 0; i < maxVoices_; ++i) {
            Voice& v = voices_[i];
            if (v.active && v.channel == idx && v.sustainedByHold) {
                v.sustainedByHold = false;
                if (!v.sustainedBySostenuto) {
                    v.releasing = true;
                    v.volEnv.release();
                    v.modEnv.release();
                }
            }
        }
    }
}

void SurfEngine::setChannelSostenuto(uint8_t ch, bool down) noexcept {
    const uint8_t idx = ch & 0x0Fu;
    ChannelState& c = channels_[idx];
    const bool prev = c.sostenutoPedal;
    c.sostenutoPedal = down;
    if (!prev && down) {
        // Latch currently held (non-releasing) voices
        for (uint32_t i = 0; i < maxVoices_; ++i) {
            Voice& v = voices_[i];
            if (v.active && v.channel == idx && !v.releasing) {
                v.sustainedBySostenuto = true;
            }
        }
    } else if (prev && !down) {
        for (uint32_t i = 0; i < maxVoices_; ++i) {
            Voice& v = voices_[i];
            if (v.active && v.channel == idx && v.sustainedBySostenuto) {
                v.sustainedBySostenuto = false;
                if (!v.sustainedByHold) {
                    v.releasing = true;
                    v.volEnv.release();
                    v.modEnv.release();
                }
            }
        }
    }
}

void SurfEngine::setChannelSoftPedal(uint8_t ch, bool down) noexcept {
    channels_[ch & 0x0Fu].softPedal = down;
}

void SurfEngine::setChannelReverbSend(uint8_t ch, float norm01) noexcept {
    channels_[ch & 0x0Fu].reverbSend = std::clamp(norm01, 0.0f, 1.0f);
}

void SurfEngine::setChannelChorusSend(uint8_t ch, float norm01) noexcept {
    channels_[ch & 0x0Fu].chorusSend = std::clamp(norm01, 0.0f, 1.0f);
}

void SurfEngine::setChannelVariationSend(uint8_t ch, float norm01) noexcept {
    channels_[ch & 0x0Fu].variationSend = std::clamp(norm01, 0.0f, 1.0f);
}

void SurfEngine::setChannelInsertionEfx(uint8_t ch, bool enabled) noexcept {
    channels_[ch & 0x0Fu].insertionEfx = enabled;
}

void SurfEngine::setChannelTvfCutoffOffset(uint8_t ch, float cents) noexcept {
    channels_[ch & 0x0Fu].tvfCutoffOffsetCents = std::clamp(cents, -9600.0f, 9600.0f);
}

void SurfEngine::setChannelTvfResonanceOffset(uint8_t ch, float cb) noexcept {
    channels_[ch & 0x0Fu].tvfResonanceOffsetCb = std::clamp(cb, -960.0f, 960.0f);
}

void SurfEngine::setChannelTvaOffsets(uint8_t ch, float attackTc, float decayTc, float releaseTc) noexcept {
    const uint8_t idx = ch & 0x0Fu;
    ChannelState& c = channels_[idx];
    c.tvaAttackOffsetTc  = std::clamp(attackTc, -4800.0f, 4800.0f);
    c.tvaDecayOffsetTc   = std::clamp(decayTc, -4800.0f, 4800.0f);
    c.tvaReleaseOffsetTc = std::clamp(releaseTc, -4800.0f, 4800.0f);

    // Apply updated release time immediately to active voices on this channel
    for (uint32_t i = 0; i < maxVoices_; ++i) {
        Voice& v = voices_[i];
        if (v.active && v.channel == idx && v.region) {
            v.volEnv.releaseSec = scaleTimeByTimecents(v.region->volEnv.releaseSec,
                                                       c.tvaReleaseOffsetTc, 0.002f, 60.0f);
        }
    }
}

void SurfEngine::setChannelVibratoOffsets(uint8_t ch, float rateScale, float depthCents, float delaySec) noexcept {
    ChannelState& c = channels_[ch & 0x0Fu];
    c.vibratoRateScale        = std::clamp(rateScale, 0.1f, 4.0f);
    c.vibratoDepthOffsetCents = std::clamp(depthCents, -600.0f, 600.0f);
    c.vibratoDelayOffsetSec   = std::clamp(delaySec, -5.0f, 10.0f);
}

void SurfEngine::setChannelTuning(uint8_t ch, int8_t coarseSemitones, float fineCents) noexcept {
    ChannelState& c = channels_[ch & 0x0Fu];
    c.coarseTuneSemitones = std::clamp<int8_t>(coarseSemitones, -24, 24);
    c.fineTuneCents       = std::clamp(fineCents, -100.0f, 100.0f);
}

void SurfEngine::setChannelScaleTuning(uint8_t ch, uint8_t noteClass, float cents) noexcept {
    channels_[ch & 0x0Fu].scaleTuningCents[noteClass % 12] = std::clamp(cents, -64.0f, 63.0f);
}

void SurfEngine::setChannelMute(uint8_t ch, bool mute) noexcept {
    channels_[ch & 0x0Fu].mute = mute;
}

void SurfEngine::setChannelSolo(uint8_t ch, bool solo) noexcept {
    channels_[ch & 0x0Fu].solo = solo;
}

// ============================================================================
// Voice Allocation, Exclusive Class, NoteOn / NoteOff
// ============================================================================

SurfEngine::Voice* SurfEngine::allocateVoice(uint8_t ch, uint8_t key, bool isDrum) noexcept {
    // 1. Free slot first
    for (uint32_t i = 0; i < maxVoices_; ++i) {
        if (!voices_[i].active) {
            return &voices_[i];
        }
    }

    // 2. Smart voice stealing: score each candidate (lower score = preferred victim)
    Voice* victim = &voices_[0];
    float bestScore = 1.0e9f;

    for (uint32_t i = 0; i < maxVoices_; ++i) {
        Voice& v = voices_[i];
        float score = v.lastAmp * 100.0f;

        // Strongly prefer already-releasing voices
        if (v.releasing || v.volEnv.stage == EnvStage::Release || v.volEnv.stage == EnvStage::FastRelease) {
            score -= 500.0f;
        }
        // Prefer stealing duplicate same-channel same-key voice
        if (v.channel == ch && v.key == key) {
            score -= 200.0f;
        }
        // Slight protection for drum kick/snare (keys 35..40) unless incoming is also drum
        if (v.isDrum && !isDrum && v.key >= 35 && v.key <= 40) {
            score += 60.0f;
        }
        // Older voices get slightly lower score
        const float ageBonus = static_cast<float>(voiceOrderCounter_ - v.startOrder) * 0.05f;
        score -= std::min(ageBonus, 50.0f);

        if (score < bestScore) {
            bestScore = score;
            victim = &v;
        }
    }

    ++voicesStolen_;
    return victim;
}

void SurfEngine::startVoice(Voice& v, const Sf2Region& region, uint8_t ch, uint8_t key, uint8_t velocity) noexcept {
    const ChannelState& c = channels_[ch];
    const bool drum = c.isDrum ||
                      (standard_ == MidiStandard::XG && (c.bankMsb == 126 || c.bankMsb == 127)) ||
                      (standard_ == MidiStandard::GS && c.bankMsb == 120);

    // Choke any active voices in the same exclusiveClass on the same channel (e.g. Hi-Hat)
    if (region.exclusiveClass != 0) {
        for (uint32_t i = 0; i < maxVoices_; ++i) {
            Voice& other = voices_[i];
            if (other.active && &other != &v &&
                other.channel == ch &&
                other.exclusiveClass == region.exclusiveClass) {
                other.releasing = true;
                other.sustainedByHold = false;
                other.sustainedBySostenuto = false;
                other.volEnv.fastRelease(0.005f);
            }
        }
    }

    const uint8_t effKey = (region.fixedKey >= 0) ? static_cast<uint8_t>(region.fixedKey) : key;
    const uint8_t effVel = (region.fixedVelocity >= 0) ? static_cast<uint8_t>(region.fixedVelocity) : velocity;

    v.active = true;
    v.releasing = false;
    v.sustainedByHold = false;
    v.sustainedBySostenuto = false;
    v.isDrum = drum;
    v.channel = ch;
    v.key = key;
    v.velocity = effVel;
    v.exclusiveClass = region.exclusiveClass;
    v.startOrder = ++voiceOrderCounter_;
    v.region = &region;

    v.samplePos = static_cast<double>(region.sampleStart);

    // Base pitch ratio from region root key, scaleTuning, coarse/fine tune, pitchCorrection
    const double keyCents = static_cast<double>(static_cast<int>(effKey) - static_cast<int>(region.pitchKeyCenter)) *
                            static_cast<double>(region.scaleTuning);
    const double regionCents = keyCents +
                               static_cast<double>(region.coarseTune) * 100.0 +
                               static_cast<double>(region.fineTune) +
                               static_cast<double>(region.pitchCorrection);
    v.basePitchRatio = (static_cast<double>(region.sampleRate) / config_.sampleRate) *
                       std::pow(2.0, regionCents / 1200.0);

    // Velocity gain (SF2 concave curve) + SF2 initialAttenuation with FluidSynth/MuseScore 0.4 scale
    float velNorm = static_cast<float>(effVel) / 127.0f;
    if (c.softPedal) velNorm *= 0.75f;
    const float velGain = velNorm * velNorm;
    const float attenDb = -(region.attenuationCb * 0.1f) * config_.attenuationScale;
    v.noteBaseGain = velGain * decibelsToGain(attenDb);

    // Trigger envelopes
    v.volEnv.trigger(region.volEnv, effKey,
                     c.tvaAttackOffsetTc, c.tvaDecayOffsetTc, c.tvaReleaseOffsetTc, true);
    v.modEnv.trigger(region.modEnv, effKey, 0.0f, 0.0f, 0.0f, false);

    v.modLfoTimer = 0.0f;
    v.modLfoPhase = 0.0f;
    v.vibLfoTimer = 0.0f;
    v.vibLfoPhase = 0.0f;

    v.lpf.reset();
    v.lastAmp = v.noteBaseGain;
}

void SurfEngine::noteOn(uint8_t ch, uint8_t key, uint8_t velocity) noexcept {
    syncBankOnAudioThread();
    ch &= 0x0Fu;
    key &= 0x7Fu;
    velocity &= 0x7Fu;

    if (velocity == 0) {
        noteOff(ch, key);
        return;
    }

    const SoundFontBank* bank = (audioSlot_ && audioSlot_->bank) ? audioSlot_->bank.get() : nullptr;
    if (!bank) return;

    ChannelState& c = channels_[ch];
    if (!c.resolution.valid()) {
        resolveChannelPreset(ch);
        if (!c.resolution.valid()) return;
    }

    const Sf2Preset& preset = bank->presets[static_cast<size_t>(c.resolution.presetIndex)];
    const bool drum = c.isDrum ||
                      (standard_ == MidiStandard::XG && (c.bankMsb == 126 || c.bankMsb == 127)) ||
                      (standard_ == MidiStandard::GS && c.bankMsb == 120);

    int matched = 0;
    for (const auto& region : preset.regions) {
        if (key >= region.loKey && key <= region.hiKey &&
            velocity >= region.loVel && velocity <= region.hiVel) {
            ++matched;
            Voice* v = allocateVoice(ch, key, drum);
            if (v) {
                startVoice(*v, region, ch, key, velocity);
            }
        }
    }

    // Per-key fallback for drum kits that lack a zone for this key (some
    // SF2 drum presets are silent placeholders): borrow the Standard Kit
    // zone for the same key so the part still sounds (and pans) instead of
    // dropping the note entirely.
    if (matched == 0 && drum && audioSlot_ &&
        !(c.resolution.resolvedBank == 128 && c.resolution.resolvedProgram == 0)) {
        if (stdKitGen_ != audioSlot_->gen) {
            stdKitGen_ = audioSlot_->gen;
            auto r = resolver_.resolve(bank, standard_, true, 0, 0, 0);
            stdKitPresetIdx_ = r.valid() ? r.presetIndex : -1;
        }
        if (stdKitPresetIdx_ >= 0 &&
            stdKitPresetIdx_ != c.resolution.presetIndex) {
            const Sf2Preset& stdPreset = bank->presets[static_cast<size_t>(stdKitPresetIdx_)];
            for (const auto& region : stdPreset.regions) {
                if (key >= region.loKey && key <= region.hiKey &&
                    velocity >= region.loVel && velocity <= region.hiVel) {
                    Voice* v = allocateVoice(ch, key, drum);
                    if (v) {
                        startVoice(*v, region, ch, key, velocity);
                    }
                }
            }
        }
    }
}

void SurfEngine::noteOff(uint8_t ch, uint8_t key) noexcept {
    syncBankOnAudioThread();
    ch &= 0x0Fu;
    key &= 0x7Fu;
    const ChannelState& c = channels_[ch];

    for (uint32_t i = 0; i < maxVoices_; ++i) {
        Voice& v = voices_[i];
        if (!v.active || v.channel != ch || v.key != key || v.releasing) continue;

        if (v.isDrum && !drumKeys_[key].rxNoteOff) {
            // Percussion key configured to ignore NoteOff (one-shot)
            continue;
        }

        const bool holdActive = c.sustainPedal && !(v.isDrum && c.drumHoldIgnore);
        if (holdActive) {
            v.sustainedByHold = true;
            continue;
        }
        if (v.sustainedBySostenuto) {
            continue;
        }

        v.releasing = true;
        v.volEnv.release();
        v.modEnv.release();
    }
}

void SurfEngine::allNotesOff(uint8_t ch) noexcept {
    ch &= 0x0Fu;
    for (uint32_t i = 0; i < maxVoices_; ++i) {
        Voice& v = voices_[i];
        if (v.active && v.channel == ch) {
            v.sustainedByHold = false;
            v.sustainedBySostenuto = false;
            v.releasing = true;
            v.volEnv.release();
            v.modEnv.release();
        }
    }
}

void SurfEngine::allSoundOff(uint8_t ch) noexcept {
    ch &= 0x0Fu;
    for (uint32_t i = 0; i < maxVoices_; ++i) {
        Voice& v = voices_[i];
        if (v.active && v.channel == ch) {
            v.sustainedByHold = false;
            v.sustainedBySostenuto = false;
            v.releasing = true;
            v.volEnv.fastRelease(0.005f);
        }
    }
}

void SurfEngine::allSoundOffGlobal() noexcept {
    for (uint32_t i = 0; i < maxVoices_; ++i) {
        Voice& v = voices_[i];
        if (v.active) {
            v.sustainedByHold = false;
            v.sustainedBySostenuto = false;
            v.releasing = true;
            v.volEnv.fastRelease(0.005f);
        }
    }
}

// ============================================================================
// Sample Interpolation & Multi-Bus Rendering
// ============================================================================

float SurfEngine::readSample(const float* samples, const Sf2Region& r, double pos) const noexcept {
    const int64_t i0 = static_cast<int64_t>(pos);
    const float frac = static_cast<float>(pos - static_cast<double>(i0));

    const int64_t start = static_cast<int64_t>(r.sampleStart);
    const int64_t end   = static_cast<int64_t>(r.sampleEnd);
    const int64_t lStart = static_cast<int64_t>(r.loopStart);
    const int64_t lEnd   = static_cast<int64_t>(r.loopEnd);
    const bool looped = (r.sampleMode != SampleMode::NoLoop) && (lEnd > lStart);

    auto fetch = [&](int64_t idx) noexcept -> float {
        if (looped && i0 >= lStart) {
            const int64_t len = lEnd - lStart;
            while (idx >= lEnd) idx -= len;
            while (idx < lStart) idx += len;
        } else {
            if (idx < start) idx = start;
            if (idx >= end) idx = end - 1;
        }
        return samples[idx];
    };

    if (config_.interpMode == InterpMode::Linear) {
        const float y0 = fetch(i0);
        const float y1 = fetch(i0 + 1);
        return y0 + (y1 - y0) * frac;
    }

    // 4-point Cubic Hermite (Catmull-Rom)
    const float ym1 = fetch(i0 - 1);
    const float y0  = fetch(i0);
    const float y1  = fetch(i0 + 1);
    const float y2  = fetch(i0 + 2);

    const float c0 = y0;
    const float c1 = 0.5f * (y1 - ym1);
    const float c2 = ym1 - 2.5f * y0 + 2.0f * y1 - 0.5f * y2;
    const float c3 = 0.5f * (y2 - ym1) + 1.5f * (y0 - y1);
    return ((c3 * frac + c2) * frac + c1) * frac + c0;
}

void SurfEngine::renderBlock(const AudioBusBlock& buses, uint32_t numFrames, bool clearBuffers) noexcept {
    syncBankOnAudioThread();

    auto clearIf = [&](float* p) noexcept {
        if (clearBuffers && p && numFrames > 0) {
            std::memset(p, 0, sizeof(float) * numFrames);
        }
    };
    clearIf(buses.dryL);
    clearIf(buses.dryR);
    clearIf(buses.revL);
    clearIf(buses.revR);
    clearIf(buses.choL);
    clearIf(buses.choR);
    clearIf(buses.varL);
    clearIf(buses.varR);
    clearIf(buses.insL);
    clearIf(buses.insR);

    for (auto& c : channels_) {
        c.peakL = 0.0f;
        c.peakR = 0.0f;
    }

    const SoundFontBank* bank = (audioSlot_ && audioSlot_->bank) ? audioSlot_->bank.get() : nullptr;
    if (!bank || numFrames == 0) {
        audioAckGen_.store(audioSlot_ ? audioSlot_->gen : 0, std::memory_order_release);
        return;
    }

    bool anySolo = false;
    for (const auto& c : channels_) {
        if (c.solo) { anySolo = true; break; }
    }

    const float* samples = bank->samples.data();
    const float sr = static_cast<float>(config_.sampleRate);
    const float invSr = 1.0f / sr;

    for (uint32_t vi = 0; vi < maxVoices_; ++vi) {
        Voice& v = voices_[vi];
        if (!v.active || !v.region) continue;

        const Sf2Region& r = *v.region;
        ChannelState& c = channels_[v.channel];
        const bool audible = !c.mute && (!anySolo || c.solo);
        const DrumKeyParams* dk = v.isDrum ? &drumKeys_[v.key] : nullptr;

        // Channel volume & expression (MIDI concave curve: x^2 is standard GM/GS/XG)
        const float chVol = c.volume * c.expression;
        const float chGain = (chVol * chVol) * (dk ? dk->level : 1.0f) * masterGainLinear_;

        // Equal-power pan
        float chanPan = c.pan;
        if (dk && dk->pan != -128) {
            chanPan = std::clamp(static_cast<float>(dk->pan) / 64.0f, -1.0f, 1.0f);
        }
        // Channel (CC10) pan acts as the part position: at extremes it must
        // reach hard L/R even for stereo-linked SF2 regions whose own pans
        // are +-1 (additive law left the opposite region audible at centre).
        // At centre the region/kit balance is preserved unchanged.
        const float regionPan = std::clamp(r.pan * 2.0f, -1.0f, 1.0f);
        const float totalPan = std::clamp(chanPan + regionPan * (1.0f - std::fabs(chanPan)), -1.0f, 1.0f);
        const float panAngle = (totalPan * 0.5f + 0.5f) * kHalfPi;
        const float panL = std::cos(panAngle);
        const float panR = std::sin(panAngle);

        // Send amounts
        const float revSend = (dk && dk->reverbSend >= 0.0f)
                                  ? dk->reverbSend
                                  : std::clamp(r.reverbSend + c.reverbSend, 0.0f, 1.0f);
        const float choSend = (dk && dk->chorusSend >= 0.0f)
                                  ? dk->chorusSend
                                  : std::clamp(r.chorusSend + c.chorusSend, 0.0f, 1.0f);
        const float varSend = (dk && dk->variationSend >= 0.0f)
                                  ? dk->variationSend
                                  : std::clamp(c.variationSend, 0.0f, 1.0f);

        const bool useInsBus = c.insertionEfx && buses.insL && buses.insR;
        float* targetDryL = useInsBus ? buses.insL : buses.dryL;
        float* targetDryR = useInsBus ? buses.insR : buses.dryR;

        // Static per-block pitch cents from channel + drum key + scale tuning
        float blockPitchCents = masterTuneCents_ +
                                static_cast<float>(c.coarseTuneSemitones) * 100.0f +
                                c.fineTuneCents +
                                c.pitchBend * c.pitchBendRange * 100.0f +
                                c.scaleTuningCents[v.key % 12];
        if (dk) {
            blockPitchCents += static_cast<float>(dk->pitchCoarseSemitones) * 100.0f +
                               static_cast<float>(dk->pitchFineCents);
        }

        const bool loopActive = (r.sampleMode == SampleMode::ContinuousLoop) ||
                                (r.sampleMode == SampleMode::LoopUntilRelease && !v.releasing);
        const double loopStartD = static_cast<double>(r.loopStart);
        const double loopEndD   = static_cast<double>(r.loopEnd);
        const double loopLenD   = loopEndD - loopStartD;
        const double sampleEndD = static_cast<double>(r.sampleEnd);

        uint32_t offset = 0;
        while (offset < numFrames && v.active) {
            const uint32_t chunk = std::min<uint32_t>(kControlBlockSize, numFrames - offset);
            const float dtChunk = static_cast<float>(chunk) * invSr;

            // Advance LFOs at control rate
            float modLfoVal = 0.0f;
            v.modLfoTimer += dtChunk;
            if (v.modLfoTimer >= r.modLfoDelaySec) {
                v.modLfoPhase += r.modLfoFreqHz * dtChunk;
                if (v.modLfoPhase >= 1.0f) v.modLfoPhase -= std::floor(v.modLfoPhase);
                modLfoVal = std::sin(v.modLfoPhase * kTwoPi);
            }

            float vibLfoVal = 0.0f;
            const float effVibDelay = std::max(0.0f, r.vibLfoDelaySec + c.vibratoDelayOffsetSec);
            v.vibLfoTimer += dtChunk;
            if (v.vibLfoTimer >= effVibDelay) {
                const float effVibFreq = r.vibLfoFreqHz * c.vibratoRateScale;
                v.vibLfoPhase += effVibFreq * dtChunk;
                if (v.vibLfoPhase >= 1.0f) v.vibLfoPhase -= std::floor(v.vibLfoPhase);
                vibLfoVal = std::sin(v.vibLfoPhase * kTwoPi);
            }

            // Advance Modulation Envelope at control rate
            const float modEnvVal = v.modEnv.advance(dtChunk);

            // Pitch modulation
            const float totalVibCents = r.vibLfoToPitchCents +
                                        c.modWheel * c.modDepthRangeCents +
                                        c.vibratoDepthOffsetCents;
            const float dynPitchCents = blockPitchCents +
                                        modLfoVal * r.modLfoToPitchCents +
                                        vibLfoVal * totalVibCents +
                                        modEnvVal * r.modEnvToPitchCents;
            const double step = v.basePitchRatio * std::pow(2.0, static_cast<double>(dynPitchCents) / 1200.0);

            // Filter cutoff & resonance modulation (TVF offsets applied immediately!)
            const float fcCents = r.initialFilterFcCents +
                                  modEnvVal * r.modEnvToFilterCents +
                                  modLfoVal * r.modLfoToFilterCents +
                                  c.tvfCutoffOffsetCents +
                                  (dk ? dk->tvfCutoffOffsetCents : 0.0f);
            const float qCb = r.initialFilterQCb +
                              c.tvfResonanceOffsetCb +
                              (dk ? dk->tvfResonanceOffsetCb : 0.0f);
            v.lpf.setCoeffs(centsToHertz(fcCents), qCb, sr);

            // Tremolo (Mod LFO -> Volume)
            const float tremGain = (r.modLfoToVolumeCb != 0.0f)
                                       ? decibelsToGain(modLfoVal * r.modLfoToVolumeCb * 0.1f)
                                       : 1.0f;

            // Volume envelope ramp over this control sub-block
            const float envStart = v.volEnv.level;
            const float envEnd   = v.volEnv.advance(dtChunk);
            const float envSlope = (envEnd - envStart) / static_cast<float>(chunk);

            const float baseScale = v.noteBaseGain * chGain * tremGain;
            float env = envStart;

            for (uint32_t i = 0; i < chunk; ++i) {
                if (v.samplePos >= sampleEndD) {
                    v.active = false;
                    break;
                }

                float s = readSample(samples, r, v.samplePos);
                s = v.lpf.process(s);

                const float amp = s * env * baseScale;
                env += envSlope;

                if (audible) {
                    const float outL = amp * panL;
                    const float outR = amp * panR;
                    const uint32_t idx = offset + i;

                    if (targetDryL && targetDryR) {
                        targetDryL[idx] += outL;
                        targetDryR[idx] += outR;
                    }
                    if (!useInsBus) {
                        if (buses.revL && buses.revR && revSend > 0.0001f) {
                            buses.revL[idx] += outL * revSend;
                            buses.revR[idx] += outR * revSend;
                        }
                        if (buses.choL && buses.choR && choSend > 0.0001f) {
                            buses.choL[idx] += outL * choSend;
                            buses.choR[idx] += outR * choSend;
                        }
                        if (buses.varL && buses.varR && varSend > 0.0001f) {
                            buses.varL[idx] += outL * varSend;
                            buses.varR[idx] += outR * varSend;
                        }
                    }

                    const float absL = std::fabs(outL);
                    const float absR = std::fabs(outR);
                    if (absL > c.peakL) c.peakL = absL;
                    if (absR > c.peakR) c.peakR = absR;
                }

                v.samplePos += step;
                if (loopActive && loopLenD > 0.0 && v.samplePos >= loopEndD) {
                    v.samplePos -= loopLenD * std::floor((v.samplePos - loopStartD) / loopLenD);
                }
            }

            v.lastAmp = std::fabs(envEnd * baseScale);
            if (v.volEnv.finished()) {
                v.active = false;
            }

            offset += chunk;
        }
    }

    // Acknowledge observed bank generation after block finishes (epoch reclamation)
    audioAckGen_.store(audioSlot_ ? audioSlot_->gen : 0, std::memory_order_release);
}

void SurfEngine::renderStereo(float* outL, float* outR, uint32_t numFrames, bool clearBuffers) noexcept {
    AudioBusBlock buses{};
    buses.dryL = outL;
    buses.dryR = outR;
    renderBlock(buses, numFrames, clearBuffers);
}

// ============================================================================
// Diagnostics & UI Readouts
// ============================================================================

uint32_t SurfEngine::activeVoiceCount() const noexcept {
    uint32_t count = 0;
    for (uint32_t i = 0; i < maxVoices_; ++i) {
        if (voices_[i].active) ++count;
    }
    return count;
}

const SoundFontBank* SurfEngine::currentAudioBank() const noexcept {
    return (audioSlot_ && audioSlot_->bank) ? audioSlot_->bank.get() : nullptr;
}

std::string SurfEngine::activeBankName() const {
    std::lock_guard<std::mutex> lock(loaderMutex_);
    if (ownedActiveSlot_ && ownedActiveSlot_->bank) {
        if (!ownedActiveSlot_->bank->info.name.empty()) {
            return ownedActiveSlot_->bank->info.name;
        }
        return ownedActiveSlot_->bank->info.sourcePath;
    }
    return "<No SoundFont>";
}

std::string SurfEngine::activeBankPath() const {
    std::lock_guard<std::mutex> lock(loaderMutex_);
    if (ownedActiveSlot_ && ownedActiveSlot_->bank) {
        return ownedActiveSlot_->bank->info.sourcePath;
    }
    return {};
}

const char* SurfEngine::channelPresetName(uint8_t ch) const noexcept {
    const ChannelState& c = channels_[ch & 0x0Fu];
    const SoundFontBank* bank = currentAudioBank();
    // Read presetIndex ONCE and bounds-check: the audio thread updates
    // resolution during playback (program/bank changes, GS reset), so a
    // second read could observe a torn/out-of-range index here.
    const int32_t idx = c.resolution.presetIndex;
    if (!bank || idx < 0 || static_cast<size_t>(idx) >= bank->presets.size()) return "---";
    return bank->presets[static_cast<size_t>(idx)].name.c_str();
}

} // namespace surfgm
