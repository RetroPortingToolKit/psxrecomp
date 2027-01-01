"""Read a title's data declaration for the shared build entry."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import sys

PLATFORM = Path(__file__).resolve().parents[1] / "external/shared-cores/recomp-platform-core"

# "external": the title ships its own launcher, so recomp-ui is neither
# fetched, built nor packaged.
LAUNCHERS = ("recomp-ui", "external")
DEFAULT_LAUNCHER = "recomp-ui"


def _read(root, default, variant):
    # The standalone declaration inspector also works in a tools-only export.
    if not (PLATFORM / "recomp_project.py").is_file():
        import tomllib
        return tomllib.loads((root / variant).read_text(encoding="utf-8-sig"))
    if str(PLATFORM) not in sys.path:
        sys.path.insert(0, str(PLATFORM))
    from recomp_project import project_data
    return project_data(root, default, variant=variant)


def load_title(root: Path, manifest: str = "title.toml") -> dict:
    root = root.resolve()
    data = _read(root, "title.toml", manifest)
    if data.get("inherits"):
        parent = root / data.pop("inherits")
        if not parent.resolve().is_relative_to(root):
            raise ValueError("Parent title data must remain in the title repository")
        base = _read(root, "title.toml", parent)
        for section, values in data.items():
            if isinstance(values, dict):
                base.setdefault(section, {}).update(values)
            else:
                base[section] = values
        data = base
    game_config = data.get("title", {}).get("game_config", "game.toml")
    game = _read(root, "game.toml", game_config)
    title = data.setdefault("title", {})
    title.setdefault("name", game["game"]["name"])
    title.setdefault("id", game["game"]["id"])
    title.setdefault("players", game["game"].get("players", 1))
    title.setdefault("window_title", title["name"])
    title.setdefault("executable", re.sub(r"[^A-Za-z0-9_-]", "_", title["name"]))
    title.setdefault("game_config", game_config)
    title["retail_bios_required"] = not game.get("runtime", {}).get("openbios", True)
    title.setdefault("diagnostics_id", title["id"].lower() + ".diagnostics")
    title.setdefault("preloaded_mods", "mods/preloaded")
    title.setdefault("version_file", "VERSION")
    title.setdefault("target", "psx-runtime")
    title.setdefault("launcher", DEFAULT_LAUNCHER)
    if title["launcher"] not in LAUNCHERS:
        raise ValueError("title.launcher must be one of: " + ", ".join(LAUNCHERS))
    if not re.fullmatch(r"[A-Za-z0-9_-]+", title["target"]):
        raise ValueError("Invalid title target name")
    generated = Path(game.get("recompiler", {}).get("out_dir", "build/generated/game"))
    if generated.is_absolute():
        raise ValueError("recompiler.out_dir must be relative to the title")
    generated = ((root / game_config).parent / generated).resolve()
    if not generated.is_relative_to(root / "build"):
        raise ValueError("recompiler.out_dir must be inside the title's build tree")
    title["generated_dir"] = generated.as_posix()
    stem = Path(game["game"]["exe"]).name
    title["dispatch"] = (generated / (stem + "_dispatch.c")).as_posix()
    title["dispatch_relative"] = (generated / (stem + "_dispatch.c")).relative_to(root).as_posix()
    title["full_glob"] = (generated / (stem + "_full_*.c")).as_posix()
    title["full_fallback"] = (generated / (stem + "_full.c")).as_posix()
    build = data.setdefault("build", {})
    sources = set(build.get("hook_sources", []))
    for pattern in build.get("hook_globs", []):
        sources.update(p.relative_to(root).as_posix() for p in root.glob(pattern) if p.is_file())
    sources.difference_update(build.get("exclude_hook_sources", []))
    build["hook_sources"] = sorted(sources)
    for value in (build["hook_sources"] + build.get("include_directories", []) +
                  build.get("c11_atomic_sources", [])):
        if not (root / value).resolve().is_relative_to(root):
            raise ValueError("Title hook paths must remain in the title repository")
    return data


def _quote(value) -> str:
    value = str(value)
    if "]===]" in value or "\x00" in value:
        raise ValueError("Unsupported CMake data delimiter")
    return "[===[" + value + "]===]"


def write_cmake(data: dict, output: Path) -> None:
    protected = re.compile(r'\b(?:PSX_HAS_TCP_DEBUG|PSX_HAS_DIAGNOSTIC_RINGS|PSX_QA_STOP_ON_MISS|PSX_HAS_SETUP_WIZARD|PSX_HAS_CODEGEN_SETUP_HOST|PSX_SETUP_WIZARD|PSXRECOMP_FORCE_SETUP_HOST)\b')
    def check_definitions(value, definition=False):
        if isinstance(value, dict):
            for key, child in value.items():
                check_definitions(child, definition or key.endswith('definitions') or key == 'macro')
        elif isinstance(value, list):
            for child in value:
                check_definitions(child, definition)
        elif definition and protected.search(str(value)):
            raise ValueError('QA and setup-wizard defines are owned by the engine build mode')
    check_definitions(data['build'])
    # Player-build exceptions: TCP control and diagnostic rings are separate.
    for key in ('release_tcp_debug', 'release_diag_rings', 'compression'):
        if key in data['build'] and type(data['build'][key]) is not bool:
            raise ValueError('build.%s must be a boolean' % key)
        data['build'].setdefault(key, False)
    rows = []
    for section in ("title", "build"):
        for key, value in data[section].items():
            if isinstance(value, dict) or (isinstance(value, list) and value and isinstance(value[0], dict)):
                continue
            values = value if isinstance(value, list) else [value]
            values = ["ON" if v is True else "OFF" if v is False else v for v in values]
            rows.append("set(PSXT_" + key.upper() + " " + " ".join(map(_quote, values)) + ")")
    implementations = data["build"].get("implementations", [])
    rows.append("set(PSXT_IMPLEMENTATION_COUNT " + str(len(implementations)) + ")")
    for index, implementation in enumerate(implementations):
        for key, value in implementation.items():
            values = value if isinstance(value, list) else [value]
            rows.append("set(PSXT_IMPL_" + str(index) + "_" + key.upper() + " " +
                        " ".join(map(_quote, values)) + ")")
    guests = data['build'].get('guest_implementations', [])
    rows.append('set(PSXT_GUEST_IMPLEMENTATION_COUNT ' + str(len(guests)) + ')')
    for index, implementation in enumerate(guests):
        for key, value in implementation.items():
            values = value if isinstance(value, list) else [value]
            rows.append('set(PSXT_GUEST_IMPL_' + str(index) + '_' + key.upper() + ' ' +
                        ' '.join(map(_quote, values)) + ')')
    for path, definitions in data["build"].get("source_definitions", {}).items():
        rows.append("set_property(SOURCE " + _quote(path) + " APPEND PROPERTY COMPILE_DEFINITIONS " +
                    " ".join(map(_quote, definitions)) + ")")
    for path, directories in data["build"].get("source_include_directories", {}).items():
        rows.append("set_property(SOURCE " + _quote(path) + " APPEND PROPERTY INCLUDE_DIRECTORIES " +
                    " ".join(map(_quote, directories)) + ")")
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text("\n".join(rows) + "\n", encoding="utf-8", newline="\n")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project-root", type=Path, required=True)
    parser.add_argument("--manifest", default="title.toml")
    parser.add_argument("--cmake", type=Path)
    parser.add_argument("--profile", choices=("ENHANCED", "REFERENCE"), default="ENHANCED")
    parser.add_argument("--prepare", action="store_true")
    args = parser.parse_args()
    data = load_title(args.project_root, args.manifest)
    if args.cmake:
        from title_build_data import prepare
        prepare(data, args.project_root.resolve(), args.cmake.resolve().parents[1], args.profile,
                effects=args.prepare)
        write_cmake(data, args.cmake)
    else:
        print(json.dumps(data, indent=2))


if __name__ == "__main__":
    main()
