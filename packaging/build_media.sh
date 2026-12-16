#!/usr/bin/env bash
# Run in an offline Ubuntu 24.04 build environment. Install only replaceable DSOs.
set -euo pipefail
src=$(realpath "${1:?Pass upstream source directory}")
out=$(realpath -m "${2:?Pass new output directory}")
mkdir "$out"
export SOURCE_DATE_EPOCH=${SOURCE_DATE_EPOCH:-0}
(
    cd "$src"
    sha256sum -c - <<'EOF'
bda602e66efa78163a8c6d3280b984f75e680d6fe4d521761fa8d72c816e2e08  ffmpeg/ffmpeg-6.1.7.tar.xz
9c75cf16330322c217dedd2e0609f1124f1b54b8633e763467b4684d0f4334a3  sdl3/SDL3-3.4.18.tar.gz
EOF
)
bash "$(dirname "$0")/build_sdl_extensions.sh" "$src" "$out"
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
cd "$work"
tar -xf "$src/sdl3/SDL3-3.4.18.tar.gz"
cmake -S SDL3-3.4.18 -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF -DSDL_STATIC=OFF -DSDL_SHARED=ON \
    -DSDL_X11=ON -DSDL_WAYLAND=ON -DCMAKE_SKIP_RPATH=ON "-DCMAKE_C_FLAGS=-ffile-prefix-map=$work=."
cmake --build build --target SDL3-shared --parallel 6
install -m 755 build/libSDL3.so.0 "$out/"
cp SDL3-3.4.18/LICENSE.txt "$out/SDL3-LICENSE.txt"

tar -xf "$src/ffmpeg/ffmpeg-6.1.7.tar.xz"
cd ffmpeg-6.1.7
# Media reads AVI and Ogg from memory. Don't pull in host codec plugins or networking.
./configure --prefix=/usr --cc="${CC:-gcc}" --cxx="${CXX:-g++}" \
    --enable-shared --disable-static --disable-autodetect \
    --disable-gpl --disable-nonfree --disable-network --disable-programs --disable-doc \
    --disable-avdevice --disable-avfilter --disable-everything --enable-zlib \
    --enable-demuxer=avi,ogg --enable-parser=mpeg4video,vorbis,mpegaudio \
    --enable-decoder=cinepak,mpeg4,pcm_s16le,vorbis,mp3,mp3float
make -j6
for lib in avcodec.so.60 avformat.so.60 avutil.so.58 swscale.so.7 swresample.so.4; do
    install -m 755 "lib${lib%%.*}/lib$lib" "$out/"
done
cp LICENSE.md COPYING.LGPLv2.1 libavcodec/{jfdctfst.c,jfdctint_template.c,jrevdct.c} "$out/"
cp ffbuild/config.mak config.h config_components.h "$out/"
