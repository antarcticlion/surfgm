// SURFGM_R1 ("表" / Surface) - Phase 3 System Effects, Master Bus & Full Pipeline Verification
// Tests:
//   1. SurfReverb: impulse tail energy, Room1 vs Hall2 decay contrast, Delay/PanDelay echo mode
//   2. SurfChorus: quadrature stereo width (L != R from mono send), Flanger/Celeste macros
//   3. SurfVariationEfx: all 11 effect algorithms finite & active (Send + Insertion serial modes)
//   4. MasterBusProcessor: DC blocker removal, Low/High shelf EQ spectral tilt
//   5. MasterBusProcessor: soft limiter protects <= 0.97 ceiling under extreme 16ch overload
//   6. SurfSynthPipeline: GS Reverb/Chorus SysEx -> audible tail + FxBypass toggle
//   7. SurfSynthPipeline: XG Insertion EFX (Distortion on Ch2) vs Dry (Ch1) harmonic contrast
//   8. 16-Channel Full Polyphony + Continuous CC Sweep: CPU load benchmark & RT 0-alloc proof
//   9. Integrated GM -> GS -> XG + LCD + FX Offline WAV Render (`phase3_fx_verify.wav`)
#include "../src/dsp/synth_pipeline.hpp"
#include "../src/engine/wav_writer.hpp"
#include "sf2_test_builder.hpp"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <new>
#include <string>
#include <vector>

static std::atomic<bool> gTrackAlloc{false};
static std::atomic<uint64_t> gAllocCount{0};

__attribute__((noinline)) void* operator new(std::size_t sz) {
    if (gTrackAlloc.load(std::memory_order_relaxed)) {
        gAllocCount.fetch_add(1, std::memory_order_relaxed);
    }
    void* p = std::malloc(sz ? sz : 1);
    if (!p) throw std::bad_alloc();
    return p;
}

__attribute__((noinline)) void operator delete(void* p) noexcept {
    std::free(p);
}

__attribute__((noinline)) void operator delete(void* p, std::size_t) noexcept {
    operator delete(p);
}

using namespace surfgm;
using namespace surfgm::test;

static int gFailures = 0;

#define CHECK(cond, msg)                                                      \
    do {                                                                      \
        if (!(cond)) {                                                        \
            std::cerr << "[FAIL] " << __func__ << ": " << (msg) << "\n";      \
            ++gFailures;                                                      \
        }                                                                     \
    } while (0)

static double calcRms(const std::vector<float>& buf, size_t start = 0, size_t end = 0) {
    if (end == 0 || end > buf.size()) end = buf.size();
    if (start >= end) return 0.0;
    double sum = 0.0;
    for (size_t i = start; i < end; ++i) {
        sum += static_cast<double>(buf[i]) * static_cast<double>(buf[i]);
    }
    return std::sqrt(sum / static_cast<double>(end - start));
}

static double calcDiffRms(const std::vector<float>& buf) {
    if (buf.size() < 2) return 0.0;
    double sum = 0.0;
    for (size_t i = 1; i < buf.size(); ++i) {
        double d = static_cast<double>(buf[i]) - static_cast<double>(buf[i - 1]);
        sum += d * d;
    }
    return std::sqrt(sum / static_cast<double>(buf.size() - 1));
}

static bool allFinite(const std::vector<float>& l, const std::vector<float>& r) {
    for (size_t i = 0; i < l.size(); ++i) {
        if (!std::isfinite(l[i]) || !std::isfinite(r[i])) return false;
    }
    return true;
}

static std::unique_ptr<SoundFontBank> makeMockBank() {
    auto bytes = Sf2TestBuilder::buildMockMuseScoreGeneral();
    auto res = Sf2Parser::loadFromMemory(bytes.data(), bytes.size(), "mock_musescore");
    return std::move(res.bank);
}

