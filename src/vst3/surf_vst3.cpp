// SURFGM_R1 ("表" / Surface) - Phase 4: Zero-Dependency VST3 Plugin Implementation
// License: MIT
#include "surf_vst3.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>

#if defined(_WIN32)
    #define WIN32_LEAN_AND_MEAN
    #include <windows.h>
#else
    #include <dlfcn.h>
#endif

namespace surfgm::vst3 {
namespace {

std::atomic<ViewFactoryFn> gViewFactory{nullptr};

void copyCStrSafe(char* dst, uint32_t cap, const char* src) noexcept {
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    std::strncpy(dst, src, cap - 1);
    dst[cap - 1] = '\0';
}

void copyAscii16(char16* dst, size_t maxLen, const char* src) noexcept {
    size_t i = 0;
    if (src) {
        while (i + 1 < maxLen && src[i] != '\0') {
            dst[i] = static_cast<char16>(static_cast<unsigned char>(src[i]));
            ++i;
        }
    }
    dst[i] = 0;
}

void copyAscii8(char* dst, size_t maxLen, const char* src) noexcept {
    if (!dst || maxLen == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    std::strncpy(dst, src, maxLen - 1);
    dst[maxLen - 1] = '\0';
}

} // namespace

void registerSurfViewFactory(ViewFactoryFn fn) noexcept {
    gViewFactory.store(fn, std::memory_order_release);
}

// ============================================================================
// SurfPluginComponent
// ============================================================================

SurfPluginComponent::SurfPluginComponent() {
    coreParams_[kParamMasterGain].store(masterGainDbToNorm(0.0), std::memory_order_relaxed);
    coreParams_[kParamModeLock].store(modeLockEnumToNorm(ModeLock::Auto), std::memory_order_relaxed);
    coreParams_[kParamMaxPolyphony].store(polyphonyPlainToNorm(64), std::memory_order_relaxed);
    coreParams_[kParamFxBypass].store(0.0, std::memory_order_relaxed);
    coreParams_[kParamLimiterEnable].store(1.0, std::memory_order_relaxed);
    coreParams_[kParamMasterEqLow].store(eqDbToNorm(0.0), std::memory_order_relaxed);
    coreParams_[kParamMasterEqHigh].store(eqDbToNorm(0.0), std::memory_order_relaxed);
    coreParams_[kParamInterpMode].store(1.0, std::memory_order_relaxed);
    coreParams_[kParamChecksumPolicy].store(0.0, std::memory_order_relaxed);
    coreParams_[kParamManualReset].store(0.0, std::memory_order_relaxed);
}

SurfPluginComponent::~SurfPluginComponent() {
    if (componentHandler_) {
        componentHandler_->release();
        componentHandler_ = nullptr;
    }
}

std::string SurfPluginComponent::detectModuleDirectory() {
#if defined(_WIN32)
    HMODULE hm = nullptr;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(&detectModuleDirectory), &hm)) {
        char path[MAX_PATH]{};
        if (GetModuleFileNameA(hm, path, MAX_PATH) > 0) {
            return std::filesystem::path(path).parent_path().string();
        }
    }
#else
    Dl_info info{};
    if (dladdr(reinterpret_cast<const void*>(&detectModuleDirectory), &info) != 0 && info.dli_fname) {
        return std::filesystem::path(info.dli_fname).parent_path().string();
    }
#endif
    return {};
}

// --- FUnknown ---

tresult SURF_VST3_API SurfPluginComponent::queryInterface(const TUID _iid, void** obj) {
    if (!obj) return kInvalidArgument;
    *obj = nullptr;

    if (uidEqual(_iid, FUnknown::iid) || uidEqual(_iid, IPluginBase::iid) || uidEqual(_iid, IComponent::iid)) {
        *obj = static_cast<IComponent*>(this);
    } else if (uidEqual(_iid, IAudioProcessor::iid)) {
        *obj = static_cast<IAudioProcessor*>(this);
    } else if (uidEqual(_iid, IEditController::iid)) {
        *obj = static_cast<IEditController*>(this);
    } else if (uidEqual(_iid, IMidiMapping::iid)) {
        *obj = static_cast<IMidiMapping*>(this);
    } else if (uidEqual(_iid, ISurfInspector::iid)) {
        *obj = static_cast<ISurfInspector*>(this);    } else if (uidEqual(_iid, ISurfBankPatchQuery::iid)) {
        *obj = static_cast<ISurfBankPatchQuery*>(this);
    } else {
        return kNoInterface;
    }

    addRef();
    return kResultOk;
}

uint32 SURF_VST3_API SurfPluginComponent::addRef() {
    return refCount_.fetch_add(1, std::memory_order_relaxed) + 1;
}

uint32 SURF_VST3_API SurfPluginComponent::release() {
    const uint32_t prev = refCount_.fetch_sub(1, std::memory_order_acq_rel);
    if (prev == 1) {
        delete this;
        return 0;
    }
    return prev - 1;
}

// --- IPluginBase ---

tresult SURF_VST3_API SurfPluginComponent::initialize(FUnknown* /*context*/) {
    if (initialized_) return kResultOk;
    initialized_ = true;

    PipelineConfig cfg{};
    cfg.sampleRate       = setup_.sampleRate;
    cfg.maxBlockSize     = static_cast<uint32_t>(std::max<int32>(64, setup_.maxSamplesPerBlock));
    cfg.maxPolyphony     = state_.maxPolyphony;
    cfg.interpMode       = state_.interpMode ? InterpMode::CubicHermite : InterpMode::Linear;
    cfg.attenuationScale = state_.attenuationScale;
    pipeline_.prepare(cfg);

    // Attempt automatic discovery of MuseScore_General.sf2 next to the plugin or in standard OS paths
    const std::string modDir = detectModuleDirectory();
    auto st = pipeline_.loadDefaultSoundFont(state_.sf2Path, modDir);
    if (st.ok()) {
        state_.sf2Path = st.loadedPath;
    }

    return kResultOk;
}

tresult SURF_VST3_API SurfPluginComponent::terminate() {
    if (componentHandler_) {
        componentHandler_->release();
        componentHandler_ = nullptr;
    }
    processing_ = false;
    active_ = false;
    initialized_ = false;
    return kResultOk;
}

