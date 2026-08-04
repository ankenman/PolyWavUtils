import AVFoundation
import Combine
import SwiftUI

// MARK: - Model

@MainActor
final class PlaybackModel: ObservableObject {
    @Published var filePath: String = ""
    @Published var channelNames: [String] = []
    @Published var duration: Double = 0
    @Published var isLoaded: Bool = false
    @Published var loadError: String = ""
    @Published var soloedChannels: Set<Int> = []
    @Published var mutedChannels: Set<Int> = []
    @Published var isPlaying: Bool = false
    @Published var currentTime: Double = 0

    private var engine = AVAudioEngine()
    private var playerNodes: [AVAudioPlayerNode] = []
    private var channelMixers: [AVAudioMixerNode] = []
    private var channelBuffers: [AVAudioPCMBuffer] = []
    private var sampleRate: Double = 44100
    private var totalFrames: AVAudioFrameCount = 0
    private var playStartFrame: AVAudioFramePosition = 0
    private var progressTimer: Timer?
    var isScrubbing = false

    // MARK: Loading

    func loadFile(_ path: String) {
        tearDown()
        loadError = ""
        isLoaded = false
        guard !path.isEmpty else { return }
        do {
            let url = URL(fileURLWithPath: path)
            let file = try AVAudioFile(forReading: url)
            let fmt = file.processingFormat
            let chCount = Int(fmt.channelCount)
            sampleRate = fmt.sampleRate
            totalFrames = AVAudioFrameCount(file.length)
            guard totalFrames > 0 else { loadError = "Empty audio file."; return }
            duration = Double(totalFrames) / sampleRate

            let polyBuf = AVAudioPCMBuffer(pcmFormat: fmt, frameCapacity: totalFrames)!
            try file.read(into: polyBuf)
            polyBuf.frameLength = totalFrames

            let monoFmt = AVAudioFormat(standardFormatWithSampleRate: sampleRate, channels: 1)!
            channelBuffers = (0..<chCount).map { i in
                let buf = AVAudioPCMBuffer(pcmFormat: monoFmt, frameCapacity: totalFrames)!
                buf.frameLength = totalFrames
                if let src = polyBuf.floatChannelData, let dst = buf.floatChannelData {
                    memcpy(dst[0], src[i], Int(totalFrames) * MemoryLayout<Float>.size)
                }
                return buf
            }

            channelNames = ixmlChannelNames(url: url, count: chCount)
            soloedChannels = []
            mutedChannels = []
            currentTime = 0
            isLoaded = true
            buildEngine()
        } catch {
            loadError = error.localizedDescription
        }
    }

    private func buildEngine() {
        engine = AVAudioEngine()
        playerNodes = []
        channelMixers = []
        let monoFmt = AVAudioFormat(standardFormatWithSampleRate: sampleRate, channels: 1)!
        let main = engine.mainMixerNode
        for _ in channelBuffers {
            let player = AVAudioPlayerNode()
            let mixer = AVAudioMixerNode()
            engine.attach(player)
            engine.attach(mixer)
            engine.connect(player, to: mixer, format: monoFmt)
            engine.connect(mixer, to: main, format: monoFmt)
            playerNodes.append(player)
            channelMixers.append(mixer)
        }
        do { try engine.start() }
        catch { loadError = "Audio engine: \(error.localizedDescription)" }
    }

    private func tearDown() {
        stopTimer()
        for player in playerNodes { player.stop() }
        engine.stop()
        playerNodes = []
        channelMixers = []
        channelBuffers = []
        isPlaying = false
        isLoaded = false
    }

    // MARK: Solo / Mute

    func toggleSolo(_ ch: Int) {
        if soloedChannels.contains(ch) { soloedChannels.remove(ch) }
        else { soloedChannels.insert(ch) }
        applyVolumes()
    }

    func toggleMute(_ ch: Int) {
        if mutedChannels.contains(ch) { mutedChannels.remove(ch) }
        else { mutedChannels.insert(ch) }
        applyVolumes()
    }

