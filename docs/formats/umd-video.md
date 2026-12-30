# UMD Video format reference

This page describes the files on a UMD Video disc. Each section has a status:

- **verified**: checked on all 5 discs in our test set with the tools in this repo.
- **reported**: from a public source, not yet checked.
- **unknown**: not decoded yet.

The test set is 5 discs: *Men in Black*, *Not Another Teen Movie*, *Rhyme and Reason*, *The Up in Smoke Tour*, and *Zathura*. To repeat any check, run `tools/check_corpus.sh` or the `umdinfo` command given in the section.

All multi-byte numbers in `PLAYLIST.UMD` and `.CLP` are big-endian. All times are 90 kHz ticks. Every stream starts at time 90000 (1.0 s), so the position in a title is `(time - 90000) / 90000` seconds.

## Disc image

Status: verified.

- The image is ISO 9660 with 2048-byte sectors. The primary volume descriptor is at sector 16 and the terminator at sector 17. No disc has a UDF descriptor.
- File names have no `;1` version suffix (`UMD_DATA.BIN` is 12 bytes in its record). Every directory record ends with a 14-byte XA system use field: `00 00 00 00`, attributes `8D 55` for a directory or `0D 55` for a file, `X A`, then 6 zero bytes.
- The records are not sorted by name, and the order differs between discs (*Constantine* lists `STREAM` first in `UMD_VIDEO`, *Speed* lists `PARAM.SFO` first), so the PSP does not depend on it.
- No stream is encrypted. The `.MPS` files are plain MPEG program streams.

### Volume descriptor and file placement

Status: verified on *Constantine* and *Speed*, for the ISO writer of `dvd2umd`.

- Primary volume descriptor (sector 16): system identifier `UMD VIDEO`, volume identifier all spaces, logical block size 2048, volume set size and sequence number 1. The path table is 74 bytes for the 5 directories; type L copies at sectors 18 and 19, type M at 20 and 21. The application identifier is `UMD VIDEO` too; the other identifiers are spaces. The root directory is at sector 22, the other directories follow, one sector each.
- The application use field (offset `0x373`) holds the text of `UMD_DATA.BIN` without its last field, for example `Constantine|4802562D130F749|0002`, padded with spaces.
- Dates are written with a GMT offset of +9 hours (`0x24` in the volume descriptor). The volume dates are 16-digit text (`2005092616185400`); expiration and effective dates are all `0`.
- `UMD_DATA.BIN` comes right after the directories (sector 27 with 5 directories). Every other file starts on a multiple of 16 sectors (32 KB), with zero sectors between files.
- File order on the disc: `UMD_DATA.BIN`, `PARAM.SFO`, `SND0.AT3`, `ICON0.PNG`, `PIC1.PNG`, `ICON1.PMF`, the `.RCO` files, `PLAYLIST.UMD`, the `.CLP` files, then the `.MPS` files. On *Constantine* the main film's `.MPS` is last.

```
UMD_DATA.BIN              disc ID, one text line
PSP_GAME/SYSDIR/UPDATE/   firmware updater (on 12 of 23 discs; ignore)
UMD_VIDEO/
  PARAM.SFO               TITLE, PARENTAL_LEVEL, MUSIC_VIDEO
  ICON0.PNG  PIC1.PNG     XMB icon and background
  ICON1.PMF  SND0.AT3     XMB animated icon and sound
  PLAYLIST.UMD            titles and chapters
  CLIPINF/NNNNN.CLP       streams and seek table for STREAM/NNNNN.MPS
  STREAM/NNNNN.MPS        audio, video, and subtitles
  RESOURCE/LLNNNNNN.RCO   menus, one file per language and page
```

`UMD_DATA.BIN` holds fields separated by `|`, for example `Rhyme and Reason|BEE8DFB7DE|0002|V`. The first field is a short title and the last is `V` for video. The disc ID field is empty on *Zathura*. The file is 48 bytes: the text (34 characters on the 9 discs checked, where the short title is padded with spaces so that it and the hex disc ID take 26), zero bytes, and a `|` as the last byte. Newer discs use a 10-character title and a 16-digit ID, for example `SPEED     |6A23D3868CE63512|0002|V`.

