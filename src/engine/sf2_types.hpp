// SURFGM_R1 ("表" / Surface) - Phase 1: SoundFont 2.01 Core Data Types
// License: MIT
#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace surfgm {

// SF2.01 Generator IDs (SoundFont 2.01 Specification, Section 8.1.2)
enum class Sf2Gen : uint16_t {
    StartAddrsOffset           = 0,
    EndAddrsOffset             = 1,
    StartloopAddrsOffset       = 2,
    EndloopAddrsOffset         = 3,
    StartAddrsCoarseOffset     = 4,
    ModLfoToPitch              = 5,
    VibLfoToPitch              = 6,
    ModEnvToPitch              = 7,
    InitialFilterFc            = 8,
    InitialFilterQ             = 9,
    ModLfoToFilterFc           = 10,
    ModEnvToFilterFc           = 11,
    EndAddrsCoarseOffset       = 12,
    ModLfoToVolume             = 13,
    ChorusEffectsSend          = 15,
    ReverbEffectsSend          = 16,
    Pan                        = 17,
    DelayModLFO                = 21,
    FreqModLFO                 = 22,
    DelayVibLFO                = 23,
    FreqVibLFO                 = 24,
    DelayModEnv                = 25,
    AttackModEnv               = 26,
    HoldModEnv                 = 27,
    DecayModEnv                = 28,
    SustainModEnv              = 29,
    ReleaseModEnv              = 30,
    KeynumToModEnvHold         = 31,
    KeynumToModEnvDecay        = 32,
    DelayVolEnv                = 33,
    AttackVolEnv               = 34,
    HoldVolEnv                 = 35,
    DecayVolEnv                = 36,
    SustainVolEnv              = 37,
    ReleaseVolEnv              = 38,
    KeynumToVolEnvHold         = 39,
    KeynumToVolEnvDecay        = 40,
    Instrument                 = 41,
    KeyRange                   = 43,
    VelRange                   = 44,
    StartloopAddrsCoarseOffset = 45,
    Keynum                     = 46,
    Velocity                   = 47,
    InitialAttenuation         = 48,
    EndloopAddrsCoarseOffset   = 50,
    CoarseTune                 = 51,
    FineTune                   = 52,
    SampleID                   = 53,
    SampleModes                = 54,
    ScaleTuning                = 56,
    ExclusiveClass             = 57,
    OverridingRootKey          = 58,
    EndOper                    = 60
};

enum class SampleMode : uint8_t {
    NoLoop          = 0,
    ContinuousLoop  = 1,
    LoopUntilRelease = 3
};

enum class SampleType : uint16_t {
    MonoSample   = 1,
    RightSample  = 2,
    LeftSample   = 4,
    LinkedSample = 8
};

struct EnvelopeParams {
    float delaySec   = 0.0f;
    float attackSec  = 0.001f;
    float holdSec    = 0.0f;
    float decaySec   = 0.001f;
    float sustain    = 1.0f;   // 0..1 (linear for ModEnv, gain-level for VolEnv or dB-atten)
    float sustainCb  = 0.0f;   // 0..1440 cB attenuation for VolEnv
    float releaseSec = 0.01f;
    float keynumToHold  = 0.0f; // timecents per key
    float keynumToDecay = 0.0f; // timecents per key
};

struct Sf2Region {
    // Key / Velocity selection ranges
    uint8_t loKey = 0;
    uint8_t hiKey = 127;
    uint8_t loVel = 0;
    uint8_t hiVel = 127;

    // Sample boundaries (indices into SoundFontBank::samples)
    uint32_t sampleStart = 0;
    uint32_t sampleEnd   = 0;
    uint32_t loopStart   = 0;
    uint32_t loopEnd     = 0;
    uint32_t sampleRate  = 44100;

    SampleMode sampleMode = SampleMode::NoLoop;
    uint16_t sampleType   = 1; // Mono/Left/Right/Linked

