#!/usr/bin/env python3
"""Stage the public Ubuntu 24.04 libraries, or verify an extracted/installed runtime."""
import argparse
import hashlib
import json
import os
import shutil
import tarfile
import tempfile
from email.parser import Parser
from pathlib import Path

from build_appimage import BINARIES, digest, elf_arch, run, validate_name
from license_bundle import bundle_licenses

HERE = Path(__file__).resolve().parent
# Keep the system GTK/GLib, audio/display backends, TLS and GPU driver stack together.
# Select the game-specific ABI, not the build host's entire transitive library tree.
NOBLE = {
    'msitools': ('LGPL-2.1-or-later', 'libmsi-1.0.so.0'),
    'gcab': ('LGPL-2.1-or-later', 'libgcab-1.0.so.0'),
    'libgsf': ('LGPL-2.1-only', 'libgsf-1.so.114'),
    'libxml2': ('MIT', 'libxml2.so.2'),
    'icu': ('Unicode-3.0 AND MIT', 'libicuuc.so.74', 'libicudata.so.74'),
    'glew': ('BSD-3-Clause', 'libGLEW.so.2.2'),
    'libsquish': ('MIT', 'libsquish.so.0'),
    'libsdl2': ('Zlib', 'libSDL2-2.0.so.0'),
    'libogg': ('BSD-3-Clause', 'libogg.so.0'),
    'libvorbis': ('BSD-3-Clause', 'libvorbis.so.0', 'libvorbisfile.so.3'),
    'libjpeg-turbo': ('IJG AND BSD-3-Clause AND Zlib', 'libjpeg.so.8'),
}
BUILT = {
    'libsdl2-image': ('Zlib AND HPND', 'libSDL2_image-2.0.so.0'),
    'libsdl2-mixer': ('Zlib', 'libSDL2_mixer-2.0.so.0'),
    'ffmpeg': ('LGPL-2.1-or-later AND IJG', 'libavcodec.so.60', 'libavformat.so.60',
               'libavutil.so.58', 'libswresample.so.4', 'libswscale.so.7'),
}
LIBRARIES = NOBLE | BUILT
NAMES = {name for _, *names in LIBRARIES.values() for name in names}


def verify(root, installed=False):
    lib = root / 'lib'
    if {path.name for path in lib.iterdir()} != NAMES:
        raise ValueError(f'Unexpected library inventory in {lib}')
    manifest = json.loads((root / 'share/pusu/manifest.json').read_text())
    if {item['packaged'] for item in manifest['libraries']} != {'usr/lib/' + name for name in NAMES}:
        raise ValueError('Incomplete staged library manifest')
    for item in manifest['libraries']:
        path = lib / validate_name(Path(item['packaged']).name)
        if path.is_symlink() or digest(path) != item['staged_sha256']:
            raise ValueError(f'Changed library: {path}')
    loaded = set()
    binaries = [root / 'bin' / name for name in BINARIES if not installed or name != 'pusu-installer']
    # An installation runs only the game: the disc readers only the installer links are installed
    # with the runtime but loaded by nothing there. Check that they resolve locally themselves.
    unloaded = {'libmsi-1.0.so.0', 'libgcab-1.0.so.0'} if installed else set()
    # A system libarchive may load its own libxml2 and ICU before libgsf. Check
    # libgsf's independent lookup too, for hosts that use a newer XML ABI.
    for path in [*binaries, lib / 'libgsf-1.so.114', *(lib / name for name in sorted(unloaded))]:
        linkage = run('ldd', '-r', path)
        if 'not found' in linkage or 'undefined symbol:' in linkage:
            raise ValueError(f'Unresolved symbols in {path}: {linkage}')
        for line in linkage.splitlines():
            soname, _, location = line.strip().partition(' => ')
            if soname in NAMES and (lib / soname).samefile(location.rsplit(' (', 1)[0]):
                loaded.add(soname)
    if missing := NAMES - loaded - unloaded:
        raise ValueError(f'Bundled libraries not resolved locally: {sorted(missing)}')
    print(f'Checked {len(loaded)} local libraries in {root}')


