# dvd2umd: build plan

This plan describes `dvd2umd`, a command-line tool that converts a DVD into a UMD Video ISO. The tool runs on macOS, Linux, and Windows. It uses external programs for the encoding work (x264, an ATRAC3plus encoder, and FFmpeg for the video filters). Our own C code reads the DVD, decodes its audio and subtitles, muxes the streams, and writes every UMD file.

## Why convert when the Vita plays DVDs

Since version 1.0.0, umdplayer plays DVD images directly (see [dvd-playback.md](dvd-playback.md)). `dvd2umd` is still the better way to carry a film on a Vita, for three reasons:

- **Battery.** A UMD uses the Vita's hardware H.264 decoder. A DVD uses our MPEG-2 decoder on 3 cores at 333 MHz, and moves to 444 MHz when frames come late (verified, `dvdplay.c`). The difference in battery use is measured in Phase 5.
- **Space.** About 1.8 GB on the memory card instead of 4.7 to 8.5 GB.
- **Adrenaline and the PSP.** The result also plays in the PSP emulator and on a PSP.

The design target is therefore the Vita first: the ISO must look and sound as good as possible in umdplayer on the Vita, and still play in Adrenaline and on a PSP. Where the two disagree, this plan says so. See [The Vita experience](#the-vita-experience).

Status labels used in this document:

- **verified**: checked on the test discs or in code.
- **guess**: not checked. Every guess has a phase that checks it.

## Goal and scope

You give the tool an unencrypted DVD, as a `VIDEO_TS` folder or an ISO. It writes a UMD Video ISO that plays in umdplayer, in Adrenaline on the Vita, and on a PSP with custom firmware.

In scope for version 1:

- One or more DVD titles. Each becomes a title in `PLAYLIST.UMD`, with its chapters.
- Up to 5 audio tracks for each title, with their languages.
- Subtitle tracks, converted from DVD bitmaps to PNG units.
- The DVD's own menus, converted to UMD menus: the same pictures, buttons, and flow, with the menu videos as UMD titles (Phase 8).
- `PARAM.SFO`, `UMD_DATA.BIN`, `ICON0.PNG`, and `PIC1.PNG`, made from the DVD title and a cover image.
- A size budget: the tool picks the video bit rate so that the ISO fits a UMD (1.8 GB) by default. A larger budget is allowed for an ISO that is only played from a memory card (see [Bit rate and size](#bit-rate-and-size)).
- Tuned for the Vita screen and controls: progressive pictures only, a keyframe at every chapter, clean black borders, loudness matched to commercial UMDs, and a unique disc ID. See [The Vita experience](#the-vita-experience).

Out of scope for version 1:

- Encrypted DVDs. The tool does not contain or load CSS decryption code. You must give it a decrypted copy that you have the right to make.
- Multi-angle titles. The tool takes the first angle.
- A graphical interface. The desktop app can call the tool later.

## What changes between a DVD and a UMD

A DVD and a UMD hold the same kind of content in different formats. The table shows the conversion for each part. The UMD facts come from [../formats/umd-video.md](../formats/umd-video.md).

| Part | DVD | UMD | Who converts it |
|---|---|---|---|
| Container | MPEG-2 program stream in `VTS_xx_y.VOB` | MPEG-2 program stream in `STREAM/NNNNN.MPS`, with UMD packet headers | Our muxer |
| Video | MPEG-2, 720x480 at 29.97 Hz or 720x576 at 25 Hz | H.264 Main profile, level 3.0, 720x480, NTSC timing | FFmpeg and x264 |
| Audio | AC-3, DTS, LPCM, or MPEG audio, up to 5.1 channels | ATRAC3plus, 48 kHz stereo, 96 or 129 kbit/s | FFmpeg (decode, downmix), then an ATRAC3plus encoder |
| Subtitles | 2-bit run-length bitmaps with a 16-colour palette from the IFO | PNG images (4-bit palette with transparency), position, and duration | Our code |
| Titles and chapters | `VIDEO_TS.IFO` and `VTS_xx_0.IFO`: title table, program chains, cells | `PLAYLIST.UMD` titles and chapter marks | Our code |
| Stream list and seek points | IFO attributes, VOBU addresses | `CLIPINF/NNNNN.CLP` stream table and seek table | Our muxer |
| Disc image | UDF, often with an ISO 9660 bridge | ISO 9660 with 2048-byte sectors | Our ISO writer |

Facts that shape the design:

- A European UMD uses the same video format as an American UMD. *Spider-Man (Europe)* is 720x480 at 59.94 fields per second, with a 40:33 sample aspect ratio (verified with `umddemux` and `ffprobe`). A PAL DVD must be converted to 480 lines and NTSC timing.
- `ICON0.PNG` is 144x80 and `PIC1.PNG` is 480x272 (verified on the first 17 test discs). All 23 discs now in `umd/` have both, and each has at least one `RESOURCE/*.RCO`.
- `ICON1.PMF` and `SND0.AT3` (the animated XMB icon and its sound) are missing on 4 of the 23 discs, so they are optional. `PSP_GAME/SYSDIR/UPDATE/` (a firmware updater) is on 12 of the 23 discs. `dvd2umd` writes none of these (verified with `umdinfo -f`).
- Commercial menus play video titles as their backgrounds. *Blade* has `Black`, `White`, `Warning`, `Logo`, `Mainmenu`, `SceneSelection`, and `Setup` clips before `Main Movie` (verified with `umdinfo`).
- A feature film fits easily. *Spider-Man (Europe)* is 2:01:12 with 3 audio tracks and 15 subtitle tracks in 1.76 GB, which is about 1.9 Mbit/s in total (verified).
- FFmpeg has no ATRAC3plus encoder (verified: `ffmpeg -encoders`). atracdenc is an LGPL-2.1 encoder that lists ATRAC3plus as a target. Its README says that it accepts only 44.1 kHz input. All UMD audio is 48 kHz (verified). Whether atracdenc can write 48 kHz frames is a guess, checked in Phase 2.
- x264 codes interlaced video as MBAFF only. The test discs use frame pictures or PAFF field pictures, never MBAFF (verified, see [../h264-decoder.md](../h264-decoder.md)). Whether the PSP decodes MBAFF is a guess. Version 1 makes interlaced sources progressive. On the Vita this is also the better picture: umdplayer shows a field-coded picture as its first field with each line doubled, so only 240 of the 480 lines reach the screen (verified, `src/platform/vita/vita_video.c`). Progressive frames keep all 480 lines.

## External programs

The tool runs each external program as a child process and talks to it through files and pipes. It does not link any media library. The player keeps its rule of no external libraries; only `dvd2umd` needs these programs.

| Program | Use | Licence | How the tool finds it |
|---|---|---|---|
| `ffmpeg`, `ffprobe` | Decode MPEG-2 video and filter it (inverse telecine, deinterlace, scale); change the speed of PAL audio (`atempo`) | LGPL or GPL, depending on the build | `PATH`, or `--ffmpeg <path>` |
| `x264` | Encode H.264 with the options the UMD format needs (`--pulldown`, `--pic-struct`, `--aud`) | GPL-2.0 | `PATH`, or `--x264 <path>`. Fallback: FFmpeg's `libx264` |
| `atracdenc` | Encode ATRAC3plus | LGPL-2.1 | `PATH`, or `--atracdenc <path>` |

We do not ship these programs inside the umdplayer release. The tool checks each version at start-up and prints the commands that it runs, so a user can repeat any step by hand. Running a GPL program as a separate process does not change the licence of our code. Add a row to [../licensing.md](../licensing.md) for this decision.

DVD audio is decoded with our own decoders (`ac3dec.c`, `dca/`, `dvd_lpcm.c`, `mp2dec.c`), which DVD playback already uses and which match FFmpeg (verified, see [dvd-playback.md](dvd-playback.md)). So the downmix and the levels are the same as when the DVD plays in umdplayer, and FFmpeg is not needed for audio except the PAL speed change.

The x264 command-line program is the first choice because `--pulldown 32` exists only in the command-line program, not in `libx264` (guess, check in Phase 3). FFmpeg sends raw frames to x264 through a pipe in YUV4MPEG format.

## Tool shape

`dvd2umd` is a C99 program, like the rest of the repo. It reuses `src/core/` for the parts that already exist and that are already tested on the discs. DVD playback (version 1.0.0) wrote most of the DVD side, so the new code is mainly the writers.

```
src/core/
  iso9660.c udf.c        read a DVD ISO (ISO 9660 or UDF-only)     (exists)
  mpeg_ps.c              read VOB packs                            (exists)
  dvd_ifo.c dvd_nav.c    titles, chapters, cells, angle units      (exists)
  dvd_spu.c              decode DVD subtitle bitmaps               (exists)
  ac3dec.c dca/ dvd_lpcm.c mp2dec.c   decode DVD audio, downmix    (exists)
  cropdetect.c           find black borders                       (exists)
  umd_mux.c              write .MPS packs and collect seek points  (new)
  umd_write.c            write PLAYLIST.UMD, .CLP, PARAM.SFO, UMD_DATA.BIN  (new)
  iso_write.c            write the ISO 9660 image                  (new)
  rco_write.c            write the menu file                       (new)
tools/dvd2umd/
  main.c                 command line, budget, the image
  menus.c                the DVD's structure: clips, UMD titles, menu pages, script
  convert.c              one clip: extract, encode, subtitles, mux
  dvdvm.js jsc.c         the DVD runtime for the menu script, and its compiler
  pngw.c                 subtitle and button PNGs (png.c reads them back)
  proc_posix.c           run a child process (posix_spawn)
  proc_win32.c           run a child process (CreateProcessW, UTF-16 paths)
```

The parsers in `umdv.c` and `sfo.c` read what `umd_write.c` writes. `png.c` (decoder and `inflate_raw`) reads what `pngw.c` writes. `disc_image.c` reads `.cso` and `.zso` files, so an optional `--cso` output can be checked the same way. Every writer has a test that writes a file, reads it back with the existing parser, and compares the fields.

### Work folder and steps

The tool writes every step's output to a work folder, so a failed or stopped run continues from the last finished step. Video encoding takes the most time, so this matters.

```
dvd2umd <dvd.iso> -o <umd.iso> [options]

  --size MB       size budget for the image (default 1800, a UMD)
  --kbps N        the film's video bit rate instead of the budget's
  --title "Name"  TITLE in PARAM.SFO
  --work <dir>    work folder (default: next to the output)
  --seconds N     only the first N seconds of each title cell, for tests
  --list          print the titles and tracks, then stop
```

1. **Scan.** Read the IFO files. Print the titles, chapters, audio tracks, subtitle tracks, and the video standard. With `--list`, stop here.
2. **Extract.** Read the cells of each chosen title in program-chain order, following the first angle's units through interleaved cells as `dvdplay.c` does. Write the MPEG-2 video, each audio track, and each subtitle track to the work folder.
3. **Analyse.** Find the source type: NTSC film with soft pulldown, NTSC film with hard telecine, NTSC interlaced video, or PAL. Find letterbox and pillarbox bars with `src/core/cropdetect.c`, for the size estimate and for clean borders (see [The Vita experience](#the-vita-experience)).
4. **Encode audio.** Our decoders decode and downmix each track to 48 kHz stereo WAV, at the loudness target. The ATRAC3plus encoder writes frames.
5. **Encode video.** FFmpeg filters the video and x264 encodes it at the bit rate left in the budget after audio and subtitles, with a forced IDR picture at every chapter start.
6. **Convert subtitles.** Decode each DVD subtitle unit and write a PNG unit.
7. **Mux.** Interleave video, audio, and subtitles into `.MPS` packs. Build the seek table.
8. **Write.** Write `PLAYLIST.UMD`, the `.CLP` files, `PARAM.SFO`, `UMD_DATA.BIN`, the covers, and then the ISO.
9. **Check.** Run the `umdinfo -v` seek check and the demux checks on the result.

## The Vita experience

These choices come from how umdplayer plays a UMD on the Vita. Each one also works on a PSP, unless the row says otherwise.

| What | Choice | Why |
|---|---|---|
| Picture structure | Progressive frames only. Never PAFF or MBAFF, also not in a later version. | The Vita shows a field pair as one field, line-doubled: 240 lines (verified, `vita_video.c`). |
| Size and references | 720x480, at most 5 reference frames (2 are used) | umdplayer creates the hardware decoder for 720x480 with 5 reference frames (verified, `vita_video.c`). |
| Chapters | An IDR picture at the first frame of every chapter (x264 `--qpfile`), and a seek entry for it | ↑/↓ and the options panel's chapter row jump to a chapter's time. With a keyframe there, the jump is exact and shows the first picture at once. |
| Seeking | An IDR at least every 1.0 s (inside the 1.0 to 2.5 s of the discs) | ←/→ skip 10 s and restart at a seek entry; shorter GOPs make the skip land closer and start faster. Costs about 2 to 3% of the bit rate (guess, measure in Phase 3). |
| Black borders | Bars written as exact black (Y = 16), and the picture edge moved to a multiple of 16 lines where that crops or adds at most 2 lines | The Zoom screen mode finds the picture with `cropdetect.c`; noisy bars from the DVD make it guess wrong. An edge on a macroblock boundary also costs fewer bits and does not ring into the bar. |
| Picture quality | x264 `--preset veryslow`, `--tune film` (or `animation`, chosen in Analyse), two passes | The Vita scales the 720x480 picture up to about 960x544, so coding artefacts show more than on a PSP. Encoding time is not the constraint. |
| Audio downmix | Lo/Ro stereo with the stream's centre and surround mix levels, as DVD playback does | The Vita plays to speakers or headphones, never to a Pro Logic decoder. Dolby Pro Logic II's phase-shifted surrounds sound wrong on headphones. |
| Loudness | The AC-3 dialogue normalisation applied, then a gain to the average loudness of the commercial UMDs (measured in Phase 0) | DVD tracks downmixed from 5.1 are quieter than commercial UMDs, and the Vita speaker is weak. The player's volume boost stays a last resort. |
| Dynamic range | Optional `--drc light` (AC-3 dynamic range control, `ac3dec_set_drc`) | Quiet dialogue and loud effects are hard to balance on a handheld. Off by default, because it changes the mix. |
| Library | `ICON0.PNG` and `PIC1.PNG` from `--cover`, or by default from a frame of the main title (the same frame `dvdplay_cover` picks), and `--title` for the name | The library draws the selected disc's icon at 288x160 and `PIC1` at 960x544, 2x their PSP sizes. Phase 1 tests whether Adrenaline and a PSP accept a 288x160 `ICON0`; if they do, the tool writes that size. |
| Disc ID | A unique ID in `UMD_DATA.BIN` (`PARAM.SFO` has no ID field: only `PARENTAL_LEVEL` and `TITLE`), made from a hash of the DVD's IFO files | Adrenaline and the PSP probably keep the resume position by disc ID (guess, checked in Phase 5), so two converted films with one ID would share it. umdplayer keys resume by file name (verified, `library.c`). |
| Without a menu | The main title plays when the ISO opens, and L/R, ↑/↓ and the options panel (audio, subtitles, chapter) give the rest | umdplayer falls back to its own player when a disc has no `RESOURCE` menu (guess, check in Phase 1). Phase 8's menu is for Adrenaline and the PSP more than for umdplayer. |

## Video conversion

The UMD video settings copy what the test discs use:

| Setting | Value | Status |
|---|---|---|
| Profile, level | Main, 3.0 | verified on the discs |
| Size | 720x480, sample aspect ratio 40:33 (16:9) or 10:11 (4:3) | verified |
| Entropy coding | CABAC | verified |
| Reference frames | 2 (umdplayer's Vita decoder allows 5) | verified |
| B-frames | 1, no B-pyramid | verified on film discs |
| Weighted prediction, direct mode | None (`--weightp 0 --no-weightb`), spatial direct (`--direct spatial`). x264's defaults (implicit weighted B, temporal direct with `--preset slow`) are not on any disc, and `h264dectest` rejects them | verified 2026-12-16 |
| Picture timing on film discs | Plain 23.976 frames: `pic_struct` 0 on every picture, 48000/1001 fields a second (from ffprobe, which reduces the numbers), PTS step 3753.75 rounded (90000, 93754, 97508, 101261). No pulldown flags; only 29.97 discs carry `pic_struct` 3 to 6 | verified on *Sixth Sense*, *Sky High*, *Speed* |
| GOP | One IDR every 1.0 to 2.5 s, each with SPS and PPS. `dvd2umd`: at most 1.0 s, and one at every chapter start | verified on the discs |
| Access unit delimiter | On every access unit | verified |
| SEI `pic_struct` | On every access unit | verified |
| VUI timing | `num_units_in_tick = 4004`, `time_scale = 240000` (see the note below) | verified |
| Peak bit rate (VBV) | Not measured | guess, measure in Phase 0 |

Note on timing: x264 writes 1001 and 48000 for film. A PSP needs 5005 and 240000, the same rate, so `dvd2umd` changes them in the SPS (see [What the PSP refuses](../formats/umd-video.md#what-the-psp-refuses)).

Each source type gets its own filter chain:

| Source | FFmpeg filters | x264 options | Result |
|---|---|---|---|
| NTSC film, soft pulldown (most film DVDs) | none; FFmpeg outputs the 23.976 fps frames | `--fps 24000/1001 --pic-struct` | Same as the film discs |
| NTSC film, hard telecine | `fieldmatch,decimate` | `--fps 24000/1001 --pic-struct` | Same as the film discs |
| NTSC video | `bwdif=mode=send_frame` when it is interlaced | `--fps 30000/1001 --pic-struct`, SPS timing 4004 and 240000 | 29.97 fps progressive |
| PAL film (25 fps) | `scale=720:480`; every picture kept, x264 times them at 23.976 | `--fps 24000/1001 --pic-struct` | 23.976 fps, 4.1% slower |
| PAL interlaced video (*Mad Max*) | `bwdif=mode=send_frame`, then as PAL film | `--fps 24000/1001 --pic-struct` | 23.976 fps, 4.1% slower |

Every chain ends with `setfield=prog`: FFmpeg marks a DVD's pictures interlaced in the y4m header, and x264 then codes fields (MBAFF), which the Vita shows at half height. `dvd2umd` decides between film and interlaced with FFmpeg's `idet` on 400 pictures at 20 %, 50 % and 80 % of the title. On the *Mad Max* DVD every picture is combed and field matching (`fieldmatch`, `phase`) does not remove it, so it is deinterlaced (verified by eye on 2026-12-16).

For PAL film, the audio is slowed by the same factor with FFmpeg's `atempo` filter, which keeps the pitch. Subtitle times and chapter times are scaled by the same factor. This is the usual way to undo the PAL speed-up.

Level 3.0 allows 40,500 macroblocks per second. A 720x480 frame is 1350 macroblocks, so the maximum is 30 frames per second. 59.94 fps progressive is not allowed. Field-coded output (PAFF or MBAFF) would keep full motion on a PSP, but on the Vita it halves the vertical resolution (see [The Vita experience](#the-vita-experience)), so `dvd2umd` does not offer it.

### Bit rate and size

The bit rate comes from the budget:

```
video kbit/s = (size budget - audio - subtitles - 3% mux overhead) / duration
```

x264 runs in two passes so that the file size hits the budget. The peak rate stays inside the VBV limit measured on the discs in Phase 0, so a PSP can read it from a real UMD.

Commercial films run at about 1.3 to 1.5 Mbit/s of video (*Spider-Man* is 1.9 Mbit/s in total with 3 audio tracks). If the budget leaves less than 1.2 Mbit/s for the video (guess, set in Phase 3 by eye on the Vita), the tool stops and says what would help: fewer audio tracks, 96 kbit/s audio, or a larger `--size`.

`--size` accepts more than 1.8 GB. Such an ISO cannot be a real UMD, but it plays from the memory card. umdplayer reads images with 64-bit offsets (verified, `iso9660.c`). Whether Adrenaline loads an ISO over 1.8 GB is a guess, checked in Phase 1. `--size vita` picks the bit rate for quality instead of size: 2.5 Mbit/s of video (guess, set in Phase 3), still inside the level 3.0 VBV limit.

## Audio conversion

1. Our decoders decode each track and write 48 kHz stereo 16-bit WAV. 5.1 sources get the Lo/Ro downmix with the stream's mix levels, as in DVD playback. The dialogue normalisation and the loudness gain are applied here, with a peak limiter so the gain cannot clip. 44.1 kHz or 96 kHz LPCM is resampled to 48 kHz by FFmpeg (`aresample`). For PAL film, FFmpeg's `atempo` follows.
2. The ATRAC3plus encoder writes frames at 129 kbit/s (688-byte frame data, config `0x4855`) or 96 kbit/s (512 bytes, config `0x483F`). These are the two rates on the discs.
3. Our decoder (`src/core/atrac3p/`, run with `tools/at3pdec`) and FFmpeg decode the frames back to WAV. `tools/pcmcmp.py` compares the result with the input WAV. The check is a minimum SNR, set in Phase 2 from the measured values.

Problem: atracdenc documents only 44.1 kHz input. There are three ways to solve this, in order of preference:

1. atracdenc already writes 48 kHz frames, or needs a small change for it. We send any change upstream.
2. We write our own ATRAC3plus encoder in `src/core/atrac3p/`. Our decoder and FFmpeg give us a reference to test against. This is a large task (estimate: 4 to 8 weeks), and the code must be LGPL if it derives from atracdenc.
3. The UMD format allows LPCM audio (guess, no test disc has it). This would be large (1.5 Mbit/s per track) and needs a PSP test.

## Subtitle conversion

DVD subtitle units are in private stream 1, substreams `0x20` to `0x3F`. `src/core/mpeg_ps.c` already reads these packets.

1. `dvd_spu.c` joins the packets of each unit and decodes the run-length bitmap. The unit's control sequence gives the 4 colour indexes, the 4 alpha values, the position, and the start and stop times.
2. The 16-colour palette comes from the program chain in `VTS_xx_0.IFO`. It is in YCbCr and is converted to RGB.
3. The tool crops the bitmap to its non-transparent pixels and writes a 4-bit palette PNG with a `tRNS` chunk, the same type as the discs.
4. The tool writes the UMD subtitle unit: size, `0088`, duration, `0x0010`, X, Y, zero, then the PNG.
5. For PAL sources, the tool scales the bitmap and the Y position by 480/576.

Subtitle units of a 4:3 pillarboxed or letterboxed source keep their DVD position. A subtitle in the bottom bar may be cut off in the Zoom mode, if umdplayer places subtitles with the picture rather than the screen (guess). Phase 6 checks this on a 1.85:1 film on the Vita, and the tool moves such units up into the picture if needed.

Forced subtitles (units with the "forced start" command) go into a second track with the same language. *Not Another Teen Movie* has two French tracks, which may be this pattern (guess).

Optional later: SRT or ASS text subtitles, drawn to PNG with FFmpeg's subtitle renderer.

## Mux and UMD files

The muxer is the part with the most unknowns. It must copy the disc layout exactly, because the PSP firmware may depend on details that our player ignores.

What we know about the `.MPS` layout (verified):

- Each 2048-byte pack has a pack header, a system header (`0xBB`), a private stream 2 packet (`0xBF`), and padding (`0xBE`).
- Video PES packets carry Annex B access units. Only some packets have a PTS and DTS, which apply to the first access unit that starts in the packet.
- Audio packets have a 4-byte header with the offset of the first frame. Every audio packet has a PTS.
- Subtitle units start in a packet with a PTS and a 4-byte header. Later packets have a 2-byte header.
- Every video seek entry points to the pack that starts a GOP.

What we must find out before the muxer is written (Phase 0):

- The content of the private stream 2 packet. It may be navigation data like a DVD VOBU (guess).
- Which packs carry the system header and the private stream 2 packet: every pack, or only the first pack of a GOP.
- The interleave distance between audio and video, and the buffer sizes in the system header. The muxer copies the largest distance seen on the discs as its limit.
- The unknown fields: the low byte of the seek-entry flags, the `.CLP` offset at `0x10`, the video attribute bytes (`0x11` or `0x14`, then `0x10`), and the title field at `0x2C` in `PLAYLIST.UMD`.

For each unknown field, the writer uses the value found on most discs. The research results go into [../formats/umd-video.md](../formats/umd-video.md).

`UMD_DATA.BIN` gets the short title, a unique disc ID (see [The Vita experience](#the-vita-experience)), `0002` and `V`, in the 48-byte form of the discs. `PARAM.SFO` gets `TITLE` and `PARENTAL_LEVEL`; it has no disc ID. All three writers rebuild the files of the 9 test discs byte for byte (`tools/writetest`).

The ISO writer places files in the order that the discs use and starts each file on a sector boundary. The `.MPS` file is contiguous. It writes `UMD_DATA.BIN` and `UMD_VIDEO/` only: no `PSP_GAME/`, `ICON1.PMF`, or `SND0.AT3`. Phase 1 checks that a disc without them plays. Phase 0 checks the volume descriptor fields of the test discs (volume ID, dates, path tables) so that the writer can copy them.

## Phases

Each phase ends with a check that runs on real data. A phase is done when its check passes.

### Phase 0: UMD authoring research

Extend `umdinfo` to print the facts the writer needs: the private stream 2 packets, the system header, pack-level interleave, VBV estimates, and the ISO volume descriptor. Also measure the loudness of every audio track on the corpus (EBU R 128 integrated loudness, with FFmpeg's `ebur128` as a measurement only) for the loudness target. Run it on every disc in `umd/` and on the full corpus with `tools/check_corpus.sh`.

Check: the format reference describes every byte of a pack, a `.CLP` file, and a `PLAYLIST.UMD` file. A "verified" or "constant on all discs" label replaces each "unknown" that matters for writing. The loudness target is in this document.

### Phase 1: remux a UMD into a UMD

Before any DVD work, prove the writers. Take a test disc, demux it with `src/core/demux.c`, and write a new ISO from the demuxed streams with `umd_mux.c`, `umd_write.c`, and `iso_write.c`. Copy the original covers and `RESOURCE` folder. Leave out `PSP_GAME/`, `ICON1.PMF`, and `SND0.AT3`.

Check:

- `umdinfo -v` passes on the new ISO, and the titles, chapters, and streams match the original.
- `umddemux` gives video, audio, and subtitle data that is byte-identical to the original.
- `tools/menutest -d` gives the same menu flow on the new ISO as on the original.
- The new ISO plays in umdplayer and in Adrenaline, with menus.

Also answer three questions that change the tool's output, on the Vita:

- With the `RESOURCE` folder removed, does umdplayer play the main title, and does Adrenaline start the ISO?
- With `ICON0.PNG` at 288x160, do Adrenaline's XMB and a PSP show it correctly?
- With the remux padded to 2.5 GB, does Adrenaline load it?

This phase removes most of the format risk while the input is known to be valid.

#### Results (2026-12-16)

`tools/umdremux` muxes the demuxed streams again with `umd_mux.c`. With `-o` it also writes the `.CLP` files and the whole ISO with `umd_write.c` and `iso_write.c`. Verified on the host:

- **Streams.** On all 146 clips with streams on the 9 test discs, every access unit, audio frame, and subtitle unit comes back byte-identical, with the same time stamps, and no packet is late. The pack count is within 0.01 % of the original. The leads match the discs: video at most 1.000 s ahead of its decode time, audio 0.427 s, subtitles 1.000 s.
- **Files.** `PLAYLIST.UMD`, every `.CLP`, `PARAM.SFO`, and `UMD_DATA.BIN` rebuild byte for byte from their parsed fields on all 9 discs (`tools/writetest`).
- **Image** (*Speed*). `umdinfo -v` passes on all 5699 seek points. The titles, chapters, and streams match the original. macOS mounts the image. `menutest -d` gives the same 77-line menu flow.

Test images for the Vita, written to `umd/` (not in git):

| Image | Checks |
| --- | --- |
| `dvd2umd-test1 Speed remux.iso` | The remux plays in umdplayer and in Adrenaline, with menus |
| `dvd2umd-test2 Speed no menus, big icon, 2.5 GB.iso` | Without `RESOURCE`: umdplayer plays the main title, Adrenaline starts it. A 288x160 `ICON0.PNG` in the XMB. A 2.5 GB image loads |
| `dvd2umd-test3 Speed atracdenc audio.iso` | Phase 2: the English track is atracdenc at 688 bytes. Sound plays in both players, in sync |

Still to check: the three images on the Vita.

### Phase 2: ATRAC3plus encoding

Encode a 48 kHz WAV with atracdenc and wrap the frames in UMD audio packets. Decode them with our decoder and with FFmpeg.

Check: both decoders produce the same output, within 1 LSB. Phase 1's remux with the new audio in place of the original plays in Adrenaline. If atracdenc cannot write 48 kHz frames, choose a solution from [Audio conversion](#audio-conversion) before Phase 3.

#### Results (2026-12-16)

atracdenc (commit `cb17070`, built on macOS arm64 with libsndfile) writes ATRAC3plus with a fixed frame size of 2048 bytes, about 384 kbit/s at 48 kHz. [`tools/dvd2umd/atracdenc-framesize.patch`](../../tools/dvd2umd/atracdenc-framesize.patch) adds an advanced option, `--advanced framesize=688`, that passes the size to the bit stream writer (16 lines). With it (verified):

- **48 kHz.** An ATRAC3plus frame does not hold the sample rate: the rate is in the container's config word. So the tool gives atracdenc 48 kHz samples in a WAV that says 44.1 kHz (FFmpeg `asetrate=44100`, no resampling), and writes `0x4855` (688 bytes) or `0x483F` (512 bytes) in the UMD audio header. No change to atracdenc's sample rate checks is needed.
- **Decoding.** On 60 s of *Blade*'s soundtrack, 688-byte and 512-byte frames decode in `at3pdec` and in FFmpeg to the same output within 1 LSB (135.7 dB). Both report 48 kHz and 129 kbit/s for the 688-byte stream. The codec delay is 4464 samples.
- **Quality**, as waveform SNR against the 48 kHz input (block median): 21.9 dB at 688 bytes, 19.0 dB at 512 bytes, 31.8 dB at 2048 bytes. For scale, on the same minute FFmpeg's AAC at 128 kbit/s gives 26.3 dB and its MPEG-1 Layer II at 128 kbit/s 20.4 dB. Labelling 48 kHz as 44.1 kHz costs nothing measurable: a real 44.1 kHz encode at 688 bytes gives 21.2 dB. Waveform SNR undervalues a codec with tonal (GHA) coding, so a listening test on the Vita decides; until then the tool uses 688 bytes (129 kbit/s) only.
- **Speed.** 60 s of stereo encodes in 2.2 s on one core of an Apple silicon Mac, about 27 times real time.

- **Missing high tones (found 2026-12-30).** The SNR above hid a fault: atracdenc gives every quant unit nearly the finest quantisation and drops the highest units until the frame fits. At 688 bytes that left 3 of 16 subbands, 4.5 kHz. Eleven commercial discs all code 10 subbands (15 kHz) with word lengths of 1 to 7. [`tools/dvd2umd/atracdenc-bitalloc.patch`](../../tools/dvd2umd/atracdenc-bitalloc.patch) adds a bit allocation: a noise target for each unit that follows 0.6 of its level, and a search for the lowest one that fits. On 60 s of five discs, the level of every 1.5 kHz band up to 15 kHz is within about 2 dB of the source, and FFmpeg decodes the stream like `at3pdec`. `dvd2umd` stops when the encoder leaves out the high units.
- **Hang.** On the full *Mad Max* soundtrack, atracdenc stopped at frame 26844 and used one core for days. In libgha's Newton step (`gha_adjust_info_newton_md`), the step diverged, the phase became too large for subtracting 2π to change it, and the `while` loop that wraps the phase into 0 to 2π never ended. [`tools/dvd2umd/atracdenc-gha-loop.patch`](../../tools/dvd2umd/atracdenc-gha-loop.patch) makes the step return −1 (failure, so the caller skips that tone) when a value is not finite, and wraps with `fmod` in place of the loops. Verified on the full *Mad Max* conversion (5564 s): every one of the 130402 frames is encoded, and the decoded sound against the source has a delay of 0 samples at 60, 600, 1140, 1146, 3000 and 5400 s.
- **Build on macOS.** atracdenc's `CMakeLists.txt` builds a universal binary (arm64 and x86_64), but Homebrew's libsndfile is arm64 only, so linking fails. Comment out the `CMAKE_OSX_ARCHITECTURES` line. Keep the build under `build/deps/`, not in a temporary folder.

- **Alignment.** The tool adds 1680 samples of silence before the input and drops the first 3 frames: 4464 + 1680 = 3 x 2048, so the first frame kept starts at the first input sample. Verified on 60 s of *Speed*: delay 0 samples. Without the silence (dropping 2 frames, as `umdremux --audio` does), the sound is 368 samples (7.7 ms) late.

Still to check: the remux with this audio in Adrenaline (`dvd2umd-test3`, see Phase 1), and the listening test. The patch should go upstream (ask the maintainer first).

### Phase 3: H.264 encoding

Encode a 5-minute clip from a test disc's decoded video with x264 and the settings above. Put it in Phase 1's remux in place of the original video.

Check: `h264dectest` decodes it with no errors and matches FFmpeg. It plays in umdplayer and in Adrenaline with correct aspect ratio and A/V sync. Repeat for a 23.976 fps clip with pulldown and for a 29.97 fps progressive clip. On the Vita, the log shows frame pictures only (no "field pair" lines), no late frames, and playback stays at 333 MHz.

Then set the bit rates: encode the same clip at 1.0, 1.2, 1.5, 2.0, and 2.5 Mbit/s and compare them on the Vita screen, in Fit and Zoom. Choose the minimum and the `--size vita` rate, and record the cost of the 1.0 s GOP.

### Phase 4: DVD reading

`dvd_ifo.c`, `udf.c`, and `dvd_nav.c` exist and are tested by DVD playback (see [dvd-playback.md](dvd-playback.md)). This phase adds `--list` (from `dvdinfo`) and the extraction of titles to the work folder.

Check: on 5 DVDs (NTSC film, NTSC video, PAL film, one with several audio languages, one with forced subtitles), `--list` gives the same titles, durations, chapters, and languages as `ffprobe` and a DVD player. Chapter times are correct within one frame.

### Phase 5: first full conversion

Join Phases 1 to 4: one DVD title with one audio track and no subtitles.

Check: the ISO passes `umdinfo -v`. It plays from start to end in umdplayer and in Adrenaline. Every chapter starts at the same frame as on the DVD. A/V sync stays within one frame for the full title.

On the Vita:

- ↑/↓ lands on the first frame of each chapter, and the chapter row in the options panel does the same.
- Resume returns to the same place after the Vita sleeps and after the app restarts, in umdplayer and in Adrenaline.
- The Zoom mode finds the borders on a letterboxed and on a pillarboxed title.
- Battery: play the same film for one hour as the DVD and as the converted ISO, with the same brightness and volume, and record the battery percentage used. Put the result in this document and in [Why convert when the Vita plays DVDs](#why-convert-when-the-vita-plays-dvds).

### Phase 6: subtitles, more tracks, PAL

Add subtitle conversion, up to 5 audio tracks, several titles, and the PAL filter chains.

Check: subtitles appear at the same time as on the DVD, within one frame, at the same position. On the Vita, they stay on the screen in every screen mode. On a PAL film, the slowed audio stays in sync to the end. Switching audio and subtitle tracks from the options panel works on every track.

### Phase 7: cross-platform builds

Build `dvd2umd` on macOS (clang), Linux (gcc), and Windows (MinGW-w64 and MSVC). Test paths with non-ASCII characters and files over 4 GB (`fseeko`, `_fseeki64`).

Check: the Phase 5 DVD converts on all three systems, and the three ISOs are byte-identical when the same versions of the external programs are used.

### Phase 8: the DVD's menus

Goal: a "full DVD" image. The UMD starts like the DVD (logos, intro), shows the DVD's menus with the same pictures, buttons, and highlights, and every button leads where it leads on the DVD: the film, a chapter, an extra, the audio and subtitle choices, another menu. Phase 6 (all titles, audio tracks, and subtitles) comes first, because the menus point at them.

This replaces the generated menu planned before (a still and Play, Chapters, Audio, Subtitles). The user chose the DVD's own menus (2026-12-22).

#### What the two test DVDs have (verified with `dvdnavtest`)

*Mad Max*: First Play plays a 12 s intro (VMGM PGC 1), then the main menu PGC: two cells of animation (10.4 and 15.6 s), then a 58 s looping cell with 4 buttons. Each button plays a 3 to 6 s transition (VMGM) and then a submenu. The submenus are still pictures with infinite still time: scenes (10 buttons), setup (4), extras (7). The extras are two trailers (VTS 3) and short clips (VTS 2).

*Star Wars*: a language menu first, then the main menu, and short extras (VTS 2 to 4). Its menus are still to be surveyed in step 1.

#### How a DVD menu maps to a UMD menu

| DVD | UMD |
|---|---|
| Menu or transition PGC, its cells | A title in `PLAYLIST.UMD` in a menu clip, one chapter mark per cell, played with `movieplayer.play(title, chapter)` as commercial discs do |
| Motion menu cell (video, then loop or still) | A chapter of a title; its end runs the cell command, as on the DVD (`onPlayListEnd`) |
| Still menu cell | A short title that holds its last picture (see below) |
| Subpicture of the menu (button graphics) | PNG planes in the normal colours, only when they are visible |
| Button (rectangle, select and action colour schemes) | A button widget at the rectangle, with a PNG of the rectangle in the selected colours, shown on focus |
| Button neighbours (up, down, left, right) | Events that the script answers with `setFocus`, so a button with auto action can act |
| Button command, pre/post/cell commands, GPRMs and SPRMs | The same commands in the UMD script: each DVD command becomes script code, the registers script variables (see below) |
| Title play (`JumpTT`, `JumpVTS_PTT`) | `movieplayer.play` of the converted title and chapter; its post commands become the node that follows |
| `SetSTN` (audio, subtitle choice) | `movieplayer.changeAudioStream` / `changeSubtitleStream` / `turnOffSubtitle` |
| Menu key during a title, `RSM` | `controller.onMenu` to the root menu node; `movieplayer.resume` |
| Navigation timer (SPRM 9) | `timer.setInterval` |

Coordinates: the DVD frame (720x576 or 720x480, 4:3 or 16:9) maps onto the 480x272 screen in the RCO's 854x480 units, as the video is shown: 16:9 fills it, 4:3 is pillarboxed.

#### Why the menus run the DVD's commands in the script

The first design ran the commands at conversion time and wrote the menus as a graph of states (`tools/dvd2umd/menugraph.c`, `dvd2umd --menus`). Measured on the two discs (2026-12-22), it does not scale:

- A state is a place (PGC and cell) together with the registers. *Mad Max* gives 4575 states. Merging states that show the same and lead to the same leaves 1779 nodes, for about 100 menu PGCs. The registers that remember the audio and subtitle choice (SPRM 1 and 2, GPRMs 3 and 8) multiply every menu: without them it is 120 nodes.
- *Star Wars* passes 20,000 states. Its disc uses GPRMs as true variables: the language (g5), the scene page (g7), the camera angle (SPRM 3), and more.

So the script keeps the registers at run time, as a DVD player does. The crawler stays as a diagnostic tool, and `dvd_nav_save` / `dvd_nav_restore` with it.

#### The UMD script

- **A compiler** from a small JavaScript subset to VSMX (`tools/dvd2umd/jsc.c`): `var`, functions, `if`, `while`, `for`, `return`, objects, arrays, method calls, the operators. There is no other VSMX compiler that we can use. The opcodes are in [../research/umd-menus.md](../research/umd-menus.md#script-vsmx).
- **A DVD runtime** written once in that language (`tools/dvd2umd/dvdvm.js`): the 16 GPRMs and the SPRMs, PGC playback (pre commands, cells and their still times, cell commands, post commands, PGC links), buttons, the menu key, resume, the navigation timer. Playback calls `movieplayer`; menus open RCO pages.
- **The disc's commands** become one function for each command list (pre, post, cell, button), written by dvd2umd in the same language: `if (g[3] == 2) return link(PGCN, 4);`. They read and write the registers exactly as `dvd_nav.c` does, and `dvd_nav.c` is the reference for every instruction.
- **SPRM 1 and 2** call `movieplayer.changeAudioStream` and `changeSubtitleStream` / `turnOffSubtitle` when they change, with the DVD stream numbers mapped to the converted tracks. A DVD stream that was not converted (DTS, commentary) keeps its number, plays the first converted track, and SPRM 1 still reads back as the disc set it.
- **Camera angles** (SPRM 3) take angle 1, as the film conversion does.

#### What is converted

Every title, and every PGC of the disc's menus and of each title set's menus in English (or the first language). Nothing has to be found reachable first: *Mad Max* has 131 PGCs with 166 cells, *Star Wars* 130 with 216.

- Each title is a clip; titles that play the same cells share one. All the menu cells of the VMG, and of each title set, are one clip, so going from menu to menu is a jump inside the open clip.
- PGCs are cut into runs of cells that play through. Each run is a UMD title with a chapter at each cell (menus) or program (titles). A run ends at a cell with a command.
- A title of 10 minutes or more with one chapter gets a mark every 5 minutes, on a seek point (`space_chapters` in `menus.c`). The script finds no cell for these numbers and stays in the cell that plays.
- A still is video too, in full quality: its picture for the cell's time, a chapter mark, and half a second more. The script plays it as one chapter (`play(1, ...)`), which holds the picture at the mark.
- The film is encoded in 2 passes with what the budget leaves; everything else in one pass at constant quality (CRF 20).
- A DTS track beside an AC-3 track of the same language is left out (both would become the same stereo track).
- A subtitle stream with forced units gets a second track with only those. The script picks it when the DVD has subtitles off but a stream selected.

#### Status (2026-12-22)

Built and checked on the Mac. Still to do: the Vita (umdplayer and Adrenaline).

| Part | File | Check | Result |
|---|---|---|---|
| Clips, tracks, subtitles | `convert.c` | `cellcheck.py`: each DVD cell decoded alone, its first and last picture against the finished clip | all menu cells of both discs at their place |
| Script compiler, PNG writer, RCO writer | `jsc.c`, `pngw.c`, `rco_write.c` | `dvd2umdtest`: 54 checks with `vsmx.c`, `png.c`, `rco.c` | pass |
| Runtime and commands | `dvdvm.js`, `menus.c` | `dvd2umdcheck`: the same random buttons on the DVD (`dvd_nav.c`) and the UMD (`menu.c`), position and registers after each step | 100,000 steps on each disc, all the same |
| Button pictures | `menus.c` | `dvd2umdcheck`: each lit button against the DVD's subpicture | about 170 on *Mad Max* and 100 on *Star Wars*; largest mean difference 2.6 and 16.8 of 255 (edge smoothing) |

What the work showed:

- **FFmpeg restarts its filters** when the colour label changes between cells (`bt470bg` and `smpte170m` on both discs). The `fps` filter then starts again at the clip's start and repeats one picture for the time passed: menus showed the wrong screens although every navigation check passed. `-reinit_filter 0` keeps one chain, and `cellcheck.py` compares the pictures.
- **A cover page** (empty, no buttons) is open while a menu video starts, as in *Kill Bill*. umdplayer then gives the first `onChapter` with the first picture (50 to 75 ms) instead of after its 1 s drive seek.
- **A menu that loops by itself** keeps the button lit. A DVD player lights the disc's forced first button again at each loop.
- **No commercial RCO was at hand** when the writer was made. The header's pointer sections and hash tables follow what RCOMage documents about the format. umdplayer does not read them; Adrenaline and the PSP do (guess), so Adrenaline is the test.

Limits of version 1:

- A cell's buttons are read from its first navigation pack that has buttons. Buttons that change during a cell (rare on menus) keep their first set.
- Buttons with auto action run their command when focused, as on the DVD.
- One menu language unit for each title set.
- One camera angle.
- Random and shuffle PGCs play in order.
- No activated-button colours: a pressed button goes straight to its target.
- PAL discs only.

## How we work

- Follow the same rules as [../plan.md](../plan.md): build in units that each end in a check, and prove each unit on real data.
- Never commit DVD images, extracted streams, or converted ISOs. Keep them in the ignored `umd/` folder.
- Every command the tool runs is printed and repeatable by hand.

## Risks

| Risk | Effect | Mitigation |
|---|---|---|
| No ATRAC3plus encoder writes 48 kHz | No audio, or months of encoder work | Check in Phase 2, before most other work. Fallbacks in [Audio conversion](#audio-conversion). |
| The PSP firmware needs mux details that our player ignores | ISO plays in umdplayer but not on a PSP | Phase 0 research and Phase 1 remux test in Adrenaline before any DVD work |
| The PSP rejects x264's output (VUI, level limits, VBV) | Video does not play | Phase 3 tests x264 output inside a known-good disc |
| Interlaced sources lose motion when made progressive | Concerts and TV shows look less smooth than 59.94 fields a second | Accepted. Field-coded output would show only 240 lines on the Vita, which is worse. |
| Too low a bit rate for a long film | Blocky pictures, more visible on the Vita's larger picture | A minimum video rate: the tool stops and suggests fewer tracks or a larger `--size` |
| Loudness gain clips peaks | Distorted sound | A peak limiter after the gain, checked with `pcmcmp.py` on loud scenes |
| A UMD needs a `RESOURCE` menu to play | ISOs without menus do not start | Test early, see Phase 8 |
| Users expect the tool to read encrypted DVDs | Support requests, legal risk | State in the README that the tool needs a decrypted copy. Ship no decryption code. |
| External program versions change their options | The tool breaks after an update | Check versions at start-up. Test with the versions listed in the README. |

## Sources

- [atracdenc](https://github.com/dcherednik/atracdenc): LGPL-2.1 ATRAC1, ATRAC3, and ATRAC3plus encoder.
- [Qro's guide to encoding PSP UMD movies](https://dn721601.ca.archive.org/0/items/qros-guide-to-encoding-psp-custom-umd-movies...image-by-cpf/006.%20Generating%20the%20ISO%20file%20with%20UMDGen.pdf): how custom UMD Video ISOs were made with community tools.
- The DVD IFO and subtitle formats are described on the [DVD-Video information page by MPUCoder](http://www.mpucoder.com/DVD/) (reported, used as the reference for `dvd_ifo.c` and `dvd_spu.c`).