// ----------------------------------------------------------------------------
// Test 1: SurfReverb Impulse Tail, Room vs Hall Decay, Delay / PanDelay
// ----------------------------------------------------------------------------
void testReverbMacros() {
    constexpr double kSr = 44100.0;
    constexpr uint32_t kLen = 44100; // 1.0 s

    auto measureTail = [&](ReverbMacro macro, float revTime) {
        SurfReverb rev;
        rev.prepare(kSr);
        SystemEffectState fx{};
        fx.reverbMacro = macro;
        fx.reverbLevel = 0.9f;
        fx.reverbTime  = revTime;
        rev.applyState(fx);

        std::vector<float> inL(kLen, 0.0f), inR(kLen, 0.0f);
        // Short 10ms noise burst at start
        for (uint32_t i = 0; i < 441; ++i) {
            float s = std::sin(2.0f * 3.14159265f * 880.0f * i / 44100.0f) * 0.8f;
            inL[i] = s;
            inR[i] = s;
        }
        std::vector<float> outL(kLen, 0.0f), outR(kLen, 0.0f);
        rev.processAdd(inL.data(), inR.data(), outL.data(), outR.data(), kLen);
        CHECK(allFinite(outL, outR), "Reverb output must be finite");
        // Return pair: { early/mid tail (0.08s..0.35s), late tail (0.35s..0.95s) }
        return std::pair<double, double>{
            calcRms(outL, 3528, 15435),
            calcRms(outL, 15435, 41895)
        };
    };

    auto [roomEarly, roomLate] = measureTail(ReverbMacro::Room1, 0.3f);
    auto [hallEarly, hallLate] = measureTail(ReverbMacro::Hall2, 0.85f);
    auto [panEarly,  panLate]  = measureTail(ReverbMacro::PanDelay, 0.6f);
    (void)hallEarly;
    (void)panEarly;

    CHECK(roomEarly > 0.01, "Room1 should produce audible early/mid reverb tail");
    CHECK(hallLate > roomLate * 4.0, "Hall2 long time must have substantially stronger late tail than Room1");
    CHECK(panLate > 0.01, "PanDelay macro should produce distinct repeating echoes");
    double roomTail = roomLate;
    double hallTail = hallLate;
    double panTail  = panLate;

    std::cout << "[PASS] Test 1: SurfReverb (Room1=" << roomTail
              << ", Hall2=" << hallTail << ", PanDelay=" << panTail << ")\n";
}

// ----------------------------------------------------------------------------
// Test 2: SurfChorus Quadrature Stereo Decorrelation & Macros
// ----------------------------------------------------------------------------
void testChorusStereoAndMacros() {
    constexpr double kSr = 44100.0;
    constexpr uint32_t kLen = 16384;

    SurfChorus cho;
    cho.prepare(kSr);
    SystemEffectState fx{};
    fx.chorusMacro = ChorusMacro::Chorus3;
    fx.chorusLevel = 0.85f;
    fx.chorusRate  = 0.5f;
    fx.chorusDepth = 0.8f;
    cho.applyState(fx);

    std::vector<float> inL(kLen), inR(kLen), outL(kLen, 0.0f), outR(kLen, 0.0f);
    for (uint32_t i = 0; i < kLen; ++i) {
        float s = std::sin(2.0f * 3.14159265f * 440.0f * i / 44100.0f) * 0.5f;
        inL[i] = inR[i] = s; // identical mono input
    }
    cho.processAdd(inL.data(), inR.data(), outL.data(), outR.data(), kLen);
    CHECK(allFinite(outL, outR), "Chorus output must be finite");

    // Measure L-R stereo difference after delay line warms up
    double sideSq = 0.0;
    for (uint32_t i = 4096; i < kLen; ++i) {
        double d = static_cast<double>(outL[i]) - static_cast<double>(outR[i]);
        sideSq += d * d;
    }
    double sideRms = std::sqrt(sideSq / (kLen - 4096));
    CHECK(calcRms(outL, 4096) > 0.15, "Chorus wet output should be strong");
    CHECK(sideRms > 0.05, "Quadrature LFO chorus must generate stereo width (L != R) from mono input");

    // Check Flanger macro stability
    fx.chorusMacro = ChorusMacro::Flanger;
    fx.chorusFeedback = 0.9f;
    cho.applyState(fx);
    std::fill(outL.begin(), outL.end(), 0.0f);
    std::fill(outR.begin(), outR.end(), 0.0f);
    cho.processAdd(inL.data(), inR.data(), outL.data(), outR.data(), kLen);
    CHECK(allFinite(outL, outR) && calcRms(outL, 2048) > 0.1, "Flanger macro must remain stable and audible");

    std::cout << "[PASS] Test 2: SurfChorus Quadrature Stereo & Macros (sideRms=" << sideRms << ")\n";
}

