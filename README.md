# gta6-youtube-radio

**YouTube Music on the GTA VI car radio**, on a jailbroken PS5.

One payload does everything. `ytradio.elf` knows how to download and decode YouTube's own audio on the
console, plays it straight out of the console's speakers, and adds **YT Music** as a station in GTA VI's
radio wheel with the live song title. No computer has to stay on, no second payload, no MP3, no stream to
point at.

```
                    PS5 (jailbroken)
 ┌─────────────────────────────────────────────────────────────┐
 │  ytradio.elf                                                │
 │    YouTube ──HTTPS──> decode ──> PCM                         │
 │                                    │                         │
 │              ┌─────────────────────┴──────────────────┐      │
 │              ▼                                        ▼      │
 │   speaker service (in SceShellUI)            GTA VI (memory) │
 │   plays the PCM through the                  station in the   │
 │   console's audio output                     radio wheel      │
 └─────────────────────────────────────────────────────────────┘
      ▲ phone / browser on the same Wi-Fi: http://<PS5-IP>:8010/
        search, paste a link, queue, skip, volume, GTA VI on/off
```

- **In the car:** the station plays through the TV, with the song name in the wheel. **R1 + D-pad
  Right/Left** skips to the next/previous song.
- **Follows the game:** the audio stops when the pause menu or the map is open, and when the game is no
  longer the focused app (home screen, another app in front).
- **Phone remote:** open `http://<PS5-IP>:8010/` on your phone, then Add to Home Screen. Search, paste a
  link, the queue, previous / play-pause / next, song volume, and for the car: station ◀ ▶ and radio volume.
- **No ads.** It only requests a song's own audio track, never the separate videos YouTube inserts as ads,
  and it uses [SponsorBlock](https://sponsor.ajay.app/) to skip intros, outros and talking.

> **Status:** the YouTube client, the decoder, the phone remote and the speaker service are tested on a real
> jailbroken PS5 (GTA VI `PPSA38500` 01.002.001). The game integration in this build is verified statically —
> the caves reassemble byte-identical to the version tested in-game, and every game address it writes is
> inside a VI-Patch-free range — but this exact fused build has not been run on hardware yet. Treat the first
> run as a test, and read `/data/gta6-yt-radio/ytradio.log`. Please open an issue with what you see.

---

## Repo layout

| Path | What it is |
|---|---|
| `payload/` | **The payload.** `ytradio.elf` — everything described above. See [`payload/README.md`](payload/README.md). |
| `app/`, `ytm_radio.py`, `ytm-capture.swift` | The older Mac path, kept for reference: record the YouTube Music **desktop app** and stream MP3 to the console. The payload needs none of it. |

Everything on `main` is the fused build. The earlier branches (`fuse-gta6fm`, and before that
`payload-ps5-standalone`, which handed MP3 to a separately installed `gta6fm.elf`) are merged and deleted.

## You need

- A jailbroken PS5 with an ELF loader on port 9021 (e.g. `elfldr`), **kstuff** loaded, and `ftpsrv` if you
  want to read the log over FTP.
- GTA VI `PPSA38500` 01.002.001 or 01.002.002 (the build knows those offsets).
- Internet access on the PS5 itself — YouTube is reached directly.

Nothing else. No Mac, no `stations.txt`, no second payload.

## Setup (once)

1. **Get `ytradio.elf`** from the [releases](../../releases), or build it — see
   [`payload/README.md`](payload/README.md#building).
2. **Send it to the ELF loader** on port 9021, the same way you send any payload: a payload sender app, your
   payload manager, or:
   ```sh
   cd payload && make send PS5_IP=<console address>
   ```
   Add it to a payload manager such as pldmgr and it is one click from then on.

If you used the old two-payload setup, you can delete `gta6fm.elf` and the `!1 YT Music` lines from
`/data/gta6-fm/stations.txt` — this payload does both jobs now. Leaving them does no harm.

## Every time

1. **Start `ytradio.elf`.** A notification shows the phone address, e.g. `http://192.168.1.50:8010/`.
2. **Open that address on your phone** (same Wi-Fi), search for a song, or paste a YouTube / YouTube Music link.
3. **In GTA VI**, get in a car and pick the **Custom** station.

The last playlist, song and volume are remembered and resume after a restart.

## Things to know

- **The wheel shows the song's picture.** The cover is decoded to 128×128 RGBA and written into the wheel
  icon's pixels on each song change — no texture is created and nothing is hooked, see
  [`payload/README.md`](payload/README.md#wheel-thumbnails). A cover change lands as soon as the wheel has
  drawn the row once; before that it is logged and picked up on the next song. The cover **also** shows in
  the pop-up notification and on the phone page.
- **The wheel shows about 30 characters.** Titles are trimmed (featured-artist credits after `|`, suffixes
  like "(Official Video)") so a real song name fits, but very long titles can still be cut.
- **Audio goes through ShellUI, not the game's mixer,** so it may not reach headphones plugged into the
  controller ([VI-Patch #142](https://github.com/ZiZc3/VI-Patch/issues/142)).
- **Anyone on your Wi-Fi** can open the phone page and control the radio.
- Expect about half a second of delay; a skip takes a moment to be heard.
- **No sound at all?** Read `/data/gta6-yt-radio/ytradio.log` over FTP. `copyin stub failed` /
  `ShellUI injection failed` means the speaker service could not be placed in ShellUI — see the note in
  [`payload/README.md`](payload/README.md).

## Credits

- **[GTA6-FM](https://github.com/mastersword64/GTA6-FM)** — the idea this build follows: patch GTA VI so a
  custom station appears in the radio wheel, and play audio out through a ShellUI speaker service. This
  payload's game integration and speaker service are a port of that design. GTA6-FM publishes no licence, so
  the ported code here is a local modification for personal use and **this build is not redistributable as
  is** — ask its author first if you intend to package it for anyone else.
- **[VI-Patch](https://github.com/ZiZc3/VI-Patch)** — the GTA VI radio research, and the cave map the
  addresses here are chosen and checked against, so the two can be installed together. Also unlicensed; the
  same caveat applies.
- **[pear-devs/pear-desktop](https://github.com/pear-devs/pear-desktop)** — the YouTube Music desktop app and
  its API Server, used by the older Mac path.
- **[ps5-payload-dev/sdk](https://github.com/ps5-payload-dev/sdk)**, **[FFmpeg](https://ffmpeg.org/)** / LAME.

Not affiliated with Google, YouTube, Rockstar Games or Sony.

## License

[MIT](LICENSE) — for this repository's own code. The ported GTA6-FM and VI-Patch portions are not covered by
it; see [Credits](#credits).
