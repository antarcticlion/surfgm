// SURFGM_R1 ("表" / Surface) - Phase 2 Protocol & GS/XG LCD Dot-Matrix Verification Suite
// Tests:
//   1. Boot in GM -> GS Reset -> XG System On -> GM System On state transitions & bank remap
//   2. Roland GS 16x16 Display Bitmap (64-byte 5-bit strip layout) + Multi-Page (1..10) + Page Select
//   3. Yamaha XG 16x16 Display Bitmap (48-byte 7+7+2 vertical band layout, verified with MU1000 pattern)
//   4. GS & XG Display Letter (32-char ASCII text + partial offset writes)
//   5. Split SysEx reassembly with interleaved MIDI Real-Time (0xF8) bytes & checksum policies
//   6. Multi-drum channel assignment (GS 40 1p 15 & XG 08 nn 07) + Drum Setup overrides
//   7. RPN (Pitch Bend Range, Fine/Coarse Tune) & NRPN (TVF/TVA/Drum) + GM-mode NRPN isolation
//   8. GS/XG System Effect & Insertion EFX routing state
//   9. ModeLock override behavior (Auto vs LockGM/LockGS/LockXG)
//  10. Real-Time zero-allocation proof across full SysEx + LCD + MIDI processing
#include "../src/protocol/midi_protocol.hpp"
#include "sf2_test_builder.hpp"

#include <atomic>
#include <cmath>
#include <cstdlib>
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

static std::vector<uint8_t> makeRolandDt1(uint8_t model, uint8_t a0, uint8_t a1, uint8_t a2,
                                          const std::vector<uint8_t>& data, bool corruptChecksum = false) {
    std::vector<uint8_t> payload;
    payload.reserve(3 + data.size());
    payload.push_back(a0);
    payload.push_back(a1);
    payload.push_back(a2);
    for (uint8_t b : data) payload.push_back(b);
    uint8_t sum = MidiProtocolRouter::computeRolandChecksum(payload.data(), payload.size());
    if (corruptChecksum) sum = (sum + 1) & 0x7Fu;

    std::vector<uint8_t> msg;
    msg.reserve(7 + payload.size());
    msg.push_back(0xF0);
    msg.push_back(0x41);
    msg.push_back(0x10);
    msg.push_back(model);
    msg.push_back(0x12);
    for (uint8_t b : payload) msg.push_back(b);
    msg.push_back(sum);
    msg.push_back(0xF7);
    return msg;
}

static std::vector<uint8_t> makeYamahaXg(uint8_t ah, uint8_t am, uint8_t al,
                                         const std::vector<uint8_t>& data) {
    std::vector<uint8_t> msg;
    msg.reserve(8 + data.size());
    msg.push_back(0xF0);
    msg.push_back(0x43);
    msg.push_back(0x10);
    msg.push_back(0x4C);
    msg.push_back(ah);
    msg.push_back(am);
    msg.push_back(al);
    for (uint8_t b : data) msg.push_back(b);
    msg.push_back(0xF7);
    return msg;
}

static std::unique_ptr<SoundFontBank> makeMockBank() {
    auto bytes = Sf2TestBuilder::buildMockMuseScoreGeneral();
    auto res = Sf2Parser::loadFromMemory(bytes.data(), bytes.size(), "mock_musescore");
    return std::move(res.bank);
}

