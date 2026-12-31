# Changelog

## v1.3.3 (2026-12-31)

- `dvd2umd`: a title of 10 minutes or more that is a single chapter on the DVD, as the episodes of some series are, gets a chapter every 5 minutes. For a disc that is already converted, run the same command again with its work folder: the video is not encoded again.

## v1.3.2 (2026-12-30)

- On screens that are not 16:9 (4:3 handhelds, tall phones), movies and DVDs use the whole screen on Android. Before, a 4:3 show on a 4:3 screen had black bars on all four sides. The menus and intros of 4:3 discs grow with their video. The library, settings, manual, time bar and options use the whole 4:3 screen too, and the library shows more movies at once.
- Zoom finds the black bars inside the picture on DVDs too.
- A track whose language the disc does not give shows as Unknown, and Hebrew is named on discs that use its old code.
- `dvd2umd`: the sound now goes up to 15 kHz, as on commercial discs. Before, everything above 4.5 kHz was missing, which sounded dull, as in a tunnel. This needs the new patch for the sound encoder: see the README. Convert older images again in a new work folder.
- `dvd2umd`: subtitles without a language on the DVD were called English. `--sub-langs` and `--audio-langs` name them.
- `dvd2umd`: films made with v1.3.1 or earlier slow down and freeze on a PSP after a few minutes, and can crash it. The video's timing is now written as the PSP expects. To repair an image, run the same command again if you still have its work folder; it only takes a minute. Otherwise convert the DVD again.
- `dvd2umd`: NTSC DVDs. Video, such as most concerts and TV, keeps its 29.97 pictures a second; film goes back to its original 23.976. Not yet tried on a real NTSC film disc: if one plays badly, please open an issue.
- `dvd2umd`: episodes that a DVD lists several times are stored once, long titles share the size budget, and discs with very large menus start on a PSP.

## v1.3.1 (2026-12-23)

- `dvd2umd`: converted DVDs now play on a PSP, with their menus (two full discs tested on a PSP-2000). Images made with v1.3.0 stop there with error 80108786 or 80108732, so convert those discs again. The menus now stay within the PSP's limits (100 titles, a 512 KB menu file), the menu script is compiled the way the PSP expects, no picture is over 64 KB, and the highlights are where the PSP shows the video.
- The player reads menu files whose tables are compressed, which `dvd2umd` makes for discs with large menus.

## v1.3.0 (2026-12-22)

- Speed, a new row in the options panel: a movie plays at 0.5x, 0.75x, 1x, 1.25x or 1.5x, on UMDs and DVDs, with voices and music at their own pitch. The time bar shows the speed when it is not 1x. Disc menus, intros and interactive discs always play at 1x, and the speed goes back to 1x when the movie is left. Not yet tested on a Vita: if a movie stutters there at 1.25x or 1.5x, please open an issue. Requested in issue #3.
- The options panel has a Picture row that opens a list with Screen, Scanlines and Screen sync, so the panel is shorter with the new Speed row.
- DVDs: on macOS and Windows the pictures ran 64 ms ahead of the sound. They now match.
- DVDs: a picture that comes up to 60 ms late is shown instead of dropped, as on UMDs.
- DVDs: a title with several camera angles could read its last part for ever instead of ending.
- `dvd2umd`, a command-line tool in the source (not in the downloads), converts an unencrypted PAL DVD into a UMD Video image, with its menus. It has not been tested on a Vita yet.

## v1.2.2 (2026-12-14)

- Windows: in a large or full-screen window the top of the picture could show the next picture over the old one, like tearing, and the movie could stutter. The picture is now copied to the window just after the desktop compositor has read it, so the copy has a whole refresh to finish. On screens over 90 Hz the frame loop waits until the refresh it aims for, so a frame that takes long no longer puts the next one late.
- Windows and Linux: a new picture is scaled on as many threads as the CPU has cores (up to 8), as on Android, so a full-screen picture takes about half the time.

## v1.2.1 (2026-12-13)

- Volume boost, a new row in the options panel during a movie, for discs mixed quietly: +1, +2 and +3 make the sound 3, 6 and 9 dB louder, and a limiter keeps loud moments under full scale, so speech gets louder without the loud scenes distorting. It is kept for every disc, and works on UMDs and DVDs. Requested in issue #3.
- On touch screens, the rows of a long panel are a little shorter, so the options panel stays between the clock and the time bar.

## v1.2.0 (2026-12-13)

- Screen sync, a new row in the options panel during a movie: with Display (the default) the screen's refreshes pace the movie, so its pictures change on a steady beat, and the sound is stretched by the small difference between the screen's rate and the disc's (0.35% on a 60.17 Hz handheld screen). Before, a picture stayed on screen one refresh longer every few seconds. With Audio, the sound paces the movie as before. Display works on every platform.
- macOS: the frame loop runs on the display's refreshes (CVDisplayLink) instead of a 1/60 s timer that drifted against them, so 24 frames a second no longer comes out at an uneven 50 to 66 ms. On a 120 Hz screen the app runs on every second refresh.
- Windows: the frame loop waits for the desktop compositor's refreshes (DwmFlush) instead of sleeping to 1/60 s, and gives Screen sync its refresh clock. Where the compositor does not wait (a minimized window), that frame sleeps as before.
- Linux and the Steam Deck: the frame loop waits for the screen's refreshes with the kernel's DRM vblank wait (`/dev/dri/card*`, no library) instead of sleeping to 1/60 s, and gives Screen sync its refresh clock. Without a card it can open, it keeps the timer.
- Vita: Screen sync reads the screen's refresh count and rate (59.94 Hz), so Display works there too; with the movie at the screen's rate, the sound stays at its own speed within the small correction.
- The library's hints show Select (Info: the disc's name and resume point). On Android, Info, Manual and Back are buttons to tap, like Settings, and so are the Resume and Play from Beginning rows of the Info panel.
- The manual has a Touch screen page, and explains Screen sync. On Android, a tap on Manual in the library opens it, and a tap on Close at its top closes it.