`PARAM.SFO` holds `PARENTAL_LEVEL` (a number) and `TITLE` (a 128-byte slot), and on some discs `PSP_SYSTEM_VER` (an 8-byte slot, `3.03` on *The Spirit*). It carries no disc ID.

Use `TITLE` from `UMD_VIDEO/PARAM.SFO` as the movie name. The name in `PLAYLIST.UMD` is an authoring name such as `UMDV-SAMPLE`.

## What the PSP refuses

Status: verified with firmware 6.61's `video_main_plugin.prx`, run in PPSSPP 2.0.2. A PSP-2000 shows the same 80108786 and 80108732.

| Error | Cause |
|---|---|
| 80108732 | `PLAYLIST.UMD` cannot be loaded, for example because it has more than 100 titles (100 load, 101 do not) |
| 80108785 | No `.RCO` file in `RESOURCE`: a disc without menus does not start |
| 80108786 | The `.RCO` file is larger than 512 KB (524288 bytes) |
| 80108701 | The `.RCO` file loads, but its script or its tables are not as expected |
| 80108702 | The menu script stopped the player, for example because it used all of its memory: a script's data (not its code) has 512 KB |

Limits that give no error:

- The SPS timing of 24000/1001 film with `pic_struct` 0 must be `num_units_in_tick = 5005`, `time_scale = 240000`. *Sixth Sense*, *Sky High* and the film clips of *Silent Hill Experience* have it; frame pictures at 30000/1001 (other clips of *Silent Hill Experience*) and the discs coded with fields have 4004 and 240000 (read from 11 discs, 2026-12-30). The player compares the first number with 5005 (`video_main_plugin.prx` 0x147EC). With 1001 and 48000, the same rate, it takes the film for 60 Hz video: the picture runs ahead of the sound, and after 2 to 4 minutes the film freezes. A PSP-2000 slowed down and crashed. PPSSPP 2.0.2 hides this, because it gives the player numbers of its own.
- A picture (an access unit) of 65536 bytes or more: the PSP decodes its first 65535 bytes, so the lower part of the picture is damaged.
- The 720 pixels of video are 872.7 menu units wide with the pixel shape 40:33 (654.5 with 10:11), centred on the 854 units of the screen. The PSP cuts what is outside.

## `PLAYLIST.UMD`

Status: verified. The layout first came from the endlessparadigm forum. We confirmed it on 5 discs: the length fields chain to the exact end of every file. The fields the forum called "always zero" are the top 16 bits of 48-bit times.

### Header

| Offset | Size | Field |
|---|---|---|
| `0x000` | 8 | Magic `UMDV0088` |
| `0x008` | 4 | Offset of the title table, always `0x130` |
| `0x030` | 1 | Playlist name length |
| `0x031` | 255 | Playlist name |
| `0x130` | 4 | Byte count from `0x134` to the end of the file |
| `0x134` | 2 | Title count |
| `0x136` | | First title entry |

### Title entry

Offsets count from the start of the entry. The next entry starts at `entry + 4 + length`.

| Offset | Size | Field |
|---|---|---|
| `0x000` | 4 | Length of the rest of the entry |
| `0x004` | 2 | Offset of the item table, `0x310` on every disc |
| `0x006` | 2 | Offset of the mark table, `0x332` when the title has one item |
| `0x02C` | 6 | Unknown. `08 15 23 00 00 00` on 4 discs, `07 19 xx xx 00 00` on *Up in Smoke* |
| `0x036` | 1 | Title name length |
| `0x037` | | Title name, for example `Main_Feature` |
| item table | 4 | Length of the rest of the item table |
| + `0x06` | 2 | Item count, at least 1 |
| + `0x08` | | Items |
| mark table | 4 | Length of the rest of the mark table: 2 + 40 x mark count |
| + `0x04` | 2 | Mark count, at least 1 |
| + `0x06` | 40 each | Marks |

