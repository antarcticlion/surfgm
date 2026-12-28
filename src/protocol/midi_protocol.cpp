// SURFGM_R1 ("表" / Surface) - Phase 2: GM / GS / XG Protocol Router Implementation
// License: MIT
#include "midi_protocol.hpp"

#include <algorithm>
#include <cmath>

namespace surfgm {
namespace {

inline float ccSignedOffset(uint8_t val7, float scalePerStep) noexcept {
    return static_cast<float>(static_cast<int>(val7) - 64) * scalePerStep;
}

inline uint8_t expectedDataBytes(uint8_t status) noexcept {
    const uint8_t hi = status & 0xF0u;
    if (hi == 0xC0u || hi == 0xD0u) return 1;
    if (hi >= 0x80u && hi <= 0xE0u) return 2;
    if (status == 0xF1u || status == 0xF3u) return 1;
    if (status == 0xF2u) return 2;
    return 0;
}

} // namespace

MidiProtocolRouter::MidiProtocolRouter(SurfEngine& engine) : engine_(engine) {
    // Boot explicitly as a GM module
    resetToStandard(MidiStandard::GM);
}

uint8_t MidiProtocolRouter::computeRolandChecksum(const uint8_t* payload, size_t len) noexcept {
    uint32_t sum = 0;
    for (size_t i = 0; i < len; ++i) sum += (payload[i] & 0x7Fu);
    return static_cast<uint8_t>((128u - (sum & 0x7Fu)) & 0x7Fu);
}

bool MidiProtocolRouter::verifyRolandChecksum(const uint8_t* payloadWithChecksum, size_t len) noexcept {
    if (!payloadWithChecksum || len < 2) return false;
    uint32_t sum = 0;
    for (size_t i = 0; i < len; ++i) sum += (payloadWithChecksum[i] & 0x7Fu);
    return (sum & 0x7Fu) == 0;
}

uint8_t MidiProtocolRouter::gsPartToMidiChannel(uint8_t partIndex) noexcept {
    // Roland GS Part numbering in 40 1x xx:
    //   x=0 -> Part 10 (MIDI Ch10 -> 0-based index 9)
    //   x=1..9 -> Part 1..9 (0-based index 0..8)
    //   x=10..15 -> Part 11..16 (0-based index 10..15)
    partIndex &= 0x0Fu;
    if (partIndex == 0) return 9;
    if (partIndex <= 9) return static_cast<uint8_t>(partIndex - 1);
    return partIndex;
}

void MidiProtocolRouter::setModeLock(ModeLock lock) noexcept {
    modeLock_ = lock;
    switch (lock) {
        case ModeLock::Auto:   break;
        case ModeLock::LockGM: engine_.setMidiStandard(MidiStandard::GM); break;
        case ModeLock::LockGS: engine_.setMidiStandard(MidiStandard::GS); break;
        case ModeLock::LockXG: engine_.setMidiStandard(MidiStandard::XG); break;
    }
}

void MidiProtocolRouter::resetToStandard(MidiStandard standard) noexcept {
    MidiStandard effective = standard;
    if (modeLock_ == ModeLock::LockGM) effective = MidiStandard::GM;
    else if (modeLock_ == ModeLock::LockGS) effective = MidiStandard::GS;
    else if (modeLock_ == ModeLock::LockXG) effective = MidiStandard::XG;

    engine_.resetAll(effective);
    effects_.reset();
    for (uint8_t ch = 0; ch < 16; ++ch) {
        chState_[ch].reset(ch);
    }
    lcd_.resetForStandard(effective);
}

void MidiProtocolRouter::applyMasterVolume(uint8_t val7Bit) noexcept {
    if (val7Bit == 0) {
        engine_.setMasterGainDb(-96.0f);
        return;
    }
    const float norm = static_cast<float>(val7Bit) / 127.0f;
    // Standard MIDI concave gain curve (40 * log10(norm))
    const float db = 40.0f * std::log10(norm);
    engine_.setMasterGainDb(db);
}

void MidiProtocolRouter::applyMasterTuneNibbles(uint8_t n0, uint8_t n1, uint8_t n2, uint8_t n3) noexcept {
    // 4-nibble unsigned 16-bit value centered at 0x0400 (1024), 0.1 cent per step
    const uint16_t raw = static_cast<uint16_t>(((n0 & 0x0Fu) << 12) |
                                               ((n1 & 0x0Fu) << 8) |
                                               ((n2 & 0x0Fu) << 4) |
                                               (n3 & 0x0Fu));
    const float cents = static_cast<float>(static_cast<int32_t>(raw) - 1024) * 0.1f;
    engine_.setMasterTuneCents(std::clamp(cents, -100.0f, 100.0f));
}

void MidiProtocolRouter::applyInsertionRouting() noexcept {
    for (uint8_t ch = 0; ch < 16; ++ch) {
        const bool isIns = effects_.variationIsInsertion && (effects_.insertionPart == static_cast<int8_t>(ch));
        engine_.setChannelInsertionEfx(ch, isIns);
    }
}

// ============================================================================
// Short MIDI Messages, CC, RPN, NRPN
// ============================================================================

void MidiProtocolRouter::processShortMessage(uint8_t status, uint8_t data1, uint8_t data2) noexcept {
    if (status < 0x80u || status >= 0xF0u) return;

    const uint8_t type = status & 0xF0u;
    const uint8_t ch   = status & 0x0Fu;
    data1 &= 0x7Fu;
    data2 &= 0x7Fu;

    switch (type) {
        case 0x80u: // Note Off
            engine_.noteOff(ch, data1);
            break;
        case 0x90u: // Note On
            if (data2 == 0) engine_.noteOff(ch, data1);
            else            engine_.noteOn(ch, data1, data2);
            break;
        case 0xB0u: // Control Change
            handleControlChange(ch, data1, data2);
            break;
        case 0xC0u: // Program Change
            engine_.setChannelProgram(ch, data1);
            break;
        case 0xE0u: { // Pitch Bend (14-bit, center 8192)
            const int32_t raw14 = (static_cast<int32_t>(data2) << 7) | static_cast<int32_t>(data1);
            const float norm = static_cast<float>(raw14 - 8192) / 8192.0f;
            engine_.setChannelPitchBend(ch, norm);
            break;
        }
        default:
            break;
    }
}

void MidiProtocolRouter::handleControlChange(uint8_t ch, uint8_t cc, uint8_t val) noexcept {
    ChannelParamTracker& st = chState_[ch];
    const MidiStandard stdMode = engine_.midiStandard();

    switch (cc) {
        case 0: // Bank Select MSB
            st.bankMsb = val;
            engine_.setChannelBankMsb(ch, val);
            // In XG mode, MSB=126/127 implicitly puts the channel into Drum mode on next PC
            if (stdMode == MidiStandard::XG && (val == 126 || val == 127)) {
                engine_.setChannelDrumMode(ch, true);
            } else if (stdMode == MidiStandard::XG && val < 126 && ch != 9) {
                engine_.setChannelDrumMode(ch, false);
            }
            break;

        case 32: // Bank Select LSB
            st.bankLsb = val;
            engine_.setChannelBankLsb(ch, val);
            break;

        case 1: // Modulation Wheel
            engine_.setChannelModWheel(ch, static_cast<float>(val) / 127.0f);
            break;

        case 6: // Data Entry MSB
            st.dataMsb = val;
            st.dataLsb = 0; // Standard MIDI resets LSB on MSB write
            applyDataEntry(ch);
            break;

        case 38: // Data Entry LSB
            st.dataLsb = val;
            applyDataEntry(ch);
            break;

        case 7: // Channel Volume
            engine_.setChannelVolume(ch, static_cast<float>(val) / 127.0f);
            break;

        case 10: // Pan (0=-1.0, 64=0.0, 127=+1.0)
            engine_.setChannelPan(ch, (val <= 64)
                                          ? (static_cast<float>(val) - 64.0f) / 64.0f
                                          : (static_cast<float>(val) - 64.0f) / 63.0f);
            break;

        case 11: // Expression
            engine_.setChannelExpression(ch, static_cast<float>(val) / 127.0f);
            break;

        case 64: // Hold 1 (Sustain)
            engine_.setChannelSustain(ch, val >= 64);
            break;

        case 66: // Sostenuto
            engine_.setChannelSostenuto(ch, val >= 64);
            break;

        case 67: // Soft Pedal
            engine_.setChannelSoftPedal(ch, val >= 64);
            break;

        case 71: // Sound Controller 2: Timbre / Harmonic Content (TVF Resonance)
            engine_.setChannelTvfResonanceOffset(ch, ccSignedOffset(val, 4.0f)); // +/-256 cB
            break;

        case 72: // Sound Controller 3: Release Time
            st.tvaReleaseTc = ccSignedOffset(val, 60.0f);
            engine_.setChannelTvaOffsets(ch, st.tvaAttackTc, st.tvaDecayTc, st.tvaReleaseTc);
            break;

        case 73: // Sound Controller 4: Attack Time
            st.tvaAttackTc = ccSignedOffset(val, 60.0f);
            engine_.setChannelTvaOffsets(ch, st.tvaAttackTc, st.tvaDecayTc, st.tvaReleaseTc);
            break;

        case 74: // Sound Controller 5: Brightness (TVF Cutoff)
            // Deepened mapping: +/-9600 cents (was +/-5760) so brightness
            // sweeps audibly close/open like the hardware TVF.
            engine_.setChannelTvfCutoffOffset(ch, ccSignedOffset(val, 150.0f)); // +/-9600 cents
            break;

        case 75: // Sound Controller 6: Decay Time
            st.tvaDecayTc = ccSignedOffset(val, 60.0f);
            engine_.setChannelTvaOffsets(ch, st.tvaAttackTc, st.tvaDecayTc, st.tvaReleaseTc);
            break;

        case 76: // Sound Controller 7: Vibrato Rate
            st.vibRateScale = std::pow(2.0f, ccSignedOffset(val, 1.0f / 32.0f));
            engine_.setChannelVibratoOffsets(ch, st.vibRateScale, st.vibDepthCents, st.vibDelaySec);
            break;

        case 77: // Sound Controller 8: Vibrato Depth
            st.vibDepthCents = ccSignedOffset(val, 4.0f);
            engine_.setChannelVibratoOffsets(ch, st.vibRateScale, st.vibDepthCents, st.vibDelaySec);
            break;

        case 78: // Sound Controller 9: Vibrato Delay
            st.vibDelaySec = ccSignedOffset(val, 0.03f);
            engine_.setChannelVibratoOffsets(ch, st.vibRateScale, st.vibDepthCents, st.vibDelaySec);
            break;

        case 91: // Reverb Send
            engine_.setChannelReverbSend(ch, static_cast<float>(val) / 127.0f);
            break;

        case 93: // Chorus Send
            engine_.setChannelChorusSend(ch, static_cast<float>(val) / 127.0f);
            break;

        case 94: // Variation / Celeste Send
            engine_.setChannelVariationSend(ch, static_cast<float>(val) / 127.0f);
            break;

        case 96: // Data Increment
            if (st.dataMsb < 127) ++st.dataMsb;
            applyDataEntry(ch);
            break;

        case 97: // Data Decrement
            if (st.dataMsb > 0) --st.dataMsb;
            applyDataEntry(ch);
            break;

        case 98: // NRPN LSB
            st.nrpnLsb = val;
            st.mode = (st.nrpnMsb == 127 && st.nrpnLsb == 127) ? ParamMode::None : ParamMode::NRPN;
            break;

        case 99: // NRPN MSB
            st.nrpnMsb = val;
            st.mode = (st.nrpnMsb == 127 && st.nrpnLsb == 127) ? ParamMode::None : ParamMode::NRPN;
            break;

        case 100: // RPN LSB
            st.rpnLsb = val;
            st.mode = (st.rpnMsb == 127 && st.rpnLsb == 127) ? ParamMode::None : ParamMode::RPN;
            break;

        case 101: // RPN MSB
            st.rpnMsb = val;
            st.mode = (st.rpnMsb == 127 && st.rpnLsb == 127) ? ParamMode::None : ParamMode::RPN;
            break;

        case 120: // All Sound Off
            engine_.allSoundOff(ch);
            break;

        case 121: // Reset All Controllers
            st.mode = ParamMode::None;
            st.rpnMsb = st.rpnLsb = 127;
            st.nrpnMsb = st.nrpnLsb = 127;
            st.tvaAttackTc = st.tvaDecayTc = st.tvaReleaseTc = 0.0f;
            st.vibRateScale = 1.0f;
            st.vibDepthCents = 0.0f;
            st.vibDelaySec = 0.0f;
            engine_.resetChannelControllers(ch);
            break;

        case 123: // All Notes Off
        case 124:
        case 125:
        case 126:
        case 127:
            engine_.allNotesOff(ch);
            break;

        default:
            break;
    }
}

void MidiProtocolRouter::applyDataEntry(uint8_t ch) noexcept {
    const ChannelParamTracker& st = chState_[ch];
    if (st.mode == ParamMode::RPN) {
        applyRpn(ch);
    } else if (st.mode == ParamMode::NRPN) {
        applyNrpn(ch);
    }
}

void MidiProtocolRouter::applyRpn(uint8_t ch) noexcept {
    ChannelParamTracker& st = chState_[ch];
    if (st.rpnMsb != 0) return;

    ++stats_.rpnChanges;
    switch (st.rpnLsb) {
        case 0: { // Pitch Bend Sensitivity (MSB = semitones, LSB = cents)
            const float semi = static_cast<float>(st.dataMsb) + static_cast<float>(st.dataLsb) * 0.01f;
            engine_.setChannelPitchBendRange(ch, semi);
            break;
        }
        case 1: { // Channel Fine Tuning (14-bit centered at 8192 -> +/-100 cents)
            const int32_t raw14 = (static_cast<int32_t>(st.dataMsb) << 7) | static_cast<int32_t>(st.dataLsb);
            st.fineTuneCents = (static_cast<float>(raw14 - 8192) / 8192.0f) * 100.0f;
            engine_.setChannelTuning(ch, st.coarseTune, st.fineTuneCents);
            break;
        }
        case 2: { // Channel Coarse Tuning (MSB centered at 64 -> +/-24 semitones)
            st.coarseTune = static_cast<int8_t>(std::clamp(static_cast<int>(st.dataMsb) - 64, -24, 24));
            engine_.setChannelTuning(ch, st.coarseTune, st.fineTuneCents);
            break;
        }
        case 5: { // Modulation Depth Range (MSB = semitones, LSB = 100/128 cents)
            const float cents = static_cast<float>(st.dataMsb) * 100.0f +
                                static_cast<float>(st.dataLsb) * (100.0f / 128.0f);
            engine_.setChannelModDepthRange(ch, cents);
            break;
        }
        default:
            break;
    }
}

void MidiProtocolRouter::applyNrpn(uint8_t ch) noexcept {
    ChannelParamTracker& st = chState_[ch];
    // In strict GM mode, ignore GS/XG NRPNs unless unlocked by GS/XG reset (or GS/XG lock)
    if (engine_.midiStandard() == MidiStandard::GM) return;

    ++stats_.nrpnChanges;
    const uint8_t msb = st.nrpnMsb;
    const uint8_t lsb = st.nrpnLsb;
    const uint8_t val = st.dataMsb;

    if (msb == 0x01u) {
        switch (lsb) {
            case 0x08u: // Vibrato Rate
                st.vibRateScale = std::pow(2.0f, ccSignedOffset(val, 1.0f / 32.0f));
                engine_.setChannelVibratoOffsets(ch, st.vibRateScale, st.vibDepthCents, st.vibDelaySec);
                break;
            case 0x09u: // Vibrato Depth
                st.vibDepthCents = ccSignedOffset(val, 4.0f);
                engine_.setChannelVibratoOffsets(ch, st.vibRateScale, st.vibDepthCents, st.vibDelaySec);
                break;
            case 0x0Au: // Vibrato Delay
                st.vibDelaySec = ccSignedOffset(val, 0.03f);
                engine_.setChannelVibratoOffsets(ch, st.vibRateScale, st.vibDepthCents, st.vibDelaySec);
                break;
            case 0x20u: // TVF Cutoff
                engine_.setChannelTvfCutoffOffset(ch, ccSignedOffset(val, 90.0f));
                break;
            case 0x21u: // TVF Resonance
                engine_.setChannelTvfResonanceOffset(ch, ccSignedOffset(val, 4.0f));
                break;
            case 0x63u: // TVA Attack
                st.tvaAttackTc = ccSignedOffset(val, 60.0f);
                engine_.setChannelTvaOffsets(ch, st.tvaAttackTc, st.tvaDecayTc, st.tvaReleaseTc);
                break;
            case 0x64u: // TVA Decay
                st.tvaDecayTc = ccSignedOffset(val, 60.0f);
                engine_.setChannelTvaOffsets(ch, st.tvaAttackTc, st.tvaDecayTc, st.tvaReleaseTc);
                break;
            case 0x66u: // TVA Release
                st.tvaReleaseTc = ccSignedOffset(val, 60.0f);
                engine_.setChannelTvaOffsets(ch, st.tvaAttackTc, st.tvaDecayTc, st.tvaReleaseTc);
                break;
            default:
                break;
        }
        return;
    }

    // Per-key drum NRPNs (GS / XG standard: lsb = drum key note number 0..127)
    DrumKeyParams& dk = engine_.drumKeyParams(lsb);
    switch (msb) {
        case 0x18u: // Drum Pitch Coarse
            dk.pitchCoarseSemitones = static_cast<int8_t>(std::clamp(static_cast<int>(val) - 64, -64, 63));
            break;
        case 0x1Au: // Drum TVA Level
            dk.level = static_cast<float>(val) / 127.0f;
            break;
        case 0x1Cu: // Drum Pan (0=random/center, 1..127 -> -63..+63)
            dk.pan = (val == 0) ? 0 : static_cast<int8_t>(static_cast<int>(val) - 64);
            break;
        case 0x1Du: // Drum Reverb Send
            dk.reverbSend = static_cast<float>(val) / 127.0f;
            break;
        case 0x1Eu: // Drum Chorus Send
            dk.chorusSend = static_cast<float>(val) / 127.0f;
            break;
        case 0x1Fu: // Drum Variation / Delay Send
            dk.variationSend = static_cast<float>(val) / 127.0f;
            break;
        case 0x14u: // XG Drum Filter Cutoff
            dk.tvfCutoffOffsetCents = ccSignedOffset(val, 90.0f);
            break;
        case 0x15u: // XG Drum Filter Resonance
            dk.tvfResonanceOffsetCb = ccSignedOffset(val, 4.0f);
            break;
        default:
            break;
    }
}

// ============================================================================
// SysEx Reassembly & Raw MIDI Stream Parser
// ============================================================================

void MidiProtocolRouter::processSysEx(const uint8_t* data, size_t size) noexcept {
    if (!data || size == 0) return;

    // Fast path: complete single-buffer SysEx (F0 ... F7) while not mid-reassembly
    if (!inSysEx_ && size >= 4 && data[0] == 0xF0u && data[size - 1] == 0xF7u) {
        bool hasInteriorSpecial = false;
        for (size_t i = 1; i + 1 < size; ++i) {
            if (data[i] >= 0x80u) { hasInteriorSpecial = true; break; }
        }
        if (!hasInteriorSpecial) {
            dispatchCompleteSysEx(data, size);
            return;
        }
    }

    // Reassembly path for split packets, concatenated packets, or interleaved RT bytes
    bool startedHere = false;
    for (size_t i = 0; i < size; ++i) {
        const uint8_t b = data[i];
        if (b >= 0xF8u) continue; // MIDI System Real-Time (ignore inside SysEx per MIDI 1.0)

        if (b == 0xF0u) {
            inSysEx_ = true;
            sysexOverflow_ = false;
            sysexLen_ = 0;
            sysexBuf_[sysexLen_++] = 0xF0u;
            startedHere = true;
        } else if (b == 0xF7u) {
            if (inSysEx_) {
                if (!sysexOverflow_ && sysexLen_ < kSysExBufferCapacity) {
                    sysexBuf_[sysexLen_++] = 0xF7u;
                    dispatchCompleteSysEx(sysexBuf_.data(), sysexLen_);
                }
                inSysEx_ = false;
                sysexOverflow_ = false;
                sysexLen_ = 0;
            }
        } else if (b >= 0x80u) {
            // Unexpected non-realtime status terminates incomplete SysEx
            inSysEx_ = false;
            sysexOverflow_ = false;
            sysexLen_ = 0;
        } else if (inSysEx_) {
            if (sysexLen_ < kSysExBufferCapacity - 1) {
                sysexBuf_[sysexLen_++] = b;
            } else {
                sysexOverflow_ = true;
            }
        }
    }

    if (inSysEx_ || !startedHere) {
        ++stats_.sysexSplitChunks;
    }
}

void MidiProtocolRouter::processRawMidiBytes(const uint8_t* data, size_t size) noexcept {
    if (!data || size == 0) return;

    for (size_t i = 0; i < size; ++i) {
        const uint8_t b = data[i];
        if (b >= 0xF8u) continue; // System Real-Time

        if (inSysEx_) {
            if (b == 0xF7u) {
                if (!sysexOverflow_ && sysexLen_ < kSysExBufferCapacity) {
                    sysexBuf_[sysexLen_++] = 0xF7u;
                    dispatchCompleteSysEx(sysexBuf_.data(), sysexLen_);
                }
                inSysEx_ = false;
                sysexOverflow_ = false;
                sysexLen_ = 0;
                continue;
            } else if (b == 0xF0u) {
                sysexLen_ = 0;
                sysexOverflow_ = false;
                sysexBuf_[sysexLen_++] = 0xF0u;
                continue;
            } else if (b < 0x80u) {
                if (sysexLen_ < kSysExBufferCapacity - 1) {
                    sysexBuf_[sysexLen_++] = b;
                } else {
                    sysexOverflow_ = true;
                }
                continue;
            } else {
                inSysEx_ = false;
                sysexLen_ = 0;
                sysexOverflow_ = false;
                // Fall through to handle new status byte
            }
        }

        if (b == 0xF0u) {
            inSysEx_ = true;
            sysexOverflow_ = false;
            sysexLen_ = 0;
            sysexBuf_[sysexLen_++] = 0xF0u;
            runningStatus_ = 0;
            rawDataCount_ = 0;
            continue;
        }

        if (b >= 0x80u) {
            if (b < 0xF0u) {
                runningStatus_ = b;
                rawDataCount_ = 0;
            } else {
                runningStatus_ = 0;
                rawDataCount_ = 0;
            }
            continue;
        }

        if (runningStatus_ != 0) {
            const uint8_t needed = expectedDataBytes(runningStatus_);
            if (needed > 0) {
                rawDataBytes_[rawDataCount_++] = b;
                if (rawDataCount_ >= needed) {
                    processShortMessage(runningStatus_, rawDataBytes_[0],
                                        (needed == 2) ? rawDataBytes_[1] : 0);
                    rawDataCount_ = 0;
                }
            }
        }
    }
}

// ============================================================================
// SysEx Dispatchers (Universal GM, Roland GS + Display, Yamaha XG + Display)
// ============================================================================

void MidiProtocolRouter::dispatchCompleteSysEx(const uint8_t* msg, size_t len) noexcept {
    if (!msg || len < 5 || msg[0] != 0xF0u || msg[len - 1] != 0xF7u) return;
    ++stats_.sysexProcessed;

    const uint8_t mfr = msg[1];
    if (mfr == 0x7Eu || mfr == 0x7Fu) {
        handleUniversalSysEx(msg, len);
    } else if (mfr == 0x41u) {
        handleRolandSysEx(msg, len);
    } else if (mfr == 0x43u) {
        handleYamahaXgSysEx(msg, len);
    }
}

void MidiProtocolRouter::handleUniversalSysEx(const uint8_t* msg, size_t len) noexcept {
    // Non-Real-Time Universal (0x7E): GM System On / Off / GM2 System On
    if (msg[1] == 0x7Eu && len >= 6) {
        // F0 7E <dev> 09 01 F7 -> GM System On
        if (msg[3] == 0x09u && msg[4] == 0x01u) {
            ++stats_.gmResets;
            resetToStandard(MidiStandard::GM);
            return;
        }
        // F0 7E <dev> 09 03 F7 -> GM2 System On (uses GS/GM2-aware bank resolution)
        if (msg[3] == 0x09u && msg[4] == 0x03u) {
            ++stats_.gmResets;
            resetToStandard(MidiStandard::GS);
            return;
        }
        // F0 7E <dev> 09 02 F7 -> GM System Off
        if (msg[3] == 0x09u && msg[4] == 0x02u) {
            resetToStandard(MidiStandard::GM);
            return;
        }
    }

    // Real-Time Universal (0x7F): Device Control
    if (msg[1] == 0x7Fu && len >= 8 && msg[3] == 0x04u) {
        if (msg[4] == 0x01u) {
            // Master Volume: F0 7F <dev> 04 01 <lsb> <msb> F7
            applyMasterVolume(msg[6] & 0x7Fu);
        } else if (msg[4] == 0x03u) {
            // Master Fine Tuning: 14-bit centered at 8192 (+/-100 cents)
            const int32_t raw14 = (static_cast<int32_t>(msg[6] & 0x7Fu) << 7) | (msg[5] & 0x7Fu);
            const float cents = (static_cast<float>(raw14 - 8192) / 8192.0f) * 100.0f;
            engine_.setMasterTuneCents(cents);
        }
    }
}

void MidiProtocolRouter::handleRolandSysEx(const uint8_t* msg, size_t len) noexcept {
    // Format: F0 41 <dev> <model> <cmd> <aa bb cc> <data...> <checksum> F7
    // Minimum length = 11 bytes (1 data byte + checksum)
    if (len < 11) return;
    const uint8_t model = msg[3];
    const uint8_t cmd   = msg[4];
    if (cmd != 0x12u) return; // Only DT1 (Data Set 1)

    // Verify Roland checksum over [addr..checksum] (bytes 5 .. len-2)
    const uint8_t* bodyWithSum = msg + 5;
    const size_t bodyWithSumLen = len - 6; // excludes F0..cmd (5) and trailing F7 (1)
    const bool sumOk = verifyRolandChecksum(bodyWithSum, bodyWithSumLen);
    if (!sumOk) {
        ++stats_.checksumWarnings;
        if (checksumPolicy_ == ChecksumPolicy::Strict) {
            ++stats_.checksumRejected;
            return;
        }
    }

    const uint8_t* addr       = msg + 5;
    const uint8_t* payload    = msg + 8;
    const size_t payloadLen   = (len >= 10) ? (len - 10) : 0; // excludes header(8), sum(1), F7(1)
    if (payloadLen == 0) return;

    if (model == 0x42u) {
        handleRolandGsParam(addr, payload, payloadLen);
    } else if (model == 0x45u) {
        handleRolandDisplay(addr, payload, payloadLen);
    }
}

void MidiProtocolRouter::handleRolandDisplay(const uint8_t* addr, const uint8_t* payload, size_t payloadLen) noexcept {
    // Roland SC-55 / SC-88 GS Display (Model ID 0x45):
    //   10 00 <offset> : Display Letter (up to 32 ASCII chars)
    //   10 <01..0A> <offset> : Display Bitmap Page 1..10 (up to 64 bytes -> 16x16 dots)
    //   10 20 00 <page> : Display Page Select
    if (addr[0] != 0x10u) return;

    const uint8_t mid = addr[1];
    const uint8_t low = addr[2];

    if (mid == 0x00u) {
        lcd_.writeGsLetter(low, payload, payloadLen);
    } else if (mid >= 0x01u && mid <= 0x0Au) {
        lcd_.writeGsBitmap(mid, low, payload, payloadLen);
    } else if (mid == 0x20u && low == 0x00u && payloadLen >= 1) {
        lcd_.selectGsPage(payload[0] & 0x7Fu);
    }
}

void MidiProtocolRouter::handleRolandGsParam(const uint8_t* addr, const uint8_t* payload, size_t payloadLen) noexcept {
    const uint8_t a0 = addr[0];
    const uint8_t a1 = addr[1];
    const uint8_t a2 = addr[2];

    // SC-88 System Mode Set: 00 00 7F <mode>
    if (a0 == 0x00u && a1 == 0x00u && a2 == 0x7Fu) {
        ++stats_.gsResets;
        resetToStandard(MidiStandard::GS);
        return;
    }

    // GS System Parameters: 40 00 xx
    if (a0 == 0x40u && a1 == 0x00u) {
        if (a2 == 0x7Fu && payload[0] == 0x00u) {
            // GS Reset!
            ++stats_.gsResets;
            resetToStandard(MidiStandard::GS);
            return;
        }
        if (a2 == 0x00u && payloadLen >= 4) {
            applyMasterTuneNibbles(payload[0], payload[1], payload[2], payload[3]);
            return;
        }
        if (a2 == 0x04u) {
            applyMasterVolume(payload[0] & 0x7Fu);
            return;
        }
        if (a2 == 0x05u) {
            // Master Key-Shift (40H = 0)
            const int8_t semi = static_cast<int8_t>(std::clamp(static_cast<int>(payload[0]) - 64, -24, 24));
            for (uint8_t ch = 0; ch < 16; ++ch) {
                chState_[ch].coarseTune = semi;
                engine_.setChannelTuning(ch, semi, chState_[ch].fineTuneCents);
            }
            return;
        }
    }

    // GS Reverb / Chorus System Effects: 40 01 xx
    if (a0 == 0x40u && a1 == 0x01u) {
        if (a2 == 0x30u) { // Reverb Macro (0..7)
            const uint8_t m = payload[0] & 0x07u;
            effects_.reverbMacro = static_cast<ReverbMacro>(m);
        } else if (a2 == 0x33u) { // Reverb Level
            effects_.reverbLevel = static_cast<float>(payload[0] & 0x7Fu) / 127.0f;
        } else if (a2 == 0x34u) { // Reverb Time
            effects_.reverbTime = static_cast<float>(payload[0] & 0x7Fu) / 127.0f;
        } else if (a2 == 0x38u) { // Chorus Macro (0..7)
            const uint8_t m = payload[0] & 0x07u;
            effects_.chorusMacro = static_cast<ChorusMacro>(m);
        } else if (a2 == 0x3Au) { // Chorus Level
            effects_.chorusLevel = static_cast<float>(payload[0] & 0x7Fu) / 127.0f;
        } else if (a2 == 0x3Bu) { // Chorus Feedback
            effects_.chorusFeedback = static_cast<float>(payload[0] & 0x7Fu) / 127.0f;
        } else if (a2 == 0x3Du) { // Chorus Rate
            effects_.chorusRate = static_cast<float>(payload[0] & 0x7Fu) / 127.0f;
        } else if (a2 == 0x3Eu) { // Chorus Depth
            effects_.chorusDepth = static_cast<float>(payload[0] & 0x7Fu) / 127.0f;
        }
        return;
    }

    // GS EFX (SC-88 Insertion Effect): 40 03 xx
    if (a0 == 0x40u && a1 == 0x03u) {
        if (a2 == 0x00u && payloadLen >= 2) {
            const uint8_t msb = payload[0] & 0x7Fu;
            const uint8_t lsb = payload[1] & 0x7Fu;
            if (msb == 0x00u && lsb == 0x00u) effects_.variationType = VariationEffectType::Thru;
            else if (msb == 0x01u && lsb == 0x10u) effects_.variationType = VariationEffectType::Overdrive;
            else if (msb == 0x01u && lsb == 0x11u) effects_.variationType = VariationEffectType::Distortion;
            else if (msb == 0x01u && lsb == 0x12u) effects_.variationType = VariationEffectType::Phaser;
            else if (msb == 0x01u && lsb == 0x13u) effects_.variationType = VariationEffectType::AutoWah;
            else if (msb == 0x01u && lsb == 0x14u) effects_.variationType = VariationEffectType::Rotary;
            else if (msb == 0x01u && lsb >= 0x40u) effects_.variationType = VariationEffectType::StereoDelay;
            else effects_.variationType = VariationEffectType::Chorus;
        }
        return;
    }

    // GS Patch Part Parameters: 40 1p xx
    if (a0 == 0x40u && (a1 & 0xF0u) == 0x10u) {
        const uint8_t ch = gsPartToMidiChannel(a1 & 0x0Fu);
        ChannelParamTracker& st = chState_[ch];
        const uint8_t val = payload[0] & 0x7Fu;

        switch (a2) {
            case 0x00u: // Tone Number (2 bytes: Bank MSB, PC)
                if (payloadLen >= 2) {
                    st.bankMsb = payload[0] & 0x7Fu;
                    engine_.setChannelBankMsb(ch, st.bankMsb);
                    engine_.setChannelProgram(ch, payload[1] & 0x7Fu);
                }
                break;
            case 0x15u: // USE FOR RHYTHM PART (0=OFF, 1=MAP1, 2=MAP2)
                engine_.setChannelDrumMode(ch, val != 0);
                break;
            case 0x16u: // Pitch Key Shift
                st.coarseTune = static_cast<int8_t>(std::clamp(static_cast<int>(val) - 64, -24, 24));
                engine_.setChannelTuning(ch, st.coarseTune, st.fineTuneCents);
                break;
            case 0x19u: // Part Level
                engine_.setChannelVolume(ch, static_cast<float>(val) / 127.0f);
                break;
            case 0x1Cu: // Part Pan
                engine_.setChannelPan(ch, (val <= 64)
                                              ? (static_cast<float>(val) - 64.0f) / 64.0f
                                              : (static_cast<float>(val) - 64.0f) / 63.0f);
                break;
            case 0x20u: // Vibrato Rate
                st.vibRateScale = std::pow(2.0f, ccSignedOffset(val, 1.0f / 32.0f));
                engine_.setChannelVibratoOffsets(ch, st.vibRateScale, st.vibDepthCents, st.vibDelaySec);
                break;
            case 0x21u: // Vibrato Depth
                st.vibDepthCents = ccSignedOffset(val, 4.0f);
                engine_.setChannelVibratoOffsets(ch, st.vibRateScale, st.vibDepthCents, st.vibDelaySec);
                break;
            case 0x22u: // TVF Cutoff
                engine_.setChannelTvfCutoffOffset(ch, ccSignedOffset(val, 90.0f));
                break;
            case 0x23u: // TVF Resonance
                engine_.setChannelTvfResonanceOffset(ch, ccSignedOffset(val, 4.0f));
                break;
            case 0x24u: // TVA Attack
                st.tvaAttackTc = ccSignedOffset(val, 60.0f);
                engine_.setChannelTvaOffsets(ch, st.tvaAttackTc, st.tvaDecayTc, st.tvaReleaseTc);
                break;
            case 0x25u: // TVA Decay
                st.tvaDecayTc = ccSignedOffset(val, 60.0f);
                engine_.setChannelTvaOffsets(ch, st.tvaAttackTc, st.tvaDecayTc, st.tvaReleaseTc);
                break;
            case 0x26u: // TVA Release
                st.tvaReleaseTc = ccSignedOffset(val, 60.0f);
                engine_.setChannelTvaOffsets(ch, st.tvaAttackTc, st.tvaDecayTc, st.tvaReleaseTc);
                break;
            case 0x27u: // Vibrato Delay
                st.vibDelaySec = ccSignedOffset(val, 0.03f);
                engine_.setChannelVibratoOffsets(ch, st.vibRateScale, st.vibDepthCents, st.vibDelaySec);
                break;
            case 0x40u: // Scale Tuning (12 bytes C..B, 40H=0 cents)
                for (size_t i = 0; i < std::min<size_t>(payloadLen, 12); ++i) {
                    engine_.setChannelScaleTuning(ch, static_cast<uint8_t>(i),
                                                  static_cast<float>(static_cast<int>(payload[i] & 0x7Fu) - 64));
                }
                break;
            default:
                break;
        }
        return;
    }

    // GS Part EFX On/Off: 40 4p 22 <0|1>
    if (a0 == 0x40u && (a1 & 0xF0u) == 0x40u && a2 == 0x22u) {
        const uint8_t ch = gsPartToMidiChannel(a1 & 0x0Fu);
        engine_.setChannelInsertionEfx(ch, (payload[0] & 0x7Fu) != 0);
        return;
    }

    // GS Drum Setup Parameters: 41 <map:0x00|0x10> <param> <note>
    // (Also handles 41 <1m> <param> <note> common map layout)
    if (a0 == 0x41u) {
        const uint8_t param = a1 & 0x0Fu;
        const uint8_t note  = a2 & 0x7Fu;
        const uint8_t val   = payload[0] & 0x7Fu;
        DrumKeyParams& dk = engine_.drumKeyParams(note);
        switch (param) {
            case 0x02u: // Play Note Number / Pitch
                dk.pitchCoarseSemitones = static_cast<int8_t>(std::clamp(static_cast<int>(val) - 64, -64, 63));
                break;
            case 0x03u: // Level
                dk.level = static_cast<float>(val) / 127.0f;
                break;
            case 0x05u: // Pan
                dk.pan = (val == 0) ? 0 : static_cast<int8_t>(static_cast<int>(val) - 64);
                break;
            case 0x06u: // Reverb Send
                dk.reverbSend = static_cast<float>(val) / 127.0f;
                break;
            case 0x07u: // Chorus Send
                dk.chorusSend = static_cast<float>(val) / 127.0f;
                break;
            case 0x08u: // Rx Note Off
                dk.rxNoteOff = (val != 0);
                break;
            default:
                break;
        }
    }
}

void MidiProtocolRouter::handleYamahaXgSysEx(const uint8_t* msg, size_t len) noexcept {
    // Yamaha XG Parameter Change: F0 43 1n 4C <ah am al> <data...> F7
    if (len < 9) return;
    if ((msg[2] & 0xF0u) != 0x10u) return; // Parameter Change command (1n)
    if (msg[3] != 0x4Cu) return;           // Model ID = 0x4C (XG)

    const uint8_t ah = msg[4];
    const uint8_t am = msg[5];
    const uint8_t al = msg[6];
    const uint8_t* payload = msg + 7;
    const size_t payloadLen = len - 8; // excludes header(7) + trailing F7(1)
    if (payloadLen == 0) return;

    // 1. XG System (00 00 xx)
    if (ah == 0x00u && am == 0x00u) {
        if ((al == 0x7Eu || al == 0x7Fu) && payload[0] == 0x00u) {
            // XG System On (7E) / All Parameter Reset (7F)
            ++stats_.xgResets;
            resetToStandard(MidiStandard::XG);
            return;
        }
        if (al == 0x00u && payloadLen >= 4) {
            applyMasterTuneNibbles(payload[0], payload[1], payload[2], payload[3]);
            return;
        }
        if (al == 0x04u) {
            applyMasterVolume(payload[0] & 0x7Fu);
            return;
        }
        if (al == 0x06u) {
            const int8_t semi = static_cast<int8_t>(std::clamp(static_cast<int>(payload[0]) - 64, -24, 24));
            for (uint8_t ch = 0; ch < 16; ++ch) {
                chState_[ch].coarseTune = semi;
                engine_.setChannelTuning(ch, semi, chState_[ch].fineTuneCents);
            }
            return;
        }
        return;
    }

    // 2. XG Effect (02 01 xx)
    if (ah == 0x02u && am == 0x01u) {
        if (al == 0x00u && payloadLen >= 2) { // Reverb Type MSB, LSB
            const uint8_t msb = payload[0] & 0x7Fu;
            if (msb == 0x01u) effects_.reverbMacro = ReverbMacro::Hall1;
            else if (msb == 0x02u) effects_.reverbMacro = ReverbMacro::Room1;
            else if (msb == 0x03u) effects_.reverbMacro = ReverbMacro::Stage;
            else if (msb == 0x04u) effects_.reverbMacro = ReverbMacro::Plate;
        } else if (al == 0x0Cu) {
            effects_.reverbLevel = static_cast<float>(payload[0] & 0x7Fu) / 127.0f;
        } else if (al == 0x20u && payloadLen >= 2) { // Chorus Type MSB, LSB
            const uint8_t msb = payload[0] & 0x7Fu;
            if (msb == 0x41u) effects_.chorusMacro = ChorusMacro::Chorus1;
            else if (msb == 0x42u) effects_.chorusMacro = ChorusMacro::Celeste;
            else if (msb == 0x43u) effects_.chorusMacro = ChorusMacro::Flanger;
        } else if (al == 0x2Cu) {
            effects_.chorusLevel = static_cast<float>(payload[0] & 0x7Fu) / 127.0f;
        } else if (al == 0x40u && payloadLen >= 2) { // Variation Type MSB, LSB
            const uint8_t msb = payload[0] & 0x7Fu;
            switch (msb) {
                case 0x00u: effects_.variationType = VariationEffectType::Thru; break;
                case 0x05u: effects_.variationType = VariationEffectType::DelayLCR; break;
                case 0x06u:
                case 0x07u: effects_.variationType = VariationEffectType::StereoDelay; break;
                case 0x41u:
                case 0x42u: effects_.variationType = VariationEffectType::Chorus; break;
                case 0x43u: effects_.variationType = VariationEffectType::Flanger; break;
                case 0x45u: effects_.variationType = VariationEffectType::Rotary; break;
                case 0x48u: effects_.variationType = VariationEffectType::Phaser; break;
                case 0x49u: effects_.variationType = VariationEffectType::Distortion; break;
                case 0x4Au: effects_.variationType = VariationEffectType::Overdrive; break;
                case 0x4Eu: effects_.variationType = VariationEffectType::AutoWah; break;
                default:    effects_.variationType = VariationEffectType::DelayLCR; break;
            }
        } else if (al == 0x56u) { // Variation Return
            effects_.variationReturn = static_cast<float>(payload[0] & 0x7Fu) / 127.0f;
        } else if (al == 0x5Au) { // Variation Connection: 0=Insertion, 1=System
            effects_.variationIsInsertion = ((payload[0] & 0x7Fu) == 0);
            applyInsertionRouting();
        } else if (al == 0x5Bu) { // Variation Part (0..15, 127=Off)
            const uint8_t p = payload[0] & 0x7Fu;
            effects_.insertionPart = (p < 16) ? static_cast<int8_t>(p) : -1;
            applyInsertionRouting();
        }
        return;
    }

    // 3. XG Display Letter (06 00 <offset>)
    if (ah == 0x06u && am == 0x00u) {
        lcd_.writeXgLetter(al, payload, payloadLen);
        return;
    }

    // 4. XG Display Bitmap (07 00 <offset>, 48 bytes -> 16x16 dots)
    if (ah == 0x07u && am == 0x00u) {
        lcd_.writeXgBitmap(al, payload, payloadLen);
        return;
    }

    // 5. XG Multi Part (08 <part:00..0F> <param>)
    if (ah == 0x08u && am < 16u) {
        const uint8_t ch = am;
        ChannelParamTracker& st = chState_[ch];
        const uint8_t val = payload[0] & 0x7Fu;

        switch (al) {
            case 0x01u: // Bank Select MSB
                st.bankMsb = val;
                engine_.setChannelBankMsb(ch, val);
                if (val == 126 || val == 127) engine_.setChannelDrumMode(ch, true);
                break;
            case 0x02u: // Bank Select LSB
                st.bankLsb = val;
                engine_.setChannelBankLsb(ch, val);
                break;
            case 0x03u: // Program Number
                engine_.setChannelProgram(ch, val);
                break;
            case 0x07u: // PART MODE (0=Normal, 1=Drum, 2..5=Drum S1..S4)
                engine_.setChannelDrumMode(ch, val != 0);
                break;
            case 0x08u: // Note Shift
                st.coarseTune = static_cast<int8_t>(std::clamp(static_cast<int>(val) - 64, -24, 24));
                engine_.setChannelTuning(ch, st.coarseTune, st.fineTuneCents);
                break;
            case 0x0Bu: // Volume
                engine_.setChannelVolume(ch, static_cast<float>(val) / 127.0f);
                break;
            case 0x0Eu: // Pan (0=random/center, 1..127 -> -63..+63)
                engine_.setChannelPan(ch, (val == 0) ? 0.0f : (static_cast<float>(val) - 64.0f) / 63.0f);
                break;
            case 0x12u: // Chorus Send
                engine_.setChannelChorusSend(ch, static_cast<float>(val) / 127.0f);
                break;
            case 0x13u: // Reverb Send
                engine_.setChannelReverbSend(ch, static_cast<float>(val) / 127.0f);
                break;
            case 0x14u: // Variation Send
                engine_.setChannelVariationSend(ch, static_cast<float>(val) / 127.0f);
                break;
            case 0x15u: // Vibrato Rate
                st.vibRateScale = std::pow(2.0f, ccSignedOffset(val, 1.0f / 32.0f));
                engine_.setChannelVibratoOffsets(ch, st.vibRateScale, st.vibDepthCents, st.vibDelaySec);
                break;
            case 0x16u: // Vibrato Depth
                st.vibDepthCents = ccSignedOffset(val, 4.0f);
                engine_.setChannelVibratoOffsets(ch, st.vibRateScale, st.vibDepthCents, st.vibDelaySec);
                break;
            case 0x17u: // Vibrato Delay
                st.vibDelaySec = ccSignedOffset(val, 0.03f);
                engine_.setChannelVibratoOffsets(ch, st.vibRateScale, st.vibDepthCents, st.vibDelaySec);
                break;
            case 0x18u: // Filter Cutoff Frequency
                engine_.setChannelTvfCutoffOffset(ch, ccSignedOffset(val, 90.0f));
                break;
            case 0x19u: // Filter Resonance
                engine_.setChannelTvfResonanceOffset(ch, ccSignedOffset(val, 4.0f));
                break;
            case 0x1Au: // EG Attack Time
                st.tvaAttackTc = ccSignedOffset(val, 60.0f);
                engine_.setChannelTvaOffsets(ch, st.tvaAttackTc, st.tvaDecayTc, st.tvaReleaseTc);
                break;
            case 0x1Bu: // EG Decay Time
                st.tvaDecayTc = ccSignedOffset(val, 60.0f);
                engine_.setChannelTvaOffsets(ch, st.tvaAttackTc, st.tvaDecayTc, st.tvaReleaseTc);
                break;
            case 0x1Cu: // EG Release Time
                st.tvaReleaseTc = ccSignedOffset(val, 60.0f);
                engine_.setChannelTvaOffsets(ch, st.tvaAttackTc, st.tvaDecayTc, st.tvaReleaseTc);
                break;
            case 0x41u: // Scale Tuning C..B (up to 12 bytes)
                for (size_t i = 0; i < std::min<size_t>(payloadLen, 12); ++i) {
                    engine_.setChannelScaleTuning(ch, static_cast<uint8_t>(i),
                                                  static_cast<float>(static_cast<int>(payload[i] & 0x7Fu) - 64));
                }
                break;
            default:
                break;
        }
        return;
    }

    // 6. XG Drum Setup (3n <note:0D..5B> <param>)
    if ((ah & 0xF0u) == 0x30u) {
        const uint8_t note = am & 0x7Fu;
        const uint8_t val  = payload[0] & 0x7Fu;
        DrumKeyParams& dk  = engine_.drumKeyParams(note);
        switch (al) {
            case 0x00u: // Pitch Coarse
                dk.pitchCoarseSemitones = static_cast<int8_t>(std::clamp(static_cast<int>(val) - 64, -64, 63));
                break;
            case 0x01u: // Pitch Fine
                dk.pitchFineCents = static_cast<int8_t>(std::clamp(static_cast<int>(val) - 64, -64, 63));
                break;
            case 0x02u: // Level
                dk.level = static_cast<float>(val) / 127.0f;
                break;
            case 0x04u: // Pan
                dk.pan = (val == 0) ? 0 : static_cast<int8_t>(static_cast<int>(val) - 64);
                break;
            case 0x05u: // Reverb Send
                dk.reverbSend = static_cast<float>(val) / 127.0f;
                break;
            case 0x06u: // Chorus Send
                dk.chorusSend = static_cast<float>(val) / 127.0f;
                break;
            case 0x07u: // Variation Send
                dk.variationSend = static_cast<float>(val) / 127.0f;
                break;
            case 0x0Bu: // Rx Note Off
                dk.rxNoteOff = (val != 0);
                break;
            case 0x0Cu: // Filter Cutoff
                dk.tvfCutoffOffsetCents = ccSignedOffset(val, 90.0f);
                break;
            case 0x0Du: // Filter Resonance
                dk.tvfResonanceOffsetCb = ccSignedOffset(val, 4.0f);
                break;
            default:
                break;
        }
    }
}

} // namespace surfgm
