// SURFGM_R1 ("表" / Surface) - Phase 5: Software-Rendered Hardware Front Panel GUI
// 90s SC-88/MU100 Desktop PCM Sound Module Aesthetic + Live 16x16 Dot-Matrix & 2x16 Text LCD
// License: MIT
#include "surf_panel.hpp"
#include "bitmap_font.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>

namespace surfgm::gui {
namespace {

constexpr float kPi = 3.14159265358979323846f;

inline constexpr uint32_t rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) noexcept {
    return (static_cast<uint32_t>(a) << 24) |
           (static_cast<uint32_t>(r) << 16) |
           (static_cast<uint32_t>(g) << 8)  |
           static_cast<uint32_t>(b);
}

inline uint32_t lerpColor(uint32_t c0, uint32_t c1, float t) noexcept {
    t = std::clamp(t, 0.0f, 1.0f);
    const int r0 = (c0 >> 16) & 0xFF, g0 = (c0 >> 8) & 0xFF, b0 = c0 & 0xFF;
    const int r1 = (c1 >> 16) & 0xFF, g1 = (c1 >> 8) & 0xFF, b1 = c1 & 0xFF;
    const uint8_t r = static_cast<uint8_t>(r0 + (r1 - r0) * t);
    const uint8_t g = static_cast<uint8_t>(g0 + (g1 - g0) * t);
    const uint8_t b = static_cast<uint8_t>(b0 + (b1 - b0) * t);
    return rgba(r, g, b);
}

const char* reverbMacroName(ReverbMacro m) noexcept {
    switch (m) {
        case ReverbMacro::Room1:    return "ROOM 1";
        case ReverbMacro::Room2:    return "ROOM 2";
        case ReverbMacro::Room3:    return "ROOM 3";
        case ReverbMacro::Hall1:    return "HALL 1";
        case ReverbMacro::Hall2:    return "HALL 2";
        case ReverbMacro::Plate:    return "PLATE";
        case ReverbMacro::Delay:    return "DELAY";
        case ReverbMacro::PanDelay: return "PAN DLY";
        case ReverbMacro::Stage:    return "STAGE";
    }
    return "HALL 1";
}

const char* chorusMacroName(ChorusMacro m) noexcept {
    switch (m) {
        case ChorusMacro::Chorus1:        return "CHORUS 1";
        case ChorusMacro::Chorus2:        return "CHORUS 2";
        case ChorusMacro::Chorus3:        return "CHORUS 3";
        case ChorusMacro::Chorus4:        return "CHORUS 4";
        case ChorusMacro::FeedbackChorus: return "FB CHOR";
        case ChorusMacro::Flanger:        return "FLANGER";
        case ChorusMacro::ShortDelay:     return "SHRT DLY";
        case ChorusMacro::Celeste:        return "CELESTE";
    }
    return "CHORUS 1";
}

const char* variationTypeName(VariationEffectType t) noexcept {
    switch (t) {
        case VariationEffectType::Thru:        return "THRU";
        case VariationEffectType::DelayLCR:    return "DLY LCR";
        case VariationEffectType::StereoDelay: return "ST DELAY";
        case VariationEffectType::Chorus:      return "CHORUS";
        case VariationEffectType::Flanger:     return "FLANGER";
        case VariationEffectType::Phaser:      return "PHASER";
        case VariationEffectType::AutoWah:     return "AUTO WAH";
        case VariationEffectType::Distortion:  return "DISTORT";
        case VariationEffectType::Overdrive:   return "OVRDRIVE";
        case VariationEffectType::Rotary:      return "ROTARY";
        case VariationEffectType::LoFiEq:      return "LO-FI EQ";
    }
    return "THRU";
}

// ============================================================================
// Minimal Pure-C++ Lossless PNG Writer (CRC32 + Adler32 + Stored Deflate Blocks)
// Zero external dependencies (no libpng / zlib link required on Linux or Windows)
// ============================================================================

uint32_t crc32Update(uint32_t crc, const uint8_t* data, size_t len) noexcept {
    static uint32_t table[256]{};
    static bool init = false;
    if (!init) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) {
                c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            }
            table[i] = c;
        }
        init = true;
    }
    crc = ~crc;
    for (size_t i = 0; i < len; ++i) {
        crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    }
    return ~crc;
}

void pushU32BE(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(v & 0xFF));
}

void appendPngChunk(std::vector<uint8_t>& out, const char type[4], const std::vector<uint8_t>& data) {
    pushU32BE(out, static_cast<uint32_t>(data.size()));
    const size_t typeStart = out.size();
    out.push_back(static_cast<uint8_t>(type[0]));
    out.push_back(static_cast<uint8_t>(type[1]));
    out.push_back(static_cast<uint8_t>(type[2]));
    out.push_back(static_cast<uint8_t>(type[3]));
    out.insert(out.end(), data.begin(), data.end());
    uint32_t crc = crc32Update(0, out.data() + typeStart, 4 + data.size());
    pushU32BE(out, crc);
}

} // namespace

bool writeArgbToPng(const std::string& path, const uint32_t* argb, int width, int height) {
    if (!argb || width <= 0 || height <= 0) return false;

    // Build raw scanlines: filter byte (0) + RGB per pixel
    const size_t rowBytes = 1 + static_cast<size_t>(width) * 3;
    std::vector<uint8_t> raw;
    raw.reserve(rowBytes * static_cast<size_t>(height));
    for (int y = 0; y < height; ++y) {
        raw.push_back(0); // filter type 0 (None)
        const uint32_t* row = argb + static_cast<size_t>(y) * static_cast<size_t>(width);
        for (int x = 0; x < width; ++x) {
            const uint32_t p = row[x];
            raw.push_back(static_cast<uint8_t>((p >> 16) & 0xFF));
            raw.push_back(static_cast<uint8_t>((p >> 8) & 0xFF));
            raw.push_back(static_cast<uint8_t>(p & 0xFF));
        }
    }

    // Wrap raw scanlines in valid ZLIB stream with uncompressed DEFLATE blocks
    std::vector<uint8_t> zstream;
    zstream.reserve(raw.size() + (raw.size() / 65535 + 1) * 5 + 6);
    zstream.push_back(0x78); // CMF: Deflate, 32K window
    zstream.push_back(0x01); // FLG: no dict, check bits valid (0x7801 % 31 == 0)

    uint32_t adlerA = 1, adlerB = 0;
    size_t pos = 0;
    while (pos < raw.size()) {
        const size_t chunk = std::min<size_t>(65535, raw.size() - pos);
        const bool isFinal = (pos + chunk >= raw.size());
        zstream.push_back(isFinal ? 0x01 : 0x00); // BFINAL + BTYPE=00 (stored)
        const uint16_t len = static_cast<uint16_t>(chunk);
        const uint16_t nlen = static_cast<uint16_t>(~len);
        zstream.push_back(static_cast<uint8_t>(len & 0xFF));
        zstream.push_back(static_cast<uint8_t>((len >> 8) & 0xFF));
        zstream.push_back(static_cast<uint8_t>(nlen & 0xFF));
        zstream.push_back(static_cast<uint8_t>((nlen >> 8) & 0xFF));
        zstream.insert(zstream.end(), raw.begin() + static_cast<std::ptrdiff_t>(pos),
                       raw.begin() + static_cast<std::ptrdiff_t>(pos + chunk));

        for (size_t i = 0; i < chunk; ++i) {
            adlerA = (adlerA + raw[pos + i]) % 65521u;
            adlerB = (adlerB + adlerA) % 65521u;
        }
        pos += chunk;
    }
    pushU32BE(zstream, (adlerB << 16) | adlerA);

    std::vector<uint8_t> png;
    static constexpr uint8_t kSig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
    png.insert(png.end(), kSig, kSig + 8);

    std::vector<uint8_t> ihdr;
    pushU32BE(ihdr, static_cast<uint32_t>(width));
    pushU32BE(ihdr, static_cast<uint32_t>(height));
    ihdr.push_back(8); // bit depth
    ihdr.push_back(2); // color type: Truecolor RGB
    ihdr.push_back(0); // compression
    ihdr.push_back(0); // filter
    ihdr.push_back(0); // interlace
    appendPngChunk(png, "IHDR", ihdr);
    appendPngChunk(png, "IDAT", zstream);
    appendPngChunk(png, "IEND", {});

    std::ofstream ofs(path, std::ios::binary);
    if (!ofs.is_open()) return false;
    ofs.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    return ofs.good();
}

