// SURFGM_R1 ("表" / Surface) - Phase 4: VST3 Parameter IDs, State Format & Inspector ABI
// License: MIT
#pragma once

#include "../dsp/synth_pipeline.hpp"
#include "vst3_abi.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>

namespace surfgm::vst3 {

// Unique VST3 Class ID for SURFGM_R1 ("表" / Surface) Single-Component Instrument
inline constexpr TUID kSurfProcessorUID =
    SURF_VST3_UID(0x53555246u, 0x474D5231u, 0xA8C419E2u, 0x00000001u);

// Optional extension interface for Phase 5 GUI & Phase 4 Headless Host Inspection
class ISurfInspector : public FUnknown {
public:
    virtual MidiStandard     SURF_VST3_API getActiveStandard() const noexcept = 0;
    virtual uint32_t         SURF_VST3_API getActiveVoiceCount() const noexcept = 0;
    virtual LcdSnapshot      SURF_VST3_API getLcdSnapshot() const noexcept = 0;
    virtual ChannelState     SURF_VST3_API getChannelState(uint8_t ch) const noexcept = 0;
    virtual SystemEffectState SURF_VST3_API getEffectState() const noexcept = 0;
    virtual MasterMeters     SURF_VST3_API getMasterMeters() const noexcept = 0;
    virtual ProtocolStats    SURF_VST3_API getProtocolStats() const noexcept = 0;
    virtual tresult          SURF_VST3_API loadSoundFontPath(const char* utf8Path) noexcept = 0;
    virtual tresult          SURF_VST3_API getLoadedSoundFontPath(char* outBuf, uint32_t cap) const noexcept = 0;
    virtual tresult          SURF_VST3_API getLoadedSoundFontName(char* outBuf, uint32_t cap) const noexcept = 0;
    virtual tresult          SURF_VST3_API getChannelPresetName(uint8_t ch, char* outBuf, uint32_t cap) const noexcept = 0;
    virtual void             SURF_VST3_API triggerManualReset(MidiStandard stdMode) noexcept = 0;
    virtual void             SURF_VST3_API setChannelMuteSolo(uint8_t ch, bool mute, bool solo) noexcept = 0;

    static inline constexpr TUID iid =
        SURF_VST3_UID(0x53555246u, 0x494E5350u, 0xB72144A0u, 0x00000001u);
};

// Separate POD-only query interface for host UIs (bank/patch labels).
// Kept apart from ISurfInspector so older builds simply fail QI here
// instead of exposing a shorter vtable.
class ISurfBankPatchQuery : public FUnknown {
public:
    virtual tresult SURF_VST3_API getChannelPresetName(uint8_t ch, char* outBuf, uint32_t cap) const noexcept = 0;
    virtual void    SURF_VST3_API getChannelBankProgram(uint8_t ch, uint8_t* bankMsb, uint8_t* bankLsb, uint8_t* program) const noexcept = 0;

