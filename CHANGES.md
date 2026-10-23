# What this fork changes compared with upstream Metrolist

Base: [Metrolist](https://github.com/MetrolistGroup/Metrolist) 13.7.0 (GPL-3.0). Everything not listed
here is unchanged upstream code. (This file also serves as the "prominent notice of changes" that the
GPL asks for.)

## Android app (`android-app/`)

New:
- `app/src/main/kotlin/com/metrolist/music/cardputer/CardputerHub.kt`: HTTP + UDP server that the
  Cardputer talks to (pairing, state long-poll, library/search/Home/queue/lyrics/thumbnails, PCM audio stream).
- `.../cardputer/CardputerPairing.kt`: 8-digit pairing codes and tokens.
- `.../cardputer/CardputerKeepAliveService.kt`: optional foreground service so the server survives screen-off.
- `.../ui/screens/settings/integrations/CardputerSettings.kt`: Settings > Integrations > Connect your Cardputer ADV.
- `.../playback/audio/PcmTapAudioProcessor.kt`: taps the decoded audio to send to the Cardputer.

Touched (small hooks): `MusicService.kt` (mute / unmute while the Cardputer has the sound),
`NavigationBuilder.kt`, `IntegrationScreen.kt`, `PreferenceKeys.kt`, `AndroidManifest.xml`,
`res/values/metrolist_strings.xml`.

Home on the Cardputer (this release): `CardputerHub.kt` builds the shelves like the app's Home (Speed dial,
Quick picks, Keep listening, Mixes, Forgotten favorites, YouTube Music shelves incl. shows) and serves them
shelf by shelf (`/home`, `/homesec`, `/podcast`). If building fails it falls back to the original small Home.

Volume sync: `CardputerHub.kt` reports the phone's media volume (`vl`, `vm` in `/state`), accepts `/cmd?c=vol&v=N`,
and wakes the Cardputer when the phone's volume changes.

Phone-unmute fix: the audio socket is now closed when the Cardputer disappears, so a write to a switched-off
Cardputer can no longer block the unmute.

## Cardputer firmware (`cardputer-firmware/`)

Original work for this project (not part of Metrolist). Highlights of this release: search on Home (F),
separate Genres screen, two-row Genres and Library tiles, sliding cover rows in Library, smooth
carousel animation with cover prefetch, lazy-loaded Home shelves, silent auto-refresh, long-title cache,
crash-hardening (stack size, bounds clamps, memory guards), and Wrapped (never truncated) lyric lines, three-level cover cache (RAM / sharded SD / phone) with background pre-download, 3-row smooth lists, Player disc view (V: round spinning record label), English-only names on screen (other scripts are
stripped, accents folded), streamed JSON lists, smaller fixed buffers, safe screen restore from the SD card,
out-of-memory safety net, atomic SD writes, corrupt-cover cleanup, reset-loop protection and volume sync.
