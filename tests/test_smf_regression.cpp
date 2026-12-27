// SURFGM_R1 ("表" / Surface) - Phase 6: SMF Regression, Benchmark & CLI Verification Suite
#include "../src/cli/smf_player.hpp"
#include "../src/engine/wav_writer.hpp"
#include "sf2_test_builder.hpp"

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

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

class SmfWriter {
public:
    struct Track {
        std::vector<uint8_t> bytes;
        uint32_t lastTick = 0;

        void writeVlq(uint32_t v) {
            uint8_t tmp[4];
            int n = 0;
            tmp[n++] = static_cast<uint8_t>(v & 0x7Fu);
            while ((v >>= 7) != 0) tmp[n++] = static_cast<uint8_t>((v & 0x7Fu) | 0x80u);
            for (int i = n - 1; i >= 0; --i) bytes.push_back(tmp[i]);
        }

        void deltaTo(uint32_t absTick) {
            uint32_t dt = (absTick >= lastTick) ? (absTick - lastTick) : 0;
            lastTick = std::max(lastTick, absTick);
            writeVlq(dt);
        }

        void addTempo(uint32_t tick, uint32_t bpm) {
            uint32_t us = 60000000u / std::max<uint32_t>(30, bpm);
            deltaTo(tick);
            bytes.push_back(0xFF); bytes.push_back(0x51); bytes.push_back(0x03);
            bytes.push_back(static_cast<uint8_t>((us >> 16) & 0xFF));
            bytes.push_back(static_cast<uint8_t>((us >> 8) & 0xFF));
            bytes.push_back(static_cast<uint8_t>(us & 0xFF));
        }

        void addShort(uint32_t tick, uint8_t status, uint8_t d1, uint8_t d2 = 0) {
            deltaTo(tick);
            bytes.push_back(status);
            bytes.push_back(d1 & 0x7Fu);
            uint8_t hi = status & 0xF0u;
            if (hi != 0xC0u && hi != 0xD0u) bytes.push_back(d2 & 0x7Fu);
        }

        void addNote(uint32_t startTick, uint32_t dur, uint8_t ch, uint8_t key, uint8_t vel) {
            addShort(startTick, static_cast<uint8_t>(0x90u | (ch & 0x0Fu)), key, vel);
            addShort(startTick + dur, static_cast<uint8_t>(0x80u | (ch & 0x0Fu)), key, 0);
        }

        void addSysEx(uint32_t tick, const std::vector<uint8_t>& fullF0ToF7) {
            if (fullF0ToF7.size() < 2 || fullF0ToF7.front() != 0xF0u) return;
            deltaTo(tick);
            bytes.push_back(0xF0u);
            writeVlq(static_cast<uint32_t>(fullF0ToF7.size() - 1));
            for (size_t i = 1; i < fullF0ToF7.size(); ++i) bytes.push_back(fullF0ToF7[i]);
        }

        void finish() {
            writeVlq(0);
            bytes.push_back(0xFF); bytes.push_back(0x2F); bytes.push_back(0x00);
        }
    };

    uint16_t ppq = 480;
    std::vector<Track> tracks;

    Track& addTrack() {
        tracks.emplace_back();
        return tracks.back();
    }

    bool save(const std::string& path) {
        std::ofstream ofs(path, std::ios::binary);
        if (!ofs.is_open()) return false;

        auto writeU16BE = [&](uint16_t v) {
            char b[2] = { static_cast<char>((v >> 8) & 0xFF), static_cast<char>(v & 0xFF) };
            ofs.write(b, 2);
        };
        auto writeU32BE = [&](uint32_t v) {
            char b[4] = {
                static_cast<char>((v >> 24) & 0xFF), static_cast<char>((v >> 16) & 0xFF),
                static_cast<char>((v >> 8) & 0xFF),  static_cast<char>(v & 0xFF)
            };
            ofs.write(b, 4);
        };

        ofs.write("MThd", 4);
        writeU32BE(6);
        writeU16BE(1);
        writeU16BE(static_cast<uint16_t>(tracks.size()));
        writeU16BE(ppq);

        for (auto& tr : tracks) {
            tr.finish();
            ofs.write("MTrk", 4);
            writeU32BE(static_cast<uint32_t>(tr.bytes.size()));
            ofs.write(reinterpret_cast<const char*>(tr.bytes.data()),
                      static_cast<std::streamsize>(tr.bytes.size()));
        }
        return ofs.good();
    }
};