// ============================================================================
// SurfPanelController Layout Geometry
// ============================================================================

SurfPanelController::SurfPanelController(vst3::ISurfInspector* inspector,
                                         vst3::IEditController* controller)
    : inspector_(inspector), controller_(controller), fb_(static_cast<size_t>(kWidth * kHeight), 0) {
    for (int ch = 0; ch < 16; ++ch) {
        telemetry_.channels[static_cast<size_t>(ch)].resetToDefault(static_cast<uint8_t>(ch));
        telemetry_.presetNames[static_cast<size_t>(ch)] = (ch == 9) ? "Standard Kit" : "Grand Piano";
    }
}

void SurfPanelController::attach(vst3::ISurfInspector* inspector, vst3::IEditController* controller) noexcept {
    inspector_  = inspector;
    controller_ = controller;
}

Rect SurfPanelController::modeLockRect(int idx) const noexcept {
    return { 464 + idx * 46, 36, 42, 20 };
}

Rect SurfPanelController::resetButtonRect(int idx) const noexcept {
    return { 664 + idx * 54, 36, 50, 20 };
}

Rect SurfPanelController::channelStripRect(int ch) const noexcept {
    constexpr int startX = 20;
    constexpr int stride = 63; // 16 * 63 - 5 = 1003 px (fits cleanly inside 1040 px)
    return { startX + ch * stride, 264, 58, 250 };
}

Rect SurfPanelController::channelMuteRect(int ch) const noexcept {
    Rect s = channelStripRect(ch);
    return { s.x + 5, s.y + s.h - 24, 22, 18 };
}

Rect SurfPanelController::channelSoloRect(int ch) const noexcept {
    Rect s = channelStripRect(ch);
    return { s.x + 31, s.y + s.h - 24, 22, 18 };
}

Rect SurfPanelController::knobRect(int idx) const noexcept {
    return { 28 + idx * 116, 534 + bottomYOffset(), 96, 74 };
}

Rect SurfPanelController::toggleRect(int idx) const noexcept {
    return { 508 + idx * 104, 544 + bottomYOffset(), 96, 54 };
}

Rect SurfPanelController::channelToggleRect() const noexcept {
    return { 946, 8, 78, 20 };
}

// ============================================================================
// Telemetry Polling & Interaction
// ============================================================================

void SurfPanelController::pollTelemetry() {
    if (inspector_) {
        telemetry_.activeStandard = inspector_->getActiveStandard();
        telemetry_.activeVoices   = inspector_->getActiveVoiceCount();
        telemetry_.lcd            = inspector_->getLcdSnapshot();
        telemetry_.fx             = inspector_->getEffectState();
        telemetry_.master         = inspector_->getMasterMeters();
        telemetry_.stats          = inspector_->getProtocolStats();
        const uint64_t resetTotal = telemetry_.stats.gmResets +
                                    telemetry_.stats.gsResets +
                                    telemetry_.stats.xgResets;
        if (resetTotal != lastResetTotal_) {
            smoothPeak_.fill(0.0f);
            peakHold_.fill(0.0f);
            smoothMasterL_ = 0.0f;
            smoothMasterR_ = 0.0f;
            lastResetTotal_ = resetTotal;
        }

        char buf[256]{};
        if (inspector_->getLoadedSoundFontName(buf, sizeof(buf)) == vst3::kResultOk) {
            telemetry_.sf2Name = buf;
        }
        if (inspector_->getLoadedSoundFontPath(buf, sizeof(buf)) == vst3::kResultOk) {
            telemetry_.sf2Path = buf;
        }

        for (int ch = 0; ch < 16; ++ch) {
            auto c = inspector_->getChannelState(static_cast<uint8_t>(ch));
            telemetry_.channels[static_cast<size_t>(ch)] = c;
            if (inspector_->getChannelPresetName(static_cast<uint8_t>(ch), buf, sizeof(buf)) == vst3::kResultOk) {
                telemetry_.presetNames[static_cast<size_t>(ch)] = buf;
            }
            const float pk = std::max(c.peakL, c.peakR);
            float& sm = smoothPeak_[static_cast<size_t>(ch)];
            sm = (pk > sm) ? pk : (sm * 0.84f);
            float& ph = peakHold_[static_cast<size_t>(ch)];
            ph = (pk > ph) ? pk : std::max(0.0f, ph - 0.015f);
        }

        smoothMasterL_ = (telemetry_.master.peakL > smoothMasterL_) ? telemetry_.master.peakL : (smoothMasterL_ * 0.86f);
        smoothMasterR_ = (telemetry_.master.peakR > smoothMasterR_) ? telemetry_.master.peakR : (smoothMasterR_ * 0.86f);
    }

    if (controller_) {
        telemetry_.masterGainNorm     = controller_->getParamNormalized(vst3::kParamMasterGain);
        telemetry_.modeLockNorm       = controller_->getParamNormalized(vst3::kParamModeLock);
        telemetry_.maxPolyNorm        = controller_->getParamNormalized(vst3::kParamMaxPolyphony);
        telemetry_.fxBypassNorm       = controller_->getParamNormalized(vst3::kParamFxBypass);
        telemetry_.limiterEnableNorm  = controller_->getParamNormalized(vst3::kParamLimiterEnable);
        telemetry_.eqLowNorm          = controller_->getParamNormalized(vst3::kParamMasterEqLow);
        telemetry_.eqHighNorm         = controller_->getParamNormalized(vst3::kParamMasterEqHigh);
        telemetry_.interpModeNorm     = controller_->getParamNormalized(vst3::kParamInterpMode);
        telemetry_.checksumPolicyNorm = controller_->getParamNormalized(vst3::kParamChecksumPolicy);
        telemetry_.maxPolyphony       = vst3::polyphonyNormToPlain(telemetry_.maxPolyNorm);
    }
}

void SurfPanelController::setControllerParam(vst3::ParamID id, double normVal) {
    normVal = std::clamp(normVal, 0.0, 1.0);
    if (controller_) {
        controller_->setParamNormalized(id, normVal);
    }
    switch (id) {
        case vst3::kParamMasterGain:     telemetry_.masterGainNorm = normVal; break;
        case vst3::kParamModeLock:       telemetry_.modeLockNorm = normVal; break;
        case vst3::kParamMaxPolyphony:   telemetry_.maxPolyNorm = normVal; telemetry_.maxPolyphony = vst3::polyphonyNormToPlain(normVal); break;
        case vst3::kParamFxBypass:       telemetry_.fxBypassNorm = normVal; break;
        case vst3::kParamLimiterEnable:  telemetry_.limiterEnableNorm = normVal; break;
        case vst3::kParamMasterEqLow:    telemetry_.eqLowNorm = normVal; break;
        case vst3::kParamMasterEqHigh:   telemetry_.eqHighNorm = normVal; break;
        case vst3::kParamInterpMode:     telemetry_.interpModeNorm = normVal; break;
        case vst3::kParamChecksumPolicy: telemetry_.checksumPolicyNorm = normVal; break;
        default: break;
    }
}

double SurfPanelController::getKnobNorm(int idx) const noexcept {
    switch (idx) {
        case 0: return telemetry_.masterGainNorm;
        case 1: return telemetry_.eqLowNorm;
        case 2: return telemetry_.eqHighNorm;
        case 3: return telemetry_.maxPolyNorm;
        default: return 0.5;
    }
}

vst3::ParamID SurfPanelController::getKnobParamId(int idx) const noexcept {
    switch (idx) {
        case 0: return vst3::kParamMasterGain;
        case 1: return vst3::kParamMasterEqLow;
        case 2: return vst3::kParamMasterEqHigh;
        case 3: return vst3::kParamMaxPolyphony;
        default: return vst3::kParamMasterGain;
    }
}