// --- IComponent ---

tresult SURF_VST3_API SurfPluginComponent::getControllerClassId(TUID classId) {
    if (!classId) return kInvalidArgument;
    // Single-component effect: controller class ID equals processor class ID
    std::memcpy(classId, kSurfProcessorUID, 16);
    return kResultOk;
}

tresult SURF_VST3_API SurfPluginComponent::setIoMode(IoMode /*mode*/) {
    return kResultOk;
}

int32 SURF_VST3_API SurfPluginComponent::getBusCount(MediaType type, BusDirection dir) {
    if (type == kAudio && dir == kOutput) return 1; // Main Stereo Output
    if (type == kEvent && dir == kInput)  return 1; // 16-Channel GM/GS/XG MIDI Event Input
    return 0;
}

tresult SURF_VST3_API SurfPluginComponent::getBusInfo(MediaType type, BusDirection dir, int32 index, BusInfo& bus) {
    if (index != 0) return kInvalidArgument;
    if (type == kAudio && dir == kOutput) {
        bus.mediaType    = kAudio;
        bus.direction    = kOutput;
        bus.channelCount = 2;
        copyAsciiToStr128(bus.name, "Main Out");
        bus.busType      = kMain;
        bus.flags        = kDefaultActive;
        return kResultOk;
    }
    if (type == kEvent && dir == kInput) {
        bus.mediaType    = kEvent;
        bus.direction    = kInput;
        bus.channelCount = 16; // 16 MIDI channels
        copyAsciiToStr128(bus.name, "GM/GS/XG MIDI In");
        bus.busType      = kMain;
        bus.flags        = kDefaultActive;
        return kResultOk;
    }
    return kInvalidArgument;
}

tresult SURF_VST3_API SurfPluginComponent::getRoutingInfo(RoutingInfo& inInfo, RoutingInfo& outInfo) {
    if (inInfo.mediaType == kEvent && inInfo.busIndex == 0) {
        outInfo.mediaType = kAudio;
        outInfo.busIndex  = 0;
        outInfo.channel   = 0;
        return kResultOk;
    }
    return kResultFalse;
}

tresult SURF_VST3_API SurfPluginComponent::activateBus(MediaType type, BusDirection dir, int32 index, TBool state) {
    if (index != 0) return kInvalidArgument;
    if (type == kAudio && dir == kOutput) { audioOutActive_ = (state != 0); return kResultOk; }
    if (type == kEvent && dir == kInput)  { eventInActive_  = (state != 0); return kResultOk; }
    return kInvalidArgument;
}

tresult SURF_VST3_API SurfPluginComponent::setActive(TBool state) {
    active_ = (state != 0);
    if (!active_) {
        pipeline_.engine().allSoundOffGlobal();
    }
    return kResultOk;
}

void SurfPluginComponent::applyStateToPipeline(const SurfPluginState& st) {
    state_ = st;

    coreParams_[kParamMasterGain].store(masterGainDbToNorm(st.masterGainDb), std::memory_order_relaxed);
    coreParams_[kParamModeLock].store(modeLockEnumToNorm(static_cast<ModeLock>(st.modeLock)), std::memory_order_relaxed);
    coreParams_[kParamMaxPolyphony].store(polyphonyPlainToNorm(st.maxPolyphony), std::memory_order_relaxed);
    coreParams_[kParamFxBypass].store(st.fxBypass ? 1.0 : 0.0, std::memory_order_relaxed);
    coreParams_[kParamLimiterEnable].store(st.limiterEnabled ? 1.0 : 0.0, std::memory_order_relaxed);
    coreParams_[kParamMasterEqLow].store(eqDbToNorm(st.eqLowDb), std::memory_order_relaxed);
    coreParams_[kParamMasterEqHigh].store(eqDbToNorm(st.eqHighDb), std::memory_order_relaxed);
    coreParams_[kParamInterpMode].store(st.interpMode ? 1.0 : 0.0, std::memory_order_relaxed);
    coreParams_[kParamChecksumPolicy].store(st.checksumPolicy ? 1.0 : 0.0, std::memory_order_relaxed);

    EngineConfig ec = pipeline_.engine().config();
    ec.maxPolyphony     = st.maxPolyphony;
    ec.interpMode       = st.interpMode ? InterpMode::CubicHermite : InterpMode::Linear;
    ec.attenuationScale = st.attenuationScale;
    ec.masterGainDb     = st.masterGainDb;
    pipeline_.engine().prepare(ec);
    pipeline_.engine().setMasterGainDb(st.masterGainDb);
    pipeline_.router().setModeLock(static_cast<ModeLock>(st.modeLock));
    pipeline_.router().setChecksumPolicy(static_cast<ChecksumPolicy>(st.checksumPolicy));
    pipeline_.setFxBypass(st.fxBypass != 0);
    pipeline_.setLimiterEnabled(st.limiterEnabled != 0);
    pipeline_.setMasterEqDb(st.eqLowDb, st.eqHighDb);

    // Reload saved SoundFont if path is present and differs from currently active bank
    if (!st.sf2Path.empty() && st.sf2Path != pipeline_.engine().activeBankPath()) {
        auto res = pipeline_.loadSoundFontFile(st.sf2Path);
        if (!res.ok()) {
            // Fall back to MuseScore_General.sf2 discovery if saved path moved
            auto fb = pipeline_.loadDefaultSoundFont("", detectModuleDirectory());
            if (fb.ok()) state_.sf2Path = fb.loadedPath;
        }
    }
}

tresult SURF_VST3_API SurfPluginComponent::setState(IBStream* stream) {
    if (!stream) return kInvalidArgument;
    SurfPluginState loaded{};
    if (!deserializeState(stream, loaded)) {
        return kResultFalse;
    }
    applyStateToPipeline(loaded);
    return kResultOk;
}

