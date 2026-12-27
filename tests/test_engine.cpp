// SURFGM_R1 ("表" / Surface) - Phase 1 Engine Verification Suite
// Tests: SF2.01 parsing, MuseScore_General discovery, GM/GS/XG bank fallback,
//        4-bus + insertion routing, RT TVF/TVA modulation, Hi-Hat choke & drum keys,
//        polyphony/voice stealing, RT zero-allocation proof, lock-free bank hot-swap, WAV export.
#include "../src/engine/bank_resolver.hpp"
#include "../src/engine/sf2_parser.hpp"
#include "../src/engine/surf_engine.hpp"
#include "../src/engine/wav_writer.hpp"
#include "sf2_test_builder.hpp"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <new>
#include <string>
#include <thread>
#include <vector>

// Global allocation counter armed strictly during RT audio-path verification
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

static double calcRms(const std::vector<float>& buf) {
    double sum = 0.0;
    for (float x : buf) sum += static_cast<double>(x) * static_cast<double>(x);
    return buf.empty() ? 0.0 : std::sqrt(sum / static_cast<double>(buf.size()));
}

// High-frequency energy proxy via 1st-order difference RMS
static double calcDiffRms(const std::vector<float>& buf) {
    if (buf.size() < 2) return 0.0;
    double sum = 0.0;
    for (size_t i = 1; i < buf.size(); ++i) {
        double d = static_cast<double>(buf[i]) - static_cast<double>(buf[i - 1]);
        sum += d * d;
    }
    return std::sqrt(sum / static_cast<double>(buf.size() - 1));
}

// ----------------------------------------------------------------------------
// Test 1: SF2.01 Parser & Metadata
// ----------------------------------------------------------------------------
void testSf2Parser() {
    auto bytes = Sf2TestBuilder::buildMockMuseScoreGeneral();
    auto res = Sf2Parser::loadFromMemory(bytes.data(), bytes.size(), "mock_musescore");
    CHECK(res.ok(), "Mock SF2 should parse without error: " + res.error);
    CHECK(res.bank->info.name == "MuseScore_General (Synthetic Test)", "INAM metadata mismatch");
    CHECK(res.bank->presets.size() == 10, "Expected 10 presets");

    int32_t pianoIdx = res.bank->findPresetIndex(0, 0);
    CHECK(pianoIdx >= 0, "Bank 0 Prog 0 (Grand Piano) must exist");
    const auto& piano = res.bank->presets[static_cast<size_t>(pianoIdx)];
    CHECK(piano.regions.size() == 2, "Grand Piano should have 2 stereo zones (L/R)");
    CHECK(piano.regions[0].pan < -0.4f && piano.regions[1].pan > 0.4f, "Stereo pan zones mismatch");

    int32_t drumIdx = res.bank->findPresetIndex(128, 0);
    CHECK(drumIdx >= 0, "Bank 128 Prog 0 (Standard Kit) must exist");
    const auto& drum = res.bank->presets[static_cast<size_t>(drumIdx)];
    CHECK(drum.regions.size() == 4, "Standard Kit should have 4 regions");
    CHECK(drum.regions[2].exclusiveClass == 1 && drum.regions[3].exclusiveClass == 1,
          "Hi-Hat zones should share exclusiveClass 1");

    // Malformed buffer rejection
    const uint8_t bad[16] = { 'R', 'I', 'F', 'F', 8, 0, 0, 0, 'W', 'A', 'V', 'E', 0, 0, 0, 0 };
    auto badRes = Sf2Parser::loadFromMemory(bad, sizeof(bad));
    CHECK(!badRes.ok(), "Malformed RIFF should be rejected");
    std::cout << "[PASS] Test 1: SF2.01 Parser & Metadata\n";
}

