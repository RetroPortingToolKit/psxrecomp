"""Shared add-title, generation and build entry; packaging is package_title_release.py."""
from __future__ import annotations
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
from title_project import load_title

ENGINE = Path(__file__).resolve().parents[1]

def run(argv, root):
    print("+ " + subprocess.list2cmdline(list(map(str, argv))), flush=True)
    subprocess.run(list(map(str, argv)), cwd=root, check=True)

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("command", choices=("add", "generate", "build"))
    parser.add_argument("--project-root", type=Path, required=True)
    parser.add_argument("--disc", default="")
    parser.add_argument("--mode", choices=("quick", "release", "debug", "REFERENCE", "qa"), default="quick")
    parser.add_argument("--cmake", default=shutil.which("cmake") or "cmake")
    parser.add_argument("--jobs", type=int, default=min(8, max(1, (os.cpu_count() or 2) // 2)))
    parser.add_argument("--cmake-arg", action="append", default=[])
    args = parser.parse_args()
    root = args.project_root.resolve()
    if args.command == "add":
        if not args.disc:
            parser.error("add needs --disc pointing to the original disc")
        root.mkdir(parents=True, exist_ok=True)
        if any((root / p).exists() for p in ("game.toml", "title.toml", "CMakeLists.txt")):
            parser.error("add will not overwrite an existing title")
        if not (root / '.git').exists():
            run(['git', 'init', root], root)
        for dependency in ('psxrecomp', 'recomp-ui'):
            if not (root / dependency).exists():
                run(['git', 'submodule', 'add', 'https://github.com/RetroPortingToolKit/' + dependency + '.git', dependency], root)
        run([sys.executable, ENGINE / "tools/new_project_layout/probe_disc.py", args.disc,
             "--write-game-toml", root / "game.toml", "--write-seeds", root / "seeds/ghidra_funcs.txt"], root)
        config = (root / "game.toml").read_text(encoding="utf-8")
        config = config.replace('out_dir = "generated"', 'out_dir = "build/generated/game"')
        (root / "game.toml").write_text(config, encoding="utf-8", newline="\n")
        (root / "title.toml").write_text('[title]\n[build]\n', encoding="utf-8")
        (root / "CMakeLists.txt").write_text('cmake_minimum_required(VERSION 3.20)\nproject(PSXTitle C CXX)\n'
            'set(PSXRECOMP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/psxrecomp" CACHE PATH "Shared engine")\n'
            'include("${PSXRECOMP_ROOT}/cmake/PsxTitle.cmake")\npsxrecomp_add_title()\n', encoding="utf-8")
        (root / ".gitignore").write_text('build/\ndisc/\nsaves/\n*.mcr\n', encoding="utf-8")
    data = load_title(root)
    emitters = root / "build/emitters"
    run([args.cmake, "-S", ENGINE / "recompiler", "-B", emitters, "-G", "Ninja",
         "-DCMAKE_BUILD_TYPE=Release", "-DBUILD_TESTING=OFF"], root)
    run([args.cmake, "--build", emitters, "--target", "psxrecomp-game", "psxrecomp-bios",
         "--parallel", str(args.jobs)], root)
    suffix = ".exe" if os.name == "nt" else ""
    os.environ["PSXRECOMP_GAME"] = str(emitters / ("psxrecomp-game" + suffix))
    os.environ["PSXRECOMP_BIOS"] = str(emitters / ("psxrecomp-bios" + suffix))
    os.environ["CMAKE_BUILD_PARALLEL_LEVEL"] = str(args.jobs)
    os.environ["PSXRECOMP_AOT_WORKERS"] = str(args.jobs)
    generation = [sys.executable, ENGINE / "psxrecomp_cli.py", "generate", "--project-root", root,
                  "--config", data["title"]["game_config"]]
    if args.disc:
        generation += ["--disc", args.disc]
    run(generation, root)
    if args.command == "build":
        build = root / "build" / args.mode
        options = ["-DPSXRECOMP_ROOT=" + ENGINE.as_posix(), "-DPSX_BUILD_MODE=" + args.mode,
                   "-DCMAKE_BUILD_TYPE=" + ("Release" if args.mode == "release" else "Debug"),
                   "-DPython3_EXECUTABLE=" + Path(sys.executable).as_posix(), *args.cmake_arg]
        rebuild = [sys.executable, ENGINE / "psxrecomp_cli.py", "rebuild", "--project-root", root,
                   "--config", data["title"]["game_config"], "--build-dir", build, "--no-pgo"]
        if args.disc:
            rebuild += ["--disc", args.disc]
        rebuild += ["--cmake-extra=" + option for option in options]
        run(rebuild, root)

if __name__ == "__main__":
    main()
