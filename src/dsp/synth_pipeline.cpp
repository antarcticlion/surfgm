// SURFGM_R1 ("表" / Surface) - Phase 3: Unified Synth Pipeline Implementation
// License: MIT
#include "synth_pipeline.hpp"

#include <algorithm>

namespace surfgm {

SurfSynthPipeline::SurfSynthPipeline() : router_(engine_) {
    prepare(PipelineConfig{});
}

void SurfSynthPipeline::prepare(const PipelineConfig& config) {
    scratchCapacity_ = std::max<uint32_t>(64, config.maxBlockSize);

    EngineConfig ec{};
    ec.sampleRate       = config.sampleRate;
    ec.maxPolyphony     = config.maxPolyphony;
    ec.interpMode       = config.interpMode;
    ec.attenuationScale = config.attenuationScale;
    ec.masterGainDb     = 0.0f;
    engine_.prepare(ec);

    reverb_.prepare(ec.sampleRate);
    chorus_.prepare(ec.sampleRate);
    variation_.prepare(ec.sampleRate);
    master_.prepare(ec.sampleRate);

    revL_.assign(scratchCapacity_, 0.0f);
    revR_.assign(scratchCapacity_, 0.0f);
    choL_.assign(scratchCapacity_, 0.0f);
    choR_.assign(scratchCapacity_, 0.0f);
    varL_.assign(scratchCapacity_, 0.0f);
    varR_.assign(scratchCapacity_, 0.0f);
    insL_.assign(scratchCapacity_, 0.0f);
    insR_.assign(scratchCapacity_, 0.0f);

    router_.resetToStandard(MidiStandard::GM);
}

SurfEngine::LoadStatus SurfSynthPipeline::loadSoundFontFile(const std::string& path) {
    return engine_.loadSoundFontFile(path);
}

SurfEngine::LoadStatus SurfSynthPipeline::loadDefaultSoundFont(const std::string& explicitPath,
                                                               const std::string& pluginDir) {
    return engine_.loadDefaultSoundFont(explicitPath, pluginDir);
}

void SurfSynthPipeline::swapBank(std::unique_ptr<SoundFontBank> bank) {
    engine_.swapBank(std::move(bank));
}

void SurfSynthPipeline::resetToStandard(MidiStandard standard) noexcept {
    router_.resetToStandard(standard);
    reverb_.reset();
    chorus_.reset();
    variation_.reset();
    master_.reset();
}

void SurfSynthPipeline::processShortMessage(uint8_t status, uint8_t data1, uint8_t data2) noexcept {
    router_.processShortMessage(status, data1, data2);
}

void SurfSynthPipeline::processSysEx(const uint8_t* data, size_t size) noexcept {
    const auto before = router_.stats();
    const uint64_t resetsBefore = before.gmResets + before.gsResets + before.xgResets;
    router_.processSysEx(data, size);
    const auto after = router_.stats();
    const uint64_t resetsAfter = after.gmResets + after.gsResets + after.xgResets;
    if (resetsAfter != resetsBefore) {
        reverb_.reset();
        chorus_.reset();
        variation_.reset();
        master_.reset();
    }
}

void SurfSynthPipeline::processRawMidiBytes(const uint8_t* data, size_t size) noexcept {
    const auto before = router_.stats();
    const uint64_t resetsBefore = before.gmResets + before.gsResets + before.xgResets;
    router_.processRawMidiBytes(data, size);
    const auto after = router_.stats();
    const uint64_t resetsAfter = after.gmResets + after.gsResets + after.xgResets;
    if (resetsAfter != resetsBefore) {
        reverb_.reset();
        chorus_.reset();
        variation_.reset();
        master_.reset();
    }
}

void SurfSynthPipeline::processBlock(float* outL, float* outR, uint32_t numFrames) noexcept {
    if (!outL || !outR || numFrames == 0) return;

    uint32_t offset = 0;
    while (offset < numFrames) {
        const uint32_t chunk = std::min<uint32_t>(scratchCapacity_, numFrames - offset);
        renderSubBlock(outL + offset, outR + offset, chunk);
        offset += chunk;
    }
}

void SurfSynthPipeline::renderSubBlock(float* outL, float* outR, uint32_t frames) noexcept {
    const SystemEffectState& fx = router_.effectState();

    AudioBusBlock buses{};
    buses.dryL = outL;
    buses.dryR = outR;
    if (!fxBypass_) {
        buses.revL = revL_.data();
        buses.revR = revR_.data();
        buses.choL = choL_.data();
        buses.choR = choR_.data();
        buses.varL = varL_.data();
        buses.varR = varR_.data();
        buses.insL = insL_.data();
        buses.insR = insR_.data();
    }

    // 1. Render SF2 voices into Dry + Send/Insertion buses
    engine_.renderBlock(buses, frames, /*clearBuffers=*/true);

    // 2. Apply System & Insertion Effects
    if (!fxBypass_) {
        reverb_.applyState(fx);
        chorus_.applyState(fx);
        variation_.applyState(fx);

        if (fx.variationIsInsertion) {
            variation_.processInsertionAdd(insL_.data(), insR_.data(), outL, outR, frames);
        } else {
            variation_.processSendAdd(varL_.data(), varR_.data(), outL, outR, frames);
        }

        chorus_.processAdd(choL_.data(), choR_.data(), outL, outR, frames);
        reverb_.processAdd(revL_.data(), revR_.data(), outL, outR, frames);
    }

    // 3. Master DC Blocker + EQ + Soft Limiter
    master_.processInPlace(outL, outR, frames);
}

} // namespace surfgm