tresult SURF_VST3_API SurfPluginComponent::getState(IBStream* stream) {
    if (!stream) return kInvalidArgument;
    // Refresh snapshot from live atomic parameters & loaded SF2 path
    state_.masterGainDb   = static_cast<float>(masterGainNormToDb(coreParams_[kParamMasterGain].load(std::memory_order_relaxed)));
    state_.modeLock       = static_cast<uint8_t>(modeLockNormToEnum(coreParams_[kParamModeLock].load(std::memory_order_relaxed)));
    state_.maxPolyphony   = polyphonyNormToPlain(coreParams_[kParamMaxPolyphony].load(std::memory_order_relaxed));
    state_.fxBypass       = (coreParams_[kParamFxBypass].load(std::memory_order_relaxed) >= 0.5) ? 1 : 0;
    state_.limiterEnabled = (coreParams_[kParamLimiterEnable].load(std::memory_order_relaxed) >= 0.5) ? 1 : 0;
    state_.eqLowDb        = static_cast<float>(eqNormToDb(coreParams_[kParamMasterEqLow].load(std::memory_order_relaxed)));
    state_.eqHighDb       = static_cast<float>(eqNormToDb(coreParams_[kParamMasterEqHigh].load(std::memory_order_relaxed)));
    state_.interpMode     = (coreParams_[kParamInterpMode].load(std::memory_order_relaxed) >= 0.5) ? 1 : 0;
    state_.checksumPolicy = (coreParams_[kParamChecksumPolicy].load(std::memory_order_relaxed) >= 0.5) ? 1 : 0;

    std::string livePath = pipeline_.engine().activeBankPath();
    if (!livePath.empty()) state_.sf2Path = livePath;

    return serializeState(stream, state_) ? kResultOk : kInternalError;
}

// --- IAudioProcessor ---

tresult SURF_VST3_API SurfPluginComponent::setBusArrangements(SpeakerArrangement* /*inputs*/, int32 numIns,
                                                              SpeakerArrangement* outputs, int32 numOuts) {
    if (numIns != 0 || numOuts != 1 || !outputs) return kResultFalse;
    return (outputs[0] == kStereo) ? kResultOk : kResultFalse;
}

tresult SURF_VST3_API SurfPluginComponent::getBusArrangement(BusDirection dir, int32 index, SpeakerArrangement& arr) {
    if (dir == kOutput && index == 0) {
        arr = kStereo;
        return kResultOk;
    }
    return kInvalidArgument;
}

tresult SURF_VST3_API SurfPluginComponent::canProcessSampleSize(int32 symbolicSampleSize) {
    return (symbolicSampleSize == kSample32) ? kResultTrue : kResultFalse;
}

uint32 SURF_VST3_API SurfPluginComponent::getLatencySamples() {
    return 0;
}

tresult SURF_VST3_API SurfPluginComponent::setupProcessing(ProcessSetup& setup) {
    setup_ = setup;
    if (setup_.sampleRate < 8000.0) setup_.sampleRate = 44100.0;
    if (setup_.maxSamplesPerBlock < 64) setup_.maxSamplesPerBlock = 512;

    PipelineConfig cfg{};
    cfg.sampleRate       = setup_.sampleRate;
    cfg.maxBlockSize     = static_cast<uint32_t>(setup_.maxSamplesPerBlock);
    cfg.maxPolyphony     = state_.maxPolyphony;
    cfg.interpMode       = state_.interpMode ? InterpMode::CubicHermite : InterpMode::Linear;
    cfg.attenuationScale = state_.attenuationScale;

    pipeline_.prepare(cfg);
    pipeline_.engine().setMasterGainDb(state_.masterGainDb);
    pipeline_.router().setModeLock(static_cast<ModeLock>(state_.modeLock));
    pipeline_.router().setChecksumPolicy(static_cast<ChecksumPolicy>(state_.checksumPolicy));
    pipeline_.setFxBypass(state_.fxBypass != 0);
    pipeline_.setLimiterEnabled(state_.limiterEnabled != 0);
    pipeline_.setMasterEqDb(state_.eqLowDb, state_.eqHighDb);
    return kResultOk;
}

tresult SURF_VST3_API SurfPluginComponent::setProcessing(TBool state) {
    processing_ = (state != 0);
    if (!processing_) {
        pipeline_.engine().allSoundOffGlobal();
    }
    return kResultOk;
}

uint32 SURF_VST3_API SurfPluginComponent::getTailSamples() {
    // Allow Reverb/Delay tails to ring out cleanly
    return static_cast<uint32>(setup_.sampleRate * 3.0);
}

// --- RT Parameter & MIDI Dispatch ---

void SurfPluginComponent::applyCoreParamRT(ParamID id, ParamValue normVal) noexcept {
    normVal = std::clamp(normVal, 0.0, 1.0);
    if (id < kCoreParamCount) {
        coreParams_[id].store(normVal, std::memory_order_relaxed);
    }

    switch (id) {
        case kParamMasterGain:
            pipeline_.engine().setMasterGainDb(static_cast<float>(masterGainNormToDb(normVal)));
            break;
        case kParamModeLock:
            pipeline_.router().setModeLock(modeLockNormToEnum(normVal));
            break;
        case kParamMaxPolyphony:
            // Stored in state_ for next prepare(); live cap stays RT-safe without realloc
            state_.maxPolyphony = polyphonyNormToPlain(normVal);
            break;
        case kParamFxBypass:
            pipeline_.setFxBypass(normVal >= 0.5);
            break;
        case kParamLimiterEnable:
            pipeline_.setLimiterEnabled(normVal >= 0.5);
            break;
        case kParamMasterEqLow: {
            float lo = static_cast<float>(eqNormToDb(normVal));
            float hi = static_cast<float>(eqNormToDb(coreParams_[kParamMasterEqHigh].load(std::memory_order_relaxed)));
            pipeline_.setMasterEqDb(lo, hi);
            break;
        }
        case kParamMasterEqHigh: {
            float lo = static_cast<float>(eqNormToDb(coreParams_[kParamMasterEqLow].load(std::memory_order_relaxed)));
            float hi = static_cast<float>(eqNormToDb(normVal));
            pipeline_.setMasterEqDb(lo, hi);
            break;
        }
        case kParamInterpMode:
            state_.interpMode = (normVal >= 0.5) ? 1 : 0;
            break;
        case kParamChecksumPolicy:
            pipeline_.router().setChecksumPolicy((normVal >= 0.5) ? ChecksumPolicy::Strict : ChecksumPolicy::Permissive);
            break;
        case kParamManualReset: {
            int sel = static_cast<int>(std::llround(normVal * 3.0));
            if (sel == 1) pipeline_.resetToStandard(MidiStandard::GM);
            else if (sel == 2) pipeline_.resetToStandard(MidiStandard::GS);
            else if (sel == 3) pipeline_.resetToStandard(MidiStandard::XG);
            break;
        }
        default:
            if (id >= kChMuteParamBase && id < kChMuteParamBase + 16u) {
                pipeline_.engine().setChannelMute(static_cast<uint8_t>(id - kChMuteParamBase), normVal >= 0.5);
            } else if (id >= kChSoloParamBase && id < kChSoloParamBase + 16u) {
                pipeline_.engine().setChannelSolo(static_cast<uint8_t>(id - kChSoloParamBase), normVal >= 0.5);
            }
            break;
    }
}