// ----------------------------------------------------------------------------
// Test 2: MuseScore_General.sf2 Default Path Discovery
// ----------------------------------------------------------------------------
void testDefaultSoundFontDiscovery() {
    namespace fs = std::filesystem;
    fs::path tmpDir = fs::path("test_sf2_discovery");
    fs::path sfDir = tmpDir / "soundfonts";
    fs::create_directories(sfDir);
    fs::path mockPath = sfDir / BankResolver::kDefaultSoundFontFilename;
    CHECK(Sf2TestBuilder::writeMockFile(mockPath.string()), "Failed writing mock MuseScore_General.sf2");

    std::string found = BankResolver::findDefaultSoundFont("", tmpDir.string());
    CHECK(found == mockPath.string(), "Should discover MuseScore_General.sf2 in pluginDir/soundfonts/");

    SurfEngine engine;
    auto loadRes = engine.loadDefaultSoundFont("", tmpDir.string());
    CHECK(loadRes.ok(), "loadDefaultSoundFont failed: " + loadRes.error);
    CHECK(engine.activeBankName() == "MuseScore_General (Synthetic Test)", "Loaded bank name mismatch");

    fs::remove_all(tmpDir);
    std::cout << "[PASS] Test 2: MuseScore_General.sf2 Discovery\n";
}

// ----------------------------------------------------------------------------
// Test 3: GM / GS / XG Bank Resolution & Fallback Matrix
// ----------------------------------------------------------------------------
void testBankResolutionMatrix() {
    auto bytes = Sf2TestBuilder::buildMockMuseScoreGeneral();
    auto res = Sf2Parser::loadFromMemory(bytes.data(), bytes.size());
    CHECK(res.ok(), "Mock SF2 load failed");
    const SoundFontBank* bank = res.bank.get();

    BankResolver resolver;

    // GM: ignores Bank MSB=8, maps directly to Bank 0
    auto rGm = resolver.resolve(bank, MidiStandard::GM, false, 8, 0, 0);
    CHECK(rGm.valid() && rGm.resolvedBank == 0 && rGm.resolvedProgram == 0 && rGm.fallback == FallbackLevel::Exact,
          "GM must ignore Bank MSB and use Bank 0");

    // GS: MSB=8 Prog=0 -> Exact Bank 8 Prog 0 (Detuned Piano)
    auto rGsExact = resolver.resolve(bank, MidiStandard::GS, false, 8, 0, 0);
    CHECK(rGsExact.valid() && rGsExact.resolvedBank == 8 && rGsExact.resolvedProgram == 0 &&
              rGsExact.fallback == FallbackLevel::Exact,
          "GS MSB=8 should select Bank 8 Prog 0");

    // GS: Missing variation MSB=16 Prog=80 -> Capital Tone fallback to Bank 0 Prog 80
    auto rGsCap = resolver.resolve(bank, MidiStandard::GS, false, 16, 0, 80);
    CHECK(rGsCap.valid() && rGsCap.resolvedBank == 0 && rGsCap.resolvedProgram == 80 &&
              rGsCap.fallback == FallbackLevel::CapitalTone,
          "GS missing variation should fall back to Capital Tone (Bank 0)");

    // XG: MSB=0 LSB=8 Prog=80 -> Exact Bank 8 Prog 80
    auto rXgLsb = resolver.resolve(bank, MidiStandard::XG, false, 0, 8, 80);
    CHECK(rXgLsb.valid() && rXgLsb.resolvedBank == 8 && rXgLsb.resolvedProgram == 80 &&
              rXgLsb.fallback == FallbackLevel::Exact,
          "XG LSB=8 should select Bank 8 Prog 80");

    // XG: MSB=64 Prog=0 -> XG SFX Bank 64 Prog 0
    auto rXgSfx = resolver.resolve(bank, MidiStandard::XG, false, 64, 0, 0);
    CHECK(rXgSfx.valid() && rXgSfx.resolvedBank == 64 && rXgSfx.resolvedProgram == 0,
          "XG MSB=64 should select SFX Bank 64");

    // XG: MSB=127 Prog=8 -> Drum Room Kit (Bank 128 Prog 8)
    auto rXgDrum = resolver.resolve(bank, MidiStandard::XG, false, 127, 0, 8);
    CHECK(rXgDrum.valid() && rXgDrum.resolvedBank == 128 && rXgDrum.resolvedProgram == 8,
          "XG MSB=127 should route to Drum Bank 128");

    // XG: MSB=126 Prog=0 (XG SFX Kit) -> Alias to Bank 128 Prog 56 (SFX Kit)
    auto rXgSfxKit = resolver.resolve(bank, MidiStandard::XG, false, 126, 0, 0);
    CHECK(rXgSfxKit.valid() && rXgSfxKit.resolvedBank == 128 && rXgSfxKit.resolvedProgram == 56 &&
              rXgSfxKit.fallback == FallbackLevel::StandardAlias,
          "XG MSB=126 SFX Kit should alias to Bank 128 Prog 56");

    // Drum missing kit Prog=99 -> fallback to Standard Kit (128:0)
    auto rDrumFb = resolver.resolve(bank, MidiStandard::GS, true, 0, 0, 99);
    CHECK(rDrumFb.valid() && rDrumFb.resolvedBank == 128 && rDrumFb.resolvedProgram == 0 &&
              rDrumFb.fallback == FallbackLevel::DefaultDrum,
          "Missing drum kit should fall back to Standard Kit 128:0");

    // Custom override rule
    resolver.addOverride({ MidiStandard::XG, false, 0, 1, 0, 8, 0 });
    auto rOv = resolver.resolve(bank, MidiStandard::XG, false, 0, 1, 0);
    CHECK(rOv.valid() && rOv.resolvedBank == 8 && rOv.fallback == FallbackLevel::CustomOverride,
          "Custom override should take precedence");

    std::cout << "[PASS] Test 3: GM / GS / XG Bank Resolution & Fallback Matrix\n";
}