## v1.1.1 (2026-12-13)

- Android: the picture changes on the screen's refresh beats, so 24 and 30 frames a second look even instead of uneven. The video decodes on its own thread, a new picture is scaled on as many threads as the phone has cores (up to 8), and pictures are decoded straight into the window's RGBA order, so the frame loop no longer misses a refresh when a picture takes long.
- Android: touch controls work in the settings and during a movie. A tap on Settings opens the library's settings; in them (and in a movie's options panel) a tap chooses a row, a tap on the value changes it, and a tap outside closes the panel. During a movie there is an Options button, a tap on the pause icon pauses, and a double tap goes 10 seconds back or forward, or pauses in the middle. The settings rows are taller on Android, to fit a finger.

## v1.1.0 (2026-12-12)

- Android: UMD Player runs on Android 8.0 and later (ARM 64-bit and x86-64), from an APK. It plays the same disc images as the other versions, with touch, gamepad, keyboard and mouse controls, and reads the `UMD` folder on the internal storage and on SD cards and USB drives. See [UMD Player on Android](docs/android.md). `make apk` builds it with the Android SDK and NDK, without Gradle.
- With no movies, a tap anywhere on the library's screen looks again, as ✕ does.
- Vita: the LiveArea shows the app's version again. Its background had said v0.9.9 since that release, and the Vita kept showing its cached LiveArea because `content-rev` stayed the same. `content-rev` now follows the version, and the build fails when the images are not drawn again after a version change.

## v1.0.1 (2026-12-09)

- The library also lists the discs in `umd/` and `pspemu/ISO/VIDEO/` on `uma0:` (an SD2Vita beside the memory card) and `imc0:` (the internal storage of the Vita Slim and the PS TV), together with those on `ux0:`. With no movies, the library names only the folders on partitions that are mounted.

## v1.0.0 (2026-12-01)

- DVD-Video: the player now plays decrypted DVD images (`.iso`, with ISO 9660 or UDF) on the Vita and on computers. MPEG-2 video is decoded by the app on up to three of the Vita's cores at the playback clock, with AC-3, DTS, LPCM and MPEG audio, subtitles (forced ones too), chapters and angles. With Start with: Disc, a DVD plays through its own menus, with its buttons, stills and the operations the disc allows. Skip clips works on DVDs as on UMDs. A picture from the film is the DVD's cover in the library. The app does not decrypt DVDs.
- New setting, Folders: Grouped shows each subfolder of the movie folders as one entry: a folder icon with its first disc's icon inside, the folder's name, and the number of discs in it. ✕ opens a folder and ○ goes back. Folders inside folders work the same way. All movies, the default, keeps every disc in one list, as before. Requested in issue #2.
- New setting, Reload movies: lists the movie folders again, so discs you add or remove show up without closing the app.
- The library's settings panel is smaller: 12-pixel text, small icons and shorter rows, so its nine rows fit with room to spare.
- `tools/release.sh` builds the Vita, macOS, Windows and Linux packages on a Mac and publishes a release without GitHub Actions.

## v0.9.15 (2026-11-12)

- Fixed The Community Project's movie showing small for a moment before going full screen when you start it from the menu, at any chapter. The movie's first picture now waits until the menus have cleared the screen.

## v0.9.14 (2026-11-08)

- Fixed The Book of Cool playing only the warning and returning to the menu when you choose a video.
- Fixed a black screen that took no keys on The Community Project and The Detonator when you go back to the main menu after playing the movie.
- Fixed The Community Project's movie showing small for a moment before going full screen.
- Fixed The Doors' main menu not showing Scene Index selected (large) when you go back to it from the scene menu.
- Fixed Tales of Vesperia's scene list turning its pages by itself, with the page animation repeating endlessly, after you press left or right a few times.
- Fixed Talladega Nights' Previews menu drawing two of its three titles at twice their size.
- Fixed Temptation going back to the start of the disc when you choose any option other than Start. A menu clip played one chapter at a time now stops and holds its picture at the next chapter, as on a PSP. Jackass Vol. 2 and 3, Beavis and Butt-Head and Viva La Bam now keep a still menu picture instead of looping or moving to another menu page, and Gato Fedorento's pages keep their own background.

## v0.9.13 (2026-11-05)

- Shortened the black screen when Kill Bill Vol. 1 returns to its main menu from the scene list. The disc's cover page now waits only for the main menu video's first picture, about 0.15 s, and the scene list stays on screen until then instead of a black screen. This applies to other discs that cover a menu video in the same way.
- The log now records how long the first picture and the first chapter event take after each play.

## v0.9.12 (2026-11-05)