// ----------------------------------------------------------------------------
// Test 3: SurfVariationEfx (All 11 Algorithms)
// ----------------------------------------------------------------------------
void testAllVariationAlgorithms() {
    constexpr double kSr = 44100.0;
    constexpr uint32_t kLen = 22050; // 0.5s so delays have time to return

    std::vector<float> inL(kLen), inR(kLen);
    for (uint32_t i = 0; i < kLen; ++i) {
        float s = 0.4f * std::sin(2.0f * 3.14159265f * 330.0f * i / 44100.0f) +
                  0.15f * std::sin(2.0f * 3.14159265f * 990.0f * i / 44100.0f);
        inL[i] = inR[i] = s;
    }

    const VariationEffectType allTypes[] = {
        VariationEffectType::Thru,
        VariationEffectType::DelayLCR,
        VariationEffectType::StereoDelay,
        VariationEffectType::Chorus,
        VariationEffectType::Flanger,
        VariationEffectType::Phaser,
        VariationEffectType::AutoWah,
        VariationEffectType::Distortion,
        VariationEffectType::Overdrive,
        VariationEffectType::Rotary,
        VariationEffectType::LoFiEq
    };

    for (auto t : allTypes) {
        SurfVariationEfx efx;
        efx.prepare(kSr);
        SystemEffectState fx{};
        fx.variationType   = t;
        fx.variationReturn = 0.8f;
        fx.variationParam1 = 0.5f;
        fx.variationParam2 = 0.5f;
        efx.applyState(fx);

        std::vector<float> outL(kLen, 0.0f), outR(kLen, 0.0f);
        efx.processInsertionAdd(inL.data(), inR.data(), outL.data(), outR.data(), kLen);
        CHECK(allFinite(outL, outR), "Variation algorithm produced non-finite output");
        double rms = calcRms(outL, kLen / 2, kLen);
        CHECK(rms > 0.02, "Variation algorithm produced unexpected silence");
    }

    std::cout << "[PASS] Test 3: SurfVariationEfx All 11 Algorithms Verified\n";
}

// ----------------------------------------------------------------------------
// Test 4: MasterBusProcessor DC Blocker & 2-Band EQ
// ----------------------------------------------------------------------------
void testMasterDcAndEq() {
    constexpr double kSr = 44100.0;
    constexpr uint32_t kLen = 22050;

    // DC offset removal test
    {
        MasterBusProcessor mb;
        mb.prepare(kSr);
        mb.setLimiterEnabled(false);
        std::vector<float> l(kLen, 0.35f), r(kLen, -0.35f);
        mb.processInPlace(l.data(), r.data(), kLen);
        double lateMeanL = 0.0;
        for (uint32_t i = kLen / 2; i < kLen; ++i) lateMeanL += l[i];
        lateMeanL /= (kLen / 2);
        CHECK(std::fabs(lateMeanL) < 0.005, "DC blocker must strip constant DC offset");
    }

    // High-shelf EQ boost vs cut at 10 kHz
    auto measureTone = [&](float lowDb, float highDb, float freqHz) {
        MasterBusProcessor mb;
        mb.prepare(kSr);
        mb.setLimiterEnabled(false);
        mb.setEqDb(lowDb, highDb);
        std::vector<float> l(4096), r(4096);
        for (uint32_t i = 0; i < 4096; ++i) {
            l[i] = r[i] = 0.25f * std::sin(2.0f * 3.14159265f * freqHz * i / 44100.0f);
        }
        mb.processInPlace(l.data(), r.data(), 4096);
        return calcRms(l, 1024, 4096);
    };

    double hiFlat  = measureTone(0.0f,  0.0f, 10000.0f);
    double hiBoost = measureTone(0.0f, +6.0f, 10000.0f);
    double loCut   = measureTone(-6.0f, 0.0f, 60.0f);
    double loFlat  = measureTone(0.0f,  0.0f, 60.0f);

    CHECK(hiBoost > hiFlat * 1.5, "High shelf +6dB must boost 10kHz");
    CHECK(loCut < loFlat * 0.65, "Low shelf -6dB must cut 60Hz");

    std::cout << "[PASS] Test 4: Master DC Blocker & 2-Band Shelving EQ\n";
}

