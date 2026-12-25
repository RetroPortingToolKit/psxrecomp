"""Materialize declared title hook inputs in the developer build tree."""
from __future__ import annotations

import hashlib
import glob
from pathlib import Path
import subprocess
import sys
import os
import json
import importlib.metadata
import shutil


def source_revision(root: Path) -> str:
    """The title's commit, or 'nogit' for a source copy or a PC without git."""
    try:
        found = subprocess.run(['git', 'rev-parse', '--short=12', 'HEAD'], cwd=root,
                               capture_output=True, text=True, check=False).stdout.strip()
    except FileNotFoundError:
        found = ''
    return found or 'nogit'


def prepare(data: dict, root: Path, build_root: Path, profile: str, *, effects=False) -> None:
    build = data['build']
    roots = {'@TITLE@': root, '@BUILD@': build_root,
             '@GENERATED@': Path(data['title']['generated_dir']),
             '@ENGINE@': Path(__file__).resolve().parents[1]}
    version_file = root / data['title'].get('version_file', 'VERSION')
    version = version_file.read_text(encoding='utf-8').strip().removeprefix('v') if version_file.is_file() else 'development'
    revision = source_revision(root)

    def expand(value):
        if isinstance(value, str):
            for token, path in roots.items():
                value = value.replace(token, path.as_posix())
            return value.replace('@PROFILE@', profile).replace('@VERSION@', version).replace('@REVISION@', revision).replace('@EXE_SUFFIX@', '.exe' if os.name == 'nt' else '')
        if isinstance(value, list):
            return [expand(v) for v in value]
        if isinstance(value, dict):
            return {expand(k): expand(v) for k, v in value.items()}
        return value

    data['build'] = build = expand(build)
    data['title'] = expand(data['title'])
    if not effects:
        return
    inputs = []

    def path(value):
        return (root / value).resolve()

    def output(value):
        result = path(value)
        if not result.is_relative_to(build_root.resolve()):
            raise ValueError('Generated hook output must remain in the build tree: ' + str(result))
        result.parent.mkdir(parents=True, exist_ok=True)
        return result

    def write(destination, text):
        if not destination.exists() or destination.read_text(encoding='utf-8') != text:
            destination.write_text(text, encoding='utf-8', newline='\n')

    for item in build.get('generated_files', []):
        write(output(item['output']), item['content'])
    def merge_catalog():
        if not build.get('catalog_output'):
            return
        catalog = output(build['catalog_output'] + '/.psx-title-catalog').parent
        marker = catalog / '.psx-title-catalog'
        if catalog.exists() and any(catalog.iterdir()) and not marker.is_file():
            raise ValueError('Refusing to replace an unowned mod catalog: ' + str(catalog))
        desired = {}
        for directory in build.get('catalog_roots', []):
            source = path(directory)
            if not source.is_dir():
                raise ValueError('Missing declared mod catalog: ' + str(source))
            for item in source.rglob('*'):
                if item.is_file():
                    desired[item.relative_to(source)] = item
        for package in build.get('catalog_packages', []):
            source = path(package)
            if not source.is_dir():
                raise ValueError('Missing declared mod package: ' + str(source))
            for item in source.rglob('*'):
                if item.is_file():
                    desired[Path('packages') / source.name / item.relative_to(source)] = item
        for relative, source in desired.items():
            destination = catalog / relative
            destination.parent.mkdir(parents=True, exist_ok=True)
            if not destination.is_file() or destination.read_bytes() != source.read_bytes():
                shutil.copy2(source, destination)
            inputs.append(source)
        for obsolete in catalog.rglob('*'):
            if obsolete.is_file() and obsolete.name != '.psx-title-catalog' and obsolete.relative_to(catalog) not in desired:
                obsolete.unlink()
        write(marker, 'Generated title mod catalog\n')
        data['title']['preloaded_mods'] = catalog.as_posix()
    for config in build.get('profile_configs', []):
        source = path(config['source'])
        text = source.read_text(encoding='utf-8')
        if config.get('cutoff_section'):
            text = text.split('[' + config['cutoff_section'] + ']', 1)[0]
        if profile == 'REFERENCE':
            for before, after in config.get('reference_replacements', {}).items():
                if text.count(before) != 1:
                    raise ValueError('Profile config boundary changed: ' + before)
                text = text.replace(before, after, 1)
        write(output(config['output']), text)
        inputs.append(source)

    for generator in build.get('generators', []):
        if generator.get('profile', profile) != profile:
            continue
        script = path(generator['script'])
        if not script.is_relative_to(root):
            raise ValueError('A title hook generator must belong to the title')
        for name in generator.get('outputs', []):
            output(name)
        dependencies = [script, *map(path, generator.get('inputs', []))]
        command = [sys.executable, '-B', str(script), *generator.get('arguments', [])]
        if generator.get('freeze_with_compression'):
            core = roots['@ENGINE@'] / 'external/shared-cores/recomp-compression-core'
            freezer = core / 'tools/freeze_python.py'
            dependencies.extend([core / 'Cargo.toml', core / 'Cargo.lock', core / 'LICENSE', freezer])
            for pattern in ('src/*.rs', 'python/*.py', 'tools/*.py'):
                dependencies.extend(core.glob(pattern))
            work = build_root / 'psx-title' / script.stem / 'compression'
            command = [sys.executable, '-B', str(freezer), '--work-dir', str(work), '--',
                       *generator['arguments'], str(script)]
        for pattern in generator.get('input_globs', []):
            dependencies.extend(source for source in
                                map(Path, sorted(glob.glob(str(root / pattern), recursive=True)))
                                if source.is_file())
        configuration = json.dumps(generator, sort_keys=True).encode('utf-8')
        digest = hashlib.sha256(configuration)
        digest.update(sys.version.encode('utf-8'))
        for package in generator.get('python_packages', []):
            digest.update((package + '=' + importlib.metadata.version(package)).encode('utf-8'))
        for source in sorted(set(dependencies)):
            digest.update(source.as_posix().encode('utf-8'))
            digest.update(hashlib.sha256(source.read_bytes()).digest())
        fingerprint = digest.hexdigest()
        key = hashlib.sha256(configuration).hexdigest()[:16]
        stamp = output(str(build_root / 'psx-title' / ('generator-' + key + '.json')))
        inputs.extend(dependencies)
        if stamp.is_file() and all(path(name).is_file() for name in generator.get('outputs', [])):
            previous = json.loads(stamp.read_text(encoding='utf-8'))
            if previous.get('fingerprint') == fingerprint:
                continue
        environment = os.environ.copy()
        environment['PYTHONPATH'] = str(roots['@ENGINE@'] / 'tools') + os.pathsep + environment.get('PYTHONPATH', '')
        subprocess.run(command, cwd=root, env=environment, check=True)
        if any(not path(name).is_file() for name in generator.get('outputs', [])):
            raise ValueError('Hook generator did not produce every declared output: ' + str(script))
        write(stamp, json.dumps(dict(fingerprint=fingerprint), sort_keys=True) + '\n')

    merge_catalog()

    for rewrite in build.get('source_rewrites', []):
        old = rewrite['before']
        if rewrite.get('source_glob'):
            matches = []
            for candidate in map(Path, sorted(glob.glob(str(root / rewrite['source_glob'])))):
                body = candidate.read_text(encoding='utf-8')
                if old in body:
                    matches.append((candidate, body))
            if len(matches) != 1:
                raise ValueError('Hook definition must occur in exactly one generated shard')
            source, text = matches[0]
        else:
            source = path(rewrite['source'])
            text = source.read_text(encoding='utf-8')
        if text.count(old) != 1:
            raise ValueError('Hook boundary is missing or ambiguous: ' + str(source))
        write(output(rewrite['reference']), text)
        write(output(rewrite['output']), text.replace(old, rewrite['after'], 1))
        inputs.append(source)
        if rewrite.get('replace_original'):
            build.setdefault('exclude_generated_sources', []).append(source.as_posix())

    for header in build.get('hash_headers', []):
        lines = []
        for macro, filename in header['values'].items():
            source = path(filename)
            digest = hashlib.sha256(source.read_bytes()).hexdigest()
            lines.append('#define ' + macro + ' "' + digest + '"\n')
            inputs.append(source)
        write(output(header['output']), ''.join(lines))

    for contract in build.get('contracts', []):
        files = [path(p) for p in contract.get('files', [])]
        for pattern in contract.get('globs', []):
            files.extend(map(Path,sorted(glob.glob(str(root / pattern)))))
        body = contract.get('prefix', '')
        for source in files:
            body += hashlib.sha256(source.read_bytes()).hexdigest() + '\n'
        digest = hashlib.sha256(body.encode('utf-8')).hexdigest()[:contract.get('length', 64)]
        value = contract.get('value_prefix', '') + digest
        build.setdefault('definitions', []).append(contract['macro'] + '="' + value + '"')
        inputs.extend(files)
    build['configure_inputs'] = sorted({str(p).replace('\\', '/') for p in inputs})
    for implementation in build.get('guest_implementations', []):
        files = implementation.setdefault('generated_sources', [])
        for pattern in implementation.pop('generated_globs', []):
            files.extend(sorted(glob.glob(str(root / pattern))))
