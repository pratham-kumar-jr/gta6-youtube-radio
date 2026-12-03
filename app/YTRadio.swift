// YT Radio: a Mac app (window + Dock icon + menu bar icon) that runs ytm_radio.py (YouTube Music -> GTA VI car radio via GTA6-FM).
// The radio starts when the app opens and stops when it quits. The menu shows the song, whether the
// PS5 is connected, play/pause/next/previous, the phone remote and the PS5 station lines.
// Build: app/build_app.sh
import AppKit
import ServiceManagement

final class AppDelegate: NSObject, NSApplicationDelegate, NSMenuDelegate {
    private var statusItem: NSStatusItem!
    private var proc: Process?
    private var wantRunning = true
    private var restartWork: DispatchWorkItem?
    private var lastStatus: [String: Any]?
    private var failures = 0

    private let fm = FileManager.default
    private lazy var support = fm.homeDirectoryForCurrentUser.appendingPathComponent("Library/Application Support/YT Radio")
    private lazy var logURL = fm.homeDirectoryForCurrentUser.appendingPathComponent("Library/Logs/YT Radio.log")
    private let port = 8010

    private let songItem = NSMenuItem(title: "Starting…", action: nil, keyEquivalent: "")
    private let ps5Item = NSMenuItem(title: "PS5: not connected", action: nil, keyEquivalent: "")
    private let problemItem = NSMenuItem(title: "", action: nil, keyEquivalent: "")
    private var startStopItem: NSMenuItem!
    private var window: NSWindow!
    private var songLabel: NSTextField!
    private var ps5Label: NSTextField!
    private var problemLabel: NSTextField?
    private var startStopButton: NSButton!
    private var loginItem: NSMenuItem!

    // MARK: launch

    func applicationDidFinishLaunching(_ note: Notification) {
        try? fm.createDirectory(at: support, withIntermediateDirectories: true)
        try? fm.createDirectory(at: logURL.deletingLastPathComponent(), withIntermediateDirectories: true)
        statusItem = NSStatusBar.system.statusItem(withLength: NSStatusItem.variableLength)
        setIcon(connected: false, running: false)
        buildMenu()
        buildMainMenu()
        buildWindow()
        showWindow()
        checkCapturePermission(ask: false)
        start()
        Timer.scheduledTimer(withTimeInterval: 2, repeats: true) { [weak self] _ in self?.poll() }
    }

    func applicationWillTerminate(_ note: Notification) {
        stop()
    }

    // clicking the Dock icon (or opening the app again) shows the window
    func applicationShouldHandleReopen(_ sender: NSApplication, hasVisibleWindows flag: Bool) -> Bool {
        showWindow()
        return true
    }

    // closing the window keeps the radio running (Quit stops it)
    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { false }

    // MARK: window

    private func label(_ text: String, size: CGFloat, bold: Bool = false) -> NSTextField {
        let l = NSTextField(wrappingLabelWithString: text)
        l.font = bold ? .boldSystemFont(ofSize: size) : .systemFont(ofSize: size)
        l.preferredMaxLayoutWidth = 340
        return l
    }

    private func button(_ title: String, _ sel: Selector) -> NSButton {
        let b = NSButton(title: title, target: self, action: sel)
        b.bezelStyle = .rounded
        return b
    }

    private func row(_ views: [NSView]) -> NSStackView {
        let r = NSStackView(views: views)
        r.orientation = .horizontal
        r.spacing = 8
        return r
    }