Most titles have one item, so the clip name is at `0x31E` and the marks start at `0x338`. *My Chemical Romance: Life on the Murder Scene* has titles of two items: a short transition clip, then a part of the concert clip. The items play one after the other.

### Item entry

| Offset | Size | Field |
|---|---|---|
| `0x00` | 4 | Length of the rest of the item, `0x16` |
| `0x04` | 2 | Unknown, `0x0005` |
| `0x06` | 8 | Clip name, for example `00006`. Selects `CLIPINF/00006.CLP` and `STREAM/00006.MPS`. |
| `0x0E` | 6 | Start time |
| `0x14` | 6 | End time |

### Mark entry

| Offset | Size | Field |
|---|---|---|
| `0x00` | 1 | Type: `0x05` chapter, `0x10` event |
| `0x01` | 1 | Name length |
| `0x02` | 2 | Item the time belongs to, from 0 |
| `0x04` | 6 | Time, in that item's clip |
| `0x0C` | 4 | Data, the script's `mark_data` (0 on the test discs) |
| `0x10` | 24 | Name, often `Mark<frame>` |

The first chapter of every title is at time 90000. Event marks are not chapters: the disc's menu script receives each one as `movieplayer.onMark` with its `mark_name` when playback reaches it. *Doom* waits for `BlankMark` in a blank title before it shows its warnings and its menu, and *Speed* for `APMark`. Many discs end the movie with an event mark (`Endmark1`) at the same time as the last chapter.

### Which title is the movie

Discs have between 3 and 12 titles. The other titles are menus backgrounds, logos, trailers, and extras. Names are free text (`Feature`, `Title`, `Trailer01`, `Main Feature`, `Main_Feature`). The longest title is the movie on all 5 discs.

## `.CLP` (clip information)

Status: verified. The structure matches the Blu-ray `.clpi` file in spirit, but the layout is different. Check it with `umdinfo <iso> -v`.

### Header

| Offset | Size | Field |
|---|---|---|
| `0x00` | 8 | Magic `CLPI0088` |
| `0x08` | 4 | Offset of the stream table (always `0x30`) |
| `0x0C` | 4 | Offset of the seek table |
| `0x10` | 4 | Unknown offset (seek table offset - 6) |

### Stream table

| Offset | Size | Field |
|---|---|---|
| `+0x00` | 4 | Length of the rest of the table |
| `+0x04` | 6 | Clip start time |
| `+0x0A` | 6 | Clip end time |
| `+0x10` | 2 | Stream count |
| `+0x12` | 14 each | Streams |

Stream entry:

| Offset | Size | Field |
|---|---|---|
| `0x00` | 1 | PES stream ID: `0xE0` video, `0xBD` private stream 1 |
| `0x01` | 1 | Substream ID: `0x00` to `0x0F` audio, `0x80` to `0x9F` subtitles |
| `0x04` | 2 | Attribute length, always 8 |
| `0x06` | 8 | Attributes |

Attributes:

- Video: the first byte is `0x11` for 23.976 Hz film (frame pictures with 3:2 pulldown) and `0x14` for 29.97 Hz field-coded video: the low 4 bits match the MPEG frame rate code. The second byte is `0x10` for 16:9 and `0x20` for 4:3. Verified on 112 clips of 9 discs against the stream's coding and sample aspect ratio; 3 clips of *Sin City* say `0x20` with a 40:33 (16:9) picture.
- Audio: `F0 00`, a 2-letter language code, then `02 01`. The code is ISO 639-1 (`en`, `fr`). The `02 01` might be the channel layout and sample rate.
- Subtitles: `F0 00`, a 2-letter language code, then `00 10`.

A disc can carry 5 audio tracks and 28 subtitle tracks (*Men in Black*). Language codes can repeat. *Not Another Teen Movie* has two French subtitle streams, which might be a full track and a forced track.

### Seek table