bool SurfPanelController::onMouseDown(int x, int y, int button) {
    if (button != 1) return false;

    // 0. Channel-indicator visibility toggle (top-right LED button)
    if (channelToggleRect().contains(x, y)) {
        showChannels_ = !showChannels_;
        return true;
    }

    // 1. Mode Lock buttons (Auto / GM / GS / XG)
    for (int i = 0; i < 4; ++i) {
        if (modeLockRect(i).contains(x, y)) {
            setControllerParam(vst3::kParamModeLock, vst3::modeLockEnumToNorm(static_cast<ModeLock>(i)));
            return true;
        }
    }

    // 2. Manual Reset buttons (GM ON / GS RST / XG ON)
    for (int i = 0; i < 3; ++i) {
        if (resetButtonRect(i).contains(x, y)) {
            const auto target = static_cast<MidiStandard>(i);
            if (inspector_) inspector_->triggerManualReset(target);
            if (controller_) controller_->setParamNormalized(vst3::kParamManualReset, static_cast<double>(i + 1) / 3.0);
            return true;
        }
    }

    // 3. 16-Channel strips (Mute / Solo / Select)
    for (int ch = 0; showChannels_ && ch < 16; ++ch) {
        if (channelMuteRect(ch).contains(x, y)) {
            auto& c = telemetry_.channels[static_cast<size_t>(ch)];
            c.mute = !c.mute;
            if (inspector_) inspector_->setChannelMuteSolo(static_cast<uint8_t>(ch), c.mute, c.solo);
            return true;
        }
        if (channelSoloRect(ch).contains(x, y)) {
            auto& c = telemetry_.channels[static_cast<size_t>(ch)];
            c.solo = !c.solo;
            if (inspector_) inspector_->setChannelMuteSolo(static_cast<uint8_t>(ch), c.mute, c.solo);
            return true;
        }
        if (channelStripRect(ch).contains(x, y)) {
            selectedChannel_ = ch;
            return true;
        }
    }

    // 4. Bottom Rotary Knobs
    for (int i = 0; i < 4; ++i) {
        if (knobRect(i).contains(x, y)) {
            draggingKnob_ = i;
            dragStartY_   = y;
            dragStartVal_ = getKnobNorm(i);
            return true;
        }
    }

    // 5. Bottom Toggle Switches
    for (int i = 0; i < 4; ++i) {
        if (toggleRect(i).contains(x, y)) {
            if (i == 0) setControllerParam(vst3::kParamFxBypass, telemetry_.fxBypassNorm >= 0.5 ? 0.0 : 1.0);
            if (i == 1) setControllerParam(vst3::kParamLimiterEnable, telemetry_.limiterEnableNorm >= 0.5 ? 0.0 : 1.0);
            if (i == 2) setControllerParam(vst3::kParamInterpMode, telemetry_.interpModeNorm >= 0.5 ? 0.0 : 1.0);
            if (i == 3) setControllerParam(vst3::kParamChecksumPolicy, telemetry_.checksumPolicyNorm >= 0.5 ? 0.0 : 1.0);
            return true;
        }
    }

    return false;
}

bool SurfPanelController::onMouseMove(int /*x*/, int y) {
    if (draggingKnob_ < 0) return false;
    const double delta = static_cast<double>(dragStartY_ - y) / 140.0;
    const double nextVal = std::clamp(dragStartVal_ + delta, 0.0, 1.0);
    setControllerParam(getKnobParamId(draggingKnob_), nextVal);
    return true;
}

bool SurfPanelController::onMouseUp(int /*x*/, int /*y*/, int /*button*/) {
    if (draggingKnob_ >= 0) {
        draggingKnob_ = -1;
        return true;
    }
    return false;
}

bool SurfPanelController::onMouseWheel(int x, int y, float delta) {
    for (int i = 0; i < 4; ++i) {
        if (knobRect(i).contains(x, y)) {
            const double cur = getKnobNorm(i);
            const double next = std::clamp(cur + static_cast<double>(delta) * 0.04, 0.0, 1.0);
            setControllerParam(getKnobParamId(i), next);
            return true;
        }
    }
    return false;
}

// ============================================================================
// Low-Level Software 2D Primitives
// ============================================================================

void SurfPanelController::clear(uint32_t col) noexcept {
    std::fill(fb_.begin(), fb_.end(), col);
}

void SurfPanelController::putPixel(int x, int y, uint32_t col) noexcept {
    if (x < 0 || x >= kWidth || y < 0 || y >= kHeight) return;
    fb_[static_cast<size_t>(y) * kWidth + static_cast<size_t>(x)] = col;
}

void SurfPanelController::blendPixel(int x, int y, uint32_t col, uint8_t alpha) noexcept {
    if (x < 0 || x >= kWidth || y < 0 || y >= kHeight || alpha == 0) return;
    if (alpha == 255) { putPixel(x, y, col); return; }
    uint32_t& dst = fb_[static_cast<size_t>(y) * kWidth + static_cast<size_t>(x)];
    const int a = alpha;
    const int inv = 255 - a;
    // Fast divide-by-255: rounded (t + (t>>8) + 128) >> 8 == round(t/255)
    auto div255 = [](int t) noexcept { return (t + (t >> 8) + 128) >> 8; };
    const uint8_t r = static_cast<uint8_t>(div255(static_cast<int>((col >> 16) & 0xFF) * a + static_cast<int>((dst >> 16) & 0xFF) * inv));
    const uint8_t g = static_cast<uint8_t>(div255(static_cast<int>((col >> 8)  & 0xFF) * a + static_cast<int>((dst >> 8)  & 0xFF) * inv));
    const uint8_t b = static_cast<uint8_t>(div255(static_cast<int>(col & 0xFF) * a + static_cast<int>(dst & 0xFF) * inv));
    dst = rgba(r, g, b);
}

void SurfPanelController::fillRect(int x, int y, int w, int h, uint32_t col) noexcept {
    const int x0 = std::max(0, x);
    const int y0 = std::max(0, y);
    const int x1 = std::min(kWidth, x + w);
    const int y1 = std::min(kHeight, y + h);
    for (int py = y0; py < y1; ++py) {
        uint32_t* row = fb_.data() + static_cast<size_t>(py) * kWidth;
        std::fill(row + x0, row + x1, col);
    }
}

void SurfPanelController::drawHLine(int x, int y, int len, uint32_t col) noexcept {
    if (y < 0 || y >= kHeight || len <= 0) return;
    const int x0 = std::max(0, x);
    const int x1 = std::min(kWidth, x + len);
    uint32_t* row = fb_.data() + static_cast<size_t>(y) * kWidth;
    for (int px = x0; px < x1; ++px) row[px] = col;
}

void SurfPanelController::drawVLine(int x, int y, int len, uint32_t col) noexcept {
    if (x < 0 || x >= kWidth || len <= 0) return;
    const int y0 = std::max(0, y);
    const int y1 = std::min(kHeight, y + len);
    for (int py = y0; py < y1; ++py) {
        fb_[static_cast<size_t>(py) * kWidth + static_cast<size_t>(x)] = col;
    }
}

void SurfPanelController::drawRect(int x, int y, int w, int h, uint32_t col) noexcept {
    drawHLine(x, y, w, col);
    drawHLine(x, y + h - 1, w, col);
    drawVLine(x, y, h, col);
    drawVLine(x + w - 1, y, h, col);
}

void SurfPanelController::fillRoundedRect(int x, int y, int w, int h, int r, uint32_t col) noexcept {
    r = std::min(r, std::min(w / 2, h / 2));
    if (r <= 0) { fillRect(x, y, w, h, col); return; }
    fillRect(x + r, y, w - 2 * r, h, col);
    fillRect(x, y + r, r, h - 2 * r, col);
    fillRect(x + w - r, y + r, r, h - 2 * r, col);

    const float rf = static_cast<float>(r);
    const float outer2 = (rf + 0.5f) * (rf + 0.5f);
    const float inner2 = (rf - 0.5f) * (rf - 0.5f);
    for (int dy = 0; dy < r; ++dy) {
        for (int dx = 0; dx < r; ++dx) {
            const float fx = rf - static_cast<float>(dx) - 0.5f;
            const float fy = rf - static_cast<float>(dy) - 0.5f;
            const float d2 = fx * fx + fy * fy;
            if (d2 <= outer2) {
                const float dist = (d2 <= inner2) ? 0.0f : std::sqrt(d2);
                const uint8_t a = (d2 <= inner2) ? 255 : static_cast<uint8_t>((rf + 0.5f - dist) * 255.0f);
                blendPixel(x + dx, y + dy, col, a);
                blendPixel(x + w - 1 - dx, y + dy, col, a);
                blendPixel(x + dx, y + h - 1 - dy, col, a);
                blendPixel(x + w - 1 - dx, y + h - 1 - dy, col, a);
            }
        }
    }
}