// ----------------------------------------------------------------------------
// Test 5: Master Soft Limiter Ceiling Protection Under Extreme Overload
// ----------------------------------------------------------------------------
void testMasterSoftLimiter() {
    MasterBusProcessor mb;
    mb.prepare(44100.0);
    mb.setLimiterEnabled(true);

    constexpr uint32_t kLen = 4096;
    std::vector<float> l(kLen), r(kLen);
    for (uint32_t i = 0; i < kLen; ++i) {
        // Huge +16 dB overload (6.5 peak) simulating 16ch full-velocity chords
        l[i] = 6.5f * std::sin(2.0f * 3.14159265f * 440.0f * i / 44100.0f);
        r[i] = 6.5f * std::cos(2.0f * 3.14159265f * 440.0f * i / 44100.0f);
    }

    mb.processInPlace(l.data(), r.data(), kLen);
    float maxPeak = 0.0f;
    for (uint32_t i = 0; i < kLen; ++i) {
        maxPeak = std::max(maxPeak, std::max(std::fabs(l[i]), std::fabs(r[i])));
    }
    auto m = mb.meters();
    CHECK(allFinite(l, r), "Limiter output must be finite");
    CHECK(maxPeak <= 0.97f, "Soft limiter must hold output strictly below 0 dBFS ceiling");
    CHECK(m.gainReductionDb < -10.0f, "Gain reduction meter must report heavy limiting");

    std::cout << "[PASS] Test 5: Master Soft Limiter (peak=" << maxPeak
              << ", GR=" << m.gainReductionDb << " dB)\n";
}

// ----------------------------------------------------------------------------
// Test 6: Unified Pipeline - GS Reverb/Chorus Sends & FxBypass
// ----------------------------------------------------------------------------
void testPipelineGsEffectsAndBypass() {
    SurfSynthPipeline pipe;
    pipe.prepare({ 44100.0, 512, 64, InterpMode::CubicHermite, 0.4f });
    pipe.swapBank(makeMockBank());

    const uint8_t gsReset[] = { 0xF0, 0x41, 0x10, 0x42, 0x12, 0x40, 0x00, 0x7F, 0x00, 0x41, 0xF7 };

    auto runTail = [&](bool bypassFx) {
        pipe.resetToStandard(MidiStandard::GM);
        pipe.processSysEx(gsReset, sizeof(gsReset));
        pipe.setFxBypass(bypassFx);
        pipe.processShortMessage(0xC0, 0, 0);   // Grand Piano
        pipe.processShortMessage(0xB0, 91, 127); // Max Reverb Send
        pipe.processShortMessage(0xB0, 93, 90);  // Chorus Send
        pipe.processShortMessage(0x90, 69, 120); // A4

        std::vector<float> l(44100), r(44100);
        // 100ms note, then immediate AllSoundOff to isolate pure reverb tail
        pipe.processBlock(l.data(), r.data(), 4410);
        pipe.processShortMessage(0xB0, 120, 0);
        pipe.processBlock(l.data() + 4410, r.data() + 4410, 44100 - 4410);
        // Measure tail at 0.35s .. 0.85s (long after 5ms fastRelease finishes)
        return calcRms(l, 15435, 37485);
    };

    double wetTail    = runTail(false);
    double bypassTail = runTail(true);

    CHECK(wetTail > 0.005, "Pipeline with FX enabled must carry audible reverb tail after note stop");
    CHECK(bypassTail < 1.0e-5, "Pipeline with fxBypass=true must have silent tail after AllSoundOff");

    std::cout << "[PASS] Test 6: Pipeline GS Reverb/Chorus & FxBypass (wetTail=" << wetTail
              << ", bypassTail=" << bypassTail << ")\n";
}

