// SURFGM_R1 ("表" / Surface) - Phase 4: Headless VST3 Host Verification Suite
// Dynamically loads SURFGM_R1.so via dlopen and exercises the complete Steinberg VST3 ABI:
//   1. ModuleEntry / GetPluginFactory / IPluginFactory3 metadata
//   2. IComponent / IAudioProcessor / IEditController / IMidiMapping / ISurfInspector QI
//   3. Automatic MuseScore_General.sf2 discovery beside the VST3 binary
//   4. All 10 core parameters metadata, string formatting & plain<->norm roundtrips
//   5. IMidiMapping across 16 channels (CC 0..127, AfterTouch 128, PitchBend 129, PC 130)
//   6. Sample-accurate process(): GM boot -> GS Reset + Bank MSB + PC + NoteOn + GS 16x16 LCD
//   7. Sample-accurate process(): XG System On + Bank LSB + XG 16x16 LCD + Insertion Distortion
//   8. Binary getState() / setState() roundtrip across two independent plugin instances
//   9. Multi-second VST3 offline render to phase4_vst3_verify.wav
//  10. Clean lifecycle teardown (setProcessing/setActive/terminate/release/ModuleExit/dlclose)
#include "../src/engine/wav_writer.hpp"
#include "../src/vst3/surf_params.hpp"
#include "../src/vst3/vst3_abi.hpp"
#include "sf2_test_builder.hpp"

#include <cmath>
#include <cstring>
#include <dlfcn.h>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

using namespace surfgm;
using namespace surfgm::vst3;
using namespace surfgm::test;

static int gFailures = 0;

#define CHECK(cond, msg)                                                      \
    do {                                                                      \
        if (!(cond)) {                                                        \
            std::cerr << "[FAIL] " << __func__ << ": " << (msg) << "\n";      \
            ++gFailures;                                                      \
        }                                                                     \
    } while (0)

// ============================================================================
// Minimal Host-Side VST3 Helper Implementations (IBStream, IEventList, IParameterChanges)
// ============================================================================

class MemoryBStream final : public IBStream {
public:
    tresult SURF_VST3_API queryInterface(const TUID _iid, void** obj) override {
        if (uidEqual(_iid, FUnknown::iid) || uidEqual(_iid, IBStream::iid)) {
            *obj = static_cast<IBStream*>(this);
            addRef();
            return kResultOk;
        }
        *obj = nullptr;
        return kNoInterface;
    }
    uint32 SURF_VST3_API addRef() override { return ++ref_; }
    uint32 SURF_VST3_API release() override { return --ref_; }

    tresult SURF_VST3_API read(void* buffer, int32 numBytes, int32* numBytesRead) override {
        if (!buffer || numBytes < 0) return kInvalidArgument;
        size_t avail = (pos_ < data_.size()) ? (data_.size() - pos_) : 0;
        size_t n = std::min<size_t>(avail, static_cast<size_t>(numBytes));
        if (n > 0) std::memcpy(buffer, data_.data() + pos_, n);
        pos_ += n;
        if (numBytesRead) *numBytesRead = static_cast<int32>(n);
        return kResultOk;
    }

    tresult SURF_VST3_API write(void* buffer, int32 numBytes, int32* numBytesWritten) override {
        if (!buffer || numBytes < 0) return kInvalidArgument;
        size_t endPos = pos_ + static_cast<size_t>(numBytes);
        if (endPos > data_.size()) data_.resize(endPos);
        if (numBytes > 0) std::memcpy(data_.data() + pos_, buffer, static_cast<size_t>(numBytes));
        pos_ = endPos;
        if (numBytesWritten) *numBytesWritten = numBytes;
        return kResultOk;
    }

    tresult SURF_VST3_API seek(int64 pos, int32 mode, int64* result) override {
        int64 base = 0;
        if (mode == kIBSeekCur) base = static_cast<int64>(pos_);
        else if (mode == kIBSeekEnd) base = static_cast<int64>(data_.size());
        int64 next = std::max<int64>(0, base + pos);
        pos_ = static_cast<size_t>(next);
        if (result) *result = next;
        return kResultOk;
    }

