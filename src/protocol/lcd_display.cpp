// SURFGM_R1 ("表" / Surface) - Phase 2: GS / XG Hardware Module LCD Display Engine
// License: MIT
#include "lcd_display.hpp"

#include <algorithm>
#include <cstring>

namespace surfgm {
namespace {

inline char sanitizeLcdChar(uint8_t b) noexcept {
    if (b >= 0x20 && b <= 0x7E) return static_cast<char>(b);
    return ' ';
}

} // namespace

std::string LcdSnapshot::renderAsciiArt(char onChar, char offChar) const {
    std::string out;
    out.reserve(kHeight * (kWidth + 1));
    for (uint32_t y = 0; y < kHeight; ++y) {
        for (uint32_t x = 0; x < kWidth; ++x) {
            out.push_back(getDot(x, y) ? onChar : offChar);
        }
        out.push_back('\n');
    }
    return out;
}

std::string LcdSnapshot::textLine(uint32_t lineIndex) const {
    const uint32_t start = (lineIndex == 0) ? 0u : 16u;
    std::string s(text.data() + start, 16);
    while (!s.empty() && s.back() == ' ') s.pop_back();
    return s;
}

LcdDisplayState::LcdDisplayState() {
    resetForStandard(MidiStandard::GM);
}

void LcdDisplayState::beginWrite() noexcept {
    uint64_t s = seq_.load(std::memory_order_relaxed);
    seq_.store(s + 1, std::memory_order_release); // odd = writing
}

void LcdDisplayState::endWrite() noexcept {
    ++state_.revision;
    uint64_t s = seq_.load(std::memory_order_relaxed);
    seq_.store(s + 1, std::memory_order_release); // even = stable
}

void LcdDisplayState::updateLitFlag() noexcept {
    uint16_t acc = 0;
    for (uint16_t r : state_.rows) acc |= r;
    state_.bitmapHasLitDots = (acc != 0);
}

void LcdDisplayState::resetForStandard(MidiStandard standard) noexcept {
    beginWrite();
    for (auto& p : gsPages_) p.fill(0);
    xgRawBitmap_.fill(0);
    state_.clearBitmap();
    state_.mode = LcdContentMode::Status;
    state_.activePage = 0;

    const char* banner = "SURFGM_R1 [GM]  MuseScore Gen   ";
    switch (standard) {
        case MidiStandard::GM:
            state_.theme = LcdBacklightTheme::GM_AmberNeutral;
            banner = "SURFGM_R1 [GM]  Surface PCM     ";
            break;
        case MidiStandard::GS:
            state_.theme = LcdBacklightTheme::GS_Orange;
            banner = "SURFGM_R1 [GS]  GS Reset        ";
            break;
        case MidiStandard::XG:
            state_.theme = LcdBacklightTheme::XG_Green;
            banner = "SURFGM_R1 [XG]  XG System On    ";
            break;
    }
    std::memcpy(state_.text.data(), banner, LcdSnapshot::kTextLen);
    state_.text[LcdSnapshot::kTextLen] = '\0';
    endWrite();
}

void LcdDisplayState::writeTextInternal(uint8_t offset, const uint8_t* data, size_t len) noexcept {
    if (offset >= LcdSnapshot::kTextLen) return;
    if (offset == 0) {
        state_.text.fill(' ');
        state_.text[LcdSnapshot::kTextLen] = '\0';
    }
    const size_t maxWrite = std::min<size_t>(len, LcdSnapshot::kTextLen - offset);
    for (size_t i = 0; i < maxWrite; ++i) {
        state_.text[offset + i] = sanitizeLcdChar(data[i]);
    }
    state_.text[LcdSnapshot::kTextLen] = '\0';
}

void LcdDisplayState::writeGsLetter(uint8_t offset, const uint8_t* data, size_t len) noexcept {
    if (!data || len == 0) return;
    beginWrite();
    writeTextInternal(offset, data, len);
    state_.mode = LcdContentMode::Text;
    ++gsLetterCount_;
    endWrite();
}

void LcdDisplayState::writeXgLetter(uint8_t offset, const uint8_t* data, size_t len) noexcept {
    if (!data || len == 0) return;
    beginWrite();
    writeTextInternal(offset, data, len);
    state_.mode = LcdContentMode::Text;
    ++xgLetterCount_;
    endWrite();
}

void LcdDisplayState::decodeGsPageToActive(uint8_t pageIdx) noexcept {
    // Roland SC-55 / SC-88 GS Display Bitmap (64 bytes -> 16x16 dots):
    // 4 vertical strips x 16 rows:
    //   strip 0 (bytes  0..15): x =  0.. 4 (bit4..bit0)
    //   strip 1 (bytes 16..31): x =  5.. 9 (bit4..bit0)
    //   strip 2 (bytes 32..47): x = 10..14 (bit4..bit0)
    //   strip 3 (bytes 48..63): x = 15     (bit4 only)
    const auto& buf = gsPages_[pageIdx];
    state_.rows.fill(0);

    for (uint32_t strip = 0; strip < 4; ++strip) {
        const uint32_t baseX = strip * 5u;
        const uint32_t colsInStrip = (strip < 3u) ? 5u : 1u;
        for (uint32_t y = 0; y < 16u; ++y) {
            const uint8_t byteVal = buf[strip * 16u + y] & 0x1Fu;
            for (uint32_t b = 0; b < colsInStrip; ++b) {
                if ((byteVal & (1u << (4u - b))) != 0) {
                    state_.setDot(baseX + b, y, true);
                }
            }
        }
    }
    updateLitFlag();
}

void LcdDisplayState::writeGsBitmap(uint8_t page1Based, uint8_t offset, const uint8_t* data, size_t len) noexcept {
    if (!data || len == 0) return;
    if (page1Based < 1 || page1Based > kGsMaxPages) return;
    if (offset >= kGsBitmapBytes) return;

    const uint8_t pageIdx = static_cast<uint8_t>(page1Based - 1);
    beginWrite();
    if (offset == 0 && len < kGsBitmapBytes) {
        gsPages_[pageIdx].fill(0);
    }
    const size_t n = std::min<size_t>(len, kGsBitmapBytes - offset);
    for (size_t i = 0; i < n; ++i) {
        gsPages_[pageIdx][offset + i] = data[i] & 0x7Fu;
    }
    state_.activePage = page1Based;
    decodeGsPageToActive(pageIdx);
    state_.mode = LcdContentMode::Bitmap;
    ++gsBitmapCount_;
    endWrite();
}

void LcdDisplayState::selectGsPage(uint8_t page) noexcept {
    beginWrite();
    if (page == 0) {
        state_.activePage = 0;
        state_.mode = LcdContentMode::Status;
    } else if (page <= kGsMaxPages) {
        state_.activePage = page;
        decodeGsPageToActive(static_cast<uint8_t>(page - 1));
        state_.mode = LcdContentMode::Bitmap;
    }
    endWrite();
}

void LcdDisplayState::decodeXgBufferToActive() noexcept {
    // Yamaha XG Display Bitmap (48 bytes -> 16x16 dots):
    // 3 vertical bands x 16 columns (MSB bit6 = top of band):
    //   Band 0 (bytes  0..15): x = 0..15, y =  0.. 6 (bit6..bit0)
    //   Band 1 (bytes 16..31): x = 0..15, y =  7..13 (bit6..bit0)
    //   Band 2 (bytes 32..47): x = 0..15, y = 14..15 (bit6, bit5)
    state_.rows.fill(0);

    for (uint32_t x = 0; x < 16u; ++x) {
        const uint8_t b0 = xgRawBitmap_[x] & 0x7Fu;
        for (uint32_t dy = 0; dy < 7u; ++dy) {
            if ((b0 & (1u << (6u - dy))) != 0) {
                state_.setDot(x, dy, true);
            }
        }
        const uint8_t b1 = xgRawBitmap_[16u + x] & 0x7Fu;
        for (uint32_t dy = 0; dy < 7u; ++dy) {
            if ((b1 & (1u << (6u - dy))) != 0) {
                state_.setDot(x, 7u + dy, true);
            }
        }
        const uint8_t b2 = xgRawBitmap_[32u + x] & 0x7Fu;
        if ((b2 & (1u << 6u)) != 0) state_.setDot(x, 14u, true);
        if ((b2 & (1u << 5u)) != 0) state_.setDot(x, 15u, true);
    }
    updateLitFlag();
}

void LcdDisplayState::writeXgBitmap(uint8_t offset, const uint8_t* data, size_t len) noexcept {
    if (!data || len == 0) return;
    if (offset >= kXgBitmapBytes) return;

    beginWrite();
    if (offset == 0 && len < kXgBitmapBytes) {
        xgRawBitmap_.fill(0);
    }
    const size_t n = std::min<size_t>(len, kXgBitmapBytes - offset);
    for (size_t i = 0; i < n; ++i) {
        xgRawBitmap_[offset + i] = data[i] & 0x7Fu;
    }
    state_.activePage = 0;
    decodeXgBufferToActive();
    state_.mode = LcdContentMode::Bitmap;
    ++xgBitmapCount_;
    endWrite();
}

void LcdDisplayState::clearBitmap() noexcept {
    beginWrite();
    state_.clearBitmap();
    state_.mode = LcdContentMode::Status;
    endWrite();
}

LcdSnapshot LcdDisplayState::snapshot() const noexcept {
    LcdSnapshot copy{};
    for (int attempt = 0; attempt < 8; ++attempt) {
        const uint64_t s1 = seq_.load(std::memory_order_acquire);
        if (s1 & 1u) continue; // writer active
        copy = state_;
        const uint64_t s2 = seq_.load(std::memory_order_acquire);
        if (s1 == s2) return copy;
    }
    return state_;
}

} // namespace surfgm
