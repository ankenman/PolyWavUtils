// ltc2tc — read SMPTE Linear Timecode (LTC) from an audio channel of a WAV
// file and stamp the resulting start timecode into the file's Broadcast Wave
// (bext) metadata as TimeReference (samples since midnight). Every other
// chunk (fmt, data, iXML, ...) is passed through untouched; an existing bext
// is replaced.
//
// Companion to polywav: run it on the poly WAV (L, R, LTC) and any tool that
// reads BWF file timecode — DaVinci Resolve, Premiere, Pro Tools — picks up
// the timecode without needing Tentacle Sync Studio in the loop.
//
// Build:  g++ -std=c++20 -O2 -Wall -Wextra ltc2tc.cpp -o ltc2tc
// Usage:  ltc2tc [-o out.wav] [--tc-channel N] [--fps RATE] in.wav
//           --tc-channel N   1-based channel carrying LTC (default: last)
//           --fps RATE       23.976 | 24 | 25 | 29.97 | 29.97df | 30
//                            (default: auto-detect)
//           -o out.wav       output path (default: <in>_tc.wav)
//
// How the start timecode is derived: LTC is decoded to find the first clean
// run of frames; the sample index where that frame begins is recorded, its
// timecode is converted to a sample count since midnight, and the offset is
// subtracted so TimeReference refers to sample 0 of the file.
//
// Limitations: RIFF/WAVE input only (no RF64); standard LTC rates up to 30 fps
// (no HD/high-frame-rate variants). Auto-detect cannot distinguish 30 from
// 29.97 or 24 from 23.976 with certainty on very short clips — pass --fps if
// the detected rate looks wrong.

#include "wavcore.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace {

using std::uint8_t;
using std::uint16_t;
using std::uint32_t;
using std::uint64_t;
using std::int32_t;
using std::int64_t;

