// ytm-capture: records the sound of ONE Mac app (default: the YouTube Music desktop app) with ScreenCaptureKit
// and writes it to stdout as raw PCM: 48 kHz, 16-bit, stereo, interleaved (s16le).
//
// The output never stops: when the app is silent, paused, not running or between songs, it writes silence at the
// same steady rate, so the MP3 encoder and the PS5 always get data (GTA6-FM drops a stream after 10 s without data).
//
//   swiftc -O -swift-version 5 ytm-capture.swift -o ytm-capture
//   ./ytm-capture [bundle-id]        default bundle id: com.github.th-ch.youtube-music
//
// Needs Screen Recording permission for the app that runs it (System Settings > Privacy & Security >
// Screen & System Audio Recording). Messages go to stderr.
import AVFoundation
import CoreMedia
import Foundation
import ScreenCaptureKit

let RATE = 48000
let bundleID = CommandLine.arguments.count > 1 ? CommandLine.arguments[1] : "com.github.th-ch.youtube-music"

func log(_ s: String) { FileHandle.standardError.write(("[ytm-capture] " + s + "\n").data(using: .utf8)!) }

// ---------------- ring of interleaved stereo Int16 frames ----------------
final class Ring {
    private var buf = [Int16]()
    private var start = 0                       // index of the first unread sample in buf
    private let lock = NSLock()
    var frames: Int { lock.lock(); defer { lock.unlock() }; return (buf.count - start) / 2 }
    func push(_ s: [Int16]) {
        lock.lock(); defer { lock.unlock() }
        buf.append(contentsOf: s)
        let maxFrames = RATE * 3 / 10           // keep at most 0.3 s: drop the oldest (clock drift / hiccups)
        let have = (buf.count - start) / 2
        if have > maxFrames { start += (have - RATE / 10) * 2 }   // back to 0.1 s
        if start > 1 << 16 { buf.removeFirst(start); start = 0 }
    }
    func pop(_ n: Int, into out: inout [Int16]) -> Int {      // n frames max; returns frames copied
        lock.lock(); defer { lock.unlock() }
        let k = min(n, (buf.count - start) / 2)
        out.replaceSubrange(0..<(k * 2), with: buf[start..<(start + k * 2)])
        start += k * 2
        return k
    }
}
let ring = Ring()

// ---------------- steady writer: exactly 48000 frames per second to stdout ----------------
signal(SIGPIPE, SIG_IGN)
func writeAll(_ p: UnsafeRawPointer, _ n: Int) {
    var off = 0
    while off < n {
        let r = write(1, p + off, n - off)
        if r <= 0 { if errno == EINTR { continue }; log("stdout closed, exiting"); exit(0) }
        off += r
    }
}
let writer = Thread {
    let t0 = Date()
    var written = 0
    var buffering = true                        // after an underrun, wait for 50 ms of audio before playing again
    var out = [Int16](repeating: 0, count: RATE * 2)
    while true {
        let due = Int(Date().timeIntervalSince(t0) * Double(RATE)) - written
        if due >= 480 {                         // every ~10 ms
            let n = min(due, RATE)
            if buffering && ring.frames >= RATE / 20 { buffering = false }
            var got = buffering ? 0 : ring.pop(n, into: &out)
            if got < n {
                if !buffering && got == 0 { buffering = true }
                for i in (got * 2)..<(n * 2) { out[i] = 0 }
                got = n
            }
            out.withUnsafeBytes { writeAll($0.baseAddress!, n * 4) }
            written += n
        }
        usleep(5000)
    }
}
writer.start()

// ---------------- ScreenCaptureKit ----------------
final class Capture: NSObject, SCStreamOutput, SCStreamDelegate {
    var stream: SCStream?
    var stopped = false

