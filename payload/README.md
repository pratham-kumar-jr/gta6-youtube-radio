# YT Radio (payload)

**YouTube Music on the GTA VI car radio, played by the PS5 itself.** No computer has to stay on, and there is
nothing else to install: this one payload (`ytradio.elf`) downloads and decodes YouTube's own audio on the
console and plays it straight out of the console's speaker, as a station in GTA VI's radio wheel. You control
it from a phone or browser on the same Wi-Fi.

```
            PS5 (jailbroken)
 ┌──────────────────────────────────────────────────────────────┐
 │  ytradio.elf                                                 │
 │    YouTube ──HTTPS──> download ─> decode ─> PCM              │
 │                                              │               │
 │                    ┌─────────────────────────┴──────────┐    │
 │                    │                                    │    │
 │                    ▼                                    ▼    │
 │    speaker service (in SceShellUI)          GTA VI (in memory)│
 │    plays the PCM through the                station added to   │
 │    console's audio output                   the radio wheel    │
 └──────────────────────────────────────────────────────────────┘
        ▲ phone / browser on the same Wi-Fi: http://<PS5-IP>:8010/
          search, paste a link, queue, skip, volume, GTA VI on/off
```

The audio never becomes an MP3 and never goes through a socket to a second player: the decoded samples are
handed to the speaker service that this payload injects into `SceShellUI` (the only process with the console's
audio-output budget). GTA VI is patched directly, so the station appears in the wheel with a live song title.

This is a different approach from the rest of this repo (`ytm_radio.py`, which records the YouTube Music
**app** running on a Mac). This payload needs no Mac at all: the PS5 talks to YouTube directly.

## Status

The radio engine, the YouTube client and the phone remote are tested on a real, jailbroken PS5 (GTA VI
`PPSA38500` 01.002.001, 2026-12-04). **The fused build — the game integration and the speaker service inside
this payload — has been built and verified statically but not yet run on hardware.** Specifically verified
here, on a host machine:

- the three GTA VI code caves assemble to byte-identical code to the version that was tested in-game (the
  build checks this every time and fails if it ever drifts),
- every game address the payload writes is inside a range that VI-Patch's own cave map reports as free, so
  this payload and VI-Patch do not overwrite each other (`make coexist`),
- the speaker protocol (BEGIN/PCM/volume/pause/flush/END) against a stand-in service.

What has **not** been exercised on a console: the kernel-memory access, the `SceShellUI` injection, and the
game offsets in this particular build. Treat the first run as a test, and read the log at
`/data/gta6-yt-radio/ytradio.log`.

## You need

- A jailbroken PS5 with an ELF loader on port 9021 (e.g. `elfldr`), **kstuff** loaded, and `ftpsrv` for the one-time
  setup below.
- GTA VI, on a version whose offsets this build knows (`PPSA38500` 01.002.001 / 01.002.002).
- Internet access on the PS5 itself (YouTube is reached directly, not through any computer).

Nothing else — GTA6-FM is no longer needed, and there is no `stations.txt` to edit.

## Setup (once)

