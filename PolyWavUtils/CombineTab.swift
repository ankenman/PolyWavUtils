import SwiftUI
import Combine

@MainActor
final class CombineModel: ObservableObject {
    @Published var tracks: [AudioTrack] = [AudioTrack(), AudioTrack()]
    @Published var outPath: String = ""
    @Published var log: String = ""
    @Published var progress: Double = 0
    @Published var running: Bool = false

    func appendLog(_ line: String) { log += line + "\n" }

    func suggestOutputIfEmpty() {
        guard outPath.isEmpty else { return }
        guard let ref = tracks.first(where: { !$0.path.isEmpty })?.path else { return }
        let url = URL(fileURLWithPath: ref)
        var base = url.deletingPathExtension().lastPathComponent
        for suffix in ["_L", "_Left", "_left"] where base.hasSuffix(suffix) {
            base = String(base.dropLast(suffix.count)); break
        }
        outPath = url.deletingLastPathComponent().appendingPathComponent(base + "_poly.wav").path
    }

    func suggestedOutputName() -> String {
        suggestOutputIfEmpty()
        return URL(fileURLWithPath: outPath.isEmpty ? "poly.wav" : outPath).lastPathComponent
    }

    func combine() {
        let audio = tracks.filter { !$0.path.isEmpty }
        guard audio.count >= 2 else { appendLog("Add at least two audio tracks."); return }
        suggestOutputIfEmpty()
        guard !outPath.isEmpty else { appendLog("Choose an output path."); return }

        running = true; progress = 0; log = ""
        let paths = audio.map(\.path)
        let names = audio.enumerated().map { i, t in t.name.isEmpty ? "Track \(i + 1)" : t.name }
        let out = outPath

        Task.detached { [weak self] in
            guard let self else { return }
            let ctx = JobContext(
                onLog: { m in Task { @MainActor in self.appendLog(m) } },
                onProgress: { f in Task { @MainActor in self.progress = f } })
            do {
                await MainActor.run { self.appendLog("Combining \(paths.count) tracks…") }
                let cr = try WavCore.combine(inputs: paths, out: out, names: names, context: ctx)
                await MainActor.run {
                    self.appendLog("Wrote \(out)")
                    self.appendLog("\(cr.channels) ch @ \(cr.sampleRate) Hz, \(cr.frames) frames")
                    self.progress = 1; self.running = false
                }
            } catch {
                await MainActor.run { self.appendLog("Error: \(error.localizedDescription)"); self.running = false }
            }
        }
    }
}

struct CombineView: View {
    @StateObject private var model = CombineModel()

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("Interleave mono tracks into one poly WAV. Channel order follows the list; "
                 + "track names are written to the file's metadata.")
                .font(.callout).foregroundStyle(.secondary)

            AudioTrackListSection(tracks: $model.tracks)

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

            Button(model.running ? "Working…" : "Combine") { model.combine() }
                .keyboardShortcut(.defaultAction).disabled(model.running)
            ProgressView(value: model.progress)
            LogPane(text: model.log)
        }
        .padding()
    }
}