void SurfPluginComponent::applyMidiParamRT(uint8_t ch, uint16_t ctrl, ParamValue normVal) noexcept {
    normVal = std::clamp(normVal, 0.0, 1.0);
    ch &= 0x0Fu;

    if (ctrl <= 127u) {
        const uint8_t ccVal = static_cast<uint8_t>(std::clamp<int>(static_cast<int>(std::llround(normVal * 127.0)), 0, 127));
        pipeline_.processShortMessage(static_cast<uint8_t>(0xB0u | ch), static_cast<uint8_t>(ctrl), ccVal);
    } else if (ctrl == static_cast<uint16_t>(kPitchBend)) {
        const int raw14 = std::clamp<int>(static_cast<int>(std::llround(normVal * 16383.0)), 0, 16383);
        const uint8_t lsb = static_cast<uint8_t>(raw14 & 0x7Fu);
        const uint8_t msb = static_cast<uint8_t>((raw14 >> 7) & 0x7Fu);
        pipeline_.processShortMessage(static_cast<uint8_t>(0xE0u | ch), lsb, msb);
    } else if (ctrl == static_cast<uint16_t>(kMidiCtrlProgramChg)) {
        const uint8_t pc = static_cast<uint8_t>(std::clamp<int>(static_cast<int>(std::llround(normVal * 127.0)), 0, 127));
        pipeline_.processShortMessage(static_cast<uint8_t>(0xC0u | ch), pc, 0);
    }
}

void SurfPluginComponent::dispatchScheduledEvent(const ScheduledEvent& ev) noexcept {
    switch (ev.kind) {
        case SchedKind::SysEx:
            if (ev.sysexPtr && ev.sysexLen > 0) {
                pipeline_.processSysEx(ev.sysexPtr, ev.sysexLen);
            }
            break;
        case SchedKind::CoreParam:
            applyCoreParamRT(ev.paramId, ev.paramVal);
            break;
        case SchedKind::MidiCc:
        case SchedKind::ProgChange:
            if (ev.paramId != 0) {
                const uint32_t rel = ev.paramId - kMidiParamBase;
                applyMidiParamRT(static_cast<uint8_t>(rel / kMidiParamStride),
                                 static_cast<uint16_t>(rel % kMidiParamStride),
                                 ev.paramVal);
            } else {
                // Direct legacy MIDI CC / PC event
                pipeline_.processShortMessage(ev.ch, ev.d1, ev.d2);
            }
            break;
        case SchedKind::NoteOff:
            pipeline_.processShortMessage(static_cast<uint8_t>(0x80u | (ev.ch & 0x0Fu)), ev.d1, ev.d2);
            break;
        case SchedKind::NoteOn:
            pipeline_.processShortMessage(static_cast<uint8_t>(0x90u | (ev.ch & 0x0Fu)), ev.d1, ev.d2);
            break;
    }
}

void SurfPluginComponent::syncUiResetRequestsRT() noexcept {
    const int req = pendingReset_.exchange(-1, std::memory_order_acq_rel);
    if (req >= 0 && req <= 2) {
        pipeline_.resetToStandard(static_cast<MidiStandard>(req));
    }
}