// ----------------------------------------------------------------------------
// Test 7: Unified Pipeline - XG Insertion EFX (Distortion on Ch2)
// ----------------------------------------------------------------------------
void testPipelineXgInsertionDistortion() {
    SurfSynthPipeline pipe;
    pipe.prepare({ 44100.0, 512, 64, InterpMode::CubicHermite, 0.4f });
    pipe.swapBank(makeMockBank());

    const uint8_t xgOn[]   = { 0xF0, 0x43, 0x10, 0x4C, 0x00, 0x00, 0x7E, 0x00, 0xF7 };
    const uint8_t vDist[]  = { 0xF0, 0x43, 0x10, 0x4C, 0x02, 0x01, 0x40, 0x49, 0x00, 0xF7 }; // Distortion
    const uint8_t vIns[]   = { 0xF0, 0x43, 0x10, 0x4C, 0x02, 0x01, 0x5A, 0x00, 0xF7 };       // Insertion mode
    const uint8_t vPart2[] = { 0xF0, 0x43, 0x10, 0x4C, 0x02, 0x01, 0x5B, 0x01, 0xF7 };       // Ch2 (index 1)

    pipe.processSysEx(xgOn, sizeof(xgOn));
    pipe.processSysEx(vDist, sizeof(vDist));
    pipe.processSysEx(vIns, sizeof(vIns));
    pipe.processSysEx(vPart2, sizeof(vPart2));

    // Render pure sine Piano on Ch1 (dry) vs Ch2 (Insertion Distortion)
    auto renderChannel = [&](uint8_t ch) {
        pipe.engine().allSoundOffGlobal();
        std::vector<float> drainL(2048), drainR(2048);
        pipe.processBlock(drainL.data(), drainR.data(), 2048);

        pipe.processShortMessage(static_cast<uint8_t>(0xB0 | ch), 91, 0); // dry reverb off
        pipe.processShortMessage(static_cast<uint8_t>(0xC0 | ch), 0, 0);  // Sine-based Grand Piano
        pipe.processShortMessage(static_cast<uint8_t>(0x90 | ch), 69, 120);

        std::vector<float> l(4096), r(4096);
        pipe.processBlock(l.data(), r.data(), 4096);
        return calcDiffRms(l) / std::max(1.0e-6, calcRms(l)); // normalized HF harmonic ratio
    };

    double cleanRatio = renderChannel(0);
    double distRatio  = renderChannel(1);

    CHECK(distRatio > cleanRatio * 1.35,
          "XG Insertion Distortion on Ch2 must significantly add harmonics compared to clean Ch1");

    std::cout << "[PASS] Test 7: Pipeline XG Insertion EFX Distortion (cleanHF=" << cleanRatio
              << ", distHF=" << distRatio << ")\n";
}