void SurfPanelController::drawRoundedRect(int x, int y, int w, int h, int r, uint32_t col) noexcept {
    r = std::min(r, std::min(w / 2, h / 2));
    if (r <= 0) { drawRect(x, y, w, h, col); return; }
    drawHLine(x + r, y, w - 2 * r, col);
    drawHLine(x + r, y + h - 1, w - 2 * r, col);
    drawVLine(x, y + r, h - 2 * r, col);
    drawVLine(x + w - 1, y + r, h - 2 * r, col);
    const float rf = static_cast<float>(r);
    const float lo2 = (rf - 1.5f) * (rf - 1.5f);
    const float hi2 = (rf + 0.5f) * (rf + 0.5f);
    for (int dy = 0; dy < r; ++dy) {
        for (int dx = 0; dx < r; ++dx) {
            const float fx = rf - static_cast<float>(dx) - 0.5f;
            const float fy = rf - static_cast<float>(dy) - 0.5f;
            const float d2c = fx * fx + fy * fy;
            if ((rf > 1.5f && d2c < lo2) || d2c > hi2) continue; // outside AA band: no sqrt needed
            const float diff = std::fabs(std::sqrt(d2c) - (rf - 0.5f));
            if (diff < 1.0f) {
                const uint8_t a = static_cast<uint8_t>((1.0f - diff) * 255.0f);
                blendPixel(x + dx, y + dy, col, a);
                blendPixel(x + w - 1 - dx, y + dy, col, a);
                blendPixel(x + dx, y + h - 1 - dy, col, a);
                blendPixel(x + w - 1 - dx, y + h - 1 - dy, col, a);
            }
        }
    }
}

void SurfPanelController::fillCircle(float cx, float cy, float radius, uint32_t col) noexcept {
    const int x0 = std::max(0, static_cast<int>(std::floor(cx - radius - 1.0f)));
    const int y0 = std::max(0, static_cast<int>(std::floor(cy - radius - 1.0f)));
    const int x1 = std::min(kWidth - 1, static_cast<int>(std::ceil(cx + radius + 1.0f)));
    const int y1 = std::min(kHeight - 1, static_cast<int>(std::ceil(cy + radius + 1.0f)));
    const float outer2 = (radius + 0.6f) * (radius + 0.6f);
    const float inner2 = (radius - 0.6f) * (radius - 0.6f);
    for (int py = y0; py <= y1; ++py) {
        for (int px = x0; px <= x1; ++px) {
            const float dx = static_cast<float>(px) + 0.5f - cx;
            const float dy = static_cast<float>(py) + 0.5f - cy;
            const float d2 = dx * dx + dy * dy;
            if (d2 <= outer2) {
                const uint8_t a = (d2 <= inner2) ? 255
                                  : static_cast<uint8_t>(std::clamp((radius + 0.6f - std::sqrt(d2)) / 1.2f, 0.0f, 1.0f) * 255.0f);
                blendPixel(px, py, col, a);
            }
        }
    }
}

void SurfPanelController::drawLineAA(float x0, float y0, float x1, float y1, uint32_t col, float thickness) noexcept {
    const float dx = x1 - x0;
    const float dy = y1 - y0;
    const float lenSq = dx * dx + dy * dy;
    const float halfT = thickness * 0.5f;
    const int minX = std::max(0, static_cast<int>(std::floor(std::min(x0, x1) - halfT - 1.0f)));
    const int maxX = std::min(kWidth - 1, static_cast<int>(std::ceil(std::max(x0, x1) + halfT + 1.0f)));
    const int minY = std::max(0, static_cast<int>(std::floor(std::min(y0, y1) - halfT - 1.0f)));
    const int maxY = std::min(kHeight - 1, static_cast<int>(std::ceil(std::max(y0, y1) + halfT + 1.0f)));

    const float outer = halfT + 0.8f;
    const float outer2 = outer * outer;
    const float inner2 = (halfT - 0.4f) * (halfT - 0.4f);
    for (int py = minY; py <= maxY; ++py) {
        for (int px = minX; px <= maxX; ++px) {
            const float fx = static_cast<float>(px) + 0.5f - x0;
            const float fy = static_cast<float>(py) + 0.5f - y0;
            const float t = (lenSq > 1.0e-5f) ? std::clamp((fx * dx + fy * dy) / lenSq, 0.0f, 1.0f) : 0.0f;
            const float rx = fx - t * dx;
            const float ry = fy - t * dy;
            const float d2 = rx * rx + ry * ry;
            if (d2 <= outer2) {
                const uint8_t a = (d2 <= inner2) ? 255
                                  : static_cast<uint8_t>(std::clamp((outer - std::sqrt(d2)) / 1.2f, 0.0f, 1.0f) * 255.0f);
                blendPixel(px, py, col, a);
            }
        }
    }
}

void SurfPanelController::drawArc(float cx, float cy, float radius,
                                  float startDeg, float endDeg,
                                  uint32_t col, float thickness) noexcept {
    const int steps = std::max(12, static_cast<int>(std::fabs(endDeg - startDeg) * 0.5f));
    for (int i = 0; i < steps; ++i) {
        const float a0 = (startDeg + (endDeg - startDeg) * (static_cast<float>(i) / steps)) * (kPi / 180.0f);
        const float a1 = (startDeg + (endDeg - startDeg) * (static_cast<float>(i + 1) / steps)) * (kPi / 180.0f);
        drawLineAA(cx + std::cos(a0) * radius, cy + std::sin(a0) * radius,
                   cx + std::cos(a1) * radius, cy + std::sin(a1) * radius, col, thickness);
    }
}

void SurfPanelController::drawText(int x, int y, const char* text, uint32_t col, int scale) noexcept {
    if (!text || scale <= 0) return;
    int cx = x;
    const int advance = 6 * scale;
    for (const char* p = text; *p != '\0'; ++p) {
        const uint8_t* g = getGlyph5x7(*p);
        for (int row = 0; row < 7; ++row) {
            const uint8_t bits = g[row];
            for (int bit = 0; bit < 5; ++bit) {
                if ((bits & (1u << (4 - bit))) != 0) {
                    fillRect(cx + bit * scale, y + row * scale, scale, scale, col);
                }
            }
        }
        cx += advance;
    }
}

void SurfPanelController::drawTextCentered(const Rect& r, const char* text, uint32_t col, int scale) noexcept {
    if (!text) return;
    const int len = static_cast<int>(std::strlen(text));
    const int tw = (len > 0) ? (len * 6 * scale - scale) : 0;
    const int th = 7 * scale;
    drawText(r.x + (r.w - tw) / 2, r.y + (r.h - th) / 2, text, col, scale);
}

void SurfPanelController::drawKanjiOmote(int x, int y, int scale, uint32_t col) noexcept {
    for (int row = 0; row < 16; ++row) {
        const uint16_t bits = kKanjiOmote16x16[row];
        for (int colBit = 0; colBit < 16; ++colBit) {
            if ((bits & (1u << (15 - colBit))) != 0) {
                fillRect(x + colBit * scale, y + row * scale, scale, scale, col);
            }
        }
    }
}

// ============================================================================
// High-Level Hardware Panel Sections
// ============================================================================

void SurfPanelController::render() {
    renderFromTelemetry(telemetry_);
}

