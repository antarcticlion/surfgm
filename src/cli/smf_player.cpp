// SURFGM_R1 ("表" / Surface) - Phase 6: Standard MIDI File (SMF 0/1) Parser & Offline Renderer
// License: MIT
#include "smf_player.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>

namespace surfgm {
namespace {

inline uint16_t readU16BE(const uint8_t* p) noexcept {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

inline uint32_t readU32BE(const uint8_t* p) noexcept {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8)  |
           static_cast<uint32_t>(p[3]);
}

bool readVlq(const uint8_t* data, size_t end, size_t& pos, uint32_t& out) noexcept {
    out = 0;
    for (int i = 0; i < 4; ++i) {
        if (pos >= end) return false;
        uint8_t b = data[pos++];
        out = (out << 7) | (b & 0x7Fu);
        if ((b & 0x80u) == 0) return true;
    }
    return false;
}

} // namespace

SmfParseResult SmfParser::parseFile(const std::string& path) {
    SmfParseResult res;
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) {
        res.error = "Failed to open SMF file: " + path;
        return res;
    }
    const std::streamsize sz = ifs.tellg();
    if (sz < 14) {
        res.error = "SMF file too small: " + path;
        return res;
    }
    ifs.seekg(0, std::ios::beg);
    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    if (!ifs.read(reinterpret_cast<char*>(buf.data()), sz)) {
        res.error = "Failed to read SMF file: " + path;
        return res;
    }
    return parseMemory(buf.data(), buf.size());
}