def noble_sources(upstream):
    # Use the same authenticated deb-src indexes as the binary build environment.
    wanted = {}
    for package, (_, *names) in NOBLE.items():
        notices = set()
        for name in names:
            lib = (Path('/usr/lib/x86_64-linux-gnu') / name).resolve(strict=True)
            owner, = run('dpkg-query', '-S', lib).splitlines()
            binary, path = owner.rsplit(': ', 1)
            src, version = run('dpkg-query', '-W', '-f=${source:Package}\t${source:Version}', binary).split('\t')
            if path != str(lib) or src != package:
                raise ValueError(f'Unexpected package owner: {lib}')
            notice = Path('/usr/share/doc') / binary.split(':')[0] / 'copyright'
            # Slim images prune unrelated documentation. Check both shipped files
            # against dpkg's own inventory, not the presence of every man page.
            sums = run('dpkg-query', '--control-show', binary, 'md5sums')
            for item in (lib, notice):
                with item.open('rb') as stream:
                    checksum = hashlib.file_digest(stream, 'md5').hexdigest()
                if f'{checksum}  {item.relative_to("/")}' not in sums.splitlines():
                    raise ValueError(f'Unverified Ubuntu package file: {item}')
            notices.add(notice)
            if wanted.setdefault(package, (version, notices))[0] != version:
                raise ValueError(f'Mixed package versions: {package}')
    result = {}
    for block in run('apt-cache', 'showsrc', '--only-source', *wanted).split('\n\n'):
        entry = Parser().parsestr(block)
        package = entry['Package']
        if package not in wanted or entry['Version'] != wanted[package][0]:
            continue
        files = []
        for row in entry['Checksums-Sha256'].strip().splitlines():
            checksum, size, name = row.split()
            path = upstream / package / validate_name(name)
            if path.stat().st_size != int(size) or digest(path) != checksum:
                raise ValueError(f'Source does not match APT index: {name}')
            files.append(path)
        archive, = (f for f in files if '.orig.tar.' in f.name and f.suffix != '.asc')
        recipe, = (f for f in files if '.debian.tar.' in f.name)
        dsc, = (f for f in files if f.suffix == '.dsc')
        version, notices = wanted[package]
        result[package] = (version, archive, recipe, [dsc], sorted(notices))
    if missing := wanted.keys() - result.keys():
        raise ValueError(f'No corresponding Ubuntu sources: {sorted(missing)}')
    return result


def build_sources(upstream, media):
    recipe = HERE / 'build_media.sh'
    sources = {
        'ffmpeg': ('6.1.7', upstream / 'ffmpeg/ffmpeg-6.1.7.tar.xz', recipe,
                   [media / f for f in ('config.mak', 'config.h', 'config_components.h')],
                   [media / f for f in ('LICENSE.md', 'COPYING.LGPLv2.1', 'jfdctfst.c',
                                        'jfdctint_template.c', 'jrevdct.c')]),
    }
    for ext, version in [('image', '2.8.2+dfsg'), ('mixer', '2.8.0+dfsg')]:
        name = 'libsdl2-' + ext
        archive = upstream / name / f'{name}_{version}.orig.tar.gz'
        copyright_file = Path('/usr/share/doc') / f'{name}-2.0-0/copyright'
        sources[name] = (version, archive, HERE / 'build_sdl_extensions.sh', [], [copyright_file])
    return sources


