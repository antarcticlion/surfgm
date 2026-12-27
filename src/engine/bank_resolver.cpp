// SURFGM_R1 ("表" / Surface) - Phase 1: Default SoundFont Discovery & Bank Resolver
// License: MIT
#include "bank_resolver.hpp"

#include <cstdlib>
#include <filesystem>

namespace surfgm {

namespace fs = std::filesystem;

std::vector<std::string> BankResolver::defaultSearchPaths(const std::string& pluginDir) {
    std::vector<std::string> paths;
    const std::string fn(kDefaultSoundFontFilename);

    // 1. Environment variable override
    if (const char* envPath = std::getenv("SURFGM_SOUNDFONT")) {
        if (envPath[0] != '\0') {
            paths.emplace_back(envPath);
        }
    }

    // 2. Plugin / executable directory relative paths
    if (!pluginDir.empty()) {
        paths.push_back((fs::path(pluginDir) / "soundfonts" / fn).string());
        paths.push_back((fs::path(pluginDir) / fn).string());
    }
    paths.push_back((fs::path("soundfonts") / fn).string());
    paths.push_back(fn);

    // 3. Platform standard SoundFont & MuseScore installation directories
#if defined(_WIN32)
    if (const char* appData = std::getenv("APPDATA")) {
        paths.push_back((fs::path(appData) / "SURFGM_R1" / fn).string());
    }
    if (const char* progFiles = std::getenv("ProgramFiles")) {
        paths.push_back((fs::path(progFiles) / "MuseScore 4" / "sound" / fn).string());
        paths.push_back((fs::path(progFiles) / "MuseScore 3" / "sound" / fn).string());
    }
    if (const char* progFiles86 = std::getenv("ProgramFiles(x86)")) {
        paths.push_back((fs::path(progFiles86) / "MuseScore 4" / "sound" / fn).string());
        paths.push_back((fs::path(progFiles86) / "MuseScore 3" / "sound" / fn).string());
    }
#else
    if (const char* home = std::getenv("HOME")) {
        paths.push_back((fs::path(home) / ".local" / "share" / "soundfonts" / fn).string());
        paths.push_back((fs::path(home) / ".config" / "SURFGM_R1" / fn).string());
    }
    paths.push_back("/usr/share/sounds/sf2/" + fn);
    paths.push_back("/usr/share/soundfonts/" + fn);
    paths.push_back("/usr/local/share/soundfonts/" + fn);
    paths.push_back("/usr/share/mscore-4.0/sound/" + fn);
    paths.push_back("/usr/share/mscore-3.6/sound/" + fn);
    paths.push_back("/usr/share/mscore/sound/" + fn);
#endif

    return paths;
}

std::string BankResolver::findDefaultSoundFont(const std::string& explicitPath,
                                               const std::string& pluginDir) {
    std::error_code ec;
    if (!explicitPath.empty()) {
        if (fs::is_regular_file(explicitPath, ec)) {
            return explicitPath;
        }
    }
    for (const auto& candidate : defaultSearchPaths(pluginDir)) {
        ec.clear();
        if (fs::is_regular_file(candidate, ec)) {
            return candidate;
        }
    }
    return {};
}

void BankResolver::clearOverrides() {
    overrides_.clear();
}

void BankResolver::addOverride(const BankMapOverride& rule) {
    overrides_.push_back(rule);
}

BankResolution BankResolver::tryLookup(const SoundFontBank& bank,
                                       uint16_t sf2Bank,
                                       uint16_t sf2Program,
                                       FallbackLevel level) noexcept {
    const int32_t idx = bank.findPresetIndex(sf2Bank, sf2Program);
    if (idx >= 0) {
        return { idx, sf2Bank, sf2Program, level };
    }
    return {};
}

BankResolution BankResolver::resolve(const SoundFontBank* bank,
                                     MidiStandard standard,
                                     bool isDrum,
                                     uint8_t bankMsb,
                                     uint8_t bankLsb,
                                     uint8_t program) const noexcept {
    if (!bank || bank->empty()) {
        return {};
    }

    // 0. Check explicit user/profile override rules first
    for (const auto& rule : overrides_) {
        if (rule.standard == standard &&
            rule.isDrum == isDrum &&
            rule.bankMsb == bankMsb &&
            rule.bankLsb == bankLsb &&
            rule.program == program) {
            auto r = tryLookup(*bank, rule.targetSf2Bank, rule.targetSf2Program, FallbackLevel::CustomOverride);
            if (r.valid()) return r;
        }
    }

    // Determine effective drum state (also honors XG MSB=126/127 and GM2 MSB=120)
    const bool xgDrumBank  = (standard == MidiStandard::XG && (bankMsb == 126 || bankMsb == 127));
    const bool gm2DrumBank = (standard == MidiStandard::GS && bankMsb == 120);
    const bool treatAsDrum = isDrum || xgDrumBank || gm2DrumBank;

    if (treatAsDrum) {
        // XG SFX Kit (MSB=126) -> try Bank 126, then Bank 128 Prog 56 (GS/GM2 SFX Kit), then Bank 128 Prog pc
        if (standard == MidiStandard::XG && bankMsb == 126) {
            if (auto r = tryLookup(*bank, 126, program, FallbackLevel::Exact); r.valid()) return r;
            if (auto r = tryLookup(*bank, 128, 56, FallbackLevel::StandardAlias); r.valid()) return r;
            if (auto r = tryLookup(*bank, 128, program, FallbackLevel::StandardAlias); r.valid()) return r;
        }

        // GS non-zero MSB drum bank check if SF2 stores sub-drum banks at 128+MSB
        if (standard == MidiStandard::GS && bankMsb > 0 && bankMsb < 120) {
            if (auto r = tryLookup(*bank, static_cast<uint16_t>(128 + bankMsb), program, FallbackLevel::Exact); r.valid()) {
                return r;
            }
        }

        // Standard SF2 percussion bank (Bank 128)
        if (standard == MidiStandard::GM) {
            // GM1 standard drum kit; allow PC kit if present in Bank 128, else Standard Kit (128:0)
            if (auto r = tryLookup(*bank, 128, program,
                                   program == 0 ? FallbackLevel::Exact : FallbackLevel::StandardAlias);
                r.valid()) {
                return r;
            }
        } else {
            if (auto r = tryLookup(*bank, 128, program, FallbackLevel::Exact); r.valid()) return r;
            if (standard == MidiStandard::XG) {
                if (auto r = tryLookup(*bank, 127, program, FallbackLevel::StandardAlias); r.valid()) return r;
            }
        }

        // Fallback to Standard Kit (Bank 128, Program 0)
        if (auto r = tryLookup(*bank, 128, 0, FallbackLevel::DefaultDrum); r.valid()) return r;

        // Find first available Bank 128 preset if Program 0 is absent
        for (size_t i = 0; i < bank->presets.size(); ++i) {
            if (bank->presets[i].bank == 128) {
                return { static_cast<int32_t>(i), bank->presets[i].bank, bank->presets[i].program,
                         FallbackLevel::DefaultDrum };
            }
        }

        // Last resort emergency fallback
        return { 0, bank->presets[0].bank, bank->presets[0].program, FallbackLevel::EmergencyFallback };
    }

    // Melodic preset resolution
    switch (standard) {
        case MidiStandard::GM: {
            // GM mode ignores Bank MSB/LSB and strictly uses Bank 0
            if (auto r = tryLookup(*bank, 0, program, FallbackLevel::Exact); r.valid()) return r;
            break;
        }
        case MidiStandard::GS: {
            if (bankMsb == 121 && bankLsb > 0) {
                // GM2 melody bank convention (MSB 121, LSB = variation)
                if (auto r = tryLookup(*bank, bankLsb, program, FallbackLevel::StandardAlias); r.valid()) return r;
            }
            if (bankMsb > 0) {
                // GS variation bank stored directly as SF2 bank == MSB (standard in MuseScore_General & SC-55/88 SF2s)
                if (auto r = tryLookup(*bank, bankMsb, program, FallbackLevel::Exact); r.valid()) return r;
                if (bankLsb > 0) {
                    if (auto r = tryLookup(*bank, bankLsb, program, FallbackLevel::StandardAlias); r.valid()) return r;
                }
                // Capital Tone fallback (Bank 0, same Program)
                if (auto r = tryLookup(*bank, 0, program, FallbackLevel::CapitalTone); r.valid()) return r;
            } else {
                if (auto r = tryLookup(*bank, 0, program, FallbackLevel::Exact); r.valid()) return r;
            }
            break;
        }
        case MidiStandard::XG: {
            if (bankMsb == 64) {
                // XG SFX voices
                if (auto r = tryLookup(*bank, 64, program, FallbackLevel::Exact); r.valid()) return r;
                if (auto r = tryLookup(*bank, 0, program, FallbackLevel::CapitalTone); r.valid()) return r;
            } else if (bankMsb == 0) {
                if (bankLsb > 0) {
                    // XG melody variation uses LSB
                    if (auto r = tryLookup(*bank, bankLsb, program, FallbackLevel::Exact); r.valid()) return r;
                    if (auto r = tryLookup(*bank, 0, program, FallbackLevel::CapitalTone); r.valid()) return r;
                } else {
                    if (auto r = tryLookup(*bank, 0, program, FallbackLevel::Exact); r.valid()) return r;
                }
            } else {
                if (auto r = tryLookup(*bank, bankMsb, program, FallbackLevel::Exact); r.valid()) return r;
                if (bankLsb > 0) {
                    if (auto r = tryLookup(*bank, bankLsb, program, FallbackLevel::StandardAlias); r.valid()) return r;
                }
                if (auto r = tryLookup(*bank, 0, program, FallbackLevel::CapitalTone); r.valid()) return r;
            }
            break;
        }
    }

    // Emergency fallback to preset 0
    return { 0, bank->presets[0].bank, bank->presets[0].program, FallbackLevel::EmergencyFallback };
}

} // namespace surfgm
