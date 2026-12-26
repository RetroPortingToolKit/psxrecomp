# Ported from mstan/snesrecomp tools/release/windows_notices.py at 1dd90425.
# Keep the attribution/marker design aligned with that implementation.
"""Attribute Windows libraries to their MSYS2 packages or declared LLVM SDK."""
from __future__ import annotations

import hashlib
import base64
import importlib.metadata
import json
from pathlib import Path
import re
import shutil
import sys


def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def fields(path):
    result, key = {}, None
    for line in path.read_text(encoding='utf-8').splitlines():
        if re.fullmatch(r'%[A-Z0-9]+%', line):
            key = line.strip('%')
            result[key] = []
        elif not line:
            key = None
        elif key:
            result[key].append(line)
    return result


# Besides crt2.o, libmingw32.a and libmingwex.a, the GCC driver links libgcc
# and libgcc_eh into every MinGW-w64 program (-lmingw32 -lgcc -lgcc_eh
# -lmingwex in its LIB/LIBGCC specs), so their owner is always attributed too.
STATIC_CRT = ('crt2.o', 'libmingw32.a', 'libmingwex.a')
ALWAYS_LINKED_GCC = ('libgcc.a', 'libgcc_eh.a')

# Toolchain libraries linked only when a program uses them. A shipped PE that
# carries any marker (bytes in the file) or defines a matching COFF symbol
# contains the library statically, or inline code from its headers; its
# owning package's notices are then required. Markers stay in stripped
# binaries: winpthreads keeps its assertion source paths, libstdc++ its
# RTTI names.
STATIC_LIBRARIES = (
    ('SDL2', 'static SDL', ('lib/libSDL2.a',), (b'SDL_HINT_',), r'^SDL_(Init|CreateWindow|OpenAudioDevice)$'),
    ('SDL3', 'static SDL', ('lib/libSDL3.a',), (b'SDL_HINT_',), r'^SDL_(Init|CreateWindow|OpenAudioDevice)$'),
    ('zlib', 'static zlib', ('lib/libz.a',), (b'incorrect header check',), r'^(inflate|deflate|uncompress|compress2)$'),
    ('winpthreads', 'static MinGW-w64', ('lib/libwinpthread.a',),
     (b'mingw-w64-libraries/winpthreads/src/',),
     r'^(pthread_(create|join|mutex_lock|once|cond_wait|key_create)|nanosleep|clock_gettime)$'),
    ('libstdc++', 'static GCC', ('lib/libstdc++.a',),
     (b'St9exception', b'N9__gnu_cxx', b'__gnu_cxx::'),
     r'^(_ZNSt|_ZNKSt|_ZSt|_ZN9__gnu_cxx|__cxa_(throw|begin_catch|guard_acquire))'),
    ('libgomp', 'static GCC', ('lib/libgomp.a',), (b'OMP_NUM_THREADS', b'GOMP_'), r'^GOMP_'),
    ('libquadmath', 'static GCC', ('lib/libquadmath.a',), (), r'^quadmath_'),
    ('libatomic', 'static GCC', ('lib/libatomic.a',), (),
     r'^__atomic_(load|store|exchange|compare_exchange|fetch_add)_(1|2|4|8|16)$'),
)
STATIC_LEAVES = {leaf.lower() for leaf in (*STATIC_CRT, *ALWAYS_LINKED_GCC)} | {
    leaf.rsplit('/', 1)[-1].lower() for _, _, leaves, _, _ in STATIC_LIBRARIES for leaf in leaves}


