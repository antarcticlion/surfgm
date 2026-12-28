// SURFGM_R1 ("表" / Surface) - Phase 5: Native Cross-Platform VST3 IPlugView (X11 / Win32)
// License: MIT
#include "surf_plug_view.hpp"

#include <chrono>
#include <cstring>

#if defined(_WIN32)
    #define WIN32_LEAN_AND_MEAN
    #include <windows.h>
    #include <windowsx.h>
#elif defined(SURFGM_ENABLE_X11)
    #include <X11/Xlib.h>
    #include <X11/Xutil.h>
    #include <X11/extensions/XShm.h>
    #include <sys/ipc.h>
    #include <sys/shm.h>
#endif

namespace surfgm::gui {
namespace {

vst3::IPlugView* createSurfPlugView(vst3::ISurfInspector* inspector,
                                    vst3::IEditController* controller) {
    return new SurfPlugView(inspector, controller);
}

struct AutoViewRegistrar {
    AutoViewRegistrar() noexcept {
        vst3::registerSurfViewFactory(&createSurfPlugView);
    }
};
static AutoViewRegistrar gAutoRegistrar{};

#if defined(_WIN32)
constexpr const wchar_t* kSurfWinClass = L"SURFGM_R1_PanelClass";
constexpr UINT_PTR kTimerId = 101;

LRESULT CALLBACK surfWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* self = reinterpret_cast<SurfPlugView*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!self) return DefWindowProcW(hwnd, msg, wParam, lParam);
    auto& panel = self->panel();

