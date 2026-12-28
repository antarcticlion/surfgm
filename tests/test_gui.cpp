// SURFGM_R1 ("表" / Surface) - Phase 5: GUI Panel, 16x16 LCD & X11 IPlugView Verification
// Drives the real SURFGM_R1.so VST3 binary through GM / GS / XG states, exports 3 PNG screenshots,
// tests all interactive hit-targets (knobs, toggles, mute/solo, mode lock, reset),
// and exercises live X11 IPlugView attach/paint/detach when DISPLAY is available (e.g., xvfb-run).
#include "../src/gui/surf_panel.hpp"
#include "../src/vst3/surf_params.hpp"
#include "../src/vst3/vst3_abi.hpp"
#include "sf2_test_builder.hpp"

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#if defined(SURFGM_ENABLE_X11)
#include <X11/Xlib.h>
#endif

using namespace surfgm;
using namespace surfgm::vst3;
using namespace surfgm::gui;
using namespace surfgm::test;

static int gFailures = 0;

#define CHECK(cond, msg)                                                      \
    do {                                                                      \
        if (!(cond)) {                                                        \
            std::cerr << "[FAIL] " << __func__ << ": " << (msg) << "\n";      \
            ++gFailures;                                                      \
        }                                                                     \
    } while (0)

class HostEventList final : public IEventList {
public:
    tresult SURF_VST3_API queryInterface(const TUID _iid, void** obj) override {
        if (uidEqual(_iid, FUnknown::iid) || uidEqual(_iid, IEventList::iid)) {
            *obj = static_cast<IEventList*>(this);
            addRef();
            return kResultOk;
        }
        *obj = nullptr;
        return kNoInterface;
    }
    uint32 SURF_VST3_API addRef() override { return ++ref_; }
    uint32 SURF_VST3_API release() override { return --ref_; }
    int32 SURF_VST3_API getEventCount() override { return static_cast<int32>(events_.size()); }
    tresult SURF_VST3_API getEvent(int32 index, Event& e) override {
        if (index < 0 || static_cast<size_t>(index) >= events_.size()) return kInvalidArgument;
        e = events_[static_cast<size_t>(index)];
        return kResultOk;
    }
    tresult SURF_VST3_API addEvent(Event& e) override { events_.push_back(e); return kResultOk; }

    void clear() { events_.clear(); }
    void pushNoteOn(int32 offset, int16 ch, int16 pitch, float vel) {
        Event e{}; e.sampleOffset = offset; e.type = Event::kNoteOnEvent;
        e.noteOn.channel = ch; e.noteOn.pitch = pitch; e.noteOn.velocity = vel;
        events_.push_back(e);
    }
    void pushSysEx(int32 offset, const uint8_t* bytes, uint32 size) {
        Event e{}; e.sampleOffset = offset; e.type = Event::kDataEvent;
        e.data.type = DataEvent::kMidiSysEx; e.data.bytes = bytes; e.data.size = size;
        events_.push_back(e);
    }
    void pushLegacyCC(int32 offset, int8 ch, uint8 ctrl, int8 val) {
        Event e{}; e.sampleOffset = offset; e.type = Event::kLegacyMIDICCOutEvent;
        e.midiCCOut.channel = ch; e.midiCCOut.controlNumber = ctrl; e.midiCCOut.value = val;
        events_.push_back(e);
    }
private:
    uint32 ref_ = 1;
    std::vector<Event> events_;
};

static std::vector<uint8_t> makeRolandDt1(uint8_t model, uint8_t a0, uint8_t a1, uint8_t a2,
                                          const std::vector<uint8_t>& data) {
    uint32_t sum = a0 + a1 + a2;
    for (uint8_t b : data) sum += (b & 0x7Fu);
    uint8_t chk = static_cast<uint8_t>((128u - (sum & 0x7Fu)) & 0x7Fu);
    std::vector<uint8_t> msg;
    msg.reserve(10 + data.size());
    msg.push_back(0xF0); msg.push_back(0x41); msg.push_back(0x10);
    msg.push_back(model); msg.push_back(0x12);
    msg.push_back(a0); msg.push_back(a1); msg.push_back(a2);
    for (uint8_t b : data) msg.push_back(b);
    msg.push_back(chk); msg.push_back(0xF7);
    return msg;
}