def _installed_packages(paths):
    roots = []
    for path in map(Path, paths):
        for root in (path.resolve(), *path.resolve().parents):
            if (root / 'var/lib/pacman/local').is_dir():
                if root not in roots:
                    roots.append(root)
                break
    by_name, by_path, packages = {}, {}, []
    for root in roots:
        for entry in sorted((root / 'var/lib/pacman/local').iterdir()):
            if not (entry / 'desc').is_file() or not (entry / 'files').is_file():
                continue
            description = fields(entry / 'desc')
            files = [p for p in fields(entry / 'files').get('FILES', []) if not p.endswith('/')]
            package = (root, description, files)
            packages.append(package)
            for relative in files:
                leaf = relative.rsplit('/', 1)[-1].lower()
                if leaf.endswith('.dll'):
                    by_name.setdefault(leaf, []).append((package, relative))
                if leaf in STATIC_LEAVES:
                    by_path[root / relative] = package
    return by_name, by_path, packages


def _coff_symbols(data):
    """Defined external COFF symbol names of a PE image (empty when stripped)."""
    try:
        header = int.from_bytes(data[0x3c:0x40], 'little')
        if data[:2] != b'MZ' or data[header:header + 4] != b'PE\0\0':
            return set()
        pointer = int.from_bytes(data[header + 12:header + 16], 'little')
        count = int.from_bytes(data[header + 16:header + 20], 'little')
        strings = pointer + 18 * count
        if not pointer or not count or strings + 4 > len(data):
            return set()
        result, index = set(), 0
        while index < count:
            entry = data[pointer + 18 * index:pointer + 18 * index + 18]
            section = int.from_bytes(entry[12:14], 'little', signed=True)
            if entry[16] == 2 and section > 0:
                if entry[:4] == b'\0\0\0\0':
                    start = strings + int.from_bytes(entry[4:8], 'little')
                    end = data.find(b'\0', start)
                    name = data[start:end if end >= 0 else len(data)]
                else:
                    name = entry[:8].split(b'\0', 1)[0]
                result.add(name.decode('latin-1'))
            index += 1 + entry[17]
        return result
    except (IndexError, ValueError):
        return set()