    static inline constexpr TUID iid =
        SURF_VST3_UID(0x53555246u, 0x424E4B50u, 0x51A7C3D2u, 0x00000001u);
};

// ============================================================================
// Core Automatable Parameter IDs (0 .. kCoreParamCount - 1)
// ============================================================================
enum CoreParamId : ParamID {
    kParamMasterGain     = 0,  // -48.0 .. +12.0 dB (default 0.0 dB -> norm 0.8)
    kParamModeLock       = 1,  // 0=Auto, 1=LockGM, 2=LockGS, 3=LockXG (stepCount=3)
    kParamMaxPolyphony   = 2,  // 16 .. 256 voices (default 64)
    kParamFxBypass       = 3,  // 0=Active, 1=Bypass (stepCount=1)
    kParamLimiterEnable  = 4,  // 0=Off, 1=On (default 1, stepCount=1)
    kParamMasterEqLow    = 5,  // -12.0 .. +12.0 dB (default 0.0 dB -> norm 0.5)
    kParamMasterEqHigh   = 6,  // -12.0 .. +12.0 dB (default 0.0 dB -> norm 0.5)
    kParamInterpMode     = 7,  // 0=Linear, 1=CubicHermite (default 1, stepCount=1)
    kParamChecksumPolicy = 8,  // 0=Permissive, 1=Strict (default 0, stepCount=1)
    kParamManualReset    = 9,  // 0=Idle, 1=GM, 2=GS, 3=XG (momentary trigger, stepCount=3)
    kCoreParamCount      = 10
};

// Hidden MIDI CC / AfterTouch / PitchBend / ProgramChange proxy Parameter ID ranges
// Used by IMidiMapping so every DAW can feed 16ch CC + PitchBend + ProgramChange sample-accurately.
constexpr ParamID kMidiParamBase      = 0x00010000u; // ch(0..15)*256 + ctrl(0..130)
constexpr ParamID kMidiParamStride    = 256u;
constexpr ParamID kMidiCtrlProgramChg = 130u;        // Extra slot for Program Change via param
constexpr ParamID kMidiParamEnd       = kMidiParamBase + 16u * kMidiParamStride;

constexpr ParamID kChMuteParamBase    = 0x00020000u; // + ch(0..15)
constexpr ParamID kChSoloParamBase    = 0x00020100u; // + ch(0..15)

inline constexpr ParamID makeMidiParamId(uint8_t ch, uint16_t ctrl) noexcept {
    return kMidiParamBase + static_cast<ParamID>(ch & 0x0Fu) * kMidiParamStride + static_cast<ParamID>(ctrl & 0xFFu);
}

inline constexpr bool isMidiParamId(ParamID id) noexcept {
    return id >= kMidiParamBase && id < kMidiParamEnd;
}

// ============================================================================
// Normalized <-> Plain Parameter Conversions
// ============================================================================

inline double masterGainNormToDb(double norm) noexcept {
    return -48.0 + std::clamp(norm, 0.0, 1.0) * 60.0; // [-48, +12] dB
}
inline double masterGainDbToNorm(double db) noexcept {
    return std::clamp((db + 48.0) / 60.0, 0.0, 1.0);
}

inline ModeLock modeLockNormToEnum(double norm) noexcept {
    int v = static_cast<int>(std::llround(std::clamp(norm, 0.0, 1.0) * 3.0));
    return static_cast<ModeLock>(std::clamp(v, 0, 3));
}
inline double modeLockEnumToNorm(ModeLock m) noexcept {
    return static_cast<double>(static_cast<int>(m)) / 3.0;
}

inline uint32_t polyphonyNormToPlain(double norm) noexcept {
    int v = 16 + static_cast<int>(std::llround(std::clamp(norm, 0.0, 1.0) * 240.0));
    return static_cast<uint32_t>(std::clamp(v, 16, 256));
}
inline double polyphonyPlainToNorm(uint32_t poly) noexcept {
    return std::clamp((static_cast<double>(poly) - 16.0) / 240.0, 0.0, 1.0);
}

inline double eqNormToDb(double norm) noexcept {
    return -12.0 + std::clamp(norm, 0.0, 1.0) * 24.0; // [-12, +12] dB
}
inline double eqDbToNorm(double db) noexcept {
    return std::clamp((db + 12.0) / 24.0, 0.0, 1.0);
}

// ============================================================================
// Binary State Chunk Serialization ("SFGM" v1)
// ============================================================================

struct SurfPluginState {
    static constexpr uint32_t kMagic   = 0x4D474653u; // "SFGM" LE
    static constexpr uint32_t kVersion = 1u;