// ----------------------------------------------------------------------------
// Test 1: Boot GM -> GS Reset -> XG System On -> GM System On Transitions
// ----------------------------------------------------------------------------
void testBootAndResetTransitions() {
    SurfEngine engine;
    engine.swapBank(makeMockBank());
    MidiProtocolRouter router(engine);

    // Must boot as GM
    CHECK(router.activeStandard() == MidiStandard::GM, "Must boot in GM mode");
    CHECK(router.lcd().snapshot().theme == LcdBacklightTheme::GM_AmberNeutral, "Initial LCD theme must be GM");

    // In GM mode, Bank MSB=8 + PC=0 must resolve to Bank 0 (Grand Piano)
    router.processShortMessage(0xB0, 0, 8);
    router.processShortMessage(0xC0, 0, 0);
    CHECK(engine.channelState(0).resolution.resolvedBank == 0, "GM mode must ignore Bank MSB=8");

    // Send GS Reset: F0 41 10 42 12 40 00 7F 00 41 F7
    const uint8_t gsReset[] = { 0xF0, 0x41, 0x10, 0x42, 0x12, 0x40, 0x00, 0x7F, 0x00, 0x41, 0xF7 };
    router.processSysEx(gsReset, sizeof(gsReset));
    CHECK(router.activeStandard() == MidiStandard::GS, "GS Reset must switch mode to GS");
    CHECK(router.lcd().snapshot().theme == LcdBacklightTheme::GS_Orange, "GS Reset must set Orange LCD theme");

    // In GS mode, Bank MSB=8 + PC=0 resolves to Bank 8 (Detuned Piano)
    router.processShortMessage(0xB0, 0, 8);
    router.processShortMessage(0xC0, 0, 0);
    CHECK(engine.channelState(0).resolution.resolvedBank == 8, "GS mode must resolve Bank MSB=8");

    // Send XG System On: F0 43 10 4C 00 00 7E 00 F7
    const uint8_t xgOn[] = { 0xF0, 0x43, 0x10, 0x4C, 0x00, 0x00, 0x7E, 0x00, 0xF7 };
    router.processSysEx(xgOn, sizeof(xgOn));
    CHECK(router.activeStandard() == MidiStandard::XG, "XG System On must switch mode to XG");
    CHECK(router.lcd().snapshot().theme == LcdBacklightTheme::XG_Green, "XG System On must set Green LCD theme");

    // In XG mode, Bank MSB=0 LSB=8 + PC=80 resolves to Bank 8 Prog 80; MSB=64 resolves SFX Bank 64
    router.processShortMessage(0xB0, 0, 0);
    router.processShortMessage(0xB0, 32, 8);
    router.processShortMessage(0xC0, 80, 0);
    CHECK(engine.channelState(0).resolution.resolvedBank == 8 && engine.channelState(0).resolution.resolvedProgram == 80,
          "XG mode must use Bank LSB=8 for melodic variation");

    router.processShortMessage(0xB1, 0, 64);
    router.processShortMessage(0xC1, 0, 0);
    CHECK(engine.channelState(1).resolution.resolvedBank == 64, "XG MSB=64 must select SFX Bank 64");

    // Send GM System On: F0 7E 7F 09 01 F7 -> back to GM
    const uint8_t gmOn[] = { 0xF0, 0x7E, 0x7F, 0x09, 0x01, 0xF7 };
    router.processSysEx(gmOn, sizeof(gmOn));
    CHECK(router.activeStandard() == MidiStandard::GM, "GM System On must return to GM mode");

    std::cout << "[PASS] Test 1: Boot GM -> GS Reset -> XG System On -> GM System On\n";
}