def _elf_symbols(data):
    """Defined symbol names of an ELF64 little-endian image (.symtab and .dynsym;
    empty when stripped)."""
    import struct
    try:
        if data[:4] != b'\x7fELF' or data[4] != 2 or data[5] != 1:
            return set()
        shoff = struct.unpack_from('<Q', data, 0x28)[0]
        shentsize, shnum = struct.unpack_from('<HH', data, 0x3A)
        sections = [struct.unpack_from('<IIQQQQIIQQ', data, shoff + i * shentsize)
                    for i in range(shnum)]
        result = set()
        for _, kind, _, _, offset, size, link, _, _, entsize in sections:
            if kind not in (2, 11) or not entsize or link >= len(sections):
                continue
            strings = sections[link][4]
            for index in range(size // entsize):
                name, _, _, section = struct.unpack_from('<IBBH', data, offset + index * entsize)
                if name and section:
                    start = strings + name
                    result.add(data[start:data.index(b'\0', start)].decode('latin-1'))
        return result
    except (IndexError, ValueError, struct.error):
        return set()


# Executable image kinds a notice scan inspects: magic -> symbol reader.
IMAGE_FORMATS = {'pe': (b'MZ', _coff_symbols), 'elf': (b'\x7fELF', _elf_symbols)}


def _image_symbols(data, formats):
    """Symbols of an image of one of `formats`, or None for other files."""
    for kind in formats:
        magic, reader = IMAGE_FORMATS[kind]
        if data.startswith(magic):
            return reader(data)
    return None


def _compiler_package(compiler, packages):
    """The installed package that owns the compiler driver itself."""
    wanted = compiler.resolve()
    for package in packages:
        root, _, files = package
        if any((root / relative).resolve() == wanted for relative in files
               if relative.rsplit('/', 1)[-1].lower() == wanted.name.lower()):
            return package
    raise ValueError(f'Cannot attribute the compiler driver: {compiler.name}')


def _owned_archive(prefix, by_path, leaf, owner=None):
    """The one installed toolchain archive for this leaf, and its owning package.

    A bare leaf (libgcc.a lives in a version directory) is looked up among the
    compiler package's own files, so another target's GCC cannot match.
    """
    if '/' in leaf:
        candidates = [prefix / leaf]
    else:
        candidates = sorted(owner[0] / relative for relative in (owner[2] if owner else ())
                            if relative.rsplit('/', 1)[-1] == leaf)
    owned = [(source, by_path.get(source.resolve())) for source in candidates
             if source.is_file() and not source.is_symlink()]
    owned = [(source, package) for source, package in owned if package is not None]
    if len(owned) != 1:
        raise ValueError(f'Cannot attribute statically linked toolchain library: {leaf.rsplit("/", 1)[-1]}')
    return owned[0][1]


def _package_notices(package, packages):
    """Installed licence texts of a package, else of its split siblings.

    MSYS2 splits one source package into several binary packages; only one of
    them (for GCC: gcc-libs) carries the shared licence texts. A sibling
    must come from the same root, source package and exact version.
    """
    root, description, files = package
    own = [relative for relative in files
           if len(Path(relative).parts) >= 5 and Path(relative).parts[1:3] == ('share', 'licenses')]
    if own:
        return package, own
    base = (description.get('BASE') or description['NAME'])[0]
    for candidate in packages:
        other_root, other, other_files = candidate
        if (other_root == root and (other.get('BASE') or other['NAME'])[0] == base and
                other['VERSION'] == description['VERSION'] and other['NAME'] != description['NAME']):
            notices = [relative for relative in other_files
                       if len(Path(relative).parts) >= 5 and Path(relative).parts[1:3] == ('share', 'licenses')]
            if notices:
                return candidate, notices
    return package, []


def static_library_evidence(stage, attributed, sdl_backends=None, formats=('pe',)):
    """Map each toolchain library found inside a shipped, unattributed image to its evidence."""
    found = {}
    for binary in sorted(stage.rglob('*')):
        relative = binary.relative_to(stage).as_posix()
        if (not binary.is_file() or binary.is_symlink() or relative in attributed or
                relative.split('/', 1)[0] == 'licenses'):
            continue
        with binary.open('rb') as stream:
            head = stream.read(4)
        if _image_symbols(head, formats) is None:
            continue
        data = binary.read_bytes()
        symbols = _image_symbols(data, formats)
        for library, _, _, markers, pattern in STATIC_LIBRARIES:
            evidence = [marker.decode('latin-1') for marker in markers if marker in data]
            evidence += sorted(s for s in symbols if re.search(pattern, s))[:3]
            if evidence:
                if library in ('SDL2', 'SDL3'):
                    backend = (sdl_backends or {}).get(relative)
                    if backend not in ('SDL2', 'SDL3'):
                        raise ValueError(f'No compiled SDL backend declaration for {relative}')
                    # Both majors contain these markers and export SDL_Init.
                    # The retained build, not that shared spelling, identifies
                    # the linked archive and its package-owned licence texts.
                    if backend != library:
                        continue
                found.setdefault(library, []).append((relative, evidence[:3]))
    return found


def static_third_party(stage, attributed, formats=('pe',)):
    """Committed upstream notices for third-party code found in shipped images.

    The catalog pins the exact version by binary evidence. Code that is
    recognised but at an unreviewed version stops packaging.
    """
    root = Path(__file__).with_name('licenses') / 'static'
    catalog = json.loads((root / 'SOURCES.json').read_text(encoding='utf-8'))
    found = []
    for binary in sorted(stage.rglob('*')):
        relative = binary.relative_to(stage).as_posix()
        if (not binary.is_file() or binary.is_symlink() or relative in attributed or
                relative.split('/', 1)[0] == 'licenses'):
            continue
        with binary.open('rb') as stream:
            head = stream.read(4)
        if _image_symbols(head, formats) is None:
            continue
        data = binary.read_bytes()
        symbols = _image_symbols(data, formats)
        for name, entry in catalog.items():
            byte_match = any(re.search(marker.encode('latin-1'), data) for marker in entry['markers'])
            symbol_match = any(re.search(entry.get('symbols', r'(?!)'), name) for name in symbols)
            if not byte_match and not symbol_match:
                continue
            if not all(re.search(item.encode('latin-1'), data) for item in entry['evidence']):
                raise ValueError(f'Unreviewed version of statically linked {entry["component"]} in {relative}')
            for notice in entry['notices']:
                source = root / notice['file']
                if source.is_symlink() or not source.is_file() or digest(source) != notice['sha256']:
                    raise ValueError(f'Static library notice differs from its provenance: {notice["file"]}')
            found.append((relative, name, entry))
    return found


def _attributed_libraries(stage, by_name, vendor_hashes=(), built_libraries=None):
    for library in sorted(stage.rglob('*')):
        if library.suffix.lower() != '.dll' or not library.is_file():
            continue
        if library.is_symlink():
            raise ValueError(f'Runtime library is a link: {library.name}')
        package = None
        wanted = digest(library)
        relative_path = library.relative_to(stage).as_posix()
        if relative_path in (built_libraries or {}):
            if built_libraries[relative_path] != wanted:
                raise ValueError(f'Compiled game module changed: {relative_path}')
            continue
        if wanted in vendor_hashes:
            continue
        for candidate, relative in by_name.get(library.name.lower(), []):
            original = candidate[0] / relative
            if original.is_file() and not original.is_symlink() and digest(original) == wanted:
                package = candidate
                break
        if package is None:
            raise ValueError(f'Cannot attribute bundled Windows runtime: {library.relative_to(stage)}')
        yield library.relative_to(stage).as_posix(), package, wanted


def verified_windows_libraries(stage: Path, search_dirs):
    """Full hashes of unmodified package-owned DLLs, for original-image scans."""
    by_name, _, _ = _installed_packages(search_dirs)
    return {wanted for _, _, wanted in _attributed_libraries(stage, by_name)}


def _python_licence_texts(files, locate):
    """Licence files among ``files``: hash -> installed path."""
    texts = {}
    for entry in files:
        name = Path(entry).name.lower()
        if not name.startswith(('license', 'licence', 'copying')):
            continue
        path = Path(locate(entry))
        if path.is_file() and not path.is_symlink():
            texts.setdefault(digest(path), path)
    return texts


# Native library names a wheel may carry on Windows and Linux (libz.so.1.3).
_NATIVE_LIBRARY = re.compile(r'\.(pyd|dll|so(\.[0-9]+)*)$', re.IGNORECASE)


def python_library_records():
    """Native libraries of this Python: (hash, package, version, licence texts).

    Wheel extensions must match their cryptographic RECORD entry. Core modules,
    and the libraries installed with them, must come from the Python
    installation itself, whose licence text also covers OpenSSL, libffi and the
    Microsoft runtime. Neither names nor file types exempt a payload.
    """
    prefix = Path(sys.prefix).resolve()
    for distribution in importlib.metadata.distributions():
        files = distribution.files or ()
        texts = _python_licence_texts(files, distribution.locate_file)
        if not texts:
            continue
        for entry in files:
            if not _NATIVE_LIBRARY.search(Path(entry).name):
                continue
            record = entry.hash
            if not record or record.mode not in ('sha256', 'sha384', 'sha512'):
                continue
            path = Path(distribution.locate_file(entry))
            if path.is_symlink() or not path.resolve().is_relative_to(prefix) or not path.is_file():
                continue
            with path.open('rb') as stream:
                actual = hashlib.file_digest(stream, record.mode).digest()
            if base64.urlsafe_b64encode(actual).decode().rstrip('=') == record.value:
                yield digest(path), distribution.metadata['Name'], distribution.version, texts
    core = Path(sys.base_prefix)
    texts = _python_licence_texts(('LICENSE', 'LICENSE.txt'), core.joinpath)
    if texts:
        candidates = [core / 'python3.dll', core / f'python{sys.version_info.major}{sys.version_info.minor}.dll',
                      *core.glob('vcruntime140*.dll'), *(core / 'DLLs').glob('*.pyd'), *(core / 'DLLs').glob('*.dll')]
        for path in candidates:
            if path.is_file() and not path.is_symlink():
                yield digest(path), 'CPython', sys.version.split()[0], texts


def python_library_owners():
    """Native runtime hashes of this Python, each with its owner's licence texts."""
    owners = {}
    for library, _, _, texts in python_library_records():
        owners.setdefault(library, set()).update(texts)
    return owners


def frozen_python_libraries(stage: Path):
    """Hashes in ``stage`` owned by the Python that froze a bundled helper.

    A library counts only when the stage also carries its owner's licence text.
    """
    binaries = {digest(p) for p in stage.rglob('*')
                if p.suffix.lower() in ('.pyd', '.dll') and p.is_file() and not p.is_symlink()}
    if not binaries:
        return set()
    owners = python_library_owners()
    owned = binaries & owners.keys()
    if not owned:
        return set()
    shipped = {digest(p) for p in stage.rglob('*')
               if p.name.lower().startswith(('license', 'licence', 'copying', 'python-license')) and
               p.is_file() and not p.is_symlink()}
    return {library for library in owned if owners[library] & shipped}


def _collect_clang_sdk_notices(stage, compiler, vendor_hashes, built_libraries):
    """Use the declared LLVM-MinGW SDK's notices instead of an MSYS2 database."""
    prefix = compiler.resolve().parent.parent
    metadata = prefix / 'retcomm-toolchain.json'
    if not metadata.is_file():
        return False
    sdk = json.loads(metadata.read_text(encoding='utf-8'))
    if sdk.get('kind') != 'llvm-mingw-ucrt':
        return False
    target = prefix / 'x86_64-w64-mingw32'
    output = stage / 'licenses/windows'
    output.mkdir(parents=True, exist_ok=True)
    rows = []
    for library in sorted(stage.rglob('*.dll')):
        relative = library.relative_to(stage).as_posix()
        wanted = digest(library)
        if library.is_symlink():
            raise ValueError(f'Runtime library is a link: {relative}')
        if relative in built_libraries:
            if wanted != built_libraries[relative]:
                raise ValueError(f'Compiled game module changed: {relative}')
            continue
        if wanted in vendor_hashes:
            continue
        candidates = [directory / library.name for directory in
                      (prefix / 'bin', target / 'bin', prefix / 'deps/bin')]
        source = next((p for p in candidates if p.is_file() and not p.is_symlink()
                       and digest(p) == wanted), None)
        if source is None:
            raise ValueError(f'Cannot attribute bundled Windows runtime: {relative}')
        rows.append(dict(file=relative, sdk_file=source.relative_to(prefix).as_posix(), sha256=wanted))
    notices = [prefix / 'LICENSE.TXT',
               prefix / 'deps/share/licenses/SDL3/LICENSE.txt']
    notices.extend(target / 'share/mingw32' / name for name in
                   ('COPYING', 'COPYING.MinGW-w64-runtime.txt', 'COPYING.MinGW-w64.txt',
                    'COPYING.winpthreads.txt', 'COPYING.winstorecompat.txt'))
    notice_rows = []
    for source in notices:
        if not source.is_file() or source.is_symlink():
            raise ValueError(f'Missing LLVM-MinGW SDK notice: {source.relative_to(prefix)}')
        relative = source.relative_to(prefix).as_posix()
        destination = output / relative
        destination.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source, destination)
        notice_rows.append(dict(sdk_file=relative, sha256=digest(source)))
    # The SDK installs zlib's complete notice in its public header.
    zlib_header = prefix / 'deps/include/zlib.h'
    header = zlib_header.read_text(encoding='utf-8')
    if not header.startswith('/* zlib.h') or '*/' not in header:
        raise ValueError('Missing zlib header notice in LLVM-MinGW SDK')
    (output / 'zlib-LICENSE.txt').write_text(header.split('*/', 1)[0] + '*/\n', encoding='utf-8')
    notice_rows.append(dict(sdk_file='deps/include/zlib.h', sha256=digest(zlib_header)))
    static_components = []
    static_root = Path(__file__).with_name('licenses') / 'static'
    # These are the engine's declared source dependencies. Optimized builds
    # may discard version strings, so use their committed provenance/notices.
    catalog = json.loads((static_root / 'SOURCES.json').read_text(encoding='utf-8'))
    for name, entry in catalog.items():
        for notice in entry['notices']:
            source = static_root / notice['file']
            if source.is_symlink() or not source.is_file() or digest(source) != notice['sha256']:
                raise ValueError(f'Static library notice differs from its provenance: {notice["file"]}')
            destination = output / 'static' / notice['file']
            destination.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(source, destination)
        static_components.append(dict(component=name, version=entry['version'],
                                      notices=entry['notices']))
    (output / 'SDK.json').write_text(json.dumps(dict(sdk=sdk, libraries=rows, notices=notice_rows),
                                               indent=2) + '\n', encoding='utf-8')
    (output / 'static-components.json').write_text(json.dumps(static_components, indent=2) + '\n',
                                                  encoding='utf-8')
    return True