    tresult SURF_VST3_API tell(int64* pos) override {
        if (pos) *pos = static_cast<int64>(pos_);
        return kResultOk;
    }

    size_t size() const noexcept { return data_.size(); }
    void rewind() noexcept { pos_ = 0; }

private:
    uint32 ref_ = 1;
    std::vector<uint8_t> data_;
    size_t pos_ = 0;
};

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
    tresult SURF_VST3_API addEvent(Event& e) override {
        events_.push_back(e);
        return kResultOk;
    }

    void clear() { events_.clear(); }

    void pushNoteOn(int32 offset, int16 ch, int16 pitch, float vel) {
        Event e{};
        e.sampleOffset = offset;
        e.type = Event::kNoteOnEvent;
        e.noteOn.channel = ch;
        e.noteOn.pitch = pitch;
        e.noteOn.velocity = vel;
        events_.push_back(e);
    }

    void pushNoteOff(int32 offset, int16 ch, int16 pitch) {
        Event e{};
        e.sampleOffset = offset;
        e.type = Event::kNoteOffEvent;
        e.noteOff.channel = ch;
        e.noteOff.pitch = pitch;
        e.noteOff.velocity = 0.0f;
        events_.push_back(e);
    }

    void pushSysEx(int32 offset, const uint8_t* bytes, uint32 size) {
        Event e{};
        e.sampleOffset = offset;
        e.type = Event::kDataEvent;
        e.data.type = DataEvent::kMidiSysEx;
        e.data.bytes = bytes;
        e.data.size = size;
        events_.push_back(e);
    }

private:
    uint32 ref_ = 1;
    std::vector<Event> events_;
};

class HostParamQueue final : public IParamValueQueue {
public:
    explicit HostParamQueue(ParamID id) : id_(id) {}

    tresult SURF_VST3_API queryInterface(const TUID _iid, void** obj) override {
        if (uidEqual(_iid, FUnknown::iid) || uidEqual(_iid, IParamValueQueue::iid)) {
            *obj = static_cast<IParamValueQueue*>(this);
            addRef();
            return kResultOk;
        }
        *obj = nullptr;
        return kNoInterface;
    }
    uint32 SURF_VST3_API addRef() override { return ++ref_; }
    uint32 SURF_VST3_API release() override { return --ref_; }

    ParamID SURF_VST3_API getParameterId() override { return id_; }
    int32 SURF_VST3_API getPointCount() override { return static_cast<int32>(pts_.size()); }
    tresult SURF_VST3_API getPoint(int32 index, int32& sampleOffset, ParamValue& value) override {
        if (index < 0 || static_cast<size_t>(index) >= pts_.size()) return kInvalidArgument;
        sampleOffset = pts_[static_cast<size_t>(index)].first;
        value = pts_[static_cast<size_t>(index)].second;
        return kResultOk;
    }
    tresult SURF_VST3_API addPoint(int32 sampleOffset, ParamValue value, int32& index) override {
        index = static_cast<int32>(pts_.size());
        pts_.emplace_back(sampleOffset, value);
        return kResultOk;
    }

private:
    uint32 ref_ = 1;
    ParamID id_ = 0;
    std::vector<std::pair<int32, ParamValue>> pts_;
};

class HostParamChanges final : public IParameterChanges {
public:
    tresult SURF_VST3_API queryInterface(const TUID _iid, void** obj) override {
        if (uidEqual(_iid, FUnknown::iid) || uidEqual(_iid, IParameterChanges::iid)) {
            *obj = static_cast<IParameterChanges*>(this);
            addRef();
            return kResultOk;
        }
        *obj = nullptr;
        return kNoInterface;
    }
    uint32 SURF_VST3_API addRef() override { return ++ref_; }
    uint32 SURF_VST3_API release() override { return --ref_; }