// ----------------------------------------------------------------------------
// Test 4: 4-Bus Multi-Bus Output & Insertion EFX Isolation
// ----------------------------------------------------------------------------
void testMultiBusAndInsertionRouting() {
    auto bytes = Sf2TestBuilder::buildMockMuseScoreGeneral();
    auto res = Sf2Parser::loadFromMemory(bytes.data(), bytes.size());
    SurfEngine engine;
    engine.prepare({ 44100.0, 64, InterpMode::CubicHermite, 0.4f, 0.0f });
    engine.swapBank(std::move(res.bank));
    engine.resetAll(MidiStandard::GS);

    engine.setChannelProgram(0, 0); // Grand Piano
    engine.setChannelReverbSend(0, 0.5f);
    engine.setChannelChorusSend(0, 0.25f);
    engine.setChannelVariationSend(0, 0.75f);
    engine.noteOn(0, 69, 110);

    constexpr uint32_t N = 1024;
    std::vector<float> dryL(N), dryR(N), revL(N), revR(N), choL(N), choR(N), varL(N), varR(N), insL(N), insR(N);
    AudioBusBlock buses{ dryL.data(), dryR.data(), revL.data(), revR.data(),
                         choL.data(), choR.data(), varL.data(), varR.data(),
                         insL.data(), insR.data() };
    engine.renderBlock(buses, N, true);

    double dryRms = calcRms(dryL);
    double revRms = calcRms(revL);
    double choRms = calcRms(choL);
    double varRms = calcRms(varL);
    double insRms = calcRms(insL);

    CHECK(dryRms > 0.05, "Dry bus should have audible signal");
    CHECK(std::fabs((revRms / dryRms) - 0.5) < 0.02, "Reverb send ratio should be ~0.5");
    CHECK(std::fabs((choRms / dryRms) - 0.25) < 0.02, "Chorus send ratio should be ~0.25");
    CHECK(std::fabs((varRms / dryRms) - 0.75) < 0.02, "Variation send ratio should be ~0.75");
    CHECK(insRms == 0.0, "Insertion bus should be silent when insertionEfx=false");

    // Enable Insertion EFX on channel 0 -> dry moves exclusively to insL/insR
    engine.setChannelInsertionEfx(0, true);
    engine.renderBlock(buses, N, true);
    CHECK(calcRms(dryL) == 0.0 && calcRms(dryR) == 0.0, "Dry bus must be silent when channel routed to Insertion EFX");
    CHECK(calcRms(insL) > 0.05 && calcRms(insR) > 0.05, "Insertion bus must receive channel signal");

    std::cout << "[PASS] Test 4: 4-Bus Multi-Bus Output & Insertion EFX Isolation\n";
}

