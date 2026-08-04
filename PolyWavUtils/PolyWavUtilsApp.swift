import AppKit
import SwiftUI

@main
struct PolyWavUtilsApp: App {
    var body: some Scene {
        WindowGroup("PolyWav Utils") {
            RootView()
        }
        .windowResizability(.contentSize)
    }
}

struct RootView: View {
    var body: some View {
        TabView {
            CombineView()
                .tabItem { Label("Combine", systemImage: "square.stack.3d.up.fill") }
            SplitView()
                .tabItem { Label("Split", systemImage: "square.split.1x2") }
            TimecodeView()
                .tabItem { Label("Timecode", systemImage: "timer") }
            PlaybackView()
                .tabItem { Label("Playback", systemImage: "waveform.circle") }
        }
        .frame(minWidth: 680, minHeight: 640)
        .onAppear {
            // Helps the SwiftPM-built executable come to the foreground in dev.
            NSApp.setActivationPolicy(.regular)
            NSApp.activate(ignoringOtherApps: true)
        }
    }
}
