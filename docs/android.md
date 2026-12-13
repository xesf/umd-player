# UMD Player on Android

UMD Player runs on Android phones, tablets and TV boxes with Android 8.0 or later. It plays the same `.iso`, `.cso` and `.zso` disc images as the Vita version, with the same library, settings and disc menus. Like the computer versions, it decodes the video in software, so every disc plays, field-coded ones included.

The APK holds versions for ARM 64-bit devices (almost every phone and tablet) and x86-64 devices (the Android emulator, some Chromebooks). 32-bit-only devices are not supported.

## Install

1. Download `umdplayer-v<version>-android.apk` from the [releases](https://github.com/xesf/umd-player/releases) on your device.
2. Open the file. Android asks you to let your browser or file manager install apps: allow it, then choose Install.
3. Open UMD Player. On the first start it opens the system's "All files access" page: turn on "Allow access to manage all files", then go back. On Android 8 to 10, it asks for the storage permission instead: choose Allow.
4. Copy your disc images to the `UMD` folder on the internal storage (`/sdcard/UMD`). UMD Player creates that folder.

The app is not on Google Play. It needs "All files access" because Android gives an app access only to media files (pictures, music, videos) unless the user grants it: disc images are not media files.

## Where to put the disc images

With "All files access" granted, the library shows the disc images in:

- `UMD` on the internal storage, which Android also calls `/sdcard/UMD` or `/storage/emulated/0/UMD`.
- `UMD` at the top of an SD card or a USB drive, when that folder exists. Create it with a file manager or from a computer.

The library also shows disc images in subfolders, up to three levels deep, as on computers.

Without "All files access", the app can read only its own folder, `Android/data/io.github.xesf.umdplayer/files/UMD` on the internal storage. Most file managers on Android 11 and later cannot open that folder, but a computer connected over USB can. The library shows both folders when it is empty.

To grant the access later, open Settings > Apps > Special app access > All files access > UMD Player. The names differ a little between brands. Then go back to UMD Player and tap the screen to look again.

## Controls

The touch screen works as on the Vita: tap and swipe in the library and in disc menus. With no movies, tap anywhere to look again.

- **Library:** tap the Settings label at the bottom right to open the settings, Info beside it for the disc's name and resume point, and Manual beside it for the manual (swipe or tap a half to turn the page; tap Close at the top, or Back, to close it). In the panel, tap a row to choose it, tap the right part of a row (its value) to change it, and tap outside the panel to close it. Tap Reload movies to list the folders again.
- **During a movie:** tap the screen to show the time bar and the Options button. Tap the pause icon on the bar to pause or play, and slide along the bar to jump to a place. Double-tap the left or right third of the screen to go 10 seconds back or forward, and double-tap the middle to pause or play. Tap Options for the audio, subtitles, screen and chapter list, and use the same taps as in the library settings.

| Vita | Android | Gamepad | Keyboard |
|---|---|---|---|
| D-pad | | D-pad or left stick | Arrow keys |
| ✕ | | A | Space or Enter |
| ○ | Back (button or gesture) | B | Backspace or Escape |
| □ | | X | A |
| △ | | Y | W |
| L, R | | L1, R1 | Q, E |
| Start | | Start | |
| Select | | Select (View on Xbox pads) | Tab |

Back works like ○: it goes back one step, and leaves a movie for the library. It does not close the app. To leave the app, use the Home button or gesture. A TV remote's D-pad and center button work as the D-pad and ✕. Start in the library opens the manual. A mouse works as the touch screen, and its wheel scrolls the library.

The app runs in landscape, full screen. The picture keeps the Vita's 16:9 shape, with black bars at the sides on longer screens. The screen stays on while a movie plays.

## Updates and app data

Install a newer APK over the old one to update. Settings, resume points and disc menu states are kept in the app's internal storage. Uninstalling the app deletes them.

Android refuses an update that is signed with a different key from the installed app. This happens if you switch between an APK from the releases and one you built yourself. Uninstall the old app first.

## Known limits

- Titles in Japanese and other scripts show only the characters in the app's own font. The other platforms draw the missing characters with the system's fonts; the Android NDK has no font drawing.
- Video is decoded on the CPU, as on computers. How fast that is on a given phone has not been measured yet; a slow device can drop frames.

## Build from source

Requirements: the Android SDK with a platform and build tools, and the NDK, in `ANDROID_HOME` (by default `~/Library/Android/sdk` on macOS, `~/Android/Sdk` on Linux). Android Studio installs them. Gradle and Java code are not needed: the app is a `NativeActivity`.

```
make apk            # build/android/umdplayer-v<version>-android.apk, for arm64-v8a and x86_64
make run-android    # build, install on the device adb sees, and start it
adb logcat -s umdplayer
```

`ANDROID_ABIS="arm64-v8a"` builds one version only. The APK is signed with the debug key in `~/.android/debug.keystore`, which is created if it does not exist. To sign with your own key, set `ANDROID_KEYSTORE`, `ANDROID_KEYSTORE_PASS` and, if needed, `ANDROID_KEY_ALIAS`.

The code is in `src/platform/android/`. It uses the software decoder and compositor in `src/platform/soft/` and the POSIX files, threads and data folder in `src/platform/posix/`. Audio goes through AAudio. The window's buffer is at most 816 lines high, and the system scales it to the screen.