// ----------------------------------------------------------------------------
// Test 5: Real-Time TVF Cutoff & TVA Release Modulation
// ----------------------------------------------------------------------------
void testRealtimeTvfAndTva() {
    auto bytes = Sf2TestBuilder::buildMockMuseScoreGeneral();
    auto res = Sf2Parser::loadFromMemory(bytes.data(), bytes.size());
    SurfEngine engine;
    engine.prepare({ 44100.0, 64, InterpMode::CubicHermite, 0.4f, 0.0f });
    engine.swapBank(std::move(res.bank));
    engine.resetAll(MidiStandard::GS);

    engine.setChannelProgram(0, 80); // Bright Saw Lead
    engine.noteOn(0, 57, 120);

    constexpr uint32_t N = 2048;
    std::vector<float> openL(N), openR(N), closedL(N), closedR(N);
    engine.renderStereo(openL.data(), openR.data(), N, true);

    // Close TVF cutoff significantly (-6000 cents -> ~620 Hz from ~19.9 kHz)
    engine.setChannelTvfCutoffOffset(0, -6500.0f);
    engine.renderStereo(closedL.data(), closedR.data(), N, true);

    double hfOpen   = calcDiffRms(openL);
    double hfClosed = calcDiffRms(closedL);
    CHECK(hfOpen > 0.02, "Open sawtooth should have high-frequency content");
    CHECK(hfClosed < hfOpen * 0.35, "Closing TVF cutoff in real time must sharply reduce HF harmonics");

    // Test TVA release extension
    engine.setChannelTvfCutoffOffset(0, 0.0f);
    engine.setChannelTvaOffsets(0, 0.0f, 0.0f, +2400.0f); // 4x longer release
    engine.noteOff(0, 57);
    std::vector<float> tailL(4410), tailR(4410);
    engine.renderStereo(tailL.data(), tailR.data(), 4410, true);
    CHECK(engine.activeVoiceCount() > 0 && calcRms(tailL) > 0.01,
          "Extended TVA release should keep voice sounding after 100ms");

    std::cout << "[PASS] Test 5: Real-Time TVF Cutoff & TVA Release Modulation\n";
}