| Offset | Size | Field |
|---|---|---|
| `+0x00` | 4 | Length of the rest of the table |
| `+0x04` | 2 | Unknown, always 1 |
| `+0x06` | 2 | Map count |
| `+0x08` | 10 each | Maps |

Each map is a stream ID (1 byte), a substream ID (1 byte), an entry count (4 bytes), and an entry offset (4 bytes). Subtitle maps have one entry for each subtitle unit, with flags `0x0000`, the unit's time, and the sector of the pack where it starts. The entry offset counts from the map-count field at `+0x06`. There is one map for the video stream and one for each subtitle stream.

Each seek entry is 10 bytes:

| Offset | Size | Field |
|---|---|---|
| `0x00` | 2 | Flags. Video: `0xC0` in the top byte, and in the low byte twice the pack offset where the GOP's fourth reference picture ends (see below). Subtitles: `0x0000`. |
| `0x02` | 4 | Time |
| `0x06` | 4 | Sector in the `.MPS` file (2048-byte units) |

For the video map, every entry points to a pack header, and there is exactly one entry for each GOP: the pack with the GOP's `0xBF` packet (verified: 13 of 13 entries on *Constantine* clip 00002). The low byte of the flags is twice the fourth value of the GOP's navigation packet (the pack where its fourth reference picture ends): the size in KB from the start of the GOP to the end of its first four reference pictures. Verified on all 23 GOPs of *Constantine* clip 00002 (field coded) and the first 12 of clip 00001 (film). The first video packet after it has the same PTS as the entry and starts with an SPS, so the decoder can start there. `umdinfo -v` checked all 23,239 entries on the 5 discs with no failures. Entries are about 1.0 to 2.5 s apart, one per GOP.

## `.MPS` streams

Status: verified. Check it with `ffprobe` on a stream extracted with `umdinfo <iso> -x UMD_VIDEO/STREAM/00001.MPS`.

The file is an MPEG-2 program stream.

### Packs

Status: verified on 9 discs (*Constantine*, *Silent Hill Experience*, *Sin City*, *The Sixth Sense*, *The Skeleton Key*, *Sky High*, *Snatch*, *Speed*, *The Spirit*), 20,000 packs or 30 GOPs of each main film. All 9 use the same rules, so a muxer can copy them.

- Every pack is 2048 bytes: a 14-byte pack header with program mux rate 25000 (10 Mbit/s) and no stuffing (`0xF8`), then exactly one PES packet that fills the pack. Only the last pack of a GOP and the last pack of a subtitle unit end with a padding packet (`0xBE`).
- Each GOP starts a new pack, the **navigation pack**: the pack header, a system header, a `0xBF` packet, and the first video packet of the GOP. The video seek table has one entry for each navigation pack. The GOP's last video pack is padded, so a GOP always fills whole packs.
- The system header is the same 12 bytes on every disc: `80 C3 51 20 E9 7F B9 E5 C2 BD E0 90` (rate bound, audio bound 8, video bound 1; buffer bounds 1474 KB for all video, 18 KB for private stream 1). It appears only in navigation packs.
- The SCR is not linear. Packs that follow each other closely are 1.6 ms apart (one pack at 10 Mbit/s); otherwise the SCR jumps. A packet is sent at most 1.0 s before its decoding time for video and subtitles, and about 0.38 to 0.43 s before its presentation time for audio (DTS - SCR and PTS - SCR, measured on every packet with a time stamp).

PES packets:

| Stream | PES header | Payload start |
|---|---|---|
| Video, first packet of a GOP | PTS, DTS, and a PES extension (header data length 13) | Annex B data |
| Video, packet where an access unit starts, sometimes | PTS and DTS (length 10), or PTS only (length 5) | |
| Video, other packets | no time stamps (length 0) | |
| Audio, every packet | PTS (length 5); the first packet of each track in a GOP adds a PES extension (length 8) | substream ID, `00`, 2-byte offset of the first frame |
| Subtitle, first packet of a unit | PTS (length 8 with the extension, which every such packet seen has) | substream ID, `00 00 00` |
| Subtitle, later packets | none (length 0) | substream ID, `00` |

