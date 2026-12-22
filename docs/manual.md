# UMD Player manual

UMD Player plays UMD Video discs on the PS Vita from disc images: the movies, TV episodes and concerts that Sony sold on UMD for the PSP. It plays them natively, without Adrenaline or the PSP firmware, and it can run a disc's own menus as a PSP does.

The screenshots show the app's own screens with placeholder discs. With your discs, the library shows each disc's background art and animated icon.

## Install

1. Copy `umdplayer-v<version>.vpk` to the memory card, for example with VitaShell's USB connection.
2. In VitaShell, open the file and install it.
3. In the HENkaku settings, turn on "Enable unsafe homebrew". Adrenaline needs this setting too, so it is probably on already.

UMD Player appears on the home screen with a UMD caddy icon. Its LiveArea has a Manual button with a short version of this guide (drawn by `tools/make_manual.py`).

## Add your movies

Copy disc images to either folder:

- `umd/`
- `pspemu/ISO/VIDEO/` (the folder Adrenaline users already have)

The folders can be on any of these partitions, and the library lists the discs of all of them together:

- `ux0:`, the memory card, or an SD2Vita mounted in its place
- `uma0:`, an SD2Vita mounted beside the memory card
- `imc0:`, the internal storage of the Vita Slim and the PS TV

For example, `ux0:umd/` or `uma0:pspemu/ISO/VIDEO/`. The settings, resume points and log stay on `ux0:`.