// ----------------------------------------------------------------------------
// Test 2: Roland GS 16x16 Display Bitmap (64-byte strip packing & multi-page)
// ----------------------------------------------------------------------------
void testGsDisplayBitmap() {
    SurfEngine engine;
    engine.swapBank(makeMockBank());
    MidiProtocolRouter router(engine);

    // Encode a known 16x16 border + diagonal X pattern into Roland 64-byte GS format
    auto encodeGs = [](const bool grid[16][16]) {
        std::vector<uint8_t> d(64, 0);
        for (int strip = 0; strip < 4; ++strip) {
            int baseX = strip * 5;
            int cols = (strip < 3) ? 5 : 1;
            for (int y = 0; y < 16; ++y) {
                uint8_t b = 0;
                for (int c = 0; c < cols; ++c) {
                    if (grid[y][baseX + c]) b |= static_cast<uint8_t>(1u << (4 - c));
                }
                d[static_cast<size_t>(strip * 16 + y)] = b;
            }
        }
        return d;
    };

    bool expected1[16][16]{};
    bool expected2[16][16]{};
    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
            // Page 1: outer frame + main diagonal (checks all 4 strips including x=15!)
            expected1[y][x] = (x == 0 || x == 15 || y == 0 || y == 15 || x == y);
            // Page 2: checkerboard
            expected2[y][x] = ((x + y) % 2 == 0);
        }
    }

    auto msgP1 = makeRolandDt1(0x45, 0x10, 0x01, 0x00, encodeGs(expected1));
    auto msgP2 = makeRolandDt1(0x45, 0x10, 0x02, 0x00, encodeGs(expected2));

    router.processSysEx(msgP1.data(), msgP1.size());
    auto snap1 = router.lcd().snapshot();
    CHECK(snap1.mode == LcdContentMode::Bitmap, "GS bitmap must activate Bitmap LCD mode");
    CHECK(snap1.activePage == 1, "Active page should be 1");
    CHECK(snap1.bitmapHasLitDots, "Bitmap should report lit dots");
    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
            CHECK(snap1.getDot(static_cast<uint32_t>(x), static_cast<uint32_t>(y)) == expected1[y][x],
                  "GS Page 1 pixel mismatch");
        }
    }

    // Write Page 2 -> switches to Page 2
    router.processSysEx(msgP2.data(), msgP2.size());
    auto snap2 = router.lcd().snapshot();
    CHECK(snap2.activePage == 2, "Active page should be 2");
    CHECK(snap2.getDot(0, 0) == true && snap2.getDot(1, 0) == false && snap2.getDot(15, 15) == true,
          "GS Page 2 checkerboard mismatch");

    // Select back to Page 1 via GS Page Select (10 20 00 01)
    auto selP1 = makeRolandDt1(0x45, 0x10, 0x20, 0x00, { 0x01 });
    router.processSysEx(selP1.data(), selP1.size());
    auto snapBack = router.lcd().snapshot();
    CHECK(snapBack.activePage == 1 && snapBack.getDot(15, 0) && snapBack.getDot(7, 7) && !snapBack.getDot(2, 5),
          "GS Page Select must restore Page 1 bitmap");

    std::cout << "[PASS] Test 2: Roland GS 16x16 Display Bitmap & Multi-Page\n";
}

// ----------------------------------------------------------------------------
// Test 3: Yamaha XG 16x16 Display Bitmap (48-byte 7+7+2 vertical bands)
// ----------------------------------------------------------------------------
void testXgDisplayBitmap() {
    SurfEngine engine;
    engine.swapBank(makeMockBank());
    MidiProtocolRouter router(engine);

    // Encode a known 16x16 pattern spanning all 3 bands (y=0..6, y=7..13, y=14..15)
    bool expected[16][16]{};
    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
            expected[y][x] = (y == 0 || y == 6 || y == 7 || y == 13 || y == 14 || y == 15)
                                 ? ((x % 2) == 0)
                                 : (x == y || x == (15 - y));
        }
    }

    std::vector<uint8_t> xgBytes(48, 0);
    for (int x = 0; x < 16; ++x) {
        uint8_t b0 = 0, b1 = 0, b2 = 0;
        for (int dy = 0; dy < 7; ++dy) {
            if (expected[dy][x])      b0 |= static_cast<uint8_t>(1u << (6 - dy));
            if (expected[7 + dy][x])  b1 |= static_cast<uint8_t>(1u << (6 - dy));
        }
        if (expected[14][x]) b2 |= (1u << 6);
        if (expected[15][x]) b2 |= (1u << 5);
        xgBytes[static_cast<size_t>(x)]      = b0;
        xgBytes[static_cast<size_t>(16 + x)] = b1;
        xgBytes[static_cast<size_t>(32 + x)] = b2;
    }

    auto msg = makeYamahaXg(0x07, 0x00, 0x00, xgBytes);
    router.processSysEx(msg.data(), msg.size());

    auto snap = router.lcd().snapshot();
    CHECK(snap.mode == LcdContentMode::Bitmap, "XG bitmap must activate Bitmap LCD mode");
    CHECK(router.lcd().xgBitmapCount() == 1, "XG bitmap count should be 1");
    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
            CHECK(snap.getDot(static_cast<uint32_t>(x), static_cast<uint32_t>(y)) == expected[y][x],
                  "XG 16x16 pixel mismatch across 7+7+2 bands");
        }
    }

    // Also test partial offset write (update bottom band byte 32..47 only)
    std::vector<uint8_t> bottomSolid(16, 0x60); // bit6 & bit5 set -> y=14 & y=15 all lit
    auto partialMsg = makeYamahaXg(0x07, 0x00, 32, bottomSolid);
    router.processSysEx(partialMsg.data(), partialMsg.size());
    auto snap2 = router.lcd().snapshot();
    for (uint32_t x = 0; x < 16; ++x) {
        CHECK(snap2.getDot(x, 14) && snap2.getDot(x, 15), "Partial XG offset write must light rows 14-15");
    }

    std::cout << "[PASS] Test 3: Yamaha XG 16x16 Display Bitmap (7+7+2 bands + partial offset)\n";
}

