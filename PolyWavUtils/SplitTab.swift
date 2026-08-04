import SwiftUI
import Combine

@MainActor
final class SplitModel: ObservableObject {
    @Published var inputPath: String = ""
    @Published var outDir: String = ""
    @Published var baseName: String = ""
    @Published var log: String = ""
    @Published var progress: Double = 0
    @Published var running: Bool = false

    func appendLog(_ line: String) { log += line + "\n" }

    func suggestDefaultsIfEmpty() {
        guard !inputPath.isEmpty else { return }
        let url = URL(fileURLWithPath: inputPath)
        if baseName.isEmpty { baseName = url.deletingPathExtension().lastPathComponent }
    }

    func split() {
        guard !inputPath.isEmpty else { appendLog("Choose a poly WAV to split."); return }
        suggestDefaultsIfEmpty()
        guard !outDir.isEmpty else { appendLog("Choose an output folder."); return }

        running = true; progress = 0; log = ""
        let input = inputPath, dir = outDir, base = baseName

        Task.detached { [weak self] in
            guard let self else { return }
            let ctx = JobContext(
                onLog: { m in Task { @MainActor in self.appendLog(m) } },
                onProgress: { f in Task { @MainActor in self.progress = f } })
            do {
                await MainActor.run { self.appendLog("Splitting…") }
                let sr = try WavCore.split(input: input, outDir: dir, baseName: base, names: [], context: ctx)
                await MainActor.run {
                    self.appendLog("Wrote \(sr.channels) mono file(s) to \(dir)")
                    self.appendLog("\(sr.sampleRate) Hz, \(sr.bitsPerSample)-bit, \(sr.frames) frames each")
                    self.progress = 1; self.running = false
                }
            } catch {
                await MainActor.run { self.appendLog("Error: \(error.localizedDescription)"); self.running = false }
            }
        }
    }
}

struct SplitView: View {
    @StateObject private var model = SplitModel()

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("Split a poly WAV into one mono file per channel. Names come from the file's "
                 + "metadata track list when present, otherwise the channel number.")
                .font(.callout).foregroundStyle(.secondary)

            GroupBox("Poly WAV to split") {
                WavDropField(path: $model.inputPath) { model.suggestDefaultsIfEmpty() }
            }

            HStack {
                Text("Output folder:")
                Text(model.outDir.isEmpty ? "None — click Choose…" : URL(fileURLWithPath: model.outDir).lastPathComponent)
                    .foregroundStyle(model.outDir.isEmpty ? .secondary : .primary)
                    .frame(maxWidth: .infinity, alignment: .leading)
                    .lineLimit(1)
                    .truncationMode(.middle)
                    .help(model.outDir)
                Button("Choose…") {
                    if let url = chooseDirectory() { model.outDir = url.path }
                }
            }

            HStack {
                Text("Base name:")
                TextField("defaults to the input file name", text: $model.baseName)
            }

            Button(model.running ? "Working…" : "Split") { model.split() }
                .keyboardShortcut(.defaultAction).disabled(model.running)
            ProgressView(value: model.progress)
            LogPane(text: model.log)
        }
        .padding()
    }
}
