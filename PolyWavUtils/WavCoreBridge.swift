import Foundation
#if canImport(WavCoreC)
import WavCoreC  // SwiftPM: WavCoreC is a module. In the Xcode app target it is not —
                 // the C API arrives through the Objective-C bridging header instead.
#endif

// A context object handed to the C callbacks via an opaque pointer.
final class JobContext {
    let onLog: (String) -> Void
    let onProgress: (Double) -> Void
    init(onLog: @escaping (String) -> Void = { _ in },
         onProgress: @escaping (Double) -> Void = { _ in }) {
        self.onLog = onLog
        self.onProgress = onProgress
    }
}

// C-compatible trampolines: recover the JobContext from ctx and forward.
private func logTrampoline(_ msg: UnsafePointer<CChar>?, _ ctx: UnsafeMutableRawPointer?) {
    guard let ctx, let msg else { return }
    Unmanaged<JobContext>.fromOpaque(ctx).takeUnretainedValue().onLog(String(cString: msg))
}

private func progressTrampoline(_ fraction: Double, _ ctx: UnsafeMutableRawPointer?) {
    guard let ctx else { return }
    Unmanaged<JobContext>.fromOpaque(ctx).takeUnretainedValue().onProgress(fraction)
}

struct WavCoreError: LocalizedError {
    let message: String
    var errorDescription: String? { message }
}

// Read a C fixed-size char[] (imported to Swift as a tuple) into a String.
private func cStringFromTuple<T>(_ tuple: T) -> String {
    withUnsafeBytes(of: tuple) { raw in
        String(cString: raw.bindMemory(to: CChar.self).baseAddress!)
    }
}

// Run `body` with a C `const char* const*` view of `strings`.
private func withCStringArray<R>(_ strings: [String],
                                 _ body: (UnsafePointer<UnsafePointer<CChar>?>?) throws -> R) rethrows -> R {
    let dup = strings.map { strdup($0) }  // [UnsafeMutablePointer<CChar>?]
    defer { dup.forEach { free($0) } }
    let ptrs: [UnsafePointer<CChar>?] = dup.map { UnsafePointer($0) }
    return try ptrs.withUnsafeBufferPointer { try body($0.baseAddress) }
}

enum WavCore {
    struct CombineInfo {
        let channels: Int
        let sampleRate: Int
        let frames: UInt64
    }

    struct LtcInfo {
        let ltcChannel: Int
        let startTC: String
        let fpsLabel: String
        let timeReference: Int64
        let outChannels: Int
        let stripped: Bool
    }

    static func combine(inputs: [String], out: String, names: [String],
                        context: JobContext) throws -> CombineInfo {
        var result = wavcore_combine_result()
        var err = [CChar](repeating: 0, count: 512)
        let opaque = Unmanaged.passUnretained(context).toOpaque()

        let rc = withCStringArray(inputs) { inPtr in
            withCStringArray(names) { namePtr in
                wavcore_combine(inPtr, Int32(inputs.count), out, namePtr, Int32(names.count),
                                logTrampoline, progressTrampoline, opaque,
                                &result, &err, Int32(err.count))
            }
        }
        if rc != 0 { throw WavCoreError(message: String(cString: err)) }
        return CombineInfo(channels: Int(result.channels),
                           sampleRate: Int(result.sample_rate),
                           frames: result.frames)
    }

    static func ltcToMetadata(input: String, out: String, tcChannel: Int32,
                              fps: String, strip: Bool, frameAlign: Bool,
                              context: JobContext) throws -> LtcInfo {
        var result = wavcore_ltc_result()
        var err = [CChar](repeating: 0, count: 512)
        let opaque = Unmanaged.passUnretained(context).toOpaque()

        let rc = fps.withCString { fpsC -> Int32 in
            var opt = wavcore_ltc_options(tc_channel: tcChannel,
                                          fps: fpsC,
                                          strip_tc: strip ? 1 : 0,
                                          frame_align: frameAlign ? 1 : 0)
            return wavcore_ltc_to_metadata(input, out, &opt,
                                           logTrampoline, progressTrampoline, opaque,
                                           &result, &err, Int32(err.count))
        }
        if rc != 0 { throw WavCoreError(message: String(cString: err)) }
        return LtcInfo(ltcChannel: Int(result.ltc_channel),
                       startTC: cStringFromTuple(result.start_tc),
                       fpsLabel: cStringFromTuple(result.fps_label),
                       timeReference: result.time_reference,
                       outChannels: Int(result.out_channels),
                       stripped: result.stripped != 0)
    }

    struct SplitInfo {
        let channels: Int
        let sampleRate: Int
        let bitsPerSample: Int
        let frames: UInt64
    }

    static func split(input: String, outDir: String, baseName: String, names: [String],
                      context: JobContext) throws -> SplitInfo {
        var result = wavcore_split_result()
        var err = [CChar](repeating: 0, count: 512)
        let opaque = Unmanaged.passUnretained(context).toOpaque()

        func call(_ baseNamePtr: UnsafePointer<CChar>?) -> Int32 {
            withCStringArray(names) { namePtr in
                wavcore_split(input, outDir, baseNamePtr, namePtr, Int32(names.count),
                              logTrampoline, progressTrampoline, opaque,
                              &result, &err, Int32(err.count))
            }
        }
        let rc = baseName.isEmpty ? call(nil) : baseName.withCString { call($0) }
        if rc != 0 { throw WavCoreError(message: String(cString: err)) }
        return SplitInfo(channels: Int(result.channels),
                         sampleRate: Int(result.sample_rate),
                         bitsPerSample: Int(result.bits_per_sample),
                         frames: result.frames)
    }
}
