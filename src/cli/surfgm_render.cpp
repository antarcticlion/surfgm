// SURFGM_R1 ("表" / Surface) - Phase 6: Standalone SMF-to-WAV + LCD Panel CLI Renderer
// License: MIT
#include "../engine/wav_writer.hpp"
#include "../gui/surf_panel.hpp"
#include "smf_player.hpp"

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>

using namespace surfgm;

static void printUsage(const char* prog) {
    std::cout << "SURFGM_R1 (\"表\" / Surface) SMF Offline Renderer v1.0\n"
              << "Usage: " << prog << " <input.mid> <output.wav> [options]\n"
              << "Options:\n"
              << "  --sf2 <path>       SoundFont2 file (default: auto-discover MuseScore_General.sf2)\n"
              << "  --rate <Hz>        Sample rate (default: 44100)\n"
              << "  --poly <N>         Max polyphony 16..256 (default: 64)\n"
              << "  --mode <m>         auto | gm | gs | xg (default: auto)\n"
              << "  --tail <sec>       Reverb tail seconds after last MIDI event (default: 2.0)\n"
              << "  --fx-bypass        Bypass System Reverb/Chorus/Variation FX\n"
              << "  --lcd-png <path>   Export final 1040x620 front panel screenshot (with LCD dots)\n";
}

int main(int argc, char** argv) {
    if (argc < 3) {
        printUsage(argv[0]);
        return 1;
    }

    const std::string midiPath = argv[1];
    const std::string wavPath  = argv[2];
    std::string sf2Path;
    std::string pngPath;
    SmfRenderOptions opt{};
    opt.tailSeconds = 2.0;

    for (int i = 3; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--sf2" && i + 1 < argc) {
            sf2Path = argv[++i];
        } else if (arg == "--rate" && i + 1 < argc) {
            opt.sampleRate = std::atof(argv[++i]);
        } else if (arg == "--poly" && i + 1 < argc) {
            opt.maxPolyphony = static_cast<uint32_t>(std::atoi(argv[++i]));
        } else if (arg == "--tail" && i + 1 < argc) {
            opt.tailSeconds = std::atof(argv[++i]);
        } else if (arg == "--fx-bypass") {
            opt.fxBypass = true;
        } else if (arg == "--lcd-png" && i + 1 < argc) {
            pngPath = argv[++i];
        } else if (arg == "--mode" && i + 1 < argc) {
            std::string m = argv[++i];
            if (m == "gm") opt.modeLock = ModeLock::LockGM;
            else if (m == "gs") opt.modeLock = ModeLock::LockGS;
            else if (m == "xg") opt.modeLock = ModeLock::LockXG;
            else opt.modeLock = ModeLock::Auto;
        } else if (arg == "-h" || arg == "--help") {
            printUsage(argv[0]);
            return 0;
        }
    }

    auto parsed = SmfParser::parseFile(midiPath);
    if (!parsed.ok) {
        std::cerr << "[ERROR] " << parsed.error << "\n";
        return 1;
    }

    SurfSynthPipeline pipe;
    const std::string exeDir = std::filesystem::path(argv[0]).parent_path().string();
    auto loadSt = sf2Path.empty()
                      ? pipe.loadDefaultSoundFont("", exeDir)
                      : pipe.loadSoundFontFile(sf2Path);
    if (!loadSt.ok()) {
        std::cerr << "[ERROR] SoundFont load failed: " << loadSt.error << "\n";
        return 1;
    }

    std::vector<float> outL, outR;
    auto rep = renderSmfSequence(pipe, parsed.sequence, opt, outL, outR);
    if (!rep.ok) {
        std::cerr << "[ERROR] Render failed: " << rep.error << "\n";
        return 1;
    }

    if (!writeStereoWav16(wavPath, outL.data(), outR.data(),
                          static_cast<uint32_t>(rep.totalFrames),
                          static_cast<uint32_t>(opt.sampleRate))) {
        std::cerr << "[ERROR] Failed to write WAV: " << wavPath << "\n";
        return 1;
    }

    std::cout << "[SURFGM_R1] Rendered '" << midiPath << "' -> '" << wavPath << "'\n"
              << "  SoundFont : " << loadSt.bankName << " (" << loadSt.presetCount << " presets)\n"
              << "  Standard  : " << midiStandardName(rep.finalStd)
              << " | SysEx=" << rep.stats.sysexProcessed
              << " | Duration=" << rep.audioSeconds << "s"
              << " | Render=" << rep.renderMs << "ms (" << rep.realtimePct << "% RT)\n"
              << "  Peak=" << rep.peakAmplitude << " | RMS=(" << rep.rmsLeft << ", " << rep.rmsRight << ")\n"
              << "  LCD Text  : [" << rep.finalLcd.textLine(0) << "] / [" << rep.finalLcd.textLine(1) << "]\n";

    if (!pngPath.empty()) {
        gui::PanelTelemetry tel{};
        tel.activeStandard = rep.finalStd;
        tel.activeVoices   = pipe.engine().activeVoiceCount();
        tel.maxPolyphony   = opt.maxPolyphony;
        tel.lcd            = rep.finalLcd;
        tel.fx             = pipe.router().effectState();
        tel.master         = pipe.masterMeters();
        tel.stats          = rep.stats;
        tel.sf2Name        = loadSt.bankName;
        tel.sf2Path        = loadSt.loadedPath;
        tel.fxBypassNorm   = opt.fxBypass ? 1.0 : 0.0;
        for (int ch = 0; ch < 16; ++ch) {
            tel.channels[static_cast<size_t>(ch)]    = pipe.engine().channelState(static_cast<uint8_t>(ch));
            tel.presetNames[static_cast<size_t>(ch)] = pipe.engine().channelPresetName(static_cast<uint8_t>(ch));
        }
        gui::SurfPanelController panel;
        panel.renderFromTelemetry(tel);
        if (!panel.savePng(pngPath)) {
            std::cerr << "[ERROR] Failed to save panel PNG: " << pngPath << "\n";
            return 1;
        }
        std::cout << "  LCD Panel : " << pngPath << "\n";
    }

    return 0;
}
