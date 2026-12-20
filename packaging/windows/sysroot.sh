#!/usr/bin/env bash
# Builds the Windows x64 dependency prefix for the MinGW-w64 GCC (UCRT) cross build. One ABI: MSYS2 UCRT64
# packages (built with GCC 16 against UCRT, like the host x86_64-w64-mingw32-g++) plus our own builds of the
# same minimal FFmpeg and SDL2 codec libraries the AppImage ships (packaging/build_media.sh,
# packaging/build_sdl_extensions.sh). Every file is pinned by SHA-256 in deps.lock.
#
# Usage: packaging/windows/sysroot.sh [--resolve] ROOT
#   ROOT    output prefix, absolute and free of ':' and spaces (pkg-config splits on ':'). A symlink is fine:
#           ln -s "<worktree>/.work/w64" ~/.cache/pusu-w64 && packaging/windows/sysroot.sh ~/.cache/pusu-w64
#           Results: ROOT/cache (downloads), ROOT/ucrt64 (MSYS2), ROOT/pusu (our builds).
#   --resolve  resolve the MSYS2 package closure again with rootless pacman and rewrite the msys2 lines of
#              deps.lock (hashes from the repository database, checked again on download).
#   PUSU_W64_SEED  optional directory with already-downloaded files; used only when the hash matches.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
source_root=$(cd "$here/../.." && pwd)
lock="$here/deps.lock"
resolve=0
if [[ ${1:-} == --resolve ]]; then resolve=1; shift; fi
S=${1:?Pass the output prefix (absolute, no ':' or spaces)}
[[ $S == /* && $S != *[:\ ]* ]] || { echo "ROOT must be absolute and free of ':' and spaces: $S" >&2; exit 2; }
mkdir -p "$S/cache" "$S/build"
export SOURCE_DATE_EPOCH=0
jobs=${PUSU_JOBS:-6}
repo=https://repo.msys2.org/mingw/ucrt64
mirrors=("$repo" https://mirror.msys2.org/mingw/ucrt64 https://mirror.umd.edu/msys2/mingw/ucrt64)
P=mingw-w64-ucrt-x86_64
# Game, importer and in-game updater libraries. No UI toolkit: settings live in the game's own menus.
# Not MSYS2's SDL2: it is sdl2-compat, which loads SDL3.dll at run time; real SDL2 is built below.
PKGS=($P-glew $P-libsquish $P-openssl $P-zlib $P-vulkan-headers $P-vulkan-loader
      $P-libpng $P-libjpeg-turbo $P-libvorbis $P-libogg
      $P-libarchive $P-glib2 $P-msitools $P-gcab $P-curl-winssl $P-json-c)

if (( resolve )); then
    r="$S/resolve"; rm -rf "$r"; mkdir -p "$r/db" "$r/root"
    cat > "$r/pacman.conf" <<CONF
[options]
Architecture = any
SigLevel = Never
[ucrt64]
$(printf 'Server = %s\n' "${mirrors[@]}")
CONF
    pac=(unshare -r pacman --config "$r/pacman.conf" --root "$r/root" --dbpath "$r/db" --noconfirm)
    ok=0
    for _ in 1 2 3 4 5; do "${pac[@]}" -Sy >/dev/null && { ok=1; break; }; sleep 5; done
    (( ok )) || { echo "Cannot synchronize the MSYS2 ucrt64 database" >&2; exit 1; }
    new=$("${pac[@]}" -Sp --print-format "msys2 %h %f $repo/%f" "${PKGS[@]}" | LC_ALL=C sort -k3)
    { grep -v '^msys2 ' "$lock"; printf '%s\n' "$new"; } > "$lock.new"
    mv "$lock.new" "$lock"
    echo "Resolved $(wc -l <<<"$new") MSYS2 packages into $lock"
fi

fetch() { # sha file url
    local sha=$1 file=$2 url=$3 out="$S/cache/$2" base
    if [[ -f $out ]] && sha256sum -c --status <<<"$sha  $out"; then return; fi
    if [[ -n ${PUSU_W64_SEED:-} && -f $PUSU_W64_SEED/$file ]] &&
       sha256sum -c --status <<<"$sha  $PUSU_W64_SEED/$file"; then cp "$PUSU_W64_SEED/$file" "$out"; return; fi
    local urls=("$url")
    if [[ $url == "$repo/"* ]]; then urls=(); for base in "${mirrors[@]}"; do urls+=("$base/$file"); done; fi
    for url in "${urls[@]}"; do
        if curl -fsSL --retry 3 -o "$out.part" "$url" && sha256sum -c --status <<<"$sha  $out.part"; then
            mv "$out.part" "$out"; return
        fi
    done
    rm -f "$out.part"
    echo "Cannot fetch $file with SHA-256 $sha" >&2; exit 1
}
while read -r kind sha file url; do
    [[ -z $kind || $kind == \#* ]] && continue
    fetch "$sha" "$file" "$url"
done < "$lock"

# MSYS2 packages: extract the pinned set fresh whenever the lock changes.
stamp=$(grep '^msys2 ' "$lock" | sha256sum | cut -d' ' -f1)
if [[ $(cat "$S/ucrt64.stamp" 2>/dev/null) != "$stamp" ]]; then
    rm -rf "$S/ucrt64" "$S/pusu"
    while read -r kind sha file url; do
        [[ $kind == msys2 ]] || continue
        # Not the pacman metadata or the host-side pacman hooks under usr/.
        bsdtar -xf "$S/cache/$file" -C "$S" --exclude .PKGINFO --exclude .BUILDINFO --exclude .MTREE \
            --exclude .INSTALL --exclude 'usr/*'
    done < "$lock"
    echo "$stamp" > "$S/ucrt64.stamp"
fi

# Build tools (makensis.exe for the Setup.exe), kept apart from the link prefix.
tools_stamp=$(grep '^tool ' "$lock" | sha256sum | cut -d' ' -f1)
if [[ $(cat "$S/tools.stamp" 2>/dev/null) != "$tools_stamp" ]]; then
    rm -rf "$S/tools"; mkdir -p "$S/tools"
    while read -r kind sha file url; do
        [[ $kind == tool ]] || continue
        bsdtar -xf "$S/cache/$file" -C "$S/tools" --exclude .PKGINFO --exclude .BUILDINFO --exclude .MTREE \
            --exclude .INSTALL --exclude 'usr/*'
    done < "$lock"
    echo "$tools_stamp" > "$S/tools.stamp"
fi

done_stamp() { # name inputs... -> true if already built from these exact inputs
    local name=$1; shift
    [[ $(cat "$S/pusu/.$name.done" 2>/dev/null) == "$(cat "$0" "$@" | sha256sum)" ]]
}
mark_done() { local name=$1; shift; cat "$0" "$@" | sha256sum > "$S/pusu/.$name.done"; }
mkdir -p "$S/pusu"
toolchain="$source_root/cmake/mingw-w64.cmake"

ffmpeg="$S/cache/ffmpeg-6.1.7.tar.xz"
if ! done_stamp ffmpeg "$ffmpeg"; then
    rm -rf "$S/build/ffmpeg-6.1.7"; tar -xf "$ffmpeg" -C "$S/build"
    (
        cd "$S/build/ffmpeg-6.1.7"
        # Same feature set as packaging/build_media.sh; no x86asm (no NASM on the build host).
        ./configure --prefix=/pusu --target-os=mingw32 --arch=x86_64 --enable-cross-compile \
            --cross-prefix=x86_64-w64-mingw32- --pkg-config=false \
            --enable-shared --disable-static --disable-autodetect \
            --disable-gpl --disable-nonfree --disable-network --disable-programs --disable-doc \
            --disable-avdevice --disable-avfilter --disable-everything --enable-zlib --disable-x86asm \
            --enable-demuxer=avi,ogg --enable-parser=mpeg4video,vorbis,mpegaudio \
            --enable-decoder=cinepak,mpeg4,pcm_s16le,vorbis,mp3,mp3float \
            --extra-cflags="-I$S/ucrt64/include -ffile-prefix-map=$S/build=." \
            --extra-ldflags="-L$S/ucrt64/lib -static-libgcc"
        make -j"$jobs"
        make install DESTDIR="$S"
    )
    rm -rf "$S/build/ffmpeg-6.1.7"
    mark_done ffmpeg "$ffmpeg"
fi

cmake_lib() { # name tarball directory options...
    local name=$1 tarball=$2 dir=$3; shift 3
    done_stamp "$name" "$tarball" "$toolchain" && return
    rm -rf "$S/build/$dir" "$S/build/$name"; tar -xzf "$tarball" -C "$S/build"
    cmake -S "$S/build/$dir" -B "$S/build/$name" -G Ninja --toolchain "$toolchain" -DPUSU_W64_ROOT="$S" \
        -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=ON -DCMAKE_INSTALL_PREFIX=/pusu \
        "-DCMAKE_C_FLAGS=-ffile-prefix-map=$S/build=." "$@"
    cmake --build "$S/build/$name" --parallel "$jobs"
    DESTDIR="$S" cmake --install "$S/build/$name"
    rm -rf "$S/build/$dir" "$S/build/$name"
    mark_done "$name" "$tarball" "$toolchain"
}
# Real SDL2 (the AppImage bundles Ubuntu's 2.30.0, which no longer builds against mingw-w64 14 headers:
# XINPUT_CAPABILITIES_EX is redefined; 2.32.10 is the newest SDL2 release and has the fix).
cmake_lib sdl2 "$S/cache/SDL2-2.32.10.tar.gz" SDL2-2.32.10 \
    -DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_TEST=OFF -DSDL_TESTS=OFF
# Same codec selection as packaging/build_sdl_extensions.sh.
cmake_lib sdl2-image "$S/cache/libsdl2-image_2.8.2+dfsg.orig.tar.gz" SDL2_image-2.8.2 \
    -DSDL2IMAGE_{VENDORED,SAMPLES,DEPS_SHARED,BACKEND_STB,BACKEND_WIC}=OFF \
    -DSDL2IMAGE_{TGA,JPG,PNG,PNG_SAVE}=ON \
    -DSDL2IMAGE_{BMP,GIF,LBM,PCX,PNM,QOI,SVG,XCF,XPM,XV,JPG_SAVE,AVIF,JXL,TIF,WEBP}=OFF
cmake_lib sdl2-mixer "$S/cache/libsdl2-mixer_2.8.0+dfsg.orig.tar.gz" SDL2_mixer-2.8.0 \
    -DSDL2MIXER_{VENDORED,SAMPLES,DEPS_SHARED}=OFF \
    -DSDL2MIXER_WAVE=ON -DSDL2MIXER_VORBIS=VORBISFILE \
    -DSDL2MIXER_{CMD,FLAC,MOD,MP3,MIDI,OPUS,WAVPACK}=OFF
echo "Windows prefix ready: $S"
