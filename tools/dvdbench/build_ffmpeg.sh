#!/bin/sh
# Cross-compiles a small FFmpeg for the Vita: the MPEG-2 video and AC-3 decoders, the
# MPEG-PS demuxer and the file protocol, with NEON and pthreads. Only dvdbench links it;
# the player itself links no media library. The raw mpegvideo demuxer is needed too: the
# MPEG-PS demuxer finds the video codec with its probe. The VitaSDK `ffmpeg` package has no MPEG-2
# decoder, which is why this script exists.
#   tools/dvdbench/build_ffmpeg.sh        -> build/dvdbench/ffmpeg/{include,lib}
set -e
VER=7.1
here=$(cd "$(dirname "$0")" && pwd)
top=$here/../..
out=$top/build/dvdbench
export VITASDK=${VITASDK:-$HOME/vitasdk}
export PATH=$VITASDK/bin:$PATH

mkdir -p "$out/src" "$out/obj"
if [ ! -d "$out/src/ffmpeg-$VER" ]; then
    curl -sSL -o "$out/src/ffmpeg-$VER.tar.xz" "https://ffmpeg.org/releases/ffmpeg-$VER.tar.xz"
    tar -xf "$out/src/ffmpeg-$VER.tar.xz" -C "$out/src"
fi

cd "$out/obj"
"$out/src/ffmpeg-$VER/configure" --prefix="$out/ffmpeg" \
    --enable-cross-compile --cross-prefix=arm-vita-eabi- --target-os=none \
    --arch=arm --cpu=cortex-a9 --enable-neon --disable-runtime-cpudetect \
    --disable-everything --disable-programs --disable-doc --disable-network --disable-debug \
    --enable-static --disable-shared --enable-pthreads \
    --disable-iconv --disable-zlib --disable-bzlib --disable-lzma \
    --disable-avdevice --disable-avfilter --disable-swscale --disable-swresample \
    --enable-decoder=mpeg2video,ac3 --enable-parser=mpegvideo,ac3 \
    --enable-demuxer=mpegps,mpegvideo --enable-protocol=file \
    --extra-cflags="-O3 -mfpu=neon -mfloat-abi=hard -ffast-math -Wno-incompatible-pointer-types" \
    > configure.log
make -j8 > make.log 2>&1
make install > /dev/null
echo "FFmpeg $VER for the Vita: $out/ffmpeg"