- New setting, Skip clips: with it on, ✕ or START ends any clip on a disc (a logo, a warning, an intro or a transition), even one the disc does not let you skip. The menus and the movie work as usual. It is for testing discs and is off by default.
- Fixed Sky High taking no keys on the scene list.
- Fixed Sahara's subtitle setting showing "ON" at half the size of "OFF" and of the other menu items.
- Shortened the black screen when Kill Bill Vol. 1 returns to its main menu from the scene list, from about a second to 0.3 s. A menu video that starts under a cover page with no buttons now shows its first chapter after 0.3 s, not after the 1 s a disc drive seek takes.
- Fixed Scary Movie taking no keys on the main menu after you play a scene, go back to the scene list and then to the main menu. v0.9.11 caused this.

## v0.9.11 (2026-11-03)

- Fixed Scary Movie taking no keys on the main menu after you pick a scene, press Menu, and back out of the scene list.
- Fixed Spriggan's scene list: a small square drawn over the preview all the time, and a preview that went away after you picked a second scene.
- Fixed Spriggan's main menu selecting Scenes, the item above, when you go back from the character profiles. A page that a menu closes and opens again now keeps the item that was selected when it closed.
- Fixed Riding the Bullet's main menu showing only one item after you go back from the language menu, and the language options being drawn twice on top of each other.
- A seek to another place on the disc now holds the first chapter event for 1.2 s, not 1 s, so a menu that ignores events for 1 s after a play no longer misses it.

## v0.9.10 (2026-11-02)

- Fixed Scary Movie taking no keys after you back out of the scene list to the main menu.
- Fixed Riding the Bullet's scene list, where the Main Menu option could not be selected, and its main menu showing no items after you return from the language menu.
- Fixed Speed leaving the set-up page's "Main Menu" and the main menu's Previews on screen, and showing two items selected at once, after you move between its menus.
- Fixed Kill Bill Vol. 1 (eng): the arrows did nothing on the scene list.
- Fixed Starsky & Hutch sometimes leaving a star large on the main menu, beside the one selected, after you return from a submenu.
- Fixed Spriggan's menus: main menu and character profile items that stayed hidden until you moved onto them, main menu items left on screen under the subtitle and audio menus, and a Capítulos (scene) page that showed only the preview window.
- Fixed the warning screens before the film on about 100 discs (Iron Man, Hancock, The Princess Bride and others): pressing ✕ could leave the film unstarted. This and the Scary Movie, Riding the Bullet, Speed and Kill Bill problems came from the v0.9.8 change for Night Watch, which is undone: Night Watch again selects Play when you go back to its main menu.

## v0.9.9 (2026-11-01)

- Fixed Sakura Wars' blinking cursor sometimes staying on an item you had left, or on an item of a submenu that had closed. It happened when a key press came at the moment the blink started again.

## v0.9.8 (2026-11-01)

- Fixed Night Watch's main menu selecting Play when you go back from Subtitles, Languages or Special Features. The item you came from stays selected, as on a PSP.
- Releases: a failed upload to VitaDB no longer marks the release as failed. A new "vitadb" workflow, run by hand from the Actions tab, sends a published release's VPK to VitaDB without building again.

## v0.9.7 (2026-11-01)

- Releases: the upload to VitaDB tries again, up to five times a minute apart, when VitaDB cannot reach GitHub. v0.9.5 and v0.9.6 reached GitHub but not VitaDB this way.

## v0.9.6 (2026-11-01)

- Fixed Enter the Dragon's menu items not flipping round as the selection moves, and not swinging in as the menu opens.

## v0.9.5 (2026-10-31)

- Fixed In Just One Play's menus playing their opening animation again before taking a choice.
- Fixed Kill Bill Vol. 1's scene selection not showing the first scene's number until you moved.
- Fixed Enter the Dragon's Play Movie showing a black screen with sound and taking no keys the first time; Underworld Evolution started its film the same way.

## v0.9.4 (2026-10-30)

- Playback: the time bar and the options panel no longer make pictures late. While the bar was up, the whole screen layer was drawn again and copied to the GPU (2 MB) for each picture, because the bar's position changed with every picture. Now only the parts that changed are drawn, and only their rows are copied: a tick of the clock copies 82 rows of 544.
- Playback: a new "Scanlines" row in the options panel (△) draws thin dark lines across the picture, like an old TV. It is off by default and kept for every disc.
- Library: new "Logs" setting (on by default). Off stops writing `log.txt`.
- Library: a disc image with no movie in it (In Just One Play, which has no `UMD_VIDEO/PLAYLIST.UMD`) shows "No movie in this image" instead of doing nothing when you press ✕. A disc that fails to open shows "Cannot play this disc image" for a few seconds.
- Fixed High Tension's scene titles: some drew far too big, stretched to fill their box. All now draw at one size, under the SCENE INDEX heading.
- Fixed High Tension's main menu item staying large after you return from a submenu and move to another item.
- Fixed Arsène Lupin's chapter title staying on the main menu after ○ from the chapter list.
- Fixed House on Haunted Hill's subtitle menu lighting 日本語 as well as the item you are on.
- Fixed Last Exile's audio and subtitle menus: the arrows skipped chapters and 10 s in the video behind them instead of moving the selection.

## v0.9.3 (2026-10-28)

