// polywav — combine several single-track WAV files into one interleaved
// (poly) WAV. Channel order in the output follows the order of the input
// files on the command line.
//
// Intended use: three monos (left, right, LTC audio timecode) -> one poly
// WAV for import into Tentacle Sync Studio, which auto-detects the LTC
// channel. No bext/iXML is required for that; iXML track names are optional
// (--names) purely so downstream tools show meaningful channel labels.
//
// Build:  g++ -std=c++20 -O2 -Wall -Wextra polywav.cpp -o polywav
// Usage:  polywav [-o out.wav] [--names "Left,Right,TC"] in1.wav in2.wav ...
//
// Notes / limitations:
//   * Interleaving is a byte-level operation, so this is format-agnostic:
//     16/24/32-bit PCM and 32-bit float all work, as long as every input
//     shares the same sample rate, bit depth, and sample format.
//   * Inputs of unequal length are padded with silence to the longest one
//     (a warning is printed). Nothing is truncated, so timecode never gets
//     clipped.
//   * Output is capped at ~4 GB (standard RIFF). Beyond that you'd need
//     RF64/BW64, which is not implemented.

#include "wavcore.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using std::uint8_t;
using std::uint16_t;
using std::uint32_t;
using std::uint64_t;

// ---- little-endian read/write helpers ------------------------------------

auto rd16(const uint8_t* p) -> uint16_t {
    return uint16_t(p[0] | (uint16_t(p[1]) << 8));
}
auto rd32(const uint8_t* p) -> uint32_t {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) |
           (uint32_t(p[3]) << 24);
}
void wr16(std::vector<uint8_t>& b, uint16_t v) {
    b.push_back(uint8_t(v));
    b.push_back(uint8_t(v >> 8));
}
void wr32(std::vector<uint8_t>& b, uint32_t v) {
    b.push_back(uint8_t(v));
    b.push_back(uint8_t(v >> 8));
    b.push_back(uint8_t(v >> 16));
    b.push_back(uint8_t(v >> 24));
}
void wrtag(std::vector<uint8_t>& b, const char* t) { b.insert(b.end(), t, t + 4); }

void read_exact(std::istream& in, void* dst, std::size_t n) {
    in.read(reinterpret_cast<char*>(dst), std::streamsize(n));
    if (std::size_t(in.gcount()) != n) throw std::runtime_error("unexpected end of file");
}

// ---- input parsing --------------------------------------------------------

struct WavInput {
    std::string path;
    uint16_t channels = 0;
    uint32_t sampleRate = 0;
    uint16_t bitsPerSample = 0;
    bool isFloat = false;
    uint16_t blockAlign = 0;
    uint64_t dataOffset = 0;
    uint64_t dataBytes = 0;
    uint64_t frames = 0;
    std::ifstream stream;
};

void parse(WavInput& w) {
    w.stream.open(w.path, std::ios::binary);
    if (!w.stream) throw std::runtime_error("cannot open " + w.path);

    uint8_t hdr[12];
    read_exact(w.stream, hdr, 12);
    if (std::memcmp(hdr, "RIFF", 4) != 0 || std::memcmp(hdr + 8, "WAVE", 4) != 0) {
        if (std::memcmp(hdr, "RF64", 4) == 0)
            throw std::runtime_error(w.path + ": RF64/BW64 input is not supported");
        throw std::runtime_error(w.path + ": not a RIFF/WAVE file");
    }

    bool haveFmt = false, haveData = false;
    while (w.stream) {
        uint8_t ch[8];
        w.stream.read(reinterpret_cast<char*>(ch), 8);
        if (w.stream.gcount() != 8) break;  // clean EOF between chunks
        uint32_t sz = rd32(ch + 4);

        if (std::memcmp(ch, "fmt ", 4) == 0) {
            if (sz < 16) throw std::runtime_error(w.path + ": short fmt chunk");
            std::vector<uint8_t> f(sz);
            read_exact(w.stream, f.data(), sz);
            uint16_t fmt = rd16(&f[0]);
            w.channels = rd16(&f[2]);
            w.sampleRate = rd32(&f[4]);
            w.bitsPerSample = rd16(&f[14]);
            if (fmt == 1) {
                w.isFloat = false;
            } else if (fmt == 3) {
                w.isFloat = true;
            } else if (fmt == 0xFFFE) {  // WAVE_FORMAT_EXTENSIBLE
                if (sz < 40) throw std::runtime_error(w.path + ": truncated EXTENSIBLE fmt");
                w.isFloat = (rd16(&f[24]) == 3);  // subformat GUID first field
            } else {
                throw std::runtime_error(w.path + ": unsupported audio format code");
            }
            if (sz % 2) w.stream.seekg(1, std::ios::cur);
            haveFmt = true;
        } else if (std::memcmp(ch, "data", 4) == 0) {
            w.dataOffset = uint64_t(w.stream.tellg());
            w.dataBytes = sz;
            w.stream.seekg(std::streamoff(sz + (sz % 2)), std::ios::cur);
            haveData = true;
        } else {
            w.stream.seekg(std::streamoff(sz + (sz % 2)), std::ios::cur);
        }
    }

    if (!haveFmt) throw std::runtime_error(w.path + ": missing fmt chunk");
    if (!haveData) throw std::runtime_error(w.path + ": missing data chunk");
    if (w.bitsPerSample == 0 || w.bitsPerSample % 8)
        throw std::runtime_error(w.path + ": unsupported bit depth");

    w.blockAlign = uint16_t(w.channels * (w.bitsPerSample / 8));
    if (w.blockAlign == 0) throw std::runtime_error(w.path + ": zero block align");
    w.frames = w.dataBytes / w.blockAlign;
}

