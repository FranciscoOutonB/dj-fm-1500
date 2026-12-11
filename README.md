# DJ-FM 1500 — FM-1 firmware

The M-VAVE FM-1 as two DJ decks with a mixer. It plays the MP3s of a rekordbox USB drive, with scrolling color
waveforms, beat grids, sync, loops, beat jump, hot cues, memory points, a three-band EQ, a filter and effects, all from
the FM-1's keys and knobs. Over WiFi it is also up to four players on a Pro DJ Link network: keep-alives (50000),
status (50002), beats and precise position (50001) as the players send them, so lighting software (Foton's DJ Link
panel, R3NE, others) follows its BPM, beat and position. Site: <https://dj-fm.app>.

**Status: in development.** It works on the author's FM-1, and it has rough edges: see "Known limits" below before a
gig. Installing it replaces the firmware on your FM-1 (you can install another one again afterwards, V15 included: the
package brings the update loader). It does not read other firmwares' projects or samples.

An app on [fm1-base](https://github.com/charlesvestal/fm1-base) (`base/`, a git submodule) with WiFi
(`fm1.toml wifi = true`) and the USB host, plus one patch to felucca-bsp (`patches/`, applied by `build.sh`).

> **Compatible with Pro DJ Link. Not affiliated with or endorsed by AlphaTheta / Pioneer DJ.** Pioneer DJ,
> rekordbox and PRO DJ LINK are trademarks of their respective owners, named only to say what this works with. The
> players announce themselves as **"DJ-FM 1500"**, never as a Pioneer model. Only the unencrypted USB export
> (`PIONEER/rekordbox/export.pdb`, `ANLZ*.DAT`) is read, never rekordbox's encrypted databases.

## Build and test

```
./build.sh --host            # the host simulator: app/build/host/fotondeck_host
tools/host_test.sh           # drive images (FAT32/MBR, exFAT/GPT, FAT16) + the simulator's scripts, screenshots
tools/parity/run.sh          # the C packets / rekordbox readers against Foton's, byte for byte (--foton: regenerate)
./build.sh                   # app/build/fotondeck.fwsc (JieLi toolchain in Colima, AC79 SDK in ~/fw-AC79_AIoT_SDK)
```

`FM1D_LIVE=1 app/build/host/fotondeck_host SCRIPT OUTDIR`: the simulator on this computer's real network (UDP
broadcast on 50000-50002, the script's waits in real time): Foton's DJ Link panel on the same network sees the
players. `usbdisk FILE` in a script plugs a drive image in.

## Using it

- **WiFi**: SETTINGS page (GLO), the WIFI NETWORK row. SEL looks for networks, PRESET picks one, SAVE joins; a password is typed on the FM-1
  (SELECT the letter, OCT+ next, OCT- back, SAVE joins, HOME leaves). Over USB (when the port is not reading drives):
  `python3 base/tools/fm1_remote.py wifi join SSID PASSWORD`. Networks joined are kept (six).
- **No network around**: a radio with no network joined keeps looking for its networks, and each look took the
  processor from the decks (the sound skipped every couple of seconds). So once a deck plays with no network joined,
  the radio is turned off ("WIFI OFF") and stays off until the FM-1 is turned off and on. Joined to a network it is
  left on.
- **Same network segment**: Pro DJ Link is broadcast. The FM-1, the players and the lighting computer must be on one
  subnet (one access point or the same LAN bridged into WiFi); a router between segments never passes the packets.
  Access points with "client isolation" / "AP isolation" block them too.
- **USB drives**: the FM-1 starts with its USB port reading drives. The FM-1 gives no power, so the drive needs a
  **powered OTG Y-cable** (a charger on one leg, the drive on the other) or a powered hub. One drive at a time (the
  first found); FAT16, FAT32 or exFAT, 512-byte sectors. A drive that stops answering is waited for (up to 20 s), not
  reset: the decks keep their tracks.
- **Back to the computer** (to install a firmware, or to use the computer as the drive): GLO, the MUSIC FROM row,
  PRESET to COMPUTER, SAVE. The FM-1 restarts on the computer's side for that one start; the next start reads drives
  again.
- **The computer as the drive** (no cable at hand): MUSIC FROM on COMPUTER (above), the FM-1 on the computer's USB, and
  `python3 tools/fm1_drive.py /Volumes/YOUR_DRIVE` (a mounted rekordbox USB drive, or a drive image). It makes an image
  of the export and the analysis files and serves its sectors over USB-MIDI SysEx (`app/pcdrive.c`); BROWSE shows the
  tracks as from a drive. Slower than a drive (the library takes a few seconds to open). The link carries about
  32 KB/s of sound: for two decks playing at once use `--kbps 96` (24 KB/s; at 128 the two need all of it and drop
  out at the least hiccup).
- **Pages**: HOME the decks and the mixer on one screen; HOME again BROWSE, and again back. BROWSE:
  SELECT the track, PRESET all tracks / playlists, SEL the order (the list's, by artist, by BPM), SAVE loads into the
  deck in focus, OCT- / OCT+ load the picked track into deck 1 / 2. Outside BROWSE, OCT- / OCT+ put deck 1 / 2 in focus. GLO the SETTINGS page: SELECT the row,
  PRESET its value (players 1-4, the first player number, the metronome click, the beat jump's size, the effects'
  mix, the WiFi network, MUSIC FROM), SAVE joins the network picked or applies MUSIC FROM, and below them the network
  joined and the players heard. GLO again: DIAG, the drive's reads and the sound's skips, for when it stutters.
- **The keys: an octave per deck** (deck 1 from the lowest F, deck 2 the octave above; touching a deck's keys puts it in
  focus for the knobs). The same controls in each octave:

  | key | control | key | control |
  |---|---|---|---|
  | F | CUE | F# | LOOP IN |
  | G | PLAY / PAUSE | G# | LOOP OUT |
  | A | nudge slower (held) | A# | RELOOP / EXIT |
  | B | nudge faster (held) | C# | loop halved (no loop: beat jump size down) |
  | C | beat loop of 4 (again: out) | D# | loop doubled (no loop: beat jump size up) |
  | D / E | beat jump back / forward | | |

  CUE as the players do it: paused, the cue point goes here (on the nearest beat) and the deck plays from it while the
  key is held, back to it when let go (PLAY meanwhile keeps it playing); playing, back to the cue point, stopped. The
  nudge keys move the pitch 4 % while held and put it back (on a deck in sync they move its phase, and the other deck
  keeps its tempo). **Paused, the nudge keys search finely** (a touch 10 ms; held: on at half speed, then at twice),
  to put a cue or a hot cue in its place; there is no sound while searching. OCT- / OCT+ load
  the track picked in BROWSE into deck 1 / 2 (not into a deck playing on air). The keys light up: PLAY while playing,
  CUE at the cue point, the loop keys as below; the rest of a loaded deck's octave dim. The three keys above deck 2's
  octave act on the deck in focus: F5 / G5 the memory point before / after, F#5 a memory point here (kept until the
  track is loaded again; the drive is not written).
- **Decks and mixer, one screen** (the knobs act on the deck in focus): deck 1 on top, the mixer in the middle, deck 2
  below. K1 HI, K2 MID, K3 LOW (killed to +6 dB), K4 the filter (left low-pass, right high-pass); each stops at its
  middle for a moment as a fast turn passes it. PRESET the channel's fader, ALGO the crossfader. SELECT the pitch (the
  range's fine steps; turned fast, its coarse ones).
- **The buttons** (every one lit dim, bright while its function is on), on the deck in focus:

  | button | function |
  |---|---|
  | SEL | SYNC: the deck's tempo to the tempo master's, or to the other deck when no master is named; its beat is put on the other's when SYNC goes on and when the deck starts. Turning SELECT lets sync go |
  | ENV | MASTER TEMPO (key lock); ENV held + SELECT: the pitch range |
  | SEQ | the pitch back to 0 |
  | LFO | tempo master (the handoff as the players do it) |
  | ARP | HOT CUE mode (below) |
  | FX | the keys are effects (below) |
  | REC | a memory point here |
  | HOME | DECKS / BROWSE |
  | GLO | SETTINGS, again DIAG |
  | EDIT | CUE: the deck in the headphones' side of a split output (below) |
  | PLAY | nothing yet (play and cue are the keys') |

- **Split output, for a cue** (SETTINGS, the OUTPUT row): STEREO, or the FM-1's one stereo output split in two mono
  sides, L CUE / R MASTER (or the other way round), for a splitter cable: one side to the headphones, the other to
  the speakers. EDIT puts the deck in focus in the cue side (CUE on the deck, EDIT lit), heard there before its
  fader, after its EQ and filter; with no deck's CUE on, the cue side carries the master too. The effects are heard
  on the master only.
- **Hot cues (ARP)**: in HOT CUE mode, F# G# A# C C# D D# E of a deck's octave are hot cues 1-8. A key with a hot
  cue is lit: the deck goes there, playing. A key without one is dim: the hot cue is set here (on the beat, when
  playing). REC held + the key clears it. F, G, A and B stay CUE, PLAY and the nudge. rekordbox's hot cues A-C come
  with the track; those set on the FM-1 last until the track is loaded again (the drive is not written).
- **Effects (FX)**: FX turns the keys into pads of effects, each deck's octave for that deck, while held (FX again:
  the keys are the deck's again; FX lit meanwhile). FX held + ALGO: how much of the effect (the mix, 0-100 %).

  | keys | effect |
  |---|---|
  | F, F#, G, G# | ROLL 1/16, 1/8, 1/4, 1/2 beat: a short loop from the last 1/N before here; let go, the track goes on where it would be had it played on |
  | A, A#, B | ECHO 1/4, 1/2, 1 beat (following the tempo), its repeats ringing out after |
  | C, C#, D | REVERB short, medium, long, its tail ringing out after |
  | D#, E | PHASER slow, fast |

  Lo-fi on purpose, in little memory: one echo or reverb at a time (the last deck to ask; 8 KB of the cache's ways used
  as RAM): the echo at 11 kHz in 8 companded bits (at most 0.74 s: a beat slower than 81 BPM is halved), the reverb
  at 22 kHz. The effect shows on its deck (ROLL 1/8, ECHO 1/2, REV L, PHASE: orange while held).
- **Master out meter**: in the header on the decks' page, L over R, -48 to 0 dB: green, amber from -6 dB, red when
  the output clips, the peak held a moment.
- **Pitch range** (ENV held + SELECT; per deck, ±16 % at start): ±6 % (0.02 % slow, 0.1 % fast), ±10 % (0.05 / 0.1 %),
  ±16 % (0.05 / 0.1 %), WIDE ±100 % (0.5 / 1 %). A pitch outside the new range is brought into it. Sync stays to 0.01 %
  and widens the range by itself when the other deck's tempo needs it (half and double tempo count as the same).
- **Master tempo** (DECKS page, ENV tapped; lit while on): the key lock, "MT" on the deck: the pitch changes the
  tempo, not the tone. Sent in the status (0x158), and the key the status reports then stays the track's.
- **Loops** (each deck's octave; any page): LOOP IN (on the nearest beat), LOOP OUT (on the nearest beat; the playhead
  goes back in), RELOOP / EXIT (out of the loop; out of it: back to its start, on); halve / double the loop (1/8 to 64
  beats, following the grid). C: a beat loop of 4 beats from the beat playing (the same key again: out). As the players do, the status carries the loop while
  it is on (start, end, whole beats; play state 4) and the position packets wrap with it. The keys light up: in a loop
  IN / OUT / RELOOP lit (C too for a loop of 4), out of one RELOOP dim.
- **Screen** (DJ colors: deck 1 blue, deck 2 pink, the master purple, playing green): each deck shows its number, title,
  BPM, pitch, MST / SYNC / MT / loop / range, a countdown in bars to the next memory point (or the end; blinking in the
  last 4), and the time left (blinking in the last 30 s). Under that is the scrolling color waveform: rekordbox's
  `PWV5` from `ANLZ0000.EXT`, or the monochrome `PWV3`, over 4 s, read from the drive a block at a time around the
  playhead. Its grid beats are ticked (the bar's first longer), the loop is green, the cue point orange and the memory
  points red. Below it is the whole track's preview (`PWAV`). Between the decks is the mixer: EQ and filter bars from
  their middle, the meters and faders, then a phase meter with each deck's beat in the bar and a dot for how far apart
  their beats are (green within 10 ms), and the crossfader. The left edge of a deck on air and its PLAY key flash with
  its beat (the C key too on the bar's first).
- **dbserver** (TCP 12523 / 1051): other devices (Foton, R3NE) ask it for a loaded track's title, artist, key,
  duration, BPM, beat grid, memory points, preview waveform, and from the drive its color waveform and song structure.

## Known limits

- **Sound can still skip** when something keeps the processor for longer than the decks have decoded ahead (about
  150 ms of sound, under a second of the file). The DIAG page (GLO twice) counts the skips and what the FM-1 was at
  (`DROPS`: RD reading sound, LD other reads, DE decoding, DR drawing, NT the network, EL anything else) and the slow
  reads. With WiFi joined to a network it has not been measured yet.
- **The grid and the sound**: rekordbox counts a file with a valid LAME tag from one frame earlier than the others;
  the decks follow that (measured against the beats of 80 tracks). Files from other encoders were not measured.
- **One stereo output** (the FM-1's): a cue only by splitting it in two mono sides (OUTPUT, above). A USB audio card
  as a second output is planned, not done.
- Hot cues D-H of rekordbox (`PCO2`, in the `.EXT` file) are not read; hot cues and memory points set on the FM-1 are
  not saved to the drive.
- Only MP3. No artwork.
- The color preview of the whole track (`PWV4`) is not drawn: the monochrome `PWAV` is (the scrolling one is in color).
- The pitch range is not in the status packet (no field for it in what is known of it): the network sees the pitch.
- Hardware validation of the USB mass-storage path (written against the SIE model of felucca-bsp's MIDI host).

MPL-2.0 (`LICENSE`).

## Licence and credits

MPL-2.0 (`LICENSE`), Copyright (C) 2026 Francisco Outón.

- Built on [fm1-base](https://github.com/charlesvestal/fm1-base) by Charles Vestal and
  [felucca-bsp](https://github.com/hugelton/felucca-bsp) (Felucca by Leo Kuroshita, Hügelton Instruments), both
  MPL-2.0; their own notices and third-party licences are in `base/LICENSING.md`, `base/LICENSES/` and `base/bsp/NOTICE`.
  The changes this firmware makes to them are in `patches/`, under MPL-2.0.
- WiFi uses JieLi's binary libraries from the AC79 SDK (not in this repository; fm1-base links them at build time).
- `app/minimp3.h`: [minimp3](https://github.com/lieff/minimp3) by lieff, CC0, changed as its header says.
- The players' protocol code follows Foton Decks (the author's own).
- No samples, sound banks or recordings are in the package: every sound comes from the drive you plug in.

Not affiliated with or endorsed by M-VAVE, AlphaTheta / Pioneer DJ, or any other company named here.