- Fixed the time bar and the options panel: v0.9.2 drew them on their own thread, which broke them, so they are drawn on the playback thread again. The late pictures while the bar is on screen come back until a faster way is found.

## v0.9.2 (2026-10-27)

- Playback: the time bar and the options panel are drawn on their own thread. Drawing them took about 50 ms on the Vita, so one or two pictures ran late each second the bar was on screen.
- Playback: a picture up to 60 ms late is shown, in order, instead of being dropped with the one behind it. A stall of one or two pictures no longer costs a picture.
- Playback: full CPU speed, switched on by a late picture, ends after 30 s of clean playback and the player returns to the lower speed. It waits twice as long each time it is needed again, up to 10 minutes. Before, one late picture at the start kept the high speed for the whole film.
- Vita: a film coded in fields (Lara Croft Tomb Raider) shows one picture for each pair of fields, a steady 29.97 a second. It tried to show all 59.94 and managed about 44, dropping 17 a second unevenly.
- Playback: the picture area is checked every 5 seconds, not every half second. It reads the picture back from video memory.
- Log: an `fps:` line every 2 seconds gives the picture rate against the film's, the average, 95th percentile and worst time between pictures, the pictures skipped and shown late, where the time goes, and the slowest decode, present, save, border and display calls. `tools/fpslog.py` summarises a log.

## v0.9.1 (2026-10-27)

- Fixed Full Metal Panic! The Second Raid's menu labels drawing stretched beyond reading.
- Fixed House on Haunted Hill's menu taking no keys after ○ during its warning: ○ now ends a clip that holds the keys locked, as the +10 s skip does.

## v0.9.0 (2026-10-26)

- Library: L and R jump to the previous or next letter, and an alphabet strip on the right edge jumps to a letter by touch. Discs sort without case, leading punctuation or a leading "The", "A" or "An".

## v0.8.8 (2026-10-26)

- Fixed Deuce Bigalow's and Dirty's rotating menus turning back instead of on at their second step, up or down, and Deuce Bigalow's sub menu list opening upside down.
- Fixed Eight Below's middle dog stopping short of the bottom of the screen.
- Fixed Dragon Wars' French audio option drawing larger than English, and its Subtitles title running outside its box.

## v0.8.7 (2026-10-25)

- Disc menus play their sound effects: 265 of the 709 test discs have them (Kill Bill Vol. 2 plays one as the selection moves and one on a press).
- Fixed Kill Bill Vol. 2's set-up page showing a white background: the last pictures of a title now play to its end.
- Fixed Eight Below's "Sneak Peeks" drawing under its chevrons instead of between them.
- Fixed Enter the Dragon's scene number showing as a column down the screen.
- Fixed Escaflowne showing a set-up choice during its transition and leaving the chosen one unhighlighted after it.
- Fixed Escaflowne's scene frame highlight showing as a small square.
- Library: □ reads "Play from Beginning" and starts the disc from its beginning.

## v0.8.6 (2026-10-25)

- Fixed First Blood's crosshair not moving to the chosen subtitle when its subtitle menu opens.
- Fixed Superbad (eng, fra, spa) drawing its subtitle options too big; they now match its audio page.
- Fixed Brave Story leaving the selection icon of the last menu on screen for a moment when changing menus. The BFG and Unlocking DaVinci's Code open their menus sooner for the same reason.

## v0.8.5 (2026-10-24)

- Fixed Appleseed's subtitle options opening low and jumping to the centre when you moved.
- Fixed Starship Troopers' scene list stalling as it scrolls: a scene's preview now seeks in the open video instead of reopening it.

## v0.8.4 (2026-10-24)

- Fixed Feel the Noise, To Die For and Memoirs of a Geisha: their menu drums now turn cleanly both ways, and open in the right order.
- Fixed The Animatrix's main menu showing all four page backgrounds in turn before taking input.
- Fixed First Descent's scene selection not showing the chosen scene's title until you moved.
- Fixed First Blood's crosshair not returning to the chosen item after the scene and subtitle menus.
- Fixed Kill Bill Vol. 2's scene selection showing the preview video in the margins.
- Fixed Underworld Evolution's missing black band behind the menu labels.
- Fixed Starship Troopers' subtitle menu losing its selection box.
- Fixed A Force of One pulsing both the item you left and Play after closing a submenu.
- Fixed Superbad's subtitle labels drawing at a different size from its audio page.
- Library: disc images whose names start with a dot ("...As If") are listed; macOS's "._" files are still hidden.
- macOS, Linux and Windows write the log to log.txt in the data folder (~/.umdplayer on macOS).

## v0.8.3 (2026-10-23)

- Fixed Underworld Evolution's menu ornaments: their right and lower halves are now drawn, mirrored, so each label sits in a whole emblem.
- Fixed Starship Troopers showing black boxes on its scene and language menus; the chosen scene shows by its grey name, and stays grey while browsing.
- Fixed Starship Troopers (eng) hiding the chosen scene's name.
- Disc menus: widgets run their own start-up animations as their page opens (Toy Story, Batman, The Crow and others use them).
- Playback: the video clock follows the audio smoothly, so frames come at an even pace and the frame rate no longer wavers.

## v0.8.2 (2026-10-23)

