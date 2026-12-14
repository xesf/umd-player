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

- [ ] The stretcher, with a test that checks a tone keeps its pitch and comes out at the right length at each speed.
- [ ] The UMD player, checked on Android and macOS with the `fps:` and `sync:` log lines.
- [ ] The DVD player.
- [ ] The Speed row, the time bar label, the manual and `docs/manual.md`; then release v1.3.0.

To check:

- [ ] The Vita's decoder and the disc reads keep up at 1.5x (45 pictures a second on a 30 fps disc).
- [ ] Subtitles stay in time at every speed.
- [ ] Sound and pictures stay together at every speed, with Screen sync on Display and on Audio.

## Options panel like the PSP's △ menu (issue #3)

△ already opens the options panel: audio, volume boost, subtitles, screen, scanlines, Screen sync and chapter. A Speed row makes eight rows, about 24 px too tall for a touch screen even with the shorter rows.

- [ ] Ask the reporter of issue #3 which PSP menu items they miss (the PSP also had A-B repeat and a display-info view). Do not post without asking the maintainer first.
- [ ] Group screen, scanlines and Screen sync into one Picture row that opens its own short list, so the main panel keeps 5 or 6 rows: audio, volume, subtitles, speed, picture, chapter. Making the panel scroll is the fallback, but it hides rows.
- [ ] Do this together with the Speed row, in v1.3.0.

## Waiting for a test

- [ ] Windows: v1.2.2 fixes the stutter and the strip at the top of the picture in large and full-screen windows. Waiting for the user who reported it to confirm. If it still happens, ask for `%APPDATA%\umdplayer\log.txt` and the screen's refresh rate.
- [ ] Screen sync on Windows, Linux (Steam Deck) and the Vita: built, but not yet tested on the hardware.

## Docs

- [ ] `docs/manual/player-options.png` is out of date: it does not show the Volume boost and Screen sync rows.
