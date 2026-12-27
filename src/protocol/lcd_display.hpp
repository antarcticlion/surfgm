// SURFGM_R1 ("表" / Surface) - Phase 2: GS / XG Hardware Module LCD Display Engine
// Supports:
//   - Roland GS Display Letter  (F0 41 dev 45 12 10 00 ofs <ascii...> sum F7)
//   - Roland GS Display Bitmap  (F0 41 dev 45 12 10 <page:01..0A> ofs <64 bytes> sum F7) 16x16 dots
//   - Roland GS Page Select     (F0 41 dev 45 12 10 20 00 <page> sum F7)
//   - Yamaha XG Display Letter  (F0 43 1n  4C 06 00 ofs <ascii...> F7)
//   - Yamaha XG Display Bitmap  (F0 43 1n  4C 07 00 ofs <48 bytes> F7) 16x16 dots (7+7+2 vertical bands)
// License: MIT
#pragma once

#include "../engine/bank_resolver.hpp"
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>

namespace surfgm {

enum class LcdContentMode : uint8_t {
    Status = 0,  // Default hardware status / level meter view
    Text   = 1,  // Display Letter active
    Bitmap = 2   // 16x16 Dot-Matrix Bitmap active
};

enum class LcdBacklightTheme : uint8_t {
    GM_AmberNeutral = 0,
    GS_Orange       = 1,
    XG_Green        = 2
};

struct LcdSnapshot {
    static constexpr uint32_t kWidth  = 16;
    static constexpr uint32_t kHeight = 16;
    static constexpr uint32_t kTextLen = 32;

    LcdContentMode mode          = LcdContentMode::Status;
    LcdBacklightTheme theme      = LcdBacklightTheme::GM_AmberNeutral;
    uint8_t activePage           = 0;      // 0 = direct/XG, 1..10 = GS page
    bool bitmapHasLitDots        = false;
    uint64_t revision            = 0;

    // 16 rows x 16 cols; bit (15 - x) corresponds to column x in [0, 15]
    std::array<uint16_t, kHeight> rows{};

    // 32-character ASCII display text (null-terminated)
    std::array<char, kTextLen + 1> text{};

    bool getDot(uint32_t x, uint32_t y) const noexcept {
        if (x >= kWidth || y >= kHeight) return false;
        return ((rows[y] >> (15u - x)) & 1u) != 0;
    }

    void setDot(uint32_t x, uint32_t y, bool on) noexcept {
        if (x >= kWidth || y >= kHeight) return;
        const uint16_t mask = static_cast<uint16_t>(1u << (15u - x));
        if (on) rows[y] |= mask;
        else    rows[y] &= static_cast<uint16_t>(~mask);
    }

    void clearBitmap() noexcept {
        rows.fill(0);
        bitmapHasLitDots = false;
    }

    // Utility for CLI / automated test verification
    std::string renderAsciiArt(char onChar = '#', char offChar = '.') const;
    std::string textLine(uint32_t lineIndex) const; // lineIndex 0 (chars 0..15) or 1 (chars 16..31)
};

class LcdDisplayState {
public:
    static constexpr size_t kGsMaxPages    = 10;
    static constexpr size_t kGsBitmapBytes = 64;
    static constexpr size_t kXgBitmapBytes = 48;

    LcdDisplayState();

    // Reset LCD state to standard boot/reset banner (RT-safe, zero allocation)
    void resetForStandard(MidiStandard standard) noexcept;

    // GS Display Letter (address 10 00 <offset>)
    void writeGsLetter(uint8_t offset, const uint8_t* data, size_t len) noexcept;

    // GS Display Bitmap (address 10 <page:01..0A> <offset>)
    void writeGsBitmap(uint8_t page1Based, uint8_t offset, const uint8_t* data, size_t len) noexcept;

    // GS Display Page Select (address 10 20 00, value 00..0A)
    void selectGsPage(uint8_t page) noexcept;

    // XG Display Letter (address 06 00 <offset>)
    void writeXgLetter(uint8_t offset, const uint8_t* data, size_t len) noexcept;

    // XG Display Bitmap (address 07 00 <offset>)
    void writeXgBitmap(uint8_t offset, const uint8_t* data, size_t len) noexcept;

    // Clear bitmap and return to default status view
    void clearBitmap() noexcept;

    // Lock-free seqlock snapshot read for GUI thread
    LcdSnapshot snapshot() const noexcept;

    // Direct RT-thread read access
    const LcdSnapshot& rtState() const noexcept { return state_; }

    uint64_t gsLetterCount() const noexcept { return gsLetterCount_; }
    uint64_t gsBitmapCount() const noexcept { return gsBitmapCount_; }
    uint64_t xgLetterCount() const noexcept { return xgLetterCount_; }
    uint64_t xgBitmapCount() const noexcept { return xgBitmapCount_; }

private:
    void beginWrite() noexcept;
    void endWrite() noexcept;
    void writeTextInternal(uint8_t offset, const uint8_t* data, size_t len) noexcept;
    void decodeGsPageToActive(uint8_t pageIdx) noexcept;
    void decodeXgBufferToActive() noexcept;
    void updateLitFlag() noexcept;

    // Double-checked seqlock counter for lock-free GUI reads
    mutable std::atomic<uint64_t> seq_{0};
    LcdSnapshot state_{};

    // Raw page buffers so partial offset writes reconstruct accurately
    std::array<std::array<uint8_t, kGsBitmapBytes>, kGsMaxPages> gsPages_{};
    std::array<uint8_t, kXgBitmapBytes> xgRawBitmap_{};

    uint64_t gsLetterCount_ = 0;
    uint64_t gsBitmapCount_ = 0;
    uint64_t xgLetterCount_ = 0;
    uint64_t xgBitmapCount_ = 0;
};

} // namespace surfgm