    func isActive(_ ch: Int) -> Bool {
        soloedChannels.isEmpty ? !mutedChannels.contains(ch) : soloedChannels.contains(ch)
    }

    private func applyVolumes() {
        for (i, mix) in channelMixers.enumerated() {
            mix.outputVolume = isActive(i) ? 1.0 : 0.0
        }
    }

    // MARK: Transport

    func togglePlayback() {
        isPlaying ? pausePlayback() : startPlayback(from: currentTime)
    }

    func startPlayback(from time: Double) {
        guard isLoaded, !channelBuffers.isEmpty else { return }
        for player in playerNodes { player.stop() }

        let startSample = Int(max(0, min(AVAudioFramePosition(time * sampleRate),
                                        AVAudioFramePosition(totalFrames) - 1)))
        playStartFrame = AVAudioFramePosition(startSample)

        for (i, player) in playerNodes.enumerated() {
            let src = channelBuffers[i]
            let count = Int(src.frameLength) - startSample
            guard count > 0 else { continue }
            let sub = AVAudioPCMBuffer(pcmFormat: src.format, frameCapacity: AVAudioFrameCount(count))!
            sub.frameLength = AVAudioFrameCount(count)
            if let sp = src.floatChannelData, let dp = sub.floatChannelData {
                memcpy(dp[0], sp[0].advanced(by: startSample), count * MemoryLayout<Float>.size)
            }
            player.scheduleBuffer(sub, completionHandler: nil)
        }

        applyVolumes()
        let at = AVAudioTime(hostTime: mach_absolute_time() + machTicks(forSeconds: 0.05))
        for player in playerNodes { player.play(at: at) }
        isPlaying = true
        startTimer()
    }

    func pausePlayback() {
        currentTime = liveTime()
        for player in playerNodes { player.stop() }
        isPlaying = false
        stopTimer()
    }

    func stopPlayback() {
        for player in playerNodes { player.stop() }
        isPlaying = false
        currentTime = 0
        stopTimer()
    }

    func seek(to time: Double) {
        if isPlaying { startPlayback(from: time) } else { currentTime = time }
    }

    // MARK: Internals

    private func liveTime() -> Double {
        guard let first = playerNodes.first,
              let nodeTime = first.lastRenderTime,
              let pt = first.playerTime(forNodeTime: nodeTime) else { return currentTime }
        let t = Double(playStartFrame) / sampleRate + Double(max(0, pt.sampleTime)) / sampleRate
        return min(t, duration)
    }

    private func startTimer() {
        progressTimer = Timer.scheduledTimer(withTimeInterval: 0.05, repeats: true) { [weak self] _ in
            Task { @MainActor [weak self] in
                guard let self, self.isPlaying, !self.isScrubbing else { return }
                let t = self.liveTime()
                if t >= self.duration { self.stopPlayback() }
                else { self.currentTime = t }
            }
        }
    }

    private func stopTimer() {
        progressTimer?.invalidate()
        progressTimer = nil
    }

    private func machTicks(forSeconds secs: Double) -> UInt64 {
        var info = mach_timebase_info_data_t()
        mach_timebase_info(&info)
        return UInt64(secs * 1_000_000_000) * UInt64(info.denom) / UInt64(info.numer)
    }
}

// MARK: - iXML parsing

private func ixmlChannelNames(url: URL, count: Int) -> [String] {
    let fallback = (1...max(count, 1)).map { "Ch \($0)" }
    guard let data = try? Data(contentsOf: url, options: .mappedIfSafe),
          data.count > 44 else { return fallback }
    var i = 12
    while i + 8 <= data.count {
        let tag = String(bytes: data[i..<i+4], encoding: .ascii) ?? ""
        let sz = Int(data.subdata(in: i+4..<i+8).withUnsafeBytes { $0.load(as: UInt32.self) })
        i += 8
        if tag == "iXML", i + sz <= data.count,
           let xml = String(data: data[i..<i+sz], encoding: .utf8) {
            let names = ixmlTrackNames(xml)
            return names.isEmpty ? fallback : names
        }
        i += sz + (sz & 1)
    }
    return fallback
}