def stage(root, upstream, media, work):
    sources = noble_sources(upstream) | build_sources(upstream, media)
    packages = []
    records = []
    lib = root / 'lib'
    lib.mkdir(exist_ok=True)
    if any(lib.iterdir()):
        raise ValueError(f'Expected an empty {lib}')
    # pkg-config can prepend /usr/local/lib to a binary's RUNPATH.
    # Finalize the executables before generating the game activity marker.
    for name in BINARIES:
        run('patchelf', '--set-rpath', '$ORIGIN/../lib', root / 'bin' / name)

    def asset(path):
        return {'path': os.path.relpath(path, work), 'sha256': digest(path)}

    for package, (license_id, *names) in LIBRARIES.items():
        version, archive, recipe, materials, notices = sources[package]
        if package == 'icu':
            # The 74.2 orig tarball contains a dangling link to ../LICENSE.
            notice = upstream / 'icu/LICENSE-74.2'
            if digest(notice) != '17510cf7a58b4879b887ec05a45d72cf1b73544dd9ec7e72f20110ed104229ee':
                raise ValueError('ICU release-74-2 notice mismatch')
            notices.append(notice)
        extra_notice = {
            'libsdl2-image': 'SDL2_image-2.8.2/LICENSE.txt',
            'libsdl2-mixer': 'SDL2_mixer-2.8.0/LICENSE.txt',
        }.get(package)
        if extra_notice:
            notice = work / (package + '-LICENSE.txt')
            with tarfile.open(archive) as source:
                notice.write_bytes(source.extractfile(extra_notice).read())
            notices.append(notice)
        built = package in BUILT
        directory = media if built else Path('/usr/lib/x86_64-linux-gnu')
        files = []
        hashes = []
        for name in names:
            original = (directory / name).resolve(strict=True)
            elf_arch(original)
            if run('patchelf', '--print-soname', original) != name:
                raise ValueError(f'Incorrect ABI for {original}')
            target = lib / name
            shutil.copyfile(original, target)
            run('patchelf', '--set-rpath', '$ORIGIN', target)
            files.append(os.path.relpath(original, work))
            hashes.append(digest(original))
            records.append({'source': str(original), 'packaged': 'usr/lib/' + name,
                            'sha256': hashes[-1], 'staged_sha256': digest(target)})
        packages.append({
            'package': package, 'version': version, 'licenses': [license_id], 'files': files,
            'origin': 'Built from ' + archive.name if built else 'Ubuntu 24.04: ' + package,
            'notices': [asset(path) for path in notices],
            'source': {'archives': [asset(archive)], 'recipe': asset(recipe),
                       'build_materials': [asset(path) for path in materials], 'corresponding_to': hashes},
        })
    provenance = work / 'provenance.json'
    provenance.write_text(json.dumps({'version': 1, 'packages': packages}))
    licenses = root / 'share/licenses/libraries'
    delivered = bundle_licenses(records, provenance, licenses, strict=True, portable=True)
    for record in records:
        record['source'] = Path(record['source']).name
    (licenses / 'REPLACING.txt').write_text(
        'This software is based in part on the work of the Independent JPEG Group.\n'
        'Pusu uses FFmpeg and other shared libraries under the LGPL. Their sources, terms,\n'
        'notices and build materials are in the package directories here. Remove the numeric\n'
        'prefixes when reconstructing source filenames. Ubuntu packages include the .dsc and\n'
        'Debian build rules; use dpkg-source -x and dpkg-buildpackage on Ubuntu 24.04.\n'
        'The media scripts take an upstream directory (one subdirectory per package) and a\n'
        'new output path. Put both scripts together. Only ELF lookup paths were adjusted\n'
        'after building (patchelf --set-rpath \'$ORIGIN\'). You may modify and replace LGPL\n'
        'libraries for your use and reverse engineer for debugging those modifications.\n'
        'Use the same ABI and filename in the installed lib directory, or extract the AppImage\n'
        'with --appimage-extract and use usr/lib and AppRun. Keep an unmodified copy for updates.\n')
    share = root / 'share/pusu'
    manifest = {'format': 1, 'architecture': 'x86_64', 'distribution_policy': 'strict-dependency-provenance',
                'libraries': records, 'packages': delivered, 'license_root': 'usr/share/licenses/libraries',
                'enhanced_ui_sha256': json.loads((share / 'enhanced-ui-sha256.json').read_text())}
    (share / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('root', type=Path, help='AppDir/usr or installed runtime directory')
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument('--stage', nargs=2, type=Path, metavar=('UPSTREAM', 'MEDIA_BUILD'))
    action.add_argument('--verify', action='store_true')
    action.add_argument('--installed', action='store_true')
    args = parser.parse_args()
    if args.stage:
        with tempfile.TemporaryDirectory() as directory:
            stage(args.root, *args.stage, Path(directory))
    verify(args.root, args.installed)
