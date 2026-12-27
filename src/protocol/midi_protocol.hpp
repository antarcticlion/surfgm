// SURFGM_R1 ("表" / Surface) - Phase 2: GM / GS / XG Protocol Router & State Machine
// Boots in GM mode; automatically switches signal mapping on GS Reset or XG System On.
// License: MIT
#pragma once

#include "../engine/surf_engine.hpp"
#include "lcd_display.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace surfgm {

enum class ModeLock : uint8_t {
    Auto   = 0,  // Follow GM System On / GS Reset / XG System On
    LockGM = 1,
    LockGS = 2,
    LockXG = 3
};

enum class ChecksumPolicy : uint8_t {
    Permissive = 0, // Accept Roland DT1 with bad checksum (log counter)
    Strict     = 1  // Reject Roland DT1 with invalid checksum
};

// System Effect state parsed from GS / XG SysEx (consumed by Phase 3 DSP)
enum class ReverbMacro : uint8_t {
    Room1 = 0, Room2, Room3, Hall1, Hall2, Plate, Delay, PanDelay, Stage
};

enum class ChorusMacro : uint8_t {
    Chorus1 = 0, Chorus2, Chorus3, Chorus4, FeedbackChorus, Flanger, ShortDelay, Celeste
};

enum class VariationEffectType : uint8_t {
    Thru = 0,
    DelayLCR,
    StereoDelay,
    Chorus,
    Flanger,
    Phaser,
    AutoWah,
    Distortion,
    Overdrive,
    Rotary,
    LoFiEq
};

struct SystemEffectState {
    ReverbMacro reverbMacro = ReverbMacro::Hall1;
    float reverbLevel       = 0.5f;   // 0..1
    float reverbTime        = 0.5f;   // 0..1

    ChorusMacro chorusMacro = ChorusMacro::Chorus1;
    float chorusLevel       = 0.5f;   // 0..1
    float chorusRate        = 0.25f;
    float chorusDepth       = 0.5f;
    float chorusFeedback    = 0.1f;

    VariationEffectType variationType = VariationEffectType::DelayLCR;
    bool variationIsInsertion         = false; // false = System Send, true = Insertion Serial
    int8_t insertionPart              = -1;    // 0..15 or -1 (none)
    float variationReturn             = 0.5f;
    float variationParam1             = 0.5f;
    float variationParam2             = 0.5f;

    void reset() noexcept { *this = SystemEffectState{}; }
};

struct ProtocolStats {
    uint64_t gmResets         = 0;
    uint64_t gsResets         = 0;
    uint64_t xgResets         = 0;
    uint64_t sysexProcessed   = 0;
    uint64_t sysexSplitChunks = 0;
    uint64_t checksumWarnings = 0;
    uint64_t checksumRejected = 0;
    uint64_t rpnChanges       = 0;
    uint64_t nrpnChanges      = 0;
};

class MidiProtocolRouter {
public:
    static constexpr size_t kSysExBufferCapacity = 512;

    explicit MidiProtocolRouter(SurfEngine& engine);

    // Configuration (RT-safe)
    void setModeLock(ModeLock lock) noexcept;
    ModeLock modeLock() const noexcept { return modeLock_; }

    void setChecksumPolicy(ChecksumPolicy policy) noexcept { checksumPolicy_ = policy; }
    ChecksumPolicy checksumPolicy() const noexcept { return checksumPolicy_; }

    // Manual reset (boot defaults to GM)
    void resetToStandard(MidiStandard standard) noexcept;
    MidiStandard activeStandard() const noexcept { return engine_.midiStandard(); }

    // --- RT-Safe MIDI Ingestion APIs (zero heap allocation) ---
    // Process a complete short MIDI message (1..3 bytes: status, data1, data2)
    void processShortMessage(uint8_t status, uint8_t data1, uint8_t data2) noexcept;

    // Process a raw SysEx packet or fragment (handles F0..F7 reassembly across calls)
    void processSysEx(const uint8_t* data, size_t size) noexcept;