private func ixmlTrackNames(_ xml: String) -> [String] {
    var names: [String] = []
    var s = xml[xml.startIndex...]
    while let a = s.range(of: "<TRACK>"), let b = s.range(of: "</TRACK>") {
        let body = String(s[a.upperBound..<b.lowerBound])
        if let c = body.range(of: "<NAME>"), let d = body.range(of: "</NAME>") {
            names.append(String(body[c.upperBound..<d.lowerBound]))
        } else {
            names.append("Ch \(names.count + 1)")
        }
        s = s[b.upperBound...]
    }
    return names
}

// MARK: - View

struct PlaybackView: View {
    @StateObject private var model = PlaybackModel()
    @State private var isScrubbing = false

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("Load a poly WAV and audition individual channels. Solo or mute tracks in real time.")
                .font(.callout).foregroundStyle(.secondary)

            GroupBox("Poly WAV") {
                WavDropField(path: $model.filePath) { model.loadFile(model.filePath) }
            }

            if !model.loadError.isEmpty {
                Text(model.loadError).foregroundStyle(.red).font(.caption)
            }

            if model.isLoaded {
                channelStrips
                Divider()
                transportBar
                scrubBar
            }

            Spacer()
        }
        .padding()
    }

    private var channelStrips: some View {
        GroupBox("Channels") {
            VStack(spacing: 4) {
                ForEach(model.channelNames.indices, id: \.self) { i in
                    ChannelRow(
                        name: model.channelNames[i],
                        isSoloed: model.soloedChannels.contains(i),
                        isMuted: model.mutedChannels.contains(i),
                        isActive: model.isActive(i),
                        isPlaying: model.isPlaying,
                        onSolo: { model.toggleSolo(i) },
                        onMute: { model.toggleMute(i) }
                    )
                }
            }
            .padding(4)
        }
    }

    private var transportBar: some View {
        HStack(spacing: 12) {
            Button { model.stopPlayback() } label: { Image(systemName: "stop.fill") }
            Button { model.togglePlayback() } label: {
                Image(systemName: model.isPlaying ? "pause.fill" : "play.fill")
            }
            Text(formatTime(model.currentTime))
                .font(.system(.body, design: .monospaced))
            Text("/ \(formatTime(model.duration))")
                .font(.system(.body, design: .monospaced))
                .foregroundStyle(.secondary)
        }
    }

    private var scrubBar: some View {
        Slider(
            value: Binding(
                get: { model.currentTime },
                set: { model.currentTime = $0 }
            ),
            in: 0...max(model.duration, 1),
            onEditingChanged: { editing in
                model.isScrubbing = editing
                isScrubbing = editing
                if !editing { model.seek(to: model.currentTime) }
            }
        )
    }

    private func formatTime(_ t: Double) -> String {
        let s = Int(t)
        return String(format: "%d:%02d", s / 60, s % 60)
    }
}

struct ChannelRow: View {
    let name: String
    let isSoloed: Bool
    let isMuted: Bool
    let isActive: Bool
    let isPlaying: Bool
    let onSolo: () -> Void
    let onMute: () -> Void

    var body: some View {
        HStack(spacing: 8) {
            Button("S", action: onSolo)
                .buttonStyle(.bordered)
                .controlSize(.small)
                .tint(isSoloed ? .yellow : nil)

            Button("M", action: onMute)
                .buttonStyle(.bordered)
                .controlSize(.small)
                .tint(isMuted ? .red : nil)

            Text(name)
                .frame(maxWidth: .infinity, alignment: .leading)

            Circle()
                .fill(isActive && isPlaying ? Color.green : Color(nsColor: .separatorColor))
                .frame(width: 8, height: 8)
        }
    }
}
