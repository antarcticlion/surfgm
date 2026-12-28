// SURFGM_R1 ("表" / Surface) - Phase 5: Software-Rendered Hardware Front Panel GUI
// Zero external GUI framework dependencies (1040x620 BGRA32 framebuffer + PNG export).
// License: MIT
#pragma once

#include "../vst3/surf_params.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace surfgm::gui {

struct Rect {
    int x = 0, y = 0, w = 0, h = 0;

    bool contains(int px, int py) const noexcept {
        return px >= x && px < (x + w) && py >= y && py < (y + h);
    }
};

// Complete UI snapshot polled safely from ISurfInspector + IEditController
struct PanelTelemetry {
    MidiStandard activeStandard = MidiStandard::GM;
    uint32_t activeVoices       = 0;
    uint32_t maxPolyphony       = 64;

    LcdSnapshot lcd{};
    SystemEffectState fx{};
    MasterMeters master{};
    ProtocolStats stats{};

    std::array<ChannelState, 16> channels{};
    std::array<std::string, 16> presetNames{};

    std::string sf2Name = "MuseScore_General.sf2";
    std::string sf2Path;

    // Core control normalized values
    double masterGainNorm     = 0.8;
    double modeLockNorm       = 0.0;
    double maxPolyNorm        = 0.2;
    double fxBypassNorm       = 0.0;
    double limiterEnableNorm  = 1.0;
    double eqLowNorm          = 0.5;
    double eqHighNorm         = 0.5;
    double interpModeNorm     = 1.0;
    double checksumPolicyNorm = 0.0;
};

class SurfPanelController {
public:
    static constexpr int kWidth  = 1040;
    static constexpr int kHeight = 620;
    // Height with the 16ch indicator section hidden (bottom controls shift up)
    static constexpr int kHeightCompact = 370;

    SurfPanelController(vst3::ISurfInspector* inspector = nullptr,
                        vst3::IEditController* controller = nullptr);

    void attach(vst3::ISurfInspector* inspector, vst3::IEditController* controller) noexcept;

    // Poll live state from VST3 interfaces and update smoothed peak meters
    void pollTelemetry();

    // Render panel into internal BGRA32 (little-endian 0xAARRGGBB) framebuffer
    void render();

    // Direct telemetry render (useful for deterministic screenshot tests)
    void renderFromTelemetry(const PanelTelemetry& tel);

    // Mouse interaction handlers (returns true if UI state/parameter changed)
    bool onMouseDown(int x, int y, int button = 1);
    bool onMouseMove(int x, int y);
    bool onMouseUp(int x, int y, int button = 1);
    bool onMouseWheel(int x, int y, float delta);

    // Access framebuffer (kWidth * kHeight * 4 bytes, BGRA8888 / 0xAARRGGBB uint32)
    const uint32_t* pixelsARGB() const noexcept { return fb_.data(); }
    int width() const noexcept { return kWidth; }
    int height() const noexcept { return showChannels_ ? kHeight : kHeightCompact; }

    // 16ch indicator section visibility (header toggle, top-right)
    bool showChannels() const noexcept { return showChannels_; }
    void setShowChannels(bool show) noexcept { showChannels_ = show; }
    Rect channelToggleRect() const noexcept;

    int selectedChannel() const noexcept { return selectedChannel_; }
    void setSelectedChannel(int ch) noexcept { selectedChannel_ = std::clamp(ch, 0, 15); }

    // Write current rendered framebuffer to a valid lossless PNG file (no libpng needed)
    bool savePng(const std::string& path) const;

    // Exposed layout geometry for automated hit-testing verification
    Rect modeLockRect(int idx) const noexcept;     // 0=Auto, 1=GM, 2=GS, 3=XG
    Rect resetButtonRect(int idx) const noexcept;  // 0=GM, 1=GS, 2=XG
    Rect channelStripRect(int ch) const noexcept;
    Rect channelMuteRect(int ch) const noexcept;
    Rect channelSoloRect(int ch) const noexcept;
    Rect knobRect(int idx) const noexcept;         // 0=Gain, 1=EqLow, 2=EqHigh, 3=Poly
    Rect toggleRect(int idx) const noexcept;       // 0=FxByp, 1=Limiter, 2=Interp, 3=ChkSum

private:
    void clear(uint32_t col) noexcept;
    void putPixel(int x, int y, uint32_t col) noexcept;
    void blendPixel(int x, int y, uint32_t col, uint8_t alpha) noexcept;
    void fillRect(int x, int y, int w, int h, uint32_t col) noexcept;
    void drawRect(int x, int y, int w, int h, uint32_t col) noexcept;
    void fillRoundedRect(int x, int y, int w, int h, int r, uint32_t col) noexcept;
    void drawRoundedRect(int x, int y, int w, int h, int r, uint32_t col) noexcept;
    void drawHLine(int x, int y, int len, uint32_t col) noexcept;
    void drawVLine(int x, int y, int len, uint32_t col) noexcept;
    void drawLineAA(float x0, float y0, float x1, float y1, uint32_t col, float thickness = 1.5f) noexcept;
    void fillCircle(float cx, float cy, float radius, uint32_t col) noexcept;
    void drawArc(float cx, float cy, float radius, float startDeg, float endDeg, uint32_t col, float thickness) noexcept;

    void drawText(int x, int y, const char* text, uint32_t col, int scale = 1) noexcept;
    void drawTextCentered(const Rect& r, const char* text, uint32_t col, int scale = 1) noexcept;
    void drawKanjiOmote(int x, int y, int scale, uint32_t col) noexcept;

    void drawHeader(const PanelTelemetry& tel) noexcept;
    void drawMainLcd(const PanelTelemetry& tel) noexcept;
    void drawChannelMatrix(const PanelTelemetry& tel) noexcept;
    void drawBottomControls(const PanelTelemetry& tel) noexcept;
    void drawKnob(int idx, const char* label, const char* valueStr, double normVal, uint32_t accent) noexcept;
    void drawToggle(int idx, const char* label, const char* stateStr, bool active, uint32_t onCol) noexcept;

    void setControllerParam(vst3::ParamID id, double normVal);
    double getKnobNorm(int idx) const noexcept;
    vst3::ParamID getKnobParamId(int idx) const noexcept;

    vst3::ISurfInspector* inspector_   = nullptr;
    vst3::IEditController* controller_ = nullptr;

    PanelTelemetry telemetry_{};
    std::array<float, 16> smoothPeak_{};
    std::array<float, 16> peakHold_{};
    float smoothMasterL_ = 0.0f;
    float smoothMasterR_ = 0.0f;
    uint64_t lastResetTotal_ = 0;

    bool showChannels_ = false; // default: CH VIEW collapsed (compact panel)
    int bottomYOffset() const noexcept { return showChannels_ ? 0 : -(kHeight - kHeightCompact); }

    int selectedChannel_ = 0;
    int draggingKnob_    = -1;
    int dragStartY_      = 0;
    double dragStartVal_ = 0.0;

    std::vector<uint32_t> fb_;
    std::vector<uint32_t> bgCache_; // static chassis layer, built once
    bool bgReady_ = false;
};

// Standalone PNG writer (BGRA/0xAARRGGBB buffer -> standard 24-bit RGB PNG via zlib or raw deflate)
bool writeArgbToPng(const std::string& path, const uint32_t* argb, int width, int height);

} // namespace surfgm::gui
