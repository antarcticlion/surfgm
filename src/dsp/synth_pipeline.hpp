// SURFGM_R1 ("表" / Surface) - Phase 3: Unified Synth Pipeline Facade
// Connects SurfEngine (Phase 1) + MidiProtocolRouter (Phase 2) + System FX & Master Bus (Phase 3).
// Ready for direct use by VST3 Processor (Phase 4) and SMF Offline Renderer (Phase 6).
// License: MIT
#pragma once

#include "../engine/surf_engine.hpp"
#include "../protocol/midi_protocol.hpp"
#include "system_fx.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace surfgm {

struct PipelineConfig {
    double sampleRate     = 44100.0;
    uint32_t maxBlockSize = 1024;
    uint32_t maxPolyphony = 64;
    InterpMode interpMode = InterpMode::CubicHermite;
    float attenuationScale = 0.4f;
};

class SurfSynthPipeline {
public:
    SurfSynthPipeline();

    // Non-RT setup (allocates all scratch & delay buffers upfront)
    void prepare(const PipelineConfig& config);

    // SoundFont loading (non-RT, lock-free handoff to audio thread)
    SurfEngine::LoadStatus loadSoundFontFile(const std::string& path);
    SurfEngine::LoadStatus loadDefaultSoundFont(const std::string& explicitPath = "",
                                                const std::string& pluginDir = "");
    void swapBank(std::unique_ptr<SoundFontBank> bank);

    // --- RT-Safe Audio Thread Controls ---
    void resetToStandard(MidiStandard standard) noexcept;
    void processShortMessage(uint8_t status, uint8_t data1, uint8_t data2) noexcept;
    void processSysEx(const uint8_t* data, size_t size) noexcept;
    void processRawMidiBytes(const uint8_t* data, size_t size) noexcept;

    void setFxBypass(bool bypass) noexcept { fxBypass_ = bypass; }
    bool fxBypass() const noexcept { return fxBypass_; }

    void setLimiterEnabled(bool enabled) noexcept { master_.setLimiterEnabled(enabled); }
    bool limiterEnabled() const noexcept { return master_.limiterEnabled(); }

    void setMasterEqDb(float lowShelfDb, float highShelfDb) noexcept { master_.setEqDb(lowShelfDb, highShelfDb); }

    // Render complete stereo output (Voices -> Send/Insertion FX -> Master Bus)
    // Zero heap allocations!
    void processBlock(float* outL, float* outR, uint32_t numFrames) noexcept;

    // Component access
    SurfEngine& engine() noexcept { return engine_; }
    const SurfEngine& engine() const noexcept { return engine_; }
    MidiProtocolRouter& router() noexcept { return router_; }
    const MidiProtocolRouter& router() const noexcept { return router_; }
    const LcdDisplayState& lcd() const noexcept { return router_.lcd(); }
    MasterMeters masterMeters() const noexcept { return master_.meters(); }

private:
    void renderSubBlock(float* outL, float* outR, uint32_t frames) noexcept;

    SurfEngine engine_{};
    MidiProtocolRouter router_;

    SurfReverb reverb_{};
    SurfChorus chorus_{};
    SurfVariationEfx variation_{};
    MasterBusProcessor master_{};

    uint32_t scratchCapacity_ = 1024;
    bool fxBypass_ = false;

    std::vector<float> revL_, revR_;
    std::vector<float> choL_, choR_;
    std::vector<float> varL_, varR_;
    std::vector<float> insL_, insR_;
};

} // namespace surfgm