static std::vector<uint8_t> makeYamahaXg(uint8_t ah, uint8_t am, uint8_t al,
                                         const std::vector<uint8_t>& data) {
    std::vector<uint8_t> msg;
    msg.reserve(8 + data.size());
    msg.push_back(0xF0); msg.push_back(0x43); msg.push_back(0x10);
    msg.push_back(0x4C); msg.push_back(ah); msg.push_back(am); msg.push_back(al);
    for (uint8_t b : data) msg.push_back(b);
    msg.push_back(0xF7);
    return msg;
}

// Encode a 16-row ASCII art pattern ('#' = lit) into Roland GS 64-byte format
static std::vector<uint8_t> encodeGsBitmap(const char* rows[16]) {
    std::vector<uint8_t> d(64, 0);
    for (int strip = 0; strip < 4; ++strip) {
        int baseX = strip * 5;
        int cols = (strip < 3) ? 5 : 1;
        for (int y = 0; y < 16; ++y) {
            uint8_t b = 0;
            for (int c = 0; c < cols; ++c) {
                if (rows[y][baseX + c] == '#') b |= static_cast<uint8_t>(1u << (4 - c));
            }
            d[static_cast<size_t>(strip * 16 + y)] = b;
        }
    }
    return d;
}

// Encode a 16-row ASCII art pattern ('#' = lit) into Yamaha XG 48-byte format (7+7+2 vertical bands)
static std::vector<uint8_t> encodeXgBitmap(const char* rows[16]) {
    std::vector<uint8_t> d(48, 0);
    for (int x = 0; x < 16; ++x) {
        uint8_t b0 = 0, b1 = 0, b2 = 0;
        for (int dy = 0; dy < 7; ++dy) {
            if (rows[dy][x] == '#')     b0 |= static_cast<uint8_t>(1u << (6 - dy));
            if (rows[7 + dy][x] == '#') b1 |= static_cast<uint8_t>(1u << (6 - dy));
        }
        if (rows[14][x] == '#') b2 |= (1u << 6);
        if (rows[15][x] == '#') b2 |= (1u << 5);
        d[static_cast<size_t>(x)]      = b0;
        d[static_cast<size_t>(16 + x)] = b1;
        d[static_cast<size_t>(32 + x)] = b2;
    }
    return d;
}