void SurfPanelController::renderFromTelemetry(const PanelTelemetry& tel) {
    telemetry_ = tel;

    // 1. Static chassis layer (gradient + chamfer + screws): built once, then
    //    restored with a single memcpy per frame instead of full redraw.
    if (!bgReady_) {
        for (int y = 0; y < kHeight; ++y) {
            const float t = static_cast<float>(y) / static_cast<float>(kHeight);
            const uint32_t rowCol = lerpColor(rgba(30, 34, 40), rgba(20, 23, 28), t);
            drawHLine(0, y, kWidth, rowCol);
        }
        // Outer chassis chamfer
        drawRect(0, 0, kWidth, kHeight, rgba(64, 70, 80));
        drawRect(1, 1, kWidth - 2, kHeight - 2, rgba(12, 14, 18));

        // Rack mounting screw holes in 4 corners for desktop/half-rack hardware feel
        const int screwPos[4][2] = { {10, 10}, {kWidth - 11, 10}, {10, kHeight - 11}, {kWidth - 11, kHeight - 11} };
        for (auto& sp : screwPos) {
            fillCircle(static_cast<float>(sp[0]), static_cast<float>(sp[1]), 4.2f, rgba(50, 56, 65));
            fillCircle(static_cast<float>(sp[0]), static_cast<float>(sp[1]), 2.6f, rgba(16, 18, 22));
        }
        bgCache_ = fb_;
        bgReady_ = true;
    } else {
        std::memcpy(fb_.data(), bgCache_.data(), fb_.size() * sizeof(uint32_t));
    }

    drawHeader(tel);
    drawMainLcd(tel);
    if (showChannels_) drawChannelMatrix(tel);
    drawBottomControls(tel);
}

void SurfPanelController::drawHeader(const PanelTelemetry& tel) noexcept {
    // Top brushed faceplate bar
    fillRect(16, 8, kWidth - 32, 56, rgba(36, 41, 49));
    drawRoundedRect(16, 8, kWidth - 32, 56, 4, rgba(72, 80, 92));

    // Emblem badge with "表" kanji + silkscreen title
    uint32_t accent = rgba(236, 198, 108); // GM warm gold
    if (tel.activeStandard == MidiStandard::GS) accent = rgba(255, 136, 40);  // GS orange
    if (tel.activeStandard == MidiStandard::XG) accent = rgba(96, 224, 112);  // XG green

    fillRoundedRect(26, 15, 42, 42, 6, rgba(18, 21, 26));
    drawRoundedRect(26, 15, 42, 42, 6, accent);
    drawKanjiOmote(31, 20, 2, accent);

    drawText(78, 17, "SURFACE", rgba(238, 242, 248), 2);
    drawText(172, 22, "SURFGM_R1", accent, 1);
    drawText(78, 39, "GM / GS / XG SOUND MODULE", rgba(152, 162, 176), 1);

    // Active Standard Mode LEDs (GM / GS / XG)
    drawText(264, 14, "ACTIVE STANDARD", rgba(140, 150, 164), 1);
    struct StdLed { MidiStandard std; const char* lbl; uint32_t onCol; };
    const StdLed leds[3] = {
        { MidiStandard::GM, "GM", rgba(240, 198, 84) },
        { MidiStandard::GS, "GS", rgba(255, 126, 36) },
        { MidiStandard::XG, "XG", rgba(88, 228, 106) }
    };
    for (int i = 0; i < 3; ++i) {
        const bool isOn = (tel.activeStandard == leds[i].std);
        const int bx = 264 + i * 62;
        fillRoundedRect(bx, 28, 56, 28, 4, isOn ? rgba(24, 28, 34) : rgba(22, 25, 30));
        drawRoundedRect(bx, 28, 56, 28, 4, isOn ? leds[i].onCol : rgba(62, 68, 78));
        fillCircle(static_cast<float>(bx + 12), 42.0f, 4.5f, isOn ? leds[i].onCol : rgba(48, 52, 58));
        drawText(bx + 23, 35, leds[i].lbl, isOn ? leds[i].onCol : rgba(105, 112, 122), 2);
    }

    // Mode Lock selector (AUTO / GM / GS / XG)
    drawText(464, 15, "MODE LOCK", rgba(140, 150, 164), 1);
    const ModeLock curLock = vst3::modeLockNormToEnum(tel.modeLockNorm);
    static constexpr const char* kLockLabels[4] = { "AUTO", "GM", "GS", "XG" };
    for (int i = 0; i < 4; ++i) {
        Rect r = modeLockRect(i);
        const bool sel = (static_cast<int>(curLock) == i);
        fillRoundedRect(r.x, r.y, r.w, r.h, 3, sel ? accent : rgba(24, 28, 34));
        drawRoundedRect(r.x, r.y, r.w, r.h, 3, sel ? accent : rgba(74, 82, 94));
        drawTextCentered(r, kLockLabels[i], sel ? rgba(18, 20, 24) : rgba(180, 190, 204), 1);
    }

    // Manual Reset buttons (GM ON / GS RST / XG ON)
    drawText(664, 15, "MANUAL RESET", rgba(140, 150, 164), 1);
    static constexpr const char* kRstLabels[3] = { "GM ON", "GS RST", "XG ON" };
    for (int i = 0; i < 3; ++i) {
        Rect r = resetButtonRect(i);
        fillRoundedRect(r.x, r.y, r.w, r.h, 3, rgba(46, 52, 62));
        drawRoundedRect(r.x, r.y, r.w, r.h, 3, rgba(96, 106, 120));
        drawTextCentered(r, kRstLabels[i], rgba(226, 232, 240), 1);
    }

    // Right status block: Polyphony + Master Output Meter
    char polyBuf[48]{};
    std::snprintf(polyBuf, sizeof(polyBuf), "POLY %02u/%02u", tel.activeVoices, tel.maxPolyphony);
    drawText(842, 15, polyBuf, rgba(210, 220, 234), 1);

    // Master L/R horizontal LED bar meters
    auto drawMasterBar = [&](int yPos, const char* tag, float level) {
        drawText(842, yPos, tag, rgba(146, 156, 170), 1);
        const int bx = 856;
        const int segs = 22;
        const int lit = static_cast<int>(std::clamp(level, 0.0f, 1.0f) * segs + 0.5f);
        for (int s = 0; s < segs; ++s) {
            uint32_t col = rgba(36, 40, 46);
            if (s < lit) {
                if (s < 14) col = rgba(76, 214, 106);
                else if (s < 19) col = rgba(242, 196, 62);
                else col = rgba(238, 76, 62);
            }
            fillRect(bx + s * 7, yPos, 5, 7, col);
        }
    };
    drawMasterBar(30, "L", std::max(smoothMasterL_, tel.master.peakL));
    drawMasterBar(42, "R", std::max(smoothMasterR_, tel.master.peakR));

    if (tel.master.gainReductionDb < -0.5f) {
        char grBuf[32]{};
        std::snprintf(grBuf, sizeof(grBuf), "GR %.1fdB", tel.master.gainReductionDb);
        drawText(842, 54, grBuf, rgba(255, 130, 68), 1);
    } else {
        drawText(842, 54, "LIM RDY", rgba(108, 192, 132), 1);
    }

    // Channel-indicator visibility toggle (top-right, LED lit = shown).
    // Hiding it also shrinks the panel height (see SurfPlugView resize).
    {
        const Rect r = channelToggleRect();
        fillRoundedRect(r.x, r.y, r.w, r.h, 3, rgba(46, 52, 62));
        drawRoundedRect(r.x, r.y, r.w, r.h, 3, showChannels_ ? accent : rgba(96, 106, 120));
        fillCircle(static_cast<float>(r.x + 11), static_cast<float>(r.y + 10), 4.5f,
                   showChannels_ ? accent : rgba(62, 68, 78));
        drawText(r.x + 21, r.y + 6, "CH VIEW", showChannels_ ? accent : rgba(150, 160, 174), 1);
    }
}

