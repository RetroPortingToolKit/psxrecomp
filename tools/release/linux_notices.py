"""Notices for the third-party code a Linux AppImage payload carries.

The Windows collector attributes MinGW DLLs and the static CRT to MSYS2
packages. A Linux runtime carries the same statically compiled third-party
source the Windows executable does (Dear ImGui, stb, tinyfiledialogs, font8x8,
...), found by the same reviewed catalog (licenses/static/SOURCES.json), plus
SDL when it is linked statically. Libraries the payload ships as files, such as
those of a frozen Python helper, are attributed to the package they came from
(shared_libraries.py). glibc, libstdc++, libGL and zlib used from the host need
no copy.
"""
from __future__ import annotations

from pathlib import Path
import re
import shutil

from .shared_libraries import collect_shared_libraries, read_elf
from .windows_notices import (STATIC_LIBRARIES, digest, static_library_evidence,
                              static_third_party)

# Toolchain libraries an ELF may otherwise carry. Linked dynamically they are
# host libraries; linked statically they need an attributed licence text.
_NEEDED_SONAMES = {
    'SDL2': ('libSDL2',), 'SDL3': ('libSDL3',), 'zlib': ('libz.',),
    'winpthreads': (), 'libstdc++': ('libstdc++.',), 'libgomp': ('libgomp.',),
    'libquadmath': ('libquadmath.',), 'libatomic': ('libatomic.',),
}


def sdl_licence(build_dir, cache):
    """The SDL licence text of the SDL the runtime build linked."""
    candidates = []
    for key in ('SDL3_DIR', 'SDL2_DIR'):
        value = cache.get(key)
        if value and not value.endswith('-NOTFOUND'):
            path = Path(value)
            # <prefix>/lib[64]/cmake/SDL3 -> <prefix>/share/licenses/SDL3/LICENSE.txt
            for prefix in path.parents:
                if prefix.name in ('lib', 'lib64'):
                    candidates.append(prefix.parent / 'share/licenses' / key[:4] / 'LICENSE.txt')
                    break
            candidates.append(path / 'LICENSE.txt')
    deps = Path(cache.get('FETCHCONTENT_BASE_DIR') or Path(build_dir) / '_deps')
    candidates += [deps / 'sdl3-src/LICENSE.txt', deps / 'sdl2-src/LICENSE.txt']
    for candidate in candidates:
        if candidate.is_file() and not candidate.is_symlink():
            return candidate
    return None


def sdl_version(build_dir, cache):
    """The version of the SDL the runtime build linked, from its CMake package."""
    deps = Path(cache.get('FETCHCONTENT_BASE_DIR') or Path(build_dir) / '_deps')
    for major in ('3', '2'):
        prefix = cache.get(f'SDL{major}_DIR')
        for folder in (Path(prefix) if prefix else None, deps / f'sdl{major}-build'):
            for name in (f'SDL{major}ConfigVersion.cmake', f'sdl{major}-config-version.cmake'):
                if folder is not None and (folder / name).is_file():
                    found = re.search(r'^set\(PACKAGE_VERSION "([^"]+)"\)',
                                      (folder / name).read_text(encoding='utf-8'), re.MULTILINE)
                    if found:
                        return found[1]
    return None


def collect_linux_notices(stage: Path, build_dir: Path, cache: dict, *, sdl_backends=None,
                          vendor_hashes=(), built_libraries=None):
    """Copy every required notice into licenses/linux; fail on unattributed code."""
    output = stage / 'licenses/linux'
    attributed, shipped = collect_shared_libraries(stage, vendor_hashes=vendor_hashes,
                                                   built_libraries=built_libraries)
    detected = static_library_evidence(stage, attributed, sdl_backends, formats=('elf',))
    needed_by = {}
    for binary in stage.rglob('*'):
        image = read_elf(binary)
        if image is not None:
            needed_by[binary.relative_to(stage).as_posix()] = image.needed
    staged, evidence_rows = {}, []
    for library, label, _, _, _ in STATIC_LIBRARIES:
        for binary, found in detected.get(library, []):
            if any(name.startswith(prefix) for name in needed_by.get(binary, [])
                   for prefix in _NEEDED_SONAMES.get(library, ())):
                continue   # dynamically linked host library
            if library in ('SDL2', 'SDL3'):
                licence = sdl_licence(build_dir, cache)
                if licence is None:
                    raise ValueError(f'Cannot find the licence of the statically linked {library} '
                                     f'in {binary} (no SDL licence under the build\'s SDL prefix/source)')
                destination = Path(library + '-LICENSE.txt')
                if destination in staged and digest(staged[destination]) != digest(licence):
                    raise ValueError(f'Conflicting {library} licence texts')
                staged[destination] = licence
                evidence_rows.append('\t'.join((binary, library, 'static', licence.name,
                                                destination.name, ' | '.join(found))))
                continue
            raise ValueError(f'Cannot attribute statically linked {library} found in {binary}: '
                             f'{" | ".join(found)}')
    static_root = Path(__file__).with_name('licenses') / 'static'
    third_party = static_third_party(stage, attributed, formats=('elf',))
    for binary, _, entry in third_party:
        for notice in entry['notices']:
            staged[Path('static') / notice['file']] = static_root / notice['file']
        evidence_rows.append('\t'.join((binary, entry['component'], 'source ' + entry['version'],
                                        'committed upstream text', entry['version'],
                                        ' '.join(n['file'] for n in entry['notices']))))
    output.mkdir(parents=True, exist_ok=True)
    for relative, source in sorted(staged.items()):
        destination = output / relative
        destination.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source, destination)
    if third_party:
        shutil.copyfile(static_root / 'SOURCES.json', output / 'static-SOURCES.json')
    (output / 'static-libraries.tsv').write_text(
        'binary\tlibrary\tarchive_or_source\tpackage\tversion\tevidence_or_notice\n' +
        '\n'.join(sorted(evidence_rows)) + ('\n' if evidence_rows else ''), encoding='utf-8')
    hosts = sorted({name for names in needed_by.values() for name in names} - shipped)
    (output / 'README.txt').write_text(
        'Notices for third-party code compiled into the binaries of this AppImage, found by the\n'
        'reviewed catalog in static-SOURCES.json; static-libraries.tsv names the binary and the\n'
        'evidence for each. shared-libraries.tsv names the package and licence text of each\n'
        'library shipped as a file in the payload, deployed-libraries.tsv those in usr/lib.\n'
        'These libraries are loaded by name; those not listed there come from the system:\n'
        + ''.join('  ' + name + '\n' for name in hosts), encoding='utf-8')
    return sorted(str(path) for path in staged)
