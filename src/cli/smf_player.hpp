// SURFGM_R1 ("表" / Surface) - Phase 6: Standard MIDI File (SMF 0/1) Parser & Offline Renderer
// Supports multi-track merge, Tempo Meta-Events (FF 51 03), Running Status, and F0/F7 SysEx packets.
// License: MIT
#pragma once

#include "../dsp/synth_pipeline.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace surfgm {

struct SmfEvent {
    enum class Kind : uint8_t {
        ShortMessage = 0,
        SysEx        = 1,
        Tempo        = 2
    };

    uint64_t tick       = 0;
    uint32_t trackIndex = 0;
    uint32_t orderIndex = 0;
    double   timeSec    = 0.0;
    Kind     kind       = Kind::ShortMessage;

    uint8_t status = 0;
    uint8_t data1  = 0;
    uint8_t data2  = 0;
    uint32_t tempoUsPerQuarter = 500000; // 120 BPM default
    std::vector<uint8_t> sysex;
};

struct SmfSequence {
    uint16_t format      = 0;
    uint16_t numTracks   = 0;
    uint16_t ticksPerQtr = 480;
    double   durationSec = 0.0;
    std::vector<SmfEvent> events;
};

struct SmfParseResult {
    bool ok = false;
    SmfSequence sequence;
    std::string error;
};

class SmfParser {
public:
    static SmfParseResult parseFile(const std::string& path);
    static SmfParseResult parseMemory(const uint8_t* data, size_t size);
};

struct SmfRenderOptions {
    double sampleRate       = 44100.0;
    uint32_t blockSize      = 256;
    uint32_t maxPolyphony   = 64;
    double tailSeconds      = 1.5;
    ModeLock modeLock       = ModeLock::Auto;
    bool fxBypass           = false;
    bool limiterEnabled     = true;
};

struct SmfRenderReport {
    bool ok               = false;
    uint64_t totalFrames  = 0;
    double audioSeconds   = 0.0;
    double renderMs       = 0.0;
    double realtimePct    = 0.0;
    float peakAmplitude   = 0.0f;
    double rmsLeft        = 0.0;
    double rmsRight       = 0.0;
    bool allFinite        = true;
    MidiStandard finalStd = MidiStandard::GM;
    LcdSnapshot finalLcd{};
    ProtocolStats stats{};
    std::string error;
};

// Render an entire parsed SmfSequence through SurfSynthPipeline into stereo float buffers
SmfRenderReport renderSmfSequence(SurfSynthPipeline& pipeline,
                                  const SmfSequence& seq,
                                  const SmfRenderOptions& opt,
                                  std::vector<float>& outL,
                                  std::vector<float>& outR);

} // namespace surfgm