void SurfPanelController::drawMainLcd(const PanelTelemetry& tel) noexcept {
    // Recessed dark glass bezel
    fillRoundedRect(16, 72, kWidth - 32, 182, 8, rgba(12, 14, 17));
    drawRoundedRect(16, 72, kWidth - 32, 182, 8, rgba(78, 86, 98));

    // Backlight color palette by LcdBacklightTheme (GM Amber / GS Orange / XG Green)
    uint32_t bgTop, bgBot, inkOn, inkOff, frameInk, subBg;
    switch (tel.lcd.theme) {
        case LcdBacklightTheme::GS_Orange:
            bgTop    = rgba(246, 158, 52);
            bgBot    = rgba(226, 126, 28);
            inkOn    = rgba(42, 18, 4);
            inkOff   = rgba(206, 118, 30);
            frameInk = rgba(122, 58, 12);
            subBg    = rgba(214, 120, 26);
            break;
        case LcdBacklightTheme::XG_Green:
            bgTop    = rgba(154, 224, 108);
            bgBot    = rgba(124, 196, 82);
            inkOn    = rgba(18, 42, 14);
            inkOff   = rgba(114, 178, 76);
            frameInk = rgba(48, 96, 36);
            subBg    = rgba(116, 184, 76);
            break;
        case LcdBacklightTheme::GM_AmberNeutral:
        default:
            bgTop    = rgba(214, 206, 154);
            bgBot    = rgba(190, 182, 130);
            inkOn    = rgba(32, 30, 18);
            inkOff   = rgba(174, 166, 118);
            frameInk = rgba(94, 88, 58);
            subBg    = rgba(178, 170, 122);
            break;
    }

    // Backlit LCD glass surface (gradient for authentic side-lit hardware glow)
    const int lx = 24, ly = 80, lw = kWidth - 48, lh = 166;
    for (int row = 0; row < lh; ++row) {
        const float t = static_cast<float>(row) / static_cast<float>(lh);
        drawHLine(lx, ly + row, lw, lerpColor(bgTop, bgBot, t));
    }
    drawRect(lx, ly, lw, lh, frameInk);

    // ========================================================================
    // LCD Left Section: 16x16 Hardware Dot-Matrix Display (GS 64B / XG 48B)
    // ========================================================================
    const int matBoxX = lx + 12;
    const int matBoxY = ly + 10;
    fillRect(matBoxX, matBoxY, 154, 146, subBg);
    drawRect(matBoxX, matBoxY, 154, 146, frameInk);

    const int dotOriginX = matBoxX + 13;
    const int dotOriginY = matBoxY + 6;
    constexpr int cellStep = 8; // 6x6 lit dot + 2px LCD matrix gap = 128x128 px
    constexpr int dotSize  = 6;

    const bool showSysExBitmap = (tel.lcd.mode == LcdContentMode::Bitmap) || tel.lcd.bitmapHasLitDots;
    for (uint32_t gy = 0; gy < 16; ++gy) {
        for (uint32_t gx = 0; gx < 16; ++gx) {
            bool lit = false;
            if (showSysExBitmap) {
                lit = tel.lcd.getDot(gx, gy);
            } else {
                // Live 16-channel bar-graph inside the 16x16 matrix when no SysEx bitmap is active
                const float pk = std::max(smoothPeak_[gx], std::max(tel.channels[gx].peakL, tel.channels[gx].peakR));
                const int barH = static_cast<int>(std::clamp(pk * 1.4f, 0.0f, 1.0f) * 15.0f + 0.5f);
                const int rowFromBottom = 15 - static_cast<int>(gy);
                lit = (rowFromBottom == 0) || (rowFromBottom <= barH);
            }
            fillRect(dotOriginX + static_cast<int>(gx) * cellStep,
                     dotOriginY + static_cast<int>(gy) * cellStep,
                     dotSize, dotSize, lit ? inkOn : inkOff);
        }
    }

    char matCaption[32]{};
    if (tel.lcd.mode == LcdContentMode::Bitmap) {
        if (tel.lcd.activePage > 0) {
            std::snprintf(matCaption, sizeof(matCaption), "GS DOT16 PAGE %02u", tel.lcd.activePage);
        } else {
            std::snprintf(matCaption, sizeof(matCaption), "XG DOT16 BITMAP");
        }
    } else if (tel.lcd.mode == LcdContentMode::Text) {
        std::snprintf(matCaption, sizeof(matCaption), "LCD TEXT + METER");
    } else {
        std::snprintf(matCaption, sizeof(matCaption), "16CH LIVE MATRIX");
    }
    drawText(matBoxX + 14, matBoxY + 136, matCaption, inkOn, 1);

    // ========================================================================
    // LCD Center Section: 2x16 Dot-Matrix Character Display + Selected Part Info
    // ========================================================================
    const int cx = lx + 180;
    const int cy = ly + 10;
    const int cw = 486;

    // 2x16 Character LCD recessed frame
    fillRect(cx, cy, cw, 62, subBg);
    drawRect(cx, cy, cw, 62, frameInk);

    // Render each of the 2x16 character cells with authentic subtle cell grid
    for (int line = 0; line < 2; ++line) {
        for (int col = 0; col < 16; ++col) {
            const int cellX = cx + 10 + col * 29;
            const int cellY = cy + 6 + line * 27;
            // Subtle 5x7 ghost character background dots
            for (int r = 0; r < 7; ++r) {
                for (int b = 0; b < 5; ++b) {
                    fillRect(cellX + b * 4, cellY + r * 3, 3, 2, inkOff);
                }
            }
            const char ch = tel.lcd.text[static_cast<size_t>(line * 16 + col)];
            if (ch != '\0' && ch != ' ') {
                const uint8_t* glyph = getGlyph5x7(ch);
                for (int r = 0; r < 7; ++r) {
                    for (int b = 0; b < 5; ++b) {
                        if ((glyph[r] & (1u << (4 - b))) != 0) {
                            fillRect(cellX + b * 4, cellY + r * 3, 3, 2, inkOn);
                        }
                    }
                }
            }
        }
    }

    // Selected Part Detail Strip (below 2x16 text)
    const int sel = std::clamp(selectedChannel_, 0, 15);
    const ChannelState& sc = tel.channels[static_cast<size_t>(sel)];
    const std::string& pName = tel.presetNames[static_cast<size_t>(sel)];

    drawHLine(cx, cy + 72, cw, frameInk);
    char partHdr[96]{};
    std::snprintf(partHdr, sizeof(partHdr), "PART %02d [%s]  BANK %03u:%03u  PC %03u  %s",
                  sel + 1,
                  sc.isDrum ? "DRUM" : "NORM",
                  sc.bankMsb, sc.bankLsb, sc.program + 1,
                  pName.substr(0, 18).c_str());
    drawText(cx + 4, cy + 78, partHdr, inkOn, 1);

    char partCtrl[96]{};
    std::snprintf(partCtrl, sizeof(partCtrl), "VOL %03d  EXP %03d  PAN %+03d  REV %03d  CHO %03d  VAR %03d",
                  static_cast<int>(std::llround(sc.volume * 127.0f)),
                  static_cast<int>(std::llround(sc.expression * 127.0f)),
                  static_cast<int>(std::llround(sc.pan * 63.0f)),
                  static_cast<int>(std::llround(sc.reverbSend * 127.0f)),
                  static_cast<int>(std::llround(sc.chorusSend * 127.0f)),
                  static_cast<int>(std::llround(sc.variationSend * 127.0f)));
    drawText(cx + 4, cy + 94, partCtrl, inkOn, 1);

    char partSynth[96]{};
    std::string sfDisp = tel.sf2Name;
    if (!tel.sf2Path.empty()) {
        size_t sl = tel.sf2Path.find_last_of("/\\");
        sfDisp = (sl != std::string::npos) ? tel.sf2Path.substr(sl + 1) : tel.sf2Path;
    }
    std::snprintf(partSynth, sizeof(partSynth), "TVF CUT %+5.0fc  RES %+4.0fcB  BEND +/-%.0f  SF2:%s",
                  sc.tvfCutoffOffsetCents, sc.tvfResonanceOffsetCb, sc.pitchBendRange,
                  sfDisp.substr(0, 22).c_str());
    drawText(cx + 4, cy + 110, partSynth, inkOn, 1);

    // Bottom LCD status badges (SysEx / LCD BMP / RPN / NRPN counts)
    auto drawLcdBadge = [&](int bx, int by, const char* txt, bool active) {
        const int bw = static_cast<int>(std::strlen(txt)) * 6 + 10;
        fillRect(bx, by, bw, 15, active ? inkOn : subBg);
        drawRect(bx, by, bw, 15, frameInk);
        drawText(bx + 5, by + 4, txt, active ? bgTop : inkOn, 1);
    };
    char sysexBadge[32]{};
    std::snprintf(sysexBadge, sizeof(sysexBadge), "SYSEX:%llu", static_cast<unsigned long long>(tel.stats.sysexProcessed));
    drawLcdBadge(cx + 4,   cy + 128, midiStandardName(tel.activeStandard), true);
    drawLcdBadge(cx + 34,  cy + 128, sysexBadge, tel.stats.sysexProcessed > 0);
    drawLcdBadge(cx + 120, cy + 128, "LCD DOT", tel.lcd.mode == LcdContentMode::Bitmap);
    drawLcdBadge(cx + 184, cy + 128, "LCD TXT", tel.lcd.mode == LcdContentMode::Text);
    drawLcdBadge(cx + 248, cy + 128, "NRPN", tel.stats.nrpnChanges > 0);
    drawLcdBadge(cx + 294, cy + 128, tel.fxBypassNorm >= 0.5 ? "FX:BYP" : "FX:ON", tel.fxBypassNorm < 0.5);
    drawLcdBadge(cx + 354, cy + 128, sc.insertionEfx ? "INS:ON" : "INS:OFF", sc.insertionEfx);

    // ========================================================================
    // LCD Right Section: System Effects & Master Telemetry
    // ========================================================================
    const int rx = cx + cw + 14;
    const int ry = ly + 10;
    const int rw = (lx + lw - 12) - rx;
    fillRect(rx, ry, rw, 146, subBg);
    drawRect(rx, ry, rw, 146, frameInk);

    drawText(rx + 8, ry + 7, "SYSTEM FX & BUS", inkOn, 1);
    drawHLine(rx + 6, ry + 18, rw - 12, frameInk);

    auto drawLcdBar = [&](int xPos, int yPos, int width, float val01) {
        drawRect(xPos, yPos, width, 8, frameInk);
        const int fillW = static_cast<int>(std::clamp(val01, 0.0f, 1.0f) * static_cast<float>(width - 2));
        if (fillW > 0) fillRect(xPos + 1, yPos + 1, fillW, 6, inkOn);
    };

    char lineBuf[64]{};
    std::snprintf(lineBuf, sizeof(lineBuf), "REV: %s", reverbMacroName(tel.fx.reverbMacro));
    drawText(rx + 8, ry + 24, lineBuf, inkOn, 1);
    drawLcdBar(rx + 8, ry + 35, rw - 16, tel.fx.reverbLevel);

    std::snprintf(lineBuf, sizeof(lineBuf), "CHO: %s", chorusMacroName(tel.fx.chorusMacro));
    drawText(rx + 8, ry + 49, lineBuf, inkOn, 1);
    drawLcdBar(rx + 8, ry + 60, rw - 16, tel.fx.chorusLevel);

    if (tel.fx.variationIsInsertion && tel.fx.insertionPart >= 0) {
        std::snprintf(lineBuf, sizeof(lineBuf), "EFX: %s [INS %02d]",
                      variationTypeName(tel.fx.variationType), tel.fx.insertionPart + 1);
    } else {
        std::snprintf(lineBuf, sizeof(lineBuf), "VAR: %s [SYS]",
                      variationTypeName(tel.fx.variationType));
    }
    drawText(rx + 8, ry + 74, lineBuf, inkOn, 1);
    drawLcdBar(rx + 8, ry + 85, rw - 16, tel.fx.variationReturn);

    drawHLine(rx + 6, ry + 99, rw - 12, frameInk);
    const double gainDb = vst3::masterGainNormToDb(tel.masterGainNorm);
    const double loDb   = vst3::eqNormToDb(tel.eqLowNorm);
    const double hiDb   = vst3::eqNormToDb(tel.eqHighNorm);
    std::snprintf(lineBuf, sizeof(lineBuf), "GAIN %+.1fdB", gainDb);
    drawText(rx + 8, ry + 106, lineBuf, inkOn, 1);
    std::snprintf(lineBuf, sizeof(lineBuf), "EQ L%+.0f H%+.0f dB", loDb, hiDb);
    drawText(rx + 8, ry + 120, lineBuf, inkOn, 1);
    std::snprintf(lineBuf, sizeof(lineBuf), "LIM %s  %s",
                  tel.limiterEnableNorm >= 0.5 ? "ON " : "OFF",
                  tel.interpModeNorm >= 0.5 ? "CUBIC" : "LIN");
    drawText(rx + 8, ry + 134, lineBuf, inkOn, 1);
}

