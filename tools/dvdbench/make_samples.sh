#!/bin/sh
# Makes two DVD-like test streams from a UMD disc, for dvdbench:
#   film.vob        MPEG-2 720x480 29.97 progressive, 4 to 7 Mbit/s, AC-3 5.1 448 kbit/s
#   interlaced.vob  the same, field coded, with film grain to push it to about 9.6 Mbit/s,
#                   near the DVD maximum (the worst case for the decoder)
# Both start 60 s into the title: the opening of a film is often dark titles at well under
# 1 Mbit/s, which measures nothing. dvdbench reads the first 30 s of each file.
# Real DVD VOBs are better; copy any you have next to these.
#   tools/dvdbench/make_samples.sh umd/Blade_PT.ISO 7 build/dvdbench/samples
set -e
iso=${1:?usage: make_samples.sh <umd iso> <title> <outdir>}
title=${2:?title number}
out=${3:?output folder}
here=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$out/demux"
"$here/../../build/host/umddemux" "$iso" "$out/demux" -t "$title" -n 150 > /dev/null

common="-c:v mpeg2video -s 720x480 -aspect 16:9 -r 30000/1001 -g 15 -bf 2
        -maxrate 9800k -bufsize 1835k -pix_fmt yuv420p
        -c:a ac3 -b:a 448k -ac 6 -ar 48000 -f dvd -muxrate 10080000 -packetsize 2048"
in="-i $out/demux/video.264 -i $out/demux/audio_00.oma -map 0:v -map 1:a -ss 60 -t 90"

# shellcheck disable=SC2086
ffmpeg -v fatal -y $in $common -b:v 6500k "$out/film.vob"
# shellcheck disable=SC2086
ffmpeg -v fatal -y $in -vf noise=alls=6:allf=t $common -b:v 9000k -flags +ilme+ildct -top 1 \
    "$out/interlaced.vob"
# Video bit rate of the first 30 s, the part dvdbench reads (the file size includes audio).
for f in "$out"/*.vob; do
    ffprobe -v error -select_streams v -show_entries packet=pts_time,size -of csv=p=0 "$f" |
        awk -F, -v f="$f" '$1 < 30 { s += $2 } END { printf "%s: %d kbit/s video\n", f, s * 8 / 30 / 1000 }'
done
