# gta6-youtube-radio

**YouTube Music on the GTA VI car radio**, on a jailbroken PS5.

The YouTube Music desktop app plays on your Mac. `ytm_radio.py` turns its sound into an MP3 radio stream on your home
network, and [GTA6-FM](https://github.com/mastersword64/GTA6-FM) plays that stream as the **Custom** station in GTA VI's
radio wheel, with the song name in the wheel. You control it from your phone or with the controller.

```
YouTube Music app ──(muted process tap)──> ytm-capture ──PCM──> ffmpeg ──MP3 192k──> ytm_radio.py :8010 ──Wi-Fi──> GTA6-FM (PS5)
        ^                                                                                  │
        └────────── API Server plugin: play / pause / next / previous / song title ────────┘
```

- **Follows the car radio:** YouTube Music plays while GTA6-FM is playing the YT Music station and pauses when GTA6-FM
  pauses (you get out of the car, or tune to another station). The script asks GTA6-FM over UDP 9112.
- **Phone remote:** open `http://<mac-ip>:8010/` on your phone, then Add to Home Screen. Cover, song, progress,
  previous / play-pause / next, Like, song volume, and for the car: station ◀ ▶ and radio volume.
- **Controller:** on **!1 YT Music**, **R1 + D-pad Right** = next song, **R1 + D-pad Left** = previous song (two extra
  stations that skip, then play the same stream). To skip again, go back to !1 YT Music and press R1 + Right once more.
- The stream never stops (silence when nothing plays), so GTA6-FM never drops it and moves to another station.

> **Status: works on a real PS5** (GTA VI 01.002.001, GTA6-FM v2.0, YouTube Music desktop 3.12.1, 2026-12-03): the
> YouTube Music song plays as the Custom station through the TV, with the song name, pausing when you leave the car,
> and next / previous song. On that console GTA6-FM needed a fix to make any sound at all (see
> [Things to know](#things-to-know)). Please open an issue with what you see on yours.

---

## Repo layout

The repo has two things in it, on different branches:

| Branch | What it is |
|---|---|
| `main` | The Mac path: `ytm_radio.py` records the YouTube Music **app** and streams MP3 to GTA6-FM. Everything above describes this. |
| `fuse-gta6fm` | **The fused build**: `payload/` contains GTA6-FM's game integration and its ShellUI speaker service, so `ytradio.elf` is a single payload that talks to YouTube directly, writes PCM straight to the speaker and patches GTA VI itself. No GTA6-FM, no MP3, no HTTP. Not yet run on hardware — see its `payload/README.md`. |

The two branches differ only inside `payload/`. An earlier branch (`payload-ps5-standalone`) held the same
payload in its two-process form, handing MP3 to a separately installed `gta6fm.elf` over
`http://127.0.0.1:8010`; the fused branch contains all of its history, and it has been deleted.

## You need

- A Mac (Apple silicon or Intel, macOS 13+) on the same network as the PS5, with
  [Homebrew](https://brew.sh) `ffmpeg` and Python 3 (no extra packages).
- The **YouTube Music desktop app**: [pear-devs/pear-desktop](https://github.com/pear-devs/pear-desktop/releases)
  (formerly th-ch/youtube-music), unofficial.
- A jailbroken PS5 with an ELF loader on port 9021, and GTA VI 01.002.001 or 01.002.002.
- [GTA6-FM](https://github.com/mastersword64/GTA6-FM) (`gta6fm.elf`), see [below](#gta6-fm).

## Setup (once)

**Mac**

1. Install the YouTube Music app and sign in. Turn on **Plugins → API Server** (port 26538). To keep ads off the
   radio, also turn on **Plugins → Do Not Track** (the ad blocker; "In player" mode).
2. `brew install ffmpeg`
3. Build the capture tool (needs Xcode Command Line Tools), or on Apple silicon take `ytm-capture` from the
   [release](../../releases) (unzip it here; if macOS blocks it, build it instead):
   ```sh
   swiftc -O -swift-version 5 ytm-capture.swift -o ytm-capture
   ```
4. First run: `python3 ytm_radio.py`. The app asks to allow **ytm-radio**: click Allow (the token is kept in
   `.ytm-token`). macOS asks for **Screen & System Audio Recording** for your terminal: allow it, restart the terminal.
   On macOS 26 and later it asks to **record audio** instead (System Audio Recording Only).

**PS5**

1. `python3 ytm_radio.py --stations > stations.txt` writes the YT Music lines with your Mac's address. Add other
   stations below them if you like (HTTP MP3 streams only).
2. FTP `stations.txt` and [`ps5/radio.txt`](ps5/radio.txt) (`shuffle=0`, so YT Music is the first station) to
   `/data/gta6-fm/`.

## YT Radio.app (no Terminal)

`app/` builds **YT Radio.app**, a small Mac app that runs the radio for you: a window, a Dock icon and a menu bar
icon with the song, whether the PS5 is listening, ⏮ ⏯ ⏭, the phone remote, "Copy PS5 station lines", Open at login
and the log.

```sh
sh app/build_app.sh                         # needs Xcode Command Line Tools; builds app/YT Radio.app
cp -R "app/YT Radio.app" /Applications/
```

- It starts the radio when it opens and stops it when you quit it (⌘Q). Closing the window keeps it running.
- First run: macOS asks whether **YT Radio** may record audio: click Allow. (Or turn it on in System Settings →
  Privacy & Security → **Screen & System Audio Recording** → System Audio Recording Only, then reopen YT Radio.)
  The app is ad-hoc signed, so macOS asks again after every rebuild.
- It still needs Homebrew `python3` and `ffmpeg`. Log: `~/Library/Logs/YT Radio.log`; the app's access token is kept
  in `~/Library/Application Support/YT Radio/`.
- **YouTube Music is silent on the Mac while the radio runs; every other app plays normally.** On macOS 26+
  `ytm-capture` records YouTube Music with a Core Audio process tap set to *muted* (by bundle id, so it keeps working
  when YouTube Music restarts). Quit YT Radio and YouTube Music is heard on the Mac again. On older macOS, or if the
  tap can't be made, it falls back to ScreenCaptureKit, which also plays it on the Mac (`--sck` forces that).
- If the recording ever gives only silence while YouTube Music plays (10 s), it is restarted, the other way.
- Keep the volume slider inside YouTube Music at full: it changes the stream.
- `/cover.png` serves the current song's cover (256×256 PNG), for a "now playing" notification on the PS5.

## Every time

1. Mac: open YouTube Music and pick a playlist or mix (it can be paused).
2. Mac: open **YT Radio** (or run `python3 ytm_radio.py` and leave it running). The phone remote address is shown in
   the app (or printed by the script).
3. PS5: start GTA VI, send `gta6fm.elf` to the ELF loader. Get in a car → radio wheel → **Custom**.
4. Phone: open `http://<mac-ip>:8010/`. Status as JSON: `http://<mac-ip>:8010/status`.

Script options: `--port 8010`, `--api http://127.0.0.1:26538`, `--app <bundle id>` (capture another app, e.g.
`com.spotify.client`; song titles and skipping only work with YouTube Music), `--no-follow` (don't play/pause the app
for the PS5), `--ctl-port 9112`, `--stations`, `--data-dir` (where the token is kept),
`--ffmpeg` / `--capture` (paths), `--own-group` (used by the app).

## GTA6-FM

This repo doesn't include GTA6-FM (it has no license). Get it from
[mastersword64/GTA6-FM](https://github.com/mastersword64/GTA6-FM): its releases have `gta6fm.elf`, or build it on a Mac:

```sh
brew install llvm@18
curl -LO https://github.com/ps5-payload-dev/sdk/releases/download/v0.50/ps5-payload-sdk.zip
unzip -q ps5-payload-sdk.zip -d ~
git clone https://github.com/mastersword64/GTA6-FM && cd GTA6-FM
LLVM_CONFIG=/opt/homebrew/opt/llvm@18/bin/llvm-config make SDK=$HOME/ps5-payload-sdk
```

## Things to know

- **No sound from GTA6-FM at all, on every station?** Look in `/data/gta6-fm/radio.log` on the PS5 (FTP). If it says
  `copyin stub failed` / `ShellUI injection failed (-3), falling back to local audio`, GTA6-FM couldn't put its audio
  helper into ShellUI and its fallback doesn't reach the speakers. On our console the cause was that the freshly
  mapped memory in ShellUI was never touched, and the kernel write GTA6-FM uses can't write pages that don't exist
  yet; filling the region once with a ptrace write first fixed it. This is a change to GTA6-FM, so it is not in this
  repo (GTA6-FM has no licence); the change is meant to go to its author.

- Expect about half a second of delay; a skip takes a moment to be heard.
- If the Mac's IP address changes, write `stations.txt` again (or reserve the address in your router).
- GTA6-FM plays through the TV via ShellUI, not the game's mixer, so the sound may not reach headphones plugged into
  the controller ([VI-Patch #142](https://github.com/ZiZc3/VI-Patch/issues/142)).
- Anyone on your Wi-Fi can open the phone remote and the stream.
- For your own listening: it relays your own playback live and saves nothing.

## Credits

- [mastersword64/GTA6-FM](https://github.com/mastersword64/GTA6-FM): the Custom station and HTTP radio player on the PS5
- [ZiZc3/VI-Patch](https://github.com/ZiZc3/VI-Patch): the GTA VI radio research GTA6-FM is built on
- [pear-devs/pear-desktop](https://github.com/pear-devs/pear-desktop): the YouTube Music desktop app and its API Server
- [ps5-payload-dev/sdk](https://github.com/ps5-payload-dev/sdk), [FFmpeg](https://ffmpeg.org/) / LAME

Not affiliated with Google, YouTube, Rockstar Games or Sony.

## License

[MIT](LICENSE)