UMD Player reads `.iso`, `.cso` and `.zso` files, also in subfolders up to three levels deep, so you can sort movies by genre or country (`ux0:umd/Action/`). A file in two places shows once. To see each folder as one entry instead, set Folders to Grouped (see [Folders](#folders)).

You need a dump of a UMD Video disc. A PSP with custom firmware can dump a UMD over USB. Only UMD Video discs play; PSP game discs do not.

![The library with no movies: it lists the folders it reads](manual/empty.png)

With no movies, the library says where to copy them. Press ✕ to look again after copying.

## The library

![The library with three discs](manual/library.png)

Discs are sorted by name, without a leading "The", "A" or "An": "The Matrix" is under M. Names starting with a digit or a sign are listed first, under #.

The selected disc is the large icon on the left. On a PSP-authored disc, the background, the animated icon and the music come from the disc. The other discs are listed under and above it.

| Button | What it does |
|---|---|
| Up, Down | Choose a disc; hold to scroll, faster the longer you hold |
| Left stick | Scroll the list: the further you push it, the faster it goes |
| L, R | Jump to the previous or next letter. The letter shows over the icon, and the letters with discs show down the right edge; touch one there to jump to it. |
| ✕ | Play the disc (from where you left it, if you watched it before), or open the folder |
| ○ | In a folder: go back to the folder it is in |
| □ | Play from Beginning: forget where you stopped the disc, keeping its settings, and play it from the start. With disc menus, it starts as if inserted for the first time. |
| Select | Show or hide the disc's name and resume point |
| △ | Open the settings |
| Start (F1 on a computer) | Open this manual. Left and Right turn the pages; ○ closes it. |
| Touch | Drag up or down to move through the discs. Tap a disc above or below to select it, and the selected disc to play it. |
| PS button | Leave the app |

![The disc panel shown with Select](manual/library-info.png)

Select shows a panel with the disc's name. For a disc you have watched, it also shows where you stopped and how much of the movie that is.

## Settings

![The settings panel](manual/settings.png)

Press △ in the library. Use Up and Down to choose a row, Left and Right to change it, and ○ or △ to close. The settings are saved when the panel closes.

| Setting | Values | What it does |
|---|---|---|
| Start with | Disc, Movie | Disc (the default) plays the disc as a PSP would: logos, warnings, the disc's menus, then the movie. Movie plays the movie at once. |
| Screen | Fit, Zoom, Fill, Stretch | The picture size for discs you have not played yet. |
| Audio | 16 languages | The audio language for new discs. A disc without it plays its first track. |
| Subtitles | Off, System, 16 languages | The subtitle language for new discs. System uses the Vita's language. |
| Folders | All movies, Grouped | All movies (the default) lists every disc in one list, from the subfolders too. Grouped shows each subfolder as one entry. See [Folders](#folders). |
| Info sheets | Off, On | On writes an info sheet for each disc that has none. Off (the default) writes nothing. |
| Logs | On, Off | On (the default) writes what the player does to `log.txt` in the data folder (`ux0:data/umdplayer` on the Vita). Send this file with a bug report. |
| Skip clips | Off, On | On lets ✕ or START end any clip on a disc (a logo, a warning, an intro or a transition), even one the disc does not let you skip. On a DVD it ends a clip the same way, from the disc menus, and ends any title shorter than 15 minutes (a trailer, a logo, a warning). The menus and the movie work as usual. Use it to reach a menu faster when you test a disc. Off is the default. |
| Reload movies | ✕ | Lists the movie folders again, so discs you added or removed show up without closing the app. |

A disc you have watched keeps its own audio, subtitle and screen choices.

### Folders

With Folders set to Grouped, each subfolder that has discs in it shows in the library as one entry: a yellow folder icon with the icon of its first disc inside, the folder's name, and the number of discs in it. For example, put the episodes of each volume of a series in their own folder (`ux0:umd/Family Guy Volume One/`). Press ✕ to open a folder, and ○ to go back. The open folder's name shows under the app name. A folder can have its own subfolders, and these show as folders too. Folders with no discs in them are not listed.

### Info sheets

An info sheet is the UMD Archive Collective's submission form, filled in with what the disc image tells: the title, the type (Video, Music or Music Video), the catalog number when the disc has one, the audio and subtitle languages, the aspect ratio, the size, and the CRC32, MD5 and SHA-1 checksums. The rest of the form, such as the dumper, the region and the ring codes, stays empty for you to fill in.

With "Info sheets: On", UMD Player writes the sheets after it reads your movies, one disc at a time, and shows "Writing info sheets 1 of 5" above the hints. Each sheet is a text file in a `metadata` folder beside the disc images, named after the image: `ux0:umd/metadata/Stargate (1994).txt` for `ux0:umd/Stargate (1994).ISO`. A disc that already has a sheet is skipped, so a sheet you edited stays as you left it.

The checksums read the whole image, so each sheet takes a while. Writing stops while a movie plays and starts that disc over afterwards. Turning the setting off stops it at once.

## Watching a movie

| Button | What it does |
|---|---|
| ✕ or Start | Pause or play |
| Left, Right | Back or forward 10 seconds. Hold to rewind or fast-forward; the longer you hold, the faster it goes. |
| Up, Down | Next or previous chapter |
| L, R | Previous or next title on the disc (episodes, extras) |
| □ | Next screen mode |
| △ | Open the options panel |
| Select | Show the time bar |
| ○ | Back to the library |

The touch screen also works; see [Touch screen](#touch-screen).

![The time bar](manual/player-bar.png)

The time bar shows the disc's name, the position and the length. It appears when you change chapter, press Select, or tap the screen.

![The options panel](manual/player-options.png)

The options panel (△) changes the audio and subtitle tracks while the movie plays, the volume boost, the speed, the picture, and the chapter. It also shows the date, time and battery. Use Up and Down to choose a row and Left and Right to change it. On the chapter row, ✕ jumps to the chosen chapter. ○ or △ closes the panel.

The Picture row opens a list of its own with ✕ or Right: the screen mode, scanlines (thin dark lines across the picture, like an old TV; off by default, and kept for every disc), and Screen sync. ○ goes back to the panel. For a DVD, the panel has a Screen row instead.

Speed plays the movie at 0.5x, 0.75x, 1x, 1.25x or 1.5x. Voices keep their own pitch. The time bar shows the speed when it is not 1x. The disc's menus, intros, and interactive movies always play at 1x. The speed is not saved: when you leave the movie, it goes back to 1x.

Volume boost makes a quiet disc louder: +1, +2 and +3 are 3, 6 and 9 dB louder. A limiter keeps the loud moments under full scale, so quiet speech gets louder while explosions do not distort. It is kept for every disc, and works on DVDs too.

Screen sync chooses what paces the movie, and is kept for every disc:

- **Display** (the default): the pictures change on a steady beat of the screen's refreshes, and the sound plays up to 1% faster or slower to match. You do not hear the difference.
- **Audio**: the sound plays at its own speed and the pictures follow it. Where the screen's rate and the disc's differ, a picture stays on screen one refresh longer every few seconds.

### Screen modes

- **Fit**: the whole picture at its shape, with black bars where needed.
- **Zoom** (the default): finds black bars inside the picture and fills the screen with what is inside, cropping at most 10%.
- **Fill**: fills the screen and crops what does not fit.
- **Stretch**: fills the screen and ignores the shape.

## Touch screen

| Where | What to do |
|---|---|
| Library | Drag up or down to move through the discs. Tap a disc above or below to select it, and the selected disc to play it. Tap a letter on the right edge to jump to it. Tap Settings at the bottom right; on phones and tablets also Info (the disc's name and resume point, as Select), Manual, and Back inside a folder. |
| Settings and options panel | Tap a row to choose it, tap its value (the right part of the row) to change it, tap Picture to open its list, and tap outside the panel to close it. |
| During a movie | Tap to show or hide the time bar. While it shows, slide along it and lift your finger to jump there, or tap the pause icon to pause or play. |
| Double tap during a movie | On the left or right third of the screen: back or forward 10 seconds. In the middle: pause or play. |
| Disc menus | Tap an item to choose it. Swipe to move, as with the D-pad. |
| Manual | Swipe, or tap the left or right half, to turn the page. |

On phones and tablets, tap Manual in the library to open the manual, and Close at its top right to close it.

On phones and tablets the time bar also has an Options button that opens the options panel, and the rows of the panels are taller for a finger. Android's Back button or gesture works as ○.

## Disc menus

With "Start with: Disc", UMD Player runs the disc's own menus: the menu screens, their animations, and the choices of audio, subtitles, chapters and extras they offer. A disc without menus plays its short intro titles, such as logos and warnings, and then the movie.

| Button | In the disc's menus | During the movie |
|---|---|---|
| D-pad | Move between menu items | As in "Watching a movie" |
| ✕ | Choose the item | Pause or play |
| ○ | Back, as the disc defines it | Open the disc's menu |
| △ | On a list shown over the movie, the disc's menu (the PSP's menu button). Elsewhere in the menus, nothing. | Options panel |
| L, R | | Previous or next chapter |
| Select | Back to the library | Back to the library |
| Touch | Tap an item to choose it. Swipe to move, as with the D-pad. | As in "Watching a movie" |

Some discs move their highlight themselves and have no items to tap. On those, swipe to the item, then tap anywhere to choose it.

During the movie, ○ goes to the disc's main menu. Some discs answer the PSP's menu button with a list over the movie, such as Saw's scene list; UMD Player then presses it again, so ○ always ends at the main menu.

Holding ○ for 1.5 seconds also goes back to the library.

When you leave a disc, it saves its own place, as on a PSP. The next time, the disc continues from there. Some discs ask first. In the library, the Select panel says "Continue where you left off", and □ (Play from Beginning) forgets that place and starts the disc from the beginning.

## DVDs

DVD images play the same way, with the same buttons. With "Start with: Disc", the DVD's own menus run: the D-pad moves the highlight, ✕ chooses, ○ during the film opens the disc's menu, and ○ in a menu goes back to the film. In a menu clip with no items, ✕ skips the clip. Select, or holding ○ for 1.5 seconds, goes back to the library from anywhere on the disc.

On a DVD the options panel has an Angle row when the film was shot from several camera angles. Left and Right change the angle where the film is.

Some DVDs do not allow some buttons at some moments, for example skipping a warning or pausing during a logo. UMD Player then shows "Not allowed by the disc". "Skip clips: On" in the settings lifts these limits. Where a disc does not allow its menu, ○ goes back to the library.

## Interactive movies (UMD-PG)

UMD-PG discs are interactive movies. The story stops at choices, and what you choose decides what plays next. Summer Days is one. In the library, the Select panel marks these discs "Interactive movie (UMD-PG)". UMD Player always plays them through their own menus, whatever "Start with" says.

| Button | What it does |
|---|---|
| D-pad | Move between the choices in a choice window, or between the digits of a password |
| ✕ | Choose. During the story: pause or play. |
| ○ | During the story: show the password for this point of the story |
| Select | Back to the library. The disc continues from here next time. |

### Passwords

A game on several discs, such as Summer Days, carries your progress from one disc to the next with a 4-digit password. A password also takes you back to a point you reached before.

1. During the story, press ○. The game shows the password for the point you have reached, and the disc that it is for. Write both down.
2. To hide the password, pause the story with ✕, then press ✕ again to play.
3. Start the disc that the password is for. In its title menu, choose the option that loads a game. On discs 2 and 3 of Summer Days, the start option itself asks for the password.
4. Enter the password: Up and Down change a digit, Left and Right move to another digit. Then choose OK (決定) with ✕. Back (戻る) returns to the title menu.

The story continues from the point that the password stands for. You do not need a password to continue the same disc: leaving the disc keeps your place.

## What UMD Player remembers

- Where you stopped each disc, and its audio, subtitle and screen settings: `ux0:data/umdplayer/resume.txt`.
- Where you left each disc played through its menus, with the disc's own saved data: `ux0:data/umdplayer/discs.txt`.
- Your settings: `ux0:data/umdplayer/settings.txt`.

Deleting a file resets what it holds.

## Troubleshooting

| Problem | What to do |
|---|---|
| The library is empty | Check that the files are in `umd/` or `pspemu/ISO/VIDEO/` on `ux0:`, `uma0:` or `imc0:`, and end in `.iso`, `.cso` or `.zso`. The screen names the folders on the partitions that are mounted. Press ✕ to look again. |
| Movies in `pspemu`, on `uma0:` or on `imc0:` are missing | Turn on "Enable unsafe homebrew" in the HENkaku settings. |
| The LiveArea still shows an old version after an update | Delete the app and install the new VPK again. |
| A movie freezes or stutters | Send `ux0:data/umdplayer/log.txt` with the bug report. Its `stall:` lines show what stopped. |
| A disc's menus misbehave | Use "Start with: Movie" for that disc, and report the disc and what you did. |