static std::vector<uint8_t> makeRolandDt1(uint8_t model, uint8_t a0, uint8_t a1, uint8_t a2,
                                          const std::vector<uint8_t>& data) {
    uint32_t sum = a0 + a1 + a2;
    for (uint8_t b : data) sum += (b & 0x7Fu);
    uint8_t chk = static_cast<uint8_t>((128u - (sum & 0x7Fu)) & 0x7Fu);
    std::vector<uint8_t> msg;
    msg.reserve(10 + data.size());
    msg.push_back(0xF0); msg.push_back(0x41); msg.push_back(0x10);
    msg.push_back(model); msg.push_back(0x12);
    msg.push_back(a0); msg.push_back(a1); msg.push_back(a2);
    for (uint8_t b : data) msg.push_back(b);
    msg.push_back(chk); msg.push_back(0xF7);
    return msg;
}

static std::vector<uint8_t> makeYamahaXg(uint8_t ah, uint8_t am, uint8_t al,
                                         const std::vector<uint8_t>& data) {
    std::vector<uint8_t> msg;
    msg.reserve(8 + data.size());
    msg.push_back(0xF0); msg.push_back(0x43); msg.push_back(0x10);
    msg.push_back(0x4C); msg.push_back(ah); msg.push_back(am); msg.push_back(al);
    for (uint8_t b : data) msg.push_back(b);
    msg.push_back(0xF7);
    return msg;
}

static std::vector<uint8_t> encodeGsBitmap(const char* rows[16]) {
    std::vector<uint8_t> d(64, 0);
    for (int strip = 0; strip < 4; ++strip) {
        int baseX = strip * 5;
        int cols = (strip < 3) ? 5 : 1;
        for (int y = 0; y < 16; ++y) {
            uint8_t b = 0;
            for (int c = 0; c < cols; ++c) {
                if (rows[y][baseX + c] == '#') b |= static_cast<uint8_t>(1u << (4 - c));
            }
            d[static_cast<size_t>(strip * 16 + y)] = b;
        }
    }
    return d;
}

static std::vector<uint8_t> encodeXgBitmap(const char* rows[16]) {
    std::vector<uint8_t> d(48, 0);
    for (int x = 0; x < 16; ++x) {
        uint8_t b0 = 0, b1 = 0, b2 = 0;
        for (int dy = 0; dy < 7; ++dy) {
            if (rows[dy][x] == '#')     b0 |= static_cast<uint8_t>(1u << (6 - dy));
            if (rows[7 + dy][x] == '#') b1 |= static_cast<uint8_t>(1u << (6 - dy));
        }
        if (rows[14][x] == '#') b2 |= (1u << 6);
        if (rows[15][x] == '#') b2 |= (1u << 5);
        d[static_cast<size_t>(x)]      = b0;
        d[static_cast<size_t>(16 + x)] = b1;
        d[static_cast<size_t>(32 + x)] = b2;
    }
    return d;
}

static bool writeTestGmSmf(const std::string& path) {
    SmfWriter w;
    auto& t0 = w.addTrack();
    t0.addTempo(0, 128);
    t0.addSysEx(0, { 0xF0, 0x7E, 0x7F, 0x09, 0x01, 0xF7 });
    t0.addTempo(960, 140);

    auto& t1 = w.addTrack();
    t1.addShort(0, 0xC0, 0);
    t1.addShort(0, 0xB0, 91, 64);
    t1.addShort(0, 0xC2, 80);
    t1.addShort(0, 0xB2, 101, 0);
    t1.addShort(0, 0xB2, 100, 0);
    t1.addShort(0, 0xB2, 6, 4);
    t1.addNote(0,   440, 0, 60, 100);
    t1.addNote(480, 440, 0, 64, 100);
    t1.addNote(960, 440, 0, 67, 105);
    t1.addNote(1440, 440, 2, 72, 95);

    auto& t2 = w.addTrack();
    for (uint32_t step = 0; step < 8; ++step) {
        uint32_t tk = step * 240;
        if (step % 2 == 0) t2.addNote(tk, 120, 9, 36, 115);
        else               t2.addNote(tk, 120, 9, 38, 105);
        t2.addNote(tk, 100, 9, (step == 3) ? 46 : 42, 85);
    }
    return w.save(path);
}