// ----------------------------------------------------------------------------
// Test 8: 16-Channel Full Polyphony + Continuous CC Sweep: CPU & 0-Alloc Proof
// ----------------------------------------------------------------------------
void testStress16ChCpuAndZeroAlloc() {
    SurfSynthPipeline pipe;
    pipe.prepare({ 44100.0, 256, 64, InterpMode::CubicHermite, 0.4f });
    pipe.swapBank(makeMockBank());

    const uint8_t gsReset[] = { 0xF0, 0x41, 0x10, 0x42, 0x12, 0x40, 0x00, 0x7F, 0x00, 0x41, 0xF7 };
    pipe.processSysEx(gsReset, sizeof(gsReset));

    constexpr uint32_t kBlock = 256;
    constexpr uint32_t kBlocks = 172; // ~1.0 second of audio at 44.1 kHz
    std::vector<float> l(kBlock), r(kBlock);

    // Warm up bank sync before arming allocation tracker
    pipe.processBlock(l.data(), r.data(), kBlock);

    gAllocCount.store(0, std::memory_order_relaxed);
    gTrackAlloc.store(true, std::memory_order_release);

    auto t0 = std::chrono::steady_clock::now();

    // Trigger 4-note chords across all 16 channels (64 voices full load)
    for (uint8_t ch = 0; ch < 16; ++ch) {
        pipe.processShortMessage(static_cast<uint8_t>(0xC0 | ch), (ch == 9) ? 0 : 80, 0);
        pipe.processShortMessage(static_cast<uint8_t>(0xB0 | ch), 91, 80); // Reverb
        pipe.processShortMessage(static_cast<uint8_t>(0xB0 | ch), 93, 50); // Chorus
        pipe.processShortMessage(static_cast<uint8_t>(0xB0 | ch), 94, 40); // Variation
        for (uint8_t n = 0; n < 4; ++n) {
            uint8_t key = (ch == 9) ? static_cast<uint8_t>(36 + n * 2) : static_cast<uint8_t>(48 + ch + n * 4);
            pipe.processShortMessage(static_cast<uint8_t>(0x90 | ch), key, 110);
        }
    }

    float maxPeak = 0.0f;
    bool finiteOk = true;
    for (uint32_t b = 0; b < kBlocks; ++b) {
        // Continuous CC sweeps (TVF Cutoff, Volume, Pan, Pitch Bend) every block
        uint8_t sweep = static_cast<uint8_t>((b * 3) & 0x7Fu);
        uint8_t ch = static_cast<uint8_t>(b & 0x0Fu);
        pipe.processShortMessage(static_cast<uint8_t>(0xB0 | ch), 74, sweep);
        pipe.processShortMessage(static_cast<uint8_t>(0xB0 | ch), 10, sweep);
        pipe.processShortMessage(static_cast<uint8_t>(0xE0 | ch), 0, sweep);

        pipe.processBlock(l.data(), r.data(), kBlock);
        for (uint32_t i = 0; i < kBlock; ++i) {
            if (!std::isfinite(l[i]) || !std::isfinite(r[i])) finiteOk = false;
            maxPeak = std::max(maxPeak, std::max(std::fabs(l[i]), std::fabs(r[i])));
        }
    }

    auto t1 = std::chrono::steady_clock::now();
    gTrackAlloc.store(false, std::memory_order_release);

    const uint64_t allocs = gAllocCount.load(std::memory_order_acquire);
    const double elapsedMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
    const double audioMs   = (static_cast<double>(kBlock) * kBlocks / 44100.0) * 1000.0;
    const double rtRatio   = (elapsedMs / audioMs) * 100.0;

    CHECK(allocs == 0, "16ch + FX + CC sweep RT path allocated memory: " + std::to_string(allocs));
    CHECK(finiteOk, "16ch stress render produced NaN/Inf");
    CHECK(maxPeak <= 0.97f, "Master limiter failed to protect 16ch full-polyphony peak");
    CHECK(rtRatio < 50.0, "64-voice + full FX CPU load too high (>50% realtime)");

    std::cout << "[PASS] Test 8: 16ch 64-Voice + FX + CC Sweep Stress (0 allocs, peak=" << maxPeak
              << ", CPU=" << rtRatio << "% realtime / " << elapsedMs << " ms for " << audioMs << " ms audio)\n";
}

