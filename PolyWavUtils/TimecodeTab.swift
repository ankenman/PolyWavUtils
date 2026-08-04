import SwiftUI
import Combine

@MainActor
final class TimecodeModel: ObservableObject {
    @Published var tracks: [AudioTrack] = [AudioTrack(), AudioTrack()]
    @Published var tcPath: String = ""
    @Published var outPath: String = ""
    @Published var fps: String = ""
    @Published var strip: Bool = true
    @Published var frameAlign: Bool = false
    @Published var log: String = ""
    @Published var progress: Double = 0
    @Published var running: Bool = false

    let fpsOptions: [(label: String, value: String)] = [
        ("Auto-detect", ""), ("23.976", "23.976"), ("24", "24"), ("25", "25"),
        ("29.97", "29.97"), ("29.97 DF", "29.97df"), ("30", "30"),
    ]

    func appendLog(_ line: String) { log += line + "\n" }

    func suggestOutputIfEmpty() {
        guard outPath.isEmpty else { return }
        let ref = tracks.first(where: { !$0.path.isEmpty })?.path ?? tcPath
        guard !ref.isEmpty else { return }
        let url = URL(fileURLWithPath: ref)
        var base = url.deletingPathExtension().lastPathComponent
        for suffix in ["_L", "_Left", "_left", "_TC", "_tc"] where base.hasSuffix(suffix) {
            base = String(base.dropLast(suffix.count)); break
        }
        outPath = url.deletingLastPathComponent().appendingPathComponent(base + "_poly_tc.wav").path
    }

    func suggestedOutputName() -> String {
        suggestOutputIfEmpty()
        return URL(fileURLWithPath: outPath.isEmpty ? "output.wav" : outPath).lastPathComponent
    }

    func export() {
        let audio = tracks.filter { !$0.path.isEmpty }
        guard !audio.isEmpty else { appendLog("Add at least one audio track with a file."); return }
        guard !tcPath.isEmpty else { appendLog("Choose a timecode (LTC) track."); return }
        suggestOutputIfEmpty()
        guard !outPath.isEmpty else { appendLog("Choose an output path."); return }

        running = true; progress = 0; log = ""
        let audioPaths = audio.map(\.path)
        let audioNames = audio.enumerated().map { i, t in t.name.isEmpty ? "Track \(i + 1)" : t.name }
        let tc = tcPath, out = outPath, fpsSel = fps, stripSel = strip, faSel = frameAlign

        Task.detached { [weak self] in
            guard let self else { return }
            let ctx = JobContext(
                onLog: { m in Task { @MainActor in self.appendLog(m) } },
                onProgress: { f in Task { @MainActor in self.progress = f } })
            do {
                let tmp = FileManager.default.temporaryDirectory
                    .appendingPathComponent("polywav_\(UUID().uuidString).wav").path
                await MainActor.run { self.appendLog("Combining \(audioPaths.count) audio track(s) + timecode…") }
                let cr = try WavCore.combine(inputs: audioPaths + [tc], out: tmp,
                                             names: audioNames + ["TC"], context: ctx)
                await MainActor.run { self.appendLog("Combined \(cr.channels) ch @ \(cr.sampleRate) Hz; reading timecode…") }
                let li = try WavCore.ltcToMetadata(input: tmp, out: out, tcChannel: Int32(cr.channels),
                                                   fps: fpsSel, strip: stripSel, frameAlign: faSel, context: ctx)
                try? FileManager.default.removeItem(atPath: tmp)
                await MainActor.run {
                    self.appendLog("Start timecode \(li.startTC) @ \(li.fpsLabel) fps")
                    self.appendLog("TimeReference \(li.timeReference) samples")
                    self.appendLog("Wrote \(out) (\(li.outChannels) channels" + (li.stripped ? ", timecode removed)" : ")"))
                    self.progress = 1; self.running = false
                }
            } catch {
                await MainActor.run { self.appendLog("Error: \(error.localizedDescription)"); self.running = false }
            }
        }
    }
}

struct TimecodeView: View {
    @StateObject private var model = TimecodeModel()

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            AudioTrackListSection(tracks: $model.tracks)

            GroupBox("Timecode track (LTC)") {
                WavDropField(path: $model.tcPath)
            }

            VStack(alignment: .leading, spacing: 8) {
                HStack {
                    Text("Frame rate:")
                    Picker("", selection: $model.fps) {
                        ForEach(model.fpsOptions, id: \.value) { Text($0.label).tag($0.value) }
                    }
                    .labelsHidden().frame(width: 170)
                    Spacer()
                }
                Toggle("Remove the timecode track from the output", isOn: $model.strip)
                Toggle("Frame-align timecode (snap to frame boundary)", isOn: $model.frameAlign)
            }

            HStack {
                Text("Output:")
                Text(model.outPath.isEmpty ? "None — click Save As…" : URL(fileURLWithPath: model.outPath).lastPathComponent)
                    .foregroundStyle(model.outPath.isEmpty ? .secondary : .primary)
                    .frame(maxWidth: .infinity, alignment: .leading)
                    .lineLimit(1)
                    .truncationMode(.middle)
                    .help(model.outPath)
                Button("Save As…") {
                    if let url = chooseSaveWav(suggestedName: model.suggestedOutputName()) { model.outPath = url.path }
                }
            }

            Button(model.running ? "Working…" : "Export") { model.export() }
                .keyboardShortcut(.defaultAction).disabled(model.running)
            ProgressView(value: model.progress)
            LogPane(text: model.log)
        }
        .padding()
    }
}