// ---- optional iXML track list --------------------------------------------

auto xml_escape(const std::string& s) -> std::string {
    std::string o;
    for (char c : s) {
        switch (c) {
            case '&': o += "&amp;"; break;
            case '<': o += "&lt;"; break;
            case '>': o += "&gt;"; break;
            default: o += c;
        }
    }
    return o;
}

auto build_ixml(const std::vector<std::string>& names, uint32_t outCh) -> std::vector<uint8_t> {
    std::ostringstream s;
    s << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\r\n<BWFXML>\r\n"
      << "<IXML_VERSION>1.5</IXML_VERSION>\r\n<TRACK_LIST>\r\n<TRACK_COUNT>" << outCh
      << "</TRACK_COUNT>\r\n";
    for (uint32_t c = 1; c <= outCh; ++c) {
        std::string nm = (c <= names.size()) ? names[c - 1] : ("Track" + std::to_string(c));
        s << "<TRACK>\r\n<CHANNEL_INDEX>" << c << "</CHANNEL_INDEX>\r\n<INTERLEAVE_INDEX>" << c
          << "</INTERLEAVE_INDEX>\r\n<NAME>" << xml_escape(nm) << "</NAME>\r\n</TRACK>\r\n";
    }
    s << "</TRACK_LIST>\r\n</BWFXML>\r\n";
    std::string str = s.str();
    return {str.begin(), str.end()};
}

// ---- combine --------------------------------------------------------------

