# Turtletone firmware for the M5Stack Cardputer ADV

The firmware half of **Turtletone Cardputer ADV**. The phone app is the player; the Cardputer is its
screen, keyboard and headphone jack. Change the song on either device and the other follows.

    Cardputer ADV  <--Wi-Fi-->  Turtletone app (server on the phone)  <-->  YouTube Music

Target: M5Stack Cardputer / Cardputer ADV (ESP32-S3, StampS3, 8 MB flash). PlatformIO + Arduino-ESP32 2.0.x.

## Build and flash

    pip install platformio
    cd cardputer-firmware
    pio run                  # build
    pio run -t upload        # flash: side switch OFF, plug USB-C, upload, switch back ON
    pio device monitor       # serial log (115200)

Or in VS Code: PlatformIO extension > Open Project > this folder. Libraries are fetched from `platformio.ini`.
Ports and the PCM rate are in `include/config.h`. No Wi-Fi password is stored in the code.

## First boot

1. The Cardputer scans Wi-Fi. Pick your network (or the phone hotspot) and type the password once.
   It remembers up to 6 networks and reconnects by itself.
2. It finds the phone and shows a pairing screen. In the app: Settings > Integrations > Connect your
   Cardputer ADV > **Generate code**. Type the 8 digits on the Cardputer, Enter.
3. Optional but recommended: a microSD card. Cover art is cached there, so screens load fast and RAM stays low.

## Screens

- **Home**: shelves of 64 px covers, one shelf at a time, sliding smoothly sideways. Up/down changes shelf,
  left/right moves along it. The shelves follow the app's Home: Speed dial, Quick picks, Keep listening,
  Mixes, Forgotten favorites, then the YouTube Music shelves (Covers and remixes, Mixed for you, Live
  performances, Heard in Shorts, Shows for you...). Only the shelf you are on and its neighbours are loaded,
  the rest is fetched when you get close. Home refreshes itself every 8 minutes.
  Press **F** to open the search box. **F** on an empty box or `` ` `` closes it, **Enter** searches, **Tab**
  changes songs / albums / artists / playlists / videos. Results open as a screen, **Del** goes back.
- **Genres**: only the genre boxes, two rows at a time.
- **Lists** (search results, Liked songs, queue...): always at least 3 rows on screen, with smooth up/down scrolling
  (the list and the highlight glide).
- **Library**: icon tiles in two rows (Playlists, Liked, Songs, Albums, Artists, History, Wi-Fi, Power off).
  Inside an item the songs, albums and playlists are one long sliding row of covers like Home
  (left/right one cover, up/down jumps four).
- **Player**: big cover, title, artist, progress. Lyrics (synced) and Queue are full-screen views.
  In Lyrics, long lines are split into several rows at word boundaries (the current line up to 4 rows, its
  neighbours up to 2), so nothing is cut off.
  Press **V** for the **disc view**: the cover turns into a big round label (thin dark rim, no hole) that spins while the song plays
  (and stops when paused). **V** again goes back to the rectangular cover. The choice is remembered.

Nothing is explained on screen: press **H** for the keys of the current tab. The panel also shows free
memory, the last reset reason and Wi-Fi strength.

## Keys

    Tab / 1-4    switch tab (Home, Genres, Library, Player)
    ; .          up / down (hold to repeat)        , /   left / right
    Enter        open / play                       Del or `   back
    Shift+letter jump to that letter in a list     a   sort A-Z
    Space        play / pause                      n p   next / previous
    , /          (Player) seek 10 s                s r   shuffle / repeat
    o            sound on phone or Cardputer       l     lyrics (, / shift the sync)
    q            queue                             m     menu (play next, add to queue, radio)
    - =          volume                            [ ]   brightness
    v (Player)   disc view / cover view     f (Home)     search box                        GO button   screen off / on

## Sound output