// ----------------------------------------------------------------------------
// Test 6: Drum Exclusive Class (Hi-Hat Choke) & Per-Key Drum Overrides
// ----------------------------------------------------------------------------
void testDrumChokeAndPerKeyOverrides() {
    auto bytes = Sf2TestBuilder::buildMockMuseScoreGeneral();
    auto res = Sf2Parser::loadFromMemory(bytes.data(), bytes.size());
    SurfEngine engine;
    engine.prepare({ 44100.0, 64, InterpMode::CubicHermite, 0.4f, 0.0f });
    engine.swapBank(std::move(res.bank));
    engine.resetAll(MidiStandard::GS);

    // Ch9 (MIDI Ch10) is drum by default
    engine.noteOn(9, 46, 120); // Open Hi-Hat (exclusiveClass = 1)
    CHECK(engine.activeVoiceCount() == 1, "Open Hi-Hat should start 1 voice");

    std::vector<float> l(512), r(512);
    engine.renderStereo(l.data(), r.data(), 512, true);

    // Strike Closed Hi-Hat (key 42, same exclusiveClass = 1) -> Open HH must enter 5ms fastRelease
    engine.noteOn(9, 42, 120);
    // Render 15ms (662 samples) -> Open HH voice must finish and drop out
    std::vector<float> l2(1024), r2(1024);
    engine.renderStereo(l2.data(), r2.data(), 1024, true);
    CHECK(engine.activeVoiceCount() <= 1, "Open Hi-Hat should be choked by Closed Hi-Hat within 15ms");

    // Per-key drum pan override (hard right on Snare key 38)
    engine.allSoundOffGlobal();
    engine.renderStereo(l2.data(), r2.data(), 1024, true);
    engine.drumKeyParams(38).pan = +63;
    engine.drumKeyParams(38).reverbSend = 0.8f;
    engine.noteOn(9, 38, 120);

    std::vector<float> dryL(1024), dryR(1024), revL(1024), revR(1024);
    AudioBusBlock buses{ dryL.data(), dryR.data(), revL.data(), revR.data(),
                         nullptr, nullptr, nullptr, nullptr, nullptr, nullptr };
    engine.renderBlock(buses, 1024, true);
    CHECK(calcRms(dryR) > calcRms(dryL) * 5.0, "Drum key pan=+63 should pan Snare hard right");
    CHECK(calcRms(revR) > calcRms(dryR) * 0.75, "Drum key reverbSend=0.8 should drive reverb bus");

    std::cout << "[PASS] Test 6: Drum Hi-Hat Choke & Per-Key Overrides\n";
}

// ----------------------------------------------------------------------------
// Test 7: Polyphony Cap & Smart Voice Stealing
// ----------------------------------------------------------------------------
void testPolyphonyAndVoiceStealing() {
    auto bytes = Sf2TestBuilder::buildMockMuseScoreGeneral();
    auto res = Sf2Parser::loadFromMemory(bytes.data(), bytes.size());
    SurfEngine engine;
    engine.prepare({ 44100.0, 8, InterpMode::Linear, 0.4f, 0.0f }); // cap at 8 voices
    engine.swapBank(std::move(res.bank));
    engine.resetAll(MidiStandard::GM);

    engine.setChannelProgram(0, 80); // 1-zone Saw Lead
    for (uint8_t k = 48; k < 56; ++k) {
        engine.noteOn(0, k, 100);
    }
    CHECK(engine.activeVoiceCount() == 8, "Should fill all 8 voices");

    // Release two notes, then trigger 4 more -> releasing notes stolen first
    engine.noteOff(0, 48);
    engine.noteOff(0, 49);
    std::vector<float> bufL(256), bufR(256);
    engine.renderStereo(bufL.data(), bufR.data(), 256, true);

    for (uint8_t k = 60; k < 64; ++k) {
        engine.noteOn(0, k, 110);
    }
    CHECK(engine.activeVoiceCount() == 8, "Active voice count must never exceed maxPolyphony");
    CHECK(engine.totalVoicesStolen() >= 4, "Should have recorded stolen voices");

    std::cout << "[PASS] Test 7: Polyphony Limit & Smart Voice Stealing\n";
}

