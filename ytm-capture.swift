// ytm-capture: records the sound of ONE Mac app (default: the YouTube Music desktop app) and writes it to stdout as
// raw PCM: 48 kHz, 16-bit, stereo, interleaved (s16le).
//
// Default (macOS 26+): a Core Audio process tap on the app's bundle id that is MUTED: the app is recorded but not
// heard on the Mac, and every other app plays normally. With --sck, or if the tap can't be made, ScreenCaptureKit is
// used instead (the app is then also heard on the Mac).
//
// The output never stops: when the app is silent, paused, not running or between songs, it writes silence at the
// same steady rate, so the MP3 encoder and the PS5 always get data (GTA6-FM drops a stream after 10 s without data).
//
//   swiftc -O -swift-version 5 ytm-capture.swift -o ytm-capture
//   ./ytm-capture [--sck] [bundle-id]        default bundle id: com.github.th-ch.youtube-music
//
// Needs permission for the app that runs it (System Settings > Privacy & Security > Screen & System Audio
// Recording; the tap asks for "System Audio Recording Only"). Messages go to stderr.
import AVFoundation
import CoreAudio
import CoreMedia
import Foundation
import ScreenCaptureKit

let RATE = 48000
let args = CommandLine.arguments.dropFirst()
let forceSCK = args.contains("--sck")
let bundleID = args.first(where: { !$0.hasPrefix("--") }) ?? "com.github.th-ch.youtube-music"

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

// ---------------- Core Audio process tap (muted) ----------------
final class Tap {
    var tapID = AudioObjectID(kAudioObjectUnknown)
    var aggID = AudioObjectID(kAudioObjectUnknown)
    var procID: AudioDeviceIOProcID?
    var srcRate = 48000.0
    var pos = 0.0                                   // resampler position in source frames
    var last: (Float, Float) = (0, 0)

    static func cfString(_ obj: AudioObjectID, _ sel: AudioObjectPropertySelector) -> String? {
        var a = AudioObjectPropertyAddress(mSelector: sel, mScope: kAudioObjectPropertyScopeGlobal,
                                           mElement: kAudioObjectPropertyElementMain)
        var v: Unmanaged<CFString>?
        var sz = UInt32(MemoryLayout<Unmanaged<CFString>?>.size)
        guard AudioObjectGetPropertyData(obj, &a, 0, nil, &sz, &v) == noErr, let s = v else { return nil }
        return s.takeRetainedValue() as String
    }