    // Process arbitrary raw MIDI byte stream (running status + interleaved realtime + SysEx)
    void processRawMidiBytes(const uint8_t* data, size_t size) noexcept;

    // State accessors for DSP (Phase 3) and GUI (Phase 5)
    LcdDisplayState& lcd() noexcept { return lcd_; }
    const LcdDisplayState& lcd() const noexcept { return lcd_; }

    const SystemEffectState& effectState() const noexcept { return effects_; }
    const ProtocolStats& stats() const noexcept { return stats_; }

    // Verify Roland 7-bit checksum over [addr..lastData, checksum]
    static bool verifyRolandChecksum(const uint8_t* payloadWithChecksum, size_t len) noexcept;
    static uint8_t computeRolandChecksum(const uint8_t* payload, size_t len) noexcept;
    static uint8_t gsPartToMidiChannel(uint8_t partIndex) noexcept;

private:
    enum class ParamMode : uint8_t { None, RPN, NRPN };

    struct ChannelParamTracker {
        ParamMode mode   = ParamMode::None;
        uint8_t rpnMsb   = 127;
        uint8_t rpnLsb   = 127;
        uint8_t nrpnMsb  = 127;
        uint8_t nrpnLsb  = 127;
        uint8_t dataMsb  = 0;
        uint8_t dataLsb  = 0;
        uint8_t bankMsb  = 0;
        uint8_t bankLsb  = 0;
        float tvaAttackTc  = 0.0f;
        float tvaDecayTc   = 0.0f;
        float tvaReleaseTc = 0.0f;
        float vibRateScale = 1.0f;
        float vibDepthCents = 0.0f;
        float vibDelaySec  = 0.0f;
        int8_t coarseTune  = 0;
        float fineTuneCents = 0.0f;
        uint8_t gsPartRxChannel = 0; // default 1:1

        void reset(uint8_t ch) noexcept {
            *this = ChannelParamTracker{};
            gsPartRxChannel = ch;
        }
    };

    void handleControlChange(uint8_t ch, uint8_t cc, uint8_t val) noexcept;
    void applyDataEntry(uint8_t ch) noexcept;
    void applyRpn(uint8_t ch) noexcept;
    void applyNrpn(uint8_t ch) noexcept;
    void dispatchCompleteSysEx(const uint8_t* msg, size_t len) noexcept;

    void handleUniversalSysEx(const uint8_t* msg, size_t len) noexcept;
    void handleRolandSysEx(const uint8_t* msg, size_t len) noexcept;
    void handleRolandGsParam(const uint8_t* addr, const uint8_t* payload, size_t payloadLen) noexcept;
    void handleRolandDisplay(const uint8_t* addr, const uint8_t* payload, size_t payloadLen) noexcept;
    void handleYamahaXgSysEx(const uint8_t* msg, size_t len) noexcept;

    void applyMasterVolume(uint8_t val7Bit) noexcept;
    void applyMasterTuneNibbles(uint8_t n0, uint8_t n1, uint8_t n2, uint8_t n3) noexcept;
    void applyInsertionRouting() noexcept;

    SurfEngine& engine_;
    LcdDisplayState lcd_{};
    SystemEffectState effects_{};
    ProtocolStats stats_{};

    ModeLock modeLock_             = ModeLock::Auto;
    ChecksumPolicy checksumPolicy_ = ChecksumPolicy::Permissive;

    std::array<ChannelParamTracker, 16> chState_{};

    // Static SysEx reassembly buffer (RT-safe, zero heap allocation)
    std::array<uint8_t, kSysExBufferCapacity> sysexBuf_{};
    size_t sysexLen_ = 0;
    bool inSysEx_    = false;
    bool sysexOverflow_ = false;

    // Running status state for raw MIDI stream parsing
    uint8_t runningStatus_ = 0;
    uint8_t rawDataBytes_[2]{0, 0};
    uint8_t rawDataCount_ = 0;
};

} // namespace surfgm
