# DVD playback: plan and decision gate

This plan describes playing DVD images (`VIDEO_TS` folders and DVD ISOs) directly in umdplayer, without conversion. It is the alternative to [dvd-to-umd.md](dvd-to-umd.md). The work was done on the `dvd-research` branch and is in version 1.0.0. The Phase 0 benchmark chose direct playback (see [Results](#results-2026-11-16)).

Status labels used in this document:

- **verified**: checked on hardware or in code.
- **guess**: not checked. Every guess has a phase that checks it.

## Why the decision depends on the Vita

The Vita's hardware decoder takes only H.264. The VitaSDK `videodec.h` defines one decoder type, `SCE_VIDEODEC_TYPE_HW_AVCDEC` (verified). DVD video is MPEG-2, so the Vita must decode it in software on the ARM cores. The player runs playback at 333 MHz and the menus at 444 MHz (`plat_set_power`, verified).

On macOS, Windows, and Linux, software MPEG-2 decoding is cheap and is not a risk.

| | Direct playback | `dvd2umd` |
|---|---|---|
| Vita decoding | Software, on up to 3 cores | Hardware, as for UMDs |
| File size | 4.7 to 8.5 GB | About 1.8 GB |
| Picture | Original | Encoded again |
| Steps for the user | Copy the ISO | Hours of encoding per film, three external programs |
| DVD menus | Possible, with a DVD navigation engine | Lost; a generated menu at most |
| Plays on a PSP or in Adrenaline | No | Yes |

## Shared with dvd2umd

These parts are needed by both options, so they can start before the decision:

- `src/core/udf.c`: read a UDF-only DVD ISO.
- `src/core/dvd_ifo.c`: titles, chapters, cells, audio and subtitle attributes, the subtitle palette.
- `src/core/dvd_spu.c`: decode DVD subtitle bitmaps.
- Reading VOB cells with the existing `src/core/mpeg_ps.c`.

## Phases

### Phase 0: measure software decoding on the Vita

`tools/dvdbench/` is a test app that times FFmpeg's MPEG-2 and AC-3 decoders on the Vita, with NEON, at 444 and 333 MHz, with 1 to 3 threads (slice and frame threading, worker threads pinned to cores). It is a measurement only: FFmpeg is linked into the test app, never into the player.

```
tools/dvdbench/build_ffmpeg.sh                        # FFmpeg 7.1, MPEG-2 and AC-3 only
cmake -S tools/dvdbench -B build/dvdbench/app && cmake --build build/dvdbench/app
tools/dvdbench/make_samples.sh "<corpus>/Blade (Europe) (En,Pt).iso" 7 build/dvdbench/samples
```

Copy `dvdbench.vpk` to the card and install it. Copy the `.vob` files, and any real DVD VOBs, to `ux0:data/dvdbench/`. Run the app. The results are on screen and in `ux0:data/dvdbench/results.txt`.

The two generated samples are 720x480 at 29.97 frames per second with AC-3 5.1 at 448 kbit/s. Both start 60 s into the film, because the dark opening titles are under 1 Mbit/s. The bit rates are for the first 30 s, the part the app reads:

- `film.vob`: progressive, 6.4 Mbit/s of video, a typical film DVD.
- `interlaced.vob`: field coded, with film grain added to reach 8.8 Mbit/s, close to the DVD maximum of 9.8 Mbit/s. This is the worst case.

Real DVDs are better samples than generated ones, so a real VOB of each kind should be added when we have one.

Decision rule. FFmpeg's decoder is the upper bound: our own C99 decoder will be slower. 29.97 fps is the minimum. The player also needs time for audio, demuxing, subtitles, and drawing.

- **Go**: FFmpeg reaches 60 fps or more on `interlaced.vob` at 444 MHz on 3 cores. That gives our own decoder about twice the time FFmpeg needs.
- **Go at 444 MHz only**: as above, but under 60 fps at 333 MHz. DVD playback then runs at 444 MHz and uses more battery.
- **Marginal**: 40 to 60 fps. Measure our own decoder's inner loops (IDCT, motion compensation) against FFmpeg's on the host before deciding.
- **Stop**: under 40 fps. `dvd2umd` stays the way to watch DVDs on the Vita, and direct playback is a desktop-only feature, if we want it at all.

Check: the results file is in this document, with a decision.

#### Results (2026-11-16)

Run on a Vita, with the worst-case sample at 8.8 Mbit/s of video, field coded (verified):

| CPU | 1 thread | Slice threads x2 | Slice threads x3 |
|---|---|---|---|
| 444 MHz | 48.2 fps (62% of the frame time) | 92.0 fps | 131.2 fps (23%) |
| 333 MHz | 36.7 fps (82%) | | 100.4 fps (30%) |

- No gap between two decoded frames was longer than one frame time (33.4 ms) in any run. The longest with 3 slice threads was 12 ms at 333 MHz.
- Frame threading gives nothing: FFmpeg's MPEG-2 decoder supports slice threads only, so those runs match the 1-thread speed.
- Pinning the worker threads to cores makes no difference (131.2 fps with and without).
- AC-3 5.1 at 448 kbit/s takes 6.3% of one core at 444 MHz and 8.4% at 333 MHz.
- The first run's `film.vob` read only the dark opening of the film (0.6 Mbit/s of video), so it measured nothing. `make_samples.sh` now skips the opening. A second run with the new `film.vob` (6.5 Mbit/s of video, progressive) gave 53.6 fps on 1 thread and 118.9 fps on 3 slice threads at 333 MHz. The worst case gave the same numbers as the first run, within 2%.

Decision: **Go**, at 333 MHz. FFmpeg reaches 100 fps on 3 cores at 333 MHz on the worst case, so our own decoder can be about 3 times slower than FFmpeg and still keep up. A single core is not enough at 333 MHz (36.7 fps, with no room for the rest of the player), so our decoder must split each picture across cores by slices from the start. DVD MPEG-2 has one slice per row of macroblocks, so this is a natural split. `dvd2umd` stays a later option for PSP users and for saving space.

### Phase 1: DVD reading (done for ISO 9660 images)

Write `udf.c` and `dvd_ifo.c`, and a host tool `dvdinfo` that prints titles, chapters, and tracks.

Status: `src/core/dvd_ifo.c` reads titles, chapters, cells (first angle only), audio and subtitle attributes, the stream IDs of each title, and the subtitle palette. `dvdinfo -v` checks every cell against its navigation packs: the first sector must be a navigation pack, and the time from the first VOBU's start to the last VOBU's end must match the cell time in the IFO within one frame. On *Mad Max* (PAL, 16 titles) all 46 cells match. On *Star Wars Episode IV* (PAL, 14 titles, a 5-angle main title) all 124 cells match (verified). Both discs have an ISO 9660 file system next to UDF, so `udf.c` is not written yet; it is needed only for UDF-only images.

Check: on 5 DVDs (NTSC film, NTSC video, PAL film, several audio languages, forced subtitles), `dvdinfo` gives the same titles, durations, chapters, and languages as `ffprobe` and a DVD player.

### Phase 2: MPEG-2 decoder (in progress)

Status: `src/core/mpeg2dec.c` decodes Main profile at Main level: frame and field pictures, frame, field, 16x8 and dual-prime motion, field DCT, both coefficient tables, both scans, and slice threading through a job callback (the core keeps no threads). `tools/mpeg2dectest` compares it with FFmpeg's decoder (verified):

| Stream | Frames | Lowest PSNR | Largest difference |
|---|---|---|---|
| `film.vob` (progressive, 6.4 Mbit/s) | 2697 | 66.6 dB | 2 |
| `interlaced.vob` (field DCT and field motion, 8.8 Mbit/s) | 2697 | 66.1 dB | 2 |
| *Mad Max*, 2 minutes of the main title | 2416 | 68.5 dB average | 2, except the last frame, which the clip cuts off |
| *Star Wars*, 2 minutes of the main title | 2285 | 69.5 dB average | the same |

The small differences come from the IDCT: the standard allows any IDCT within the IEEE 1180 limits, and FFmpeg uses a different one. Both films use frame pictures only, so field pictures and dual prime are not tested on real data yet. They need an interlaced DVD (a TV series or a concert).

On the Mac (one Intel core), the decoder runs at 466 fps on `interlaced.vob` with 1 thread, 815 fps with 2, and 1052 fps with 3. FFmpeg runs at 825 fps on 1 thread there, but it uses hand-written x86 SIMD code. On the Vita (`dvdbench`, 2026-11-16, 30 s of each stream, verified):

| Stream | Frame rate needed | FFmpeg, 3 threads, 333 MHz | Ours, 1 thread, 333 MHz | Ours, 3 threads, 333 MHz | Ours, 3 threads, 444 MHz |
|---|---|---|---|---|---|
| `interlaced.vob` (NTSC, 9.0 Mbit/s) | 29.97 | 98.1 fps | 16.4 fps | 50.3 fps (60% of the frame time) | 66.5 fps (45%) |
| *Mad Max* (PAL, 6.0 Mbit/s) | 25 | 89.8 fps | 18.9 fps | 52.7 fps (47%) | 69.5 fps (36%) |
| *Star Wars* (PAL, 6.4 Mbit/s) | 25 | 85.6 fps | 16.7 fps | 49.7 fps (50%) | 65.7 fps (38%) |

With 3 threads no frame was late at 444 MHz, and none at 333 MHz on the worst case. Our decoder is about half as fast as FFmpeg's, which uses NEON assembly for the IDCT and motion compensation. That is inside the 3x margin of the Phase 0 decision. DVD playback starts at 333 MHz (`PLAT_POWER_PLAYBACK`) and moves to 444 MHz for the rest of the disc when more than 2 frames come late or more than 4 are dropped in 10 s. `mpeg2dec.c` is built with `-O3` on the Vita. On the Vita at 333 MHz (log of 2026-11-17, *Star Wars*' menus and opening): 24.7 to 25 frames a second shown, decode 9 to 12 ms a frame on 3 cores. One 10 s period dropped 7 frames while decode stayed at 8.4 ms and the queues ran low (0.3 MB of video, 0.55 s of sound), which points at a slow read from the memory card, not the decoder; that period moved playback to 444 MHz. NEON versions of the IDCT and motion compensation are not needed on this evidence. A whole film at 333 MHz is still to be measured.

Write `src/core/mpeg2dec.c` in C99, with slice threading from the start (Phase 0 showed that one core at 333 MHz is not enough), and NEON intrinsics for the IDCT and motion compensation if the speed needs them (intrinsics are compiler built-ins, not a library). It covers MPEG-2 Main profile at Main level: frame and field pictures, field and frame prediction, dual prime, and the `repeat_first_field` and `top_field_first` flags.

Check: on the host, every frame matches FFmpeg within the IDCT tolerance of IEEE 1180 on 60 seconds of each Phase 1 DVD. On the Vita, the decoder reaches the speed the Phase 0 decision asked for.

### Phase 3: DVD audio (AC-3 done)

Status: `src/core/ac3dec.c` decodes AC-3: every channel mode, LFE, coupling, rematrixing, block switching, delta bit allocation, dynamic range control (off by default), and a Lo/Ro stereo downmix with the stream's mix levels. `tools/ac3dectest` compares it with FFmpeg (verified, 2026-11-16):

- The bitstream parse and the bit allocation match FFmpeg's exactly: the same bit position and the same allocated bits at every block that was checked.
- With dither off in both decoders, the output matches FFmpeg's within float precision: block medians of 80 to 99 dB on *Mad Max* (5.1, 448 kbit/s) and *Star Wars* (2.0, 192 kbit/s).
- With dither on, the total SNR is 43 to 45 dB, because the two decoders draw different random numbers for the zero-bit mantissas. The stereo downmix compares the same way (42 dB, equal levels).
- One block per stream differs a lot, and it is an FFmpeg bug: FFmpeg starts with `downmixed = 1`, so at the first block that mixes long and short transforms it "upmixes" delay samples that were never downmixed. Our output is correct there.

Speed: about 73 times real time on one Intel Mac core for 5.1 audio, about 2.5 times slower than FFmpeg. On the Vita, FFmpeg's AC-3 takes 9% of one core at 333 MHz, so ours should take about 20 to 25%. LPCM, MPEG-1 Layer II, and DTS are not written yet.


Write an AC-3 decoder (`src/core/ac3.c`), and LPCM and MPEG-1 Layer II decoders. DTS is out of scope for version 1: most DVDs with DTS also carry an AC-3 track (guess, check on the Phase 1 DVDs). Downmix 5.1 to stereo.

Check: every track on the Phase 1 DVDs matches FFmpeg within 1 LSB at 16 bits (`tools/pcmcmp.py`). The CPU time on the Vita is in this document.

### Phase 4: playback (in progress)

Status (2026-11-16): `src/app/dvdplay.c` plays a DVD title, separate from `player.c` so UMD playback does not change. The library lists DVD images (`VIDEO_TS` and no `UMD_VIDEO`) by their volume name and opens them with it, and so does a DVD image given on the command line.

- The reader thread reads the title's cells in order. Each cell's time stamps move onto the title's timeline: the cell's first navigation pack gives its start time, and the IFO gives its place in the title. Seeking, chapters, and the time bar use that timeline.
- Interleaved cells (angle blocks) follow the angle's units through the DSI packets of the navigation packs. Reading them straight through mixed the angles of *Star Wars*' opening.
- MPEG-2 decodes on a video thread with 3 slice threads. Frames go to the platform with `plat_frame_from_yuv`; on the Vita the GPU converts the YUV planes.
- AC-3 decodes in the reader into a 2 s PCM ring. The ring keeps one continuous timeline from the last seek; the clock is the sound played. When the sound ends before the last pictures, the clock goes on by the wall clock.
- Controls as for UMDs: × pause, ←/→ 10 s, ↑/↓ chapters, L/R other titles of a minute or more, □ screen mode, ○ back. △ steps through the audio tracks (AC-3 only so far) until there is an options panel. The position is saved for resume.

`tools/dvdplaytest` plays a title headlessly and reports, every second, the clock and the frames shown, dropped, and late. On the Mac, *Mad Max* and *Star Wars* play at 25 frames a second with nothing dropped and no sound underruns, through seeks, chapter jumps, track changes, pause, the angle cells, and the end of a title.

On the Vita (log of 2026-11-16, *Mad Max*, 444 MHz): 24.0 to 24.6 frames a second shown in the 10 s periods with no more than two chapter jumps or track switches, 0 late frames, decode 9 to 17 ms a frame on 3 cores against the 40 ms a frame lasts, 5 or 6 frames and about 1.9 s of sound queued. Periods with several seeks show 18.6 to 21.9 frames a second, because each seek restarts at the next I picture.

Added since: subtitles (`src/core/dvd_spu.c`, Phase 5), an options panel (audio, subtitles, screen, chapter), LPCM (`dvd_lpcm.c`, identical to FFmpeg), MPEG-1 Layer II (`mp2dec.c`, 62 dB from FFmpeg), DTS (a port of FFmpeg's core decoder in `src/core/dca/`, 137 dB from FFmpeg), the settings' audio, subtitle and screen defaults, and line-doubled fields for interlaced pictures on the Vita.

Since then: DVD menus (Phase 6), covers in the library (a frame from the longest title), UDF-only images (`src/core/udf.c`, UDF 1.02, used when an image has no ISO 9660 file system), playback at 333 MHz (Phase 2), and a camera angle row in the options panel for titles with several angles (2026-11-17). Changing the angle restarts reading at the angle's interleaved unit that holds the current time: the seek follows the angle's unit links from the cell's first unit, since a sector found by a search could belong to another angle (*Star Wars*' opening, both with and without the disc's menus, verified on the Mac). With "Skip clips", ✕ or START ends a title shorter than 15 minutes and a whole menu clip, as on a UMD.

Not tested yet: NTSC discs (both test discs are PAL, so 29.97 fps and 3:2 pulldown ran on the generated samples only; a frame with `repeat_first_field` lasts one and a half frames, so soft-pulldown film keeps its 23.976 fps timing), DTS inside a DVD (*Mad Max*'s IFO lists a DTS stream that no title uses, so DTS has been tested with stream files only), and field pictures and dual prime on real discs (both films are progressive).


Add a DVD source behind `src/core/umd_source.h`, so that the library, the title list, the chapters, and the options panel work as they do for UMDs.

- Timing: soft pulldown (`repeat_first_field`) shows film at 23.976 fps. PAL discs play at 25 fps.
- Interlaced pictures are deinterlaced on the GPU on the Vita, so the CPU cost is zero. On the desktop, `deint.c` or a shader does it.
- Aspect ratio comes from the IFO: 4:3 or 16:9, with 720 or 704 pixel widths.
- The library shows a DVD with no cover as a frame from its longest title.

Check: the Phase 1 DVDs play from start to end on the Vita and on macOS, with A/V sync within one frame and no dropped frames on the Vita.

### Phase 5: subtitles

Write `dvd_spu.c`, with the palette from the program chain. Draw subtitles the same way as UMD subtitles.

Check: subtitles appear at the same time and position as in a DVD player, within one frame.

### Phase 6: DVD menus (done, 2026-11-16)

Status: with "Start with: Disc", a DVD plays through its own menus.

- `src/core/dvd_nav.c` is the navigation machine: First Play, the VMG and VTS menus and titles, the 16 general and 24 system registers, all seven command groups with their conditional forms, links, jumps, calls and resume, the navigation timer and counter registers. 91 self-checks (`dvdnavtest -t`). `dvdnavtest <iso> <buttons>` traces a disc; on *Mad Max* and *Star Wars* it goes from First Play through the menus (including Star Wars' language menu) to the feature, the menu key, and resume.
- `src/core/dvd_pci.c` reads the buttons from the navigation packs (highlight information: rectangles, colour schemes, neighbours, auto action, commands). `dvd_spu.c` keeps a menu's 2-bit pixels and draws the highlighted button in its scheme's colours.
- `dvdplay.c` plays each program chain the machine picks: it reads until a cell with a still time or a command, holds stills, asks the machine what follows, and runs a button's command on ×. ○ calls the disc's menu from a film and resumes from a menu.
- Seeks now find their VOBU by a binary search on the navigation packs' start times, so they land on the target within a VOBU (before: up to several seconds off, from the sector proportion).

Since: angle blocks play the angle in SPRM3 (Star Wars picks its opening text's language that way); of several button groups, the one for a 16:9 screen is used (the group types are flags: 1 for 16:9, 2 letterbox, 4 pan and scan); with subtitles off, a forced subtitle stream (extension 9) still shows, in the audio's language (Star Wars' cantina scene, about 2876 s into the title).

User-operation prohibitions (2026-11-17): `dvd_nav` gives each PGC's prohibited operations, with the title table's time and chapter flags for titles, as `nav_play.uops`. The player refuses pause, ←/→, ↑/↓, chapter jumps, track, subtitle and angle changes, and skipping a menu clip when the disc prohibits them, and says "Not allowed by the disc". "Skip clips" lifts them, as it lifts a UMD's locked keys. ○ never traps: where the disc prohibits its menu or a resume, ○ leaves the disc. The VOBUs' own prohibitions (PCI `vobu_uop_ctl`) are read too: the reader queues each change with the VOBU's start time, and it applies when that picture shows. Neither test disc prohibits anything, in its PGCs or its VOBUs. With a prohibition forced in a test build, ✕ in *Mad Max*'s intro clip was refused with "Not allowed by the disc".

Random and shuffle PGCs (2026-11-17): the PGC's program playback mode (offset 0xA3) is followed. Random plays the given number of programs, each picked at random; shuffle plays each program once in a random order. The random numbers are seeded from the clock when the disc starts. No test disc has such a PGC.

Not done: parental management. The parental level (SPRM13) is 15, no limit, so a disc plays its default version, and `SetTmpPML` always succeeds. 4:3 output (letterbox and pan-and-scan menus and subtitles) is not done either: the Vita's screen is 16:9, so the 16:9 versions are always used.

Fixed (2026-11-17): on the Vita, the subtitle layer was 720x480 at most, so PAL menu pictures (720x576) were dropped and no highlight showed. A pause no longer carries over into a menu or back into the film.

Fixed (2026-11-17), Mad Max: the image lists a DTS track, but the rip removed the DTS sound. Choosing DTS in the disc's audio menu plays a DTS logo clip that has a picture and no sound, and the player waited for sound forever. Now, when the reader is full or at the end of the cell and no sound has arrived, the clock runs on the wall clock (log line "no sound in audio stream N here"). The silent audio setup menu froze the same way. Audio and subtitle changes in the options panel now set SPRM1/SPRM2, so the disc's commands see them and they are kept after a menu or the next program chain. Before this, a new part went back to the track the disc had stored.

Fixed (2026-11-17), Ruin Explorers (NTSC, the first NTSC disc tested): its sound is packed densely between pictures, so one 16-sector read could bring more sound than the ring had room for. The extra sound was dropped, the sound clock fell behind the pictures, and the video queue filled until playback froze (the second logo clip, at 19 s). The reader now waits for room while the sound plays. Its menus start with their music alone and a single still picture ended by a sequence end code. The MPEG-2 decoder now outputs the last picture at a sequence end code (before, only the next picture or the end of the cell did). The player starts the clock from the sound when the ring fills before any picture. A VOBU whose time stamps jump inside a cell continues the timeline from the VOBU before. Select, or holding ○, leaves a DVD as it leaves a UMD (○ alone could loop: the menu's resume plays a clip that calls the menu again). The decoder matches FFmpeg on the first clip (72 dB or better on every frame, after FFmpeg's 2 extra leading frames).

### Phase 6 (original plan text)

DVD menus run on a small virtual machine: program chain pre- and post-commands, cell commands, and button commands, with highlights from the NAV packs. This needs its own research plan, like [../research/umd-menus.md](../research/umd-menus.md). Until then, the title list plays every title, as it does for UMDs.

## Out of scope

- Encrypted DVDs. The player does not contain or load CSS decryption code. The user must give it a decrypted copy that they have the right to make.
- Multi-angle titles. The player takes the first angle.
- DTS audio in version 1.

## Risks

| Risk | Effect | Mitigation |
|---|---|---|
| The Vita cannot decode MPEG-2 fast enough | No DVD playback on the Vita | Phase 0 measures this before any other work |
| Our decoder is much slower than FFmpeg | Phase 0 passes but playback stutters | The 2x margin in the decision rule; NEON intrinsics; measure in Phase 2 before the app work |
| Software decoding drains the battery | Shorter play time than UMDs | Measure battery use in Phase 4. `dvd2umd` stays available. |
| A DVD needs its menus to reach the film | The film is hard to find | The title list plays every title. The longest title is the default. |
| FFmpeg's worker threads in the benchmark do not spread over the cores | Phase 0 understates multi-core speed | The benchmark pins workers to cores and also runs without pinning, so the two can be compared |
