// split_core.cpp — deinterleave a poly WAV into one mono WAV per channel.
// Byte-level copy like the combiner in reverse, so it is format-agnostic
// (16/24/32-bit PCM and float). Channel labels come from the caller, else the
// input's iXML TRACK_LIST, else the channel number.
#include "wavcore.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using std::uint8_t;
using std::uint16_t;
using std::uint32_t;
using std::uint64_t;

uint16_t rd16(const uint8_t* p) { return uint16_t(p[0] | (uint16_t(p[1]) << 8)); }
uint32_t rd32(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
void wr16(std::vector<uint8_t>& b, uint16_t v) { b.push_back(uint8_t(v)); b.push_back(uint8_t(v >> 8)); }
void wr32(std::vector<uint8_t>& b, uint32_t v) {
    b.push_back(uint8_t(v)); b.push_back(uint8_t(v >> 8));
    b.push_back(uint8_t(v >> 16)); b.push_back(uint8_t(v >> 24));
}
void wrtag(std::vector<uint8_t>& b, const char* t) { b.insert(b.end(), t, t + 4); }
void read_exact(std::istream& in, void* d, std::size_t n) {
    in.read(reinterpret_cast<char*>(d), std::streamsize(n));
    if (std::size_t(in.gcount()) != n) throw std::runtime_error("unexpected end of file");
}

struct Info {
    uint16_t channels = 0;
    uint32_t sampleRate = 0;
    uint16_t bits = 0;
    bool isFloat = false;
    uint16_t blockAlign = 0;
    uint64_t dataOffset = 0, dataBytes = 0, frames = 0;
    std::string ixml;
};

Info parse(std::istream& in) {
    Info w;
    uint8_t hdr[12];
    read_exact(in, hdr, 12);
    if (std::memcmp(hdr, "RIFF", 4) != 0 || std::memcmp(hdr + 8, "WAVE", 4) != 0) {
        if (std::memcmp(hdr, "RF64", 4) == 0) throw std::runtime_error("RF64/BW64 not supported");
        throw std::runtime_error("not a RIFF/WAVE file");
    }
    bool haveFmt = false, haveData = false;
    while (in) {
        uint8_t ch[8];
        in.read(reinterpret_cast<char*>(ch), 8);
        if (in.gcount() != 8) break;
        uint32_t sz = rd32(ch + 4);
        uint64_t payload = uint64_t(in.tellg());
        if (std::memcmp(ch, "fmt ", 4) == 0) {
            if (sz < 16) throw std::runtime_error("short fmt chunk");
            std::vector<uint8_t> f(sz);
            read_exact(in, f.data(), sz);
            uint16_t fmt = rd16(&f[0]);
            w.channels = rd16(&f[2]);
            w.sampleRate = rd32(&f[4]);
            w.bits = rd16(&f[14]);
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
        } else if (std::memcmp(ch, "iXML", 4) == 0) {
            std::vector<uint8_t> x(sz);
            read_exact(in, x.data(), sz);
            w.ixml.assign(x.begin(), x.end());
            if (sz % 2) in.seekg(1, std::ios::cur);
        } else {
            in.seekg(std::streamoff(sz + (sz % 2)), std::ios::cur);
        }
    }
    if (!haveFmt) throw std::runtime_error("missing fmt chunk");
    if (!haveData) throw std::runtime_error("missing data chunk");
    if (w.bits == 0 || w.bits % 8) throw std::runtime_error("unsupported bit depth");
    w.blockAlign = uint16_t(w.channels * (w.bits / 8));
    if (w.blockAlign == 0) throw std::runtime_error("zero block align");
    w.frames = w.dataBytes / w.blockAlign;
    return w;
}

// Best-effort per-channel names from an iXML TRACK_LIST.
std::vector<std::string> ixml_names(const std::string& s, uint16_t channels) {
    std::vector<std::string> names(channels);
    if (s.empty()) return names;
    auto between = [](const std::string& blk, const char* a, const char* b) -> std::string {
        auto pa = blk.find(a);
        if (pa == std::string::npos) return {};
        pa += std::strlen(a);
        auto pb = blk.find(b, pa);
        if (pb == std::string::npos) return {};
        return blk.substr(pa, pb - pa);
    };
    std::size_t pos = 0;
    while (true) {
        auto t = s.find("<TRACK>", pos);
        if (t == std::string::npos) break;
        auto e = s.find("</TRACK>", t);
        if (e == std::string::npos) break;
        std::string blk = s.substr(t, e - t);
        std::string idxS = between(blk, "<INTERLEAVE_INDEX>", "</INTERLEAVE_INDEX>");
        if (idxS.empty()) idxS = between(blk, "<CHANNEL_INDEX>", "</CHANNEL_INDEX>");
        std::string nm = between(blk, "<NAME>", "</NAME>");
        if (!idxS.empty()) {
            int idx = std::atoi(idxS.c_str());
            if (idx >= 1 && idx <= int(channels) && !nm.empty()) names[idx - 1] = nm;
        }
        pos = e + 8;
    }
    return names;
}

std::string sanitize(std::string s) {
    for (char& c : s)
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-' && c != '_' && c != ' ') c = '_';
    while (!s.empty() && s.back() == ' ') s.pop_back();
    while (!s.empty() && s.front() == ' ') s.erase(s.begin());
    return s;
}

std::vector<uint8_t> mono_fmt(uint32_t sr, uint16_t bits, bool isFloat) {
    std::vector<uint8_t> h;  // plain PCM/float, 16-byte fmt (mono needs no EXTENSIBLE)
    wr16(h, uint16_t(isFloat ? 3 : 1));
    wr16(h, 1);
    wr32(h, sr);
    wr32(h, sr * (bits / 8));   // byteRate
    wr16(h, uint16_t(bits / 8));  // blockAlign
    wr16(h, bits);
    return h;
}

}  // namespace