static bool writeTestGsSmf(const std::string& path) {
    static const char* kGsHeart[16] = {
        "................",
        "..####....####..",
        ".######..######.",
        "################",
        "################",
        "################",
        ".##############.",
        "..############..",
        "...##########...",
        "....########....",
        ".....######.....",
        "......####......",
        ".......##.......",
        "................",
        "################",
        "................"
    };
    SmfWriter w;
    auto& t0 = w.addTrack();
    t0.addTempo(0, 120);
    t0.addSysEx(0, { 0xF0, 0x41, 0x10, 0x42, 0x12, 0x40, 0x00, 0x7F, 0x00, 0x41, 0xF7 });
    t0.addSysEx(10, makeRolandDt1(0x42, 0x40, 0x01, 0x30, { 0x04 }));
    t0.addSysEx(20, makeRolandDt1(0x42, 0x40, 0x01, 0x38, { 0x02 }));
    t0.addSysEx(30, makeRolandDt1(0x42, 0x40, 0x1A, 0x15, { 0x01 }));
    std::string txt = "GS REGRESSION   HEART DOT16 OK! ";
    t0.addSysEx(40, makeRolandDt1(0x45, 0x10, 0x00, 0x00, std::vector<uint8_t>(txt.begin(), txt.end())));
    t0.addSysEx(50, makeRolandDt1(0x45, 0x10, 0x01, 0x00, encodeGsBitmap(kGsHeart)));

    auto& t1 = w.addTrack();
    t1.addShort(60, 0xB0, 0, 8);
    t1.addShort(60, 0xC0, 0);
    t1.addShort(60, 0xB0, 91, 96);
    t1.addShort(60, 0xB0, 93, 72);
    t1.addShort(60, 0xC1, 80);
    t1.addShort(120, 0xB1, 99, 0x01);
    t1.addShort(120, 0xB1, 98, 0x20);
    t1.addShort(120, 0xB1, 6, 36);
    t1.addNote(120, 480, 0, 60, 105);
    t1.addNote(120, 480, 0, 64, 100);
    t1.addNote(600, 720, 1, 57, 105);
    t1.addShort(960, 0xB1, 6, 84);
    t1.addNote(120, 180, 9, 36, 120);
    t1.addNote(600, 180, 10, 38, 110);
    return w.save(path);
}

static bool writeTestXgSmf(const std::string& path) {
    static const char* kXgWave[16] = {
        "################",
        "#..............#",
        "#....##....##..#",
        "#...#..#..#..#.#",
        "#..#....##....##",
        "#.#............#",
        "#..............#",
        "#.##..##..####.#",
        "#..#..#..##....#",
        "#...##...#..##.#",
        "#..#..#..##..#.#",
        "#.##..##..####.#",
        "#..............#",
        "#..##########..#",
        "#..............#",
        "################"
    };
    SmfWriter w;
    auto& t0 = w.addTrack();
    t0.addTempo(0, 132);
    t0.addSysEx(0,  { 0xF0, 0x43, 0x10, 0x4C, 0x00, 0x00, 0x7E, 0x00, 0xF7 });
    t0.addSysEx(10, makeYamahaXg(0x02, 0x01, 0x00, { 0x04, 0x00 }));
    t0.addSysEx(20, makeYamahaXg(0x02, 0x01, 0x40, { 0x49, 0x00 }));
    t0.addSysEx(30, makeYamahaXg(0x02, 0x01, 0x5A, { 0x00 }));
    t0.addSysEx(40, makeYamahaXg(0x02, 0x01, 0x5B, { 0x01 }));
    t0.addSysEx(45, makeYamahaXg(0x30, 38,   0x04, { 110 }));
    std::string txt = "XG REGRESSION   MU100 WAVE OK!  ";
    t0.addSysEx(50, makeYamahaXg(0x06, 0x00, 0x00, std::vector<uint8_t>(txt.begin(), txt.end())));
    t0.addSysEx(60, makeYamahaXg(0x07, 0x00, 0x00, encodeXgBitmap(kXgWave)));

    auto& t1 = w.addTrack();
    t1.addShort(80, 0xB1, 0, 0);
    t1.addShort(80, 0xB1, 32, 8);
    t1.addShort(80, 0xC1, 80);
    t1.addShort(80, 0xB2, 0, 64);
    t1.addShort(80, 0xC2, 0);
    t1.addNote(120, 600, 1, 69, 110);
    t1.addNote(720, 480, 2, 60, 100);
    t1.addNote(120, 200, 9, 36, 120);
    t1.addNote(480, 200, 9, 38, 115);
    return w.save(path);
}

