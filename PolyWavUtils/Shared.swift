import AppKit
import SwiftUI
import UniformTypeIdentifiers

struct AudioTrack: Identifiable, Equatable {
    let id = UUID()
    var name: String = ""
    var path: String = ""
}

// ---- file panels & drag-drop ----------------------------------------------

let wavType: UTType = UTType(filenameExtension: "wav") ?? .audio

func chooseWavFiles(multiple: Bool) -> [URL] {
    let panel = NSOpenPanel()
    panel.allowsMultipleSelection = multiple
    panel.canChooseDirectories = false
    panel.canChooseFiles = true
    panel.allowedContentTypes = [wavType]
    return panel.runModal() == .OK ? panel.urls : []
}

func chooseSaveWav(suggestedName: String) -> URL? {
    let panel = NSSavePanel()
    panel.allowedContentTypes = [wavType]
    panel.nameFieldStringValue = suggestedName
    return panel.runModal() == .OK ? panel.url : nil
}

func chooseDirectory() -> URL? {
    let panel = NSOpenPanel()
    panel.canChooseDirectories = true
    panel.canChooseFiles = false
    panel.allowsMultipleSelection = false
    return panel.runModal() == .OK ? panel.urls.first : nil
}

func loadDroppedURLs(_ providers: [NSItemProvider], completion: @escaping ([URL]) -> Void) {
    var urls: [URL] = []
    let group = DispatchGroup()
    let lock = NSLock()
    for provider in providers where provider.hasItemConformingToTypeIdentifier(UTType.fileURL.identifier) {
        group.enter()
        provider.loadItem(forTypeIdentifier: UTType.fileURL.identifier, options: nil) { item, _ in
            if let data = item as? Data, let url = URL(dataRepresentation: data, relativeTo: nil) {
                lock.lock(); urls.append(url); lock.unlock()
            }
            group.leave()
        }
    }
    group.notify(queue: .main) { completion(urls) }
}

// ---- reusable audio track list (used by the Timecode and Combine tabs) -----

struct AudioTrackListSection: View {
    @Binding var tracks: [AudioTrack]
    var onChanged: () -> Void = {}

    var body: some View {
        GroupBox("Audio tracks") {
            VStack(spacing: 6) {
                ForEach($tracks) { $track in
                    HStack(spacing: 8) {
                        TextField("Track \(rowNumber(track))", text: $track.name)
                            .frame(width: 130)
                        TextField("drop a .wav here or Browse…", text: $track.path)
                        Button("Browse…") {
                            if let url = chooseWavFiles(multiple: false).first {
                                track.path = url.path
                                onChanged()
                            }
                        }
                        Button {
                            tracks.removeAll { $0.id == track.id }
                            onChanged()
                        } label: {
                            Image(systemName: "xmark.circle")
                        }
                        .buttonStyle(.borderless)
                        .help("Remove this track")
                    }
                }
                HStack {
                    Button("+ Add track") { tracks.append(AudioTrack()) }
                    Button("Clear") { tracks.removeAll(); onChanged() }
                        .disabled(tracks.isEmpty)
                    Spacer()
                    Text("Tip: drag several .wav files onto the list to add them at once.")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                }
            }
            .onDrop(of: [.fileURL], isTargeted: nil) { providers in
                loadDroppedURLs(providers) { urls in
                    for url in urls where url.pathExtension.lowercased() == "wav" {
                        tracks.append(AudioTrack(name: "", path: url.path))
                    }
                    onChanged()
                }
                return true
            }
        }
    }

    private func rowNumber(_ track: AudioTrack) -> Int {
        (tracks.firstIndex(of: track) ?? 0) + 1
    }
}

// A single .wav drop target used for the timecode row and the split input.
struct WavDropField: View {
    @Binding var path: String
    var placeholder: String = "drop a .wav here or Browse…"
    var onChanged: () -> Void = {}

    var body: some View {
        HStack {
            TextField(placeholder, text: $path)
            Button("Browse…") {
                if let url = chooseWavFiles(multiple: false).first {
                    path = url.path
                    onChanged()
                }
            }
        }
        .onDrop(of: [.fileURL], isTargeted: nil) { providers in
            loadDroppedURLs(providers) { urls in
                if let first = urls.first(where: { $0.pathExtension.lowercased() == "wav" }) {
                    path = first.path
                    onChanged()
                }
            }
            return true
        }
    }
}

struct LogPane: View {
    let text: String
    var body: some View {
        GroupBox("Log") {
            ScrollView {
                Text(text)
                    .font(.system(.caption, design: .monospaced))
                    .frame(maxWidth: .infinity, alignment: .leading)
                    .textSelection(.enabled)
            }
            .frame(height: 150)
        }
    }
}