    private func buildWindow() {
        songLabel = label("Starting…", size: 15, bold: true)
        ps5Label = label("PS5: not connected", size: 13)
        ps5Label.textColor = .secondaryLabelColor
        let pl = label("", size: 12)
        pl.textColor = .systemOrange
        pl.isHidden = true
        problemLabel = pl
        startStopButton = button("Stop radio", #selector(startStop))
        let stack = NSStackView(views: [
            songLabel, ps5Label, pl,
            row([button("⏮", #selector(cmdPrev)), button("⏯", #selector(cmdToggle)), button("⏭", #selector(cmdNext))]),
            row([button("Phone remote", #selector(openRemote)), button("Copy PS5 stations", #selector(copyStations))]),
            row([button("YouTube Music", #selector(openYTM)), startStopButton, button("Log", #selector(showLog))]),
        ])
        stack.orientation = .vertical
        stack.alignment = .leading
        stack.spacing = 10
        stack.edgeInsets = NSEdgeInsets(top: 16, left: 18, bottom: 16, right: 18)
        window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 380, height: 230),
                          styleMask: [.titled, .closable, .miniaturizable], backing: .buffered, defer: false)
        window.title = "YT Radio"
        window.contentView = stack
        window.isReleasedWhenClosed = false
        window.center()
    }

    private func showWindow() {
        window.makeKeyAndOrderFront(nil)
        NSApp.activate(ignoringOtherApps: true)
    }

    private func buildMainMenu() {
        let main = NSMenu()
        let appItem = NSMenuItem()
        main.addItem(appItem)
        let m = NSMenu()
        m.addItem(withTitle: "Show YT Radio", action: #selector(showWindowAction), keyEquivalent: "0").target = self
        m.addItem(.separator())
        m.addItem(withTitle: "Hide YT Radio", action: #selector(NSApplication.hide(_:)), keyEquivalent: "h")
        m.addItem(withTitle: "Quit YT Radio", action: #selector(NSApplication.terminate(_:)), keyEquivalent: "q")
        appItem.submenu = m
        let winItem = NSMenuItem()
        main.addItem(winItem)
        let w = NSMenu(title: "Window")
        w.addItem(withTitle: "Close", action: #selector(NSWindow.performClose(_:)), keyEquivalent: "w")
        w.addItem(withTitle: "Minimize", action: #selector(NSWindow.miniaturize(_:)), keyEquivalent: "m")
        winItem.submenu = w
        NSApp.mainMenu = main
    }

    @objc private func showWindowAction() { showWindow() }

    private func setSong(_ t: String) {
        songItem.title = t
        songLabel?.stringValue = t
    }

    private func setPS5(_ t: String) {
        ps5Item.title = t
        ps5Label?.stringValue = t
    }

    private func buildMenu() {
        let m = NSMenu()
        m.delegate = self
        songItem.isEnabled = false
        ps5Item.isEnabled = false
        problemItem.isEnabled = false
        problemItem.isHidden = true
        m.addItem(songItem)
        m.addItem(ps5Item)
        m.addItem(problemItem)
        m.addItem(.separator())
        m.addItem(item("Play / Pause", #selector(cmdToggle), "p"))
        m.addItem(item("Next song", #selector(cmdNext), "n"))
        m.addItem(item("Previous song", #selector(cmdPrev), "b"))
        m.addItem(.separator())
        m.addItem(item("Open phone remote", #selector(openRemote), "r"))
        m.addItem(item("Copy PS5 station lines", #selector(copyStations), "c"))
        m.addItem(item("Open YouTube Music", #selector(openYTM), ""))
        m.addItem(.separator())
        startStopItem = item("Stop radio", #selector(startStop), "")
        m.addItem(startStopItem)
        loginItem = item("Open at login", #selector(toggleLogin), "")
        m.addItem(loginItem)
        m.addItem(item("Show log", #selector(showLog), "l"))
        m.addItem(.separator())
        m.addItem(item("Quit YT Radio", #selector(quit), "q"))
        statusItem.menu = m
    }

    private func item(_ title: String, _ sel: Selector, _ key: String) -> NSMenuItem {
        let i = NSMenuItem(title: title, action: sel, keyEquivalent: key)
        i.target = self
        return i
    }

    func menuWillOpen(_ menu: NSMenu) {
        poll()
        startStopItem.title = wantRunning ? "Stop radio" : "Start radio"
        loginItem.state = SMAppService.mainApp.status == .enabled ? .on : .off
    }

    private func setIcon(connected: Bool, running: Bool) {
        guard let b = statusItem.button else { return }
        let name = connected ? "radio.fill" : "radio"
        let img = NSImage(systemSymbolName: name, accessibilityDescription: "YT Radio")
        img?.isTemplate = true
        b.image = img
        b.appearsDisabled = !running
        b.toolTip = connected ? "YT Radio: PS5 connected" : (running ? "YT Radio: waiting for the PS5" : "YT Radio: stopped")
    }

    // MARK: the radio process

    private func firstExecutable(_ paths: [String]) -> String? {
        paths.first { fm.isExecutableFile(atPath: $0) }
    }

    private func start() {
        wantRunning = true
        restartWork?.cancel()
        guard proc == nil else { return }
        let res = Bundle.main.resourceURL!
        guard let python = firstExecutable(["/opt/homebrew/bin/python3", "/usr/local/bin/python3", "/usr/bin/python3"]) else {
            showProblem("Python 3 is missing: install it with  brew install python")
            return
        }
        guard let ffmpeg = firstExecutable(["/opt/homebrew/bin/ffmpeg", "/usr/local/bin/ffmpeg"]) else {
            showProblem("ffmpeg is missing: install it with  brew install ffmpeg")
            return
        }
        let p = Process()
        p.executableURL = URL(fileURLWithPath: python)
        p.arguments = ["-I", "-u", res.appendingPathComponent("ytm_radio.py").path,
                       "--port", String(port), "--data-dir", support.path, "--ffmpeg", ffmpeg,
                       "--capture", res.appendingPathComponent("ytm-capture").path, "--own-group"]
        if !fm.fileExists(atPath: logURL.path) { fm.createFile(atPath: logURL.path, contents: nil) }
        if let fh = try? FileHandle(forWritingTo: logURL) {
            fh.seekToEndOfFile()
            fh.write("\n=== YT Radio started \(Date()) ===\n".data(using: .utf8)!)
            p.standardOutput = fh
            p.standardError = fh
        }
        p.terminationHandler = { [weak self] _ in
            DispatchQueue.main.async { self?.processEnded() }
        }
        do {
            try p.run()
            proc = p
            showProblem(nil)
        } catch {
            showProblem("Couldn't start the radio: \(error.localizedDescription)")
        }
    }

    private func processEnded() {
        proc = nil
        lastStatus = nil
        setIcon(connected: false, running: false)
        guard wantRunning else { return }
        failures += 1
        showProblem(failures >= 3 ? "The radio keeps stopping. Is the old Terminal script still running? See Show log."
                                  : "The radio stopped; restarting…")
        let w = DispatchWorkItem { [weak self] in self?.start() }
        restartWork = w
        DispatchQueue.main.asyncAfter(deadline: .now() + 3, execute: w)
    }

    private func stop() {
        wantRunning = false
        restartWork?.cancel()
        if let p = proc, p.isRunning {
            kill(-p.processIdentifier, SIGTERM)       // the whole group: python, ytm-capture, ffmpeg
            p.terminate()
            p.waitUntilExit()
        }
        proc = nil
        setIcon(connected: false, running: false)
    }

    @objc private func startStop() {
        if wantRunning { stop(); setSong("Radio stopped"); setPS5("PS5: not connected") }
        else { failures = 0; setSong("Starting…"); start() }
        startStopButton.title = wantRunning ? "Stop radio" : "Start radio"
    }

    // MARK: status

    private func poll() {
        guard proc != nil else { return }
        var req = URLRequest(url: URL(string: "http://127.0.0.1:\(port)/status")!)
        req.timeoutInterval = 1.5
        URLSession.shared.dataTask(with: req) { [weak self] data, _, _ in
            let j = data.flatMap { try? JSONSerialization.jsonObject(with: $0) as? [String: Any] }
            DispatchQueue.main.async { self?.show(j) }
        }.resume()
    }

    private func show(_ j: [String: Any]?) {
        guard let j = j else {
            if proc != nil { setSong("Starting…") }
            return
        }
        lastStatus = j
        failures = 0
        let song = (j["song"] as? String) ?? ""
        let paused = j["app_paused"] as? Bool
        if j["app_paused"] is NSNull || paused == nil {
            setSong("YouTube Music: not reachable")
            showProblem("Open YouTube Music and turn on Plugins → API Server, then click Allow for ytm-radio.")
        } else {
            setSong(song.isEmpty ? "No song" : ((paused! ? "⏸ " : "♪ ") + String(song.prefix(60))))
            if checkCapturePermission(ask: false) { showProblem(nil) }
        }
        let listeners = (j["listeners"] as? [[String: Any]]) ?? []
        if let l = listeners.first {
            let ip = l["ip"] as? String ?? "?"
            let listening = l["listening"] as? Bool ?? false
            setPS5("PS5 \(ip): " + (listening ? "playing YT Music" : "connected, not listening"))
        } else {
            setPS5("PS5: not connected (pick Custom in a car)")
        }
        setIcon(connected: !listeners.isEmpty, running: true)
    }

    /// ytm-capture records with a muted Core Audio process tap: macOS asks "YT Radio would like to record audio"
    /// by itself (System Audio Recording Only). Screen Recording is only needed for the ScreenCaptureKit fallback,
    /// so it is not asked for at start. Returns true when Screen Recording is allowed.
    @discardableResult
    private func checkCapturePermission(ask: Bool) -> Bool {
        if CGPreflightScreenCaptureAccess() { return true }
        if ask { CGRequestScreenCaptureAccess() }
        return false
    }

    private func showProblem(_ text: String?) {
        problemItem.title = text ?? ""
        problemItem.isHidden = (text ?? "").isEmpty
        problemLabel?.stringValue = text ?? ""
        problemLabel?.isHidden = (text ?? "").isEmpty
    }

    // MARK: actions

    private func cmd(_ c: String) {
        var req = URLRequest(url: URL(string: "http://127.0.0.1:\(port)/api/cmd?c=\(c)")!)
        req.httpMethod = "POST"
        req.timeoutInterval = 3
        URLSession.shared.dataTask(with: req) { [weak self] _, _, _ in
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.5) { self?.poll() }
        }.resume()
    }

    @objc private func cmdToggle() { cmd("toggle") }
    @objc private func cmdNext() { cmd("next") }
    @objc private func cmdPrev() { cmd("prev") }

    private var macIP: String { (lastStatus?["ip"] as? String) ?? "127.0.0.1" }

    @objc private func openRemote() {
        NSWorkspace.shared.open(URL(string: "http://\(macIP):\(port)/")!)
    }

    @objc private func copyStations() {
        let ip = macIP
        let s = """
        !1 YT Music=http://\(ip):\(port)/ytm
        !2 YT Music next song=http://\(ip):\(port)/next
        ~ YT Music previous song=http://\(ip):\(port)/prev
        """
        NSPasteboard.general.clearContents()
        NSPasteboard.general.setString(s + "\n", forType: .string)
    }

    @objc private func openYTM() {
        if let u = NSWorkspace.shared.urlForApplication(withBundleIdentifier: "com.github.th-ch.youtube-music") {
            NSWorkspace.shared.openApplication(at: u, configuration: NSWorkspace.OpenConfiguration())
        }
    }

    @objc private func toggleLogin() {
        do {
            if SMAppService.mainApp.status == .enabled { try SMAppService.mainApp.unregister() }
            else { try SMAppService.mainApp.register() }
        } catch {
            showProblem("Open at login failed: \(error.localizedDescription)")
        }
    }

    @objc private func showLog() { NSWorkspace.shared.open(logURL) }

    @objc private func quit() { NSApp.terminate(nil) }
}

let app = NSApplication.shared
let delegate = AppDelegate()
app.delegate = delegate
app.setActivationPolicy(.regular)       // Dock icon + window; the menu bar icon stays too
app.run()