int main(int argc, char** argv) {
    namespace fs = std::filesystem;
    const std::string cliBin = (argc > 1) ? std::string(argv[1]) : "";

    std::cout << "=== SURFGM_R1 (\"表\" / Surface) Phase 6 SMF Regression & CLI Test Suite ===\n";

    fs::path tmpDir = fs::path("build_smf_tests");
    fs::create_directories(tmpDir);
    fs::path sf2Path = tmpDir / "MuseScore_General.sf2";
    CHECK(Sf2TestBuilder::writeMockFile(sf2Path.string()), "Failed writing mock MuseScore_General.sf2");

    fs::path gmMid = tmpDir / "test_gm.mid";
    fs::path gsMid = tmpDir / "test_gs.mid";
    fs::path xgMid = tmpDir / "test_xg.mid";
    CHECK(writeTestGmSmf(gmMid.string()), "Failed generating test_gm.mid");
    CHECK(writeTestGsSmf(gsMid.string()), "Failed generating test_gs.mid");
    CHECK(writeTestXgSmf(xgMid.string()), "Failed generating test_xg.mid");

    SurfSynthPipeline pipe;
    auto loadSt = pipe.loadSoundFontFile(sf2Path.string());
    CHECK(loadSt.ok(), "Failed loading mock SF2: " + loadSt.error);

    SmfRenderOptions opt{};
    opt.sampleRate   = 44100.0;
    opt.blockSize    = 256;
    opt.maxPolyphony = 64;
    opt.tailSeconds  = 1.0;

    // 1. GM SMF regression
    {
        auto parsed = SmfParser::parseFile(gmMid.string());
        CHECK(parsed.ok && parsed.sequence.format == 1 && parsed.sequence.numTracks == 3,
              "GM SMF parse failed: " + parsed.error);
        std::vector<float> l, r;
        auto rep = renderSmfSequence(pipe, parsed.sequence, opt, l, r);
        CHECK(rep.ok && rep.allFinite, "GM SMF render non-finite");
        CHECK(rep.finalStd == MidiStandard::GM, "GM SMF must finish in GM mode");
        CHECK(rep.peakAmplitude > 0.05f && rep.peakAmplitude <= 0.97f, "GM SMF peak out of range");
        CHECK(rep.realtimePct < 25.0, "GM SMF render CPU load too high");
        std::cout << "[PASS] Test 1: GM Format-1 SMF Render (" << rep.audioSeconds << "s, "
                  << rep.realtimePct << "% RT, peak=" << rep.peakAmplitude << ")\n";
    }

    // 2. GS SMF regression
    {
        auto parsed = SmfParser::parseFile(gsMid.string());
        CHECK(parsed.ok, "GS SMF parse failed: " + parsed.error);
        std::vector<float> l, r;
        auto rep = renderSmfSequence(pipe, parsed.sequence, opt, l, r);
        CHECK(rep.ok && rep.allFinite, "GS SMF render non-finite");
        CHECK(rep.finalStd == MidiStandard::GS, "GS SMF must finish in GS mode");
        CHECK(pipe.engine().channelState(0).resolution.resolvedBank == 8, "GS SMF Ch1 must resolve Bank 8");
        CHECK(pipe.engine().channelState(10).isDrum, "GS SMF Ch11 must be promoted to Rhythm Part");
        CHECK(rep.stats.nrpnChanges >= 2, "GS SMF NRPN TVF sweep must be recorded");
        CHECK(rep.finalLcd.theme == LcdBacklightTheme::GS_Orange, "GS SMF LCD theme must be Orange");
        CHECK(rep.finalLcd.mode == LcdContentMode::Bitmap && rep.finalLcd.getDot(3, 3) && rep.finalLcd.getDot(0, 14),
              "GS SMF 16x16 heart dot-matrix pixels mismatch");
        CHECK(rep.finalLcd.textLine(0) == "GS REGRESSION", "GS SMF LCD text line 0 mismatch");
        CHECK(rep.peakAmplitude > 0.05f && rep.peakAmplitude <= 0.97f, "GS SMF peak out of range");
        std::cout << "[PASS] Test 2: GS Format-1 SMF Render + Dual Drum + GS 16x16 LCD ("
                  << rep.audioSeconds << "s, " << rep.realtimePct << "% RT)\n";
    }

    // 3. XG SMF regression
    {
        auto parsed = SmfParser::parseFile(xgMid.string());
        CHECK(parsed.ok, "XG SMF parse failed: " + parsed.error);
        std::vector<float> l, r;
        auto rep = renderSmfSequence(pipe, parsed.sequence, opt, l, r);
        CHECK(rep.ok && rep.allFinite, "XG SMF render non-finite");
        CHECK(rep.finalStd == MidiStandard::XG, "XG SMF must finish in XG mode");
        CHECK(pipe.engine().channelState(1).resolution.resolvedBank == 8 &&
              pipe.engine().channelState(1).insertionEfx,
              "XG SMF Ch2 must resolve Bank 8 with Insertion EFX enabled");
        CHECK(pipe.engine().channelState(2).resolution.resolvedBank == 64,
              "XG SMF Ch3 must resolve SFX Bank 64");
        CHECK(pipe.engine().drumKeyParams(38).pan == 46, "XG SMF Snare pan override mismatch");
        CHECK(rep.finalLcd.theme == LcdBacklightTheme::XG_Green, "XG SMF LCD theme must be Green");
        CHECK(rep.finalLcd.mode == LcdContentMode::Bitmap && rep.finalLcd.getDot(0, 0) && rep.finalLcd.getDot(15, 15),
              "XG SMF 16x16 dot-matrix pixels mismatch");
        CHECK(rep.finalLcd.textLine(0) == "XG REGRESSION", "XG SMF LCD text line 0 mismatch");
        CHECK(rep.peakAmplitude > 0.05f && rep.peakAmplitude <= 0.97f, "XG SMF peak out of range");
        std::cout << "[PASS] Test 3: XG Format-1 SMF Render + Insertion EFX + XG 16x16 LCD ("
                  << rep.audioSeconds << "s, " << rep.realtimePct << "% RT)\n";
    }

    // 4. End-to-End CLI `surfgm_render` verification
    if (!cliBin.empty()) {
        fs::path cliWav = tmpDir / "cli_xg_out.wav";
        fs::path cliPng = tmpDir / "cli_xg_panel.png";
        std::string cmd = "\"" + cliBin + "\" \"" + xgMid.string() + "\" \"" + cliWav.string() +
                          "\" --sf2 \"" + sf2Path.string() + "\" --tail 0.8 --lcd-png \"" + cliPng.string() + "\"";
        int rc = std::system(cmd.c_str());
        CHECK(rc == 0, "surfgm_render CLI exited with non-zero status");
        CHECK(fs::is_regular_file(cliWav) && fs::file_size(cliWav) > 100000, "CLI WAV output missing or too small");
        CHECK(fs::is_regular_file(cliPng) && fs::file_size(cliPng) > 50000, "CLI LCD PNG output missing or too small");
        std::cout << "[PASS] Test 4: Standalone CLI surfgm_render WAV + LCD PNG End-to-End\n";
    }

    fs::remove_all(tmpDir);

    if (gFailures == 0) {
        std::cout << "=== ALL PHASE 6 SMF REGRESSION & CLI TESTS PASSED ===\n";
        return 0;
    }
    std::cerr << "=== PHASE 6 FAILED WITH " << gFailures << " ERRORS ===\n";
    return 1;
}