void SurfPanelController::drawChannelMatrix(const PanelTelemetry& tel) noexcept {
    // 16 vertical multi-timbral part monitor strips
    for (int ch = 0; ch < 16; ++ch) {
        const Rect s = channelStripRect(ch);
        const ChannelState& c = tel.channels[static_cast<size_t>(ch)];
        const bool isSel = (ch == selectedChannel_);

        fillRoundedRect(s.x, s.y, s.w, s.h, 4, isSel ? rgba(36, 42, 52) : rgba(24, 28, 34));
        drawRoundedRect(s.x, s.y, s.w, s.h, 4, isSel ? rgba(132, 168, 224) : rgba(54, 60, 70));

        // Top channel number header
        uint32_t hdrBg = rgba(40, 46, 56);
        if (c.isDrum) hdrBg = rgba(96, 46, 26);
        else if (isSel) hdrBg = rgba(52, 72, 102);
        fillRect(s.x + 2, s.y + 2, s.w - 4, 18, hdrBg);

        char chNum[16]{};
        std::snprintf(chNum, sizeof(chNum), "%02d", ch + 1);
        drawText(s.x + 6, s.y + 7, chNum, rgba(235, 240, 248), 1);

        if (c.isDrum) {
            drawText(s.x + 26, s.y + 7, "DRM", rgba(255, 168, 72), 1);
        } else if (c.insertionEfx) {
            drawText(s.x + 26, s.y + 7, "INS", rgba(116, 232, 168), 1);
        } else {
            char pcShort[8]{};
            std::snprintf(pcShort, sizeof(pcShort), "P%02u", static_cast<unsigned>((c.program + 1) % 100));
            drawText(s.x + 26, s.y + 7, pcShort, rgba(162, 174, 192), 1);
        }

        // Bank MSB:LSB mini readout
        char bkStr[16]{};
        std::snprintf(bkStr, sizeof(bkStr), "%03u:%02u", c.bankMsb, c.bankLsb % 100);
        drawText(s.x + 6, s.y + 24, bkStr, rgba(144, 156, 172), 1);

        // Segmented 14-LED stereo level meter (centered inside strip)
        const int meterX = s.x + 12;
        const int meterY = s.y + 38;
        const int numSegs = 14;
        const float pkL = std::max(c.peakL, smoothPeak_[static_cast<size_t>(ch)] * 0.9f);
        const float pkR = std::max(c.peakR, smoothPeak_[static_cast<size_t>(ch)] * 0.9f);
        const int litL = static_cast<int>(std::clamp(pkL * 1.4f, 0.0f, 1.0f) * numSegs + 0.5f);
        const int litR = static_cast<int>(std::clamp(pkR * 1.4f, 0.0f, 1.0f) * numSegs + 0.5f);
        const int holdSeg = static_cast<int>(std::clamp(peakHold_[static_cast<size_t>(ch)] * 1.4f, 0.0f, 1.0f) * (numSegs - 1));

        fillRect(meterX - 3, meterY - 2, 40, numSegs * 7 + 4, rgba(12, 14, 18));
        for (int seg = 0; seg < numSegs; ++seg) {
            const int fromBottom = numSegs - 1 - seg;
            uint32_t onCol = rgba(72, 212, 108);
            if (fromBottom >= 11) onCol = rgba(242, 78, 64);
            else if (fromBottom >= 8) onCol = rgba(242, 198, 66);
            if (c.mute) onCol = rgba(108, 112, 120);

            const bool onL = (fromBottom < litL) || (peakHold_[static_cast<size_t>(ch)] > 0.04f && fromBottom == holdSeg);
            const bool onR = (fromBottom < litR) || (peakHold_[static_cast<size_t>(ch)] > 0.04f && fromBottom == holdSeg);
            const int sy = meterY + seg * 7;
            fillRect(meterX,      sy, 15, 5, onL ? onCol : rgba(28, 32, 38));
            fillRect(meterX + 19, sy, 15, 5, onR ? onCol : rgba(28, 32, 38));
        }

        // Abbreviated preset name (8 chars max)
        std::string nm = tel.presetNames[static_cast<size_t>(ch)];
        if (nm.size() > 8) nm.resize(8);
        drawText(s.x + 5, s.y + 144, nm.c_str(), rgba(206, 216, 230), 1);

        // Mini Volume bar
        const int barX = s.x + 6;
        const int barW = s.w - 12;
        fillRect(barX, s.y + 158, barW, 6, rgba(14, 16, 20));
        fillRect(barX, s.y + 158, static_cast<int>(std::clamp(c.volume, 0.0f, 1.0f) * barW), 6, rgba(84, 178, 244));

        // Mini Pan indicator (-1..+1)
        fillRect(barX, s.y + 170, barW, 5, rgba(14, 16, 20));
        drawVLine(barX + barW / 2, s.y + 169, 7, rgba(72, 80, 92));
        const int panPx = barX + static_cast<int>((c.pan * 0.5f + 0.5f) * static_cast<float>(barW - 4));
        fillRect(panPx, s.y + 169, 4, 7, rgba(242, 198, 76));

        // Mini Reverb (purple/blue) & Chorus (teal) send bars
        fillRect(barX, s.y + 183, barW, 4, rgba(14, 16, 20));
        fillRect(barX, s.y + 183, static_cast<int>(std::clamp(c.reverbSend, 0.0f, 1.0f) * barW), 4, rgba(168, 126, 246));

        fillRect(barX, s.y + 191, barW, 4, rgba(14, 16, 20));
        fillRect(barX, s.y + 191, static_cast<int>(std::clamp(c.chorusSend, 0.0f, 1.0f) * barW), 4, rgba(72, 214, 206));

        // Mute / Solo buttons
        const Rect mr = channelMuteRect(ch);
        const Rect sr = channelSoloRect(ch);
        fillRoundedRect(mr.x, mr.y, mr.w, mr.h, 3, c.mute ? rgba(236, 152, 42) : rgba(36, 40, 48));
        drawRoundedRect(mr.x, mr.y, mr.w, mr.h, 3, c.mute ? rgba(255, 196, 98) : rgba(68, 76, 88));
        drawTextCentered(mr, "M", c.mute ? rgba(18, 16, 12) : rgba(160, 170, 184), 1);

        fillRoundedRect(sr.x, sr.y, sr.w, sr.h, 3, c.solo ? rgba(58, 204, 232) : rgba(36, 40, 48));
        drawRoundedRect(sr.x, sr.y, sr.w, sr.h, 3, c.solo ? rgba(132, 232, 250) : rgba(68, 76, 88));
        drawTextCentered(sr, "S", c.solo ? rgba(12, 20, 24) : rgba(160, 170, 184), 1);
    }
}