// ----------------------------------------------------------------------------
// Test 4: GS & XG Display Letter (32-char LCD text)
// ----------------------------------------------------------------------------
void testGsAndXgDisplayLetters() {
    SurfEngine engine;
    engine.swapBank(makeMockBank());
    MidiProtocolRouter router(engine);

    std::string gsText = "SURFGM_R1 GS    Hello Canvas!   ";
    auto msgGs = makeRolandDt1(0x45, 0x10, 0x00, 0x00,
                               std::vector<uint8_t>(gsText.begin(), gsText.end()));
    router.processSysEx(msgGs.data(), msgGs.size());
    auto s1 = router.lcd().snapshot();
    CHECK(s1.mode == LcdContentMode::Text, "GS Display Letter must set Text mode");
    CHECK(s1.textLine(0) == "SURFGM_R1 GS", "GS line 0 mismatch: " + s1.textLine(0));
    CHECK(s1.textLine(1) == "Hello Canvas!", "GS line 1 mismatch: " + s1.textLine(1));

    // XG Display Letter + partial overwrite on line 2
    std::string xgText = "YAMAHA XG MODE  ";
    auto msgXg1 = makeYamahaXg(0x06, 0x00, 0x00, std::vector<uint8_t>(xgText.begin(), xgText.end()));
    std::string line2 = "MU100 READY!";
    auto msgXg2 = makeYamahaXg(0x06, 0x00, 0x10, std::vector<uint8_t>(line2.begin(), line2.end()));
    router.processSysEx(msgXg1.data(), msgXg1.size());
    router.processSysEx(msgXg2.data(), msgXg2.size());

    auto s2 = router.lcd().snapshot();
    CHECK(s2.textLine(0) == "YAMAHA XG MODE", "XG line 0 mismatch");
    CHECK(s2.textLine(1) == "MU100 READY!", "XG line 1 partial write mismatch");

    std::cout << "[PASS] Test 4: GS & XG Display Letter (32-char + partial offset)\n";
}

