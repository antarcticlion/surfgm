// SURFGM_R1 ("表" / Surface) - Phase 1: Extended TinySoundFont-Based PCM Engine
// License: MIT
#pragma once

#include "bank_resolver.hpp"
#include "sf2_parser.hpp"
#include "sf2_types.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace surfgm {

enum class InterpMode : uint8_t {
    Linear = 0,
    CubicHermite = 1
};

struct EngineConfig {
    double sampleRate       = 44100.0;
    uint32_t maxPolyphony   = 64;     // Clamped to [1, 256]
    InterpMode interpMode   = InterpMode::CubicHermite;
    // FluidSynth / EMU8000 / MuseScore_General.sf2 compatibility factor (0.4 dB per SF2 dB)
    float attenuationScale  = 0.4f;
    float masterGainDb      = 0.0f;
};

struct AudioBusBlock {
    float* dryL = nullptr;
    float* dryR = nullptr;
    float* revL = nullptr;  // Reverb send bus (optional)
    float* revR = nullptr;
    float* choL = nullptr;  // Chorus send bus (optional)
    float* choR = nullptr;
    float* varL = nullptr;  // Variation / EFX system send bus (optional)
    float* varR = nullptr;
    float* insL = nullptr;  // Insertion EFX serial bus (optional)
    float* insR = nullptr;
};

struct DrumKeyParams {
    int8_t  pitchCoarseSemitones = 0;
    int8_t  pitchFineCents       = 0;
    float   level                = 1.0f;    // 0.0 .. 1.0 (default 1.0)
    int8_t  pan                  = -128;    // -128 = inherit, else -64..+63
    float   reverbSend           = -1.0f;   // < 0 = inherit, else 0..1
    float   chorusSend           = -1.0f;   // < 0 = inherit, else 0..1
    float   variationSend        = -1.0f;   // < 0 = inherit, else 0..1
    float   tvfCutoffOffsetCents = 0.0f;
    float   tvfResonanceOffsetCb = 0.0f;
    bool    rxNoteOff            = true;    // Whether NoteOff triggers release on this drum note
};

struct ChannelState {
    uint8_t bankMsb = 0;
    uint8_t bankLsb = 0;
    uint8_t program = 0;
    bool    isDrum  = false;

    BankResolution resolution{};

    // Standard MIDI controllers
    float volume        = 100.0f / 127.0f; // CC#7 (GM default 100)
    float expression    = 1.0f;            // CC#11 (default 127)
    float pan           = 0.0f;            // CC#10 (-1.0 left .. +1.0 right)
    float pitchBend     = 0.0f;            // -1.0 .. +1.0
    float pitchBendRange = 2.0f;           // Semitones (RPN 00 00)
    float modWheel      = 0.0f;            // CC#1 (0..1)
    float modDepthRangeCents = 50.0f;      // RPN 00 05

    bool sustainPedal   = false;           // CC#64
    bool sostenutoPedal = false;           // CC#66
    bool softPedal      = false;           // CC#67
    bool drumHoldIgnore = true;            // Ignore CC#64 on drum channels

    // Effect sends
    float reverbSend    = 40.0f / 127.0f;  // CC#91 (GM/GS/XG default 40)
    float chorusSend    = 0.0f;            // CC#93
    float variationSend = 0.0f;            // CC#94
    bool  insertionEfx  = false;           // Route dry output to Insertion EFX bus

    // Real-time GS/XG/NRPN/CC modulation offsets
    float tvfCutoffOffsetCents   = 0.0f;   // CC#74 / NRPN 01 20
    float tvfResonanceOffsetCb   = 0.0f;   // CC#71 / NRPN 01 21
    float tvaAttackOffsetTc      = 0.0f;   // CC#73 / NRPN 01 63 (timecents)
    float tvaDecayOffsetTc       = 0.0f;   // CC#75 / NRPN 01 64 (timecents)
    float tvaReleaseOffsetTc     = 0.0f;   // CC#72 / NRPN 01 66 (timecents)
    float vibratoRateScale       = 1.0f;   // Multiplier on VibLFO freq
    float vibratoDepthOffsetCents = 0.0f;  // Added cents to VibLFO depth
    float vibratoDelayOffsetSec  = 0.0f;   // Added seconds to VibLFO delay

