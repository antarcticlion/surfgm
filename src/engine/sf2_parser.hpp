// SURFGM_R1 ("表" / Surface) - Phase 1: SoundFont 2.01 Parser
// License: MIT
#pragma once

#include "sf2_types.hpp"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace surfgm {

struct Sf2LoadResult {
    std::unique_ptr<SoundFontBank> bank;
    std::string error;

    bool ok() const noexcept { return bank != nullptr && error.empty(); }
};

class Sf2Parser {
public:
    // Load and parse a SoundFont 2.01 (.sf2) file from disk
    static Sf2LoadResult loadFromFile(const std::string& path);

    // Load and parse a SoundFont 2.01 (.sf2) buffer from memory
    static Sf2LoadResult loadFromMemory(const uint8_t* data, size_t size,
                                        const std::string& sourceLabel = "<memory>");
};

} // namespace surfgm
