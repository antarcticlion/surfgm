// SURFGM_R1 ("表" / Surface) - Phase 1: SoundFont 2.01 Parser Implementation
// License: MIT
#include "sf2_parser.hpp"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <limits>

namespace surfgm {
namespace {

inline uint16_t readU16LE(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

inline int16_t readI16LE(const uint8_t* p) noexcept {
    return static_cast<int16_t>(readU16LE(p));
}

inline uint32_t readU32LE(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

inline std::string readFixedString(const uint8_t* p, size_t maxLen) {
    size_t len = 0;
    while (len < maxLen && p[len] != '\0') ++len;
    while (len > 0 && (p[len - 1] == ' ' || p[len - 1] == '\r' || p[len - 1] == '\n')) --len;
    return std::string(reinterpret_cast<const char*>(p), len);
}

inline bool fourccEq(const uint8_t* p, const char id[4]) noexcept {
    return p[0] == static_cast<uint8_t>(id[0]) &&
           p[1] == static_cast<uint8_t>(id[1]) &&
           p[2] == static_cast<uint8_t>(id[2]) &&
           p[3] == static_cast<uint8_t>(id[3]);
}

struct ChunkView {
    const uint8_t* data = nullptr;
    uint32_t size = 0;
};

struct RawPhdr {
    std::string name;
    uint16_t preset = 0;
    uint16_t bank = 0;
    uint16_t bagNdx = 0;
};

struct RawBag {
    uint16_t genNdx = 0;
    uint16_t modNdx = 0;
};

struct RawGen {
    uint16_t oper = 0;
    int16_t amount = 0;
    uint8_t lo() const noexcept { return static_cast<uint8_t>(static_cast<uint16_t>(amount) & 0xFFu); }
    uint8_t hi() const noexcept { return static_cast<uint8_t>((static_cast<uint16_t>(amount) >> 8) & 0xFFu); }
    uint16_t u16() const noexcept { return static_cast<uint16_t>(amount); }
};

struct RawInst {
    std::string name;
    uint16_t bagNdx = 0;
};

struct RawShdr {
    std::string name;
    uint32_t start = 0;
    uint32_t end = 0;
    uint32_t startLoop = 0;
    uint32_t endLoop = 0;
    uint32_t sampleRate = 44100;
    uint8_t originalPitch = 60;
    int8_t pitchCorrection = 0;
    uint16_t sampleLink = 0;
    uint16_t sampleType = 1;
};

// Raw generator accumulator (SF2.01 defaults)
struct GenAccum {
    int32_t startAddrsOffset           = 0;
    int32_t endAddrsOffset             = 0;
    int32_t startloopAddrsOffset       = 0;
    int32_t endloopAddrsOffset         = 0;
    int32_t startAddrsCoarseOffset     = 0;
    int32_t endAddrsCoarseOffset       = 0;
    int32_t startloopAddrsCoarseOffset = 0;
    int32_t endloopAddrsCoarseOffset   = 0;

    int32_t modLfoToPitch      = 0;
    int32_t vibLfoToPitch      = 0;
    int32_t modEnvToPitch      = 0;
    int32_t initialFilterFc    = 13500;
    int32_t initialFilterQ     = 0;
    int32_t modLfoToFilterFc   = 0;
    int32_t modEnvToFilterFc   = 0;
    int32_t modLfoToVolume     = 0;
    int32_t chorusEffectsSend  = 0;
    int32_t reverbEffectsSend  = 0;
    int32_t pan                = 0;

    int32_t delayModLFO        = -12000;
    int32_t freqModLFO         = 0;
    int32_t delayVibLFO        = -12000;
    int32_t freqVibLFO         = 0;

    int32_t delayModEnv        = -12000;
    int32_t attackModEnv       = -12000;
    int32_t holdModEnv         = -12000;
    int32_t decayModEnv        = -12000;
    int32_t sustainModEnv      = 0;
    int32_t releaseModEnv      = -12000;
    int32_t keynumToModEnvHold = 0;
    int32_t keynumToModEnvDecay= 0;

    int32_t delayVolEnv        = -12000;
    int32_t attackVolEnv       = -12000;
    int32_t holdVolEnv         = -12000;
    int32_t decayVolEnv        = -12000;
    int32_t sustainVolEnv      = 0;
    int32_t releaseVolEnv      = -12000;
    int32_t keynumToVolEnvHold = 0;
    int32_t keynumToVolEnvDecay= 0;

    uint8_t loKey = 0;
    uint8_t hiKey = 127;
    uint8_t loVel = 0;
    uint8_t hiVel = 127;

    int32_t fixedKey           = -1;
    int32_t fixedVelocity      = -1;
    int32_t initialAttenuation = 0;
    int32_t coarseTune         = 0;
    int32_t fineTune           = 0;
    int32_t sampleModes        = 0;
    int32_t scaleTuning        = 100;
    int32_t exclusiveClass     = 0;
    int32_t overridingRootKey  = -1;

    int32_t instrumentIndex    = -1;
    int32_t sampleIndex        = -1;
};

// Preset-level delta (zeros for additive generators, full range for key/vel)
struct PresetGenDelta {
    int32_t modLfoToPitch      = 0;
    int32_t vibLfoToPitch      = 0;
    int32_t modEnvToPitch      = 0;
    int32_t initialFilterFc    = 0;
    int32_t initialFilterQ     = 0;
    int32_t modLfoToFilterFc   = 0;
    int32_t modEnvToFilterFc   = 0;
    int32_t modLfoToVolume     = 0;
    int32_t chorusEffectsSend  = 0;
    int32_t reverbEffectsSend  = 0;
    int32_t pan                = 0;

    int32_t delayModLFO        = 0;
    int32_t freqModLFO         = 0;
    int32_t delayVibLFO        = 0;
    int32_t freqVibLFO         = 0;

    int32_t delayModEnv        = 0;
    int32_t attackModEnv       = 0;
    int32_t holdModEnv         = 0;
    int32_t decayModEnv        = 0;
    int32_t sustainModEnv      = 0;
    int32_t releaseModEnv      = 0;
    int32_t keynumToModEnvHold = 0;
    int32_t keynumToModEnvDecay= 0;

    int32_t delayVolEnv        = 0;
    int32_t attackVolEnv       = 0;
    int32_t holdVolEnv         = 0;
    int32_t decayVolEnv        = 0;
    int32_t sustainVolEnv      = 0;
    int32_t releaseVolEnv      = 0;
    int32_t keynumToVolEnvHold = 0;
    int32_t keynumToVolEnvDecay= 0;

    uint8_t loKey = 0;
    uint8_t hiKey = 127;
    uint8_t loVel = 0;
    uint8_t hiVel = 127;

    int32_t initialAttenuation = 0;
    int32_t coarseTune         = 0;
    int32_t fineTune           = 0;
    int32_t scaleTuning        = 0;

    int32_t instrumentIndex    = -1;
};

void applyInstGen(GenAccum& g, const RawGen& rg) noexcept {
    switch (static_cast<Sf2Gen>(rg.oper)) {
        case Sf2Gen::StartAddrsOffset:           g.startAddrsOffset = rg.amount; break;
        case Sf2Gen::EndAddrsOffset:             g.endAddrsOffset = rg.amount; break;
        case Sf2Gen::StartloopAddrsOffset:       g.startloopAddrsOffset = rg.amount; break;
        case Sf2Gen::EndloopAddrsOffset:         g.endloopAddrsOffset = rg.amount; break;
        case Sf2Gen::StartAddrsCoarseOffset:     g.startAddrsCoarseOffset = rg.amount; break;
        case Sf2Gen::EndAddrsCoarseOffset:       g.endAddrsCoarseOffset = rg.amount; break;
        case Sf2Gen::StartloopAddrsCoarseOffset: g.startloopAddrsCoarseOffset = rg.amount; break;
        case Sf2Gen::EndloopAddrsCoarseOffset:   g.endloopAddrsCoarseOffset = rg.amount; break;
        case Sf2Gen::ModLfoToPitch:              g.modLfoToPitch = rg.amount; break;
        case Sf2Gen::VibLfoToPitch:              g.vibLfoToPitch = rg.amount; break;
        case Sf2Gen::ModEnvToPitch:              g.modEnvToPitch = rg.amount; break;
        case Sf2Gen::InitialFilterFc:            g.initialFilterFc = rg.amount; break;
        case Sf2Gen::InitialFilterQ:             g.initialFilterQ = rg.amount; break;
        case Sf2Gen::ModLfoToFilterFc:           g.modLfoToFilterFc = rg.amount; break;
        case Sf2Gen::ModEnvToFilterFc:           g.modEnvToFilterFc = rg.amount; break;
        case Sf2Gen::ModLfoToVolume:             g.modLfoToVolume = rg.amount; break;
        case Sf2Gen::ChorusEffectsSend:          g.chorusEffectsSend = rg.amount; break;
        case Sf2Gen::ReverbEffectsSend:          g.reverbEffectsSend = rg.amount; break;
        case Sf2Gen::Pan:                        g.pan = rg.amount; break;
        case Sf2Gen::DelayModLFO:                g.delayModLFO = rg.amount; break;
        case Sf2Gen::FreqModLFO:                 g.freqModLFO = rg.amount; break;
        case Sf2Gen::DelayVibLFO:                g.delayVibLFO = rg.amount; break;
        case Sf2Gen::FreqVibLFO:                 g.freqVibLFO = rg.amount; break;
        case Sf2Gen::DelayModEnv:                g.delayModEnv = rg.amount; break;
        case Sf2Gen::AttackModEnv:               g.attackModEnv = rg.amount; break;
        case Sf2Gen::HoldModEnv:                 g.holdModEnv = rg.amount; break;
        case Sf2Gen::DecayModEnv:                g.decayModEnv = rg.amount; break;
        case Sf2Gen::SustainModEnv:              g.sustainModEnv = rg.amount; break;
        case Sf2Gen::ReleaseModEnv:              g.releaseModEnv = rg.amount; break;
        case Sf2Gen::KeynumToModEnvHold:         g.keynumToModEnvHold = rg.amount; break;
        case Sf2Gen::KeynumToModEnvDecay:        g.keynumToModEnvDecay = rg.amount; break;
        case Sf2Gen::DelayVolEnv:                g.delayVolEnv = rg.amount; break;
        case Sf2Gen::AttackVolEnv:               g.attackVolEnv = rg.amount; break;
        case Sf2Gen::HoldVolEnv:                 g.holdVolEnv = rg.amount; break;
        case Sf2Gen::DecayVolEnv:                g.decayVolEnv = rg.amount; break;
        case Sf2Gen::SustainVolEnv:              g.sustainVolEnv = rg.amount; break;
        case Sf2Gen::ReleaseVolEnv:              g.releaseVolEnv = rg.amount; break;
        case Sf2Gen::KeynumToVolEnvHold:         g.keynumToVolEnvHold = rg.amount; break;
        case Sf2Gen::KeynumToVolEnvDecay:        g.keynumToVolEnvDecay = rg.amount; break;
        case Sf2Gen::KeyRange:                   g.loKey = rg.lo(); g.hiKey = rg.hi(); break;
        case Sf2Gen::VelRange:                   g.loVel = rg.lo(); g.hiVel = rg.hi(); break;
        case Sf2Gen::Keynum:                     g.fixedKey = rg.amount; break;
        case Sf2Gen::Velocity:                   g.fixedVelocity = rg.amount; break;
        case Sf2Gen::InitialAttenuation:         g.initialAttenuation = rg.amount; break;
        case Sf2Gen::CoarseTune:                 g.coarseTune = rg.amount; break;
        case Sf2Gen::FineTune:                   g.fineTune = rg.amount; break;
        case Sf2Gen::SampleID:                   g.sampleIndex = static_cast<int32_t>(rg.u16()); break;
        case Sf2Gen::SampleModes:                g.sampleModes = rg.amount; break;
        case Sf2Gen::ScaleTuning:                g.scaleTuning = rg.amount; break;
        case Sf2Gen::ExclusiveClass:             g.exclusiveClass = rg.u16(); break;
        case Sf2Gen::OverridingRootKey:          g.overridingRootKey = rg.amount; break;
        default: break;
    }
}

void applyPresetGen(PresetGenDelta& d, const RawGen& rg) noexcept {
    switch (static_cast<Sf2Gen>(rg.oper)) {
        case Sf2Gen::ModLfoToPitch:       d.modLfoToPitch = rg.amount; break;
        case Sf2Gen::VibLfoToPitch:       d.vibLfoToPitch = rg.amount; break;
        case Sf2Gen::ModEnvToPitch:       d.modEnvToPitch = rg.amount; break;
        case Sf2Gen::InitialFilterFc:     d.initialFilterFc = rg.amount; break;
        case Sf2Gen::InitialFilterQ:      d.initialFilterQ = rg.amount; break;
        case Sf2Gen::ModLfoToFilterFc:    d.modLfoToFilterFc = rg.amount; break;
        case Sf2Gen::ModEnvToFilterFc:    d.modEnvToFilterFc = rg.amount; break;
        case Sf2Gen::ModLfoToVolume:      d.modLfoToVolume = rg.amount; break;
        case Sf2Gen::ChorusEffectsSend:   d.chorusEffectsSend = rg.amount; break;
        case Sf2Gen::ReverbEffectsSend:   d.reverbEffectsSend = rg.amount; break;
        case Sf2Gen::Pan:                 d.pan = rg.amount; break;
        case Sf2Gen::DelayModLFO:         d.delayModLFO = rg.amount; break;
        case Sf2Gen::FreqModLFO:          d.freqModLFO = rg.amount; break;
        case Sf2Gen::DelayVibLFO:         d.delayVibLFO = rg.amount; break;
        case Sf2Gen::FreqVibLFO:          d.freqVibLFO = rg.amount; break;
        case Sf2Gen::DelayModEnv:         d.delayModEnv = rg.amount; break;
        case Sf2Gen::AttackModEnv:        d.attackModEnv = rg.amount; break;
        case Sf2Gen::HoldModEnv:          d.holdModEnv = rg.amount; break;
        case Sf2Gen::DecayModEnv:         d.decayModEnv = rg.amount; break;
        case Sf2Gen::SustainModEnv:       d.sustainModEnv = rg.amount; break;
        case Sf2Gen::ReleaseModEnv:       d.releaseModEnv = rg.amount; break;
        case Sf2Gen::KeynumToModEnvHold:  d.keynumToModEnvHold = rg.amount; break;
        case Sf2Gen::KeynumToModEnvDecay: d.keynumToModEnvDecay = rg.amount; break;
        case Sf2Gen::DelayVolEnv:         d.delayVolEnv = rg.amount; break;
        case Sf2Gen::AttackVolEnv:        d.attackVolEnv = rg.amount; break;
        case Sf2Gen::HoldVolEnv:          d.holdVolEnv = rg.amount; break;
        case Sf2Gen::DecayVolEnv:         d.decayVolEnv = rg.amount; break;
        case Sf2Gen::SustainVolEnv:       d.sustainVolEnv = rg.amount; break;
        case Sf2Gen::ReleaseVolEnv:       d.releaseVolEnv = rg.amount; break;
        case Sf2Gen::KeynumToVolEnvHold:  d.keynumToVolEnvHold = rg.amount; break;
        case Sf2Gen::KeynumToVolEnvDecay: d.keynumToVolEnvDecay = rg.amount; break;
        case Sf2Gen::Instrument:          d.instrumentIndex = static_cast<int32_t>(rg.u16()); break;
        case Sf2Gen::KeyRange:            d.loKey = rg.lo(); d.hiKey = rg.hi(); break;
        case Sf2Gen::VelRange:            d.loVel = rg.lo(); d.hiVel = rg.hi(); break;
        case Sf2Gen::InitialAttenuation:  d.initialAttenuation = rg.amount; break;
        case Sf2Gen::CoarseTune:          d.coarseTune = rg.amount; break;
        case Sf2Gen::FineTune:            d.fineTune = rg.amount; break;
        case Sf2Gen::ScaleTuning:         d.scaleTuning = rg.amount; break;
        default: break;
    }
}

bool buildRegion(const GenAccum& ig, const PresetGenDelta& pg,
                 const RawShdr& shdr, uint32_t totalSamples,
                 Sf2Region& out) noexcept {
    // Intersect key & velocity ranges
    uint8_t loKey = std::max(ig.loKey, pg.loKey);
    uint8_t hiKey = std::min(ig.hiKey, pg.hiKey);
    uint8_t loVel = std::max(ig.loVel, pg.loVel);
    uint8_t hiVel = std::min(ig.hiVel, pg.hiVel);
    if (loKey > hiKey || loVel > hiVel) return false;

    // Sample boundaries with coarse + fine offsets
    int64_t start = static_cast<int64_t>(shdr.start) +
                    ig.startAddrsOffset + static_cast<int64_t>(ig.startAddrsCoarseOffset) * 32768;
    int64_t end   = static_cast<int64_t>(shdr.end) +
                    ig.endAddrsOffset + static_cast<int64_t>(ig.endAddrsCoarseOffset) * 32768;
    int64_t loopS = static_cast<int64_t>(shdr.startLoop) +
                    ig.startloopAddrsOffset + static_cast<int64_t>(ig.startloopAddrsCoarseOffset) * 32768;
    int64_t loopE = static_cast<int64_t>(shdr.endLoop) +
                    ig.endloopAddrsOffset + static_cast<int64_t>(ig.endloopAddrsCoarseOffset) * 32768;

    start = std::clamp<int64_t>(start, 0, totalSamples);
    end   = std::clamp<int64_t>(end, 0, totalSamples);
    if (end <= start) return false;

    loopS = std::clamp<int64_t>(loopS, start, end);
    loopE = std::clamp<int64_t>(loopE, start, end);

    out.loKey = loKey;
    out.hiKey = hiKey;
    out.loVel = loVel;
    out.hiVel = hiVel;

    out.sampleStart = static_cast<uint32_t>(start);
    out.sampleEnd   = static_cast<uint32_t>(end);
    out.loopStart   = static_cast<uint32_t>(loopS);
    out.loopEnd     = static_cast<uint32_t>(loopE);
    out.sampleRate  = (shdr.sampleRate > 0) ? shdr.sampleRate : 44100;
    out.sampleType  = shdr.sampleType;

    int32_t smode = ig.sampleModes & 3;
    if (smode == 1 && loopE > loopS) {
        out.sampleMode = SampleMode::ContinuousLoop;
    } else if (smode == 3 && loopE > loopS) {
        out.sampleMode = SampleMode::LoopUntilRelease;
    } else {
        out.sampleMode = SampleMode::NoLoop;
    }

    // Pitch
    if (ig.overridingRootKey >= 0 && ig.overridingRootKey <= 127) {
        out.pitchKeyCenter = static_cast<uint8_t>(ig.overridingRootKey);
    } else {
        out.pitchKeyCenter = (shdr.originalPitch <= 127) ? shdr.originalPitch : 60;
    }
    out.pitchCorrection = shdr.pitchCorrection;
    out.coarseTune      = static_cast<int16_t>(std::clamp(ig.coarseTune + pg.coarseTune, -120, 120));
    out.fineTune        = static_cast<int16_t>(std::clamp(ig.fineTune + pg.fineTune, -99, 99));
    out.scaleTuning     = static_cast<int16_t>(std::clamp(ig.scaleTuning + pg.scaleTuning, 0, 1200));
    out.fixedKey        = (ig.fixedKey >= 0 && ig.fixedKey <= 127) ? static_cast<int8_t>(ig.fixedKey) : -1;
    out.fixedVelocity   = (ig.fixedVelocity >= 0 && ig.fixedVelocity <= 127) ? static_cast<int8_t>(ig.fixedVelocity) : -1;

    // Gain / Pan / Sends
    int32_t atten = std::clamp(ig.initialAttenuation + pg.initialAttenuation, 0, 1440);
    out.attenuationCb = static_cast<float>(atten);

    int32_t panVal = std::clamp(ig.pan + pg.pan, -500, 500);
    out.pan = static_cast<float>(panVal) * 0.001f; // -0.5 .. +0.5

    int32_t revVal = std::clamp(ig.reverbEffectsSend + pg.reverbEffectsSend, 0, 1000);
    int32_t choVal = std::clamp(ig.chorusEffectsSend + pg.chorusEffectsSend, 0, 1000);
    out.reverbSend = static_cast<float>(revVal) * 0.001f;
    out.chorusSend = static_cast<float>(choVal) * 0.001f;

    out.exclusiveClass = static_cast<uint16_t>(std::clamp(ig.exclusiveClass, 0, 127));

    // Filter
    int32_t fc = std::clamp(ig.initialFilterFc + pg.initialFilterFc, 1500, 13500);
    int32_t fq = std::clamp(ig.initialFilterQ + pg.initialFilterQ, 0, 960);
    out.initialFilterFcCents = static_cast<float>(fc);
    out.initialFilterQCb     = static_cast<float>(fq);

    // Volume Envelope
    auto clampTc = [](int32_t v) { return static_cast<float>(std::clamp(v, -12000, 8000)); };
    out.volEnv.delaySec   = timecentsToSeconds(clampTc(ig.delayVolEnv + pg.delayVolEnv));
    out.volEnv.attackSec  = timecentsToSeconds(clampTc(ig.attackVolEnv + pg.attackVolEnv));
    out.volEnv.holdSec    = timecentsToSeconds(clampTc(ig.holdVolEnv + pg.holdVolEnv));
    out.volEnv.decaySec   = timecentsToSeconds(clampTc(ig.decayVolEnv + pg.decayVolEnv));
    out.volEnv.releaseSec = std::max(0.002f, timecentsToSeconds(clampTc(ig.releaseVolEnv + pg.releaseVolEnv)));
    float volSustCb       = static_cast<float>(std::clamp(ig.sustainVolEnv + pg.sustainVolEnv, 0, 1440));
    out.volEnv.sustainCb  = volSustCb;
    out.volEnv.sustain    = (volSustCb >= 1000.0f) ? 0.0f : decibelsToGain(-volSustCb * 0.1f);
    out.volEnv.keynumToHold  = static_cast<float>(std::clamp(ig.keynumToVolEnvHold + pg.keynumToVolEnvHold, -1200, 1200));
    out.volEnv.keynumToDecay = static_cast<float>(std::clamp(ig.keynumToVolEnvDecay + pg.keynumToVolEnvDecay, -1200, 1200));

    // Modulation Envelope
    out.modEnv.delaySec   = timecentsToSeconds(clampTc(ig.delayModEnv + pg.delayModEnv));
    out.modEnv.attackSec  = timecentsToSeconds(clampTc(ig.attackModEnv + pg.attackModEnv));
    out.modEnv.holdSec    = timecentsToSeconds(clampTc(ig.holdModEnv + pg.holdModEnv));
    out.modEnv.decaySec   = timecentsToSeconds(clampTc(ig.decayModEnv + pg.decayModEnv));
    out.modEnv.releaseSec = std::max(0.002f, timecentsToSeconds(clampTc(ig.releaseModEnv + pg.releaseModEnv)));
    float modSust         = static_cast<float>(std::clamp(ig.sustainModEnv + pg.sustainModEnv, 0, 1000));
    out.modEnv.sustainCb  = modSust;
    out.modEnv.sustain    = 1.0f - (modSust * 0.001f);
    out.modEnv.keynumToHold  = static_cast<float>(std::clamp(ig.keynumToModEnvHold + pg.keynumToModEnvHold, -1200, 1200));
    out.modEnv.keynumToDecay = static_cast<float>(std::clamp(ig.keynumToModEnvDecay + pg.keynumToModEnvDecay, -1200, 1200));

    // LFOs
    out.modLfoDelaySec = timecentsToSeconds(clampTc(ig.delayModLFO + pg.delayModLFO));
    out.modLfoFreqHz   = centsToHertz(static_cast<float>(std::clamp(ig.freqModLFO + pg.freqModLFO, -16000, 4500)));
    out.vibLfoDelaySec = timecentsToSeconds(clampTc(ig.delayVibLFO + pg.delayVibLFO));
    out.vibLfoFreqHz   = centsToHertz(static_cast<float>(std::clamp(ig.freqVibLFO + pg.freqVibLFO, -16000, 4500)));

    // Modulation routing
    out.modLfoToPitchCents  = static_cast<float>(std::clamp(ig.modLfoToPitch + pg.modLfoToPitch, -12000, 12000));
    out.vibLfoToPitchCents  = static_cast<float>(std::clamp(ig.vibLfoToPitch + pg.vibLfoToPitch, -12000, 12000));
    out.modEnvToPitchCents  = static_cast<float>(std::clamp(ig.modEnvToPitch + pg.modEnvToPitch, -12000, 12000));
    out.modLfoToFilterCents = static_cast<float>(std::clamp(ig.modLfoToFilterFc + pg.modLfoToFilterFc, -12000, 12000));
    out.modEnvToFilterCents = static_cast<float>(std::clamp(ig.modEnvToFilterFc + pg.modEnvToFilterFc, -12000, 12000));
    out.modLfoToVolumeCb    = static_cast<float>(std::clamp(ig.modLfoToVolume + pg.modLfoToVolume, -960, 960));

    return true;
}

} // namespace

Sf2LoadResult Sf2Parser::loadFromFile(const std::string& path) {
    Sf2LoadResult res;
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) {
        res.error = "Failed to open SoundFont file: " + path;
        return res;
    }
    const std::streamsize fileSize = ifs.tellg();
    if (fileSize <= 12) {
        res.error = "SoundFont file too small or unreadable: " + path;
        return res;
    }
    ifs.seekg(0, std::ios::beg);
    std::vector<uint8_t> buffer(static_cast<size_t>(fileSize));
    if (!ifs.read(reinterpret_cast<char*>(buffer.data()), fileSize)) {
        res.error = "Failed to read SoundFont file: " + path;
        return res;
    }
    return loadFromMemory(buffer.data(), buffer.size(), path);
}

Sf2LoadResult Sf2Parser::loadFromMemory(const uint8_t* data, size_t size,
                                        const std::string& sourceLabel) {
    Sf2LoadResult res;
    if (!data || size < 12) {
        res.error = "Invalid SF2 buffer (too small)";
        return res;
    }
    if (!fourccEq(data, "RIFF") || !fourccEq(data + 8, "sfbk")) {
        res.error = "Not a valid RIFF sfbk SoundFont 2 file";
        return res;
    }

    const uint32_t riffSize = readU32LE(data + 4);
    const size_t riffEnd = std::min<size_t>(size, static_cast<size_t>(riffSize) + 8);

    ChunkView smplChunk{}, sm24Chunk{};
    ChunkView phdrChunk{}, pbagChunk{}, pgenChunk{};
    ChunkView instChunk{}, ibagChunk{}, igenChunk{};
    ChunkView shdrChunk{};

    auto bank = std::make_unique<SoundFontBank>();
    bank->info.sourcePath = sourceLabel;

    // Walk top-level LIST chunks inside RIFF sfbk
    size_t pos = 12;
    while (pos + 8 <= riffEnd) {
        const uint8_t* id = data + pos;
        const uint32_t ckSize = readU32LE(data + pos + 4);
        const size_t ckStart = pos + 8;
        const size_t ckEnd = std::min<size_t>(riffEnd, ckStart + ckSize);
        const size_t nextPos = ckStart + ckSize + (ckSize & 1u);

        if (fourccEq(id, "LIST") && ckStart + 4 <= ckEnd) {
            const uint8_t* listType = data + ckStart;
            size_t subPos = ckStart + 4;
            while (subPos + 8 <= ckEnd) {
                const uint8_t* subId = data + subPos;
                const uint32_t subSize = readU32LE(data + subPos + 4);
                const size_t subDataStart = subPos + 8;
                const size_t subDataEnd = std::min<size_t>(ckEnd, subDataStart + subSize);
                const uint32_t availSize = static_cast<uint32_t>(subDataEnd - subDataStart);
                const size_t nextSub = subDataStart + subSize + (subSize & 1u);

                if (fourccEq(listType, "INFO")) {
                    if (fourccEq(subId, "INAM")) bank->info.name = readFixedString(data + subDataStart, availSize);
                    else if (fourccEq(subId, "isng")) bank->info.engine = readFixedString(data + subDataStart, availSize);
                    else if (fourccEq(subId, "IENG")) bank->info.author = readFixedString(data + subDataStart, availSize);
                    else if (fourccEq(subId, "ICOP")) bank->info.copyright = readFixedString(data + subDataStart, availSize);
                    else if (fourccEq(subId, "ISFT")) bank->info.software = readFixedString(data + subDataStart, availSize);
                } else if (fourccEq(listType, "sdta")) {
                    if (fourccEq(subId, "smpl")) smplChunk = { data + subDataStart, availSize };
                    else if (fourccEq(subId, "sm24")) sm24Chunk = { data + subDataStart, availSize };
                } else if (fourccEq(listType, "pdta")) {
                    if (fourccEq(subId, "phdr")) phdrChunk = { data + subDataStart, availSize };
                    else if (fourccEq(subId, "pbag")) pbagChunk = { data + subDataStart, availSize };
                    else if (fourccEq(subId, "pgen")) pgenChunk = { data + subDataStart, availSize };
                    else if (fourccEq(subId, "inst")) instChunk = { data + subDataStart, availSize };
                    else if (fourccEq(subId, "ibag")) ibagChunk = { data + subDataStart, availSize };
                    else if (fourccEq(subId, "igen")) igenChunk = { data + subDataStart, availSize };
                    else if (fourccEq(subId, "shdr")) shdrChunk = { data + subDataStart, availSize };
                }

                if (nextSub <= subPos) break;
                subPos = nextSub;
            }
        }

        if (nextPos <= pos) break;
        pos = nextPos;
    }

    if (!smplChunk.data || smplChunk.size < 2) {
        res.error = "Missing or empty 'smpl' sample data chunk";
        return res;
    }
    if (!phdrChunk.data || !pbagChunk.data || !pgenChunk.data ||
        !instChunk.data || !ibagChunk.data || !igenChunk.data || !shdrChunk.data) {
        res.error = "Missing required 'pdta' sub-chunks in SF2 file";
        return res;
    }

    // 1. Decode PCM sample data (16-bit smpl + optional 8-bit sm24 for 24-bit precision)
    const uint32_t numSamples = smplChunk.size / 2;
    const bool hasSm24 = (sm24Chunk.data != nullptr && sm24Chunk.size >= numSamples);
    bank->samples.resize(numSamples);
    if (hasSm24) {
        constexpr float kInv24 = 1.0f / 8388608.0f;
        for (uint32_t i = 0; i < numSamples; ++i) {
            int32_t hi16 = readI16LE(smplChunk.data + i * 2);
            int32_t s24 = (hi16 << 8) | static_cast<int32_t>(sm24Chunk.data[i]);
            bank->samples[i] = static_cast<float>(s24) * kInv24;
        }
    } else {
        constexpr float kInv16 = 1.0f / 32768.0f;
        for (uint32_t i = 0; i < numSamples; ++i) {
            bank->samples[i] = static_cast<float>(readI16LE(smplChunk.data + i * 2)) * kInv16;
        }
    }

    // 2. Parse raw pdta tables
    const size_t nPhdr = phdrChunk.size / 38;
    const size_t nPbag = pbagChunk.size / 4;
    const size_t nPgen = pgenChunk.size / 4;
    const size_t nInst = instChunk.size / 22;
    const size_t nIbag = ibagChunk.size / 4;
    const size_t nIgen = igenChunk.size / 4;
    const size_t nShdr = shdrChunk.size / 46;

    if (nPhdr < 2 || nInst < 2 || nShdr < 2) {
        res.error = "SF2 contains no presets, instruments, or samples";
        return res;
    }

    std::vector<RawPhdr> phdrs(nPhdr);
    for (size_t i = 0; i < nPhdr; ++i) {
        const uint8_t* p = phdrChunk.data + i * 38;
        phdrs[i].name   = readFixedString(p, 20);
        phdrs[i].preset = readU16LE(p + 20);
        phdrs[i].bank   = readU16LE(p + 22);
        phdrs[i].bagNdx = readU16LE(p + 24);
    }

    std::vector<RawBag> pbags(nPbag);
    for (size_t i = 0; i < nPbag; ++i) {
        const uint8_t* p = pbagChunk.data + i * 4;
        pbags[i].genNdx = readU16LE(p);
        pbags[i].modNdx = readU16LE(p + 2);
    }

    std::vector<RawGen> pgens(nPgen);
    for (size_t i = 0; i < nPgen; ++i) {
        const uint8_t* p = pgenChunk.data + i * 4;
        pgens[i].oper   = readU16LE(p);
        pgens[i].amount = readI16LE(p + 2);
    }

    std::vector<RawInst> insts(nInst);
    for (size_t i = 0; i < nInst; ++i) {
        const uint8_t* p = instChunk.data + i * 22;
        insts[i].name   = readFixedString(p, 20);
        insts[i].bagNdx = readU16LE(p + 20);
    }

    std::vector<RawBag> ibags(nIbag);
    for (size_t i = 0; i < nIbag; ++i) {
        const uint8_t* p = ibagChunk.data + i * 4;
        ibags[i].genNdx = readU16LE(p);
        ibags[i].modNdx = readU16LE(p + 2);
    }

    std::vector<RawGen> igens(nIgen);
    for (size_t i = 0; i < nIgen; ++i) {
        const uint8_t* p = igenChunk.data + i * 4;
        igens[i].oper   = readU16LE(p);
        igens[i].amount = readI16LE(p + 2);
    }

    std::vector<RawShdr> shdrs(nShdr);
    for (size_t i = 0; i < nShdr; ++i) {
        const uint8_t* p = shdrChunk.data + i * 46;
        shdrs[i].name            = readFixedString(p, 20);
        shdrs[i].start           = readU32LE(p + 20);
        shdrs[i].end             = readU32LE(p + 24);
        shdrs[i].startLoop       = readU32LE(p + 28);
        shdrs[i].endLoop         = readU32LE(p + 32);
        shdrs[i].sampleRate      = readU32LE(p + 36);
        shdrs[i].originalPitch   = p[40];
        shdrs[i].pitchCorrection = static_cast<int8_t>(p[41]);
        shdrs[i].sampleLink      = readU16LE(p + 42);
        shdrs[i].sampleType      = readU16LE(p + 44);
    }

    // 3. Pre-expand each Instrument's zones (applying global zone inheritance)
    const size_t validInstCount = nInst - 1; // last is EOI
    const size_t validShdrCount = nShdr - 1; // last is EOS
    std::vector<std::vector<GenAccum>> instZones(validInstCount);

    for (size_t ii = 0; ii < validInstCount; ++ii) {
        uint16_t bagStart = insts[ii].bagNdx;
        uint16_t bagEnd   = insts[ii + 1].bagNdx;
        if (bagStart >= nIbag || bagEnd > nIbag || bagStart >= bagEnd) continue;

        GenAccum globalGen{};
        bool hasGlobal = false;

        for (uint16_t bi = bagStart; bi < bagEnd; ++bi) {
            uint16_t genStart = ibags[bi].genNdx;
            uint16_t genEnd   = (static_cast<size_t>(bi + 1) < nIbag) ? ibags[bi + 1].genNdx : static_cast<uint16_t>(nIgen);
            if (genStart > nIgen || genEnd > nIgen || genStart > genEnd) continue;

            // Check if this zone terminates with SampleID
            bool hasSample = false;
            for (uint16_t gi = genStart; gi < genEnd; ++gi) {
                if (igens[gi].oper == static_cast<uint16_t>(Sf2Gen::SampleID)) {
                    hasSample = true;
                    break;
                }
            }

            if (bi == bagStart && !hasSample) {
                for (uint16_t gi = genStart; gi < genEnd; ++gi) {
                    applyInstGen(globalGen, igens[gi]);
                }
                hasGlobal = true;
                continue;
            }
            if (!hasSample) continue;

            GenAccum localGen = hasGlobal ? globalGen : GenAccum{};
            for (uint16_t gi = genStart; gi < genEnd; ++gi) {
                applyInstGen(localGen, igens[gi]);
                if (igens[gi].oper == static_cast<uint16_t>(Sf2Gen::SampleID)) break;
            }
            if (localGen.sampleIndex >= 0 && static_cast<size_t>(localGen.sampleIndex) < validShdrCount) {
                instZones[ii].push_back(localGen);
            }
        }
    }

    // 4. Expand Presets (ignoring EOP terminal record)
    const size_t validPresetCount = nPhdr - 1;
    bank->presets.reserve(validPresetCount);

    for (size_t pi = 0; pi < validPresetCount; ++pi) {
        uint16_t bagStart = phdrs[pi].bagNdx;
        uint16_t bagEnd   = phdrs[pi + 1].bagNdx;
        if (bagStart >= nPbag || bagEnd > nPbag || bagStart >= bagEnd) continue;

        Sf2Preset preset;
        preset.name    = phdrs[pi].name;
        preset.bank    = phdrs[pi].bank;
        preset.program = phdrs[pi].preset;

        PresetGenDelta globalDelta{};
        bool hasGlobal = false;

        for (uint16_t bi = bagStart; bi < bagEnd; ++bi) {
            uint16_t genStart = pbags[bi].genNdx;
            uint16_t genEnd   = (static_cast<size_t>(bi + 1) < nPbag) ? pbags[bi + 1].genNdx : static_cast<uint16_t>(nPgen);
            if (genStart > nPgen || genEnd > nPgen || genStart > genEnd) continue;

            bool hasInst = false;
            for (uint16_t gi = genStart; gi < genEnd; ++gi) {
                if (pgens[gi].oper == static_cast<uint16_t>(Sf2Gen::Instrument)) {
                    hasInst = true;
                    break;
                }
            }

            if (bi == bagStart && !hasInst) {
                for (uint16_t gi = genStart; gi < genEnd; ++gi) {
                    applyPresetGen(globalDelta, pgens[gi]);
                }
                hasGlobal = true;
                continue;
            }
            if (!hasInst) continue;

            PresetGenDelta localDelta = hasGlobal ? globalDelta : PresetGenDelta{};
            for (uint16_t gi = genStart; gi < genEnd; ++gi) {
                applyPresetGen(localDelta, pgens[gi]);
                if (pgens[gi].oper == static_cast<uint16_t>(Sf2Gen::Instrument)) break;
            }

            if (localDelta.instrumentIndex < 0 ||
                static_cast<size_t>(localDelta.instrumentIndex) >= validInstCount) {
                continue;
            }

            const auto& izones = instZones[static_cast<size_t>(localDelta.instrumentIndex)];
            for (const auto& iz : izones) {
                const auto& shdr = shdrs[static_cast<size_t>(iz.sampleIndex)];
                // Skip ROM samples (bit 15 set in sampleType)
                if ((shdr.sampleType & 0x8000u) != 0) continue;

                Sf2Region region{};
                if (buildRegion(iz, localDelta, shdr, numSamples, region)) {
                    preset.regions.push_back(region);
                }
            }
        }

        if (!preset.regions.empty()) {
            const int32_t idx = static_cast<int32_t>(bank->presets.size());
            const uint32_t key = SoundFontBank::makeKey(preset.bank, preset.program);
            // Keep first occurrence if duplicate (bank, program) exists in SF2
            bank->presetIndexMap.emplace(key, idx);
            bank->presets.push_back(std::move(preset));
        }
    }

    if (bank->presets.empty()) {
        res.error = "No playable presets found in SF2 file";
        return res;
    }

    res.bank = std::move(bank);
    return res;
}

} // namespace surfgm