auto rd16(const uint8_t* p) -> uint16_t { return uint16_t(p[0] | (uint16_t(p[1]) << 8)); }
auto rd32(const uint8_t* p) -> uint32_t {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
void wr16(std::vector<uint8_t>& b, uint16_t v) { b.push_back(uint8_t(v)); b.push_back(uint8_t(v >> 8)); }
void wr32(std::vector<uint8_t>& b, uint32_t v) {
    b.push_back(uint8_t(v)); b.push_back(uint8_t(v >> 8));
    b.push_back(uint8_t(v >> 16)); b.push_back(uint8_t(v >> 24));
}
void wrtag(std::vector<uint8_t>& b, const char* t) { b.insert(b.end(), t, t + 4); }

void read_exact(std::istream& in, void* dst, std::size_t n) {
    in.read(reinterpret_cast<char*>(dst), std::streamsize(n));
    if (std::size_t(in.gcount()) != n) throw std::runtime_error("unexpected end of file");
}

// ---- WAV parsing (captures every chunk for pass-through) -------------------

struct Chunk {
    char id[4];
    uint64_t payloadOffset;
    uint32_t size;
};

struct Wav {
    uint16_t channels = 0;
    uint32_t sampleRate = 0;
    uint16_t bitsPerSample = 0;
    bool isFloat = false;
    uint16_t blockAlign = 0;
    uint64_t dataOffset = 0;
    uint64_t dataBytes = 0;
    uint64_t frames = 0;
    std::vector<Chunk> chunks;
};

auto parse(std::istream& in) -> Wav {
    Wav w;
    uint8_t hdr[12];
    read_exact(in, hdr, 12);
    if (std::memcmp(hdr, "RIFF", 4) != 0 || std::memcmp(hdr + 8, "WAVE", 4) != 0) {
        if (std::memcmp(hdr, "RF64", 4) == 0) throw std::runtime_error("RF64/BW64 input is not supported");
        throw std::runtime_error("not a RIFF/WAVE file");
    }
    bool haveFmt = false, haveData = false;
    while (in) {
        uint8_t ch[8];
        in.read(reinterpret_cast<char*>(ch), 8);
        if (in.gcount() != 8) break;
        uint32_t sz = rd32(ch + 4);
        uint64_t payload = uint64_t(in.tellg());

        Chunk c;
        std::memcpy(c.id, ch, 4);
        c.payloadOffset = payload;
        c.size = sz;
        w.chunks.push_back(c);

        if (std::memcmp(ch, "fmt ", 4) == 0) {
            if (sz < 16) throw std::runtime_error("short fmt chunk");
            std::vector<uint8_t> f(sz);
            read_exact(in, f.data(), sz);
            uint16_t fmt = rd16(&f[0]);
            w.channels = rd16(&f[2]);
            w.sampleRate = rd32(&f[4]);
            w.bitsPerSample = rd16(&f[14]);
            if (fmt == 1) w.isFloat = false;
            else if (fmt == 3) w.isFloat = true;
            else if (fmt == 0xFFFE) {
                if (sz < 40) throw std::runtime_error("truncated EXTENSIBLE fmt");
                w.isFloat = (rd16(&f[24]) == 3);
            } else throw std::runtime_error("unsupported audio format code");
            if (sz % 2) in.seekg(1, std::ios::cur);
            haveFmt = true;
        } else if (std::memcmp(ch, "data", 4) == 0) {
            w.dataOffset = payload;
            w.dataBytes = sz;
            in.seekg(std::streamoff(sz + (sz % 2)), std::ios::cur);
            haveData = true;
        } else {
            in.seekg(std::streamoff(sz + (sz % 2)), std::ios::cur);
        }
    }
    if (!haveFmt) throw std::runtime_error("missing fmt chunk");
    if (!haveData) throw std::runtime_error("missing data chunk");
    if (w.bitsPerSample == 0 || w.bitsPerSample % 8) throw std::runtime_error("unsupported bit depth");
    w.blockAlign = uint16_t(w.channels * (w.bitsPerSample / 8));
    if (w.blockAlign == 0) throw std::runtime_error("zero block align");
    w.frames = w.dataBytes / w.blockAlign;
    return w;
}

auto sample_to_double(const uint8_t* p, uint16_t bits, bool isFloat) -> double {
    if (isFloat) {
        if (bits == 32) { float f; std::memcpy(&f, p, 4); return double(f); }
        double d; std::memcpy(&d, p, 8); return d;
    }
    switch (bits) {
        case 16: { int16_t v; std::memcpy(&v, p, 2); return double(v); }
        case 24: {
            int32_t v = int32_t(p[0]) | (int32_t(p[1]) << 8) | (int32_t(p[2]) << 16);
            if (v & 0x800000) v |= int32_t(0xFF000000);
            return double(v);
        }
        case 32: { int32_t v; std::memcpy(&v, p, 4); return double(v); }
        case 8:  return double(int(p[0]) - 128);
        default: return 0.0;
    }
}

// Extract up to `maxFrames` of one channel as doubles.
auto extract_channel(std::istream& in, const Wav& w, uint16_t chIndex, uint64_t maxFrames)
    -> std::vector<double> {
    uint64_t n = std::min(w.frames, maxFrames);
    std::vector<double> out(n);
    uint16_t bytesPer = w.bitsPerSample / 8;
    uint64_t chByteOff = uint64_t(chIndex) * bytesPer;
    std::vector<uint8_t> buf(std::size_t(w.blockAlign) * 4096);
    in.clear();
    in.seekg(std::streamoff(w.dataOffset), std::ios::beg);
    uint64_t got = 0;
    while (got < n) {
        uint64_t want = std::min<uint64_t>(4096, n - got);
        in.read(reinterpret_cast<char*>(buf.data()), std::streamsize(want * w.blockAlign));
        auto readFrames = uint64_t(in.gcount()) / w.blockAlign;
        if (readFrames == 0) break;
        for (uint64_t i = 0; i < readFrames; ++i)
            out[got + i] = sample_to_double(buf.data() + i * w.blockAlign + chByteOff, w.bitsPerSample, w.isFloat);
        got += readFrames;
    }
    out.resize(std::size_t(got));
    return out;
}

// ---- LTC decode -----------------------------------------------------------

struct Timecode { int h = 0, m = 0, s = 0, f = 0; bool drop = false; };

struct DecodeResult {
    Timecode tc;          // first clean frame
    uint64_t startSample; // file sample index where that frame begins
    double measuredFps;   // frames/sec from bit-rate measurement
    bool dropFlag;        // drop-frame flag seen in the bitstream
};

auto percentile(std::vector<uint64_t> v, double p) -> double {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    double idx = p * (v.size() - 1);
    auto lo = std::size_t(idx);
    double frac = idx - lo;
    if (lo + 1 < v.size()) return v[lo] * (1 - frac) + v[lo + 1] * frac;
    return double(v[lo]);
}

auto bcd(const std::vector<uint8_t>& b, std::size_t start, int nbits) -> int {
    int v = 0;
    for (int i = 0; i < nbits; ++i) v |= int(b[start + i]) << i;  // LSB first
    return v;
}

auto decode_ltc(const std::vector<double>& sig, uint32_t sampleRate) -> std::optional<DecodeResult> {
    if (sig.size() < 64) return std::nullopt;

    // DC midpoint and amplitude for hysteresis.
    double mn = sig[0], mx = sig[0];
    for (double x : sig) { mn = std::min(mn, x); mx = std::max(mx, x); }
    double mid = 0.5 * (mn + mx);
    double amp = 0.5 * (mx - mn);
    if (amp <= 0) return std::nullopt;
    double hyst = amp * 0.10;

    // Transition (edge) positions via hysteresis comparator.
    std::vector<uint64_t> edges;
    bool high = sig[0] > mid;
    for (uint64_t i = 1; i < sig.size(); ++i) {
        if (high && sig[i] < mid - hyst) { high = false; edges.push_back(i); }
        else if (!high && sig[i] > mid + hyst) { high = true; edges.push_back(i); }
    }
    if (edges.size() < 32) return std::nullopt;

    // Interval statistics -> short/long threshold. Half-bit ~ p10, full-bit ~ p90.
    std::vector<uint64_t> iv;
    iv.reserve(edges.size());
    for (std::size_t i = 1; i < edges.size(); ++i) iv.push_back(edges[i] - edges[i - 1]);
    double halfBit = percentile(iv, 0.10);
    double fullBit = percentile(iv, 0.90);
    if (halfBit <= 0) return std::nullopt;
    double thresh = 0.5 * (halfBit + fullBit);  // ~0.75 * bit period

    // Biphase-mark decode: long interval = 0; two consecutive short = 1.
    std::vector<uint8_t> bits;
    std::vector<uint64_t> bitStart;  // sample index at each bit's leading edge
    bits.reserve(edges.size());
    bitStart.reserve(edges.size());
    std::size_t i = 1;
    while (i < edges.size()) {
        double dt = double(edges[i] - edges[i - 1]);
        if (dt >= thresh) {
            bits.push_back(0);
            bitStart.push_back(edges[i - 1]);
            ++i;
        } else if (i + 1 < edges.size() && double(edges[i + 1] - edges[i]) < thresh) {
            bits.push_back(1);
            bitStart.push_back(edges[i - 1]);
            i += 2;
        } else {
            ++i;  // stray half-transition; resync
        }
    }
    if (bits.size() < 80) return std::nullopt;

    // Sync word occupies the last 16 bits of each 80-bit frame: 0011111111111101.
    static const uint8_t sync[16] = {0,0,1,1,1,1,1,1,1,1,1,1,1,1,0,1};

    struct Frame { Timecode tc; uint64_t start; };
    std::vector<Frame> frames;
    for (std::size_t p = 0; p + 16 <= bits.size(); ++p) {
        if (std::memcmp(&bits[p], sync, 16) != 0) continue;
        if (p < 64) continue;  // need the 64 data bits before the sync
        std::size_t d = p - 64;
        Timecode tc;
        tc.f = bcd(bits, d + 8, 2) * 10 + bcd(bits, d + 0, 4);
        tc.s = bcd(bits, d + 24, 3) * 10 + bcd(bits, d + 16, 4);
        tc.m = bcd(bits, d + 40, 3) * 10 + bcd(bits, d + 32, 4);
        tc.h = bcd(bits, d + 56, 2) * 10 + bcd(bits, d + 48, 4);
        tc.drop = bits[d + 10] != 0;
        if (tc.f > 39 || tc.s > 59 || tc.m > 59 || tc.h > 23) continue;  // reject garbage
        frames.push_back({tc, bitStart[d]});
    }
    if (frames.size() < 3) return std::nullopt;

    // Anchor on the first run of three frames incrementing within one second
    // (unambiguous without knowing fps yet).
    std::size_t anchor = frames.size();
    for (std::size_t k = 0; k + 2 < frames.size(); ++k) {
        const auto& a = frames[k];
        const auto& b = frames[k + 1];
        const auto& c = frames[k + 2];
        bool sameSec = a.tc.s == b.tc.s && b.tc.s == c.tc.s && a.tc.m == b.tc.m &&
                       b.tc.m == c.tc.m && a.tc.h == b.tc.h && b.tc.h == c.tc.h;
        if (sameSec && b.tc.f == a.tc.f + 1 && c.tc.f == a.tc.f + 2) { anchor = k; break; }
    }
    if (anchor == frames.size()) return std::nullopt;

    // Measure fps from the decoded bit rate across the frame span.
    uint64_t spanStart = frames.front().start;
    uint64_t spanEnd = frames.back().start;
    double bitsPerFrame = 80.0;
    double frameSpan = double(frames.size() - 1);  // frames between first and last
    double sampleSpan = double(spanEnd - spanStart);
    double fps = (sampleSpan > 0) ? frameSpan * sampleRate / sampleSpan : 0.0;
    (void)bitsPerFrame;

    DecodeResult r;
    r.tc = frames[anchor].tc;
    r.startSample = frames[anchor].start;
    r.measuredFps = fps;
    r.dropFlag = frames[anchor].tc.drop;
    return r;
}

// ---- fps handling & timecode -> samples -----------------------------------

struct Fps { double exact; int nominal; bool drop; const char* label; const char* ratio; const char* flag; };

auto resolve_fps(const std::string& forced, double measured, bool dropFlag) -> Fps {
    static const Fps table[] = {
        {24000.0 / 1001.0, 24, false, "23.976", "24000/1001", "NDF"},
        {24.0, 24, false, "24", "24/1", "NDF"},
        {25.0, 25, false, "25", "25/1", "NDF"},
        {30000.0 / 1001.0, 30, false, "29.97", "30000/1001", "NDF"},
        {30000.0 / 1001.0, 30, true, "29.97df", "30000/1001", "DF"},
        {30.0, 30, false, "30", "30/1", "NDF"},
    };
    if (!forced.empty()) {
        for (const auto& e : table) if (forced == e.label) return e;
        throw std::runtime_error("unknown --fps value: " + forced);
    }
    if (dropFlag) return {30000.0 / 1001.0, 30, true, "29.97df", "30000/1001", "DF"};
    const Fps* best = &table[1];
    double bestErr = 1e9;
    for (const auto& e : table) {
        if (e.drop) continue;
        double err = std::fabs(measured - e.exact);
        if (err < bestErr) { bestErr = err; best = &e; }
    }
    return *best;
}

auto tc_to_samples(const Timecode& tc, const Fps& fps, uint32_t sr) -> int64_t {
    if (fps.drop) {
        int totalMin = 60 * tc.h + tc.m;
        int64_t frameNumber = tc.f + 30LL * (tc.s + 60LL * (tc.m + 60LL * tc.h)) -
                              2LL * (totalMin - totalMin / 10);
        double realSec = double(frameNumber) * 1001.0 / 30000.0;
        return std::llround(realSec * sr);
    }
    int64_t frameNumber = tc.f + int64_t(fps.nominal) * (tc.s + 60LL * (tc.m + 60LL * tc.h));
    double realSec = double(frameNumber) / fps.exact;
    return std::llround(realSec * sr);
}

auto samples_to_tc_string(int64_t samples, const Fps& fps, uint32_t sr) -> std::string {
    double sec = double(samples) / sr;
    // Floor: the timecode of a sample is the frame whose span contains it,
    // matching how Tentacle and NLEs label a start point.
    int64_t frameNumber = int64_t(std::floor(sec * fps.exact + 1e-6));
    int f, s, m, h;
    if (fps.drop) {
        int64_t d = frameNumber;
        int64_t framesPer10Min = 17982;  // 30fps*600s - 18 dropped
        int64_t tenMin = d / framesPer10Min;
        int64_t rem = d % framesPer10Min;
        int64_t minInBlock = (rem < 2) ? 0 : (rem - 2) / 1798;
        int64_t totalMin = 10 * tenMin + minInBlock;
        d += 2 * (totalMin - totalMin / 10);
        f = int(d % 30); d /= 30;
        s = int(d % 60); d /= 60;
        m = int(d % 60); d /= 60;
        h = int(d % 24);
    } else {
        int64_t d = frameNumber;
        f = int(d % fps.nominal); d /= fps.nominal;
        s = int(d % 60); d /= 60;
        m = int(d % 60); d /= 60;
        h = int(d % 24);
    }
    char buf[32];
    std::snprintf(buf, sizeof buf, "%02d:%02d:%02d%c%02d", h, m, s, fps.drop ? ';' : ':', f);
    return buf;
}

// ---- fmt regeneration (used only when the channel layout changes) ----------

auto build_fmt(uint16_t ch, uint32_t sr, uint16_t bits, bool isFloat) -> std::vector<uint8_t> {
    bool ext = (ch > 2) || (bits > 16);  // same rule polywav uses
    uint32_t blockAlign = uint32_t(ch) * (bits / 8);
    std::vector<uint8_t> f;
    wr16(f, uint16_t(ext ? 0xFFFE : (isFloat ? 3 : 1)));
    wr16(f, ch);
    wr32(f, sr);
    wr32(f, sr * blockAlign);
    wr16(f, uint16_t(blockAlign));
    wr16(f, bits);
    if (ext) {
        wr16(f, 22);
        wr16(f, bits);
        wr32(f, 0);  // channelMask unspecified
        wr16(f, uint16_t(isFloat ? 3 : 1));
        wr16(f, 0x0000);
        wr16(f, 0x0000);
        wr16(f, 0x0010);
        static const uint8_t guidTail[8] = {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71};
        f.insert(f.end(), guidTail, guidTail + 8);
    }
    return f;
}

// ---- iXML TRACK_LIST fix-up after dropping a channel -----------------------

auto int_between(const std::string& s, const std::string& open, const std::string& close) -> int {
    auto a = s.find(open);
    if (a == std::string::npos) return -1;
    a += open.size();
    auto b = s.find(close, a);
    if (b == std::string::npos) return -1;
    try { return std::stoi(s.substr(a, b - a)); } catch (...) { return -1; }
}

auto replace_int_between(std::string s, const std::string& open, const std::string& close, int v)
    -> std::string {
    auto a = s.find(open);
    if (a == std::string::npos) return s;
    auto inner = a + open.size();
    auto b = s.find(close, inner);
    if (b == std::string::npos) return s;
    return s.substr(0, inner) + std::to_string(v) + s.substr(b);
}

// Remove <SPEED>...</SPEED> so we can re-emit a fresh one (idempotent).
auto remove_speed(std::string s) -> std::string {
    auto a = s.find("<SPEED>");
    if (a == std::string::npos) return s;
    auto b = s.find("</SPEED>", a);
    if (b == std::string::npos) return s;
    b += std::string("</SPEED>").size();
    if (b < s.size() && s[b] == '\r') ++b;
    if (b < s.size() && s[b] == '\n') ++b;
    return s.substr(0, a) + s.substr(b);
}

// Drop the stripped 1-based channel's <TRACK> and renumber the rest.
// Sets hadTrackList/parsed so the caller can warn on an unparseable list.
auto strip_track_renumber(std::string s, int stripIdx1, bool& hadTrackList, bool& parsed)
    -> std::string {
    hadTrackList = s.find("<TRACK_LIST>") != std::string::npos && s.find("<TRACK>") != std::string::npos;
    if (!hadTrackList) { parsed = false; return s; }

    std::string out;
    std::size_t pos = 0;
    while (true) {
        auto t = s.find("<TRACK>", pos);
        if (t == std::string::npos) { out += s.substr(pos); break; }
        out += s.substr(pos, t - pos);
        auto e = s.find("</TRACK>", t);
        if (e == std::string::npos) { out += s.substr(t); break; }
        e += std::string("</TRACK>").size();
        std::string block = s.substr(t, e - t);

        int idx = int_between(block, "<INTERLEAVE_INDEX>", "</INTERLEAVE_INDEX>");
        if (idx < 0) idx = int_between(block, "<CHANNEL_INDEX>", "</CHANNEL_INDEX>");

        if (idx == stripIdx1) {
            // drop this track entirely
        } else {
            if (idx > stripIdx1) {
                block = replace_int_between(block, "<CHANNEL_INDEX>", "</CHANNEL_INDEX>", idx - 1);
                block = replace_int_between(block, "<INTERLEAVE_INDEX>", "</INTERLEAVE_INDEX>", idx - 1);
            }
            out += block;
        }
        pos = e;
    }
    int count = int_between(out, "<TRACK_COUNT>", "</TRACK_COUNT>");
    if (count > 0) out = replace_int_between(out, "<TRACK_COUNT>", "</TRACK_COUNT>", count - 1);
    parsed = true;
    return out;
}

// The <SPEED> object carries the timecode frame rate (as an integer ratio) that
// bext cannot store; without it, players show "frame rate not set" and fall back
// to raw HH:MM:SS.mmm. Sample rate / bit depth / timestamp are repeated here per
// the iXML spec so the timing data is self-contained.
auto build_speed_block(const Fps& fps, uint32_t sr, uint16_t bits, uint64_t timeRef) -> std::string {
    uint32_t lo = uint32_t(timeRef & 0xFFFFFFFFull);
    uint32_t hi = uint32_t(timeRef >> 32);
    std::ostringstream s;
    s << "<SPEED>\r\n"
      << "<MASTER_SPEED>" << fps.ratio << "</MASTER_SPEED>\r\n"
      << "<CURRENT_SPEED>" << fps.ratio << "</CURRENT_SPEED>\r\n"
      << "<TIMECODE_RATE>" << fps.ratio << "</TIMECODE_RATE>\r\n"
      << "<TIMECODE_FLAG>" << fps.flag << "</TIMECODE_FLAG>\r\n"
      << "<FILE_SAMPLE_RATE>" << sr << "</FILE_SAMPLE_RATE>\r\n"
      << "<AUDIO_BIT_DEPTH>" << bits << "</AUDIO_BIT_DEPTH>\r\n"
      << "<DIGITIZER_SAMPLE_RATE>" << sr << "</DIGITIZER_SAMPLE_RATE>\r\n"
      << "<TIMESTAMP_SAMPLES_SINCE_MIDNIGHT_HI>" << hi << "</TIMESTAMP_SAMPLES_SINCE_MIDNIGHT_HI>\r\n"
      << "<TIMESTAMP_SAMPLES_SINCE_MIDNIGHT_LO>" << lo << "</TIMESTAMP_SAMPLES_SINCE_MIDNIGHT_LO>\r\n"
      << "</SPEED>\r\n";
    return s.str();
}

// Produce the final iXML: inject a fresh SPEED block (frame rate) and, when
// stripping, remove/renumber the dropped channel's track. Builds a minimal
// BWFXML wrapper if the file had no iXML at all.
auto assemble_ixml(const std::optional<std::string>& orig, const Fps& fps, uint32_t sr,
                   uint16_t bits, uint64_t timeRef, bool strip, int stripIdx1, bool& staleWarn)
    -> std::vector<uint8_t> {
    staleWarn = false;
    std::string s = orig ? *orig
                         : "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\r\n<BWFXML>\r\n"
                           "<IXML_VERSION>1.5</IXML_VERSION>\r\n</BWFXML>\r\n";
    if (strip) {
        bool had = false, parsed = false;
        s = strip_track_renumber(s, stripIdx1, had, parsed);
        if (had && !parsed) staleWarn = true;
    }
    s = remove_speed(s);
    std::string speed = build_speed_block(fps, sr, bits, timeRef);

    auto insertAfter = [&](const std::string& tag) -> bool {
        auto p = s.find(tag);
        if (p == std::string::npos) return false;
        p += tag.size();
        if (p < s.size() && s[p] == '\r') ++p;
        if (p < s.size() && s[p] == '\n') ++p;
        s.insert(p, speed);
        return true;
    };
    if (!insertAfter("</IXML_VERSION>") && !insertAfter("<BWFXML>")) s = speed + s;
    return std::vector<uint8_t>(s.begin(), s.end());
}

// ---- bext chunk ------------------------------------------------------------

auto build_bext(uint64_t timeReference) -> std::vector<uint8_t> {
    std::vector<uint8_t> b(602, 0);  // version-1 fixed part, no coding history
    const char* originator = "polywav ltc2tc";
    std::memcpy(&b[256], originator, std::strlen(originator));  // Originator[32]
    // TimeReferenceLow / High at offsets 338 / 342.
    uint32_t lo = uint32_t(timeReference & 0xFFFFFFFFull);
    uint32_t hi = uint32_t(timeReference >> 32);
    b[338] = uint8_t(lo); b[339] = uint8_t(lo >> 8); b[340] = uint8_t(lo >> 16); b[341] = uint8_t(lo >> 24);
    b[342] = uint8_t(hi); b[343] = uint8_t(hi >> 8); b[344] = uint8_t(hi >> 16); b[345] = uint8_t(hi >> 24);
    b[346] = 1; b[347] = 0;  // Version = 1
    return b;
}

// ---- rewrite ---------------------------------------------------------------

void copy_payload(std::istream& in, std::ostream& out, uint64_t offset, uint32_t size) {
    in.clear();
    in.seekg(std::streamoff(offset), std::ios::beg);
    std::vector<char> buf(1 << 16);
    uint64_t left = size;
    while (left) {
        std::size_t want = std::size_t(std::min<uint64_t>(buf.size(), left));
        in.read(buf.data(), std::streamsize(want));
        auto got = in.gcount();
        if (got <= 0) throw std::runtime_error("read error copying chunk");
        out.write(buf.data(), got);
        left -= uint64_t(got);
    }
    if (size % 2) out.put('\0');
}

auto read_chunk(std::istream& in, const Chunk& c) -> std::vector<uint8_t> {
    std::vector<uint8_t> v(c.size);
    in.clear();
    in.seekg(std::streamoff(c.payloadOffset), std::ios::beg);
    read_exact(in, v.data(), c.size);
    return v;
}

// Stream the data chunk while dropping one channel (0-based) from each frame.
void write_data_stripped(std::istream& in, const Wav& w, std::ostream& out, uint16_t stripCh) {
    const uint16_t bytesPer = w.bitsPerSample / 8;
    const uint32_t srcBlock = w.blockAlign;
    const uint32_t dstBlock = uint32_t(w.channels - 1) * bytesPer;
    const uint64_t headBytes = uint64_t(stripCh) * bytesPer;               // channels before the dropped one
    const uint64_t tailBytes = uint64_t(w.channels - stripCh - 1) * bytesPer;  // channels after it
    const uint64_t headOff = 0;
    const uint64_t tailSrcOff = headBytes + bytesPer;

    in.clear();
    in.seekg(std::streamoff(w.dataOffset), std::ios::beg);
    const uint64_t BLK = 1u << 15;  // frames per block
    std::vector<uint8_t> src(std::size_t(srcBlock) * BLK);
    std::vector<uint8_t> dst(std::size_t(dstBlock) * BLK);
    uint64_t left = w.frames;
    while (left) {
        uint64_t n = std::min<uint64_t>(BLK, left);
        in.read(reinterpret_cast<char*>(src.data()), std::streamsize(n * srcBlock));
        auto readFrames = uint64_t(in.gcount()) / srcBlock;
        if (readFrames == 0) break;
        for (uint64_t f = 0; f < readFrames; ++f) {
            const uint8_t* sp = src.data() + f * srcBlock;
            uint8_t* dp = dst.data() + f * dstBlock;
            if (headBytes) std::memcpy(dp, sp + headOff, headBytes);
            if (tailBytes) std::memcpy(dp + headBytes, sp + tailSrcOff, tailBytes);
        }
        out.write(reinterpret_cast<char*>(dst.data()), std::streamsize(readFrames * dstBlock));
        left -= readFrames;
    }
}

// strip: when true, drop channel stripCh (0-based) and regenerate fmt / data /
// iXML accordingly. When false, fmt and data pass through untouched. In both
// cases the iXML SPEED block (frame rate) is written, creating an iXML chunk if
// the source had none.
void rewrite(std::istream& in, const Wav& w, const std::string& outPath,
             const std::vector<uint8_t>& bext, bool strip, uint16_t stripCh,
             const Fps& fps, uint64_t timeRef) {
    const Chunk* fmtChunk = nullptr;
    const Chunk* ixmlChunk = nullptr;
    for (const auto& c : w.chunks) {
        if (std::memcmp(c.id, "fmt ", 4) == 0) fmtChunk = &c;
        else if (std::memcmp(c.id, "iXML", 4) == 0) ixmlChunk = &c;
    }
    if (!fmtChunk) throw std::runtime_error("internal: fmt not found");

    const uint16_t bytesPer = w.bitsPerSample / 8;
    const uint16_t outCh = strip ? uint16_t(w.channels - 1) : w.channels;
    const uint64_t outDataBytes = strip ? w.frames * uint64_t(outCh) * bytesPer : w.dataBytes;

    std::vector<uint8_t> newFmt =
        strip ? build_fmt(outCh, w.sampleRate, w.bitsPerSample, w.isFloat)
              : read_chunk(in, *fmtChunk);

    // Assemble the iXML (SPEED block, plus track-list fix-up when stripping).
    std::optional<std::string> origIxml;
    if (ixmlChunk) {
        auto v = read_chunk(in, *ixmlChunk);
        origIxml = std::string(v.begin(), v.end());
    }
    bool ixmlStale = false;
    std::vector<uint8_t> finalIxml =
        assemble_ixml(origIxml, fps, w.sampleRate, w.bitsPerSample, timeRef, strip,
                      int(stripCh) + 1, ixmlStale);

    auto chunkFootprint = [](uint64_t size) -> uint64_t { return 8 + size + (size % 2); };
    uint64_t riffSize = 4;
    riffSize += chunkFootprint(newFmt.size());
    riffSize += chunkFootprint(bext.size());
    for (const auto& c : w.chunks) {
        if (std::memcmp(c.id, "fmt ", 4) == 0) continue;
        if (std::memcmp(c.id, "bext", 4) == 0) continue;
        if (std::memcmp(c.id, "data", 4) == 0) { riffSize += chunkFootprint(outDataBytes); continue; }
        if (std::memcmp(c.id, "iXML", 4) == 0) { riffSize += chunkFootprint(finalIxml.size()); continue; }
        riffSize += chunkFootprint(c.size);
    }
    if (!ixmlChunk) riffSize += chunkFootprint(finalIxml.size());  // new iXML appended
    if (riffSize + 8 > 0xFFFFFFFFull) throw std::runtime_error("output exceeds 4 GB WAV limit");

    std::ofstream out(outPath, std::ios::binary);
    if (!out) throw std::runtime_error("cannot create " + outPath);

    std::vector<uint8_t> hdr;
    wrtag(hdr, "RIFF");
    wr32(hdr, uint32_t(riffSize));
    wrtag(hdr, "WAVE");
    out.write(reinterpret_cast<char*>(hdr.data()), std::streamsize(hdr.size()));

    auto writeChunkHeader = [&](const char* id, uint64_t size) {
        std::vector<uint8_t> h;
        wrtag(h, id);
        wr32(h, uint32_t(size));
        out.write(reinterpret_cast<char*>(h.data()), std::streamsize(h.size()));
    };
    auto writeIxml = [&]() {
        writeChunkHeader("iXML", finalIxml.size());
        out.write(reinterpret_cast<char*>(finalIxml.data()), std::streamsize(finalIxml.size()));
        if (finalIxml.size() % 2) out.put('\0');
    };

    writeChunkHeader("fmt ", newFmt.size());
    out.write(reinterpret_cast<char*>(newFmt.data()), std::streamsize(newFmt.size()));
    if (newFmt.size() % 2) out.put('\0');

    writeChunkHeader("bext", bext.size());
    out.write(reinterpret_cast<const char*>(bext.data()), std::streamsize(bext.size()));

    for (const auto& c : w.chunks) {
        if (std::memcmp(c.id, "fmt ", 4) == 0) continue;
        if (std::memcmp(c.id, "bext", 4) == 0) continue;
        char id[5] = {c.id[0], c.id[1], c.id[2], c.id[3], 0};

        if (std::memcmp(c.id, "data", 4) == 0) {
            writeChunkHeader("data", outDataBytes);
            if (strip) {
                write_data_stripped(in, w, out, stripCh);
                if (outDataBytes % 2) out.put('\0');
            } else {
                copy_payload(in, out, c.payloadOffset, c.size);
            }
        } else if (std::memcmp(c.id, "iXML", 4) == 0) {
            writeIxml();
        } else {
            writeChunkHeader(id, c.size);
            copy_payload(in, out, c.payloadOffset, c.size);
        }
    }
    if (!ixmlChunk) writeIxml();  // source had none; add it now
    if (!out) throw std::runtime_error("write error on " + outPath);
    if (ixmlStale)
        std::cerr << "warning: iXML TRACK_LIST could not be parsed; channel labels may be stale\n";
}

}  // namespace