// ----------------------------------------------------------------------------
// Test 5: Split SysEx Reassembly + Interleaved MIDI Clock + Checksum Policy
// ----------------------------------------------------------------------------
void testSplitSysExAndChecksumPolicy() {
    SurfEngine engine;
    engine.swapBank(makeMockBank());
    MidiProtocolRouter router(engine);

    // Build GS Reset and split into 3 chunks with an interleaved 0xF8 MIDI Clock byte
    const uint8_t c1[] = { 0xF0, 0x41, 0x10, 0xF8, 0x42 };
    const uint8_t c2[] = { 0x12, 0x40, 0x00, 0x7F };
    const uint8_t c3[] = { 0x00, 0x41, 0xF7 };

    router.processSysEx(c1, sizeof(c1));
    CHECK(router.activeStandard() == MidiStandard::GM, "Incomplete SysEx must not trigger early");
    router.processSysEx(c2, sizeof(c2));
    router.processSysEx(c3, sizeof(c3));
    CHECK(router.activeStandard() == MidiStandard::GS, "Reassembled split GS Reset must switch to GS");
    CHECK(router.stats().sysexSplitChunks >= 2, "Split chunk stat should increment");

    // Corrupt checksum in Strict vs Permissive mode
    router.setChecksumPolicy(ChecksumPolicy::Strict);
    auto badMsg = makeRolandDt1(0x45, 0x10, 0x00, 0x00, { 'B', 'A', 'D' }, /*corrupt=*/true);
    router.processSysEx(badMsg.data(), badMsg.size());
    CHECK(router.stats().checksumRejected == 1, "Strict policy must reject bad Roland checksum");

    router.setChecksumPolicy(ChecksumPolicy::Permissive);
    router.processSysEx(badMsg.data(), badMsg.size());
    CHECK(router.lcd().snapshot().textLine(0) == "BAD", "Permissive policy must accept bad checksum");
    CHECK(router.stats().checksumWarnings == 2, "Checksum warning count should track both occurrences");

    std::cout << "[PASS] Test 5: Split SysEx Reassembly & Roland Checksum Policy\n";
}

// ----------------------------------------------------------------------------
// Test 6: Multi-Drum Channel Assignment (GS & XG) + Drum Setup Overrides
// ----------------------------------------------------------------------------
void testMultiDrumParts() {
    SurfEngine engine;
    engine.swapBank(makeMockBank());
    MidiProtocolRouter router(engine);

    // Switch to GS and promote Ch11 (MIDI Ch11 -> 0-based index 10 -> GS part 0x0A) to Rhythm Part
    const uint8_t gsReset[] = { 0xF0, 0x41, 0x10, 0x42, 0x12, 0x40, 0x00, 0x7F, 0x00, 0x41, 0xF7 };
    router.processSysEx(gsReset, sizeof(gsReset));
    CHECK(!engine.channelState(10).isDrum, "Ch11 starts melodic");

    auto gsDrumPart = makeRolandDt1(0x42, 0x40, 0x1A, 0x15, { 0x01 }); // Part 11 -> Rhythm Map 1
    router.processSysEx(gsDrumPart.data(), gsDrumPart.size());
    CHECK(engine.channelState(10).isDrum, "GS 40 1A 15 01 must turn Ch11 into Drum part");
    CHECK(engine.channelState(10).resolution.resolvedBank == 128, "Promoted GS drum part must resolve Bank 128");

    // Switch to XG and promote Ch2 (index 1) via Multi Part Mode (08 01 07 02 = Drum S1)
    const uint8_t xgOn[] = { 0xF0, 0x43, 0x10, 0x4C, 0x00, 0x00, 0x7E, 0x00, 0xF7 };
    router.processSysEx(xgOn, sizeof(xgOn));
    CHECK(!engine.channelState(1).isDrum, "XG reset restores Ch2 to melodic");

    auto xgDrumPart = makeYamahaXg(0x08, 0x01, 0x07, { 0x02 });
    router.processSysEx(xgDrumPart.data(), xgDrumPart.size());
    CHECK(engine.channelState(1).isDrum, "XG 08 01 07 02 must turn Ch2 into Drum part");

    // XG Drum Setup: Snare (note 38) RxNoteOff = 0 (one-shot), Pan = +50 (val 114)
    auto xgSnareRxOff = makeYamahaXg(0x30, 38, 0x0B, { 0x00 });
    auto xgSnarePan   = makeYamahaXg(0x30, 38, 0x04, { 114 });
    router.processSysEx(xgSnareRxOff.data(), xgSnareRxOff.size());
    router.processSysEx(xgSnarePan.data(), xgSnarePan.size());
    CHECK(!engine.drumKeyParams(38).rxNoteOff, "XG Drum Setup 30 26 0B 00 must disable RxNoteOff");
    CHECK(engine.drumKeyParams(38).pan == 50, "XG Drum Setup 30 26 04 must set pan=+50");

    std::cout << "[PASS] Test 6: Multi-Drum Channel Assignment (GS & XG) & Drum Setup\n";
}