void combine_impl(std::vector<WavInput>& ins, const std::string& outPath,
                  const std::vector<std::string>& names, const wavcore::LogFn& log,
                  const wavcore::ProgressFn& progress, wavcore::CombineResult& result) {
    const uint16_t bps = ins[0].bitsPerSample;
    const uint32_t sr = ins[0].sampleRate;
    const bool isFloat = ins[0].isFloat;
    const uint16_t bytesPer = bps / 8;

    uint32_t outCh = 0;
    uint64_t outFrames = 0;
    for (auto& w : ins) {
        if (w.sampleRate != sr)
            throw std::runtime_error(w.path + ": sample rate mismatch (" +
                                     std::to_string(w.sampleRate) + " vs " + std::to_string(sr) + ")");
        if (w.bitsPerSample != bps)
            throw std::runtime_error(w.path + ": bit depth mismatch");
        if (w.isFloat != isFloat)
            throw std::runtime_error(w.path + ": sample format (int/float) mismatch");
        outCh += w.channels;
        outFrames = std::max(outFrames, w.frames);
    }

    bool ragged = false;
    for (auto& w : ins)
        if (w.frames != outFrames) ragged = true;
    if (ragged && log)
        log("warning: inputs differ in length; shorter tracks padded with silence to " +
            std::to_string(outFrames) + " frames");
    result.ragged = ragged;

    const uint32_t outBlock = outCh * bytesPer;
    const uint64_t outData = outFrames * uint64_t(outBlock);

    const bool ext = (outCh > 2) || (bps > 16);
    const uint32_t fmtSize = ext ? 40 : 16;

    std::vector<uint8_t> ixml;
    if (!names.empty()) ixml = build_ixml(names, outCh);
    const uint64_t ixmlChunk = ixml.empty() ? 0 : (8 + ixml.size() + (ixml.size() % 2));

    const uint64_t riffSize =
        4 + (8 + fmtSize) + (8 + outData) + (outData % 2) + ixmlChunk;
    if (riffSize + 8 > 0xFFFFFFFFull)
        throw std::runtime_error("output would exceed the ~4 GB WAV limit; needs RF64/BW64");

    std::ofstream out(outPath, std::ios::binary);
    if (!out) throw std::runtime_error("cannot create " + outPath);

    std::vector<uint8_t> h;
    wrtag(h, "RIFF");
    wr32(h, uint32_t(riffSize));
    wrtag(h, "WAVE");
    wrtag(h, "fmt ");
    wr32(h, fmtSize);
    wr16(h, uint16_t(ext ? 0xFFFE : (isFloat ? 3 : 1)));
    wr16(h, uint16_t(outCh));
    wr32(h, sr);
    wr32(h, sr * outBlock);        // byteRate
    wr16(h, uint16_t(outBlock));   // blockAlign
    wr16(h, bps);
    if (ext) {
        wr16(h, 22);   // cbSize
        wr16(h, bps);  // validBitsPerSample
        wr32(h, 0);    // channelMask 0 = unspecified (matches field recorders)
        wr16(h, uint16_t(isFloat ? 3 : 1));  // subformat GUID: Data1 low
        wr16(h, 0x0000);                      //                 Data1 high
        wr16(h, 0x0000);                      //                 Data2
        wr16(h, 0x0010);                      //                 Data3
        static const uint8_t guidTail[8] = {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71};
        h.insert(h.end(), guidTail, guidTail + 8);
    }
    wrtag(h, "data");
    wr32(h, uint32_t(outData));
    out.write(reinterpret_cast<char*>(h.data()), std::streamsize(h.size()));

    // Stream the interleave in blocks of frames.
    for (auto& w : ins) {
        w.stream.clear();
        w.stream.seekg(std::streamoff(w.dataOffset), std::ios::beg);
    }
    const uint64_t BLK = 1u << 16;
    std::vector<uint8_t> outBuf;
    std::vector<std::vector<uint8_t>> inBuf(ins.size());
    uint64_t done = 0;
    while (done < outFrames) {
        uint64_t n = std::min<uint64_t>(BLK, outFrames - done);
        outBuf.assign(std::size_t(n * outBlock), 0);
        for (std::size_t i = 0; i < ins.size(); ++i) {
            auto& w = ins[i];
            uint64_t avail = (w.frames > done) ? std::min<uint64_t>(n, w.frames - done) : 0;
            inBuf[i].assign(std::size_t(n * w.blockAlign), 0);
            if (avail)
                w.stream.read(reinterpret_cast<char*>(inBuf[i].data()),
                              std::streamsize(avail * w.blockAlign));
        }
        for (uint64_t f = 0; f < n; ++f) {
            uint8_t* op = outBuf.data() + f * outBlock;
            uint32_t col = 0;
            for (std::size_t i = 0; i < ins.size(); ++i) {
                uint16_t ib = ins[i].blockAlign;
                std::memcpy(op + col, inBuf[i].data() + f * ib, ib);
                col += ib;
            }
        }
        out.write(reinterpret_cast<char*>(outBuf.data()), std::streamsize(outBuf.size()));
        done += n;
        if (progress) progress(double(done) / double(outFrames ? outFrames : 1));
    }
    if (outData % 2) out.put('\0');  // data chunk pad byte

    if (!ixml.empty()) {
        std::vector<uint8_t> c;
        wrtag(c, "iXML");
        wr32(c, uint32_t(ixml.size()));
        out.write(reinterpret_cast<char*>(c.data()), std::streamsize(c.size()));
        out.write(reinterpret_cast<char*>(ixml.data()), std::streamsize(ixml.size()));
        if (ixml.size() % 2) out.put('\0');
    }

    if (!out) throw std::runtime_error("write error on " + outPath);

    result.channels = uint16_t(outCh);
    result.sampleRate = sr;
    result.bitsPerSample = bps;
    result.isFloat = isFloat;
    result.frames = outFrames;
    result.ragged = ragged;
    result.inputChannels.clear();
    for (auto& w : ins) result.inputChannels.emplace_back(w.path, w.channels);
}

}  // namespace

namespace wavcore {

CombineResult combine(const std::vector<std::string>& inputs, const std::string& outPath,
                      const std::vector<std::string>& names, const LogFn& log,
                      const ProgressFn& progress) {
    if (inputs.size() < 2) throw std::runtime_error("need at least two input WAV files");
    std::vector<WavInput> ins(inputs.size());
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        ins[i].path = inputs[i];
        parse(ins[i]);
    }
    CombineResult result{};
    combine_impl(ins, outPath, names, log, progress, result);
    return result;
}

}  // namespace wavcore