def collect_windows_notices(stage: Path, search_dirs, compiler: Path, vendor_hashes=(), *,
                            built_libraries=None, sdl_backends=None) -> None:
    """Fail on an unattributed DLL or static CRT; copy all owning-package notices.

    A staged DLL must match the installed package's complete file hash. The
    package database, rather than a fixed DLL allow-list, defines the closure.
    """
    built_libraries = built_libraries or {}
    vendor_hashes = set(vendor_hashes) | frozen_python_libraries(stage)
    if _collect_clang_sdk_notices(stage, compiler, vendor_hashes, built_libraries):
        return
    by_name, by_path, packages = _installed_packages([compiler, *search_dirs])
    attributed_libraries = list(_attributed_libraries(stage, by_name, vendor_hashes, built_libraries))
    components = [(name, package) for name, package, _ in attributed_libraries]
    # These startup/runtime objects are statically linked into MinGW programs.
    prefix = compiler.resolve().parent.parent
    for name in STATIC_CRT:
        source = prefix / 'lib' / name
        package = by_path.get(source.resolve())
        if package is None or not source.is_file() or source.is_symlink():
            raise ValueError(f'Cannot attribute static MinGW-w64 runtime: {name}')
        components.append(('static MinGW-w64: ' + name, package))
    driver = _compiler_package(compiler, packages)
    for name in ALWAYS_LINKED_GCC:
        components.append(('static GCC: ' + name, _owned_archive(prefix, by_path, name, driver)))
    # Libraries linked only on use: detected in each shipped binary that is
    # not itself an attributed package file, then attributed like the CRT.
    attributed = {name for name, _, _ in attributed_libraries}
    attributed.update(p.relative_to(stage).as_posix() for p in stage.rglob('*')
                      if p.is_file() and p.suffix.lower() in ('.exe', '.dll', '.pyd') and digest(p) in vendor_hashes)
    detected = static_library_evidence(stage, attributed, sdl_backends)
    evidence_rows = []
    for library, label, leaves, _, _ in STATIC_LIBRARIES:
        binaries = detected.get(library)
        if not binaries:
            continue
        for leaf in leaves:
            name = leaf.rsplit('/', 1)[-1]
            try:
                package = _owned_archive(prefix, by_path, leaf)
            except ValueError:
                raise ValueError(f'Cannot attribute statically linked {library} found in '
                                 f'{", ".join(b for b, _ in binaries)}: {name}') from None
            components.append((f'{label}: {name}', package))
            for binary, found in binaries:
                evidence_rows.append('\t'.join((binary, library, name, package[1]['NAME'][0],
                                                package[1]['VERSION'][0], ' | '.join(found))))
    third_party = static_third_party(stage, attributed)
    reference_root = Path(__file__).with_name('licenses') / 'windows'
    references = json.loads((reference_root / 'SOURCES.json').read_text(encoding='utf-8'))
    output = stage / 'licenses/windows'
    output.mkdir(parents=True, exist_ok=True)
    staged, rows = {}, []
    for component, package in components:
        owner, licence_files = _package_notices(package, packages)
        root, description, _ = package
        notices = []
        for relative in licence_files:
            parts = Path(relative).parts
            if len(parts) >= 5 and parts[1:3] == ('share', 'licenses'):
                source = owner[0] / relative
                if not source.is_file() or source.is_symlink():
                    raise ValueError(f'Missing Windows runtime licence: {relative}')
                destination = Path(*parts[3:])
                if destination.suffix.lower() != '.txt':
                    destination = destination.with_name(destination.name + '.txt')
                if destination in staged and digest(staged[destination]) != digest(source):
                    raise ValueError(f'Conflicting Windows runtime notices: {destination}')
                staged[destination] = source
                notices.append(destination)
        if not notices:
            # Some MSYS2 packages omit upstream notices. Committed copies
            # cover only the attributed package/version, never an unknown DLL.
            reference = references.get(description['NAME'][0] + '=' + description['VERSION'][0])
            if reference is None:
                raise ValueError(f'No licence texts for bundled runtime package: {description["NAME"][0]}')
            source = reference_root / reference['file']
            if digest(source) != reference['sha256']:
                raise ValueError('Windows runtime reference notice differs from its provenance')
            staged[Path('upstream') / source.name] = source
        rows.append('\t'.join((component, description['NAME'][0], description['VERSION'][0],
            (description.get('BASE') or description['NAME'])[0], ' '.join(description.get('LICENSE', [])),
            (description.get('URL') or [''])[0])))
    static_root = Path(__file__).with_name('licenses') / 'static'
    for binary, name, entry in third_party:
        for notice in entry['notices']:
            staged[Path('static') / notice['file']] = static_root / notice['file']
        evidence_rows.append('\t'.join((binary, entry['component'], 'source ' + entry['version'],
                                        'committed upstream text', entry['version'],
                                        ' '.join(n['file'] for n in entry['notices']))))
    for relative, source in staged.items():
        destination = output / relative
        destination.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source, destination)
    if evidence_rows:
        # Which shipped binary contains which statically linked library, and
        # the bytes or symbols that show it; the texts are listed above.
        (output / 'static-libraries.tsv').write_text(
            'binary\tlibrary\tarchive_or_source\tpackage\tversion\tevidence_or_notice\n' +
            '\n'.join(evidence_rows) + '\n', encoding='utf-8')
    if third_party:
        shutil.copyfile(static_root / 'SOURCES.json', output / 'static-SOURCES.json')
    (output / 'packages.tsv').write_text('component\tpackage\tversion\tsource_package\tlicense\turl\n' +
        '\n'.join(rows) + '\n', encoding='utf-8')
    shutil.copyfile(reference_root / 'SOURCES.json', output / 'upstream-SOURCES.json')
    (output / 'README.txt').write_text(
        'These unmodified runtime libraries and statically linked MinGW-w64 runtime come from the\n'
        'MSYS2 toolchain packages in packages.tsv. All installed licence texts for each owning\n'
        'package are included here, including the GCC runtime exception and MinGW-w64 notices.\n'
        'Corresponding source packages at the listed versions are available from\n'
        'https://github.com/msys2/MINGW-packages and https://repo.msys2.org/mingw/sources/.\n',
        encoding='utf-8')