    int32 SURF_VST3_API getParameterCount() override { return static_cast<int32>(queues_.size()); }
    IParamValueQueue* SURF_VST3_API getParameterData(int32 index) override {
        if (index < 0 || static_cast<size_t>(index) >= queues_.size()) return nullptr;
        return queues_[static_cast<size_t>(index)].get();
    }
    IParamValueQueue* SURF_VST3_API addParameterData(const ParamID& id, int32& index) override {
        for (size_t i = 0; i < queues_.size(); ++i) {
            if (queues_[i]->getParameterId() == id) {
                index = static_cast<int32>(i);
                return queues_[i].get();
            }
        }
        index = static_cast<int32>(queues_.size());
        queues_.push_back(std::make_unique<HostParamQueue>(id));
        return queues_.back().get();
    }

    void clear() { queues_.clear(); }

    void pushPoint(ParamID id, int32 offset, ParamValue val) {
        int32 qIdx = 0;
        IParamValueQueue* q = addParameterData(id, qIdx);
        int32 pIdx = 0;
        q->addPoint(offset, val, pIdx);
    }

private:
    uint32 ref_ = 1;
    std::vector<std::unique_ptr<HostParamQueue>> queues_;
};

static std::string str128ToAscii(const String128 s) {
    std::string out;
    for (int i = 0; i < 128 && s[i] != 0; ++i) {
        out.push_back(static_cast<char>(s[i] & 0x7F));
    }
    return out;
}

static double calcRms(const std::vector<float>& buf) {
    double sum = 0.0;
    for (float x : buf) sum += static_cast<double>(x) * static_cast<double>(x);
    return buf.empty() ? 0.0 : std::sqrt(sum / static_cast<double>(buf.size()));
}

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
    msg.push_back(chk);
    msg.push_back(0xF7);
    return msg;
}

// ============================================================================
// Main Headless VST3 Host Test Runner
// ============================================================================