    int8_t coarseTuneSemitones   = 0;      // RPN 00 02
    float  fineTuneCents         = 0.0f;   // RPN 00 01
    std::array<float, 12> scaleTuningCents{}; // GS/XG 12-note scale tuning

    // Mixer UI controls
    bool mute = false;
    bool solo = false;

    // Last rendered block peak meter (for GUI)
    float peakL = 0.0f;
    float peakR = 0.0f;

    void resetToDefault(uint8_t ch) noexcept {
        *this = ChannelState{};
        isDrum = (ch == 9);
    }
};

class SurfEngine {
public:
    static constexpr uint32_t kNumChannels = 16;
    static constexpr uint32_t kMaxVoicesHardLimit = 256;
    static constexpr uint32_t kControlBlockSize = 32;

    SurfEngine();
    ~SurfEngine();

    SurfEngine(const SurfEngine&) = delete;
    SurfEngine& operator=(const SurfEngine&) = delete;

    // Lifecycle & configuration (non-RT)
    void prepare(const EngineConfig& config);
    const EngineConfig& config() const noexcept { return config_; }

    struct LoadStatus {
        bool success = false;
        std::string loadedPath;
        std::string bankName;
        uint32_t presetCount = 0;
        std::string error;

        bool ok() const noexcept { return success; }
    };

    // Lock-free SoundFont swapping (callable from UI / background loader thread)
    void swapBank(std::unique_ptr<SoundFontBank> newBank);
    LoadStatus loadSoundFontFile(const std::string& path);
    LoadStatus loadDefaultSoundFont(const std::string& explicitPath = "",
                                    const std::string& pluginDir = "");
    // Reclaim any retired SoundFont banks no longer observed by the audio thread
    size_t reclaimRetiredBanks();

    // Bank resolver access (configure overrides off-RT)
    BankResolver& bankResolver() noexcept { return resolver_; }
    const BankResolver& bankResolver() const noexcept { return resolver_; }

    // --- RT-Safe Audio Thread Control API (zero heap allocation, zero locks) ---
    void resetAll(MidiStandard standard);
    void setMidiStandard(MidiStandard standard) noexcept;
    MidiStandard midiStandard() const noexcept { return standard_; }

    void setMasterGainDb(float db) noexcept;
    void setMasterTuneCents(float cents) noexcept { masterTuneCents_ = cents; }
    float masterTuneCents() const noexcept { return masterTuneCents_; }

    void setChannelBankMsb(uint8_t ch, uint8_t msb) noexcept;
    void setChannelBankLsb(uint8_t ch, uint8_t lsb) noexcept;
    void setChannelProgram(uint8_t ch, uint8_t program) noexcept;
    void setChannelDrumMode(uint8_t ch, bool isDrum) noexcept;

    void noteOn(uint8_t ch, uint8_t key, uint8_t velocity) noexcept;
    void noteOff(uint8_t ch, uint8_t key) noexcept;
    void allNotesOff(uint8_t ch) noexcept;
    void allSoundOff(uint8_t ch) noexcept;
    void allSoundOffGlobal() noexcept;
    void resetChannelControllers(uint8_t ch) noexcept;