- Fixed The Boondock Saints' scene list scrolling up the middle of the screen, and its preview always playing scene 1.
- Fixed La Blue Girl Returns' menu ignoring ✕ most of the time.
- Fixed The Da Vinci Code's black box around the cryptex.
- Fixed Superbad's menu labels drawing too big, and its submenu entries drawing at different sizes.
- Fixed The Texas Chainsaw Massacre's set-up labels drawing too small. Labels made at half or a third of their size (Hero, Deftones) now scale up to fit.
- Disc menus: The Boondock Saints' and Cowboy Bebop's half-size menus fill the screen.
- Playback: the player decodes further ahead and stays at full CPU speed once video runs late, so action scenes drop fewer frames (Spider-Man).
- Library: the □ action reads "Reset Resume".

## v0.8.1 (2026-10-20)

- Fixed Species' and Terminator's menus showing nothing (their whole menu sat under an invisible widget).
- Fixed Superbad's menu taking no input.
- Fixed Fawlty Towers freezing when choosing Episode Selection.
- Fixed Vacancy's and Underworld Evolution's menus ignoring the D-pad, and Vacancy's menus ending after its logo.
- Fixed Team America's subtitle switch doing nothing.
- Fixed The Da Vinci Code's cryptex menu always showing the same word.
- Disc menus have perspective: The Boondock Saints' and Foo Fighters' menus no longer draw at a quarter size, and Feel the Noise's no longer overlaps itself.
- Library: interlaced PNG backgrounds load (Terminator).
- Library: holding Up or Down (arrow keys or D-pad) scrolls the list, faster the longer it is held.

## v0.8.0 (2026-10-20)

- Vita: the GPU draws the disc menus and the library, at 60 frames a second where the CPU managed 4 (The Transporter's turning dial).
- Vita: seeks, menu video loops and animated icons no longer pause for 56 ms; the video decoder is flushed instead of re-created.
- Vita: writing the log no longer costs a frame per line.
- Library: the left stick scrolls the list, faster the further it is pushed.
- Library: scrolling quickly stays smooth; a disc's background, icon video and sound start once the selection rests.
- Library: □ forgets a disc's resume point instead of playing it from the start; ✕ then plays it from the start.
- Disc menus: a looping menu video that changes its audio or subtitles restarts in place instead of reopening.

## v0.7.3 (2026-10-20)

- Library: a disc without an icon or title image shows its title beside the icon, as the Select panel does (Monster Hunter Portable Rookie's Guide).

## v0.7.2 (2026-10-20)

- Fixed The Goonies' spoken languages drawing twice the size of its subtitles.
- Fixed The Goonies' menu transitions: the blur that slides between menus covers the whole screen. Batman Begins' menu gradient now spans the screen too.
- Fixed menus taking no input after skipping ahead in a menu video's opening (The Island): a skip now reports the chapters and marks it passed.
- Library: a disc without an icon shows the app's backdrop instead of a grey box (Monster Hunter Portable Rookie's Guide).

## v0.7.1 (2026-10-20)

- Fixed Battlestar Galactica freezing on its main menu.
- Fixed Pirates of the Caribbean never reaching its menu.
- Fixed Face Off's menus not loading (its only menus are Japanese-coded, JP).
- Fixed Austin Powers in Goldmember's menu script stopping on its pictogram animation.
- Fixed menu scripts stopping on try/catch (X-Men, X-Men 2, Corpse Bride, Ice Age 2, Phone Booth).
- Fixed menu scripts stopping on Math.acos (Alone in the Dark, Assault on Precinct 13); the script engine has the rest of Math too.

## v0.7.0 (2026-10-19)

- Library: a new "Info sheets" setting writes a UMD Archive Collective info sheet for each disc (title, type, catalog number, languages, aspect ratio, size, CRC32, MD5, SHA-1) to `metadata/` beside the images.
- Fixed Viva La Bam's and Wildboyz's menus ignoring input for 18 s after a choice, and freezing after returning from the movie.
- Fixed The Goonies' scene preview staying covered after moving to another scene.
- Fixed Stargate's menu transition: the white bands span the screen and open to the top and bottom bars.
- Fixed Batman's carousel items tilting or turning upside down as the carousel turns.

## v0.6.16 (2026-10-19)

- Fixed the Vita build, which failed for v0.6.15 (no v0.6.15 packages were published).

## v0.6.15 (2026-10-19)

- Fixed black screens and wrong menus from v0.6.13's chapter timing (Star Wars: The Clone Wars, Monty Python's Flying Circus); chapter events now wait only while a menu animation locks input.
- Fixed The Matrix's scene background shrinking to a box over the preview (since v0.6.13).
- Fixed Batman's menu choices disappearing as its carousel turns.
- Fixed Breakout's scene preview not changing scene or name.
- Fixed menus taking no input after Play All (Wildboyz, Viva La Bam, Beavis & Butt-Head).
- Disc menus: □ is the PSP's menu key, so "press □ for the main menu" works (Little Britain series 1).
- Disc menus: the script engine supports `instanceof` and `in`.
- Library: shows each disc's title image (PIC0) beside the selected disc (Bobbito's Basics to Boogie, Jamie Foxx).

## v0.6.14 (2026-10-18)

- Fixed Night Warriors stopping on a black screen with music instead of its menu (since v0.6.13).

## v0.6.13 (2026-10-18)