SmfParseResult SmfParser::parseMemory(const uint8_t* data, size_t size) {
    SmfParseResult res;
    if (!data || size < 14) {
        res.error = "SMF buffer too small";
        return res;
    }
    if (std::memcmp(data, "MThd", 4) != 0) {
        res.error = "Missing MThd header";
        return res;
    }
    const uint32_t hdrLen = readU32BE(data + 4);
    if (hdrLen < 6 || 8 + hdrLen > size) {
        res.error = "Invalid MThd chunk length";
        return res;
    }

    SmfSequence seq;
    seq.format    = readU16BE(data + 8);
    seq.numTracks = readU16BE(data + 10);
    const uint16_t division = readU16BE(data + 12);
    if ((division & 0x8000u) != 0 || division == 0) {
        res.error = "SMPTE timecode division not supported (PPQ required)";
        return res;
    }
    seq.ticksPerQtr = division;

    size_t pos = 8 + hdrLen;
    uint32_t trackIdx = 0;
    uint32_t globalOrder = 0;

    while (pos + 8 <= size && trackIdx < seq.numTracks) {
        const uint32_t ckLen = readU32BE(data + pos + 4);
        const size_t ckStart = pos + 8;
        const size_t ckEnd   = std::min<size_t>(size, ckStart + ckLen);

        if (std::memcmp(data + pos, "MTrk", 4) == 0) {
            size_t tp = ckStart;
            uint64_t tick = 0;
            uint8_t runningStatus = 0;

            while (tp < ckEnd) {
                uint32_t delta = 0;
                if (!readVlq(data, ckEnd, tp, delta)) break;
                tick += delta;
                if (tp >= ckEnd) break;

                uint8_t status = data[tp];
                if (status < 0x80u) {
                    if (runningStatus == 0) break;
                    status = runningStatus;
                } else {
                    ++tp;
                    if (status < 0xF0u) {
                        runningStatus = status;
                    } else if (status == 0xF0u || status == 0xF7u) {
                        runningStatus = 0;
                    }
                }

                if (status < 0xF0u) {
                    const uint8_t type = status & 0xF0u;
                    const size_t need = (type == 0xC0u || type == 0xD0u) ? 1 : 2;
                    if (tp + need > ckEnd) break;
                    SmfEvent ev{};
                    ev.tick       = tick;
                    ev.trackIndex = trackIdx;
                    ev.orderIndex = globalOrder++;
                    ev.kind       = SmfEvent::Kind::ShortMessage;
                    ev.status     = status;
                    ev.data1      = data[tp++];
                    ev.data2      = (need == 2) ? data[tp++] : 0;
                    seq.events.push_back(std::move(ev));
                } else if (status == 0xF0u || status == 0xF7u) {
                    uint32_t len = 0;
                    if (!readVlq(data, ckEnd, tp, len)) break;
                    if (tp + len > ckEnd) len = static_cast<uint32_t>(ckEnd - tp);
                    SmfEvent ev{};
                    ev.tick       = tick;
                    ev.trackIndex = trackIdx;
                    ev.orderIndex = globalOrder++;
                    ev.kind       = SmfEvent::Kind::SysEx;
                    ev.sysex.reserve(len + (status == 0xF0u ? 1 : 0));
                    if (status == 0xF0u) ev.sysex.push_back(0xF0u);
                    for (uint32_t i = 0; i < len; ++i) ev.sysex.push_back(data[tp++]);
                    seq.events.push_back(std::move(ev));
                } else if (status == 0xFFu) {
                    if (tp >= ckEnd) break;
                    const uint8_t metaType = data[tp++];
                    uint32_t len = 0;
                    if (!readVlq(data, ckEnd, tp, len)) break;
                    if (tp + len > ckEnd) len = static_cast<uint32_t>(ckEnd - tp);

                    if (metaType == 0x51u && len == 3) {
                        uint32_t usPerQ = (static_cast<uint32_t>(data[tp]) << 16) |
                                          (static_cast<uint32_t>(data[tp + 1]) << 8) |
                                          static_cast<uint32_t>(data[tp + 2]);
                        SmfEvent ev{};
                        ev.tick              = tick;
                        ev.trackIndex        = trackIdx;
                        ev.orderIndex        = globalOrder++;
                        ev.kind              = SmfEvent::Kind::Tempo;
                        ev.tempoUsPerQuarter = std::max<uint32_t>(10000u, usPerQ);
                        seq.events.push_back(std::move(ev));
                    }
                    tp += len;
                    if (metaType == 0x2Fu) break; // End of Track
                } else {
                    break;
                }
            }
            ++trackIdx;
        }

        if (ckEnd <= pos) break;
        pos = ckEnd;
    }

    auto eventPriority = [](const SmfEvent& e) noexcept -> uint8_t {
        if (e.kind == SmfEvent::Kind::Tempo) return 0;
        if (e.kind == SmfEvent::Kind::SysEx) return 1;
        const uint8_t hi = e.status & 0xF0u;
        if (hi == 0xB0u) return 2;
        if (hi == 0xC0u) return 3;
        if (hi == 0x80u || (hi == 0x90u && e.data2 == 0)) return 4;
        return 5;
    };

    std::stable_sort(seq.events.begin(), seq.events.end(),
                     [&](const SmfEvent& a, const SmfEvent& b) {
                         if (a.tick != b.tick) return a.tick < b.tick;
                         const uint8_t pa = eventPriority(a);
                         const uint8_t pb = eventPriority(b);
                         if (pa != pb) return pa < pb;
                         return a.orderIndex < b.orderIndex;
                     });

    double curSec = 0.0;
    uint64_t lastTick = 0;
    double usPerQtr = 500000.0;
    const double invPpq = 1.0 / static_cast<double>(seq.ticksPerQtr);

    for (auto& ev : seq.events) {
        const uint64_t dt = ev.tick - lastTick;
        curSec += static_cast<double>(dt) * invPpq * (usPerQtr * 1.0e-6);
        ev.timeSec = curSec;
        lastTick = ev.tick;
        if (ev.kind == SmfEvent::Kind::Tempo) {
            usPerQtr = static_cast<double>(ev.tempoUsPerQuarter);
        }
    }
    seq.durationSec = curSec;

    res.ok = true;
    res.sequence = std::move(seq);
    return res;
}