namespace wavcore {

SplitResult split(const std::string& inPath, const std::string& outDir,
                  const std::string& baseName, const std::vector<std::string>& names,
                  const LogFn& log, const ProgressFn& progress) {
    std::ifstream in(inPath, std::ios::binary);
    if (!in) throw std::runtime_error("cannot open " + inPath);
    Info w = parse(in);

    std::string stem = baseName;
    if (stem.empty()) {
        auto slash = inPath.find_last_of("/\\");
        std::string fn = slash == std::string::npos ? inPath : inPath.substr(slash + 1);
        auto dot = fn.find_last_of('.');
        stem = dot == std::string::npos ? fn : fn.substr(0, dot);
    }
    auto ix = ixml_names(w.ixml, w.channels);

    const uint16_t bytesPer = w.bits / 8;
    const uint64_t monoData = w.frames * bytesPer;
    const std::string sep =
        (outDir.empty() || outDir.back() == '/' || outDir.back() == '\\') ? "" : "/";

    std::vector<std::string> paths(w.channels);
    std::vector<std::ofstream> outs(w.channels);
    for (uint16_t c = 0; c < w.channels; ++c) {
        std::string label = (c < names.size() && !names[c].empty()) ? names[c]
                            : (!ix[c].empty() ? ix[c] : ("ch" + std::to_string(c + 1)));
        paths[c] = outDir + sep + stem + "_" + sanitize(label) + ".wav";
        outs[c].open(paths[c], std::ios::binary);
        if (!outs[c]) throw std::runtime_error("cannot create " + paths[c]);

        std::vector<uint8_t> h;
        wrtag(h, "RIFF");
        wr32(h, uint32_t(4 + (8 + 16) + (8 + monoData) + (monoData % 2)));
        wrtag(h, "WAVE");
        wrtag(h, "fmt ");
        wr32(h, 16);
        auto fm = mono_fmt(w.sampleRate, w.bits, w.isFloat);
        h.insert(h.end(), fm.begin(), fm.end());
        wrtag(h, "data");
        wr32(h, uint32_t(monoData));
        outs[c].write(reinterpret_cast<char*>(h.data()), std::streamsize(h.size()));
        if (log) log("writing " + paths[c]);
    }

    in.clear();
    in.seekg(std::streamoff(w.dataOffset), std::ios::beg);
    const uint64_t BLK = 1u << 16;
    std::vector<uint8_t> inBuf;
    std::vector<std::vector<uint8_t>> outBuf(w.channels);
    uint64_t done = 0;
    while (done < w.frames) {
        uint64_t want = std::min<uint64_t>(BLK, w.frames - done);
        inBuf.assign(std::size_t(want * w.blockAlign), 0);
        in.read(reinterpret_cast<char*>(inBuf.data()), std::streamsize(want * w.blockAlign));
        uint64_t n = std::min<uint64_t>(want, uint64_t(in.gcount()) / w.blockAlign);
        if (n == 0) break;
        for (uint16_t c = 0; c < w.channels; ++c) outBuf[c].assign(std::size_t(n * bytesPer), 0);
        for (uint64_t f = 0; f < n; ++f) {
            const uint8_t* ip = inBuf.data() + f * w.blockAlign;
            for (uint16_t c = 0; c < w.channels; ++c)
                std::memcpy(outBuf[c].data() + f * bytesPer, ip + c * bytesPer, bytesPer);
        }
        for (uint16_t c = 0; c < w.channels; ++c)
            outs[c].write(reinterpret_cast<char*>(outBuf[c].data()), std::streamsize(n * bytesPer));
        done += n;
        if (progress) progress(double(done) / double(w.frames ? w.frames : 1));
        if (n < want) break;
    }
    for (uint16_t c = 0; c < w.channels; ++c) {
        if (monoData % 2) outs[c].put('\0');
        if (!outs[c]) throw std::runtime_error("write error on " + paths[c]);
    }

    SplitResult r;
    r.channels = w.channels;
    r.sampleRate = w.sampleRate;
    r.bitsPerSample = w.bits;
    r.isFloat = w.isFloat;
    r.frames = w.frames;
    r.outputPaths = paths;
    return r;
}

}  // namespace wavcore
