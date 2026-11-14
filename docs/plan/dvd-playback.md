# DVD playback: plan and decision gate

This plan describes playing DVD images (`VIDEO_TS` folders and DVD ISOs) directly in umdplayer, without conversion. It is the alternative to [dvd-to-umd.md](dvd-to-umd.md). Work happens on the `dvd-research` branch until the benchmark in Phase 0 decides between the two.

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
tools/dvdbench/make_samples.sh umd/Blade_PT.ISO 7 build/dvdbench/samples
```

Copy `dvdbench.vpk` to the card and install it. Copy the `.vob` files, and any real DVD VOBs, to `ux0:data/dvdbench/`. Run the app. The results are on screen and in `ux0:data/dvdbench/results.txt`.

The two generated samples are 720x480 at 29.97 frames per second with AC-3 5.1 at 448 kbit/s:

- `film.vob`: progressive, about 4.8 Mbit/s, a typical film DVD.
- `interlaced.vob`: field coded, with film grain added to reach about 9.6 Mbit/s, close to the DVD maximum of 9.8 Mbit/s. This is the worst case.

Real DVDs are better samples than generated ones, so a real VOB of each kind should be added when we have one.

Decision rule. FFmpeg's decoder is the upper bound: our own C99 decoder will be slower. 29.97 fps is the minimum. The player also needs time for audio, demuxing, subtitles, and drawing.

- **Go**: FFmpeg reaches 60 fps or more on `interlaced.vob` at 444 MHz on 3 cores. That gives our own decoder about twice the time FFmpeg needs.
- **Go at 444 MHz only**: as above, but under 60 fps at 333 MHz. DVD playback then runs at 444 MHz and uses more battery.
- **Marginal**: 40 to 60 fps. Measure our own decoder's inner loops (IDCT, motion compensation) against FFmpeg's on the host before deciding.
- **Stop**: under 40 fps. `dvd2umd` stays the way to watch DVDs on the Vita, and direct playback is a desktop-only feature, if we want it at all.

Check: the results file is in this document, with a decision.

### Phase 1: DVD reading

Write `udf.c` and `dvd_ifo.c`, and a host tool `dvdinfo` that prints titles, chapters, and tracks.

Check: on 5 DVDs (NTSC film, NTSC video, PAL film, several audio languages, forced subtitles), `dvdinfo` gives the same titles, durations, chapters, and languages as `ffprobe` and a DVD player.

### Phase 2: MPEG-2 decoder

Write `src/core/mpeg2dec.c` in C99, with NEON intrinsics for the IDCT and motion compensation if the speed needs them (intrinsics are compiler built-ins, not a library). It covers MPEG-2 Main profile at Main level: frame and field pictures, field and frame prediction, dual prime, and the `repeat_first_field` and `top_field_first` flags.

Check: on the host, every frame matches FFmpeg within the IDCT tolerance of IEEE 1180 on 60 seconds of each Phase 1 DVD. On the Vita, the decoder reaches the speed the Phase 0 decision asked for.

### Phase 3: DVD audio

Write an AC-3 decoder (`src/core/ac3.c`), and LPCM and MPEG-1 Layer II decoders. DTS is out of scope for version 1: most DVDs with DTS also carry an AC-3 track (guess, check on the Phase 1 DVDs). Downmix 5.1 to stereo.

Check: every track on the Phase 1 DVDs matches FFmpeg within 1 LSB at 16 bits (`tools/pcmcmp.py`). The CPU time on the Vita is in this document.

### Phase 4: playback

Add a DVD source behind `src/core/umd_source.h`, so that the library, the title list, the chapters, and the options panel work as they do for UMDs.

- Timing: soft pulldown (`repeat_first_field`) shows film at 23.976 fps. PAL discs play at 25 fps.
- Interlaced pictures are deinterlaced on the GPU on the Vita, so the CPU cost is zero. On the desktop, `deint.c` or a shader does it.
- Aspect ratio comes from the IFO: 4:3 or 16:9, with 720 or 704 pixel widths.
- The library shows a DVD with no cover as a frame from its longest title.

Check: the Phase 1 DVDs play from start to end on the Vita and on macOS, with A/V sync within one frame and no dropped frames on the Vita.

### Phase 5: subtitles

Write `dvd_spu.c`, with the palette from the program chain. Draw subtitles the same way as UMD subtitles.

Check: subtitles appear at the same time and position as in a DVD player, within one frame.

### Phase 6: DVD menus (later)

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
