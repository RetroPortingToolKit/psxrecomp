"""PSX inputs to the SNES notice collector's hash/catalog design."""
from __future__ import annotations
import hashlib
import json
from pathlib import Path
import shutil
import tarfile
from urllib.parse import unquote
import zipfile
from .windows_notices import digest

ROOT = Path(__file__).with_name('licenses')

def copy_notice(source, destination, expected):
    if source.is_symlink() or not source.is_file() or digest(source) != expected:
        raise ValueError('Notice differs from reviewed provenance: ' + source.name)
    destination.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(source, destination)

def collect_assets(stage, title_catalog=None, *, launcher_cover=None, title_name=None,
                   launcher_covers=()):
    catalog = json.loads((ROOT / 'assets/SOURCES.json').read_text(encoding='utf-8'))
    if title_catalog and title_catalog.is_file():
        additions = json.loads(title_catalog.read_text(encoding='utf-8'))
        for value in additions.values():
            for notice in value['notices']:
                notice['root'] = str(title_catalog.parent)
        catalog.update(additions)
    rows = []
    covers = {}
    if launcher_cover and launcher_cover.is_file():
        covers[digest(launcher_cover)] = (title_name, 'ORIGINAL-RELEASE-COVER.txt')
    for source, name in launcher_covers:
        if source and source.is_file():
            value = digest(source)
            covers.setdefault(value, (name, 'ORIGINAL-RELEASE-COVER-' + value[:12] + '.txt'))
    for asset in sorted(stage.rglob('*')):
        if not asset.is_file() or asset.suffix.lower() not in ('.ttf', '.otf', '.png', '.tga', '.jpg', '.jpeg', '.ico', '.webp', '.bmp', '.svg'):
            continue
        asset_hash = digest(asset)
        if asset_hash in covers:
            name, filename = covers[asset_hash]
            notice = stage / 'licenses/assets' / filename
            notice.parent.mkdir(parents=True, exist_ok=True)
            notice.write_text('Cover art of the original release of ' + (name or 'this game') +
                              ', shown to identify the game. No licence is claimed for this cover art.\n',
                              encoding='utf-8')
            rows.append(dict(file=asset.relative_to(stage).as_posix(), sha256=asset_hash,
                             component='Original release cover art', upstream=None,
                             notices=[notice.name], licence=None))
            continue
        entry = catalog.get(asset_hash)
        if not entry or not entry.get('notices'):
            raise ValueError('No reviewed asset notice: ' + asset.relative_to(stage).as_posix())
        for notice in entry['notices']:
            source = Path(notice.get('root', ROOT / 'assets')) / notice['file']
            copy_notice(source, stage / 'licenses/assets' / Path(notice['file']).name, notice['sha256'])
        rows.append(dict(file=asset.relative_to(stage).as_posix(), sha256=digest(asset),
                         component=entry['component'], upstream=entry['upstream'],
                         notices=[Path(n['file']).name for n in entry['notices']]))
    output = stage / 'licenses/assets/FILES.json'
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(json.dumps(rows, indent=2) + '\n', encoding='utf-8')

def _archive_files(path):
    """Regular files of a vendor ZIP or tarball, by member name."""
    if zipfile.is_zipfile(path):
        with zipfile.ZipFile(path) as source:
            return {name: source.read(name) for name in source.namelist() if not name.endswith('/')}
    with tarfile.open(path) as source:
        return {member.name: source.extractfile(member).read()
                for member in source.getmembers() if member.isfile()}


def _is_vendor_binary(name, head):
    return name.lower().endswith(('.dll', '.pyd', '.exe')) or head == b'\x7fELF'


def collect_vendor_toolchain(stage, cache, pins):
    """Hash each vendor binary against the existing pinned, verified distribution.

    Arbitrary DLLs beside Python/TCC never inherit a filename exemption.
    The archive's aggregate upstream notices accompany all accepted members.
    """
    accepted, rows = set(), []
    for tool in ('python', 'tcc'):
        location = stage / 'overlay_toolchain' / tool
        # Linux TinyCC is built from its pinned source and carries its own notice.
        if not location.exists() or not pins[tool + '_url']:
            continue
        archive = cache / unquote(pins[tool + '_url'].rsplit('/', 1)[-1])
        if not archive.is_file() or digest(archive) != pins[tool + '_sha256']:
            raise ValueError('Missing verified vendor archive: ' + archive.name)
        files = _archive_files(archive)
        members = {hashlib.sha256(data).hexdigest(): name for name, data in files.items()
                   if _is_vendor_binary(name, data[:4])}
        # Installed site-packages carry their own notices in place.
        texts = [name for name in files if ('license' in name.lower() or 'copying' in name.lower())
                 and 'site-packages/' not in name and not name.endswith(('.py', '.pyc'))]
        if tool == 'python' and not texts:
            raise ValueError('Python distribution has no aggregate licence text')
        for name in texts:
            destination = stage / 'licenses/vendor' / (tool + '-' + Path(name).name)
            destination.parent.mkdir(parents=True, exist_ok=True)
            destination.write_bytes(files[name])
        if tool == 'tcc':
            notice = Path(__file__).resolve().parents[2] / 'runtime/licenses/TinyCC-LICENSE.txt'
            text = notice.read_text(encoding='utf-8')
            if pins['tcc_sha256'] not in text or pins['tcc_version'] not in text:
                raise ValueError('TinyCC notice does not identify this distribution')
            shutil.copyfile(notice, stage / 'licenses/vendor/TinyCC-LICENSE.txt')
        for binary in location.rglob('*'):
            if not binary.is_file():
                continue
            with binary.open('rb') as stream:
                head = stream.read(4)
            if not _is_vendor_binary(binary.name, head):
                continue
            if binary.is_symlink() and head == b'\x7fELF' and binary.resolve().is_relative_to(location.resolve()):
                continue   # a link to a library of the same tree, itself checked here
            value = digest(binary)
            if binary.is_symlink() or value not in members:
                raise ValueError('Unattributed vendor module: ' + binary.relative_to(stage).as_posix())
            accepted.add(value)
            rows.append(dict(file=binary.relative_to(stage).as_posix(), sha256=value,
                archive=archive.name, archive_sha256=pins[tool + '_sha256'], member=members[value]))
    if rows:
        (stage / 'licenses/vendor/FILES.json').write_text(json.dumps(rows, indent=2) + '\n', encoding='utf-8')
    return accepted