// ----------------------------------------------------------------------------
// Test 8: Real-Time Audio Path Zero-Allocation Proof
// ----------------------------------------------------------------------------
void testZeroAllocationOnAudioPath() {
    auto bytes = Sf2TestBuilder::buildMockMuseScoreGeneral();
    auto res = Sf2Parser::loadFromMemory(bytes.data(), bytes.size());
    SurfEngine engine;
    engine.prepare({ 44100.0, 64, InterpMode::CubicHermite, 0.4f, 0.0f });
    engine.swapBank(std::move(res.bank));
    engine.resetAll(MidiStandard::GM);

    constexpr uint32_t N = 256;
    std::vector<float> dryL(N), dryR(N), revL(N), revR(N), choL(N), choR(N), varL(N), varR(N);
    AudioBusBlock buses{ dryL.data(), dryR.data(), revL.data(), revR.data(),
                         choL.data(), choR.data(), varL.data(), varR.data(),
                         nullptr, nullptr };

    gAllocCount.store(0, std::memory_order_relaxed);
    gTrackAlloc.store(true, std::memory_order_release);

    engine.resetAll(MidiStandard::GS);
    for (uint8_t ch = 0; ch < 16; ++ch) {
        engine.setChannelBankMsb(ch, (ch % 2) ? 8 : 0);
        engine.setChannelProgram(ch, (ch == 9) ? 0 : 80);
        engine.setChannelVolume(ch, 0.8f);
        engine.setChannelTvfCutoffOffset(ch, -1200.0f);
        engine.noteOn(ch, static_cast<uint8_t>(48 + ch), 100);
    }
    for (int b = 0; b < 16; ++b) {
        engine.renderBlock(buses, N, true);
    }
    engine.resetAll(MidiStandard::XG);
    engine.noteOn(0, 60, 100);
    engine.renderBlock(buses, N, true);
    engine.noteOff(0, 60);
    engine.renderBlock(buses, N, true);

    gTrackAlloc.store(false, std::memory_order_release);
    uint64_t allocs = gAllocCount.load(std::memory_order_acquire);
    CHECK(allocs == 0, "RT audio path performed heap allocations: " + std::to_string(allocs));

    std::cout << "[PASS] Test 8: RT Audio Path Zero-Allocation Proof (0 allocs)\n";
}