tresult SURF_VST3_API SurfPluginComponent::process(ProcessData& data) {
    syncUiResetRequestsRT();

    const int32 totalFrames = std::max<int32>(0, data.numSamples);
    size_t eventCount = 0;
    uint16_t seq = 0;

    auto pushEvent = [&](const ScheduledEvent& ev) noexcept {
        if (eventCount < kMaxBlockEvents) {
            eventQueue_[eventCount] = ev;
            eventQueue_[eventCount].seq = seq++;
            ++eventCount;
        }
    };

    // 1. Collect parameter changes (core params + IMidiMapping 16ch CC/PitchBend/PC)
    if (data.inputParameterChanges) {
        const int32 numParamQueues = data.inputParameterChanges->getParameterCount();
        for (int32 qi = 0; qi < numParamQueues; ++qi) {
            IParamValueQueue* q = data.inputParameterChanges->getParameterData(qi);
            if (!q) continue;
            const ParamID pid = q->getParameterId();
            const int32 pts = q->getPointCount();
            for (int32 pi = 0; pi < pts; ++pi) {
                int32 offset = 0;
                ParamValue val = 0.0;
                if (q->getPoint(pi, offset, val) != kResultOk) continue;

                ScheduledEvent ev{};
                ev.sampleOffset = (totalFrames > 0) ? std::clamp<int32>(offset, 0, totalFrames - 1) : 0;
                ev.paramId      = pid;
                ev.paramVal     = val;

                if (isMidiParamId(pid)) {
                    const uint16_t ctrl = static_cast<uint16_t>((pid - kMidiParamBase) % kMidiParamStride);
                    if (ctrl == static_cast<uint16_t>(kMidiCtrlProgramChg)) {
                        ev.kind     = SchedKind::ProgChange;
                        ev.priority = 3;
                    } else {
                        ev.kind     = SchedKind::MidiCc;
                        ev.priority = 2;
                    }
                } else {
                    ev.kind     = SchedKind::CoreParam;
                    ev.priority = 1;
                }
                pushEvent(ev);
            }
        }
    }

    // 2. Collect MIDI events (NoteOn, NoteOff, SysEx DataEvent, LegacyMIDICCOut)
    if (eventInActive_ && data.inputEvents) {
        const int32 numEvs = data.inputEvents->getEventCount();
        for (int32 ei = 0; ei < numEvs; ++ei) {
            Event e{};
            if (data.inputEvents->getEvent(ei, e) != kResultOk) continue;

            ScheduledEvent ev{};
            ev.sampleOffset = (totalFrames > 0) ? std::clamp<int32>(e.sampleOffset, 0, totalFrames - 1) : 0;

            switch (e.type) {
                case Event::kDataEvent:
                    if (e.data.type == DataEvent::kMidiSysEx && e.data.bytes && e.data.size > 0) {
                        ev.kind     = SchedKind::SysEx;
                        ev.priority = 0; // Reset/Display SysEx runs before same-sample Bank/PC/NoteOn
                        ev.sysexPtr = e.data.bytes;
                        ev.sysexLen = e.data.size;
                        pushEvent(ev);
                    }
                    break;

                case Event::kNoteOnEvent: {
                    const uint8_t vel = static_cast<uint8_t>(std::clamp<int>(
                        static_cast<int>(std::llround(e.noteOn.velocity * 127.0f)), 0, 127));
                    ev.ch = static_cast<uint8_t>(e.noteOn.channel & 0x0F);
                    ev.d1 = static_cast<uint8_t>(e.noteOn.pitch & 0x7F);
                    ev.d2 = vel;
                    if (vel == 0) {
                        ev.kind     = SchedKind::NoteOff;
                        ev.priority = 4;
                    } else {
                        ev.kind     = SchedKind::NoteOn;
                        ev.priority = 5;
                    }
                    pushEvent(ev);
                    break;
                }

                case Event::kNoteOffEvent:
                    ev.kind     = SchedKind::NoteOff;
                    ev.priority = 4;
                    ev.ch       = static_cast<uint8_t>(e.noteOff.channel & 0x0F);
                    ev.d1       = static_cast<uint8_t>(e.noteOff.pitch & 0x7F);
                    ev.d2       = static_cast<uint8_t>(std::clamp<int>(
                        static_cast<int>(std::llround(e.noteOff.velocity * 127.0f)), 0, 127));
                    pushEvent(ev);
                    break;

                case Event::kLegacyMIDICCOutEvent: {
                    const uint8_t ch = static_cast<uint8_t>(e.midiCCOut.channel & 0x0F);
                    const uint8_t ctrl = e.midiCCOut.controlNumber;
                    if (ctrl <= 127u) {
                        ev.kind     = SchedKind::MidiCc;
                        ev.priority = 2;
                        ev.ch       = static_cast<uint8_t>(0xB0u | ch);
                        ev.d1       = ctrl;
                        ev.d2       = static_cast<uint8_t>(e.midiCCOut.value & 0x7F);
                        pushEvent(ev);
                    } else if (ctrl == static_cast<uint8_t>(kPitchBend)) {
                        ev.kind     = SchedKind::MidiCc;
                        ev.priority = 2;
                        ev.ch       = static_cast<uint8_t>(0xE0u | ch);
                        ev.d1       = static_cast<uint8_t>(e.midiCCOut.value & 0x7F);
                        ev.d2       = static_cast<uint8_t>(e.midiCCOut.value2 & 0x7F);
                        pushEvent(ev);
                    } else if (ctrl == static_cast<uint8_t>(kMidiCtrlProgramChg)) {
                        ev.kind     = SchedKind::ProgChange;
                        ev.priority = 3;
                        ev.ch       = static_cast<uint8_t>(0xC0u | ch);
                        ev.d1       = static_cast<uint8_t>(e.midiCCOut.value & 0x7F);
                        ev.d2       = 0;
                        pushEvent(ev);
                    }
                    break;
                }

                default:
                    break;
            }
        }
    }

    // 3. Stable insertion sort by (sampleOffset, priority, seq) — zero heap allocation!
    for (size_t i = 1; i < eventCount; ++i) {
        const ScheduledEvent key = eventQueue_[i];
        size_t j = i;
        while (j > 0) {
            const ScheduledEvent& prev = eventQueue_[j - 1];
            const bool swapNeeded =
                (prev.sampleOffset > key.sampleOffset) ||
                (prev.sampleOffset == key.sampleOffset && prev.priority > key.priority) ||
                (prev.sampleOffset == key.sampleOffset && prev.priority == key.priority && prev.seq > key.seq);
            if (!swapNeeded) break;
            eventQueue_[j] = prev;
            --j;
        }
        eventQueue_[j] = key;
    }

    // Handle flush-only calls (numSamples == 0 or no outputs)
    float* outL = nullptr;
    float* outR = nullptr;
    if (audioOutActive_ && data.numOutputs >= 1 && data.outputs &&
        data.outputs[0].numChannels >= 2 && data.outputs[0].channelBuffers32) {
        outL = data.outputs[0].channelBuffers32[0];
        outR = data.outputs[0].channelBuffers32[1];
    }

    if (totalFrames == 0 || !outL || !outR) {
        for (size_t i = 0; i < eventCount; ++i) {
            dispatchScheduledEvent(eventQueue_[i]);
        }
        return kResultOk;
    }

    // 4. Sample-accurate block splitting & audio rendering
    int32 cursor = 0;
    size_t evIdx = 0;
    while (cursor < totalFrames) {
        while (evIdx < eventCount && eventQueue_[evIdx].sampleOffset <= cursor) {
            dispatchScheduledEvent(eventQueue_[evIdx]);
            ++evIdx;
        }

        const int32 nextOffset = (evIdx < eventCount) ? eventQueue_[evIdx].sampleOffset : totalFrames;
        const int32 chunk = std::max<int32>(1, nextOffset - cursor);
        pipeline_.processBlock(outL + cursor, outR + cursor, static_cast<uint32_t>(chunk));
        cursor += chunk;
    }

    // Flush any trailing events clamped to the block end
    while (evIdx < eventCount) {
        dispatchScheduledEvent(eventQueue_[evIdx]);
        ++evIdx;
    }

    data.outputs[0].silenceFlags = 0;
    return kResultOk;
}

// --- IEditController ---

