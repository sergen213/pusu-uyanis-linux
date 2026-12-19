#!/usr/bin/env bash
# Windows release artifacts from one git commit, built in the pinned toolchain container (Containerfile):
#   Pusu-Windows-VERSION-x64.zip           portable tree; also the in-game update payload (same GitHub release as
#                                          the AppImage, tag vVERSION-linux)
#   Pusu-Setup-VERSION-x64.exe             NSIS wrapper around the setup wizard (setup.nsi)
#   Pusu-Windows-VERSION-sources.tar       source companion: project source, LGPL library sources, recipes
#   SHA256SUMS-windows
# No game data and no private art: the package holds the program, its libraries, licences and the public setup art
# (packaging/art). The approved Enhanced UI pack is added only with --enhanced-ui DIR (checked by its manifest hash).
#
# Usage: packaging/windows/release.sh [--commit REV] [--out DIR] [--enhanced-ui DIR] [--jolt ARCHIVE] [--dxc DIR]
#   --commit       default HEAD; the tree is taken with `git archive`, so uncommitted changes never enter.
#   --out          default .work/windows-release/VERSION-SHORTREV
#   --only build|setup  run only the container build, or only the Setup.exe/checksum step on an existing --out
#   --jolt/--dxc   inputs that are not in git: Jolt Physics 5.3.0 archive (hash-checked against cmake/Jolt.cmake)
#                  and the DXC compiler for the FSR shaders.
# Needs docker (or podman), wine (only to run the pinned makensis.exe) and the download cache of
# sysroot.sh (PUSU_W64_CACHE, default ~/.cache/pusu-w64/cache); the container build itself runs offline.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && git rev-parse --show-toplevel)
# Machine-local inputs live in the main checkout's .work (also when run from a worktree).
main=$(cd "$repo" && cd "$(git rev-parse --git-common-dir)/.." && pwd)
commit=HEAD out='' enhanced='' jolt='' dxc='' only=''
while (($#)); do
    case $1 in
        --commit) commit=$2; shift 2;;
        --out) out=$2; shift 2;;
        --enhanced-ui) enhanced=$2; shift 2;;
        --jolt) jolt=$2; shift 2;;
        --dxc) dxc=$2; shift 2;;
        --only) only=$2; shift 2;;
        *) echo "unknown option $1" >&2; exit 2;;
    esac