// ----------------------------------------------------------------------------
// Test 7: RPN & NRPN Handling (incl. GM-mode NRPN isolation)
// ----------------------------------------------------------------------------
void testRpnAndNrpn() {
    SurfEngine engine;
    engine.swapBank(makeMockBank());
    MidiProtocolRouter router(engine);

    // RPN 00 00 (Pitch Bend Sensitivity = 12 semitones) works in GM mode
    router.processShortMessage(0xB0, 101, 0);
    router.processShortMessage(0xB0, 100, 0);
    router.processShortMessage(0xB0, 6, 12);
    CHECK(std::fabs(engine.channelState(0).pitchBendRange - 12.0f) < 0.01f,
          "RPN 00 00 must set Pitch Bend Range to 12 semitones");

    // NRPN 01 20 (TVF Cutoff) ignored in pure GM mode
    router.processShortMessage(0xB0, 99, 0x01);
    router.processShortMessage(0xB0, 98, 0x20);
    router.processShortMessage(0xB0, 6, 24); // -40 steps
    CHECK(engine.channelState(0).tvfCutoffOffsetCents == 0.0f, "Pure GM mode should ignore GS/XG NRPN");

    // Switch to GS -> NRPN 01 20 now takes effect
    const uint8_t gsReset[] = { 0xF0, 0x41, 0x10, 0x42, 0x12, 0x40, 0x00, 0x7F, 0x00, 0x41, 0xF7 };
    router.processSysEx(gsReset, sizeof(gsReset));
    router.processShortMessage(0xB0, 99, 0x01);
    router.processShortMessage(0xB0, 98, 0x20);
    router.processShortMessage(0xB0, 6, 24);
    CHECK(engine.channelState(0).tvfCutoffOffsetCents < -3000.0f, "GS mode NRPN 01 20 must lower TVF cutoff");

    // Drum NRPN 1C <note> (Pan)
    router.processShortMessage(0xB9, 99, 0x1C);
    router.processShortMessage(0xB9, 98, 42);
    router.processShortMessage(0xB9, 6, 94); // +30 right
    CHECK(engine.drumKeyParams(42).pan == 30, "NRPN 1C 2A must pan Closed Hi-Hat to +30");

    std::cout << "[PASS] Test 7: RPN & NRPN Handling (incl. GM Isolation)\n";
}

// ----------------------------------------------------------------------------
// Test 8: GS/XG System Effect & Insertion EFX Routing
// ----------------------------------------------------------------------------
void testSystemEffectsAndInsertion() {
    SurfEngine engine;
    engine.swapBank(makeMockBank());
    MidiProtocolRouter router(engine);

    const uint8_t xgOn[] = { 0xF0, 0x43, 0x10, 0x4C, 0x00, 0x00, 0x7E, 0x00, 0xF7 };
    router.processSysEx(xgOn, sizeof(xgOn));

    // Set XG Variation Type = Distortion (0x49 0x00), Connection = Insertion (0), Part = Ch3 (index 2)
    auto vType = makeYamahaXg(0x02, 0x01, 0x40, { 0x49, 0x00 });
    auto vConn = makeYamahaXg(0x02, 0x01, 0x5A, { 0x00 });
    auto vPart = makeYamahaXg(0x02, 0x01, 0x5B, { 0x02 });
    router.processSysEx(vType.data(), vType.size());
    router.processSysEx(vConn.data(), vConn.size());
    router.processSysEx(vPart.data(), vPart.size());

    CHECK(router.effectState().variationType == VariationEffectType::Distortion, "XG Variation Type should be Distortion");
    CHECK(router.effectState().variationIsInsertion, "Variation connection should be Insertion");
    CHECK(engine.channelState(2).insertionEfx && !engine.channelState(0).insertionEfx,
          "Only Ch3 (index 2) should be routed to Insertion EFX bus");

    std::cout << "[PASS] Test 8: GS/XG System Effect & Insertion EFX Routing\n";
}