namespace wavcore {

Ltc2TcResult ltc_to_metadata(const std::string& inPath, const std::string& outPath,
                             const Ltc2TcOptions& opt, const LogFn& log, const ProgressFn& progress) {
    auto note = [&](const std::string& m) { if (log) log(m); };
    if (progress) progress(0.0);

    std::ifstream in(inPath, std::ios::binary);
    if (!in) throw std::runtime_error("cannot open " + inPath);
    Wav w = parse(in);

    uint64_t window = uint64_t(w.sampleRate) * 12;  // decode from first ~12 s
    uint16_t ch = 0;
    std::optional<DecodeResult> dec;
    bool autoPicked = false;

    if (opt.tcChannel > 0) {
        ch = uint16_t(opt.tcChannel - 1);
        if (ch >= w.channels) throw std::runtime_error("timecode channel out of range");
        auto sig = extract_channel(in, w, ch, window);
        dec = decode_ltc(sig, w.sampleRate);
        if (!dec)
            throw std::runtime_error("could not decode LTC on channel " + std::to_string(ch + 1));
    } else {
        // Auto-detect: scan from the last channel down (TC is conventionally last).
        for (int c = int(w.channels) - 1; c >= 0; --c) {
            auto sig = extract_channel(in, w, uint16_t(c), window);
            auto d = decode_ltc(sig, w.sampleRate);
            if (d) { ch = uint16_t(c); dec = d; autoPicked = true; break; }
        }
        if (!dec)
            throw std::runtime_error("could not find an LTC signal on any of the " +
                                     std::to_string(w.channels) + " channels; "
                                     "specify the channel if you know which it is");
    }
    if (progress) progress(0.5);

    Fps fps = resolve_fps(opt.fps, dec->measuredFps, dec->dropFlag);

    int64_t tcSamples = tc_to_samples(dec->tc, fps, w.sampleRate);
    int64_t timeRef = tcSamples - int64_t(dec->startSample);  // sample-accurate position of sample 0
    if (timeRef < 0) { note("warning: computed TimeReference negative; clamped to 0"); timeRef = 0; }

    int64_t frameNumber = int64_t(std::floor(double(timeRef) / w.sampleRate * fps.exact + 1e-6));
    int64_t alignedRef = std::llround(double(frameNumber) / fps.exact * w.sampleRate);
    int64_t subFrame = timeRef - alignedRef;
    if (opt.frameAlign) timeRef = alignedRef;

    if (opt.stripTc && w.channels < 2)
        throw std::runtime_error("stripping the timecode channel needs at least 2 channels");

    auto bext = build_bext(uint64_t(timeRef));
    rewrite(in, w, outPath, bext, opt.stripTc, ch, fps, uint64_t(timeRef));
    if (progress) progress(1.0);

    Ltc2TcResult r;
    r.ltcChannel = ch + 1;
    r.totalChannels = w.channels;
    r.autoPicked = autoPicked;
    r.fpsLabel = fps.label;
    r.measuredFps = dec->measuredFps;
    r.anchorH = dec->tc.h; r.anchorM = dec->tc.m; r.anchorS = dec->tc.s; r.anchorF = dec->tc.f;
    r.anchorDrop = dec->tc.drop;
    r.anchorSample = dec->startSample;
    r.startTc = samples_to_tc_string(timeRef, fps, w.sampleRate);
    r.subFrame = subFrame;
    r.frameAligned = opt.frameAlign;
    r.timeReference = timeRef;
    r.sampleRate = w.sampleRate;
    r.outChannels = opt.stripTc ? int(w.channels) - 1 : int(w.channels);
    r.stripped = opt.stripTc;
    return r;
}

}  // namespace wavcore