tresult SURF_VST3_API SurfPluginComponent::setComponentState(IBStream* stream) {
    return setState(stream);
}

int32 SURF_VST3_API SurfPluginComponent::getParameterCount() {
    return static_cast<int32>(kCoreParamCount);
}

tresult SURF_VST3_API SurfPluginComponent::getParameterInfo(int32 paramIndex, ParameterInfo& info) {
    if (paramIndex < 0 || paramIndex >= static_cast<int32>(kCoreParamCount)) return kInvalidArgument;
    std::memset(&info, 0, sizeof(info));
    info.id     = static_cast<ParamID>(paramIndex);
    info.unitId = 0;
    info.flags  = kCanAutomate;

    switch (paramIndex) {
        case kParamMasterGain:
            copyAsciiToStr128(info.title, "Master Gain");
            copyAsciiToStr128(info.shortTitle, "Gain");
            copyAsciiToStr128(info.units, "dB");
            info.stepCount = 0;
            info.defaultNormalizedValue = masterGainDbToNorm(0.0);
            break;
        case kParamModeLock:
            copyAsciiToStr128(info.title, "Standard Mode");
            copyAsciiToStr128(info.shortTitle, "Mode");
            info.stepCount = 3;
            info.defaultNormalizedValue = 0.0;
            info.flags |= kIsList;
            break;
        case kParamMaxPolyphony:
            copyAsciiToStr128(info.title, "Max Polyphony");
            copyAsciiToStr128(info.shortTitle, "Poly");
            copyAsciiToStr128(info.units, "v");
            info.stepCount = 240;
            info.defaultNormalizedValue = polyphonyPlainToNorm(64);
            break;
        case kParamFxBypass:
            copyAsciiToStr128(info.title, "FX Bypass");
            copyAsciiToStr128(info.shortTitle, "FxByp");
            info.stepCount = 1;
            info.defaultNormalizedValue = 0.0;
            break;
        case kParamLimiterEnable:
            copyAsciiToStr128(info.title, "Master Limiter");
            copyAsciiToStr128(info.shortTitle, "Limit");
            info.stepCount = 1;
            info.defaultNormalizedValue = 1.0;
            break;
        case kParamMasterEqLow:
            copyAsciiToStr128(info.title, "Master EQ Low");
            copyAsciiToStr128(info.shortTitle, "LowEQ");
            copyAsciiToStr128(info.units, "dB");
            info.stepCount = 0;
            info.defaultNormalizedValue = 0.5;
            break;
        case kParamMasterEqHigh:
            copyAsciiToStr128(info.title, "Master EQ High");
            copyAsciiToStr128(info.shortTitle, "HighEQ");
            copyAsciiToStr128(info.units, "dB");
            info.stepCount = 0;
            info.defaultNormalizedValue = 0.5;
            break;
        case kParamInterpMode:
            copyAsciiToStr128(info.title, "Interpolation");
            copyAsciiToStr128(info.shortTitle, "Interp");
            info.stepCount = 1;
            info.defaultNormalizedValue = 1.0;
            info.flags |= kIsList;
            break;
        case kParamChecksumPolicy:
            copyAsciiToStr128(info.title, "GS Checksum");
            copyAsciiToStr128(info.shortTitle, "ChkSum");
            info.stepCount = 1;
            info.defaultNormalizedValue = 0.0;
            info.flags |= kIsList;
            break;
        case kParamManualReset:
            copyAsciiToStr128(info.title, "Manual Reset");
            copyAsciiToStr128(info.shortTitle, "Reset");
            info.stepCount = 3;
            info.defaultNormalizedValue = 0.0;
            info.flags = kIsList; // Not automated by default
            break;
    }
    return kResultOk;
}

tresult SURF_VST3_API SurfPluginComponent::getParamStringByValue(ParamID id, ParamValue valueNormalized, String128 string) {
    char buf[64]{};
    switch (id) {
        case kParamMasterGain:
            std::snprintf(buf, sizeof(buf), "%.1f dB", masterGainNormToDb(valueNormalized));
            break;
        case kParamModeLock: {
            static constexpr const char* kNames[4] = { "Auto", "Lock GM", "Lock GS", "Lock XG" };
            copyAsciiToStr128(string, kNames[static_cast<int>(modeLockNormToEnum(valueNormalized))]);
            return kResultOk;
        }
        case kParamMaxPolyphony:
            std::snprintf(buf, sizeof(buf), "%u", polyphonyNormToPlain(valueNormalized));
            break;
        case kParamFxBypass:
            copyAsciiToStr128(string, valueNormalized >= 0.5 ? "Bypass" : "Active");
            return kResultOk;
        case kParamLimiterEnable:
            copyAsciiToStr128(string, valueNormalized >= 0.5 ? "On" : "Off");
            return kResultOk;
        case kParamMasterEqLow:
        case kParamMasterEqHigh:
            std::snprintf(buf, sizeof(buf), "%+.1f dB", eqNormToDb(valueNormalized));
            break;
        case kParamInterpMode:
            copyAsciiToStr128(string, valueNormalized >= 0.5 ? "Cubic" : "Linear");
            return kResultOk;
        case kParamChecksumPolicy:
            copyAsciiToStr128(string, valueNormalized >= 0.5 ? "Strict" : "Permissive");
            return kResultOk;
        case kParamManualReset: {
            static constexpr const char* kResets[4] = { "Idle", "GM On", "GS Reset", "XG On" };
            int idx = std::clamp<int>(static_cast<int>(std::llround(valueNormalized * 3.0)), 0, 3);
            copyAsciiToStr128(string, kResets[idx]);
            return kResultOk;
        }
        default:
            return kInvalidArgument;
    }
    copyAsciiToStr128(string, buf);
    return kResultOk;
}

tresult SURF_VST3_API SurfPluginComponent::getParamValueByString(ParamID /*id*/, TChar* /*string*/, ParamValue& /*valueNormalized*/) {
    return kNotImplemented;
}