Video packets get a PTS and DTS at the first packet of the GOP, then at the next packet where an access unit starts once about 0.5 s has passed since the last one (measured gaps 0.5 to 0.6 s). The DTS is left out when it equals the PTS. When a pack has less than 6 bytes left, too few for a padding packet, the PES header is lengthened with stuffing bytes instead (header data lengths 1 and 6 seen).

The PES extension is 3 bytes: `1E` (P-STD buffer flag), then the P-STD buffer field: `65 C2` for video (1474 KB), `60 08` for audio (8 KB), `60 80` for subtitles (128 KB). The PES header's first flags byte is always `0x80`.

### Navigation packet (`0xBF`)

Status: verified on the same 9 discs: on 270 GOPs every field matched.

The packet lists the access units of its GOP, so a player can find pictures without parsing the video.

| Offset | Size | Field |
|---|---|---|
| `0x00` | 2 | `01 E0` |
| `0x02` | 2 x 4 | For each of the first 4 reference pictures (I or P, in decoding order): the pack where it ends, counted from the navigation pack (0 = the navigation pack itself) |
| `0x0A` | 4 | Zero |
| `0x0E` | 2 | Length of the rest of the table: 2 + 4 x access unit count |
| `0x10` | 2 | Access unit count of the GOP |
| `0x12` | 4 each | Access units, in decoding order |
| | 4 | Zero |

Each access unit entry: 1 byte that matches the SEI `pic_struct` (1 or 2 for a field, 3 to 6 for 3:2 pulldown), 1 byte `0x80` for a reference picture and `0x00` otherwise, and 2 bytes for the access unit's size in bytes, from its delimiter to the next one. The first two bytes were checked against `umddemux -d` (SEI `pic_struct` and `nal_ref_idc`) on *Constantine* clips 00001 and 00002.

Not every GOP starts with an IDR picture. Some start with a non-IDR I picture (NAL type 1) after an SPS and PPS.

### Video (`0xE0`)

H.264 in Annex B format, Main profile (77), level 3.0, 720x480, and 2 reference frames.

- Every access unit starts with an access unit delimiter (NAL type 9). The first access unit of a GOP has the NALs `9, 7, 8, 6, 6, 6, 5` (delimiter, SPS, PPS, three SEI, IDR slice). Other access units are `9, 6, 1`.
- Only 1 access unit in 12 (film) to 1 in 29 (field-coded) gets a PTS and DTS from its PES header. The PTS applies to the first access unit that starts in that packet. The player must work out the times of the other frames from frame durations.
- Field-coded discs have one access unit per field, so 59.94 access units per second.

#### Frame timing

Status: verified on all 5 discs with `umddemux <iso> <dir> -T`.