    // Channel controllers & modulation offsets (applied immediately to active voices)
    void setChannelVolume(uint8_t ch, float norm01) noexcept;
    void setChannelExpression(uint8_t ch, float norm01) noexcept;
    void setChannelPan(uint8_t ch, float panMinus1To1) noexcept;
    void setChannelPitchBend(uint8_t ch, float bendMinus1To1) noexcept;
    void setChannelPitchBendRange(uint8_t ch, float semitones) noexcept;
    void setChannelModWheel(uint8_t ch, float norm01) noexcept;
    void setChannelModDepthRange(uint8_t ch, float cents) noexcept;
    void setChannelSustain(uint8_t ch, bool down) noexcept;
    void setChannelSostenuto(uint8_t ch, bool down) noexcept;
    void setChannelSoftPedal(uint8_t ch, bool down) noexcept;
    void setChannelReverbSend(uint8_t ch, float norm01) noexcept;
    void setChannelChorusSend(uint8_t ch, float norm01) noexcept;
    void setChannelVariationSend(uint8_t ch, float norm01) noexcept;
    void setChannelInsertionEfx(uint8_t ch, bool enabled) noexcept;

    void setChannelTvfCutoffOffset(uint8_t ch, float cents) noexcept;
    void setChannelTvfResonanceOffset(uint8_t ch, float cb) noexcept;
    void setChannelTvaOffsets(uint8_t ch, float attackTc, float decayTc, float releaseTc) noexcept;
    void setChannelVibratoOffsets(uint8_t ch, float rateScale, float depthCents, float delaySec) noexcept;
    void setChannelTuning(uint8_t ch, int8_t coarseSemitones, float fineCents) noexcept;
    void setChannelScaleTuning(uint8_t ch, uint8_t noteClass, float cents) noexcept;
    void setChannelMute(uint8_t ch, bool mute) noexcept;
    void setChannelSolo(uint8_t ch, bool solo) noexcept;

    // Per-key drum overrides (RT-safe)
    DrumKeyParams& drumKeyParams(uint8_t key) noexcept { return drumKeys_[key & 0x7Fu]; }
    const DrumKeyParams& drumKeyParams(uint8_t key) const noexcept { return drumKeys_[key & 0x7Fu]; }
    void resetDrumKeyParams() noexcept;

    // Render audio into 4+1 buses (clears non-null output buffers when clearBuffers == true)
    void renderBlock(const AudioBusBlock& buses, uint32_t numFrames, bool clearBuffers = true) noexcept;

    // Convenience stereo-only render (dry + sends summed or dry only)
    void renderStereo(float* outL, float* outR, uint32_t numFrames, bool clearBuffers = true) noexcept;

    // Diagnostics / UI readouts (RT-safe snapshot access)
    uint32_t activeVoiceCount() const noexcept;
    const ChannelState& channelState(uint8_t ch) const noexcept { return channels_[ch & 0x0Fu]; }
    const SoundFontBank* currentAudioBank() const noexcept;
    std::string activeBankName() const;
    std::string activeBankPath() const;
    const char* channelPresetName(uint8_t ch) const noexcept;
    uint64_t totalVoicesStolen() const noexcept { return voicesStolen_; }

private:
    enum class EnvStage : uint8_t {
        Delay = 0,
        Attack,
        Hold,
        Decay,
        Sustain,
        Release,
        FastRelease,
        Finished
    };

    struct DahdsrEnv {
        EnvStage stage = EnvStage::Finished;
        float level = 0.0f;
        float stageTimer = 0.0f;
        float delaySec = 0.0f;
        float attackSec = 0.001f;
        float holdSec = 0.0f;
        float decaySec = 0.001f;
        float sustainLevel = 1.0f;
        float releaseSec = 0.01f;
        float fastReleaseRate = 0.0f;
        bool  isVolumeEnv = true;

        void trigger(const EnvelopeParams& p, uint8_t key,
                     float attackOffsetTc, float decayOffsetTc, float releaseOffsetTc,
                     bool volEnv) noexcept;
        void release() noexcept;
        void fastRelease(float sec) noexcept;
        float advance(float dt) noexcept;
        bool finished() const noexcept { return stage == EnvStage::Finished; }
    };