ParamValue SURF_VST3_API SurfPluginComponent::normalizedParamToPlain(ParamID id, ParamValue valueNormalized) {
    switch (id) {
        case kParamMasterGain:   return masterGainNormToDb(valueNormalized);
        case kParamModeLock:     return static_cast<double>(static_cast<int>(modeLockNormToEnum(valueNormalized)));
        case kParamMaxPolyphony: return static_cast<double>(polyphonyNormToPlain(valueNormalized));
        case kParamMasterEqLow:
        case kParamMasterEqHigh: return eqNormToDb(valueNormalized);
        default:                 return std::clamp(valueNormalized, 0.0, 1.0);
    }
}

ParamValue SURF_VST3_API SurfPluginComponent::plainParamToNormalized(ParamID id, ParamValue plainValue) {
    switch (id) {
        case kParamMasterGain:   return masterGainDbToNorm(plainValue);
        case kParamModeLock:     return modeLockEnumToNorm(static_cast<ModeLock>(std::clamp<int>(static_cast<int>(plainValue), 0, 3)));
        case kParamMaxPolyphony: return polyphonyPlainToNorm(static_cast<uint32_t>(std::clamp<int>(static_cast<int>(plainValue), 16, 256)));
        case kParamMasterEqLow:
        case kParamMasterEqHigh: return eqDbToNorm(plainValue);
        default:                 return std::clamp(plainValue, 0.0, 1.0);
    }
}

ParamValue SURF_VST3_API SurfPluginComponent::getParamNormalized(ParamID id) {
    if (id < kCoreParamCount) {
        return coreParams_[id].load(std::memory_order_relaxed);
    }
    return 0.0;
}

tresult SURF_VST3_API SurfPluginComponent::setParamNormalized(ParamID id, ParamValue value) {
    if (id < kCoreParamCount || isMidiParamId(id) ||
        (id >= kChMuteParamBase && id < kChMuteParamBase + 16u) ||
        (id >= kChSoloParamBase && id < kChSoloParamBase + 16u)) {
        if (isMidiParamId(id)) {
            const uint32_t rel = id - kMidiParamBase;
            applyMidiParamRT(static_cast<uint8_t>(rel / kMidiParamStride),
                             static_cast<uint16_t>(rel % kMidiParamStride), value);
        } else {
            applyCoreParamRT(id, value);
        }
        return kResultOk;
    }
    return kInvalidArgument;
}

tresult SURF_VST3_API SurfPluginComponent::setComponentHandler(IComponentHandler* handler) {
    if (componentHandler_) componentHandler_->release();
    componentHandler_ = handler;
    if (componentHandler_) componentHandler_->addRef();
    return kResultOk;
}

IPlugView* SURF_VST3_API SurfPluginComponent::createView(FIDString name) {
    if (!name || std::strcmp(name, kVstViewTypeEditor) != 0) return nullptr;
    ViewFactoryFn fn = gViewFactory.load(std::memory_order_acquire);
    if (!fn) return nullptr;
    return fn(static_cast<ISurfInspector*>(this), static_cast<IEditController*>(this));
}

// --- IMidiMapping ---

tresult SURF_VST3_API SurfPluginComponent::getMidiControllerAssignment(int32 busIndex, int16 channel,
                                                                       CtrlNumber midiControllerNumber,
                                                                       ParamID& id) {
    if (busIndex != 0 || channel < 0 || channel >= 16) return kResultFalse;
    if (midiControllerNumber < 0 || midiControllerNumber > static_cast<CtrlNumber>(kMidiCtrlProgramChg)) {
        return kResultFalse;
    }
    id = makeMidiParamId(static_cast<uint8_t>(channel), static_cast<uint16_t>(midiControllerNumber));
    return kResultOk;
}

// --- ISurfInspector ---

MidiStandard SURF_VST3_API SurfPluginComponent::getActiveStandard() const noexcept {
    return pipeline_.router().activeStandard();
}

uint32_t SURF_VST3_API SurfPluginComponent::getActiveVoiceCount() const noexcept {
    return pipeline_.engine().activeVoiceCount();
}

LcdSnapshot SURF_VST3_API SurfPluginComponent::getLcdSnapshot() const noexcept {
    return pipeline_.lcd().snapshot();
}

ChannelState SURF_VST3_API SurfPluginComponent::getChannelState(uint8_t ch) const noexcept {
    return pipeline_.engine().channelState(ch);
}

SystemEffectState SURF_VST3_API SurfPluginComponent::getEffectState() const noexcept {
    return pipeline_.router().effectState();
}

MasterMeters SURF_VST3_API SurfPluginComponent::getMasterMeters() const noexcept {
    return pipeline_.masterMeters();
}

ProtocolStats SURF_VST3_API SurfPluginComponent::getProtocolStats() const noexcept {
    return pipeline_.router().stats();
}

tresult SURF_VST3_API SurfPluginComponent::loadSoundFontPath(const char* utf8Path) noexcept {
    if (!utf8Path || utf8Path[0] == '\0') return kInvalidArgument;
    try {
        auto st = pipeline_.loadSoundFontFile(utf8Path);
        if (!st.ok()) return kResultFalse;
        state_.sf2Path = st.loadedPath;
        return kResultOk;
    } catch (...) {
        return kInternalError;
    }
}

tresult SURF_VST3_API SurfPluginComponent::getLoadedSoundFontPath(char* outBuf, uint32_t cap) const noexcept {
    try {
        std::string p = pipeline_.engine().activeBankPath();
        copyCStrSafe(outBuf, cap, p.c_str());
        return kResultOk;
    } catch (...) {
        return kInternalError;
    }
}

tresult SURF_VST3_API SurfPluginComponent::getLoadedSoundFontName(char* outBuf, uint32_t cap) const noexcept {
    try {
        std::string n = pipeline_.engine().activeBankName();
        copyCStrSafe(outBuf, cap, n.c_str());
        return kResultOk;
    } catch (...) {
        return kInternalError;
    }
}

tresult SURF_VST3_API SurfPluginComponent::getChannelPresetName(uint8_t ch, char* outBuf, uint32_t cap) const noexcept {
    copyCStrSafe(outBuf, cap, pipeline_.engine().channelPresetName(ch));
    return kResultOk;
}

void SURF_VST3_API SurfPluginComponent::triggerManualReset(MidiStandard stdMode) noexcept {
    pendingReset_.store(static_cast<int>(stdMode), std::memory_order_release);
}

