# To do

Work planned next. Done items move to [CHANGELOG.md](CHANGELOG.md). The longer plan is in [docs/plan.md](docs/plan.md).

## Playback speed (issue #3, v1.3.0)

Speeds 0.5x, 0.75x, 1x, 1.25x and 1.5x during the movie, with the sound at its own pitch. Requested in [GitHub issue #3](https://github.com/xesf/umd-player/issues/3).

How it works:

- The sound is time-stretched with WSOLA, written in `src/app/`, with no library. It cuts the sound into overlapping 20 ms pieces and places them closer together or further apart. Each piece's position is chosen by cross-correlation with the previous one, within about ±7.5 ms, so the joins do not click. To keep it cheap on the Vita, the search runs on a reduced mono copy of the sound.
- The pictures follow without a clock of their own: the playback clock counts the source sound consumed, so at 1.5x the pictures run 1.5x faster. With Screen sync on Display, the speed and the Display stretch multiply.
- Seeking, pausing and changing the audio track clear the stretcher's state.
- Only the movie itself changes speed. Disc menus, intros, interactive (UMD-PG) discs and DVD menus always play at 1x.
- A Speed row in the options panel. The time bar shows the speed (for example "1.5×") when it is not 1x. The speed is not saved: it goes back to 1x when the movie is left, as on the PSP.

Steps, one commit each:

- [x] The stretcher, with a test that checks a tone keeps its pitch and comes out at the right length at each speed (`tempotest`).
- [x] The UMD player.
- [ ] Check it on Android and macOS with the `fps:` and `sync:` log lines. So far it has run only in the headless `playtest`, with a simulated 60.17 Hz screen.
- [x] The DVD player.
- [x] The Speed row, the time bar label, the manual and `docs/manual.md`.
- [x] Release v1.3.0 (2026-12-22).

To check:

- [ ] The Vita's decoder and the disc reads keep up at 1.5x (45 pictures a second on a 30 fps disc).
- [ ] Subtitles stay in time at every speed (they are shown by the same clock as the pictures; not yet watched).
- [x] Sound and pictures stay together at every speed, with Screen sync on Display and on Audio (`playtest`: at most 22 ms apart after a change, then closing).
- [x] The stretched sound, by ear: samples from a film at each speed sound fine.
- [ ] Sound and pictures together, by eye on a real screen.

## Options panel like the PSP's △ menu (issue #3)

△ already opens the options panel: audio, volume boost, subtitles, screen, scanlines, Screen sync and chapter. A Speed row would have made eight rows, about 24 px too tall for a touch screen even with the shorter rows, so three of them moved into a Picture list.

- [ ] Ask the reporter of issue #3 which PSP menu items they miss (the PSP also had A-B repeat and a display-info view). Do not post without asking the maintainer first.
- [x] Screen, scanlines and Screen sync grouped into one Picture row that opens its own list. The main panel has 6 rows: audio, volume, subtitles, speed, picture, chapter. DVDs keep a Screen row, since they have no scanlines or Screen sync.

## Waiting for a test

- [ ] Windows: v1.2.2 fixes the stutter and the strip at the top of the picture in large and full-screen windows. Waiting for the user who reported it to confirm. If it still happens, ask for `%APPDATA%\umdplayer\log.txt` and the screen's refresh rate.
- [ ] Screen sync on Windows, Linux (Steam Deck) and the Vita: built, but not yet tested on the hardware.
- [x] `dvd2umd`: a full DVD with its menus on a real PSP (*Mad Max*, PSP-2000 with ARK, 2026-12-23).
- [x] `dvd2umd`: on the PSP-2000, *Star Wars* slowed down and crashed (reported 2026-12-24). Cause: the SPS timing. Fixed on 2026-12-30, and confirmed on the PSP.
- [x] `dvd2umd`: dull sound, as in a tunnel, on a PSP Street. Cause: the encoder left out everything above 4.5 kHz. Fixed in v1.3.2, and confirmed on the PSP (2026-12-31).
- [ ] `dvd2umd`: an NTSC film DVD, with menus. Video was converted from a real disc (*Tokyo Dome*); film was only tested on a made-up clip.
- [ ] `dvd2umd`: 4:3 discs (*Surface*, the menus of *Live at Slane Castle*): in PPSSPP the picture fills the screen and the highlights are off. Find out if a PSP does the same.
- [x] `dvd2umd`: *Star Wars* on the PSP, with a compressed menu file (2026-12-23).
- [ ] `dvd2umd`: the two full-disc images on the Vita, in umdplayer and in Adrenaline (see [docs/plan/dvd-to-umd.md](docs/plan/dvd-to-umd.md)).
