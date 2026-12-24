#!/usr/bin/env python3
"""Guard the caller-selected recomp-ui root against game-root replacement, and
PSX_RECOMP_UI=OFF against picking up a recomp-ui the caller did not select."""

from pathlib import Path
import re
import shutil
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[2]
RUNTIME_CMAKE = ROOT / "runtime" / "runtime.cmake"


def main() -> None:
    text = RUNTIME_CMAKE.read_text(encoding="utf-8")
    function_fallback = """if(PSX_RECOMP_UI AND (NOT RECOMP_UI_ROOT OR RECOMP_UI_ROOT STREQUAL \"\")
       AND EXISTS \"${CMAKE_CURRENT_SOURCE_DIR}/recomp-ui/recomp_ui.cmake\")"""
    module_fallback = """if(PSX_RECOMP_UI AND (NOT RECOMP_UI_ROOT OR RECOMP_UI_ROOT STREQUAL \"\"))
    if(EXISTS \"${CMAKE_SOURCE_DIR}/recomp-ui/recomp_ui.cmake\")"""
    assert function_fallback in text, (
        "the game-runtime function must preserve an explicit RECOMP_UI_ROOT "
        "before falling back to the game-root recomp-ui"
    )
    assert module_fallback in text, (
        "the runtime module must preserve an explicit RECOMP_UI_ROOT before "
        "falling back to the game-root recomp-ui"
    )
    check_configured_root(text)


def check_configured_root(text: str) -> None:
    """Configure a game that has a recomp-ui checkout, with both real blocks."""
    cmake = shutil.which("cmake")
    if not cmake:
        print("SKIP: no cmake on PATH; configured roots not checked")
        return
    module = re.search(r'^option\(PSX_RECOMP_UI .*?(?=^set\(PSXRECOMP_RUNTIME_SOURCES)', text, re.S | re.M)
    function = re.search(r'^    if\(PSX_RECOMP_UI AND \(NOT RECOMP_UI_ROOT.*?^    endif\(\)\n', text, re.S | re.M)
    assert module and function, "recomp-ui root selection not found in runtime.cmake"
    with tempfile.TemporaryDirectory() as temporary:
        game = Path(temporary).resolve()
        for checkout in ("recomp-ui", "chosen"):
            (game / checkout).mkdir()
            (game / checkout / "recomp_ui.cmake").write_text("")
        (game / "CMakeLists.txt").write_text(
            "cmake_minimum_required(VERSION 3.20)\nproject(RecompUiRoot NONE)\n"
            + module.group(0) + function.group(0)
            + 'message(STATUS "ROOT=[${RECOMP_UI_ROOT}]")\n', encoding="utf-8")

        def root(tree: str, *options: str) -> str:
            result = subprocess.run([cmake, "-S", str(game), "-B", str(game / tree), *options],
                                    capture_output=True, text=True)
            assert result.returncode == 0, result.stdout + result.stderr
            return re.search(r"ROOT=\[(.*)\]", result.stdout).group(1)

        found, chosen = (game / "recomp-ui").as_posix(), (game / "chosen").as_posix()
        assert root("on") == found, "the default build must use the game's recomp-ui"
        assert root("on", "-DPSX_RECOMP_UI=OFF") == "", "ON then OFF must drop the found root"
        assert root("on", "-DPSX_RECOMP_UI=ON") == found, "OFF then ON must find it again"
        assert root("off", "-DPSX_RECOMP_UI=OFF") == "", "OFF must not pick up the game's recomp-ui"
        assert root("named", "-DPSX_RECOMP_UI=OFF", "-DRECOMP_UI_ROOT=" + chosen) == chosen, (
            "a root the caller names still supplies the F7 browser to an OFF build")


if __name__ == "__main__":
    main()