void SURF_VST3_API SurfPluginComponent::getChannelBankProgram(uint8_t ch, uint8_t* bankMsb, uint8_t* bankLsb, uint8_t* program) const noexcept {
    if (!bankMsb || !bankLsb || !program) return;
    const ChannelState st = pipeline_.engine().channelState(static_cast<uint8_t>(ch & 0x0Fu));
    *bankMsb = st.bankMsb;
    *bankLsb = st.bankLsb;
    *program = st.program;
}

void SURF_VST3_API SurfPluginComponent::setChannelMuteSolo(uint8_t ch, bool mute, bool solo) noexcept {
    pipeline_.engine().setChannelMute(ch, mute);
    pipeline_.engine().setChannelSolo(ch, solo);
}

// ============================================================================
// SurfPluginFactory
// ============================================================================

tresult SURF_VST3_API SurfPluginFactory::queryInterface(const TUID _iid, void** obj) {
    if (!obj) return kInvalidArgument;
    *obj = nullptr;
    if (uidEqual(_iid, FUnknown::iid) ||
        uidEqual(_iid, IPluginFactory::iid) ||
        uidEqual(_iid, IPluginFactory2::iid) ||
        uidEqual(_iid, IPluginFactory3::iid)) {
        *obj = static_cast<IPluginFactory3*>(this);
        addRef();
        return kResultOk;
    }
    return kNoInterface;
}

uint32 SURF_VST3_API SurfPluginFactory::addRef() {
    return refCount_.fetch_add(1, std::memory_order_relaxed) + 1;
}

uint32 SURF_VST3_API SurfPluginFactory::release() {
    const uint32_t prev = refCount_.fetch_sub(1, std::memory_order_acq_rel);
    if (prev == 1) {
        delete this;
        return 0;
    }
    return prev - 1;
}

tresult SURF_VST3_API SurfPluginFactory::getFactoryInfo(PFactoryInfo* info) {
    if (!info) return kInvalidArgument;
    std::memset(info, 0, sizeof(*info));
    copyAscii8(info->vendor, sizeof(info->vendor), "SURFGM_R1");
    copyAscii8(info->url, sizeof(info->url), "https://github.com/antarcticlion");
    copyAscii8(info->email, sizeof(info->email), "info@surfgm.local");
    info->flags = PFactoryInfo::kUnicode;
    return kResultOk;
}

int32 SURF_VST3_API SurfPluginFactory::countClasses() {
    return 1;
}

tresult SURF_VST3_API SurfPluginFactory::getClassInfo(int32 index, PClassInfo* info) {
    if (index != 0 || !info) return kInvalidArgument;
    std::memset(info, 0, sizeof(*info));
    std::memcpy(info->cid, kSurfProcessorUID, 16);
    info->cardinality = PClassInfo::kManyInstances;
    copyAscii8(info->category, sizeof(info->category), kVstAudioEffectClass);
    copyAscii8(info->name, sizeof(info->name), "Surface (SURFGM_R1)");
    return kResultOk;
}

tresult SURF_VST3_API SurfPluginFactory::getClassInfo2(int32 index, PClassInfo2* info) {
    if (index != 0 || !info) return kInvalidArgument;
    std::memset(info, 0, sizeof(*info));
    std::memcpy(info->cid, kSurfProcessorUID, 16);
    info->cardinality = PClassInfo::kManyInstances;
    copyAscii8(info->category, sizeof(info->category), kVstAudioEffectClass);
    copyAscii8(info->name, sizeof(info->name), "Surface (SURFGM_R1)");
    info->classFlags = 0;
    copyAscii8(info->subCategories, sizeof(info->subCategories), "Instrument|Synth");
    copyAscii8(info->vendor, sizeof(info->vendor), "SURFGM_R1");
    copyAscii8(info->version, sizeof(info->version), "1.0.0");
    copyAscii8(info->sdkVersion, sizeof(info->sdkVersion), "VST 3.7.8");
    return kResultOk;
}

tresult SURF_VST3_API SurfPluginFactory::getClassInfoUnicode(int32 index, PClassInfoW* info) {
    if (index != 0 || !info) return kInvalidArgument;
    std::memset(info, 0, sizeof(*info));
    std::memcpy(info->cid, kSurfProcessorUID, 16);
    info->cardinality = PClassInfo::kManyInstances;
    copyAscii8(info->category, sizeof(info->category), kVstAudioEffectClass);
    copyAscii16(info->name, 64, "Surface (SURFGM_R1)");
    info->classFlags = 0;
    copyAscii8(info->subCategories, sizeof(info->subCategories), "Instrument|Synth");
    copyAscii16(info->vendor, 64, "SURFGM_R1");
    copyAscii16(info->version, 64, "1.0.0");
    copyAscii16(info->sdkVersion, 64, "VST 3.7.8");
    return kResultOk;
}

tresult SURF_VST3_API SurfPluginFactory::setHostContext(FUnknown* /*context*/) {
    return kResultOk;
}

tresult SURF_VST3_API SurfPluginFactory::createInstance(FIDString cid, FIDString _iid, void** obj) {
    if (!cid || !_iid || !obj) return kInvalidArgument;
    *obj = nullptr;
    if (std::memcmp(cid, kSurfProcessorUID, 16) != 0) {
        return kNoInterface;
    }
    auto* comp = new SurfPluginComponent();
    tresult r = comp->queryInterface(reinterpret_cast<const int8*>(_iid), obj);
    comp->release(); // transfer ownership to caller if queryInterface succeeded
    return r;
}

} // namespace surfgm::vst3

// ============================================================================
// Exported Platform VST3 Entry Points
// ============================================================================

SURF_VST3_EXPORT surfgm::vst3::IPluginFactory* SURF_VST3_API GetPluginFactory() {
    return new surfgm::vst3::SurfPluginFactory();
}

#if defined(_WIN32)
SURF_VST3_EXPORT bool InitDll() { return true; }
SURF_VST3_EXPORT bool ExitDll() { return true; }
#else
SURF_VST3_EXPORT bool ModuleEntry(void* /*sharedLibraryHandle*/) { return true; }
SURF_VST3_EXPORT bool ModuleExit() { return true; }
#endif