    float masterGainDb     = 0.0f;
    uint8_t modeLock       = static_cast<uint8_t>(ModeLock::Auto);
    uint32_t maxPolyphony  = 64;
    uint8_t fxBypass       = 0;
    uint8_t limiterEnabled = 1;
    float eqLowDb          = 0.0f;
    float eqHighDb         = 0.0f;
    uint8_t interpMode     = static_cast<uint8_t>(InterpMode::CubicHermite);
    uint8_t checksumPolicy = static_cast<uint8_t>(ChecksumPolicy::Permissive);
    float attenuationScale = 0.4f;
    std::string sf2Path;
};

inline bool writeAll(IBStream* stream, const void* data, int32 size) noexcept {
    if (!stream || size <= 0) return size == 0;
    int32 written = 0;
    tresult r = stream->write(const_cast<void*>(data), size, &written);
    return r == kResultOk && written == size;
}

inline bool readAll(IBStream* stream, void* data, int32 size) noexcept {
    if (!stream || size <= 0) return size == 0;
    int32 got = 0;
    tresult r = stream->read(data, size, &got);
    return r == kResultOk && got == size;
}

inline bool serializeState(IBStream* stream, const SurfPluginState& st) noexcept {
    if (!stream) return false;
    const uint32_t magic = SurfPluginState::kMagic;
    const uint32_t ver   = SurfPluginState::kVersion;
    const uint32_t pathLen = static_cast<uint32_t>(std::min<size_t>(st.sf2Path.size(), 4096));

    if (!writeAll(stream, &magic, sizeof(magic))) return false;
    if (!writeAll(stream, &ver, sizeof(ver))) return false;
    if (!writeAll(stream, &st.masterGainDb, sizeof(st.masterGainDb))) return false;
    if (!writeAll(stream, &st.modeLock, sizeof(st.modeLock))) return false;
    if (!writeAll(stream, &st.maxPolyphony, sizeof(st.maxPolyphony))) return false;
    if (!writeAll(stream, &st.fxBypass, sizeof(st.fxBypass))) return false;
    if (!writeAll(stream, &st.limiterEnabled, sizeof(st.limiterEnabled))) return false;
    if (!writeAll(stream, &st.eqLowDb, sizeof(st.eqLowDb))) return false;
    if (!writeAll(stream, &st.eqHighDb, sizeof(st.eqHighDb))) return false;
    if (!writeAll(stream, &st.interpMode, sizeof(st.interpMode))) return false;
    if (!writeAll(stream, &st.checksumPolicy, sizeof(st.checksumPolicy))) return false;
    if (!writeAll(stream, &st.attenuationScale, sizeof(st.attenuationScale))) return false;
    if (!writeAll(stream, &pathLen, sizeof(pathLen))) return false;
    if (pathLen > 0 && !writeAll(stream, st.sf2Path.data(), static_cast<int32>(pathLen))) return false;
    return true;
}

inline bool deserializeState(IBStream* stream, SurfPluginState& st) noexcept {
    if (!stream) return false;
    uint32_t magic = 0, ver = 0;
    if (!readAll(stream, &magic, sizeof(magic))) return false;
    if (!readAll(stream, &ver, sizeof(ver))) return false;
    if (magic != SurfPluginState::kMagic || ver != SurfPluginState::kVersion) return false;

    SurfPluginState tmp{};
    uint32_t pathLen = 0;
    if (!readAll(stream, &tmp.masterGainDb, sizeof(tmp.masterGainDb))) return false;
    if (!readAll(stream, &tmp.modeLock, sizeof(tmp.modeLock))) return false;
    if (!readAll(stream, &tmp.maxPolyphony, sizeof(tmp.maxPolyphony))) return false;
    if (!readAll(stream, &tmp.fxBypass, sizeof(tmp.fxBypass))) return false;
    if (!readAll(stream, &tmp.limiterEnabled, sizeof(tmp.limiterEnabled))) return false;
    if (!readAll(stream, &tmp.eqLowDb, sizeof(tmp.eqLowDb))) return false;
    if (!readAll(stream, &tmp.eqHighDb, sizeof(tmp.eqHighDb))) return false;
    if (!readAll(stream, &tmp.interpMode, sizeof(tmp.interpMode))) return false;
    if (!readAll(stream, &tmp.checksumPolicy, sizeof(tmp.checksumPolicy))) return false;
    if (!readAll(stream, &tmp.attenuationScale, sizeof(tmp.attenuationScale))) return false;
    if (!readAll(stream, &pathLen, sizeof(pathLen))) return false;
    if (pathLen > 4096) return false;

    if (pathLen > 0) {
        tmp.sf2Path.resize(pathLen);
        if (!readAll(stream, tmp.sf2Path.data(), static_cast<int32>(pathLen))) return false;
    }

    // Clamp loaded values to safe ranges
    tmp.masterGainDb     = std::clamp(tmp.masterGainDb, -48.0f, 12.0f);
    tmp.modeLock         = std::min<uint8_t>(tmp.modeLock, 3);
    tmp.maxPolyphony     = std::clamp<uint32_t>(tmp.maxPolyphony, 16, 256);
    tmp.fxBypass         = tmp.fxBypass ? 1 : 0;
    tmp.limiterEnabled   = tmp.limiterEnabled ? 1 : 0;
    tmp.eqLowDb          = std::clamp(tmp.eqLowDb, -12.0f, 12.0f);
    tmp.eqHighDb         = std::clamp(tmp.eqHighDb, -12.0f, 12.0f);
    tmp.interpMode       = tmp.interpMode ? 1 : 0;
    tmp.checksumPolicy   = tmp.checksumPolicy ? 1 : 0;
    tmp.attenuationScale = std::clamp(tmp.attenuationScale, 0.0f, 1.0f);

    st = std::move(tmp);
    return true;
}

} // namespace surfgm::vst3