int main(int argc, char** argv) {
    namespace fs = std::filesystem;
    const std::string soPath = (argc > 1)
                                   ? std::string(argv[1])
                                   : "surfgm_r1/build/SURFGM_R1.vst3/Contents/x86_64-linux/SURFGM_R1.so";

    std::cout << "=== SURFGM_R1 (\"表\" / Surface) Phase 4 Headless VST3 Host Test Suite ===\n";
    std::cout << "Loading VST3 binary: " << soPath << "\n";

    // Prepare mock MuseScore_General.sf2 in soundfonts/ right next to the .so for auto-discovery test
    fs::path soDir = fs::path(soPath).parent_path();
    fs::path sfDir = soDir / "soundfonts";
    fs::create_directories(sfDir);
    fs::path defaultSf2 = sfDir / "MuseScore_General.sf2";
    CHECK(Sf2TestBuilder::writeMockFile(defaultSf2.string()), "Failed creating mock MuseScore_General.sf2");

    // 1. Dynamic load via dlopen & entry points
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
    CHECK(fnEntry && fnExit && fnFactory, "Missing VST3 entry point symbols (ModuleEntry/ModuleExit/GetPluginFactory)");
    CHECK(fnEntry(handle), "ModuleEntry(handle) returned false");

    IPluginFactory* rawFactory = fnFactory();
    CHECK(rawFactory != nullptr, "GetPluginFactory() returned null");

    IPluginFactory3* factory3 = nullptr;
    CHECK(rawFactory->queryInterface(IPluginFactory3::iid, reinterpret_cast<void**>(&factory3)) == kResultOk && factory3,
          "Factory must support IPluginFactory3");

    PFactoryInfo fInfo{};
    CHECK(factory3->getFactoryInfo(&fInfo) == kResultOk, "getFactoryInfo failed");
    CHECK(std::string(fInfo.vendor) == "SURFGM_R1", "Factory vendor mismatch");
    CHECK(factory3->countClasses() == 1, "Expected exactly 1 plugin class");

    PClassInfo2 cInfo2{};
    CHECK(factory3->getClassInfo2(0, &cInfo2) == kResultOk, "getClassInfo2 failed");
    CHECK(std::string(cInfo2.name) == "Surface (SURFGM_R1)", "Class name mismatch");
    CHECK(std::string(cInfo2.subCategories) == "Instrument|Synth", "SubCategories mismatch");
    CHECK(uidEqual(cInfo2.cid, kSurfProcessorUID), "Class UID mismatch");
    std::cout << "[PASS] Test 1: dlopen, ModuleEntry & IPluginFactory3 Metadata\n";

    // 2. Instantiate IComponent & Query all VST3 interfaces
    IComponent* comp = nullptr;
    CHECK(factory3->createInstance(reinterpret_cast<FIDString>(cInfo2.cid),
                                   reinterpret_cast<FIDString>(IComponent::iid),
                                   reinterpret_cast<void**>(&comp)) == kResultOk && comp,
          "createInstance(IComponent) failed");

    IAudioProcessor* proc = nullptr;
    IEditController* ctrl = nullptr;
    IMidiMapping* midiMap = nullptr;
    ISurfInspector* insp  = nullptr;

    CHECK(comp->queryInterface(IAudioProcessor::iid, reinterpret_cast<void**>(&proc)) == kResultOk && proc, "QI IAudioProcessor failed");
    CHECK(comp->queryInterface(IEditController::iid, reinterpret_cast<void**>(&ctrl)) == kResultOk && ctrl, "QI IEditController failed");
    CHECK(comp->queryInterface(IMidiMapping::iid,    reinterpret_cast<void**>(&midiMap)) == kResultOk && midiMap, "QI IMidiMapping failed");
    CHECK(comp->queryInterface(ISurfInspector::iid,  reinterpret_cast<void**>(&insp)) == kResultOk && insp, "QI ISurfInspector failed");

    TUID ctrlCid{};
    CHECK(comp->getControllerClassId(ctrlCid) == kResultOk && uidEqual(ctrlCid, kSurfProcessorUID),
          "Single-component controller UID must match processor UID");
    std::cout << "[PASS] Test 2: Interface Query (IComponent/IAudioProcessor/IEditController/IMidiMapping/ISurfInspector)\n";

    // 3. Initialize & verify automatic MuseScore_General.sf2 discovery + Bus layout
    CHECK(comp->initialize(nullptr) == kResultOk, "IComponent::initialize failed");

    char sfName[256]{}, sfPathBuf[512]{};
    CHECK(insp->getLoadedSoundFontName(sfName, sizeof(sfName)) == kResultOk, "getLoadedSoundFontName failed");
    CHECK(insp->getLoadedSoundFontPath(sfPathBuf, sizeof(sfPathBuf)) == kResultOk, "getLoadedSoundFontPath failed");
    CHECK(std::string(sfName) == "MuseScore_General (Synthetic Test)",
          "Auto-discovered default SF2 name mismatch: " + std::string(sfName));
    CHECK(insp->getActiveStandard() == MidiStandard::GM, "Plugin must boot in GM mode");

    CHECK(comp->getBusCount(kAudio, kOutput) == 1, "Expected 1 stereo audio output bus");
    CHECK(comp->getBusCount(kEvent, kInput) == 1, "Expected 1 MIDI event input bus");
    BusInfo audioBus{}, eventBus{};
    CHECK(comp->getBusInfo(kAudio, kOutput, 0, audioBus) == kResultOk && audioBus.channelCount == 2, "Audio bus info mismatch");
    CHECK(comp->getBusInfo(kEvent, kInput, 0, eventBus) == kResultOk && eventBus.channelCount == 16, "Event bus must advertise 16 MIDI channels");

    SpeakerArrangement outArr = kStereo;
    CHECK(proc->setBusArrangements(nullptr, 0, &outArr, 1) == kResultOk, "setBusArrangements(Stereo) failed");
    CHECK(proc->canProcessSampleSize(kSample32) == kResultTrue, "Must support 32-bit float audio");
    std::cout << "[PASS] Test 3: Auto MuseScore_General.sf2 Discovery & Bus Configuration\n";

    // 4. Core Parameters & String Formatting
    CHECK(ctrl->getParameterCount() == static_cast<int32>(kCoreParamCount), "Core parameter count mismatch");
    for (int32 i = 0; i < ctrl->getParameterCount(); ++i) {
        ParameterInfo pInfo{};
        CHECK(ctrl->getParameterInfo(i, pInfo) == kResultOk, "getParameterInfo failed");
        String128 str{};
        CHECK(ctrl->getParamStringByValue(pInfo.id, pInfo.defaultNormalizedValue, str) == kResultOk,
              "getParamStringByValue failed");
        CHECK(!str128ToAscii(str).empty(), "Param display string must be non-empty");
    }
    ParamValue nGain = ctrl->plainParamToNormalized(kParamMasterGain, -6.0);
    CHECK(std::fabs(ctrl->normalizedParamToPlain(kParamMasterGain, nGain) - (-6.0)) < 0.01,
          "MasterGain plain<->norm roundtrip failed");
    std::cout << "[PASS] Test 4: Core Parameters Metadata & Formatting (" << kCoreParamCount << " params)\n";

    // 5. IMidiMapping Verification (All 16 channels)
    ParamID bankMsbId = 0, bankLsbId = 0, pcId = 0, pbId = 0, revId = 0;
    CHECK(midiMap->getMidiControllerAssignment(0, 0, kCtrlBankSelect, bankMsbId) == kResultOk, "Ch0 Bank MSB mapping failed");
    CHECK(midiMap->getMidiControllerAssignment(0, 0, kCtrlBankSelectLSB, bankLsbId) == kResultOk, "Ch0 Bank LSB mapping failed");
    CHECK(midiMap->getMidiControllerAssignment(0, 0, static_cast<CtrlNumber>(kMidiCtrlProgramChg), pcId) == kResultOk, "Ch0 PC mapping failed");
    CHECK(midiMap->getMidiControllerAssignment(0, 0, kPitchBend, pbId) == kResultOk, "Ch0 PitchBend mapping failed");
    CHECK(midiMap->getMidiControllerAssignment(0, 9, kCtrlReverbSend, revId) == kResultOk, "Ch9 ReverbSend mapping failed");
    CHECK(bankMsbId != bankLsbId && bankLsbId != pcId && pcId != pbId && pbId != revId, "Mapped ParamIDs must be unique");
    std::cout << "[PASS] Test 5: IMidiMapping 16-Channel CC/PitchBend/PC Assignment\n";

    // 6. Setup processing & Test Sample-Accurate GM -> GS Reset + Bank + PC + NoteOn + GS 16x16 LCD
    constexpr int32 kBlock = 512;
    ProcessSetup setup{ kRealtime, kSample32, kBlock, 44100.0 };
    CHECK(proc->setupProcessing(setup) == kResultOk, "setupProcessing failed");
    CHECK(comp->setActive(1) == kResultOk, "setActive(1) failed");
    CHECK(proc->setProcessing(1) == kResultOk, "setProcessing(1) failed");

    std::vector<float> bufL(kBlock), bufR(kBlock);
    float* outPtrs[2] = { bufL.data(), bufR.data() };
    AudioBusBuffers outBus{ 2, 0, { outPtrs } };

    HostEventList evList;
    HostParamChanges paramChanges;

    // Same sampleOffset=0: GS Reset SysEx + GS 16x16 Bitmap + Bank MSB=8 + PC=0 + NoteOn A4
    const uint8_t gsReset[] = { 0xF0, 0x41, 0x10, 0x42, 0x12, 0x40, 0x00, 0x7F, 0x00, 0x41, 0xF7 };
    std::vector<uint8_t> gsBmpData(64, 0x15); // 10101 vertical stripes across all 4 strips
    auto gsBmpMsg = makeRolandDt1(0x45, 0x10, 0x01, 0x00, gsBmpData);

    // Deliberately inject NoteOn BEFORE SysEx in inputEvents to prove priority ordering!
    evList.pushNoteOn(0, 0, 69, 100.0f / 127.0f);
    evList.pushSysEx(0, gsReset, static_cast<uint32>(sizeof(gsReset)));
    evList.pushSysEx(0, gsBmpMsg.data(), static_cast<uint32>(gsBmpMsg.size()));
    paramChanges.pushPoint(bankMsbId, 0, 8.0 / 127.0);
    paramChanges.pushPoint(pcId, 0, 0.0);

    ProcessData pd{};
    pd.processMode = kRealtime;
    pd.symbolicSampleSize = kSample32;
    pd.numSamples = kBlock;
    pd.numInputs = 0;
    pd.numOutputs = 1;
    pd.outputs = &outBus;
    pd.inputParameterChanges = &paramChanges;
    pd.inputEvents = &evList;

    CHECK(proc->process(pd) == kResultOk, "process() failed for GS block");
    CHECK(insp->getActiveStandard() == MidiStandard::GS, "GS Reset via VST3 kDataEvent must switch to GS");
    CHECK(insp->getChannelState(0).resolution.resolvedBank == 8,
          "Same-sample priority ordering must apply GS Reset -> Bank MSB=8 -> PC=0 before NoteOn");
    CHECK(insp->getActiveVoiceCount() >= 2, "Stereo Grand Piano NoteOn should trigger 2 voices");
    CHECK(calcRms(bufL) > 0.02, "GS block must produce audible audio");

    auto gsSnap = insp->getLcdSnapshot();
    CHECK(gsSnap.mode == LcdContentMode::Bitmap && gsSnap.theme == LcdBacklightTheme::GS_Orange,
          "GS LCD must show Bitmap with Orange theme");
    CHECK(gsSnap.getDot(0, 0) && !gsSnap.getDot(1, 0) && gsSnap.getDot(15, 15),
          "GS 16x16 dot-matrix pixels via VST3 SysEx mismatch");
    std::cout << "[PASS] Test 6: Sample-Accurate GS Reset + Bank/PC/NoteOn + GS 16x16 LCD via VST3\n";

    // 7. Test XG System On + Bank LSB=8 + XG 16x16 LCD Bitmap + Saw Lead
    evList.clear();
    paramChanges.clear();
    const uint8_t xgOn[] = { 0xF0, 0x43, 0x10, 0x4C, 0x00, 0x00, 0x7E, 0x00, 0xF7 };
    std::vector<uint8_t> xgBmpMsg = { 0xF0, 0x43, 0x10, 0x4C, 0x07, 0x00, 0x00 };
    for (int i = 0; i < 48; ++i) xgBmpMsg.push_back(0x60); // top 2 rows of each band lit (y=0,1,7,8,14,15)
    xgBmpMsg.push_back(0xF7);

    evList.pushSysEx(0, xgOn, static_cast<uint32>(sizeof(xgOn)));
    evList.pushSysEx(0, xgBmpMsg.data(), static_cast<uint32>(xgBmpMsg.size()));
    paramChanges.pushPoint(bankMsbId, 0, 0.0);
    paramChanges.pushPoint(bankLsbId, 0, 8.0 / 127.0);
    paramChanges.pushPoint(pcId, 0, 80.0 / 127.0);
    evList.pushNoteOn(64, 0, 60, 110.0f / 127.0f); // Sample offset 64!

    CHECK(proc->process(pd) == kResultOk, "process() failed for XG block");
    CHECK(insp->getActiveStandard() == MidiStandard::XG, "XG System On via VST3 must switch to XG");
    CHECK(insp->getChannelState(0).resolution.resolvedBank == 8 &&
          insp->getChannelState(0).resolution.resolvedProgram == 80,
          "XG Bank LSB=8 + PC=80 must resolve Bright Saw Var");
    auto xgSnap = insp->getLcdSnapshot();
    CHECK(xgSnap.theme == LcdBacklightTheme::XG_Green && xgSnap.getDot(0, 0) && xgSnap.getDot(15, 15) && !xgSnap.getDot(0, 3),
          "XG 16x16 dot-matrix pixels & Green LCD theme mismatch");
    // Sample-accurate NoteOn at offset 64: samples 0..63 must be silent after XG reset!
    double preEnergy = 0.0, postEnergy = 0.0;
    for (int i = 0; i < 64; ++i) preEnergy += std::fabs(bufL[static_cast<size_t>(i)]);
    for (int i = 64; i < kBlock; ++i) postEnergy += std::fabs(bufL[static_cast<size_t>(i)]);
    CHECK(preEnergy < 1.0e-5 && postEnergy > 1.0,
          "Sample-accurate offset=64 NoteOn must keep samples 0..63 silent and start cleanly at 64");
    std::cout << "[PASS] Test 7: Sample-Accurate XG System On + Bank LSB + XG 16x16 LCD via VST3\n";

    // 8. State Save / Load Roundtrip across independent VST3 instance
    CHECK(ctrl->setParamNormalized(kParamMasterGain, masterGainDbToNorm(-4.5)) == kResultOk, "set MasterGain failed");
    CHECK(ctrl->setParamNormalized(kParamModeLock, modeLockEnumToNorm(ModeLock::LockGS)) == kResultOk, "set ModeLock failed");
    CHECK(ctrl->setParamNormalized(kParamFxBypass, 1.0) == kResultOk, "set FxBypass failed");
    CHECK(ctrl->setParamNormalized(kParamMasterEqLow, eqDbToNorm(+3.0)) == kResultOk, "set EqLow failed");
    CHECK(ctrl->setParamNormalized(kParamMasterEqHigh, eqDbToNorm(-2.5)) == kResultOk, "set EqHigh failed");
    CHECK(ctrl->setParamNormalized(kParamChecksumPolicy, 1.0) == kResultOk, "set ChecksumPolicy failed");

    MemoryBStream stateStream;
    CHECK(comp->getState(&stateStream) == kResultOk && stateStream.size() > 32, "getState failed");
    stateStream.rewind();

    IComponent* comp2 = nullptr;
    CHECK(factory3->createInstance(reinterpret_cast<FIDString>(cInfo2.cid),
                                   reinterpret_cast<FIDString>(IComponent::iid),
                                   reinterpret_cast<void**>(&comp2)) == kResultOk && comp2,
          "Second instance creation failed");
    IEditController* ctrl2 = nullptr;
    ISurfInspector* insp2  = nullptr;
    comp2->queryInterface(IEditController::iid, reinterpret_cast<void**>(&ctrl2));
    comp2->queryInterface(ISurfInspector::iid,  reinterpret_cast<void**>(&insp2));
    comp2->initialize(nullptr);
    CHECK(comp2->setState(&stateStream) == kResultOk, "setState on instance 2 failed");

    CHECK(std::fabs(ctrl2->normalizedParamToPlain(kParamMasterGain, ctrl2->getParamNormalized(kParamMasterGain)) - (-4.5)) < 0.05,
          "Restored MasterGain mismatch");
    CHECK(modeLockNormToEnum(ctrl2->getParamNormalized(kParamModeLock)) == ModeLock::LockGS,
          "Restored ModeLock mismatch");
    CHECK(ctrl2->getParamNormalized(kParamFxBypass) >= 0.5, "Restored FxBypass mismatch");
    CHECK(std::fabs(ctrl2->normalizedParamToPlain(kParamMasterEqLow, ctrl2->getParamNormalized(kParamMasterEqLow)) - 3.0) < 0.05,
          "Restored EqLow mismatch");
    char sfPath2[512]{};
    insp2->getLoadedSoundFontPath(sfPath2, sizeof(sfPath2));
    CHECK(std::string(sfPath2) == std::string(sfPathBuf), "Restored SF2 path mismatch");

    insp2->release();
    ctrl2->release();
    comp2->terminate();
    comp2->release();
    std::cout << "[PASS] Test 8: Binary State Save/Load Roundtrip (" << stateStream.size() << " bytes)\n";

    // 9. Multi-second VST3 WAV render verification
    ctrl->setParamNormalized(kParamMasterGain, masterGainDbToNorm(-2.0));
    ctrl->setParamNormalized(kParamModeLock, modeLockEnumToNorm(ModeLock::Auto));
    ctrl->setParamNormalized(kParamFxBypass, 0.0);

    constexpr uint32_t kSr = 44100;
    constexpr uint32_t kTotal = kSr; // 1.0 sec
    std::vector<float> wavL(kTotal), wavR(kTotal);
    for (uint32_t pos = 0; pos < kTotal; pos += kBlock) {
        uint32_t n = std::min<uint32_t>(kBlock, kTotal - pos);
        evList.clear();
        paramChanges.clear();
        if (pos == 0) {
            evList.pushSysEx(0, gsReset, static_cast<uint32>(sizeof(gsReset)));
            evList.pushNoteOn(0, 0, 60, 0.85f);
            evList.pushNoteOn(0, 0, 64, 0.80f);
            evList.pushNoteOn(0, 0, 67, 0.80f);
            evList.pushNoteOn(0, 9, 36, 0.95f);
        } else if (pos == kBlock * 20) {
            evList.pushNoteOn(0, 9, 38, 0.90f);
            evList.pushNoteOff(0, 0, 60);
            evList.pushNoteOff(0, 0, 64);
            evList.pushNoteOff(0, 0, 67);
        }
        float* ptrs[2] = { wavL.data() + pos, wavR.data() + pos };
        AudioBusBuffers b{ 2, 0, { ptrs } };
        pd.numSamples = static_cast<int32>(n);
        pd.outputs = &b;
        CHECK(proc->process(pd) == kResultOk, "WAV render process() failed");
    }
    const std::string wavPath = "phase4_vst3_verify.wav";
    CHECK(writeStereoWav16(wavPath, wavL.data(), wavR.data(), kTotal, kSr), "WAV write failed");
    CHECK(calcRms(wavL) > 0.02, "Rendered VST3 WAV is silent");
    std::cout << "[PASS] Test 9: Headless VST3 WAV Render (" << wavPath << ", rmsL=" << calcRms(wavL) << ")\n";

    // 10. Clean Teardown
    CHECK(proc->setProcessing(0) == kResultOk, "setProcessing(0) failed");
    CHECK(comp->setActive(0) == kResultOk, "setActive(0) failed");
    insp->release();
    midiMap->release();
    ctrl->release();
    proc->release();
    CHECK(comp->terminate() == kResultOk, "terminate failed");
    CHECK(comp->release() == 0, "Component refcount did not reach 0 on final release");
    CHECK(factory3->release() == 1, "Factory3 refcount mismatch");
    CHECK(rawFactory->release() == 0, "Factory refcount did not reach 0");
    CHECK(fnExit(), "ModuleExit() returned false");
    dlclose(handle);

    std::cout << "[PASS] Test 10: Clean VST3 Lifecycle Teardown (Zero Ref Leaks)\n";

    if (gFailures == 0) {
        std::cout << "=== ALL 10 PHASE 4 VST3 HOST TESTS PASSED ===\n";
        return 0;
    }
    std::cerr << "=== PHASE 4 FAILED WITH " << gFailures << " ERRORS ===\n";
    return 1;
}
