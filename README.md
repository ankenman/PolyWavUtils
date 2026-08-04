# PolyWav Utils

A macOS utility for working with poly (multi-channel interleaved) WAV files. Built with SwiftUI and a C++ audio core.

## Features

### Combine
Interleave two or more mono (or poly) WAV files into a single multi-channel WAV. Channel order follows the track list. Track names are written to the file's iXML `TRACK_LIST` metadata so downstream tools can identify each channel.

### Split
Explode a poly WAV into one mono file per channel. Output filenames are derived from the iXML track names when present, otherwise the channel number. A custom base name can be specified to override the default (which comes from the input filename).

### Timecode
Read SMPTE LTC from one channel of a poly WAV, compute the start timecode, and stamp it into the output file's BWF `TimeReference` metadata field. The LTC channel can be auto-detected or specified manually. Optionally strip the LTC track from the output. Frame-alignment snapping is also supported.

### Playback
Load a poly WAV and audition individual channels in real time. Each channel has independent **Solo** and **Mute** controls. Multiple channels can be soloed simultaneously. A scrub bar and play/pause/stop transport are provided. Track names are read from iXML metadata when available.

## Requirements

- macOS 14 or later
- Xcode 15 or later

## Building

Open `PolyWavUtils.xcodeproj` in Xcode and build the `PolyWavUtils` target. No external dependencies or package manager setup required — the C++ audio core (`wavcore`) is compiled directly as part of the Xcode target.

## Sandbox & Notarization

The app runs in the macOS App Sandbox with user-selected file read/write access. All output paths must be chosen via the Save As… or Choose… panel; typed paths are not supported due to sandbox restrictions. The app is structured to be notarization-compatible.

## Architecture

| Layer | Files |
|---|---|
| UI (SwiftUI) | `CombineTab.swift`, `SplitTab.swift`, `TimecodeTab.swift`, `PlaybackTab.swift`, `Shared.swift` |
| Swift ↔ C bridge | `WavCoreBridge.swift`, `PolyWavUtils-Bridging-Header.h`, `include/wavcore_c.h`, `wavcore_c.cpp` |
| C++ audio core | `poly_core.cpp`, `split_core.cpp`, `ltc_core.cpp`, `wavcore.h` |

The C++ core is exposed to Swift through a flat C API (`wavcore_c.h`) to avoid C++ ABI issues across the language boundary. Callbacks for logging and progress reporting are passed as function pointers with an opaque context pointer.
