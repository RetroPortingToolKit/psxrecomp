#!/usr/bin/env python3
"""Create a portable release ZIP from a staged directory.

PowerShell's Compress-Archive writes Windows backslashes into entry names.
They are tolerated by Explorer, but are not valid ZIP path separators and
break several Unix extractors. This helper always emits sorted POSIX names.
"""

from __future__ import annotations

import argparse
import datetime as dt
from pathlib import Path
import sys
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "external/shared-cores/recomp-platform-core"))
from recomp_archive import sha256, stage_payload, write_entries


def _zip_datetime(path: Path) -> tuple[int, int, int, int, int, int]:
    stamp = dt.datetime.fromtimestamp(path.stat().st_mtime)
    if stamp.year < 1980:
        stamp = stamp.replace(year=1980, month=1, day=1, hour=0, minute=0, second=0)
    return stamp.year, stamp.month, stamp.day, stamp.hour, stamp.minute, stamp.second


def create_release_zip(source: Path, output: Path, *, prefix="", manifest=None) -> None:
    source = source.resolve()
    output = output.absolute()
    if not source.is_dir():
        raise ValueError(f"source is not a directory: {source}")
    try:
        output.resolve().relative_to(source)
    except ValueError:
        pass
    else:
        raise ValueError("output ZIP must not be inside the staged source tree")

    output.parent.mkdir(parents=True, exist_ok=True)
    names = sorted(path.relative_to(source).as_posix() for path in source.rglob("*") if path.is_file())
    if any("\\" in name for name in names):
        raise ValueError("Invalid ZIP entry name")
    metadata = {}
    if manifest is not None:
        metadata = dict(
            hashes={**manifest["files"], "RELEASE_MANIFEST.json": sha256(source / "RELEASE_MANIFEST.json")},
            version=manifest["version"],
            sources={name: manifest[name] for name in ("source_commit", "framework_commit", "recomp_ui_commit")},
            notices=("bios/OpenBIOS.LICENSE", "licenses/psxrecomp-LICENSE"))
    data = stage_payload(source, files=names, **metadata)

    def entry_info(name, path):
        info = zipfile.ZipInfo(name, _zip_datetime(path))
        info.compress_type = zipfile.ZIP_DEFLATED
        info.create_system = 3
        info.external_attr = (path.stat().st_mode & 0xFFFF) << 16
        return info

    write_entries(output, data, info_factory=entry_info, prefix=prefix, level=9, exclusive=False)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--source", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    create_release_zip(args.source, args.output)
    print(args.output.resolve())
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