SmfRenderReport renderSmfSequence(SurfSynthPipeline& pipeline,
                                  const SmfSequence& seq,
                                  const SmfRenderOptions& opt,
                                  std::vector<float>& outL,
                                  std::vector<float>& outR) {
    SmfRenderReport rep;
    const double sr = std::max(8000.0, opt.sampleRate);
    const uint32_t block = std::clamp<uint32_t>(opt.blockSize, 64, 4096);

    PipelineConfig cfg{};
    cfg.sampleRate       = sr;
    cfg.maxBlockSize     = block;
    cfg.maxPolyphony     = opt.maxPolyphony;
    cfg.interpMode       = InterpMode::CubicHermite;
    cfg.attenuationScale = 0.4f;
    pipeline.prepare(cfg);
    pipeline.router().setModeLock(opt.modeLock);
    pipeline.setFxBypass(opt.fxBypass);
    pipeline.setLimiterEnabled(opt.limiterEnabled);

    const double totalSec = seq.durationSec + std::max(0.1, opt.tailSeconds);
    const uint64_t totalFrames = static_cast<uint64_t>(std::ceil(totalSec * sr));
    outL.assign(static_cast<size_t>(totalFrames), 0.0f);
    outR.assign(static_cast<size_t>(totalFrames), 0.0f);

    auto t0 = std::chrono::steady_clock::now();

    size_t evIdx = 0;
    uint64_t cursor = 0;

    while (cursor < totalFrames) {
        const uint64_t blockEnd = std::min<uint64_t>(totalFrames, cursor + block);
        uint64_t subPos = cursor;

        while (subPos < blockEnd) {
            while (evIdx < seq.events.size()) {
                const uint64_t evFrame = static_cast<uint64_t>(std::llround(seq.events[evIdx].timeSec * sr));
                if (evFrame > subPos) break;
                const auto& ev = seq.events[evIdx++];
                if (ev.kind == SmfEvent::Kind::SysEx) {
                    pipeline.processSysEx(ev.sysex.data(), ev.sysex.size());
                } else if (ev.kind == SmfEvent::Kind::ShortMessage) {
                    pipeline.processShortMessage(ev.status, ev.data1, ev.data2);
                }
            }

            uint64_t nextEventFrame = blockEnd;
            if (evIdx < seq.events.size()) {
                const uint64_t ef = static_cast<uint64_t>(std::llround(seq.events[evIdx].timeSec * sr));
                if (ef < nextEventFrame) nextEventFrame = ef;
            }
            const uint32_t chunk = static_cast<uint32_t>(std::max<uint64_t>(1, nextEventFrame - subPos));
            pipeline.processBlock(outL.data() + subPos, outR.data() + subPos, chunk);
            subPos += chunk;
        }
        cursor = blockEnd;
    }

    auto t1 = std::chrono::steady_clock::now();

    double sumL = 0.0, sumR = 0.0;
    float peak = 0.0f;
    bool finiteOk = true;
    for (uint64_t i = 0; i < totalFrames; ++i) {
        const float l = outL[static_cast<size_t>(i)];
        const float r = outR[static_cast<size_t>(i)];
        if (!std::isfinite(l) || !std::isfinite(r)) { finiteOk = false; break; }
        peak = std::max(peak, std::max(std::fabs(l), std::fabs(r)));
        sumL += static_cast<double>(l) * static_cast<double>(l);
        sumR += static_cast<double>(r) * static_cast<double>(r);
    }

    rep.ok            = finiteOk;
    rep.totalFrames   = totalFrames;
    rep.audioSeconds  = static_cast<double>(totalFrames) / sr;
    rep.renderMs      = std::chrono::duration<double, std::milli>(t1 - t0).count();
    rep.realtimePct   = (rep.audioSeconds > 0.0) ? ((rep.renderMs / (rep.audioSeconds * 1000.0)) * 100.0) : 0.0;
    rep.peakAmplitude = peak;
    rep.rmsLeft       = totalFrames ? std::sqrt(sumL / static_cast<double>(totalFrames)) : 0.0;
    rep.rmsRight      = totalFrames ? std::sqrt(sumR / static_cast<double>(totalFrames)) : 0.0;
    rep.allFinite     = finiteOk;
    rep.finalStd      = pipeline.router().activeStandard();
    rep.finalLcd      = pipeline.lcd().snapshot();
    rep.stats         = pipeline.router().stats();
    if (!finiteOk) rep.error = "Non-finite samples detected";
    return rep;
}

} // namespace surfgm