void SurfPanelController::drawKnob(int idx, const char* label, const char* valueStr,
                                   double normVal, uint32_t accent) noexcept {
    const Rect r = knobRect(idx);
    fillRoundedRect(r.x, r.y, r.w, r.h, 5, rgba(24, 28, 34));
    drawRoundedRect(r.x, r.y, r.w, r.h, 5, (draggingKnob_ == idx) ? accent : rgba(58, 66, 78));

    drawTextCentered({ r.x, r.y + 3, r.w, 12 }, label, rgba(166, 176, 190), 1);

    const float cx = static_cast<float>(r.x + r.w / 2);
    const float cy = static_cast<float>(r.y + 37);
    const float rad = 18.0f;

    // Background track arc (135 deg -> 405 deg = 270 deg sweep)
    drawArc(cx, cy, rad + 4.5f, 135.0f, 405.0f, rgba(50, 56, 66), 3.0f);
    const float valDeg = 135.0f + static_cast<float>(std::clamp(normVal, 0.0, 1.0)) * 270.0f;
    if (valDeg > 136.0f) {
        drawArc(cx, cy, rad + 4.5f, 135.0f, valDeg, accent, 3.0f);
    }

    // Tactile aluminum/matte cap
    fillCircle(cx, cy, rad, rgba(58, 64, 74));
    fillCircle(cx, cy, rad - 2.2f, rgba(34, 38, 46));

    // Bright high-contrast pointer line
    const float angRad = valDeg * (kPi / 180.0f);
    drawLineAA(cx + std::cos(angRad) * 4.0f, cy + std::sin(angRad) * 4.0f,
               cx + std::cos(angRad) * (rad - 2.5f), cy + std::sin(angRad) * (rad - 2.5f),
               rgba(246, 250, 255), 2.4f);

    drawTextCentered({ r.x, r.y + r.h - 13, r.w, 11 }, valueStr, rgba(220, 228, 240), 1);
}

void SurfPanelController::drawToggle(int idx, const char* label, const char* stateStr,
                                     bool active, uint32_t onCol) noexcept {
    const Rect r = toggleRect(idx);
    fillRoundedRect(r.x, r.y, r.w, r.h, 5, rgba(24, 28, 34));
    drawRoundedRect(r.x, r.y, r.w, r.h, 5, active ? onCol : rgba(60, 68, 80));
    drawTextCentered({ r.x, r.y + 6, r.w, 12 }, label, rgba(162, 172, 186), 1);

    // LED pill + state text
    fillCircle(static_cast<float>(r.x + 16), static_cast<float>(r.y + 34), 4.2f,
               active ? onCol : rgba(52, 58, 66));
    drawText(r.x + 26, r.y + 30, stateStr, active ? onCol : rgba(140, 148, 160), 1);
}

void SurfPanelController::drawBottomControls(const PanelTelemetry& tel) noexcept {
    const int yOff = bottomYOffset();
    fillRoundedRect(16, 524 + yOff, kWidth - 32, 88, 6, rgba(30, 35, 42));
    drawRoundedRect(16, 524 + yOff, kWidth - 32, 88, 6, rgba(64, 72, 84));

    uint32_t accent = rgba(236, 198, 108);
    if (tel.activeStandard == MidiStandard::GS) accent = rgba(255, 136, 40);
    if (tel.activeStandard == MidiStandard::XG) accent = rgba(96, 224, 112);

    char v0[32]{}, v1[32]{}, v2[32]{}, v3[32]{};
    std::snprintf(v0, sizeof(v0), "%+.1f dB", vst3::masterGainNormToDb(tel.masterGainNorm));
    std::snprintf(v1, sizeof(v1), "%+.1f dB", vst3::eqNormToDb(tel.eqLowNorm));
    std::snprintf(v2, sizeof(v2), "%+.1f dB", vst3::eqNormToDb(tel.eqHighNorm));
    std::snprintf(v3, sizeof(v3), "%u VOX", tel.maxPolyphony);

    drawKnob(0, "MASTER",  v0, tel.masterGainNorm, accent);
    drawKnob(1, "EQ LOW",  v1, tel.eqLowNorm,      rgba(96, 182, 248));
    drawKnob(2, "EQ HIGH", v2, tel.eqHighNorm,     rgba(96, 182, 248));
    drawKnob(3, "POLY",    v3, tel.maxPolyNorm,    rgba(198, 148, 248));

    drawToggle(0, "FX BYPASS",  tel.fxBypassNorm >= 0.5 ? "BYPASS" : "ACTIVE", tel.fxBypassNorm >= 0.5, rgba(248, 110, 82));
    drawToggle(1, "LIMITER",    tel.limiterEnableNorm >= 0.5 ? "ON" : "OFF",   tel.limiterEnableNorm >= 0.5, rgba(84, 220, 122));
    drawToggle(2, "INTERP",     tel.interpModeNorm >= 0.5 ? "CUBIC" : "LIN",   tel.interpModeNorm >= 0.5, rgba(86, 196, 248));
    drawToggle(3, "GS SUM",     tel.checksumPolicyNorm >= 0.5 ? "STRICT" : "PERM", tel.checksumPolicyNorm >= 0.5, rgba(244, 196, 74));

    // Bottom-right SoundFont badge
    const int rx = 922;
    drawText(rx, 540 + yOff, "SOUNDFONT", rgba(134, 144, 158), 1);
    std::string sfShort = tel.sf2Name;
    if (!tel.sf2Path.empty()) {
        size_t sl = tel.sf2Path.find_last_of("/\\");
        sfShort = (sl != std::string::npos) ? tel.sf2Path.substr(sl + 1) : tel.sf2Path;
    }
    if (sfShort.size() > 16) sfShort.resize(16);
    drawText(rx, 554 + yOff, sfShort.c_str(), accent, 1);
    drawText(rx, 572 + yOff, "DEFAULT: MSGEN", rgba(118, 128, 142), 1);
    drawText(rx, 588 + yOff, "SURFGM_R1 v1.0", rgba(164, 174, 188), 1);
}

bool SurfPanelController::savePng(const std::string& path) const {
    return writeArgbToPng(path, fb_.data(), kWidth, kHeight);
}

} // namespace surfgm::gui
