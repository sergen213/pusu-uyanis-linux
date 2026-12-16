#!/usr/bin/env bash
# Build only the SDL2 codecs used by Pusu from Ubuntu 24.04 source archives.
set -euo pipefail
if (( $# != 2 )); then
    echo "Usage: $0 UPSTREAM_DIR OUTPUT_DIR" >&2
    exit 2
fi

export SOURCE_DATE_EPOCH=${SOURCE_DATE_EPOCH:-0}
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
(
    cd "$1"
    image=libsdl2-image/libsdl2-image_2.8.2+dfsg.orig.tar.gz
    mixer=libsdl2-mixer/libsdl2-mixer_2.8.0+dfsg.orig.tar.gz
    sha256sum -c - <<EOF
8f9058eda5d74235d98a96be0cdf64576063fb2eafa59eae1fdb1ed44ed4d171  $image
3832013fd7e43473fb5e21016cee50036162d5e72323f33537109a0e0b1fd3ba  $mixer
EOF
    tar -xzf "$image" -C "$tmp"
    tar -xzf "$mixer" -C "$tmp"
)

# DEPS_SHARED controls SDL_LoadObject, not whether the codecs are shared libraries.
common=(-G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=ON -DCMAKE_SKIP_RPATH=ON
        "-DCMAKE_C_FLAGS=-ffile-prefix-map=$tmp=.")
cmake -S "$tmp/SDL2_image-2.8.2" -B "$tmp/image" "${common[@]}" \
    -DSDL2IMAGE_{VENDORED,SAMPLES,DEPS_SHARED,BACKEND_STB}=OFF \
    -DSDL2IMAGE_{TGA,JPG,PNG,PNG_SAVE}=ON \
    -DSDL2IMAGE_{BMP,GIF,LBM,PCX,PNM,QOI,SVG,XCF,XPM,XV,JPG_SAVE}=OFF
cmake -S "$tmp/SDL2_mixer-2.8.0" -B "$tmp/mixer" "${common[@]}" \
    -DSDL2MIXER_{VENDORED,SAMPLES,DEPS_SHARED}=OFF \
    -DSDL2MIXER_WAVE=ON -DSDL2MIXER_VORBIS=VORBISFILE \
    -DSDL2MIXER_{CMD,FLAC,MOD,MP3,MIDI,OPUS,WAVPACK}=OFF

cmake --build "$tmp/image" --target SDL2_image --parallel 4
cmake --build "$tmp/mixer" --target SDL2_mixer --parallel 4
mkdir -p -- "$2"
for ext in image mixer; do
    lib=libSDL2_$ext-2.0.so.0
    install -m 755 "$tmp/$ext/$lib" "$2/$lib"
    touch -d "@$SOURCE_DATE_EPOCH" "$2/$lib"
done