1. **Build or obtain `ytradio.elf`** — see [Building](#building) below.
2. **Send `ytradio.elf` to the ELF loader** (port 9021), the same way you send any payload — a payload
   sender app, your payload manager, or `make send PS5_IP=<console address>` (see below). You can also add it
   to a payload manager like pldmgr so it's one click.

If you previously used the two-payload setup, you can delete `gta6fm.elf` and the `!1 YT Music` lines from
`/data/gta6-fm/stations.txt` — this payload does both jobs now. Leaving them does no harm.

## Every time

1. **Start `ytradio.elf`.** A notification shows the phone address, e.g. `http://192.168.1.50:8010/`.
2. **Open that address on your phone** (same Wi-Fi), search for a song or paste a YouTube/YouTube Music link.
3. **In GTA VI**, get in a car (or put on your character's headphones) and pick the **Custom** station.

The last playlist, song and volume are remembered and resume after a restart.

### The phone page

- Now playing (title, artist, progress), play/pause, previous/next, song volume.
- **Search** for a song, or **paste a link** to a YouTube/YouTube Music playlist or song.
- The **queue**, with a tap on any song to jump to it.
- **GTA VI**: on adds the station to the radio wheel and plays in the car; off leaves the game alone and
  YouTube plays only where you press Listen.
- **Listen on this device**: plays the same audio right in that phone or browser, with or without the game.
- Car radio controls (station ◀ ▶, radio volume).

In the car, **R1 + D-pad Right/Left** skips to the next/previous song.

### Ads and non-music parts

YT Radio only ever requests a song's own audio track from YouTube — it never requests the separate videos
YouTube's own player inserts as ads, so none play. It also asks
[SponsorBlock](https://sponsor.ajay.app/) which parts of a video aren't the song (label/sponsor promos, talking,
intros/outros) and skips those, for songs the SponsorBlock community has already marked.

## Wheel thumbnails

The wheel icon is one 128x128 RGBA texture per station entry. There is a proven way to own it; it is not in
this build, but the mapping below is what implementing it needs (all RVAs are GTA VI `PPSA38500`
01.002.001, and all of it is copied from VI-Patch's working `src/radioinject/`):

| What | RVA | Notes |
|---|---|---|
| UI image factory (`RawImage::Create`) | `0x8EE1900` | `(format 1, 1 mip, &{u32 w=128, u32 h=128}, 0, 0, 0)` → image; `+0x08` refcount, `+0x38` plane |
| Plane descriptor | `image+0x38` | `{u32 w, u32 h, u64 pitch, u64 size, u8 *data}` — 128 rows of 512 B |
| `GetTexture` (vtable slot 22) | `0x8EF1290` | `(image, tm)`; must run on a helper thread, never a game thread |
| UI texture manager | `[[0xAF8D9F0]+0x9E80]` (fallback `0xAF8D9F8`) | validate by vtable `0xA3E59A8` |
| UI texture vtable | `0xA3E5C50` | `+0x60` → `grcTexture`, `+0x18` → linear RGBA pixels (pitch 512) |
| Text/name lookup site | `0x1F6B340` | the hook that already carries the song name — a UI thread |
| Icon donor station | `"The Vault"`, hash `0x914C61B6` | whose wheel icon the Custom entry borrows |

The sequence is: hook the text lookup, request one image, write 128 rows of RGBA into its plane, then start
one helper thread that calls `GetTexture` (that call blocks until the render thread serves it, which is why
it cannot run on a game thread). **This payload does not do that**, and does not need to: our row borrows the
donor station's icon key, so the game has already made the texture we draw into, and writing its pixels is the
entire update. The steps above are what you would need only to give the station a picture under a *new* key.
Two things bit VI-Patch on a real console and are worth knowing even so:

- Once the texture exists, writing new pixels straight into `grcTexture+0x18` updates the shown icon **at
  once, even with the wheel open** — so a per-song cover needs no new texture, just a 64 KB copy per song.
- Never put your texture into the game's streaming icon slot. When the game unloads wheel icons its own
  free path releases that slot through the streaming pool; a texture from anywhere else faults
  (`int 0x41`) — that is VI-Patch issue #135.

Cave placement matters too: VI-Patch's icon hook lives at `0x8F6AE70` (312 B, in the free
`0x8F6AE70..0x8F6AFDF` range) and its state at `0xE7C6E50`. Both are outside the ranges this payload claims,
so the two can coexist, but an implementation here must pick its own free range and prove it with
`make coexist`.

## Coexisting with VI-Patch

This payload patches three places in the game (the radio-off request, the per-station update, and the station
name lookup) and needs a little game memory for its state. Both are placed inside the gaps that
[VI-Patch](https://github.com/ZiZc3/VI-Patch)'s own cave map marks as free, so a separately installed VI-Patch
payload keeps working. `make coexist` re-derives that from VI-Patch's `check_caves.py --report` and fails if any
address this payload uses is outside a free range.

When VI-Patch's own Custom radio is running, this payload does not install its caves or clone a station at all:
it attaches to VI-Patch's Custom station and takes it over in place, which needs no new memory. The two cannot
show two different stations, so whichever payload owns the Custom station, you get one — this one.

## Limitations

What the wheel can and can't show, and what hasn't held up to testing, explained once here so repeat reports
aren't needed:

- **Per-song picture on the radio wheel.** Our UI row borrows the donor station's icon key (`ui_entry()` copies
  it in), so the wheel draws the picture the game made for that key. The cover is decoded to 128x128 RGBA
  (`cover_rgba128`) and written straight into that texture's pixel memory — one 64 KB `kernel_proc_copyin` per
  song change, no texture creation, no hook. VI-Patch verified on a console that such a write shows at once,
  even with the wheel open. Nothing of ours ever goes into the game's streaming icon slot, so there is nothing
  for the game's unload path to free (the `int 0x41` crash of VI-Patch issue #135 cannot happen here).
  The first song change after the wheel has drawn the row takes effect immediately; a change made before the
  row exists is logged and retried on the next song. The song's cover **also** shows in the pop-up
  notification and on the phone page.
- **The wheel shows ~30 characters.** YT Radio trims YouTube's title (drops the featured-artist credits list
  many uploads append after `|`, and suffixes like "(Official Video)") so a real song name fits, but very long
  song titles can still be cut.
- **Pausing is best-effort.** The song pauses when the game is paused (the pause menu or the map, read
  from the game's own time-flags) and when the game is not the focused app (home screen, or another app in
  front, read from the system's focused-app id). Both are read-only checks polled every 250 ms. If the
  game's memory cannot be read, or the system call fails, it stays playing rather than guessing — a wrong
  pause is worse than a song that keeps playing for a moment. The radio wheel, weapon wheel and phone do
  *not* pause it: the game keeps running behind those, and the game's own station would keep playing too.
- **No home-screen app tile is confirmed working.** YT Radio tries to register one (the same system call
  Payload Manager and other homebrew use), through a small separate helper so a failure there can't crash
  playback — but this hasn't been confirmed to actually appear on a home screen yet. Until it's confirmed,
  open the PS5's browser and go to `http://127.0.0.1:8010/` instead.
- **A burst of YouTube 403s** can happen (seen in testing); YT Radio retries each song once with a fresh
  session, and after 3 failures in a row waits 20 s rather than racing through the queue.

## Building

Needs the [PS5 Payload SDK](https://github.com/ps5-payload-dev/sdk), `nasm` (the game caves are assembled from
source), and on macOS Homebrew `llvm` (for its `lld`) and `xxd` (ships with Xcode Command Line Tools).

```sh
sh tools/deps.sh                                  # fetches pinned third-party sources (see below), once
PS5_PAYLOAD_SDK=~/ps5-payload-sdk make ps5         # -> build/ps5/ytradio.elf
make send PS5_IP=192.168.1.50                      # sends it to the ELF loader
make host                                          # -> build/host/ytradio: the same code, for testing on a Mac/Linux box
make coexist                                       # proves the game addresses fit around VI-Patch
```

The build assembles the three GTA VI code caves from `src/asm/*.asm` into `src/caves_gen.h`. It assembles each
one a second time at the addresses the original project used and compares against the blobs it shipped, so a
wrong address in `src/asm/addrs.inc` fails the build instead of shipping. The speaker service is built as its
own ELF and embedded into `ytradio.elf` (`src/svc/svc_embed.S`), so there is one file to send.

`tools/deps.sh` downloads pinned, checksummed releases of:

| | License | Used for |
|---|---|---|
| [BearSSL](https://bearssl.org/) 0.6 | MIT | TLS, for talking to YouTube over HTTPS |
| [Opus](https://opus-codec.org/) 1.5.2 | BSD-3-Clause | decoding YouTube's audio |
| [yyjson](https://github.com/ibireme/yyjson) 0.10.0 | MIT | parsing YouTube's API responses |
| [shine](https://github.com/savonet/shine) 3.1.1 | LGPL-2.0 | encoding the stream for the phone/browser "Listen" |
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

- [mastersword64/GTA6-FM](https://github.com/mastersword64/GTA6-FM): the GTA VI integration in
  `src/gta_game.c` (the radio-wheel station, the silent-station cave, the radio-off cave, the name capture) and
  the speaker service in `src/svc/` are **ported from GTA6-FM** and are part of this build. GTA6-FM has no
  published licence, so this port is a local modification for personal use — **this fused build is not
  redistributable as-is.** If you are packaging it for anyone else, get GTA6-FM's author's permission first.
- [ZiZc3/VI-Patch](https://github.com/ZiZc3/VI-Patch): its `src/caves.map` and `check_caves.py` are what the
  addresses here are chosen and checked against, and the "attach to the existing Custom station" path exists so
  the two can run together. VI-Patch also has no published licence; the same caveat applies.
- [ps5-payload-dev](https://github.com/ps5-payload-dev): the SDK this is built with, and whose sample code
  (`install_app`, `notify`) this payload's home-tile and pop-up code follows.
- BearSSL, Opus, yyjson, shine, stb_image, QR Code generator — see the table above.

Not affiliated with Google, YouTube, Rockstar Games or Sony.

## License

The code original to this repo is [MIT](../LICENSE), same as the rest of the repo — except:

- `third_party/` (fetched by `tools/deps.sh`, not committed here), which keeps each project's own licence;
- `src/gta_game.c`, `src/svc/`, and the ported cave logic, which come from GTA6-FM and VI-Patch and carry no
  licence from their authors (see [Credits](#credits)).