- Fixed the missing menu on Little Britain Series 2.
- Fixed stretched segment numbers in Jackass Volume 1's menu.
- Disc menus: a held direction repeats, as on a PSP (Robots' flying cursor).
- Fixed the missing language names in Robots' language menu.
- Fixed Night Warriors' main menu showing no choices the first time it opens.
- Austin Powers: the selected item pulses again on return from a submenu, and the scene and bonus previews are no longer covered.
- The Goonies: the selected scene shows in the scene frame.
- The Goonies: the subtitle list is no longer drawn four times too big.

## v0.6.12 (2026-10-18)

- Library: finds disc images in subfolders, up to three levels deep (movies sorted by genre or country).

## v0.6.11 (2026-10-18)

- Library: discs appear and can be browsed while the rest are still being read.
- Library: the reading progress shows at the bottom right.

## v0.6.10 (2026-10-18)

- Library: shows every disc (it stopped at 64).
- Library: a loading screen shows how many discs have been read.

## v0.6.9 (2026-10-18)

- Fixed a black screen on Jackass Volume 2 and 3 and Little Britain Series 2.
- Jackass: the menus take input, and the discs are no longer taken for interactive (UMD-PG) movies.
- Interactive (UMD-PG) discs are recognised more reliably (2ch-kanojo, Momichupa).
- Computers: the mouse wheel scrolls through the disc list.
- Library: long titles wrap onto two lines, and resume lines stay inside the info panel.
- Library: the version is next to "by xesf"; only the Manual and Settings hints remain at the bottom right.

## v0.6.8 (2026-10-17)

- Fixed a black screen on discs whose titles play several clips in a row (My Chemical Romance: Life on the Murder Scene).
- Fixed a possible crash when a menu button loads another menu file (Zyklus).
- Disc menus: a menu opens with its first item selected (Tenjho Tenge, Shorts Play, Ah My Goddess, Freddy vs. Jason).

## v0.6.7 (2026-10-17)

- Disc mode: ○ in a resumed movie goes straight to the main menu; Play there resumes the movie.
- Disc mode: ○ during a scene picked from Valiant's menu returns to the menu in one press.
- Fixed menu videos playing behind warning cards (2012, 21, Christmas With the Kranks, The Legend of Zorro).
- Fixed a black screen on Play after returning from the movie (2012).
- Fixed 3D menu wheels flipping their items while turning (The Legend of Zorro, Christmas With the Kranks).

## v0.6.6 (2026-10-17)

- Manual built into the app: F1 on a computer, Start in the library on the Vita, with a page of keys on computers.
- macOS: Control-F11 switches full screen.
- Disc mode: a disc left in its movie resumes the movie; left anywhere else it starts from the beginning.
- Audio: a missing audio track falls back to the title's first track instead of silence (16 Blocks).
- Fixed menus that never started: 2012 and 21 (object literal), SAMURAI 7 (toString).
- Fixed menu dials and wheels: Transporter's dial turns; Zorro's and Kranks' wheels no longer flip.
- Fixed menu drawing: 12 Monkeys' black fade, Tenjho Tenge's band and its dark label letters.
- Fixed Freddy vs. Jason's menu looping its logo; Metallica's menu answers sooner.
- Fixed △ reopening Valiant's scene selection during a scene instead of opening the options panel.

## v0.6.5 (2026-10-17)

- Discs that stalled before their menu play on: Akira, Toy Story and others whose clips end with a picture after the sound. The clock stopped with the sound, so the last picture never showed; after the sound the system timer now runs it on.
- Alien's menus work. Its script has source line markers (instructions 0x46 and 0x47) that stopped the script interpreter, and its main menu fades in through an animation that another animation starts, which was not supported. Every script instruction the test discs use is now implemented, The Dark Knight's `delete` included.
- Toy Story's menu is in place: it positions pictures by their top-left corners, and only left and right edges were understood.
- Disc mode resumes only the movie. A disc continues only if it was left during its main video (a title of 10 minutes or more, or a part of one); left in a menu, a logo, a warning or a trailer, it starts from the beginning. Interactive discs (UMD-PG) keep resuming any clip.
- Disc mode: ○ (Escape) during the movie goes to the disc's main menu in one press, also on discs that first show a list over the movie, such as Saw's scene list. The "△ Disc menu" hint is gone.
- Disc mode: L and R (Q and E) go to the previous or next chapter during the movie.
- Opening a movie or a disc shows black until its first picture, instead of the film-strip backdrop.
- Incomplete images: a title whose stream is missing ends at once instead of hanging, and the library marks an image that ends before its files do ("Incomplete image: some videos are missing"), as on a Metallica download that stopped early.
- Desktop: UMD_TEST_BUTTONS="3000:cross,9000:circle" presses buttons at those times, for testing without a keyboard.

## v0.6.4 (2026-10-16)

- "Start with: Disc" is the default: a disc plays as on a PSP, with its logos, warnings and menus. A saved "Movie" setting is kept.
- Desktop: hints name the keys (Space, Esc, W, A) instead of the Vita's buttons while you use the keyboard, and show the buttons once you use a gamepad. The Steam Deck shows its buttons.
- Library: "△ Settings" (or "W Settings") next to the version shows how to open the settings.

## v0.6.3 (2026-10-16)

- Titles in Japanese, with accents, or in other scripts show their real characters instead of "?". The 8x8 font still draws ASCII; other characters come from the system's fonts: the Vita's built-in fonts, Core Text on macOS, GDI on Windows, and the X server's Unicode fonts on Linux. Without a font for a character, accented letters show their base letter.
- Audio and subtitle names for about 80 languages. Spider-Man 2's Bulgarian and Slovenian subtitles showed only their codes (bg, sl).
- Disc menus: △ acts as the PSP's menu button only on a list shown over the movie, and does nothing elsewhere. On Spider-Man 2's warning cards it went back to the main menu instead of letting the movie start.

## v0.6.2 (2026-10-16)

- Disc menus: Doom's menus appear. The app now passes the discs' event marks to their menu scripts (movieplayer.onMark), and Doom waits for one after a blank opening clip before it shows its warnings and main menu. Event marks no longer count as chapters, so movies such as Cabin Fever, Doom and 2 Fast 2 Furious lose a duplicate last chapter.
- Disc menus: Play in 2 Fast 2 Furious's menu starts the movie again. After the movie had been left once, the app kept the one-second blank clip that follows it as the place to continue, so Play replayed the blank and returned to the menu.
- Disc menus: a list shown over the movie, such as Saw's scene list, shows "△ Disc menu" in the corner. On such lists ○ only hides the list, and △, the PSP's menu button, leads back to the main menu.
- Vita: Cabin Fever and Doom show a clean picture. Their movies mix frame pictures and field pairs, and the Vita split every picture into two fields, which showed two squashed pictures over each other.
- Library: a disc with only an animated icon (ICON1.PMF), such as Dream Models, shows a frame of it in the list instead of an empty icon until it is selected.
- Desktop: Enter works like Space (✕).

## v0.6.1 (2026-10-16)

- macOS: releases include umdplayer-v0.6.1-macos.zip, an app for Apple silicon and Intel Macs (macOS 11 or later). `make app` builds it.
- Fixed a crash when quitting during a movie (Escape on Windows): the player freed its demuxer, then used it. The other platforms wrote to freed memory without crashing.
- Windows and Linux: drawing the picture is about three times faster. Video scaling interpolates each source row once and keeps the scaled picture between presents of the same frame, and transparent rows of the UI are skipped, so the time bar no longer slows the movie.
- Desktop: Escape no longer quits. It works like ○ (Backspace): it goes back one step, and leaves a movie for the library. Closing the window quits.
- Desktop: started without a folder, the library shows the app's own folder when it holds disc images, then a UMD folder next to the app, then UMD in the home folder. Dropping the app into a movie folder is enough.
- Desktop: a folder or disc after --window or --fullscreen is no longer taken for an option's value.
- Makefile: make run, make run-windows (Wine) and make run-linux (native, or Docker on macOS).

## v0.6.0 (2026-10-16)

- New platforms: Windows and Linux, the Steam Deck and Steam Machine included, alongside the Vita and macOS. Releases attach umdplayer-v0.6.0-windows-x86_64.zip and umdplayer-v0.6.0-linux-x86_64.tar.gz; docs/desktop.md explains installing, and adding the app to Steam on the Deck.
- Desktop controls: keyboard, gamepads (XInput on Windows; evdev on Linux, which carries the Deck's controls under Steam), and the mouse or touch screen as the Vita's touch screen. Full screen under SteamOS, F11 elsewhere. The library defaults to the UMD folder in the home folder.
- Every desktop platform plays every disc with video, field-coded ones included (Saw, Rhyme and Reason, Prison Break, The Dark Knight, Valiant, Up in Smoke). They decode H.264 with the app's own decoder (src/core/h264dec.c, see docs/h264-decoder.md), which matches FFmpeg bit for bit on the test discs. VideoToolbox is no longer used on macOS.
- macOS: the mouse works as the touch screen, and the library defaults to ~/UMD.
- CI builds the macOS, Windows and Linux players.

## v0.5.2 (2026-10-15)

- The library takes the touch screen: drag up or down to move through the discs, tap a disc above or below to select it, and tap the selected disc to play it.
- Speed: Play Movie, after the movie was watched once, plays the movie again instead of looping the menu background. play's second argument marks a menu's own video, as on a PSP: stopping it no longer replaces the resume point, getPlayerStatus reports menuMode, and a title that the menu replaces keeps its place.
- Disc menus: Triangle, while a disc menu has focus, is the PSP's menu button. Saw's scene list over the movie now leads on to the main menu.
- Releases are also published to VitaDB.
- Tested with Casino Royale.

## v0.5.1 (2026-10-15)

- Disc menus take the touch screen: tap an item to choose it (a tap near a button counts, so The Bourne Supremacy's scene thumbnails work), swipe to move as with the D-pad, and on menus that move their own highlight, tap anywhere to choose.
- One Cross plays a chosen scene: the press no longer also pauses the movie it starts.
- Speed: shows its warnings and menu (play(0, 0) no longer starts title 1), and the movie no longer stays black after Play Movie (playStatus is 0 stopped, 1 playing, 2 paused, as on a PSP).
- Saw: after choosing a scene, the movie takes Cross, Triangle and Circle again (a page without buttons no longer holds them), and Circle goes back from a Great Titles description (Circle on a page with no Back handler sends the disc's menu event).
- Summer Days: every story title plays. A folder whose listing spans several sectors was searched from the wrong place after its first sector, so clips 35 to 46 could not be opened.
- Menu images stretch to their widget only when both have the same shape, or the image is a tiny colour fill; otherwise they keep their own size, as on a PSP. The menus of The Bourne Supremacy and 2Fast2Furious no longer overlap or look squashed.
- Tested with Speed, The Dark Knight, 2Fast2Furious and Valiant.

## v0.5.0 (2026-10-15)

- Interactive movies (UMD-PG), such as Summer Days: the library detects them and always plays them through their own menus. Choice windows open between clips, the D-pad and Cross choose, and Circle during the story shows the password that carries the game to the next disc.
- Discs played through their menus continue where you left them, UMD-PG games included. Leaving a disc runs its controller.onExit, which saves the disc's own state; the next time, controller.onContinuePlay picks up from it, as on a PSP. The state is kept in ux0:data/umdplayer/discs.txt. In the library, the disc shows "Continue where you left off", and Square starts it from the beginning.
- A title that uses part of a clip stops at its own end. Harry Potter's 1 s "Blank" title no longer plays 20 s of black, and its scene previews stop at the end of their scene.
- The subtitle language chosen in a disc's menu now plays (the menus number subtitle tracks from 0, the player from 0x80).
- Harry Potter: menu items open their pages, scene previews show through the scenes page, and the movie continues from where it was left.
- Up in Smoke: the song list works.
- In disc mode, logos, warnings and menu videos stay in Fit, so the picture no longer switches screen mode.
- The options panel is titled SETTINGS, as in the library.
- Disc menu scripts:
  - integer arithmetic as on the PSP, string methods and top-level script calls
  - movieplayer.getPos, getSize and resume (which returns 0 when it continues)
  - getPlayerStatus has playSpeed, and still names the title that just ended
  - getUserData returns an empty array to fill; play(-1) holds the picture under a choice
  - chapter marks (mark_name, mark_data) and more than 64 titles
  - pages drawn in their RCO order; events from an animation get its widget as "this"; an instant animation step cancels a running fade on the same widget
  - resource.soundtable sound effects are accepted and not played
  - Japanese start menus (JA100000) when the disc has no English ones
- Manual: interactive movies and their passwords, in docs/manual.md and two new pages of the Vita manual (10 pages).

## v0.4.0 (2026-10-15)

- Adds the LICENSE (MIT), NOTICE and COPYING.LGPLv2.1 files, and ships them in the VPK.
- Settings: "Start with: Disc" plays a disc through its own menus, as a PSP does: logos, warnings, menu screens with their animations, and the audio, subtitle, chapter and extras choices they offer. Discs without menus play their intro titles first.
- Disc menus: Circle during the movie opens the disc's menu; Select (or holding Circle) goes back to the library.
- Disc menus run on a new script interpreter (VSMX), RCO reader and JPEG decoder; all five test discs run from start-up through their menus to the movie.
- Disc menus redraw only what changes, and a looping menu video restarts in place.
- The time bar shows the disc's name; the options panel no longer lists the playlist entry.
- A disc without PIC1 art keeps the app name and version clear of the backdrop's film strip, and shows its file name without the extension.
- Adds a user manual with screenshots (docs/manual.md), and an 8-page version in the VPK for the LiveArea's Manual button.
- The README has screenshots, a feature list and install steps.
- Names the package after the version (umdplayer-v0.3.0.vpk); the Vita app version also comes from version.h.

## v0.3.0 (2026-10-15)

- Library: Triangle opens a settings panel with the default screen mode, audio language and subtitle language for new discs.
- Subtitles default to the Vita's system language, audio to English, and the screen to Zoom.
- Library: Select shows or hides the title and resume panel.
- Library: Square plays a disc from the start whether or not the panel shows.
- Library: the selected icon has no outline now that it sits on the PIC1 placeholder.
- Library: "by xesf" sits under the app name.
- Start pauses and plays during a movie, and no longer quits from the library.
- A pause no longer logs a false stall.

## v0.2.0 (2026-10-15)

- Plays CSO and ZSO compressed disc images as well as ISO.
- Lists movies in `ux0:pspemu/ISO/VIDEO/` as well as `ux0:umd/`. The app is now unsafe homebrew, which it needs to read `ux0:pspemu`.
- Shows where to copy movies when the library is empty; × looks again.
- Shows the disc title, resume point and progress in the library; × resumes and □ plays from the start.
- Puts the selected icon where the PSP draws it, so it covers the placeholder in PIC1 backgrounds.
- Rounds and outlines the selected icon; the title panel is as tall as the icon.
- Shows "UMD Player by xesf" at the top left of the library.
- Shows the film-strip backdrop when the library is empty and while a movie loads.
- Hold ← or → to rewind or fast-forward at up to 240x; a tap still jumps 10 s.
- Tap the touch screen for the time bar; drag along it to seek.
- Shows chapter start times in the options panel and previews them on the time bar.
- Runs the CPU at 333 MHz during playback to save battery, and goes back to 444 MHz if audio runs short.
- Fixes video freezing after a seek or a resume.
- Restarts reading if playback shows no new frame for 3 s.
- Logs what each library folder held and why playback stalled.
- Adds CI builds of the host tools and the VPK, and releases for `v*` tags.

## v0.1.0 (2026-10-14)

- First version: plays UMD Video ISOs on the Vita with hardware H.264, ATRAC3plus audio, subtitles, screen modes, an options panel, per-disc resume, a PSP-style library, and a bubble icon and LiveArea.