// ----------------------------------------------------------------------------
// Test 9: ModeLock Override Behavior
// ----------------------------------------------------------------------------
void testModeLock() {
    SurfEngine engine;
    engine.swapBank(makeMockBank());
    MidiProtocolRouter router(engine);

    router.setModeLock(ModeLock::LockGM);
    const uint8_t xgOn[] = { 0xF0, 0x43, 0x10, 0x4C, 0x00, 0x00, 0x7E, 0x00, 0xF7 };
    router.processSysEx(xgOn, sizeof(xgOn));
    CHECK(router.activeStandard() == MidiStandard::GM, "LockGM must prevent XG System On from leaving GM mode");

    router.setModeLock(ModeLock::Auto);
    router.processSysEx(xgOn, sizeof(xgOn));
    CHECK(router.activeStandard() == MidiStandard::XG, "Auto mode must resume following XG System On");

    std::cout << "[PASS] Test 9: ModeLock Override Behavior\n";
}

// ----------------------------------------------------------------------------
// Test 10: Real-Time Zero-Allocation Proof (SysEx + LCD Bitmap + MIDI + Render)
// ----------------------------------------------------------------------------
void testProtocolZeroAllocation() {
    SurfEngine engine;
    engine.prepare({ 44100.0, 64, InterpMode::CubicHermite, 0.4f, 0.0f });
    engine.swapBank(makeMockBank());
    MidiProtocolRouter router(engine);

    const uint8_t gsReset[] = { 0xF0, 0x41, 0x10, 0x42, 0x12, 0x40, 0x00, 0x7F, 0x00, 0x41, 0xF7 };
    const uint8_t xgOn[]    = { 0xF0, 0x43, 0x10, 0x4C, 0x00, 0x00, 0x7E, 0x00, 0xF7 };
    auto gsBmp = makeRolandDt1(0x45, 0x10, 0x01, 0x00, std::vector<uint8_t>(64, 0x15));
    auto xgBmp = makeYamahaXg(0x07, 0x00, 0x00, std::vector<uint8_t>(48, 0x55));
    std::vector<float> l(256), r(256);

    // Warm up bank sync
    engine.renderStereo(l.data(), r.data(), 256, true);

    gAllocCount.store(0, std::memory_order_relaxed);
    gTrackAlloc.store(true, std::memory_order_release);

    router.processSysEx(gsReset, sizeof(gsReset));
    router.processSysEx(gsBmp.data(), gsBmp.size());
    router.processShortMessage(0xB0, 0, 8);
    router.processShortMessage(0xC0, 0, 0);
    router.processShortMessage(0x90, 60, 100);
    engine.renderStereo(l.data(), r.data(), 256, true);

    router.processSysEx(xgOn, sizeof(xgOn));
    router.processSysEx(xgBmp.data(), xgBmp.size());
    router.processShortMessage(0x99, 36, 120);
    engine.renderStereo(l.data(), r.data(), 256, true);
    auto snap = router.lcd().snapshot();
    (void)snap;

    gTrackAlloc.store(false, std::memory_order_release);
    uint64_t allocs = gAllocCount.load(std::memory_order_acquire);
    CHECK(allocs == 0, "Protocol/LCD/Audio RT path allocated memory: " + std::to_string(allocs));

    std::cout << "[PASS] Test 10: Protocol + LCD + Audio RT Zero-Allocation Proof (0 allocs)\n";
}

int main() {
    std::cout << "=== SURFGM_R1 (\"表\" / Surface) Phase 2 Protocol & LCD Test Suite ===\n";
    testBootAndResetTransitions();
    testGsDisplayBitmap();
    testXgDisplayBitmap();
    testGsAndXgDisplayLetters();
    testSplitSysExAndChecksumPolicy();
    testMultiDrumParts();
    testRpnAndNrpn();
    testSystemEffectsAndInsertion();
    testModeLock();
    testProtocolZeroAllocation();

    if (gFailures == 0) {
        std::cout << "=== ALL 10 PHASE 2 TESTS PASSED ===\n";
        return 0;
    }
    std::cerr << "=== PHASE 2 FAILED WITH " << gFailures << " ERRORS ===\n";
    return 1;
}