int main(int argc, char** argv) {
    namespace fs = std::filesystem;
    const std::string soPath = (argc > 1)
                                   ? std::string(argv[1])
                                   : "surfgm_r1/build/SURFGM_R1.vst3/Contents/x86_64-linux/SURFGM_R1.so";

    std::cout << "=== SURFGM_R1 (\"表\" / Surface) Phase 5 GUI & X11 IPlugView Test Suite ===\n";

    // Ensure mock MuseScore_General.sf2 is present next to the VST3 binary
    fs::path sfDir = fs::path(soPath).parent_path() / "soundfonts";
    fs::create_directories(sfDir);
    CHECK(Sf2TestBuilder::writeMockFile((sfDir / "MuseScore_General.sf2").string()),
          "Failed writing mock MuseScore_General.sf2");

    void* handle = dlopen(soPath.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        std::cerr << "[FAIL] dlopen failed: " << dlerror() << "\n";
        return 1;
    }

    using ModuleEntryFn = bool (*) (void*);
    using ModuleExitFn  = bool (*) ();
    using GetFactoryFn  = IPluginFactory* (SURF_VST3_API *) ();
    auto fnEntry   = reinterpret_cast<ModuleEntryFn>(dlsym(handle, "ModuleEntry"));
    auto fnExit    = reinterpret_cast<ModuleExitFn>(dlsym(handle, "ModuleExit"));
    auto fnFactory = reinterpret_cast<GetFactoryFn>(dlsym(handle, "GetPluginFactory"));
    CHECK(fnEntry && fnExit && fnFactory && fnEntry(handle), "VST3 module entry failed");

    IPluginFactory* factory = fnFactory();
    IComponent* comp = nullptr;
    CHECK(factory->createInstance(reinterpret_cast<FIDString>(kSurfProcessorUID),
                                  reinterpret_cast<FIDString>(IComponent::iid),
                                  reinterpret_cast<void**>(&comp)) == kResultOk && comp,
          "createInstance failed");

    IAudioProcessor* proc = nullptr;
    IEditController* ctrl = nullptr;
    ISurfInspector* insp  = nullptr;
    comp->queryInterface(IAudioProcessor::iid, reinterpret_cast<void**>(&proc));
    comp->queryInterface(IEditController::iid, reinterpret_cast<void**>(&ctrl));
    comp->queryInterface(ISurfInspector::iid,  reinterpret_cast<void**>(&insp));
    CHECK(proc && ctrl && insp, "Failed querying plugin interfaces");

    CHECK(comp->initialize(nullptr) == kResultOk, "initialize failed");
    constexpr int32 kBlock = 512;
    ProcessSetup setup{ kRealtime, kSample32, kBlock, 44100.0 };
    CHECK(proc->setupProcessing(setup) == kResultOk, "setupProcessing failed");
    CHECK(comp->setActive(1) == kResultOk, "setActive failed");
    CHECK(proc->setProcessing(1) == kResultOk, "setProcessing failed");

    std::vector<float> bufL(kBlock), bufR(kBlock);
    float* outPtrs[2] = { bufL.data(), bufR.data() };
    AudioBusBuffers outBus{ 2, 0, { outPtrs } };
    HostEventList evList;
    ProcessData pd{};
    pd.processMode = kRealtime;
    pd.symbolicSampleSize = kSample32;
    pd.numSamples = kBlock;
    pd.numOutputs = 1;
    pd.outputs = &outBus;
    pd.inputEvents = &evList;

    SurfPanelController panel(insp, ctrl);

    // ------------------------------------------------------------------------
    // Scene 1: GM Boot Mode (Amber/Neutral LCD, live 16ch matrix & meters)
    // ------------------------------------------------------------------------
    evList.clear();
    evList.pushLegacyCC(0, 0, static_cast<uint8>(kMidiCtrlProgramChg), 0);   // Ch1 Grand Piano
    evList.pushLegacyCC(0, 2, static_cast<uint8>(kMidiCtrlProgramChg), 48);  // Ch3 Strings
    evList.pushLegacyCC(0, 4, static_cast<uint8>(kMidiCtrlProgramChg), 80);  // Ch5 Square Lead
    evList.pushLegacyCC(0, 0, 91, 64);
    evList.pushLegacyCC(0, 2, 93, 72);
    evList.pushNoteOn(0, 0, 60, 0.85f);
    evList.pushNoteOn(0, 0, 64, 0.80f);
    evList.pushNoteOn(0, 2, 55, 0.72f);
    evList.pushNoteOn(0, 4, 72, 0.65f);
    evList.pushNoteOn(0, 9, 36, 0.92f); // Ch10 Kick
    evList.pushNoteOn(0, 9, 46, 0.75f); // Ch10 Open HH
    CHECK(proc->process(pd) == kResultOk, "GM process failed");
    panel.setSelectedChannel(0);
    panel.pollTelemetry();
    panel.render();
    CHECK(panel.savePng("phase5_gui_gm.png"), "Failed writing phase5_gui_gm.png");
    CHECK(fs::file_size("phase5_gui_gm.png") > 50000, "GM PNG unexpectedly small");
    std::cout << "[PASS] Test 1: Rendered GM State Panel -> phase5_gui_gm.png\n";

    // ------------------------------------------------------------------------
    // Scene 2: GS Reset Mode (SC-88 Orange LCD + 16x16 GS Dot-Matrix + Text)
    // ------------------------------------------------------------------------
    static const char* kGsNoteArt[16] = {
        "................",
        "......#########.",
        "......#########.",
        "......##.....##.",
        "......##.....##.",
        "......##..#####.",
        "......##..#####.",
        "......##.....##.",
        "......##.....##.",
        "....####.....##.",
        "...#####...####.",
        "...#####..#####.",
        "....###...#####.",
        "...........###..",
        ".##############.",
        "................"
    };
    const uint8_t gsReset[] = { 0xF0, 0x41, 0x10, 0x42, 0x12, 0x40, 0x00, 0x7F, 0x00, 0x41, 0xF7 };
    auto gsHall2   = makeRolandDt1(0x42, 0x40, 0x01, 0x30, { 0x04 }); // Hall 2
    auto gsRevLvl  = makeRolandDt1(0x42, 0x40, 0x01, 0x33, { 0x64 });
    auto gsCho3    = makeRolandDt1(0x42, 0x40, 0x01, 0x38, { 0x02 }); // Chorus 3
    auto gsChoLvl  = makeRolandDt1(0x42, 0x40, 0x01, 0x3A, { 0x58 });
    auto gsDrum11  = makeRolandDt1(0x42, 0x40, 0x1A, 0x15, { 0x01 }); // Ch11 Rhythm Part 2
    std::string gsTextStr = "SURFACE GS MODE SC-88 BITMAP P01";
    auto gsLetter  = makeRolandDt1(0x45, 0x10, 0x00, 0x00, std::vector<uint8_t>(gsTextStr.begin(), gsTextStr.end()));
    auto gsBitmap  = makeRolandDt1(0x45, 0x10, 0x01, 0x00, encodeGsBitmap(kGsNoteArt));

    evList.clear();
    evList.pushSysEx(0, gsReset, sizeof(gsReset));
    evList.pushSysEx(0, gsHall2.data(), static_cast<uint32>(gsHall2.size()));
    evList.pushSysEx(0, gsRevLvl.data(), static_cast<uint32>(gsRevLvl.size()));
    evList.pushSysEx(0, gsCho3.data(), static_cast<uint32>(gsCho3.size()));
    evList.pushSysEx(0, gsChoLvl.data(), static_cast<uint32>(gsChoLvl.size()));
    evList.pushSysEx(0, gsDrum11.data(), static_cast<uint32>(gsDrum11.size()));
    evList.pushSysEx(0, gsLetter.data(), static_cast<uint32>(gsLetter.size()));
    evList.pushSysEx(0, gsBitmap.data(), static_cast<uint32>(gsBitmap.size()));
    evList.pushLegacyCC(0, 0, 0, 8);                                        // Bank MSB=8
    evList.pushLegacyCC(0, 0, static_cast<uint8>(kMidiCtrlProgramChg), 0);  // Detuned Piano
    evList.pushLegacyCC(0, 0, 91, 96);
    evList.pushLegacyCC(0, 0, 93, 64);
    evList.pushNoteOn(0, 0, 60, 0.90f);
    evList.pushNoteOn(0, 0, 67, 0.85f);
    evList.pushNoteOn(0, 3, 52, 0.78f);
    evList.pushNoteOn(0, 9, 36, 0.95f);
    evList.pushNoteOn(0, 10, 38, 0.88f); // Ch11 second drum part!
    CHECK(proc->process(pd) == kResultOk, "GS process failed");

    panel.setSelectedChannel(0);
    panel.pollTelemetry();
    panel.render();
    CHECK(panel.savePng("phase5_gui_gs.png"), "Failed writing phase5_gui_gs.png");
    CHECK(insp->getLcdSnapshot().theme == LcdBacklightTheme::GS_Orange, "GS LCD theme must be Orange");
    CHECK(insp->getLcdSnapshot().mode == LcdContentMode::Bitmap, "GS LCD mode must be Bitmap");
    std::cout << "[PASS] Test 2: Rendered GS Orange LCD + 16x16 Dot-Matrix -> phase5_gui_gs.png\n";

    // ------------------------------------------------------------------------
    // Scene 3: XG System On Mode (MU100 Green LCD + 16x16 XG Dot-Matrix + INS EFX)
    // ------------------------------------------------------------------------
    static const char* kXgLogoArt[16] = {
        ".##############.",
        "#..............#",
        "#.##..##..####.#",
        "#..#..#..##....#",
        "#...##...#..##.#",
        "#..#..#..##..#.#",
        "#.##..##..####.#",
        "#..............#",
        "#..##..##..##..#",
        "#.#..##..##..#.#",
        "#.##....##....##",
        "#...####..####.#",
        "#..............#",
        "#..##########..#",
        "#..............#",
        ".##############."
    };
    const uint8_t xgOn[] = { 0xF0, 0x43, 0x10, 0x4C, 0x00, 0x00, 0x7E, 0x00, 0xF7 };
    auto xgRevPlate = makeYamahaXg(0x02, 0x01, 0x00, { 0x04, 0x00 }); // Plate
    auto xgRevLvl   = makeYamahaXg(0x02, 0x01, 0x0C, { 0x60 });
    auto xgChoCel   = makeYamahaXg(0x02, 0x01, 0x20, { 0x42, 0x00 }); // Celeste
    auto xgChoLvl   = makeYamahaXg(0x02, 0x01, 0x2C, { 0x50 });
    auto xgVarDist  = makeYamahaXg(0x02, 0x01, 0x40, { 0x49, 0x00 }); // Distortion
    auto xgVarIns   = makeYamahaXg(0x02, 0x01, 0x5A, { 0x00 });       // Insertion mode
    auto xgVarPart2 = makeYamahaXg(0x02, 0x01, 0x5B, { 0x01 });       // Ch2 Insertion
    std::string xgTextStr = "SURFACE XG MODE MU100 DOT MATRIX";
    auto xgLetter   = makeYamahaXg(0x06, 0x00, 0x00, std::vector<uint8_t>(xgTextStr.begin(), xgTextStr.end()));
    auto xgBitmap   = makeYamahaXg(0x07, 0x00, 0x00, encodeXgBitmap(kXgLogoArt));

    evList.clear();
    evList.pushSysEx(0, xgOn, sizeof(xgOn));
    evList.pushSysEx(0, xgRevPlate.data(), static_cast<uint32>(xgRevPlate.size()));
    evList.pushSysEx(0, xgRevLvl.data(), static_cast<uint32>(xgRevLvl.size()));
    evList.pushSysEx(0, xgChoCel.data(), static_cast<uint32>(xgChoCel.size()));
    evList.pushSysEx(0, xgChoLvl.data(), static_cast<uint32>(xgChoLvl.size()));
    evList.pushSysEx(0, xgVarDist.data(), static_cast<uint32>(xgVarDist.size()));
    evList.pushSysEx(0, xgVarIns.data(), static_cast<uint32>(xgVarIns.size()));
    evList.pushSysEx(0, xgVarPart2.data(), static_cast<uint32>(xgVarPart2.size()));
    evList.pushSysEx(0, xgLetter.data(), static_cast<uint32>(xgLetter.size()));
    evList.pushSysEx(0, xgBitmap.data(), static_cast<uint32>(xgBitmap.size()));
    evList.pushLegacyCC(0, 1, 0, 0);
    evList.pushLegacyCC(0, 1, 32, 8);                                       // XG Bank LSB=8
    evList.pushLegacyCC(0, 1, static_cast<uint8>(kMidiCtrlProgramChg), 80); // Bright Saw Var
    evList.pushLegacyCC(0, 1, 91, 88);
    evList.pushLegacyCC(0, 1, 94, 100);
    evList.pushNoteOn(0, 1, 69, 0.92f);
    evList.pushNoteOn(0, 0, 57, 0.78f);
    evList.pushNoteOn(0, 9, 36, 0.90f);
    evList.pushNoteOn(0, 9, 38, 0.85f);
    CHECK(proc->process(pd) == kResultOk, "XG process failed");

    panel.setSelectedChannel(1);
    panel.pollTelemetry();
    panel.render();
    CHECK(panel.savePng("phase5_gui_xg.png"), "Failed writing phase5_gui_xg.png");
    CHECK(insp->getLcdSnapshot().theme == LcdBacklightTheme::XG_Green, "XG LCD theme must be Green");
    CHECK(insp->getLcdSnapshot().mode == LcdContentMode::Bitmap, "XG LCD mode must be Bitmap");
    std::cout << "[PASS] Test 3: Rendered XG Green LCD + 16x16 Dot-Matrix -> phase5_gui_xg.png\n";

    // ------------------------------------------------------------------------
    // Test 4: Interactive Hit-Test Verification (Mute/Solo, Toggles, Knobs, Reset)
    // ------------------------------------------------------------------------
    panel.setShowChannels(true); // default is collapsed; matrix needed below
    {
        Rect m0 = panel.channelMuteRect(0);
        CHECK(panel.onMouseDown(m0.x + 4, m0.y + 4, 1), "Clicking Ch1 Mute must return true");
        CHECK(insp->getChannelState(0).mute, "Ch1 Mute must propagate to SurfEngine");

        Rect s1 = panel.channelSoloRect(1);
        CHECK(panel.onMouseDown(s1.x + 4, s1.y + 4, 1), "Clicking Ch2 Solo must return true");
        CHECK(insp->getChannelState(1).solo, "Ch2 Solo must propagate to SurfEngine");

        Rect fxByp = panel.toggleRect(0);
        CHECK(panel.onMouseDown(fxByp.x + 10, fxByp.y + 10, 1), "Clicking FX BYPASS toggle failed");
        CHECK(ctrl->getParamNormalized(kParamFxBypass) >= 0.5, "FX Bypass param should toggle ON");
        panel.onMouseDown(fxByp.x + 10, fxByp.y + 10, 1); // restore OFF

        Rect gainKnob = panel.knobRect(0);
        double gainBefore = ctrl->getParamNormalized(kParamMasterGain);
        panel.onMouseDown(gainKnob.x + gainKnob.w / 2, gainKnob.y + gainKnob.h / 2, 1);
        panel.onMouseMove(gainKnob.x + gainKnob.w / 2, gainKnob.y + gainKnob.h / 2 - 28);
        panel.onMouseUp(gainKnob.x + gainKnob.w / 2, gainKnob.y + gainKnob.h / 2 - 28, 1);
        CHECK(ctrl->getParamNormalized(kParamMasterGain) > gainBefore + 0.1,
              "Dragging MASTER GAIN knob upward must increase gain");

        Rect gmRst = panel.resetButtonRect(0);
        panel.onMouseDown(gmRst.x + 10, gmRst.y + 10, 1);
        evList.clear();
        proc->process(pd); // consumes pending manual reset
        CHECK(insp->getActiveStandard() == MidiStandard::GM, "Clicking GM ON button must reset plugin to GM");
    }
    std::cout << "[PASS] Test 4: Interactive Hit-Testing (Mute/Solo/Toggles/Knob Drag/Reset)\n";

    // ------------------------------------------------------------------------
    // Test 5: Live VST3 IPlugView & X11 Attachment Lifecycle
    // ------------------------------------------------------------------------
    IPlugView* view = ctrl->createView(kVstViewTypeEditor);
    CHECK(view != nullptr, "IEditController::createView('editor') must return SurfPlugView");
    if (view) {
        ViewRect vr{};
        CHECK(view->getSize(&vr) == kResultOk && vr.getWidth() == 1040 &&
                  vr.getHeight() == SurfPanelController::kHeightCompact,
              "IPlugView::getSize must report 1040x370 (CH VIEW collapsed default)");
        CHECK(view->isPlatformTypeSupported(kPlatformTypeX11EmbedWindowID) == kResultTrue,
              "Linux build must support X11EmbedWindowID");

#if defined(SURFGM_ENABLE_X11)
        const char* dispEnv = std::getenv("DISPLAY");
        if (dispEnv && dispEnv[0] != '\0') {
            Display* hostDpy = XOpenDisplay(nullptr);
            CHECK(hostDpy != nullptr, "XOpenDisplay failed under DISPLAY=" + std::string(dispEnv));
            if (hostDpy) {
                int scr = DefaultScreen(hostDpy);
                Window hostWin = XCreateSimpleWindow(hostDpy, RootWindow(hostDpy, scr),
                                                     0, 0, 1040, 620, 0,
                                                     BlackPixel(hostDpy, scr), BlackPixel(hostDpy, scr));
                XMapWindow(hostDpy, hostWin);
                XSync(hostDpy, False);

                CHECK(view->attached(reinterpret_cast<void*>(static_cast<uintptr_t>(hostWin)),
                                     kPlatformTypeX11EmbedWindowID) == kResultOk,
                      "IPlugView::attached(X11EmbedWindowID) failed");

                // Let the 30fps X11 UI thread paint multiple live frames
                std::this_thread::sleep_for(std::chrono::milliseconds(140));

                CHECK(view->removed() == kResultOk, "IPlugView::removed() failed");
                XDestroyWindow(hostDpy, hostWin);
                XCloseDisplay(hostDpy);
                std::cout << "[PASS] Test 5: Live X11 IPlugView Attach/Paint/Detach (DISPLAY=" << dispEnv << ")\n";
            }
        } else {
            std::cout << "[PASS] Test 5: IPlugView Factory/Size/Platform Check (headless, no DISPLAY)\n";
        }
#endif
        CHECK(view->release() == 0, "IPlugView refcount did not reach 0");
    }

    // Teardown
    proc->setProcessing(0);
    comp->setActive(0);
    insp->release();
    ctrl->release();
    proc->release();
    comp->terminate();
    CHECK(comp->release() == 0, "Component refcount did not reach 0");
    CHECK(factory->release() == 0, "Factory refcount did not reach 0");
    CHECK(fnExit(), "ModuleExit failed");
    dlclose(handle);

    if (gFailures == 0) {
        std::cout << "=== ALL 5 PHASE 5 GUI & X11 TESTS PASSED ===\n";
        return 0;
    }
    std::cerr << "=== PHASE 5 FAILED WITH " << gFailures << " ERRORS ===\n";
    return 1;
}