    switch (msg) {
        case WM_TIMER:
            if (wParam == kTimerId) {
                panel.pollTelemetry();
                panel.render();
                self->syncWindowHeight(hwnd);
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            break;
        case WM_LBUTTONDOWN:
            SetCapture(hwnd);
            if (panel.onMouseDown(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam), 1)) {
                panel.render();
                self->syncWindowHeight(hwnd);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        case WM_MOUSEMOVE:
            if (panel.onMouseMove(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam))) {
                panel.render();
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        case WM_LBUTTONUP:
            ReleaseCapture();
            if (panel.onMouseUp(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam), 1)) {
                panel.render();
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        case WM_MOUSEWHEEL: {
            POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            ScreenToClient(hwnd, &pt);
            float delta = static_cast<float>(GET_WHEEL_DELTA_WPARAM(wParam)) / 120.0f;
            if (panel.onMouseWheel(pt.x, pt.y, delta)) {
                panel.render();
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC hdc = BeginPaint(hwnd, &ps);
            BITMAPINFO bmi{};
            bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
            bmi.bmiHeader.biWidth       = panel.width();
            bmi.bmiHeader.biHeight      = -panel.height(); // top-down DIB
            bmi.bmiHeader.biPlanes      = 1;
            bmi.bmiHeader.biBitCount    = 32;
            bmi.bmiHeader.biCompression = BI_RGB;
            StretchDIBits(hdc, 0, 0, panel.width(), panel.height(),
                          0, 0, panel.width(), panel.height(),
                          panel.pixelsARGB(), &bmi, DIB_RGB_COLORS, SRCCOPY);
            EndPaint(hwnd, &ps);
            return 0;
        }
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}
#endif

} // namespace

void registerNativePlugView() noexcept {
    vst3::registerSurfViewFactory(&createSurfPlugView);
}

SurfPlugView::SurfPlugView(vst3::ISurfInspector* inspector, vst3::IEditController* controller)
    : inspector_(inspector), controller_(controller), panel_(inspector, controller) {
    if (inspector_)  inspector_->addRef();
    if (controller_) controller_->addRef();
}

SurfPlugView::~SurfPlugView() {
    removed();
    if (frame_)      { frame_->release();      frame_ = nullptr; }
    if (controller_) { controller_->release(); controller_ = nullptr; }
    if (inspector_)  { inspector_->release();  inspector_ = nullptr; }
}

vst3::tresult SURF_VST3_API SurfPlugView::queryInterface(const vst3::TUID _iid, void** obj) {
    if (!obj) return vst3::kInvalidArgument;
    *obj = nullptr;
    if (vst3::uidEqual(_iid, vst3::FUnknown::iid) || vst3::uidEqual(_iid, vst3::IPlugView::iid)) {
        *obj = static_cast<vst3::IPlugView*>(this);
        addRef();
        return vst3::kResultOk;
    }
    return vst3::kNoInterface;
}

vst3::uint32 SURF_VST3_API SurfPlugView::addRef() {
    return refCount_.fetch_add(1, std::memory_order_relaxed) + 1;
}

vst3::uint32 SURF_VST3_API SurfPlugView::release() {
    const uint32_t prev = refCount_.fetch_sub(1, std::memory_order_acq_rel);
    if (prev == 1) {
        delete this;
        return 0;
    }
    return prev - 1;
}

vst3::tresult SURF_VST3_API SurfPlugView::isPlatformTypeSupported(vst3::FIDString type) {
    if (!type) return vst3::kInvalidArgument;
#if defined(_WIN32)
    return (std::strcmp(type, vst3::kPlatformTypeHWND) == 0) ? vst3::kResultTrue : vst3::kResultFalse;
#elif defined(SURFGM_ENABLE_X11)
    return (std::strcmp(type, vst3::kPlatformTypeX11EmbedWindowID) == 0) ? vst3::kResultTrue : vst3::kResultFalse;
#else
    return vst3::kResultFalse;
#endif
}

#if defined(_WIN32)
void SurfPlugView::syncWindowHeight(void* hwndPtr) {
    const int cur = panel_.height();
    if (cur == winShownHeight_) return;
    winShownHeight_ = cur;
    // Mirror the X11 path: resize our child HWND and ask the host to
    // resize its container, otherwise the host keeps the old full
    // height and leftover pixels remain below the shrunk panel.
    SetWindowPos(static_cast<HWND>(hwndPtr), nullptr, 0, 0,
                 SurfPanelController::kWidth, cur,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    if (frame_) {
        vst3::ViewRect vr{0, 0, SurfPanelController::kWidth, cur};
        frame_->resizeView(this, &vr);
    }
}
#endif

#if defined(SURFGM_ENABLE_X11)
void SurfPlugView::x11Loop() {
    Display* dpy = static_cast<Display*>(xDisplay_);
    Window win   = static_cast<Window>(xWin_);
    if (!dpy || !win) return;

    const int screen = DefaultScreen(dpy);
    Visual* visual   = DefaultVisual(dpy, screen);
    const int depth  = DefaultDepth(dpy, screen);
    GC gc            = XCreateGC(dpy, win, 0, nullptr);

    // Local XImage pixel buffer (owned and freed safely before XCloseDisplay)
    const size_t frameBytes = static_cast<size_t>(SurfPanelController::kWidth * SurfPanelController::kHeight) * sizeof(uint32_t);
    std::vector<uint32_t> xbuf(static_cast<size_t>(SurfPanelController::kWidth * SurfPanelController::kHeight), 0);
    XImage* img = XCreateImage(dpy, visual, static_cast<unsigned int>(depth), ZPixmap, 0,
                               reinterpret_cast<char*>(xbuf.data()),
                               static_cast<unsigned int>(SurfPanelController::kWidth),
                               static_cast<unsigned int>(SurfPanelController::kHeight),
                               32, 0);

    // MIT-SHM direct transfer when available: avoids copying 2.6 MB/frame
    // through the X socket (very costly over XWayland/WSLg).
    XImage* shmImg = nullptr;
    XShmSegmentInfo shmInfo{};
    bool useShm = false;
    if (XShmQueryExtension(dpy)) {
        shmInfo.shmid = shmget(IPC_PRIVATE, static_cast<int>(frameBytes), IPC_CREAT | 0600);
        if (shmInfo.shmid >= 0) {
            shmInfo.shmaddr = static_cast<char*>(shmat(shmInfo.shmid, nullptr, 0));
            if (shmInfo.shmaddr != reinterpret_cast<char*>(-1)) {
                shmInfo.readOnly = False;
                shmImg = XShmCreateImage(dpy, visual, static_cast<unsigned int>(depth), ZPixmap, nullptr, &shmInfo,
                                         static_cast<unsigned int>(SurfPanelController::kWidth),
                                         static_cast<unsigned int>(SurfPanelController::kHeight));
                if (shmImg && XShmAttach(dpy, &shmInfo) == 0) {
                    useShm = true;
                } else {
                    if (shmImg) { XDestroyImage(shmImg); shmImg = nullptr; }
                    shmdt(shmInfo.shmaddr);
                    shmInfo.shmaddr = nullptr;
                }
            }
            if (useShm) shmctl(shmInfo.shmid, IPC_RMID, nullptr); // detach frees; segment persists until then
        }
    }

    std::vector<uint32_t> prevBuf(xbuf.size(), 0);
    bool havePrev = false;
    int shownHeight = SurfPanelController::kHeight;
    auto blit = [&]() {
        panel_.pollTelemetry();
        panel_.render();
        const int curHeight = panel_.height();
        if (curHeight != shownHeight) {
            // CH VIEW toggle changed the panel height: resize our X window
            // and ask the host to resize its container to match.
            shownHeight = curHeight;
            XResizeWindow(dpy, win, static_cast<unsigned int>(SurfPanelController::kWidth),
                          static_cast<unsigned int>(curHeight));
            if (frame_) {
                vst3::ViewRect vr{0, 0, SurfPanelController::kWidth, curHeight};
                frame_->resizeView(this, &vr);
            }
        }
        std::memcpy(xbuf.data(), panel_.pixelsARGB(), xbuf.size() * sizeof(uint32_t));
        if (havePrev && std::memcmp(xbuf.data(), prevBuf.data(), xbuf.size() * sizeof(uint32_t)) == 0) {
            return; // frame unchanged: skip the 2.6MB XPutImage upload
        }
        prevBuf = xbuf;
        havePrev = true;
        const size_t uploadBytes = frameBytes * static_cast<size_t>(curHeight) / static_cast<size_t>(SurfPanelController::kHeight);
        if (useShm && shmImg) {
            std::memcpy(shmInfo.shmaddr, xbuf.data(), uploadBytes);
            XShmPutImage(dpy, win, gc, shmImg, 0, 0, 0, 0,
                         static_cast<unsigned int>(SurfPanelController::kWidth),
                         static_cast<unsigned int>(curHeight), False);
            XFlush(dpy);
        } else if (img) {
            XPutImage(dpy, win, gc, img, 0, 0, 0, 0,
                      static_cast<unsigned int>(SurfPanelController::kWidth),
                      static_cast<unsigned int>(curHeight));
            XFlush(dpy);
        }
    };

    blit();

    while (running_.load(std::memory_order_acquire)) {
        bool dirty = false;
        while (XPending(dpy) > 0) {
            XEvent ev{};
            XNextEvent(dpy, &ev);
            switch (ev.type) {
                case Expose:
                    dirty = true;
                    break;
                case ButtonPress:
                    if (ev.xbutton.button == 4) {
                        dirty |= panel_.onMouseWheel(ev.xbutton.x, ev.xbutton.y, +1.0f);
                    } else if (ev.xbutton.button == 5) {
                        dirty |= panel_.onMouseWheel(ev.xbutton.x, ev.xbutton.y, -1.0f);
                    } else {
                        dirty |= panel_.onMouseDown(ev.xbutton.x, ev.xbutton.y, static_cast<int>(ev.xbutton.button));
                    }
                    break;
                case MotionNotify:
                    dirty |= panel_.onMouseMove(ev.xmotion.x, ev.xmotion.y);
                    break;
                case ButtonRelease:
                    dirty |= panel_.onMouseUp(ev.xbutton.x, ev.xbutton.y, static_cast<int>(ev.xbutton.button));
                    break;
                default:
                    break;
            }
        }
        (void)dirty;
        blit();
        std::this_thread::sleep_for(std::chrono::milliseconds(100)); // ~10 FPS UI refresh (panel meters do not need 30 FPS; keeps CPU clear of the audio thread)
    }

    if (useShm && shmImg) {
        XShmDetach(dpy, &shmInfo);
        XDestroyImage(shmImg);
        shmdt(shmInfo.shmaddr);
    }
    if (img) {
        img->data = nullptr; // xbuf owns memory, prevent XDestroyImage from calling free()
        XDestroyImage(img);
    }
    XFreeGC(dpy, gc);
}
#endif

vst3::tresult SURF_VST3_API SurfPlugView::attached(void* parent, vst3::FIDString type) {
    if (!parent || isPlatformTypeSupported(type) != vst3::kResultTrue) {
        return vst3::kResultFalse;
    }

#if defined(_WIN32)
    parent_ = parent;
    HINSTANCE hInst = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.lpfnWndProc   = surfWndProc;
    wc.hInstance     = hInst;
    wc.lpszClassName = kSurfWinClass;
    wc.hCursor       = LoadCursor(nullptr, IDC_ARROW);
    RegisterClassW(&wc);

    HWND child = CreateWindowExW(0, kSurfWinClass, L"Surface (SURFGM_R1)",
                                 WS_CHILD | WS_VISIBLE,
                                 0, 0, SurfPanelController::kWidth, panel_.height(),
                                 static_cast<HWND>(parent), nullptr, hInst, nullptr);
    if (!child) return vst3::kInternalError;
    hwnd_ = child;
    SetWindowLongPtrW(child, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    winShownHeight_ = panel_.height();
    panel_.pollTelemetry();
    panel_.render();
    SetTimer(child, kTimerId, 100, nullptr); // ~10 FPS, same rationale as X11 loop
    return vst3::kResultOk;
#elif defined(SURFGM_ENABLE_X11)
    if (running_.load(std::memory_order_acquire)) return vst3::kResultOk;

    Display* dpy = XOpenDisplay(nullptr);
    if (!dpy) return vst3::kInternalError;

    const Window parentWin = static_cast<Window>(reinterpret_cast<uintptr_t>(parent));
    const int screen = DefaultScreen(dpy);
    Window child = XCreateSimpleWindow(
        dpy, parentWin, 0, 0,
        static_cast<unsigned int>(SurfPanelController::kWidth),
        static_cast<unsigned int>(SurfPanelController::kHeight),
        0, BlackPixel(dpy, screen), BlackPixel(dpy, screen));
    if (!child) {
        XCloseDisplay(dpy);
        return vst3::kInternalError;
    }

    XSelectInput(dpy, child, ExposureMask | ButtonPressMask | ButtonReleaseMask | PointerMotionMask);
    XMapWindow(dpy, child);
    XFlush(dpy);

    xDisplay_ = dpy;
    xWin_     = static_cast<unsigned long>(child);
    running_.store(true, std::memory_order_release);
    uiThread_ = std::thread(&SurfPlugView::x11Loop, this);
    return vst3::kResultOk;
#else
    return vst3::kNotImplemented;
#endif
}

vst3::tresult SURF_VST3_API SurfPlugView::removed() {
#if defined(_WIN32)
    if (hwnd_) {
        HWND child = static_cast<HWND>(hwnd_);
        KillTimer(child, kTimerId);
        DestroyWindow(child);
        hwnd_ = nullptr;
    }
    return vst3::kResultOk;
#elif defined(SURFGM_ENABLE_X11)
    if (running_.exchange(false, std::memory_order_acq_rel)) {
        if (uiThread_.joinable()) uiThread_.join();
    }
    if (xDisplay_) {
        Display* dpy = static_cast<Display*>(xDisplay_);
        if (xWin_) {
            XDestroyWindow(dpy, static_cast<Window>(xWin_));
            xWin_ = 0;
        }
        XCloseDisplay(dpy);
        xDisplay_ = nullptr;
    }
    return vst3::kResultOk;
#else
    return vst3::kResultOk;
#endif
}

vst3::tresult SURF_VST3_API SurfPlugView::onWheel(float distance) {
    (void)distance;
    return vst3::kResultFalse;
}

vst3::tresult SURF_VST3_API SurfPlugView::onKeyDown(vst3::char16, vst3::int16, vst3::int16) {
    return vst3::kResultFalse;
}

vst3::tresult SURF_VST3_API SurfPlugView::onKeyUp(vst3::char16, vst3::int16, vst3::int16) {
    return vst3::kResultFalse;
}

vst3::tresult SURF_VST3_API SurfPlugView::getSize(vst3::ViewRect* size) {
    if (!size) return vst3::kInvalidArgument;
    size->left   = 0;
    size->top    = 0;
    size->right  = SurfPanelController::kWidth;
    size->bottom = panel_.height();
    return vst3::kResultOk;
}

vst3::tresult SURF_VST3_API SurfPlugView::onSize(vst3::ViewRect* /*newSize*/) {
    return vst3::kResultOk;
}

vst3::tresult SURF_VST3_API SurfPlugView::onFocus(vst3::TBool /*state*/) {
    return vst3::kResultOk;
}

vst3::tresult SURF_VST3_API SurfPlugView::setFrame(vst3::IPlugFrame* frame) {
    if (frame_) frame_->release();
    frame_ = frame;
    if (frame_) frame_->addRef();
    return vst3::kResultOk;
}

vst3::tresult SURF_VST3_API SurfPlugView::canResize() {
    return vst3::kResultFalse;
}

vst3::tresult SURF_VST3_API SurfPlugView::checkSizeConstraint(vst3::ViewRect* rect) {
    return getSize(rect);
}

} // namespace surfgm::gui
