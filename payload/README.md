# YT Radio (payload)

**YouTube Music on the GTA VI car radio, played by the PS5 itself.** No computer has to stay on: this payload
(`ytradio.elf`) downloads, decodes and streams YouTube's own audio on the console, and plays it into
[GTA6-FM](https://github.com/mastersword64/GTA6-FM)'s **Custom** station. You control it from a phone or
browser on the same Wi-Fi.

```
            PS5 (jailbroken)
 ┌──────────────────────────────────────────────────────────────┐
 │  ytradio.elf                                                 │
 │    YouTube ──HTTPS──> download ─> decode ─> MP3 encode        │
 │                                   └─> http://127.0.0.1:8010  │
 │                                              │               │
 │  gta6fm.elf (started by ytradio.elf itself)  ▼               │
 │    plays http://127.0.0.1:8010/ytm as the Custom station     │
 │    in GTA VI's radio wheel, with the song name                │
 └──────────────────────────────────────────────────────────────┘
        ▲ phone / browser on the same Wi-Fi: http://<PS5-IP>:8010/
          search, paste a link, queue, skip, volume, GTA VI on/off
```

This is a different approach from the rest of this repo (`ytm_radio.py`, which records the YouTube Music
**app** running on a Mac). This payload needs no Mac at all: the PS5 talks to YouTube directly.

## Status

Tested on a real, jailbroken PS5 (GTA VI `PPSA38500` 01.002.001, GTA6-FM v2.0+ with its ShellUI-injection fix,
2026-12-04): songs, mixes, playlists, search and pasted links all play through GTA6-FM's Custom station, with a
readable song title on the radio wheel. Known gaps are listed under [Limitations](#limitations) below — please
read that before assuming something is a bug.

This is a hobby project, built the same way the rest of this repo was: iterating against one real console. It
will have rough edges on consoles and GTA6-FM builds that differ from the one above.

## You need

- A jailbroken PS5 with an ELF loader on port 9021 (e.g. `elfldr`), **kstuff** loaded, and `ftpsrv` for the one-time
  setup below.
- **[GTA6-FM](https://github.com/mastersword64/GTA6-FM)** (`gta6fm.elf`) already working on your console — this
  payload starts it for you, but doesn't replace it or include its code (see [Credits](#credits)).
- GTA VI, same version GTA6-FM supports.
- Internet access on the PS5 itself (YouTube is reached directly, not through any computer).

## Setup (once)

1. **Build or obtain `ytradio.elf`** — see [Building](#building) below.
2. **Put `gta6fm.elf` where YT Radio can find it.** It looks in, in order:
   `/data/pldmgr/payloads/gta6fm/gta6fm.elf`, `/data/gta6-fm/gta6fm.elf`, `/data/gta6-yt-radio/gta6fm.elf`.
   If you already run GTA6-FM through Payload Manager (pldmgr), it's already in the first path.
3. **Point GTA6-FM at the PS5 itself.** Add these three lines to `/data/gta6-fm/stations.txt` on the console
   (FTP), replacing any `ytm_radio.py`-style lines that point at a Mac's IP address:
   ```
   !1 YT Music=http://127.0.0.1:8010/ytm
   !2 YT Music next song=http://127.0.0.1:8010/next
   ~ YT Music previous song=http://127.0.0.1:8010/prev
   ```
   GTA6-FM sorts stations by name and starts on the first one, so these names keep YT Music first (`!1`, `!2`)
   and last (`~`). On `!1 YT Music`, R1 + D-pad Right/Left skips to the next/previous song.
4. **Send `ytradio.elf` to the ELF loader** (port 9021) once, the same way you send any payload — a payload
   sender app, your payload manager, or `make send PS5_IP=<console address>` (see below). You can also add it to
   a payload manager like pldmgr so it's one click.

## Every time

1. **Start only `ytradio.elf`.** It starts `gta6fm.elf` itself if it isn't already running — you don't need to
   launch GTA6-FM separately. A notification shows the phone address, e.g. `http://192.168.1.50:8010/`.
2. **Open that address on your phone** (same Wi-Fi), search for a song or paste a YouTube/YouTube Music link.
3. **In GTA VI**, get in a car (or put on your character's headphones) and pick the **Custom** station.

The last playlist, song and volume are remembered and resume after a restart.

### The phone page

- Now playing (title, artist, progress), play/pause, previous/next, song volume.
- **Search** for a song, or **paste a link** to a YouTube/YouTube Music playlist or song.
- The **queue**, with a tap on any song to jump to it.
- **GTA VI**: on starts `gta6fm.elf` and plays in the car; off leaves GTA6-FM alone and YouTube plays only
  where you press Listen.
- **Listen on this device**: plays the same stream right in that phone or browser, with or without the game.
- Car radio controls (station ◀ ▶, radio volume) once GTA6-FM has connected.

### Ads and non-music parts

YT Radio only ever requests a song's own audio track from YouTube — it never requests the separate videos
YouTube's own player inserts as ads, so none play. It also asks
[SponsorBlock](https://sponsor.ajay.app/) which parts of a video aren't the song (label/sponsor promos, talking,
intros/outros) and skips those, for songs the SponsorBlock community has already marked.

## Limitations

What GTA6-FM's wheel can and can't show, and what hasn't held up to testing, explained once here so repeat
reports aren't needed:

- **No picture on the radio wheel.** GTA6-FM's station entry can show text only; its icon is a one-time static
  copy from another station's asset, not a channel for per-song pictures. This would need new texture-injection
  code written into GTA6-FM itself — out of scope here (see [Credits](#credits) on why that code isn't ours to
  write into). The song's cover **does** show in the pop-up notification's title/artist and on the phone page.
- **The wheel shows ~30 characters.** YT Radio trims YouTube's title (drops the featured-artist credits list many
  uploads append after `|`, and suffixes like "(Official Video)") so a real song name fits, but very long song
  titles can still be cut.
- **No pause when you back out to the PS5 home screen, or open the map/pause menu.** GTA6-FM doesn't track
  these states at all, and the one PS5 system call that looked promising for "home screen vs. game" turned out
  to return unreliable values on real hardware (confirmed by testing, and consistent with other open-source
  PS5 homebrew's own notes on that exact API). Rather than silently get this wrong — it already caused one
  song to wrongly stay paused — the song keeps playing in these cases, matching how GTA6-FM's own `mode=car`
  pause already works (vehicle in/out, Custom station on/off).
- **No home-screen app tile is confirmed working.** YT Radio tries to register one (the same system call
  Payload Manager and other homebrew use), through a small separate helper so a failure there can't crash
  playback — but this hasn't been confirmed to actually appear on a home screen yet. Until it's confirmed,
  open the PS5's browser and go to `http://127.0.0.1:8010/` instead.
- **A burst of YouTube 403s** can happen (seen in testing); YT Radio retries each song once with a fresh
  session, and after 3 failures in a row waits 20 s rather than racing through the whole queue.

## Building

Needs the [PS5 Payload SDK](https://github.com/ps5-payload-dev/sdk) and, on macOS, Homebrew `llvm` (for its
`lld`) and `xxd` (ships with Xcode Command Line Tools).

```sh
sh tools/deps.sh                                  # fetches pinned third-party sources (see below), once
PS5_PAYLOAD_SDK=~/ps5-payload-sdk make ps5         # -> build/ps5/ytradio.elf
make send PS5_IP=192.168.1.50                      # sends it to the ELF loader
make host                                          # -> build/host/ytradio: the same code, for testing on a Mac/Linux box
```

`tools/deps.sh` downloads pinned, checksummed releases of:

| | License | Used for |
|---|---|---|
| [BearSSL](https://bearssl.org/) 0.6 | MIT | TLS, for talking to YouTube over HTTPS |
| [Opus](https://opus-codec.org/) 1.5.2 | BSD-3-Clause | decoding YouTube's audio |
| [yyjson](https://github.com/ibireme/yyjson) 0.10.0 | MIT | parsing YouTube's API responses |
| [shine](https://github.com/savonet/shine) 3.1.1 | LGPL-2.0 | encoding the MP3 stream GTA6-FM reads |
| [stb_image](https://github.com/nothings/stb) (single header, pinned commit) | public domain | decoding cover thumbnails |
| [QR Code generator](https://github.com/nayuki/QR-Code-generator) 1.8.0 (C) | MIT | the home-tile page's QR code |

`tools/make_tas.sh` (macOS) regenerates `src/trust_anchors.h` (the root CAs the payload trusts, from the system
keychain) if you ever need to.

## How it talks to YouTube

No official API: it speaks YouTube's own InnerTube protocol, the same one the YouTube apps use, as the
`VISIONOS` client — chosen because it hands back a song's audio URL directly, without the signature-decipher
step other clients need. This is the same approach (and some of the same reasoning) as
[miami-ytradio](https://github.com/tepaseointenso/miami-ytradio)'s own YouTube client, built independently
here. YouTube can change this at any time, which would need a follow-up fix.

## Credits

- [mastersword64/GTA6-FM](https://github.com/mastersword64/GTA6-FM): the Custom station and HTTP radio player on
  the PS5. **Not included here** — GTA6-FM has no published licence, so this payload only starts your own copy
  of it through the console's ELF loader; it never bundles, modifies or redistributes GTA6-FM's code.
- [ps5-payload-dev](https://github.com/ps5-payload-dev): the SDK this is built with, and whose sample code
  (`install_app`, `notify`) this payload's home-tile and pop-up code follows.
- BearSSL, Opus, yyjson, shine, stb_image, QR Code generator — see the table above.

Not affiliated with Google, YouTube, Rockstar Games or Sony.

## License

[MIT](../LICENSE), same as the rest of this repo — except `third_party/` (fetched by `tools/deps.sh`, not
committed here), which keeps each project's own licence; see the table above.
