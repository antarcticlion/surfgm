// SURFGM_R1 ("表" / Surface) - Minimal Stereo WAV Writer for Offline Verification
// License: MIT
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <string>

namespace surfgm {

inline bool writeStereoWav16(const std::string& path,
                             const float* left,
                             const float* right,
                             uint32_t numFrames,
                             uint32_t sampleRate = 44100) {
    std::ofstream ofs(path, std::ios::binary);
    if (!ofs.is_open()) return false;

    const uint16_t numChannels = 2;
    const uint16_t bitsPerSample = 16;
    const uint16_t blockAlign = numChannels * (bitsPerSample / 8);
    const uint32_t byteRate = sampleRate * blockAlign;
    const uint32_t dataSize = numFrames * blockAlign;
    const uint32_t riffSize = 36 + dataSize;

    auto writeU16 = [&](uint16_t v) {
        char b[2] = { static_cast<char>(v & 0xFF), static_cast<char>((v >> 8) & 0xFF) };
        ofs.write(b, 2);
    };
    auto writeU32 = [&](uint32_t v) {
        char b[4] = {
            static_cast<char>(v & 0xFF),
            static_cast<char>((v >> 8) & 0xFF),
            static_cast<char>((v >> 16) & 0xFF),
            static_cast<char>((v >> 24) & 0xFF)
        };
        ofs.write(b, 4);
    };

    ofs.write("RIFF", 4);
    writeU32(riffSize);
    ofs.write("WAVE", 4);
    ofs.write("fmt ", 4);
    writeU32(16);
    writeU16(1); // PCM
    writeU16(numChannels);
    writeU32(sampleRate);
    writeU32(byteRate);
    writeU16(blockAlign);
    writeU16(bitsPerSample);
    ofs.write("data", 4);
    writeU32(dataSize);

    for (uint32_t i = 0; i < numFrames; ++i) {
        auto toI16 = [](float x) -> uint16_t {
            float c = std::clamp(x, -1.0f, 1.0f);
            int32_t s = static_cast<int32_t>(std::lrint(c * 32767.0f));
            s = std::clamp<int32_t>(s, -32768, 32767);
            return static_cast<uint16_t>(static_cast<int16_t>(s));
        };
        writeU16(toI16(left[i]));
        writeU16(toI16(right[i]));
    }
    return ofs.good();
}

} // namespace surfgm