done
rev=$(git -C "$repo" rev-parse --verify "$commit^{commit}")
version=$(git -C "$repo" show "$rev:CMakeLists.txt" | sed -n 's/^project(pusu_linux VERSION \([0-9.]*\).*/\1/p')
[[ $version =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || { echo "cannot read the version at $rev" >&2; exit 1; }
out=$(realpath -m "${out:-$repo/.work/windows-release/$version-${rev:0:10}}")
jolt=$(realpath "${jolt:-$main/.work/v020.RfS62V/jolt/JoltPhysics-5.3.0.tar.gz}")
dxc=$(realpath "${dxc:-$main/.work/parity-1214/fsr-sdk/dxc}")
cache=$(realpath "${PUSU_W64_CACHE:-$HOME/.cache/pusu-w64/cache}")
engine=$(command -v docker || command -v podman)
image=pusu-w64-toolchain:20261218
jolt_sha=$(git -C "$repo" show "$rev:cmake/Jolt.cmake" | grep -o '[0-9a-f]\{64\}' | head -1)
sha256sum -c --status <<<"$jolt_sha  $jolt" || { echo "Jolt archive does not match cmake/Jolt.cmake" >&2; exit 1; }
[[ -x $dxc/bin/dxc ]] || { echo "no dxc in $dxc" >&2; exit 1; }
if [[ -n $enhanced ]]; then
    enhanced=$(realpath "$enhanced")
    # The approved 300-file pack of the Linux release (.work/seam.AdATSs/pack): SHA-256 of its sorted file list.
    want=78779a3d45d5aaff097ae44dd6d0b4f067cddbee00f558e0ce5e3c0f832d27db
    got=$(cd "$enhanced" && find . -type f -print0 | LC_ALL=C sort -z | xargs -0 sha256sum | sha256sum | cut -d' ' -f1)
    [[ $got == "$want" ]] || { echo "Enhanced UI pack manifest $got is not the approved $want" >&2; exit 1; }
fi

echo "Pusu $version for Windows from $rev -> $out"
if [[ $only != setup ]]; then
rm -rf "$out"; mkdir -p "$out/src" "$out/w64" "$out/build" "$out/dist"
git -C "$repo" archive --format=tar.gz --prefix="pusu-$version/" -o "$out/dist/pusu-source-$version.tar.gz" "$rev"
tar -xzf "$out/dist/pusu-source-$version.tar.gz" -C "$out/src" --strip-components=1

"$engine" image inspect "$image" >/dev/null 2>&1 || "$engine" build -t "$image" -f "$out/src/packaging/windows/Containerfile" "$out/src/packaging/windows"
mounts=(--mount "type=bind,src=$out/src,dst=/src,readonly" --mount "type=bind,src=$out/w64,dst=/w64"
        --mount "type=bind,src=$out/build,dst=/build" --mount "type=bind,src=$out/dist,dst=/dist"
        --mount "type=bind,src=$cache,dst=/seed,readonly" --mount "type=bind,src=$dxc,dst=/opt/dxc,readonly"
        --mount "type=bind,src=$jolt,dst=/opt/jolt/$(basename "$jolt"),readonly")
[[ -n $enhanced ]] && mounts+=(--mount "type=bind,src=$enhanced,dst=/opt/enhanced-ui,readonly")
"$engine" run --rm --network=none --user "$(id -u):$(id -g)" -e HOME=/tmp -e PUSU_JOBS="${PUSU_JOBS:-6}" "${mounts[@]}" "$image" \
    bash -euo pipefail -c '
        PUSU_W64_SEED=/seed /src/packaging/windows/sysroot.sh /w64
        cmake -S /src -B /build -G Ninja --toolchain /src/cmake/mingw-w64.cmake -DPUSU_W64_ROOT=/w64 \
            -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF -DPUSU_FSR3=ON -DPUSU_DXC=/opt/dxc/bin/dxc \
            -DPUSU_GLSLANG=/usr/bin/glslangValidator -DPUSU_JOLT_ARCHIVE=/opt/jolt/'"$(basename "$jolt")"' \
            -DPUSU_SOURCE_COMMIT='"$rev"'
        ninja -C /build -j"$PUSU_JOBS" pusu-game pusu-installer pusu_activity_lock_marker
        python3 -B /src/packaging/windows/make_zip.py /build /w64 /dist --version '"$version"' '"${enhanced:+--enhanced-ui /opt/enhanced-ui}"'
        python3 -B /src/packaging/windows/notices.py /dist/stage/Pusu-Windows-'"$version"'-x64 /w64 \
            --sources /dist/Pusu-Windows-'"$version"'-sources.tar --project-archive /dist/pusu-source-'"$version"'.tar.gz \
            --jolt-archive /opt/jolt/'"$(basename "$jolt")"'
        magick /src/packaging/art/pusu.png -background none -define icon:auto-resize=256,64,48,32,24,16 /dist/pusu.ico
    '
fi
[[ $only == build ]] && { echo "Container build done in $out/dist (Setup.exe not built: --only build)"; exit 0; }

# Setup.exe: the pinned MSYS2 makensis.exe (deps.lock "tool") under Wine, in a private prefix that has no links
# into the real home and never registers file associations or menu entries. Wine paths cannot hold ':', so the
# release folder is reached through a colon-free link.
link=$(mktemp -u "${XDG_RUNTIME_DIR:-/tmp}/pusu-release-XXXXXX")
ln -s "$out" "$link"
export WINEPREFIX="$link/wine" WINEDEBUG=-all WINEDLLOVERRIDES='mscoree,mshtml=;winemenubuilder.exe=d;winebus.sys=d'
cleanup() { wineserver -k 2>/dev/null || true; rm -f "$link"; }
trap cleanup EXIT
wineboot -i >/dev/null 2>&1; wineserver -w
find "$WINEPREFIX" -lname "$HOME*" -print0 | while IFS= read -r -d '' l; do rm "$l"; mkdir -p "$l"; done
if find "$WINEPREFIX" -lname "$HOME*" | grep -q .; then echo "Wine prefix links into the home folder" >&2; exit 1; fi
z() { echo "Z:$(tr / '\\' <<<"$1")"; }
stage="$link/dist/stage/Pusu-Windows-$version-x64"
# NSIS stores file times: give the staged tree the fixed release time so the Setup.exe is reproducible too.
find "$out/dist/stage" -exec touch -h -d @1767225600 {} +
wine "$out/w64/tools/ucrt64/bin/makensis.exe" -V2 -INPUTCHARSET UTF8 "-DVERSION=$version" "-DSTAGE=$(z "$stage")" \
    "-DICON=$(z "$link/dist/pusu.ico")" "-DOUTFILE=$(z "$link/dist")\\Pusu-Setup-$version-x64.exe" \
    "$(z "$link/src/packaging/windows/setup.nsi")"
wineserver -w

cd "$out/dist"
files=("Pusu-Windows-$version-x64.zip" "Pusu-Setup-$version-x64.exe" "Pusu-Windows-$version-sources.tar")
for f in "${files[@]}"; do [[ -s $f ]] || { echo "missing $f" >&2; exit 1; }; done
sha256sum "${files[@]}" > SHA256SUMS-windows
cat SHA256SUMS-windows
echo "Release files in $out/dist (commit $rev)"
