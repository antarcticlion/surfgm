// SURFGM_R1 ("表" / Surface) - Phase 1: Default SoundFont Discovery & Bank Resolver
// License: MIT
#pragma once

#include "sf2_types.hpp"
#include <cstdint>
#include <string>
#include <vector>

namespace surfgm {

enum class MidiStandard : uint8_t {
    GM = 0,
    GS = 1,
    XG = 2
};

inline const char* midiStandardName(MidiStandard s) noexcept {
    switch (s) {
        case MidiStandard::GM: return "GM";
        case MidiStandard::GS: return "GS";
        case MidiStandard::XG: return "XG";
    }
    return "GM";
}

enum class FallbackLevel : uint8_t {
    Exact             = 0,
    CustomOverride    = 1,
    StandardAlias     = 2,
    CapitalTone       = 3,
    DefaultDrum       = 4,
    EmergencyFallback = 5,
    NotFound          = 6
};

struct BankResolution {
    int32_t presetIndex      = -1;
    uint16_t resolvedBank    = 0;
    uint16_t resolvedProgram = 0;
    FallbackLevel fallback   = FallbackLevel::NotFound;

    bool valid() const noexcept { return presetIndex >= 0; }
};

struct BankMapOverride {
    MidiStandard standard = MidiStandard::GM;
    bool isDrum           = false;
    uint8_t bankMsb       = 0;
    uint8_t bankLsb       = 0;
    uint8_t program       = 0;
    uint16_t targetSf2Bank    = 0;
    uint16_t targetSf2Program = 0;
};

class BankResolver {
public:
    static constexpr const char* kDefaultSoundFontFilename = "MuseScore_General.sf2";

    // Build ordered candidate search paths for MuseScore_General.sf2
    static std::vector<std::string> defaultSearchPaths(const std::string& pluginDir = "");

    // Return first existing path for MuseScore_General.sf2 (or empty string if none exist)
    static std::string findDefaultSoundFont(const std::string& explicitPath = "",
                                            const std::string& pluginDir = "");

    // Manage custom remap overrides (not called on RT thread during modification)
    void clearOverrides();
    void addOverride(const BankMapOverride& rule);
    const std::vector<BankMapOverride>& overrides() const noexcept { return overrides_; }

    // Resolve (standard, isDrum, bankMsb, bankLsb, program) against a loaded SoundFontBank
    // Zero allocations, RT-safe!
    BankResolution resolve(const SoundFontBank* bank,
                           MidiStandard standard,
                           bool isDrum,
                           uint8_t bankMsb,
                           uint8_t bankLsb,
                           uint8_t program) const noexcept;

private:
    static BankResolution tryLookup(const SoundFontBank& bank,
                                    uint16_t sf2Bank,
                                    uint16_t sf2Program,
                                    FallbackLevel level) noexcept;

    std::vector<BankMapOverride> overrides_;
};

} // namespace surfgm
