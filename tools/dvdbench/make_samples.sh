#!/bin/sh
# Makes two DVD-like test streams from a UMD disc, for dvdbench:
#   film.vob        MPEG-2 720x480 29.97 progressive, about 5 Mbit/s, AC-3 5.1 448 kbit/s
#   interlaced.vob  the same, field coded, with film grain to push it to about 9.6 Mbit/s,
#                   near the DVD maximum (the worst case for the decoder)
# Real DVD VOBs are better; copy any you have next to these.
#   tools/dvdbench/make_samples.sh umd/Blade_PT.ISO 7 build/dvdbench/samples
set -e
iso=${1:?usage: make_samples.sh <umd iso> <title> <outdir>}
title=${2:?title number}
out=${3:?output folder}
here=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$out/demux"
"$here/../../build/host/umddemux" "$iso" "$out/demux" -t "$title" -n 90 > /dev/null

common="-c:v mpeg2video -s 720x480 -aspect 16:9 -r 30000/1001 -g 15 -bf 2
        -maxrate 9800k -bufsize 1835k -pix_fmt yuv420p
        -c:a ac3 -b:a 448k -ac 6 -ar 48000 -f dvd -muxrate 10080000 -packetsize 2048"
in="-i $out/demux/video.264 -i $out/demux/audio_00.oma -map 0:v -map 1:a -t 90"

# shellcheck disable=SC2086
ffmpeg -v fatal -y $in $common -b:v 6500k "$out/film.vob"
# shellcheck disable=SC2086
ffmpeg -v fatal -y $in -vf noise=alls=6:allf=t $common -b:v 9000k -flags +ilme+ildct -top 1 \
    "$out/interlaced.vob"
for f in "$out"/*.vob; do
    echo "$f: $(( $(wc -c < "$f") * 8 / 90 / 1000 )) kbit/s"
done