    struct BiquadLpf {
        float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f;
        float a1 = 0.0f, a2 = 0.0f;
        float z1 = 0.0f, z2 = 0.0f;
        bool active = false;

        void reset() noexcept { z1 = z2 = 0.0f; active = false; }
        void setCoeffs(float fcHz, float qCb, float sampleRate) noexcept;
        inline float process(float x) noexcept {
            if (!active) return x;
            const float y = b0 * x + z1;
            z1 = b1 * x - a1 * y + z2;
            z2 = b2 * x - a2 * y;
            return y;
        }
    };

    struct Voice {
        bool active = false;
        bool releasing = false;
        bool sustainedByHold = false;
        bool sustainedBySostenuto = false;
        bool isDrum = false;

        uint8_t channel = 0;
        uint8_t key = 60;
        uint8_t velocity = 100;
        uint16_t exclusiveClass = 0;
        uint64_t startOrder = 0;

        const Sf2Region* region = nullptr;

        // Playback phase
        double samplePos = 0.0;
        double basePitchRatio = 1.0;

        // Envelopes & LFOs
        DahdsrEnv volEnv{};
        DahdsrEnv modEnv{};
        float modLfoTimer = 0.0f;
        float modLfoPhase = 0.0f;
        float vibLfoTimer = 0.0f;
        float vibLfoPhase = 0.0f;

        // Filter
        BiquadLpf lpf{};

        // Base note gain (velocity + attenuation)
        float noteBaseGain = 1.0f;
        float lastAmp = 0.0f;
    };

    // Lock-free bank slot managed by epoch reclamation
    struct BankSlot {
        std::unique_ptr<SoundFontBank> bank;
        uint64_t gen = 0;
    };

    struct RetiredSlot {
        std::unique_ptr<BankSlot> slot;
        uint64_t needAckGen = 0;
    };

    void syncBankOnAudioThread() noexcept;
    void killAllVoices() noexcept;
    void resolveChannelPreset(uint8_t ch) noexcept;
    void resolveAllChannelPresets() noexcept;
    Voice* allocateVoice(uint8_t ch, uint8_t key, bool isDrum) noexcept;
    void startVoice(Voice& v, const Sf2Region& region, uint8_t ch, uint8_t key, uint8_t velocity) noexcept;
    float readSample(const float* samples, const Sf2Region& r, double pos) const noexcept;

    EngineConfig config_{};
    float masterGainLinear_ = 1.0f;
    float masterTuneCents_  = 0.0f;
    MidiStandard standard_  = MidiStandard::GM;

    BankResolver resolver_{};
    // Cached Standard Kit (SF2 bank 128 prog 0) preset index for per-key
    // fallback when a resolved drum kit lacks a zone for the played key
    // (e.g. some SF2 drum presets are silent placeholders).
    int32_t stdKitPresetIdx_ = -1;
    uint64_t stdKitGen_ = 0;
    std::array<ChannelState, kNumChannels> channels_{};
    std::array<DrumKeyParams, 128> drumKeys_{};

    // Pre-allocated voice pool (sized once in prepare(), never reallocated on RT thread)
    std::array<Voice, kMaxVoicesHardLimit> voices_{};
    uint32_t maxVoices_ = 64;
    uint64_t voiceOrderCounter_ = 0;
    uint64_t voicesStolen_ = 0;

    // Lock-free RCU/Epoch SoundFont handoff
    std::atomic<const BankSlot*> activeSlot_{nullptr};
    std::atomic<uint64_t> audioAckGen_{0};
    const BankSlot* audioSlot_ = nullptr; // Accessed only by audio thread

    // Loader/UI thread ownership (never touched by audio thread)
    mutable std::mutex loaderMutex_;
    std::unique_ptr<BankSlot> ownedActiveSlot_;
    std::vector<RetiredSlot> retiredSlots_;
    uint64_t nextGen_ = 1;
};

} // namespace surfgm