    func stream(_ stream: SCStream, didOutputSampleBuffer sb: CMSampleBuffer, of type: SCStreamOutputType) {
        guard type == .audio, sb.isValid,
              let fd = sb.formatDescription,
              let asbd = fd.audioStreamBasicDescription else { return }
        let frames = sb.numSamples
        if frames <= 0 { return }
        let isFloat = asbd.mFormatFlags & kAudioFormatFlagIsFloat != 0
        let planar = asbd.mFormatFlags & kAudioFormatFlagIsNonInterleaved != 0
        let ch = Int(asbd.mChannelsPerFrame)
        guard isFloat, asbd.mBitsPerChannel == 32, ch >= 1 else { return }
        var out = [Int16](repeating: 0, count: frames * 2)
        try? sb.withAudioBufferList { abl, _ in
            func s16(_ v: Float) -> Int16 { Int16(max(-32768, min(32767, (v * 32767).rounded()))) }
            if planar {
                let l = abl[0].mData!.assumingMemoryBound(to: Float.self)
                let r = (abl.count > 1 ? abl[1] : abl[0]).mData!.assumingMemoryBound(to: Float.self)
                for i in 0..<frames { out[2 * i] = s16(l[i]); out[2 * i + 1] = s16(r[i]) }
            } else {
                let p = abl[0].mData!.assumingMemoryBound(to: Float.self)
                for i in 0..<frames { out[2 * i] = s16(p[i * ch]); out[2 * i + 1] = s16(p[i * ch + (ch > 1 ? 1 : 0)]) }
            }
        }
        ring.push(out)
    }
    func stream(_ stream: SCStream, didStopWithError error: Error) {
        log("capture stopped: \(error.localizedDescription)")
        stopped = true
    }

    // waits for the app, captures it; returns when the capture stops (app quit etc.)
    func run() async {
        while true {
            do {
                let content = try await SCShareableContent.excludingDesktopWindows(false, onScreenWindowsOnly: false)
                guard let app = content.applications.first(where: { $0.bundleIdentifier == bundleID }),
                      let display = content.displays.first else {
                    try await Task.sleep(nanoseconds: 3_000_000_000)
                    continue
                }
                let filter = SCContentFilter(display: display, including: [app], exceptingWindows: [])
                let cfg = SCStreamConfiguration()
                cfg.capturesAudio = true
                cfg.sampleRate = RATE
                cfg.channelCount = 2
                cfg.excludesCurrentProcessAudio = true
                cfg.width = 2; cfg.height = 2       // video is required by the API; keep it tiny and slow
                cfg.minimumFrameInterval = CMTime(value: 1, timescale: 1)
                cfg.queueDepth = 3
                let s = SCStream(filter: filter, configuration: cfg, delegate: self)
                let q = DispatchQueue(label: "ytm-capture.audio")
                try s.addStreamOutput(self, type: .audio, sampleHandlerQueue: q)
                try s.addStreamOutput(self, type: .screen, sampleHandlerQueue: DispatchQueue(label: "ytm-capture.video"))
                stopped = false
                try await s.startCapture()
                stream = s
                log("capturing \(app.applicationName) (\(bundleID)), 48 kHz stereo")
                while !stopped {
                    try await Task.sleep(nanoseconds: 2_000_000_000)
                    let now = try await SCShareableContent.excludingDesktopWindows(false, onScreenWindowsOnly: false)
                    if !now.applications.contains(where: { $0.bundleIdentifier == bundleID }) { break }
                }
                try? await s.stopCapture()
                stream = nil
                log("\(bundleID) is gone; waiting for it to start again")
            } catch {
                log("error: \(error.localizedDescription)")
                log("if this is a permission error: allow Screen & System Audio Recording for YT Radio (or your terminal app, if you run the script), then reopen it")
                try? await Task.sleep(nanoseconds: 5_000_000_000)
            }
        }
    }
}

let cap = Capture()
log("waiting for \(bundleID) (silence until it plays)")
Task { await cap.run() }
dispatchMain()