The SPS timing is `num_units_in_tick = 4004`, `time_scale = 240000` (5005 and 240000 for film with `pic_struct` 0, see [What the PSP refuses](#what-the-psp-refuses)): one field lasts 1/59.94 s, which is 1501.5 ticks at 90 kHz. The SEI `pic_struct` is present on every access unit:

| Coding | `pic_struct` | Fields per access unit |
|---|---|---|
| Film, 3:2 pulldown | 3, 4 (two fields), 5, 6 (three fields), cycling | 2 or 3 |
| Field pictures | 1 (top), 2 (bottom) | 1 |

Picture order count (POC) type 0 increases by 1 per frame (film) or per field (field pictures), and restarts at each IDR. Film discs use B-frames one frame deep; field-coded discs reorder by two fields.

To time an access unit without a PES PTS, take its display-order predecessor (the next lower POC, or the last picture before the IDR) and add that picture's field count times 1501.5 ticks. Of 62,443 PES PTS values on the 5 discs, the chain predicts all but 13 within 1 tick. Each of the 13 is a single PTS that the muxer tied to a neighbouring access unit; the next PTS agrees with the chain again. `src/core/vtiming.c` uses the chain and ignores such outliers.

The SPS always has `frame_mbs_only_flag = 0`. The discs use two coding modes:

| Mode | Discs | Coding | What the player must do |
|---|---|---|---|
| Film | *Men in Black*, *Not Another Teen Movie*, *Zathura* | Frame pictures, `field_pic_flag = 0`, no MBAFF. SEI `pic_struct` 3 to 6 (3:2 pulldown). | Show frames at their PTS. The content is 23.976 fps progressive. |
| Video | *Rhyme and Reason*, *Up in Smoke* | Field pictures (PAFF), `field_pic_flag = 1`. | Decode field pairs and deinterlace. |

The sample aspect ratio is 40:33 (16:9 display) or 10:11 (4:3 display). The player must scale the 720x480 frame to the display aspect ratio.

### Audio (private stream 1, substreams `0x00` to `0x0F`)

The PES payload starts with a 4-byte header: substream ID, `0x00`, and a 2-byte offset. The offset is the position of the first frame that starts in this packet, counted from the end of the 4-byte header. The rest is a stream of ATRAC3plus frames that cross packet boundaries.

Every audio packet has a PTS, which applies to the frame at the offset. Frames follow each other with no gaps: at 48 kHz, each frame adds exactly 3840 ticks.

Each frame is an 8-byte header followed by the frame data:

| Offset | Size | Field |
|---|---|---|
| `0x00` | 2 | Sync `0F D0` |
| `0x02` | 2 | Config: bits 15-13 sample rate index, bits 12-10 channel mode, bits 9-0 frame size |
| `0x04` | 4 | Zero |

The frame data size is `(config & 0x3FF) * 8 + 8` bytes. The sample rate index uses the OMA table (`32000, 44100, 48000, 88200, 96000`).

All tracks seen so far are 48 kHz stereo (index 2, mode 2). Each frame decodes to 2048 samples per channel. Two bit rates appear:

| Config | Frame data size | Bit rate |
|---|---|---|
| `0x4855` | 688 bytes | 129 kbit/s |
| `0x483F` | 512 bytes | 96 kbit/s |

FFmpeg decodes these frames when they are wrapped in an OMA container, so FFmpeg is our reference decoder for tests.

### Subtitles (private stream 1, substreams `0x80` to `0x9F`)

Subtitles are PNG images. FFmpeg reports these substreams as AC-3 with 0 channels, which is wrong.

A subtitle unit starts in a PES packet that has a PTS. The payload of that packet has a 4-byte header (substream ID, `00 00 00`). If the unit continues, it continues in the next packets of the same substream, which have no PTS and a 2-byte header (substream ID, `00`).

| Offset in unit | Size | Field |
|---|---|---|
| `0x00` | 2 | Size of the rest of the unit |
| `0x02` | 4 | Magic `0088` |
| `0x06` | 4 | Display duration (90 kHz) |
| `0x0A` | 2 | Unknown, `0x0010` |
| `0x0C` | 2 | X position in the 720x480 frame |
| `0x0E` | 2 | Y position |
| `0x10` | 2 | Zero |
| `0x12` | | PNG file (4-bit palette with transparency) |

The PTS of the first packet is the time when the subtitle appears.

## `.RCO`

The disc menus: PNG images, widget and animation tables, and a compiled script, in the PSP's RCO resource format. [docs/research/umd-menus.md](../research/umd-menus.md) describes the layout and what the scripts need from the player. The player runs the menus with `src/core/rco.c` and `src/core/vsmx.c`.

## Sources

- [Doom9 forum: Sony PSP UMD disc file structure](https://forum.doom9.org/showthread.php?t=104827)
- [endlessparadigm forum: PLAYLIST.UMD format](https://endlessparadigm.com/forum/showthread.php?tid=13916)
- [Qro's guide to encoding PSP UMD movies: generating the ISO with UMDGen](https://dn721601.ca.archive.org/0/items/qros-guide-to-encoding-psp-custom-umd-movies...image-by-cpf/006.%20Generating%20the%20ISO%20file%20with%20UMDGen.pdf)
- FFmpeg `libavformat/oma.c` for the ATRAC3plus config field layout.