    func start() -> Bool {
        let desc = CATapDescription(stereoMixdownOfProcesses: [])
        desc.bundleIDs = [bundleID, bundleID + ".helper"]   // Electron plays sound from its helper process
        desc.isProcessRestoreEnabled = true                 // keep tapping when the app quits and opens again
        desc.muteBehavior = .muted                          // recorded, not played on the Mac
        desc.isPrivate = true
        desc.name = "YT Radio"
        var err = AudioHardwareCreateProcessTap(desc, &tapID)
        guard err == noErr else { log("process tap: create failed (\(err))"); return false }

        var fa = AudioObjectPropertyAddress(mSelector: kAudioTapPropertyFormat, mScope: kAudioObjectPropertyScopeGlobal,
                                            mElement: kAudioObjectPropertyElementMain)
        var asbd = AudioStreamBasicDescription()
        var sz = UInt32(MemoryLayout<AudioStreamBasicDescription>.size)
        if AudioObjectGetPropertyData(tapID, &fa, 0, nil, &sz, &asbd) == noErr, asbd.mSampleRate > 0 {
            srcRate = asbd.mSampleRate
        }
        let isFloat = asbd.mFormatFlags & kAudioFormatFlagIsFloat != 0
        guard isFloat, asbd.mBitsPerChannel == 32 else {
            log("process tap: unexpected format \(asbd)"); stop(); return false
        }

        var da = AudioObjectPropertyAddress(mSelector: kAudioHardwarePropertyDefaultOutputDevice,
                                            mScope: kAudioObjectPropertyScopeGlobal, mElement: kAudioObjectPropertyElementMain)
        var outDev = AudioObjectID(kAudioObjectUnknown)
        sz = UInt32(MemoryLayout<AudioObjectID>.size)
        AudioObjectGetPropertyData(AudioObjectID(kAudioObjectSystemObject), &da, 0, nil, &sz, &outDev)
        guard let outUID = Tap.cfString(outDev, kAudioDevicePropertyDeviceUID) else {
            log("process tap: no output device"); stop(); return false
        }
        let agg: [String: Any] = [
            kAudioAggregateDeviceNameKey: "YT Radio tap",
            kAudioAggregateDeviceUIDKey: UUID().uuidString,
            kAudioAggregateDeviceMainSubDeviceKey: outUID,
            kAudioAggregateDeviceIsPrivateKey: true,
            kAudioAggregateDeviceIsStackedKey: false,
            kAudioAggregateDeviceTapAutoStartKey: true,
            kAudioAggregateDeviceSubDeviceListKey: [[kAudioSubDeviceUIDKey: outUID]],
            kAudioAggregateDeviceTapListKey: [[kAudioSubTapDriftCompensationKey: true,
                                               kAudioSubTapUIDKey: desc.uuid.uuidString]],
        ]
        err = AudioHardwareCreateAggregateDevice(agg as CFDictionary, &aggID)
        guard err == noErr else { log("process tap: aggregate device failed (\(err))"); stop(); return false }

        let ch = Int(max(1, asbd.mChannelsPerFrame))
        let ratio = srcRate / Double(RATE)
        err = AudioDeviceCreateIOProcIDWithBlock(&procID, aggID, DispatchQueue(label: "ytm-capture.tap")) {
            [self] _, inData, _, _, _ in
            let abl = UnsafeMutableAudioBufferListPointer(UnsafeMutablePointer(mutating: inData))
            guard abl.count > 0, let p0 = abl[0].mData else { return }
            let planar = abl.count > 1
            let frames = Int(abl[0].mDataByteSize) / (4 * (planar ? 1 : ch))
            if frames <= 0 { return }
            let l = p0.assumingMemoryBound(to: Float.self)
            let r = planar ? abl[1].mData!.assumingMemoryBound(to: Float.self) : l
            func at(_ i: Int) -> (Float, Float) {
                if i < 0 { return last }
                return planar ? (l[i], r[i]) : (l[i * ch], l[i * ch + (ch > 1 ? 1 : 0)])
            }
            func s16(_ v: Float) -> Int16 { Int16(max(-32768, min(32767, (v * 32767).rounded()))) }
            var out = [Int16]()
            out.reserveCapacity(Int(Double(frames) / ratio + 2) * 2)
            while pos < Double(frames - 1) || (pos < Double(frames) && ratio == 1) {
                let i = Int(pos.rounded(.down)), f = Float(pos - Double(i))
                let a = at(i), b = i + 1 < frames ? at(i + 1) : a
                out.append(s16(a.0 + (b.0 - a.0) * f)); out.append(s16(a.1 + (b.1 - a.1) * f))
                pos += ratio
            }
            pos -= Double(frames)
            last = at(frames - 1)
            ring.push(out)
        }
        guard err == noErr, let pid = procID else { log("process tap: IO proc failed (\(err))"); stop(); return false }
        err = AudioDeviceStart(aggID, pid)
        guard err == noErr else { log("process tap: start failed (\(err))"); stop(); return false }
        log("capturing \(bundleID) with a muted process tap (\(Int(srcRate)) Hz -> 48 kHz): silent on this Mac, "
            + "other apps play normally")
        return true
    }

    func stop() {
        if let p = procID { AudioDeviceStop(aggID, p); AudioDeviceDestroyIOProcID(aggID, p); procID = nil }
        if aggID != kAudioObjectUnknown { AudioHardwareDestroyAggregateDevice(aggID); aggID = AudioObjectID(kAudioObjectUnknown) }
        if tapID != kAudioObjectUnknown { AudioHardwareDestroyProcessTap(tapID); tapID = AudioObjectID(kAudioObjectUnknown) }
    }
}

let tap = Tap()
for s in [SIGTERM, SIGINT, SIGHUP] {             // remove the tap on exit, so the app is heard on the Mac again
    signal(s) { _ in tap.stop(); exit(0) }
}
let cap = Capture()
log("waiting for \(bundleID) (silence until it plays)")
if forceSCK || !tap.start() {
    if !forceSCK { log("falling back to ScreenCaptureKit (the app will also be heard on this Mac)") }
    Task { await cap.run() }
}
dispatchMain()
