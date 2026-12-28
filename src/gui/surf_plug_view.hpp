// SURFGM_R1 ("表" / Surface) - Phase 5: Native Cross-Platform VST3 IPlugView (X11 / Win32)
// License: MIT
#pragma once

#include "../vst3/surf_vst3.hpp"
#include "surf_panel.hpp"

#include <atomic>
#include <thread>

namespace surfgm::gui {

class SurfPlugView final : public vst3::IPlugView {
public:
    SurfPlugView(vst3::ISurfInspector* inspector, vst3::IEditController* controller);
    ~SurfPlugView();

    // --- FUnknown ---
    vst3::tresult SURF_VST3_API queryInterface(const vst3::TUID _iid, void** obj) override;
    vst3::uint32  SURF_VST3_API addRef() override;
    vst3::uint32  SURF_VST3_API release() override;

    // --- IPlugView ---
    vst3::tresult SURF_VST3_API isPlatformTypeSupported(vst3::FIDString type) override;
    vst3::tresult SURF_VST3_API attached(void* parent, vst3::FIDString type) override;
    vst3::tresult SURF_VST3_API removed() override;
    vst3::tresult SURF_VST3_API onWheel(float distance) override;
    vst3::tresult SURF_VST3_API onKeyDown(vst3::char16 key, vst3::int16 keyCode, vst3::int16 modifiers) override;
    vst3::tresult SURF_VST3_API onKeyUp(vst3::char16 key, vst3::int16 keyCode, vst3::int16 modifiers) override;
    vst3::tresult SURF_VST3_API getSize(vst3::ViewRect* size) override;
    vst3::tresult SURF_VST3_API onSize(vst3::ViewRect* newSize) override;
    vst3::tresult SURF_VST3_API onFocus(vst3::TBool state) override;
    vst3::tresult SURF_VST3_API setFrame(vst3::IPlugFrame* frame) override;
    vst3::tresult SURF_VST3_API canResize() override;
    vst3::tresult SURF_VST3_API checkSizeConstraint(vst3::ViewRect* rect) override;

public:
#if defined(_WIN32)
    // Win32 window-procedure helpers (HWND passed as void* to keep
    // windows.h out of this header).
    SurfPanelController& panel() noexcept { return panel_; }
    void syncWindowHeight(void* hwnd);
#endif
private:
#if defined(_WIN32)
    void* hwnd_   = nullptr;
    void* parent_ = nullptr;
    int   winShownHeight_ = SurfPanelController::kHeight;
    void win32Paint() noexcept;
#elif defined(SURFGM_ENABLE_X11)
    void x11Loop();
    void* xDisplay_     = nullptr;
    unsigned long xWin_ = 0;
    std::atomic<bool> running_{false};
    std::thread uiThread_;
#endif

    std::atomic<uint32_t> refCount_{1};
    vst3::ISurfInspector* inspector_   = nullptr;
    vst3::IEditController* controller_ = nullptr;
    vst3::IPlugFrame* frame_           = nullptr;
    SurfPanelController panel_;
};

// Explicitly register the native IPlugView factory (also auto-registered at module load)
void registerNativePlugView() noexcept;

} // namespace surfgm::gui