`o` switches where the sound plays, any time. While the Cardputer has the sound the phone is muted.
If the Cardputer is switched off or loses Wi-Fi, the phone gets its sound back within about 12 seconds.
"Power off" in Library tells the phone first, so it unmutes instantly. Cardputer audio runs about half a
second behind the phone; progress and lyrics account for it.

## Names are English-only on purpose

The Cardputer's big unicode fonts are slow to draw, and songs with Bengali / Hindi / Arabic / Japanese / Korean
titles made scrolling stutter. So non-English letters are removed from every title, artist, lyric line and the
now-playing text before anything is drawn. Accents are folded (`Beyoncé` becomes `Beyonce`), curly quotes and
dashes become plain ones, and a title that has no English letters at all is shown as `-`. The phone app is not
affected, only the Cardputer screen.

## Volume is always in sync

The Cardputer volume and the phone's **media volume** are the same value, with the same number of steps. Press
`-` / `=` on the Cardputer and the phone's volume moves; press the phone's volume keys and the Cardputer follows
(it shows the volume bar). The level is saved to flash only after you stop pressing, not on every step.

## Cover cache on the SD card

Covers are the heaviest thing on screen, so they have a three-level cache that keeps RAM small:

1. **RAM** (about 40 KB): only the covers on screen and the ones next to them.
2. **SD card** (`/tt/t3/<xx>/<cover>.jpg`, 256 small folders so lookups stay fast): a cover that left RAM is read
   back in about 3-5 ms, in the same frame, instead of being downloaded again. Scrolling back to covers you have
   already seen never waits for the phone.
3. **Phone**: only for covers never seen before. While nothing else is going on, the Cardputer downloads the covers
   of the list on screen (nearest first) straight into the SD card in the background, using no RAM, so scrolling
   far and fast finds them ready. It backs off while music streams and stops for 30 s if the phone does not answer.

Files are written as `.tmp` and renamed, a damaged cover is deleted and fetched again, and the whole folder is safe
to delete at any time.

## Memory and reliability

The Cardputer has no PSRAM, so RAM is the scarce resource. What this firmware does about it:

- **Lists are streamed.** Library, search, genres, queue, lyrics and Home shelves are read one item at a time
  instead of parsing a whole JSON document in RAM. The peak is a few KB instead of ~40 KB, which is what used to
  end in "low memory, try again".
- **Smaller fixed buffers.** Audio buffers 3 x 12 KB (was 3 x 16 KB), cover cache 40 KB (covers also live on the
  microSD card), default UI stack. Home keeps at most 120 items in RAM and fetches shelves on demand.
- **Screens are parked on the SD card** when you go deeper (search results, playlists) and read back on Back.
  If there is not enough RAM to read one back, the covers are dropped first and, if that is not enough, the
  screen is reloaded from the phone. It no longer tries an allocation that can reset the device (this was the
  crash when leaving search results while a song was playing).
- **Out-of-memory safety net.** If any allocation still fails, the cover cache is flushed and the allocation is
  retried instead of resetting.
- **No half-written files.** Parked screens are written to a temporary file and renamed. Covers are written the
  same way. A cover that fails to decode is deleted from the SD cache and downloaded again.
- **Reset loop protection.** After two panics / watchdog / brown-out resets in a row, the next start clears the
  SD caches (`/tt/sc`, `/tt/t2`) before doing anything else. The counter is reset after 45 s of normal running.
- Settings (Wi-Fi, pairing token, volume, brightness) are in flash (NVS). Nothing user-important is stored on the
  SD card, so a damaged or removed card can never lose them: delete `/tt` on the card any time, it is rebuilt.

Press **H** for the free memory, the lowest free memory seen, the last reset reason and Wi-Fi strength. If it
still resets, include that line in a bug report. For the SD card use FAT32 and a decent brand; a flaky card is
the most common cause of odd behaviour.

## Not built yet

- Playing offline songs stored on the SD card without the phone (needs its own player on the Cardputer).
- The app's "From the community", "Your daily discover" and "Similar to ..." shelves.
