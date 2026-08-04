// wavcore — shared library behind the polywav / ltc2tc CLIs and the GUI.
// Two operations: combine mono WAVs into one interleaved (poly) WAV, and read
// SMPTE LTC from a channel and stamp it into the file's BWF metadata.
//
// The heavy lifting lives in poly_core.cpp and ltc_core.cpp; this header is the
// only surface the front-ends depend on. Both functions throw std::runtime_error
// on failure and report progress (0..1) and human-readable notes via optional
// callbacks.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace wavcore {

using LogFn = std::function<void(const std::string&)>;
using ProgressFn = std::function<void(double)>;  // fraction complete, 0..1

// ---- combine (polywav) ----------------------------------------------------

struct CombineResult {
    std::uint16_t channels = 0;
    std::uint32_t sampleRate = 0;
    std::uint16_t bitsPerSample = 0;
    bool isFloat = false;
    std::uint64_t frames = 0;
    bool ragged = false;  // inputs differed in length and were padded
    std::vector<std::pair<std::string, std::uint16_t>> inputChannels;  // path, channel count
};

// Interleave inputs (channel order follows argument order) into outPath. Names,
// when given, are written to an iXML TRACK_LIST.
CombineResult combine(const std::vector<std::string>& inputs, const std::string& outPath,
                      const std::vector<std::string>& names = {}, const LogFn& log = {},
                      const ProgressFn& progress = {});

// ---- LTC -> metadata (ltc2tc) ---------------------------------------------

struct Ltc2TcOptions {
    int tcChannel = -1;   // 1-based LTC channel; -1 => auto-detect
    std::string fps;      // "" => auto; else 23.976|24|25|29.97|29.97df|30
    bool stripTc = false; // remove the LTC channel from the output
    bool frameAlign = false;
};

struct Ltc2TcResult {
    int ltcChannel = 0;      // 1-based channel LTC was read from
    int totalChannels = 0;
    bool autoPicked = false;
    std::string fpsLabel;
    double measuredFps = 0;
    int anchorH = 0, anchorM = 0, anchorS = 0, anchorF = 0;  // first decoded frame
    bool anchorDrop = false;
    std::uint64_t anchorSample = 0;
    std::string startTc;     // timecode of sample 0
    std::int64_t subFrame = 0;
    bool frameAligned = false;
    std::int64_t timeReference = 0;  // samples since midnight, written to bext
    std::uint32_t sampleRate = 0;
    int outChannels = 0;
    bool stripped = false;
};

Ltc2TcResult ltc_to_metadata(const std::string& inPath, const std::string& outPath,
                             const Ltc2TcOptions& opt, const LogFn& log = {},
                             const ProgressFn& progress = {});

// ---- split (poly -> per-channel mono) -------------------------------------

struct SplitResult {
    std::uint16_t channels = 0;
    std::uint32_t sampleRate = 0;
    std::uint16_t bitsPerSample = 0;
    bool isFloat = false;
    std::uint64_t frames = 0;
    std::vector<std::string> outputPaths;
};

// Write one mono WAV per channel into outDir. File names are
// "<stem>_<label>.wav" where stem is baseName (or derived from inPath) and label
// is names[i], else the input's iXML track name, else the channel number.
SplitResult split(const std::string& inPath, const std::string& outDir,
                  const std::string& baseName = {}, const std::vector<std::string>& names = {},
                  const LogFn& log = {}, const ProgressFn& progress = {});

}  // namespace wavcore
