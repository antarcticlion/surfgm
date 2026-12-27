// SURFGM_R1 ("表" / Surface) - Synthetic SoundFont 2.01 Builder for Phase 1 Tests
// License: MIT
#pragma once

#include "../src/engine/sf2_types.hpp"
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace surfgm::test {

class Sf2TestBuilder {
public:
    struct SampleSpec {
        std::string name;
        std::vector<int16_t> pcm;
        uint32_t loopStart = 0;
        uint32_t loopEnd = 0;
        uint32_t sampleRate = 44100;
        uint8_t originalPitch = 69; // A4
        int8_t pitchCorrection = 0;
        uint16_t sampleLink = 0;
        uint16_t sampleType = 1; // Mono=1, Right=2, Left=4
    };

    struct GenPair {
        uint16_t oper;
        int16_t amount;
    };

    struct ZoneSpec {
        std::vector<GenPair> gens;
    };

    struct InstSpec {
        std::string name;
        std::vector<ZoneSpec> zones;
    };

    struct PresetSpec {
        std::string name;
        uint16_t bank;
        uint16_t program;
        std::vector<ZoneSpec> zones;
    };

    std::string bankName = "MuseScore_General (Synthetic Test)";
    std::vector<SampleSpec> samples;
    std::vector<InstSpec> insts;
    std::vector<PresetSpec> presets;

    static int16_t makeRange(uint8_t lo, uint8_t hi) noexcept {
        return static_cast<int16_t>(static_cast<uint16_t>(lo) | (static_cast<uint16_t>(hi) << 8));
    }

    uint16_t addSample(const SampleSpec& s) {
        uint16_t idx = static_cast<uint16_t>(samples.size());
        samples.push_back(s);
        return idx;
    }

    uint16_t addInstrument(const InstSpec& inst) {
        uint16_t idx = static_cast<uint16_t>(insts.size());
        insts.push_back(inst);
        return idx;
    }

    void addPreset(const PresetSpec& p) {
        presets.push_back(p);
    }

    std::vector<uint8_t> build() const {
        // 1. Assemble smpl chunk (with 46 zero-sample padding after each sample per SF2 spec)
        std::vector<uint8_t> smplBytes;
        struct ShdrLoc { uint32_t start, end, lStart, lEnd; };
        std::vector<ShdrLoc> shdrLocs;
        uint32_t cursor = 0;

        for (const auto& s : samples) {
            ShdrLoc loc{};
            loc.start  = cursor;
            loc.end    = cursor + static_cast<uint32_t>(s.pcm.size());
            loc.lStart = cursor + s.loopStart;
            loc.lEnd   = cursor + s.loopEnd;
            shdrLocs.push_back(loc);

            for (int16_t v : s.pcm) appendI16(smplBytes, v);
            for (int z = 0; z < 46; ++z) appendI16(smplBytes, 0);
            cursor += static_cast<uint32_t>(s.pcm.size()) + 46;
        }

        // 2. Assemble INFO list
        std::vector<uint8_t> infoBody;
        appendFourCC(infoBody, "INFO");
        {
            std::vector<uint8_t> ifil;
            appendU16(ifil, 2);
            appendU16(ifil, 1);
            appendChunk(infoBody, "ifil", ifil);
            appendZStrChunk(infoBody, "isng", "EMU8000");
            appendZStrChunk(infoBody, "INAM", bankName);
            appendZStrChunk(infoBody, "ISFT", "SURFGM_R1 TestBuilder");
        }

        // 3. Assemble sdta list
        std::vector<uint8_t> sdtaBody;
        appendFourCC(sdtaBody, "sdta");
        appendChunk(sdtaBody, "smpl", smplBytes);

        // 4. Assemble pdta sub-chunks
        std::vector<uint8_t> phdrBytes, pbagBytes, pmodBytes, pgenBytes;
        std::vector<uint8_t> instBytes, ibagBytes, imodBytes, igenBytes;
        std::vector<uint8_t> shdrBytes;

        // Presets
        uint16_t pbagIdx = 0;
        uint16_t pgenIdx = 0;
        for (const auto& pr : presets) {
            appendFixedStr(phdrBytes, pr.name, 20);
            appendU16(phdrBytes, pr.program);
            appendU16(phdrBytes, pr.bank);
            appendU16(phdrBytes, pbagIdx);
            appendU32(phdrBytes, 0); // library
            appendU32(phdrBytes, 0); // genre
            appendU32(phdrBytes, 0); // morphology

            for (const auto& z : pr.zones) {
                appendU16(pbagBytes, pgenIdx);
                appendU16(pbagBytes, 0);
                ++pbagIdx;
                for (const auto& g : z.gens) {
                    appendU16(pgenBytes, g.oper);
                    appendI16(pgenBytes, g.amount);
                    ++pgenIdx;
                }
            }
        }
        // EOP terminal
        appendFixedStr(phdrBytes, "EOP", 20);
        appendU16(phdrBytes, 0); appendU16(phdrBytes, 0);
        appendU16(phdrBytes, pbagIdx);
        appendU32(phdrBytes, 0); appendU32(phdrBytes, 0); appendU32(phdrBytes, 0);
        appendU16(pbagBytes, pgenIdx); appendU16(pbagBytes, 0);
        appendZero(pmodBytes, 10);
        appendU16(pgenBytes, 0); appendI16(pgenBytes, 0);

        // Instruments
        uint16_t ibagIdx = 0;
        uint16_t igenIdx = 0;
        for (const auto& in : insts) {
            appendFixedStr(instBytes, in.name, 20);
            appendU16(instBytes, ibagIdx);
            for (const auto& z : in.zones) {
                appendU16(ibagBytes, igenIdx);
                appendU16(ibagBytes, 0);
                ++ibagIdx;
                for (const auto& g : z.gens) {
                    appendU16(igenBytes, g.oper);
                    appendI16(igenBytes, g.amount);
                    ++igenIdx;
                }
            }
        }
        // EOI terminal
        appendFixedStr(instBytes, "EOI", 20);
        appendU16(instBytes, ibagIdx);
        appendU16(ibagBytes, igenIdx); appendU16(ibagBytes, 0);
        appendZero(imodBytes, 10);
        appendU16(igenBytes, 0); appendI16(igenBytes, 0);

        // Sample headers
        for (size_t i = 0; i < samples.size(); ++i) {
            const auto& s = samples[i];
            const auto& loc = shdrLocs[i];
            appendFixedStr(shdrBytes, s.name, 20);
            appendU32(shdrBytes, loc.start);
            appendU32(shdrBytes, loc.end);
            appendU32(shdrBytes, loc.lStart);
            appendU32(shdrBytes, loc.lEnd);
            appendU32(shdrBytes, s.sampleRate);
            shdrBytes.push_back(s.originalPitch);
            shdrBytes.push_back(static_cast<uint8_t>(s.pitchCorrection));
            appendU16(shdrBytes, s.sampleLink);
            appendU16(shdrBytes, s.sampleType);
        }
        // EOS terminal
        appendFixedStr(shdrBytes, "EOS", 20);
        appendZero(shdrBytes, 26);

        std::vector<uint8_t> pdtaBody;
        appendFourCC(pdtaBody, "pdta");
        appendChunk(pdtaBody, "phdr", phdrBytes);
        appendChunk(pdtaBody, "pbag", pbagBytes);
        appendChunk(pdtaBody, "pmod", pmodBytes);
        appendChunk(pdtaBody, "pgen", pgenBytes);
        appendChunk(pdtaBody, "inst", instBytes);
        appendChunk(pdtaBody, "ibag", ibagBytes);
        appendChunk(pdtaBody, "imod", imodBytes);
        appendChunk(pdtaBody, "igen", igenBytes);
        appendChunk(pdtaBody, "shdr", shdrBytes);

        // 5. Final RIFF sfbk container
        std::vector<uint8_t> riffBody;
        appendFourCC(riffBody, "sfbk");
        appendChunk(riffBody, "LIST", infoBody);
        appendChunk(riffBody, "LIST", sdtaBody);
        appendChunk(riffBody, "LIST", pdtaBody);

        std::vector<uint8_t> out;
        appendChunk(out, "RIFF", riffBody);
        return out;
    }

    // Build a realistic mock MuseScore_General.sf2 covering GM, GS, XG, stereo, drums, choke
    static std::vector<uint8_t> buildMockMuseScoreGeneral() {
        Sf2TestBuilder b;
        constexpr uint32_t kSr = 44100;
        constexpr double kTwoPi = 6.28318530717958647692;

        // Sample 0: Sine 440Hz looped (1000 cycles = ~100 samples/cycle, exact period 100 samples = 441 Hz)
        auto makeSine = [&](double freq, uint32_t len) {
            std::vector<int16_t> v(len);
            for (uint32_t i = 0; i < len; ++i) {
                double s = std::sin(kTwoPi * freq * i / kSr);
                v[i] = static_cast<int16_t>(s * 24000.0);
            }
            return v;
        };

        auto makeSaw = [&](double freq, uint32_t len) {
            std::vector<int16_t> v(len);
            for (uint32_t i = 0; i < len; ++i) {
                double phase = std::fmod(freq * i / kSr, 1.0);
                double s = 2.0 * phase - 1.0;
                v[i] = static_cast<int16_t>(s * 22000.0);
            }
            return v;
        };

        auto makeNoiseBurst = [&](uint32_t len, double decayRate, uint32_t seed) {
            std::vector<int16_t> v(len);
            uint32_t st = seed;
            for (uint32_t i = 0; i < len; ++i) {
                st = st * 1664525u + 1013904223u;
                double n = (static_cast<double>(st & 0xFFFFu) / 32768.0) - 1.0;
                double env = std::exp(-decayRate * i / kSr);
                v[i] = static_cast<int16_t>(n * env * 24000.0);
            }
            return v;
        };

        auto makeKick = [&](uint32_t len) {
            std::vector<int16_t> v(len);
            double phase = 0.0;
            for (uint32_t i = 0; i < len; ++i) {
                double t = static_cast<double>(i) / kSr;
                double freq = 45.0 + 130.0 * std::exp(-t * 28.0);
                phase += kTwoPi * freq / kSr;
                double env = std::exp(-t * 9.0);
                v[i] = static_cast<int16_t>(std::sin(phase) * env * 28000.0);
            }
            return v;
        };

        // 0: Piano L (441 Hz exact 100-sample loop)
        uint16_t sPianoL = b.addSample({ "Piano_L", makeSine(441.0, 2000), 100, 1100, kSr, 69, 0, 1, 4 });
        // 1: Piano R
        uint16_t sPianoR = b.addSample({ "Piano_R", makeSine(441.0, 2000), 100, 1100, kSr, 69, 0, 0, 2 });
        // 2: Saw Lead (220.5 Hz exact 200-sample loop, rich harmonics for TVF filter tests)
        uint16_t sSaw = b.addSample({ "Saw_A3", makeSaw(220.5, 2000), 200, 1200, kSr, 57, 0, 0, 1 });
        // 3: Kick drum (one-shot)
        uint16_t sKick = b.addSample({ "Kick", makeKick(16000), 0, 0, kSr, 36, 0, 0, 1 });
        // 4: Snare drum (one-shot)
        uint16_t sSnare = b.addSample({ "Snare", makeNoiseBurst(12000, 16.0, 0x12345u), 0, 0, kSr, 38, 0, 0, 1 });
        // 5: Closed Hi-Hat (short burst)
        uint16_t sClosedHH = b.addSample({ "ClosedHH", makeNoiseBurst(4000, 45.0, 0x54321u), 0, 0, kSr, 42, 0, 0, 1 });
        // 6: Open Hi-Hat (long ringing noise)
        uint16_t sOpenHH = b.addSample({ "OpenHH", makeNoiseBurst(44100, 2.5, 0x99999u), 0, 0, kSr, 46, 0, 0, 1 });

        auto G = [](Sf2Gen g, int16_t v) -> GenPair { return { static_cast<uint16_t>(g), v }; };

        // Inst 0: Grand Piano (stereo L/R, continuous loop, 0.25s release)
        uint16_t iPiano = b.addInstrument({
            "GrandPiano",
            {
                // Global zone
                {{ G(Sf2Gen::SampleModes, 1), G(Sf2Gen::ReleaseVolEnv, -2400), G(Sf2Gen::DecayVolEnv, 1200), G(Sf2Gen::SustainVolEnv, 200) }},
                // Left zone
                {{ G(Sf2Gen::Pan, -500), G(Sf2Gen::SampleID, static_cast<int16_t>(sPianoL)) }},
                // Right zone
                {{ G(Sf2Gen::Pan, +500), G(Sf2Gen::SampleID, static_cast<int16_t>(sPianoR)) }}
            }
        });

        // Inst 1: Saw Lead (bright harmonic wave, open filter, continuous loop)
        uint16_t iSaw = b.addInstrument({
            "SawLead",
            {
                {{ G(Sf2Gen::SampleModes, 1), G(Sf2Gen::InitialFilterFc, 13500), G(Sf2Gen::ReleaseVolEnv, -2400), G(Sf2Gen::SampleID, static_cast<int16_t>(sSaw)) }}
            }
        });

        // Inst 2: Standard Drum Kit (Kick 36, Snare 38, ClosedHH 42 excl=1, OpenHH 46 excl=1)
        uint16_t iDrum = b.addInstrument({
            "StandardDrum",
            {
                {{ G(Sf2Gen::KeyRange, makeRange(35, 36)), G(Sf2Gen::ScaleTuning, 0), G(Sf2Gen::ReleaseVolEnv, -1200), G(Sf2Gen::SampleID, static_cast<int16_t>(sKick)) }},
                {{ G(Sf2Gen::KeyRange, makeRange(38, 40)), G(Sf2Gen::ScaleTuning, 0), G(Sf2Gen::ReleaseVolEnv, -1200), G(Sf2Gen::SampleID, static_cast<int16_t>(sSnare)) }},
                {{ G(Sf2Gen::KeyRange, makeRange(42, 44)), G(Sf2Gen::ScaleTuning, 0), G(Sf2Gen::ExclusiveClass, 1), G(Sf2Gen::ReleaseVolEnv, -2400), G(Sf2Gen::SampleID, static_cast<int16_t>(sClosedHH)) }},
                {{ G(Sf2Gen::KeyRange, makeRange(46, 46)), G(Sf2Gen::ScaleTuning, 0), G(Sf2Gen::ExclusiveClass, 1), G(Sf2Gen::ReleaseVolEnv, 0), G(Sf2Gen::SampleID, static_cast<int16_t>(sOpenHH)) }}
            }
        });

        // Presets across GM (Bank 0), GS/XG Variation (Bank 8), XG SFX (Bank 64), Drums (Bank 128)
        b.addPreset({ "Grand Piano",     0, 0,  { {{ G(Sf2Gen::Instrument, static_cast<int16_t>(iPiano)) }} } });
        b.addPreset({ "Bright Piano",    0, 1,  { {{ G(Sf2Gen::CoarseTune, 0), G(Sf2Gen::Instrument, static_cast<int16_t>(iPiano)) }} } });
        b.addPreset({ "Strings",         0, 48, { {{ G(Sf2Gen::AttackVolEnv, -2400), G(Sf2Gen::Instrument, static_cast<int16_t>(iSaw)) }} } });
        b.addPreset({ "Square Lead",     0, 80, { {{ G(Sf2Gen::Instrument, static_cast<int16_t>(iSaw)) }} } });
        b.addPreset({ "Detuned Piano",   8, 0,  { {{ G(Sf2Gen::FineTune, 15), G(Sf2Gen::Instrument, static_cast<int16_t>(iPiano)) }} } });
        b.addPreset({ "Bright Saw Var",  8, 80, { {{ G(Sf2Gen::CoarseTune, 12), G(Sf2Gen::Instrument, static_cast<int16_t>(iSaw)) }} } });
        b.addPreset({ "XG Laser SFX",   64, 0,  { {{ G(Sf2Gen::CoarseTune, 24), G(Sf2Gen::Instrument, static_cast<int16_t>(iSaw)) }} } });
        b.addPreset({ "Standard Kit",  128, 0,  { {{ G(Sf2Gen::Instrument, static_cast<int16_t>(iDrum)) }} } });
        b.addPreset({ "Room Kit",      128, 8,  { {{ G(Sf2Gen::ReverbEffectsSend, 300), G(Sf2Gen::Instrument, static_cast<int16_t>(iDrum)) }} } });
        b.addPreset({ "SFX Kit",       128, 56, { {{ G(Sf2Gen::CoarseTune, 7), G(Sf2Gen::Instrument, static_cast<int16_t>(iDrum)) }} } });

        return b.build();
    }

    static bool writeMockFile(const std::string& path) {
        auto bytes = buildMockMuseScoreGeneral();
        std::ofstream ofs(path, std::ios::binary);
        if (!ofs.is_open()) return false;
        ofs.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        return ofs.good();
    }

private:
    static void appendFourCC(std::vector<uint8_t>& buf, const char id[4]) {
        for (int i = 0; i < 4; ++i) buf.push_back(static_cast<uint8_t>(id[i]));
    }
    static void appendU16(std::vector<uint8_t>& buf, uint16_t v) {
        buf.push_back(static_cast<uint8_t>(v & 0xFF));
        buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    }
    static void appendI16(std::vector<uint8_t>& buf, int16_t v) {
        appendU16(buf, static_cast<uint16_t>(v));
    }
    static void appendU32(std::vector<uint8_t>& buf, uint32_t v) {
        buf.push_back(static_cast<uint8_t>(v & 0xFF));
        buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
        buf.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
        buf.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
    }
    static void appendZero(std::vector<uint8_t>& buf, size_t count) {
        buf.insert(buf.end(), count, 0);
    }
    static void appendFixedStr(std::vector<uint8_t>& buf, const std::string& s, size_t width) {
        for (size_t i = 0; i < width; ++i) {
            buf.push_back(i < s.size() ? static_cast<uint8_t>(s[i]) : 0);
        }
    }
    static void appendChunk(std::vector<uint8_t>& out, const char id[4], const std::vector<uint8_t>& data) {
        appendFourCC(out, id);
        appendU32(out, static_cast<uint32_t>(data.size()));
        out.insert(out.end(), data.begin(), data.end());
        if (data.size() & 1u) out.push_back(0);
    }
    static void appendZStrChunk(std::vector<uint8_t>& out, const char id[4], const std::string& s) {
        std::vector<uint8_t> d(s.begin(), s.end());
        d.push_back(0);
        if (d.size() & 1u) d.push_back(0);
        appendChunk(out, id, d);
    }
};

} // namespace surfgm::test