    // Pitch
    uint8_t pitchKeyCenter = 60;
    int8_t  pitchCorrection = 0; // cents from shdr
    int16_t coarseTune      = 0; // semitones
    int16_t fineTune        = 0; // cents
    int16_t scaleTuning     = 100; // cents per semitone (default 100)
    int8_t  fixedKey        = -1;  // gen 46 (-1 = unset)
    int8_t  fixedVelocity   = -1;  // gen 47 (-1 = unset)

    // Gain / Pan / Effects sends
    float attenuationCb = 0.0f;  // 0..1440 centibels
    float pan           = 0.0f;  // -0.5 (left) .. +0.5 (right)
    float reverbSend    = 0.0f;  // 0.0 .. 1.0 (from 0..1000 tenths of %)
    float chorusSend    = 0.0f;  // 0.0 .. 1.0 (from 0..1000 tenths of %)

    // Exclusive class (e.g. Hi-Hat choke group; 0 = none)
    uint16_t exclusiveClass = 0;

    // Low-pass filter (SF2 initialFilterFc in absolute cents, initialFilterQ in cB)
    float initialFilterFcCents = 13500.0f; // ~19912 Hz (open)
    float initialFilterQCb     = 0.0f;     // 0..960 cB

    // Envelopes
    EnvelopeParams volEnv{};
    EnvelopeParams modEnv{};

    // LFOs
    float modLfoDelaySec = 0.0f;
    float modLfoFreqHz   = 8.176f;
    float vibLfoDelaySec = 0.0f;
    float vibLfoFreqHz   = 8.176f;

    // Modulation routing amounts
    float modLfoToPitchCents  = 0.0f;
    float vibLfoToPitchCents  = 0.0f;
    float modEnvToPitchCents  = 0.0f;
    float modLfoToFilterCents = 0.0f;
    float modEnvToFilterCents = 0.0f;
    float modLfoToVolumeCb    = 0.0f;
};

struct Sf2Preset {
    std::string name;
    uint16_t bank    = 0;
    uint16_t program = 0;
    std::vector<Sf2Region> regions;
};

struct SoundFontInfo {
    std::string name;
    std::string engine;
    std::string author;
    std::string copyright;
    std::string software;
    std::string sourcePath;
};

// Immutable parsed SoundFont bank (safe to read concurrently from RT thread)
struct SoundFontBank {
    SoundFontInfo info;
    std::vector<float> samples;      // Normalized PCM [-1.0, +1.0]
    std::vector<Sf2Preset> presets;  // All parsed presets

    // Fast O(1) lookup: key = (uint32_t(bank) << 16) | program -> index in presets
    std::unordered_map<uint32_t, int32_t> presetIndexMap;

    static constexpr uint32_t makeKey(uint16_t bank, uint16_t program) noexcept {
        return (static_cast<uint32_t>(bank) << 16) | static_cast<uint32_t>(program);
    }

    int32_t findPresetIndex(uint16_t bank, uint16_t program) const noexcept {
        auto it = presetIndexMap.find(makeKey(bank, program));
        return (it != presetIndexMap.end()) ? it->second : -1;
    }

    bool empty() const noexcept {
        return presets.empty() || samples.empty();
    }
};

// Utility conversion helpers (SF2.01 specification)
inline float timecentsToSeconds(float tc) noexcept {
    if (tc <= -12000.0f) return 0.0f;
    if (tc > 8000.0f) tc = 8000.0f;
    // 2^(tc / 1200)
    return std::pow(2.0f, tc / 1200.0f);
}

inline float centsToHertz(float cents) noexcept {
    // 8.1757989156 * 2^(cents / 1200)
    return 8.1757989156f * std::pow(2.0f, cents / 1200.0f);
}

inline float decibelsToGain(float db) noexcept {
    if (db <= -100.0f) return 0.0f;
    return std::pow(10.0f, db * 0.05f);
}

} // namespace surfgm
