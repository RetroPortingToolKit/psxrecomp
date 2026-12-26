#!/usr/bin/env python3
"""Shared libraries a Linux package ships: attributed with their text, or refused."""
import hashlib
import io
import json
from pathlib import Path
import struct
import sys
import tarfile
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from release import linux_notices, psx_notices, shared_libraries, windows_notices  # noqa: E402

ZLIB_CODE = b'incorrect header check\0'


def elf(soname=None, needed=(), build_id=b'', body=b'', kind=3, interpreter=False, runpath=b''):
    """A minimal ELF64 image with the segments the collector reads."""
    strings = b'\0'
    entries = []
    for tag, name in ((14, soname), *((1, item) for item in needed)):
        if name:
            entries.append((tag, len(strings)))
            strings += name.encode() + b'\0'
    if runpath:
        entries.append((29, len(strings)))
        strings += runpath + b'\0'
    note = struct.pack('<III', 4, len(build_id), 3) + b'GNU\0' + build_id if build_id else b''
    kinds = [1, 2] + ([4] if note else []) + ([3] if interpreter else [])
    start = 64 + 56 * len(kinds)
    dynamic_at = start + len(strings)
    dynamic = b''.join(struct.pack('<qQ', *item) for item in (*entries, (5, start), (0, 0)))
    note_at = dynamic_at + len(dynamic)
    size = note_at + len(note) + len(body)
    places = {1: (0, size), 2: (dynamic_at, len(dynamic)), 3: (start, 1), 4: (note_at, len(note))}
    header = b'\x7fELF\x02\x01\x01' + bytes(9) + struct.pack(
        '<HHIQQQIHHHHHH', kind, 62, 1, 0, 64, 0, 0, 64, 56, len(kinds), 0, 0, 0)
    table = b''.join(struct.pack('<IIQQQQQQ', item, 4, places[item][0], places[item][0], 0,
                                 places[item][1], places[item][1], 4) for item in kinds)
    return header + table + strings + dynamic + note + body


class SharedLibraryNoticeTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        root = Path(temporary.name)
        self.stage, self.system = root / 'stage', root / 'system'
        self.documentation, self.common = root / 'doc', root / 'common'
        self.helper = self.stage / 'media-tools/_internal'
        for folder in (self.helper, self.system, self.documentation, self.common, self.stage / 'licenses'):
            folder.mkdir(parents=True)
        self.installed = {}
        self.wheels = []
        shared_libraries._package_files.cache_clear()
        self.addCleanup(shared_libraries._package_files.cache_clear)
        for name, value in (('_query', self.query), ('DOCUMENTATION', self.documentation),
                            ('COMMON_LICENCES', self.common),
                            ('python_library_records', lambda: iter(self.wheels))):
            patch = mock.patch.object(shared_libraries, name, value)
            patch.start()
            self.addCleanup(patch.stop)

    def query(self, action, *arguments):
        if action == '-S':
            wanted = arguments[0][2:]
            return ''.join(['diversion by other from: /lib/%s\n' % wanted] + [
                '%s:amd64: %s\n' % (package, path) for path, (package, _) in self.installed.items()
                if path.name == wanted])
        package = arguments[-1].partition(':')[0]
        return next('\t'.join((package, version, package + '-src', version)) + '\n'
                    for name, version in self.installed.values() if name == package)

    def install(self, name, data, package, version, text=b'Copyright: its authors\n'):
        (self.system / name).write_bytes(data)
        self.installed[self.system / name] = (package, version)
        if text is not None:
            (self.documentation / package).mkdir(exist_ok=True)
            (self.documentation / package / 'copyright').write_bytes(text)

    def collect(self, **options):
        return linux_notices.collect_linux_notices(self.stage, self.stage, {}, **options)

    def table(self, name='shared-libraries.tsv'):
        lines = (self.stage / 'licenses/linux' / name).read_text(encoding='utf-8').splitlines()
        return [line.split('\t') for line in lines[1:]]

    def test_shipped_zlib_ships_with_its_package_and_licence_text(self):
        (self.common / 'GPL-2').write_bytes(b'the whole GPL-2 text')
        zlib = elf('libz.so.1', ['libc.so.6'], body=ZLIB_CODE)
        self.install('libz.so.1', zlib, 'zlib1g', '1:1.3',
                     ('zlib terms, and see %s/GPL-2.\n' % self.common.as_posix()).encode())
        (self.helper / 'libz.so.1').write_bytes(zlib)
        self.collect()
        self.assertEqual(self.table(), [[
            'media-tools/_internal/libz.so.1', 'libz.so.1', 'zlib1g', '1:1.3', 'zlib1g-src 1:1.3',
            'licenses/linux/packages/zlib1g-copyright.txt licenses/linux/common-licenses/GPL-2']])
        for text in self.table()[0][-1].split(' '):
            self.assertTrue((self.stage / text).read_bytes())
        self.assertEqual(self.table('static-libraries.tsv'), [])
        listed = (self.stage / 'licenses/linux/README.txt').read_text(encoding='utf-8').split()
        self.assertIn('libc.so.6', listed)
        self.assertNotIn('libz.so.1', listed)

    def test_static_zlib_in_a_program_still_refuses(self):
        zlib = elf('libz.so.1', body=ZLIB_CODE)
        self.install('libz.so.1', zlib, 'zlib1g', '1:1.3')
        (self.helper / 'libz.so.1').write_bytes(zlib)   # a shipped copy excuses nothing else
        (self.stage / 'program').write_bytes(elf(kind=2, interpreter=True, body=ZLIB_CODE))
        with self.assertRaisesRegex(ValueError, 'statically linked zlib found in program'):
            self.collect()

    def test_static_zlib_in_a_library_of_another_name_still_refuses(self):
        (self.helper / 'libother.so').write_bytes(elf('libother.so', body=ZLIB_CODE))
        with self.assertRaisesRegex(ValueError, 'media-tools/_internal/libother.so'):
            self.collect()

    def test_static_zlib_in_a_compiled_module_still_refuses(self):
        module = elf('overlay.so', body=ZLIB_CODE)
        (self.stage / 'cache.so').write_bytes(module)
        with self.assertRaisesRegex(ValueError, 'statically linked zlib found in cache.so'):
            self.collect(built_libraries={'cache.so': hashlib.sha256(module).hexdigest()})

    def test_library_without_an_owner_or_a_text_refuses(self):
        shipped = self.helper / 'libmystery.so.2'
        shipped.write_bytes(elf('libmystery.so.2', body=b'one build'))
        with self.assertRaisesRegex(ValueError, r'libmystery\.so\.2 \(SONAME libmystery\.so\.2\)'):
            self.collect()
        self.install('libmystery.so.2', elf('libmystery.so.2', body=b'another build'), 'mystery', '2')
        shared_libraries._package_files.cache_clear()
        with self.assertRaisesRegex(ValueError, 'Cannot attribute shipped shared library'):
            self.collect()
        self.install('libmystery.so.2', shipped.read_bytes(), 'mystery', '2')
        (self.documentation / 'mystery/copyright').unlink()
        with self.assertRaisesRegex(ValueError, 'Licence text is not installed'):
            self.collect()

    def test_a_name_shaped_like_zlib_is_not_proof_of_its_owner(self):
        (self.helper / 'libz.so.1').write_bytes(elf('libz.so.1', body=ZLIB_CODE))
        with self.assertRaisesRegex(ValueError, r'libz\.so\.1'):
            self.collect()

    def test_missing_referenced_text_refuses(self):
        library = elf('liba.so.1')
        self.install('liba.so.1', library, 'liba', '1', ('see %s/GPL-9' % self.common.as_posix()).encode())
        (self.helper / 'liba.so.1').write_bytes(library)
        with self.assertRaisesRegex(ValueError, 'GPL-9'):
            self.collect()

    def test_wheel_library_uses_the_text_the_helper_already_ships(self):
        library = elf(None, ['libz.so.1'], body=ZLIB_CODE)
        text = self.stage / 'media-tools/licenses/pillow/LICENSE'
        text.parent.mkdir(parents=True)
        text.write_bytes(b'wheel terms')
        self.wheels.append((hashlib.sha256(library).hexdigest(), 'pillow', '12.0',
                            {hashlib.sha256(b'wheel terms').hexdigest(): text}))
        for name in ('libwebp-5f.so.7.1.10', 'copy.so'):
            (self.helper / name).write_bytes(library)
        self.collect()
        self.assertEqual({row[-1] for row in self.table()}, {'media-tools/licenses/pillow/LICENSE'})
        self.assertEqual(len(self.table()), 2)
        self.assertFalse((self.stage / 'licenses/linux/python').exists())

    def test_wheel_text_is_added_when_the_helper_omits_it(self):
        library, source = elf(None), self.system / 'LICENSE.txt'
        source.write_bytes(b'wheel terms')
        self.wheels.append((hashlib.sha256(library).hexdigest(), 'wheel', '1',
                            {hashlib.sha256(b'wheel terms').hexdigest(): source}))
        (self.helper / 'module.so').write_bytes(library)
        self.collect()
        self.assertEqual((self.stage / self.table()[0][-1]).read_bytes(), b'wheel terms')

    def test_compiled_modules_are_listed_as_this_release(self):
        module = elf(None, body=b'compiled')
        (self.stage / 'cache.so').write_bytes(module)
        built = {'cache.so': hashlib.sha256(module).hexdigest()}
        self.collect(built_libraries=built)
        self.assertEqual(self.table()[0][4], shared_libraries.COMPILED)
        self.assertEqual(shared_libraries.unlisted_libraries(self.stage, self.stage), [])
        (self.stage / 'cache.so').write_bytes(module + b'x')
        with self.assertRaisesRegex(ValueError, 'Compiled game module changed'):
            self.collect(built_libraries=built)

    def test_deployed_library_is_known_by_build_id_after_its_rpath_changed(self):
        original = elf('libdep.so.4', build_id=b'0123456789abcdefghij')
        self.install('libdep.so.4', original, 'libdep4', '4.1')
        appdir = self.stage / 'AppDir'
        payload = appdir / 'usr/share/game'
        (appdir / 'usr/lib').mkdir(parents=True)
        deployed = appdir / 'usr/lib/libdep.so.4'
        deployed.write_bytes(elf('libdep.so.4', build_id=b'0123456789abcdefghij', runpath=b'$ORIGIN'))
        shared_libraries.collect_deployed_libraries(appdir, 'game')
        table = (payload / 'licenses/linux/deployed-libraries.tsv').read_text(encoding='utf-8')
        self.assertIn('usr/lib/libdep.so.4\tlibdep.so.4\tlibdep4\t4.1', table)
        self.assertEqual(shared_libraries.unlisted_libraries(appdir, payload), [])
        (appdir / 'usr/lib/libnew.so').write_bytes(elf('libnew.so'))
        self.assertEqual(shared_libraries.unlisted_libraries(appdir, payload),
                         [appdir / 'usr/lib/libnew.so'])
        (appdir / 'usr/lib/libnew.so').unlink()
        next(payload.rglob('*-copyright.txt')).unlink()
        self.assertEqual(shared_libraries.unlisted_libraries(appdir, payload), [deployed])
        deployed.write_bytes(elf('libdep.so.4', build_id=b'another build id 123'))
        with self.assertRaisesRegex(ValueError, 'Cannot attribute deployed shared library'):
            shared_libraries.collect_deployed_libraries(appdir, 'game')

    def test_deployed_text_already_placed_by_the_deployer_is_not_copied_again(self):
        library = elf('libdep.so.4')
        self.install('libdep.so.4', library, 'libdep4', '4.1')
        appdir = self.stage / 'AppDir'
        for name, data in (('lib/libdep.so.4', library),
                           ('share/doc/libdep4/copyright', b'Copyright: its authors\n')):
            (appdir / 'usr' / name).parent.mkdir(parents=True, exist_ok=True)
            (appdir / 'usr' / name).write_bytes(data)
        rows = shared_libraries.collect_deployed_libraries(appdir, 'game')
        self.assertTrue(rows[0].endswith('\tusr/share/doc/libdep4/copyright'))

    def test_text_in_the_payload_is_not_copied_again_for_a_deployed_library(self):
        (self.common / 'GPL-2').write_bytes(b'the whole GPL-2 text')
        library = elf('libdep.so.4')
        self.install('libdep.so.4', library, 'libdep4', '4.1',
                     ('see %s/GPL-2.\n' % self.common.as_posix()).encode())
        appdir = self.stage / 'AppDir'
        shipped = appdir / 'usr/share/game/licenses/linux/common-licenses/GPL-2'
        shipped.parent.mkdir(parents=True)
        shipped.write_bytes(b'the whole GPL-2 text')
        (appdir / 'usr/lib').mkdir()
        (appdir / 'usr/lib/libdep.so.4').write_bytes(library)
        shared_libraries.collect_deployed_libraries(appdir, 'game')
        self.assertEqual([path.name for path in shipped.parent.iterdir()], ['GPL-2'])

    def test_deployed_sdl_built_from_source_needs_its_text_and_version(self):
        appdir, text = self.stage / 'AppDir', self.system / 'LICENSE.txt'
        text.write_bytes(b'zlib licence of SDL')
        package = self.system / 'cmake/SDL3'
        package.mkdir(parents=True)
        (package / 'SDL3ConfigVersion.cmake').write_text('set(PACKAGE_VERSION "3.4.14")\n')
        version = linux_notices.sdl_version(self.system, {'SDL3_DIR': str(package)})
        (appdir / 'usr/lib').mkdir(parents=True)
        (appdir / 'usr/lib/libSDL3.so.0').write_bytes(elf('libSDL3.so.0'))
        rows = shared_libraries.collect_deployed_libraries(appdir, 'game', text, version)
        self.assertIn('\tSDL3\t3.4.14\tbuild SDK\tusr/share/game/licenses/linux/SDL3-LICENSE.txt', rows[0])
        for options in ((), (None, version), (text, None)):
            with self.assertRaisesRegex(ValueError, r'libSDL3\.so\.0'):
                shared_libraries.collect_deployed_libraries(appdir, 'game', *options)

    def test_only_loadable_images_count_as_shared(self):
        for data, shared in ((elf('liba.so'), True), (elf(None), True), (elf(kind=2), False),
                             (elf(None, interpreter=True), False), (elf('libc.so.6', interpreter=True), True)):
            self.assertIs(shared_libraries.ElfImage(data).shared, shared)

    def test_pinned_linux_python_is_attributed_to_its_archive(self):
        library = elf('libpython3.13.so.1.0', body=ZLIB_CODE)
        cache = self.system / 'python+1.tar.gz'
        with tarfile.open(cache, 'w:gz') as archive:
            for name, data in (('python/lib/libpython3.13.so.1.0', library),
                               ('python/lib/python3.13/LICENSE.txt', b'python terms'),
                               ('python/lib/python3.13/site-packages/pip/LICENSE.txt', b'pip terms')):
                member = tarfile.TarInfo(name)
                member.size = len(data)
                archive.addfile(member, io.BytesIO(data))
        pins = dict(python_url='https://example.invalid/python%2B1.tar.gz',
                    python_sha256=windows_notices.digest(cache), tcc_url=None, tcc_sha256='0')
        shipped = self.stage / 'overlay_toolchain/python/lib/libpython3.13.so.1.0'
        shipped.parent.mkdir(parents=True)
        shipped.write_bytes(library)
        vendor = psx_notices.collect_vendor_toolchain(self.stage, self.system, pins)
        self.collect(vendor_hashes=vendor)
        self.assertEqual((self.stage / 'licenses/vendor/python-LICENSE.txt').read_bytes(), b'python terms')
        rows = json.loads((self.stage / 'licenses/vendor/FILES.json').read_text(encoding='utf-8'))
        self.assertEqual([row['member'] for row in rows], ['python/lib/libpython3.13.so.1.0'])
        self.assertEqual(shared_libraries.unlisted_libraries(self.stage, self.stage), [])
        shipped.write_bytes(library + b'changed')
        with self.assertRaisesRegex(ValueError, 'Unattributed vendor module'):
            psx_notices.collect_vendor_toolchain(self.stage, self.system, pins)


if __name__ == '__main__':
    unittest.main()
