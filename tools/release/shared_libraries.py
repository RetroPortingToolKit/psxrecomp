"""Attribute every shared library a Linux package ships.

A frozen helper and linuxdeploy both copy host libraries (libz, libcrypto,
libstdc++, ...) into the package. Each one is matched to the exact file it was
copied from: by hash, or by GNU build ID where deployment rewrote its RPATH.
Its owner's licence text is shipped with it. A library without an owner and a
licence text stops packaging.
"""
from __future__ import annotations

import argparse
import functools
import json
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys

if __package__:
    from .windows_notices import digest, python_library_records
else:   # run as a program by package_appimage.sh
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
    from release.windows_notices import digest, python_library_records

COMMON_LICENCES = Path('/usr/share/common-licenses')
DOCUMENTATION = Path('/usr/share/doc')
COMPILED = 'compiled by this release'
COLUMNS = ('file', 'soname', 'package', 'version', 'source', 'licence_text')
_LICENCE_NAMES = ('license', 'licence', 'copying', 'notice', 'copyright', 'python-license')


class ElfImage:
    """The dynamic-link facts of an ELF64 little-endian image."""

    def __init__(self, data):
        self.soname, self.needed, self.build_id = None, [], None
        self.shared, interpreter, pie = False, False, False
        if data[:4] != b'\x7fELF' or data[4] != 2 or data[5] != 1:
            return
        file_kind, = struct.unpack_from('<H', data, 0x10)
        table, = struct.unpack_from('<Q', data, 0x20)
        entry_size, count = struct.unpack_from('<HH', data, 0x36)
        segments = [struct.unpack_from('<IIQQQQQQ', data, table + index * entry_size)
                    for index in range(count)]

        def file_offset(address):
            for kind, _, offset, start, _, size, _, _ in segments:
                if kind == 1 and start <= address < start + size:
                    return address - start + offset
            raise ValueError('ELF dynamic string table is not in the file')

        strings, soname, needed = None, None, []
        for kind, _, offset, _, _, size, _, align in segments:
            if kind == 3:
                interpreter = True
            elif kind == 2:
                for index in range(size // 16):
                    tag, value = struct.unpack_from('<qQ', data, offset + index * 16)
                    if tag == 0:
                        break
                    if tag == 1:
                        needed.append(value)
                    elif tag == 5:
                        strings = file_offset(value)
                    elif tag == 14:
                        soname = value
                    elif tag == 0x6ffffffb:
                        pie = bool(value & 0x08000000)
            elif kind == 4:
                self._notes(data[offset:offset + size], align)

        def text(value):
            start = strings + value
            return data[start:data.index(b'\0', start)].decode('latin-1')
        if strings is not None:
            self.needed = [text(value) for value in needed]
            self.soname = text(soname) if soname is not None else None
        # A shared object is loaded by name; an executable has an interpreter
        # or, when static, the PIE flag. libc itself has both a SONAME and one.
        self.shared = file_kind == 3 and (bool(self.soname) or not (interpreter or pie))

    def _notes(self, data, align):
        align = 8 if align == 8 else 4
        position = 0
        while position + 12 <= len(data):
            name_size, size, kind = struct.unpack_from('<III', data, position)
            name = data[position + 12:position + 12 + name_size]
            start = position + 12 + (name_size + align - 1) // align * align
            if kind == 3 and name == b'GNU\0' and size:
                self.build_id = data[start:start + size].hex()
            position = start + (size + align - 1) // align * align


def read_elf(path):
    """The ElfImage of a regular file, or None for anything else."""
    if path.is_symlink() or not path.is_file():
        return None
    with path.open('rb') as stream:
        if stream.read(4) != b'\x7fELF':
            return None
    return ElfImage(path.read_bytes())


def _query(*arguments):
    tool = shutil.which('dpkg-query')
    if not tool:
        return ''
    result = subprocess.run([tool, *arguments], capture_output=True, text=True)
    return result.stdout


@functools.lru_cache(maxsize=None)
def _package_files(name):
    """(package, path) for each installed file of this name."""
    rows = []
    for line in _query('-S', '*/' + re.sub(r'([*?\[\]\\])', r'\\\1', name)).splitlines():
        packages, separator, path = line.partition(': ')
        if not separator or line.startswith('diversion by '):
            continue
        rows += [(package, Path(path)) for package in packages.split(', ')]
    return tuple(rows)


def distribution_library(path, image):
    """The installed package that supplied this library, or None.

    Returns package, version, source package, source version and its copyright.
    """
    wanted = digest(path)
    for name in dict.fromkeys(filter(None, (path.name, image.soname))):
        for _, installed in _package_files(name):
            if not installed.exists():
                continue
            original = installed.resolve()
            if digest(original) != wanted:
                other = read_elf(original)
                if not image.build_id or other is None or other.build_id != image.build_id:
                    continue
            owner = next((package for package, candidate in _package_files(original.name)
                          if candidate.exists() and candidate.resolve() == original), None)
            if owner is None:
                continue
            details = _query('-W', '-f', r'${Package}\t${Version}\t${source:Package}\t${source:Version}\n',
                             owner).split('\n')[0].split('\t')
            if len(details) == 4 and all(details):
                return (*details, DOCUMENTATION / details[0] / 'copyright')
    return None


def common_licence_texts(text):
    """Full licence texts a Debian copyright file refers to instead of quoting."""
    result = {}
    for name in re.findall(re.escape(COMMON_LICENCES.as_posix()) + r'/([A-Za-z0-9.+-]*[A-Za-z0-9])', text):
        source = COMMON_LICENCES / name
        if not source.is_file():
            raise ValueError(f'Missing licence text referred to by a package: {source}')
        result[name] = source
    return result


class Shipment:
    """Collects one row per library and only the licence texts not shipped yet."""

    def __init__(self, root, output):
        self.root, self.output, self.rows = root, output, []
        self.present = {}
        for path in sorted(root.rglob('*')):
            named = (path.name.lower().startswith(_LICENCE_NAMES) or
                     'licenses' in path.relative_to(root).parts[:-1])
            if named and path.is_file() and not path.is_symlink():
                self.present.setdefault(digest(path), path.relative_to(root).as_posix())

    def text(self, source, relative):
        """Path in the package of this text, copying it only when it is new."""
        if not source.is_file():
            raise ValueError(f'Licence text is not installed: {source}')
        value = digest(source)
        if value not in self.present:
            destination = self.output / relative
            if destination.exists():
                destination = destination.with_name(value[:12] + '-' + destination.name)
            destination.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(source, destination)
            self.present[value] = destination.relative_to(self.root).as_posix()
        return self.present[value]

    def add(self, relative, image, package, version, source, texts):
        self.rows.append('\t'.join((relative, image.soname or '-', package, version, source,
                                    ' '.join(texts))))

    def distribution(self, relative, image, owner):
        package, version, source, source_version, copyright_file = owner
        texts = [self.text(copyright_file, Path('packages') / (package + '-copyright.txt'))]
        content = copyright_file.read_text(encoding='utf-8', errors='replace')
        texts += [self.text(path, Path('common-licenses') / name)
                  for name, path in sorted(common_licence_texts(content).items())]
        self.add(relative, image, package, version, f'{source} {source_version}', dict.fromkeys(texts))

    def write(self, name):
        self.output.mkdir(parents=True, exist_ok=True)
        (self.output / name).write_text(
            '\n'.join(('\t'.join(COLUMNS), *sorted(self.rows))) + '\n', encoding='utf-8')


def collect_shared_libraries(stage, *, vendor_hashes=(), built_libraries=None):
    """Ship a notice for every third-party shared library in ``stage``.

    Returns the attributed paths and the SONAMEs of all shipped libraries.
    Modules compiled by this release carry no third-party library; the static
    catalog still scans them. Vendor files are listed in licenses/vendor.
    """
    built = built_libraries or {}
    images = {}
    for path in sorted(stage.rglob('*')):
        relative = path.relative_to(stage).as_posix()
        if relative.split('/', 1)[0] == 'licenses':
            continue
        image = read_elf(path)
        if image is not None:
            images[relative] = image
    shipment = Shipment(stage, stage / 'licenses/linux')
    attributed, sonames, records = set(), set(), None
    for relative, image in images.items():
        path = stage / relative
        value = digest(path)
        if value in vendor_hashes:
            attributed.add(relative)
        if not image.shared:
            continue
        sonames.add(image.soname or path.name)
        if relative in built:
            if built[relative] != value:
                raise ValueError(f'Compiled game module changed: {relative}')
            shipment.add(relative, image, '-', '-', COMPILED, ['-'])
            continue
        if value in vendor_hashes:
            continue
        if records is None:
            records = {}
            for library, package, version, texts in python_library_records():
                records.setdefault(library, (package, version, texts))
        if value in records:
            package, version, texts = records[value]
            shipped = [shipment.text(source, Path('python') / package / source.name)
                       for source in texts.values()]
            shipment.add(relative, image, package, version, 'Python package', dict.fromkeys(shipped))
        else:
            owner = distribution_library(path, image)
            if owner is None:
                raise ValueError(f'Cannot attribute shipped shared library {relative} '
                                 f'(SONAME {image.soname or "none"}): no installed package or '
                                 'Python distribution owns this exact file')
            shipment.distribution(relative, image, owner)
        attributed.add(relative)
    shipment.write('shared-libraries.tsv')
    return attributed, sonames


def collect_deployed_libraries(appdir, payload_name, sdl_licence=None, sdl_version=None):
    """Notices for the host libraries linuxdeploy copied into usr/lib."""
    output = appdir / 'usr/share' / payload_name / 'licenses/linux'
    shipment = Shipment(appdir, output)
    for path in sorted((appdir / 'usr/lib').rglob('*')) if (appdir / 'usr/lib').is_dir() else ():
        image = read_elf(path)
        if image is None:
            continue
        relative = path.relative_to(appdir).as_posix()
        owner = distribution_library(path, image)
        if owner is not None:
            shipment.distribution(relative, image, owner)
        elif sdl_licence is not None and sdl_version and (image.soname or '').startswith(('libSDL2-', 'libSDL3.')):
            name = image.soname[3:7]
            text = shipment.text(sdl_licence, Path(name + '-LICENSE.txt'))
            shipment.add(relative, image, name, sdl_version, 'build SDK', [text])
        else:
            raise ValueError(f'Cannot attribute deployed shared library {relative} '
                             f'(SONAME {image.soname or "none"}): no installed package owns this '
                             'exact file')
    shipment.write('deployed-libraries.tsv')
    return shipment.rows


def unlisted_libraries(root, payload):
    """Shared libraries of an extracted package that ship without their notice."""
    listed = set()
    vendor = payload / 'licenses/vendor/FILES.json'
    for row in json.loads(vendor.read_text(encoding='utf-8')) if vendor.is_file() else ():
        listed.add(payload / row['file'])
    for table, base in (('shared-libraries.tsv', payload), ('deployed-libraries.tsv', root)):
        path = payload / 'licenses/linux' / table
        for line in path.read_text(encoding='utf-8').splitlines()[1:] if path.is_file() else ():
            fields = line.split('\t')
            if len(fields) == len(COLUMNS) and (fields[4] == COMPILED or all(
                    (base / text).is_file() for text in fields[5].split(' '))):
                listed.add(base / fields[0])
    problems = []
    for path in sorted(root.rglob('*')):
        image = None if path in listed else read_elf(path)
        if image is not None and image.shared:
            problems.append(path)
    return problems


def main():
    parser = argparse.ArgumentParser(description=collect_deployed_libraries.__doc__)
    parser.add_argument('--appdir', type=Path, required=True)
    parser.add_argument('--payload-name', required=True)
    parser.add_argument('--sdl-licence', type=Path)
    parser.add_argument('--sdl-version')
    args = parser.parse_args()
    try:
        rows = collect_deployed_libraries(args.appdir, args.payload_name, args.sdl_licence,
                                          args.sdl_version)
    except ValueError as error:
        raise SystemExit(f'Linux notices: {error}')
    print(f'Attributed {len(rows)} deployed host libraries')


if __name__ == '__main__':
    main()
