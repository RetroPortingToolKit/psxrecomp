"""Notices for the third-party code a Linux AppImage payload carries.

The Windows collector attributes MinGW DLLs and the static CRT to MSYS2
packages. A Linux runtime links glibc, libstdc++, libgcc_s, libGL and zlib
dynamically from the host, so those need no copy; what it carries is the same
statically compiled third-party source the Windows executable does (Dear ImGui,
stb, tinyfiledialogs, font8x8, ...), found by the same reviewed catalog
(licenses/static/SOURCES.json), plus SDL when it is linked statically.
"""
from __future__ import annotations

import json
from pathlib import Path
import re
import shutil
import struct

from .windows_notices import (STATIC_LIBRARIES, digest, static_library_evidence,
                              static_third_party)

# Toolchain libraries an ELF may otherwise carry. Linked dynamically they are
# host libraries; linked statically they need an attributed licence text.
_NEEDED_SONAMES = {
    'SDL2': ('libSDL2',), 'SDL3': ('libSDL3',), 'zlib': ('libz.',),
    'winpthreads': (), 'libstdc++': ('libstdc++.',), 'libgomp': ('libgomp.',),
    'libquadmath': ('libquadmath.',), 'libatomic': ('libatomic.',),
}


def elf_needed(data):
    """DT_NEEDED sonames of an ELF64 little-endian image."""
    if data[:4] != b'\x7fELF' or data[4] != 2 or data[5] != 1:
        return []
    shoff = struct.unpack_from('<Q', data, 0x28)[0]
    shentsize, shnum = struct.unpack_from('<HH', data, 0x3A)
    sections = [struct.unpack_from('<IIQQQQIIQQ', data, shoff + i * shentsize) for i in range(shnum)]
    needed = []
    for _, kind, _, _, offset, size, link, _, _, entsize in sections:
        if kind != 6 or not entsize:   # SHT_DYNAMIC
            continue
        strings = sections[link][4]
        for index in range(size // entsize):
            tag, value = struct.unpack_from('<qQ', data, offset + index * entsize)
            if tag == 0:
                break
            if tag == 1:   # DT_NEEDED
                start = strings + value
                needed.append(data[start:data.index(b'\0', start)].decode('latin-1'))
    return needed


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


def collect_linux_notices(stage: Path, build_dir: Path, cache: dict, *, sdl_backends=None):
    """Copy every required notice into licenses/linux; fail on unattributed code."""
    attributed = set()
    output = stage / 'licenses/linux'
    detected = static_library_evidence(stage, attributed, sdl_backends, formats=('elf',))
    needed_by = {}
    for binary in stage.rglob('*'):
        if binary.is_file() and not binary.is_symlink():
            with binary.open('rb') as stream:
                if stream.read(4) == b'\x7fELF':
                    needed_by[binary.relative_to(stage).as_posix()] = elf_needed(binary.read_bytes())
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
    hosts = sorted({name for names in needed_by.values() for name in names})
    (output / 'README.txt').write_text(
        'Notices for third-party code compiled into the binaries of this AppImage, found by the\n'
        'reviewed catalog in static-SOURCES.json; static-libraries.tsv names the binary and the\n'
        'evidence for each. These host libraries are loaded from the system, not shipped:\n'
        + ''.join('  ' + name + '\n' for name in hosts), encoding='utf-8')
    return sorted(str(path) for path in staged)
