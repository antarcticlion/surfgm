// SURFGM_R1 ("表" / Surface) - Phase 4: Single-Component VST3 Plugin & Factory
// Implements IComponent, IAudioProcessor, IEditController, IMidiMapping, ISurfInspector.
// License: MIT
#pragma once

#include "surf_params.hpp"
#include "vst3_abi.hpp"

#include <array>
#include <atomic>
#include <string>

namespace surfgm::vst3 {

// Phase 5 GUI view factory hook (optional; nullptr when built headless)
using ViewFactoryFn = IPlugView* (*)(ISurfInspector* inspector, IEditController* controller);
void registerSurfViewFactory(ViewFactoryFn fn) noexcept;

class SurfPluginComponent final
    : public IComponent,
      public IAudioProcessor,
      public IEditController,
      public IMidiMapping,
      public ISurfInspector,
      public ISurfBankPatchQuery {
public:
    SurfPluginComponent();
    ~SurfPluginComponent();

    // --- FUnknown ---
    tresult SURF_VST3_API queryInterface(const TUID _iid, void** obj) override;
    uint32  SURF_VST3_API addRef() override;
    uint32  SURF_VST3_API release() override;

    // --- IPluginBase ---
    tresult SURF_VST3_API initialize(FUnknown* context) override;
    tresult SURF_VST3_API terminate() override;

    // --- IComponent ---
    tresult SURF_VST3_API getControllerClassId(TUID classId) override;
    tresult SURF_VST3_API setIoMode(IoMode mode) override;
    int32   SURF_VST3_API getBusCount(MediaType type, BusDirection dir) override;
    tresult SURF_VST3_API getBusInfo(MediaType type, BusDirection dir, int32 index, BusInfo& bus) override;
    tresult SURF_VST3_API getRoutingInfo(RoutingInfo& inInfo, RoutingInfo& outInfo) override;
    tresult SURF_VST3_API activateBus(MediaType type, BusDirection dir, int32 index, TBool state) override;
    tresult SURF_VST3_API setActive(TBool state) override;
    tresult SURF_VST3_API setState(IBStream* state) override;
    tresult SURF_VST3_API getState(IBStream* state) override;

    // --- IAudioProcessor ---
    tresult SURF_VST3_API setBusArrangements(SpeakerArrangement* inputs, int32 numIns,
                                             SpeakerArrangement* outputs, int32 numOuts) override;
    tresult SURF_VST3_API getBusArrangement(BusDirection dir, int32 index, SpeakerArrangement& arr) override;
    tresult SURF_VST3_API canProcessSampleSize(int32 symbolicSampleSize) override;
    uint32  SURF_VST3_API getLatencySamples() override;
    tresult SURF_VST3_API setupProcessing(ProcessSetup& setup) override;
    tresult SURF_VST3_API setProcessing(TBool state) override;
    tresult SURF_VST3_API process(ProcessData& data) override;
    uint32  SURF_VST3_API getTailSamples() override;

    // --- IEditController ---
    tresult    SURF_VST3_API setComponentState(IBStream* state) override;
    int32      SURF_VST3_API getParameterCount() override;
    tresult    SURF_VST3_API getParameterInfo(int32 paramIndex, ParameterInfo& info) override;
    tresult    SURF_VST3_API getParamStringByValue(ParamID id, ParamValue valueNormalized, String128 string) override;
    tresult    SURF_VST3_API getParamValueByString(ParamID id, TChar* string, ParamValue& valueNormalized) override;
    ParamValue SURF_VST3_API normalizedParamToPlain(ParamID id, ParamValue valueNormalized) override;
    ParamValue SURF_VST3_API plainParamToNormalized(ParamID id, ParamValue plainValue) override;
    ParamValue SURF_VST3_API getParamNormalized(ParamID id) override;
    tresult    SURF_VST3_API setParamNormalized(ParamID id, ParamValue value) override;
    tresult    SURF_VST3_API setComponentHandler(IComponentHandler* handler) override;
    IPlugView* SURF_VST3_API createView(FIDString name) override;

    // --- IMidiMapping ---
    tresult SURF_VST3_API getMidiControllerAssignment(int32 busIndex, int16 channel,
                                                      CtrlNumber midiControllerNumber,
                                                      ParamID& id) override;

    // --- ISurfInspector ---
    MidiStandard      SURF_VST3_API getActiveStandard() const noexcept override;
    uint32_t          SURF_VST3_API getActiveVoiceCount() const noexcept override;
    LcdSnapshot       SURF_VST3_API getLcdSnapshot() const noexcept override;
    ChannelState      SURF_VST3_API getChannelState(uint8_t ch) const noexcept override;
    SystemEffectState SURF_VST3_API getEffectState() const noexcept override;
    MasterMeters      SURF_VST3_API getMasterMeters() const noexcept override;
    ProtocolStats     SURF_VST3_API getProtocolStats() const noexcept override;
    tresult           SURF_VST3_API loadSoundFontPath(const char* utf8Path) noexcept override;
    tresult           SURF_VST3_API getLoadedSoundFontPath(char* outBuf, uint32_t cap) const noexcept override;
    tresult           SURF_VST3_API getLoadedSoundFontName(char* outBuf, uint32_t cap) const noexcept override;
    tresult           SURF_VST3_API getChannelPresetName(uint8_t ch, char* outBuf, uint32_t cap) const noexcept override;
    void              SURF_VST3_API triggerManualReset(MidiStandard stdMode) noexcept override;
    void              SURF_VST3_API setChannelMuteSolo(uint8_t ch, bool mute, bool solo) noexcept override;
    void              SURF_VST3_API getChannelBankProgram(uint8_t ch, uint8_t* bankMsb, uint8_t* bankLsb, uint8_t* program) const noexcept override;

private:
    static constexpr size_t kMaxBlockEvents = 1024;

    enum class SchedKind : uint8_t {
        SysEx      = 0,
        CoreParam  = 1,
        MidiCc     = 2,
        ProgChange = 3,
        NoteOff    = 4,
        NoteOn     = 5
    };

    struct ScheduledEvent {
        int32 sampleOffset = 0;
        uint8_t priority   = 0;
        uint16_t seq       = 0;
        SchedKind kind     = SchedKind::NoteOn;
        uint8_t ch         = 0;
        uint8_t d1         = 0;
        uint8_t d2         = 0;
        ParamID paramId    = 0;
        ParamValue paramVal = 0.0;
        const uint8_t* sysexPtr = nullptr;
        uint32_t sysexLen       = 0;
    };

    void applyCoreParamRT(ParamID id, ParamValue normVal) noexcept;
    void applyMidiParamRT(uint8_t ch, uint16_t ctrl, ParamValue normVal) noexcept;
    void applyStateToPipeline(const SurfPluginState& st);
    void dispatchScheduledEvent(const ScheduledEvent& ev) noexcept;
    void syncUiResetRequestsRT() noexcept;
    static std::string detectModuleDirectory();

    std::atomic<uint32_t> refCount_{1};
    bool initialized_ = false;
    bool active_      = false;
    bool processing_  = false;
    bool audioOutActive_ = true;
    bool eventInActive_  = true;

    ProcessSetup setup_{ kRealtime, kSample32, 1024, 44100.0 };
    IComponentHandler* componentHandler_ = nullptr;

    SurfSynthPipeline pipeline_{};
    SurfPluginState state_{};

    // Normalized core parameter cache (atomic for lock-free UI/RT exchange)
    std::array<std::atomic<double>, kCoreParamCount> coreParams_{};
    // Pending manual reset request from UI thread (-1 = none, 0=GM, 1=GS, 2=XG)
    std::atomic<int> pendingReset_{ -1 };

    // Pre-allocated sample-accurate event staging buffer (RT zero-allocation)
    std::array<ScheduledEvent, kMaxBlockEvents> eventQueue_{};
};

class SurfPluginFactory final : public IPluginFactory3 {
public:
    tresult SURF_VST3_API queryInterface(const TUID _iid, void** obj) override;
    uint32  SURF_VST3_API addRef() override;
    uint32  SURF_VST3_API release() override;

    tresult SURF_VST3_API getFactoryInfo(PFactoryInfo* info) override;
    int32   SURF_VST3_API countClasses() override;
    tresult SURF_VST3_API getClassInfo(int32 index, PClassInfo* info) override;
    tresult SURF_VST3_API createInstance(FIDString cid, FIDString _iid, void** obj) override;
    tresult SURF_VST3_API getClassInfo2(int32 index, PClassInfo2* info) override;
    tresult SURF_VST3_API getClassInfoUnicode(int32 index, PClassInfoW* info) override;
    tresult SURF_VST3_API setHostContext(FUnknown* context) override;

private:
    std::atomic<uint32_t> refCount_{1};
};

} // namespace surfgm::vst3
