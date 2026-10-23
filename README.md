<div align="center">

# Turtletone &times; Cardputer ADV

### Your YouTube Music player, with a pocket-sized screen, keyboard and headphone jack

**Modded by void0tty** &nbsp;·&nbsp; based on [Metrolist](https://github.com/MetrolistGroup/Metrolist) 13.7.0

![License](https://img.shields.io/badge/license-GPL--3.0-blue?style=for-the-badge)
![Android](https://img.shields.io/badge/Android-app-3DDC84?style=for-the-badge&logo=android&logoColor=white)
![ESP32-S3](https://img.shields.io/badge/M5Stack-Cardputer%20ADV-E7352C?style=for-the-badge)

</div>

---

## What is this?

An Android YouTube Music client (a Metrolist fork called **Turtletone**) that can drive an
**M5Stack Cardputer ADV** as a standalone-feeling music player:

```
 Cardputer ADV  <---- Wi-Fi ---->  Turtletone app (server on your phone)  <---->  YouTube Music
 screen + keys + headphone jack                  the real player
```

The phone does the heavy lifting (login, library, streaming, decoding). The Cardputer is the screen, the
keyboard and the headphone output. Change the song on either one and the other follows instantly.

---

## Highlights of this mod

### On the Cardputer
- **Home that looks like the app's Home.** Shelves of big covers: *Speed dial, Quick picks, Keep listening,
  Mixes, Forgotten favorites*, then YouTube Music's own shelves such as *Covers and remixes, Mixed for you,
  Live performances, Heard in Shorts, Shows for you*. Up/down changes shelf, left/right slides along it.
- **Shelf-by-shelf loading.** Only the shelf you are on and its neighbours are in memory, the rest loads as
  you get close. Home refreshes itself in the background every 8 minutes and keeps your place.
- **Search is its own thing.** Press **F** on Home: a search box appears. **F** again closes it, **Enter**
  searches, **Tab** switches songs / albums / artists / playlists / videos. No search tab in the way.
- **Genres screen** with the genre boxes in two clean rows. **Library** icons in two rows too.
- **Lists always show 3+ rows** and scroll smoothly (search results, liked songs, queue).
- **Library lists look like Home.** Inside Playlists, Songs, Albums... items are a sliding row of covers with
  the name underneath, not a plain list.
- **Smooth scrolling.** Covers glide, the selection ring follows, covers are prefetched just before they
  slide in, long titles are cached so scrolling does not hitch.
- **Always smooth, even with non-English songs.** Bengali, Hindi, Arabic, Japanese... titles used to make the
  scroll stutter (big unicode fonts are slow to draw), so the Cardputer shows names in plain English letters only
  (accents folded, other scripts removed; a title with no English letters shows as `-`). The phone app is unchanged.
- **Volume in sync.** The Cardputer volume and the phone's media volume are the same value: change one, the other
  follows.
- **Built for a tiny RAM.** Lists are streamed instead of parsed whole, screens are parked on the SD card, big
  allocations are checked first, and there is an out-of-memory safety net and reset-loop protection. No more
  "low memory, try again" walls (see the firmware README for details).
- **Spinning disc view.** Press **V** on the Player: the album art becomes a round record label that spins like a
  real turntable while the song plays. **V** again brings back the rectangular cover.
- **Synced lyrics that never get cut off**: long lines wrap onto several rows.
- **Synced lyrics, queue, shuffle / repeat, volume, brightness**, all from the keyboard.
- **Sound on the Cardputer's headphone jack** or on the phone. Switch any time with **O**.
- **Wi-Fi manager**: scans, remembers up to 6 networks, reconnects by itself. Pair once with an 8-digit code.
- **Three-level cover cache** (RAM, microSD, phone): covers you have seen come back instantly, the list on screen
  is pre-downloaded in the background, and RAM stays small.

### On the phone
- **Settings > Integrations > Connect your Cardputer ADV**: generate a pairing code, optional "keep server
  running in background" (survives screen-off), optional sync of your YouTube Music login.
- **Phone gets its sound back automatically.** While the Cardputer plays, the phone is muted. If the Cardputer
  is switched off or leaves Wi-Fi, the phone unmutes by itself within about 12 seconds (the audio socket is
  closed so a dead connection can no longer keep the phone muted).
- **Volume sync**: phone media volume <-> Cardputer volume, same steps, both directions.
- Everything else is stock Metrolist.

---

## Repository layout

| Folder | What it is |
|---|---|
| [`android-app/`](android-app) | The Turtletone Android app (Metrolist 13.7.0 + Cardputer server). |
| [`cardputer-firmware/`](cardputer-firmware) | PlatformIO firmware for the Cardputer ADV. |
| [`CHANGES.md`](CHANGES.md) | Exactly what differs from upstream Metrolist. |

---

## Quick start

**1. Build and install the app**
```bash
cd android-app
./gradlew assembleFossRelease        # Windows: .\gradlew.bat assembleFossRelease
```
Install the APK, sign in to YouTube Music. In *Settings > Integrations > Connect your Cardputer ADV* turn on
**Keep server running in background**, and set the app to **No restrictions** in Android's battery settings.

**2. Flash the Cardputer**
```bash
pip install platformio
cd cardputer-firmware
pio run -t upload       # side switch OFF, USB-C, upload, then switch back ON
```

**3. Pair**
Pick your Wi-Fi (or the phone hotspot) on the Cardputer and type the password once. When the pairing screen
appears, tap **Generate code** in the app and type the 8 digits on the Cardputer. Done.

Optional: put a microSD card in the Cardputer for the cover cache.

---

## Keys

| Key | Action | Key | Action |
|---|---|---|---|
| `Tab` / `1`-`4` | Home, Genres, Library, Player | `Space` | Play / pause |
| `;` `.` | Up / down (hold to repeat) | `n` `p` | Next / previous |
| `,` `/` | Left / right (Player: seek 10 s) | `s` `r` | Shuffle / repeat |
| `Enter` | Open / play | `o` | Sound on phone / Cardputer |
| `Del` or `` ` `` | Back | `l` | Lyrics |
| `f` (Home) | Search box | `q` | Queue |
| `v` (Player) | Disc view / cover view | | |
| `Shift` + letter | Jump to letter | `m` | Menu (play next, add to queue, radio) |
| `-` `=` | Volume | `[` `]` | Brightness |
| `H` | Help for the current tab, memory, last reset reason | GO button | Screen off / on |

---

## Status and known limits

This is an **experimental hobby mod**. It is built and tested by one person on one phone and one Cardputer,
so expect rough edges.

- Not on the Cardputer yet: *From the community*, *Your daily discover* and *Similar to ...* shelves, and
  playing offline songs from the SD card without the phone.
- Cardputer audio runs about half a second behind the phone; progress and lyrics account for it.
- If the Cardputer resets, press **H** afterwards: the panel shows the last reset reason and free memory.
  Please include it in a bug report.

Found a bug? Open an issue with: what you did, what happened, the **H** panel text, and your phone model.

---

## Disclaimer

For personal use. Using YouTube Music with third-party clients and devices may go against YouTube's terms of
service; use a spare account if you are worried. If YouTube Music is not available in your region, the app
needs a VPN or proxy, just like Metrolist. This project is not affiliated with or endorsed by YouTube, Google,
M5Stack or the Metrolist team.

## Credits

- **[Metrolist](https://github.com/MetrolistGroup/Metrolist)** by MetrolistGroup and contributors, the app this
  is built on (GPL-3.0). Huge thanks, none of this exists without it.
- **M5Stack** for the Cardputer, **M5Cardputer / M5Unified / M5GFX** libraries, **ArduinoJson**.
- Cardputer integration, firmware and this mod: **void0tty**.

## License

The Android app is a derivative of Metrolist and is licensed under the **GNU GPL v3** (see [`LICENSE`](LICENSE)).
The Cardputer firmware in this repository is released under the same license. Source for everything is in this
repository; see [`CHANGES.md`](CHANGES.md) for the list of modifications.
