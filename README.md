# UMD Player

A UMD Video player for the PS Vita, Windows, Linux (Steam Deck and Steam Machine included), macOS and Android. It plays the movies, TV episodes and concerts that Sony sold on UMD for the PSP, from `.iso`, `.cso` or `.zso` disc images. On the Vita it runs natively: no Adrenaline, no PSP firmware. It can also play a disc through its own menus, as a PSP does.

| | |
|---|---|
| ![The library](docs/manual/library-info.png) | ![The settings panel](docs/manual/settings.png) |
| ![The options panel during a movie](docs/manual/player-options.png) | ![The time bar](docs/manual/player-bar.png) |

The screenshots use placeholder discs. With your discs, the library shows each disc's own background art and animated icon, and plays its music.

## Features

- **Every disc plays**: H.264 on the Vita's hardware decoder, and on computers with the app's own decoder, field-coded discs included; ATRAC3plus audio decoded in software.
- **A PSP-style library**: each disc's background, animated icon and music; the resume point of every disc. Movies in subfolders show in one list, or with Folders set to Grouped, each folder is one entry (a series volume, a genre).
- **The disc's own menus** ("Start with: Disc"): logos, warnings, menu screens with their animations, and the disc's audio, subtitle, chapter and extras choices.
- **Interactive movies (UMD-PG)** such as Summer Days: choices, and passwords to carry the story from disc to disc. Discs played through their menus continue where you left them.
- **Audio and subtitles**: switch tracks while the movie plays; default languages for new discs, subtitles in the Vita's language.
- **Screen modes**: Fit, Zoom (finds black bars inside the picture), Fill and Stretch.
- **Fast seeking**: hold left or right to rewind or fast-forward, jump by chapter, or drag along the time bar on the touch screen.
- **Remembers** where you stopped each disc and its settings.
- **Info sheets** (off by default): a UMD Archive Collective info sheet for each disc, with its title, languages, aspect ratio, size and checksums, in a `metadata` folder beside the images.
- **DVD-Video too** (decrypted DVD images, `.iso` with ISO 9660 or UDF): MPEG-2 video, AC-3, DTS, LPCM and MPEG audio, subtitles, chapters, angles, and with "Start with: Disc" the DVD's own menus. A picture from the film is its cover in the library. The app does not decrypt DVDs: rip them with a tool you have the right to use.
- **Make your own UMD**: [`dvd2umd`](#make-your-own-umd), a command-line tool, converts a DVD into a UMD Video image, with its menus.
- **Battery-aware**: the screen stays on during a movie, and the CPU runs at 333 MHz while it plays.

## Install

1. Install `umdplayer-v<version>.vpk` from the [releases](https://github.com/xesf/umd-player/releases) with VitaShell.
2. Turn on "Enable unsafe homebrew" in the HENkaku settings (Adrenaline needs it too).
3. Copy UMD Video disc images (and DVD images, if you like) to `umd/` or `pspemu/ISO/VIDEO/` on `ux0:`, `uma0:` (an SD2Vita beside the memory card) or `imc0:` (Vita Slim, PS TV).

The [manual](docs/manual.md) covers every screen and control; the app's LiveArea has a Manual button with a short version.

On Windows, Linux and the Steam Deck, see [UMD Player on computers](docs/desktop.md): download the package for your system, copy disc images to the `UMD` folder in your home folder, and run it. Keyboard, gamepad, mouse and touch screen all work. On macOS, build it from source.

On Android 8.0 and later, see [UMD Player on Android](docs/android.md): install the APK, allow "All files access", and copy disc images to the `UMD` folder on the internal storage.

## Controls

| Button | Library | During a movie | In the options panel |
|---|---|---|---|
| Up, Down | Choose a disc; hold to scroll | Next or previous chapter | Choose a row |
| Left stick | Scroll the list, faster the further you push | | |
| Left, Right | | Back or forward 10 s; hold to rewind or fast-forward | Change the value |
| L, R | | Previous or next title on the disc (episodes, extras) | |
| Cross | Play the disc, or open a folder | Pause or play | Go to the chosen chapter, or open the Picture list |
| Square | Play the disc from the start | Next screen mode | |
| Triangle | Settings | Options panel | Close it |
| Circle | Back out of a folder | Back to the library (with disc menus: the disc's menu) | Close it, or go back from the Picture list |
| Start | | Pause or play | |
| Select | Show or hide the disc's name and resume point | Time bar (with disc menus: back to the library) | |

The options panel's Speed row plays the movie at 0.5x to 1.5x, with voices at their own pitch. It goes back to 1x when you leave the movie.

Screen sync, in the options panel's Picture list, chooses what paces a movie. With Display, the default, pictures change on a steady beat of the screen's refreshes, and the sound plays up to 1% faster or slower to match (the screen and the disc rarely run at exactly the same rate). With Audio, the sound plays at its own speed and the pictures follow it, which on most screens holds a picture one refresh longer every few seconds. Display needs the screen's refreshes: on Linux the app reads them from `/dev/dri`, and without access to it uses Audio.

On the touch screen, a tap shows or hides the time bar; slide along it and lift your finger to jump there. On Android the bar also has an Options button, and a double tap goes 10 seconds back or forward; see [UMD Player on Android](docs/android.md).

## Make your own UMD
`dvd2umd` converts a DVD into a UMD Video image that plays on a PSP, and in UMD Player like any other disc. The image keeps the film, the extras, the chapters, the audio tracks, the subtitles and the DVD's own menus. `dvd2umd` is a command-line tool that you build from source; the release downloads do not include it.

UMD Player also plays DVD images directly, so you do not have to convert a DVD for the Vita or a computer. A converted film is smaller (1.8 GB by default, instead of up to 8.5 GB) and uses the Vita's hardware video decoder.

### What you need

- A decrypted `.iso` image of a PAL or NTSC DVD that you have the right to copy. Encrypted DVDs and video files such as `.mp4` or `.mkv` do not work.
- macOS or Linux.
- FFmpeg, x264, CMake and libsndfile. On macOS, install them with `brew install ffmpeg x264 cmake libsndfile`.
- About 15 GB of free disk space for the work files.

### Set up the tools (once)

1. Get the source of UMD Player, and build `dvd2umd`:

   ```
   git clone https://github.com/xesf/umd-player
   cd umd-player
   make -C tools
   ```

2. Build the sound encoder. UMD sound is ATRAC3plus, which FFmpeg cannot encode. `dvd2umd` uses [atracdenc](https://github.com/dcherednik/atracdenc) with three patches from this repository:

   ```
   git clone --recursive https://github.com/dcherednik/atracdenc build/deps/atracdenc
   cd build/deps/atracdenc
   git checkout cb17070 && git submodule update --init --recursive
   git apply ../../../tools/dvd2umd/atracdenc-framesize.patch
   git apply ../../../tools/dvd2umd/atracdenc-gha-loop.patch
   git apply ../../../tools/dvd2umd/atracdenc-bitalloc.patch
   sed -i.bak '/CMAKE_OSX_ARCHITECTURES/d' CMakeLists.txt     # macOS with Homebrew: build for this Mac only
   cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build
   cd ../../..
   ```

3. Tell `dvd2umd` where the sound encoder is. Run this command again in every new terminal, in the `umd-player` folder:

   ```
   export ATRACDENC="$PWD/build/deps/atracdenc/build/src/atracdenc"
   ```

### Convert a DVD

1. Look at the DVD. The list shows its titles, and if they are PAL or NTSC. A `*` marks the longest title, which `dvd2umd` treats as the film:

   ```
   ./build/host/dvd2umd movie-dvd.iso --list
   ```

2. Make a short test image. `--seconds 20` converts only the first 20 seconds of each scene:

   ```
   ./build/host/dvd2umd movie-dvd.iso -o test.iso --seconds 20
   ```

   Some DVDs with many subtitle tracks stop here with "late packets", because the cuts put too many subtitles together. The whole disc can still convert.

3. Convert the whole disc. A film takes about half an hour on an Apple Silicon Mac:

   ```
   ./build/host/dvd2umd movie-dvd.iso -o umd/movie.iso --title "My Movie" --size 1950
   ```

   The last line of the output starts with `wrote umd/movie.iso`. If the conversion stops before that, run the same command again: it continues with the steps that are left.

4. Play the image on your computer:

   ```
   make run ARGS=umd/movie.iso
   ```

5. Delete the work folder, `umd/movie.iso.work`, when the image plays well.

| Option | What it does |
|---|---|
| `--title "Name"` | The name that the player and the PSP show. Without it, the DVD's volume name |
| `--size MB` | The size to aim for: 1800 by default, about what a UMD holds. A larger size gives a better picture, up to 2500 kbit/s. For a PSP, use 1950 or less: a PSP is [reported](https://archive.org/details/qros-guide-to-encoding-psp-custom-umd-movies...image-by-cpf) not to play images over 2 GB |
| `--kbps N` | The film's video bit rate, instead of a size |
| `--audio-langs es,en`, `--sub-langs es,pt` | The languages of the DVD's audio and subtitle tracks, in their order, for a DVD that does not name them. Without these, such a track shows as Unknown |
| `--work DIR` | Where the work files go. Without it, a folder beside the image, named after it with `.work` at the end |

Use a new work folder when you change the options or the DVD, because `dvd2umd` reuses the files that it finds there.

### Play the image on a PSP

You need a PSP with custom firmware, such as ARK.

1. Copy the image to `ISO/VIDEO/` on the memory stick.
2. Make sure that the memory stick has a `VIDEO` folder at the top. The folder can be empty, but without it the PSP does not list the image.
3. On the PSP, go to Video > Memory Stick and start the movie. The PSP restarts, and shows the movie as a UMD in the drive.
4. Start the UMD.

If a film slows down, loses its sound or freezes on the PSP after a few minutes, the image was made with `dvd2umd` from v1.3.1 or earlier. Update the source, build `dvd2umd` again, and convert the DVD again.

If the PSP says "This video cannot be played" with the code 80108786, 80108785, 80108732 or 80108701, the image was made with `dvd2umd` from v1.3.0 or earlier. Update the source, build `dvd2umd` again, and convert the DVD in a new work folder.

### Play the image on a Vita

Copy the image to `umd/` or `pspemu/ISO/VIDEO/`, as in [Install](#install). To see the DVD's menus, set "Start with" to Disc.

The [build plan](docs/plan/dvd-to-umd.md) explains how the conversion works and lists its limits.

## Build

Requirements: a C99 compiler for the host tools and the desktop players, and [VitaSDK](https://vitasdk.org) for the Vita. The player uses only what each system provides: Cocoa and Core Audio on macOS, the Win32 API on Windows, X11 and ALSA on Linux (Debian and Ubuntu: `libx11-dev libasound2-dev`), and the NDK (NativeActivity, AAudio) on Android, which builds with the Android SDK and NDK and no Gradle.

```
cmake -S . -B build/vita && cmake --build build/vita   # build/vita/umdplayer-v<version>.vpk
make                                                   # the desktop player for this machine: build/macos or build/linux
make PLATFORM=windows                                  # Windows, with mingw-w64: build/windows/umdplayer.exe
make app ARCHS="arm64 x86_64"                          # the Mac app, universal: build/macos-universal/UMDPlayer.app
make run ARGS=umd                                      # run the player for this machine on a folder or disc
make run-windows ARGS=umd/movie.iso                    # run the Windows player under Wine
make run-linux ARGS=umd/movie.iso                      # Linux: native, or in Docker on macOS (see the Makefile)
make apk                                               # Android: build/android/umdplayer-v<version>-android.apk
make run-android                                       # install the APK on the device adb sees and start it
make -C tools                                          # host tools in build/host/
./build/host/umdinfo umd/movie.iso                     # titles, chapters, streams of a disc
./build/host/menutest -d umd/movie.iso 60              # run a disc's menus with a simulated player
./tools/check_corpus.sh umd                            # check every disc in a folder
./tools/image_check.sh                                 # check the CSO and ZSO readers
./build/host/h264dectest video.264 -c ref.yuv          # check the H.264 decoder against a reference
./build/host/dvdinfo dvd/movie.iso -v                  # a DVD's titles, chapters and streams; checks every cell
./build/host/dvdnavtest dvd/movie.iso b1               # trace a DVD's menus, pressing button 1
./build/host/dvdplaytest dvd/movie.iso 30              # play a DVD title without a screen, with timing
./build/host/mpeg2dectest video.vob -c ref.yuv         # MPEG-2, AC-3 and DTS decoders against FFmpeg
./build/host/ac3dectest audio.ac3 -c ref.f32           #   (also dtsdectest; spudump for DVD subtitles)
```

GitHub Actions builds the host tools, the desktop players and the VPK on every push, and runs the checks that need no disc. A `v*` tag publishes a release with the VPK, the macOS, Linux and Windows packages and the Android APK, and sends the VPK to [VitaDB](https://vitadb.rinnegatamante.eu), using the `VITA_SECRET` repository secret. Without Actions, `tools/release.sh` builds the same five packages on a Mac and publishes the release with `gh`.

To release, change the version in `src/app/version.h`, then draw the Vita images again with `python3 -I tools/make_assets.py && python3 -I tools/make_manual.py`. The LiveArea background and the manual's cover show the version. The LiveArea's `content-rev` follows the version, so the Vita draws the new background instead of the one it cached. Commit, tag `v<version>` and push the tag. `tools/assets_check.py` fails the build, and `tools/release.sh`, when the images do not match the version.

## Computer and Android platforms

| Platform | Code | Video | Audio | Input |
|---|---|---|---|---|
| Windows | `src/platform/windows/` | software decoder, GDI | waveOut | keyboard, XInput gamepads, mouse and touch |
| Linux | `src/platform/linux/` | software decoder, X11 | ALSA | keyboard, evdev gamepads, mouse and touch |
| macOS | `src/platform/macos/` | software decoder, Core Animation | Audio Queue | keyboard, mouse |
| Android | `src/platform/android/` | software decoder, NativeActivity window | AAudio | touch, gamepads, keyboard, mouse |

Windows, Linux and Android share `src/platform/soft/` (decoded frames and the compositor that draws video, subtitles and UI into the window), and Linux, macOS and Android share `src/platform/posix/`. VideoToolbox cannot decode the field pictures that half of the discs use, so every desktop platform decodes H.264 with `src/core/h264dec.c`. See [the decoder notes](docs/h264-decoder.md).

For testing without a screen or a keyboard: `UMD_SNAPSHOT=frame.ppm` makes the Windows and Linux players save the picture they show 10 seconds in, and on Windows `UMD_TEST_KEYS="4000:space,12000:escape"` presses keys at those times (milliseconds).

## Documentation

- [Manual](docs/manual.md): installing, adding movies, all controls, with screenshots
- [UMD Player on computers](docs/desktop.md): Windows, Linux, Steam Deck and macOS
- [UMD Player on Android](docs/android.md)
- [Changelog](CHANGELOG.md)
- [DVD playback](docs/plan/dvd-playback.md): how DVD support was built and measured, and what it does not do yet
- [UMD Video format reference](docs/formats/umd-video.md) and [compressed images](docs/formats/compressed-iso.md)
- [UMD Video menus](docs/research/umd-menus.md): the RCO format, the script bytecode and the player interface
- [H.264 decoder](docs/h264-decoder.md): the software decoder the Mac app uses
- [Build plan](docs/plan.md)
- [Licensing](docs/licensing.md)

## Contributions

Specter has been very helpful playtesting the app.

## Licence

UMD Player is copyright (c) 2026 xesf and released under the [MIT License](LICENSE), with these exceptions:

- The ATRAC3plus decoder in `src/core/atrac3p/` is derived from FFmpeg and is under the [GNU LGPL 2.1 or later](src/core/atrac3p/COPYING.LGPLv2.1).
- The DTS core decoder in `src/core/dca/` is derived from FFmpeg and is under the same [GNU LGPL 2.1 or later](src/core/atrac3p/COPYING.LGPLv2.1).
- The GXM shaders in `src/platform/vita/vita_shaders.c` are from libvita2d (MIT, Sergi Granell).
- The 8x8 font in `src/core/font8x8.c` is public domain.

[NOTICE](NOTICE) has the full third-party notices. The VPK includes `LICENSE`, `NOTICE` and `COPYING.LGPLv2.1`. [docs/licensing.md](docs/licensing.md) explains the choices and the rules for contributors.

UMD Player is not affiliated with or endorsed by Sony Interactive Entertainment.