// ----------------------------------------------------------------------------
// Test 9: Concurrent Lock-Free SoundFont Hot-Swap Stress Test
// ----------------------------------------------------------------------------
void testConcurrentLockFreeSwap() {
    auto bytes = Sf2TestBuilder::buildMockMuseScoreGeneral();
    SurfEngine engine;
    engine.prepare({ 44100.0, 64, InterpMode::CubicHermite, 0.4f, 0.0f });
    {
        auto r0 = Sf2Parser::loadFromMemory(bytes.data(), bytes.size(), "initial");
        engine.swapBank(std::move(r0.bank));
    }

    std::atomic<bool> stopAudio{false};
    std::atomic<uint32_t> blocksRendered{0};

    std::thread audioThread([&]() {
        std::vector<float> l(128), r(128);
        uint32_t iter = 0;
        while (!stopAudio.load(std::memory_order_acquire) || blocksRendered.load() < 200) {
            if ((iter % 5) == 0) {
                engine.noteOn(0, static_cast<uint8_t>(60 + (iter % 12)), 100);
            }
            engine.renderStereo(l.data(), r.data(), 128, true);
            blocksRendered.fetch_add(1, std::memory_order_release);
            ++iter;
            if (iter > 2000) break;
        }
    });

    for (int i = 0; i < 20; ++i) {
        auto rNew = Sf2Parser::loadFromMemory(bytes.data(), bytes.size(), "swap_" + std::to_string(i));
        CHECK(rNew.ok(), "Concurrent SF2 parse failed");
        engine.swapBank(std::move(rNew.bank));
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    stopAudio.store(true, std::memory_order_release);
    audioThread.join();

    // One final render on audio thread ensures latest generation is acked
    std::vector<float> l(64), r(64);
    engine.renderStereo(l.data(), r.data(), 64, true);
    engine.reclaimRetiredBanks();

    CHECK(blocksRendered.load() >= 200, "Audio thread should complete stress render");
    std::cout << "[PASS] Test 9: Concurrent Lock-Free SoundFont Hot-Swap (" << blocksRendered.load() << " blocks)\n";
}

// ----------------------------------------------------------------------------
// Test 10: Offline Multi-Channel WAV Render Verification
// ----------------------------------------------------------------------------
void testOfflineWavExport() {
    auto bytes = Sf2TestBuilder::buildMockMuseScoreGeneral();
    auto res = Sf2Parser::loadFromMemory(bytes.data(), bytes.size());
    SurfEngine engine;
    engine.prepare({ 44100.0, 64, InterpMode::CubicHermite, 0.4f, -3.0f });
    engine.swapBank(std::move(res.bank));
    engine.resetAll(MidiStandard::GM);

    engine.setChannelProgram(0, 0);  // Grand Piano
    engine.setChannelProgram(1, 80); // Saw Lead
    engine.setChannelPan(0, -0.3f);
    engine.setChannelPan(1, +0.3f);

    constexpr uint32_t kSr = 44100;
    constexpr uint32_t kTotal = kSr; // 1.0 second
    constexpr uint32_t kBlock = 256;
    std::vector<float> fullL(kTotal), fullR(kTotal);

    engine.noteOn(0, 60, 100);
    engine.noteOn(0, 64, 95);
    engine.noteOn(0, 67, 95);
    engine.noteOn(9, 36, 120); // Kick
    engine.noteOn(9, 46, 90);  // Open HH

    uint32_t pos = 0;
    bool ledTriggered = false;
    bool hhChoked = false;
    bool released = false;

    while (pos < kTotal) {
        uint32_t n = std::min(kBlock, kTotal - pos);
        if (!ledTriggered && pos >= kSr / 4) {
            engine.noteOn(1, 72, 100);
            engine.noteOn(9, 38, 110); // Snare
            ledTriggered = true;
        }
        if (!hhChoked && pos >= kSr / 2) {
            engine.noteOn(9, 42, 110); // Closed HH chokes Open HH
            engine.setChannelTvfCutoffOffset(1, -3600.0f);
            hhChoked = true;
        }
        if (!released && pos >= (kSr * 3) / 4) {
            engine.allNotesOff(0);
            engine.allNotesOff(1);
            released = true;
        }

        engine.renderStereo(fullL.data() + pos, fullR.data() + pos, n, true);
        pos += n;
    }

    bool finiteOk = true;
    float peak = 0.0f;
    for (uint32_t i = 0; i < kTotal; ++i) {
        if (!std::isfinite(fullL[i]) || !std::isfinite(fullR[i])) { finiteOk = false; break; }
        peak = std::max(peak, std::max(std::fabs(fullL[i]), std::fabs(fullR[i])));
    }
    CHECK(finiteOk, "Rendered audio contains NaN or Inf");
    CHECK(peak > 0.05f && peak < 2.0f, "Rendered peak amplitude out of expected range");

    const std::string wavPath = "phase1_verify.wav";
    CHECK(writeStereoWav16(wavPath, fullL.data(), fullR.data(), kTotal, kSr), "WAV write failed");
    CHECK(std::filesystem::file_size(wavPath) == 44 + kTotal * 4, "WAV file size mismatch");

    std::cout << "[PASS] Test 10: Offline WAV Export (" << wavPath
              << ", peak=" << peak << ", rmsL=" << calcRms(fullL) << ")\n";
}

int main() {
    std::cout << "=== SURFGM_R1 (\"表\" / Surface) Phase 1 Test Suite ===\n";
    testSf2Parser();
    testDefaultSoundFontDiscovery();
    testBankResolutionMatrix();
    testMultiBusAndInsertionRouting();
    testRealtimeTvfAndTva();
    testDrumChokeAndPerKeyOverrides();
    testPolyphonyAndVoiceStealing();
    testZeroAllocationOnAudioPath();
    testConcurrentLockFreeSwap();
    testOfflineWavExport();

    if (gFailures == 0) {
        std::cout << "=== ALL 10 PHASE 1 TESTS PASSED ===\n";
        return 0;
    }
    std::cerr << "=== PHASE 1 FAILED WITH " << gFailures << " ERRORS ===\n";
    return 1;
}