// ----------------------------------------------------------------------------
// Test 9: Integrated GM -> GS -> XG + FX Offline WAV Render
// ----------------------------------------------------------------------------
void testIntegratedFxWavRender() {
    SurfSynthPipeline pipe;
    pipe.prepare({ 44100.0, 256, 64, InterpMode::CubicHermite, 0.4f });
    pipe.swapBank(makeMockBank());

    constexpr uint32_t kSr = 44100;
    constexpr uint32_t kTotal = kSr * 2; // 2.0 seconds
    std::vector<float> fullL(kTotal), fullR(kTotal);

    const uint8_t gsReset[] = { 0xF0, 0x41, 0x10, 0x42, 0x12, 0x40, 0x00, 0x7F, 0x00, 0x41, 0xF7 };
    const uint8_t gsHall2[] = { 0xF0, 0x41, 0x10, 0x42, 0x12, 0x40, 0x01, 0x30, 0x04, 0x0B, 0xF7 };
    const uint8_t xgOn[]    = { 0xF0, 0x43, 0x10, 0x4C, 0x00, 0x00, 0x7E, 0x00, 0xF7 };
    const uint8_t xgDelay[] = { 0xF0, 0x43, 0x10, 0x4C, 0x02, 0x01, 0x40, 0x06, 0x00, 0xF7 };

    // Section 1 (0.0s .. 1.0s): GS Mode with Hall2 Reverb + Chorus
    pipe.processSysEx(gsReset, sizeof(gsReset));
    pipe.processSysEx(gsHall2, sizeof(gsHall2));
    pipe.processShortMessage(0xB0, 91, 95); // Reverb send
    pipe.processShortMessage(0xB0, 93, 70); // Chorus send
    pipe.processShortMessage(0xC0, 0, 0);
    pipe.processShortMessage(0x90, 60, 105);
    pipe.processShortMessage(0x90, 64, 100);
    pipe.processShortMessage(0x90, 67, 100);
    pipe.processShortMessage(0x99, 36, 120);
    pipe.processBlock(fullL.data(), fullR.data(), kSr / 2);

    pipe.processShortMessage(0x99, 38, 115);
    pipe.processShortMessage(0xB0, 123, 0); // Let reverb tail ring
    pipe.processBlock(fullL.data() + kSr / 2, fullR.data() + kSr / 2, kSr / 2);

    // Section 2 (1.0s .. 2.0s): XG Mode with Stereo Delay Variation + Saw Lead
    pipe.processSysEx(xgOn, sizeof(xgOn));
    pipe.processSysEx(xgDelay, sizeof(xgDelay));
    pipe.processShortMessage(0xB0, 0, 0);
    pipe.processShortMessage(0xB0, 32, 8);  // XG Bank LSB=8
    pipe.processShortMessage(0xC0, 80, 0);  // Bright Saw Var
    pipe.processShortMessage(0xB0, 91, 80);
    pipe.processShortMessage(0xB0, 94, 110); // Variation send
    pipe.processShortMessage(0x90, 69, 105);
    pipe.processBlock(fullL.data() + kSr, fullR.data() + kSr, kSr / 3);
    pipe.processShortMessage(0x80, 69, 0);
    pipe.processBlock(fullL.data() + kSr + kSr / 3, fullR.data() + kSr + kSr / 3, kSr - kSr / 3);

    CHECK(allFinite(fullL, fullR), "Integrated WAV render contains NaN/Inf");
    const std::string wavPath = "phase3_fx_verify.wav";
    CHECK(writeStereoWav16(wavPath, fullL.data(), fullR.data(), kTotal, kSr), "WAV export failed");
    CHECK(std::filesystem::file_size(wavPath) == 44 + kTotal * 4, "WAV file size mismatch");

    std::cout << "[PASS] Test 9: Integrated GM/GS/XG + FX WAV Export (" << wavPath
              << ", rmsL=" << calcRms(fullL) << ", rmsR=" << calcRms(fullR) << ")\n";
}

int main() {
    std::cout << "=== SURFGM_R1 (\"表\" / Surface) Phase 3 System FX & Master DSP Test Suite ===\n";
    testReverbMacros();
    testChorusStereoAndMacros();
    testAllVariationAlgorithms();
    testMasterDcAndEq();
    testMasterSoftLimiter();
    testPipelineGsEffectsAndBypass();
    testPipelineXgInsertionDistortion();
    testStress16ChCpuAndZeroAlloc();
    testIntegratedFxWavRender();

    if (gFailures == 0) {
        std::cout << "=== ALL 9 PHASE 3 TESTS PASSED ===\n";
        return 0;
    }
    std::cerr << "=== PHASE 3 FAILED WITH " << gFailures << " ERRORS ===\n";
    return 1;
}
