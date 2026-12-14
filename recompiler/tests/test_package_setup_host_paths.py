"""package_setup_host.sh: project-path defaults and the CMake reference gate.

1. The default title file list (CMakeLists.txt, game.toml, VERSION, ...)
   applies unless the CALLER named project paths. The mods catalog the
   packager appends to PROJECT_DIRS itself must not count as a caller choice
   (it used to, so a default run staged no game.toml and failed the BIOS
   policy check).
2. The "CMakeLists.txt references paths that are not staged" gate ignores
   commented-out lines and references into generated/, which the packager
   removes from the stage and the player's first-run Generate writes.
3. The framework tree drops only its top-level generated/ (rsync exclude
   anchored), not vendored headers such as rabbitizer's include/generated.
"""
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[2]
SRC = (ROOT / "tools" / "package_setup_host.sh").read_text(encoding="utf-8")


def pos(needle):
    i = SRC.find(needle)
    assert i >= 0, f"missing: {needle!r}"
    return i


capture = pos('CALLER_PROJECT_PATHS=$(( ${#PROJECT_FILES[@]} + ${#PROJECT_DIRS[@]} ))')
mods_append = pos('    PROJECT_DIRS+=("mods")')
assert capture < mods_append, "caller choice must be captured before mods is appended"
assert capture > pos("--project-dir) PROJECT_DIRS+="), "capture must follow argument parsing"
default = pos('if [[ "${CALLER_PROJECT_PATHS}" -eq 0 ]]; then\n  PROJECT_FILES=(CMakeLists.txt game.toml VERSION)')
assert default > mods_append
assert not re.search(r'if \[\[ \$\{#PROJECT_FILES\[@\]\} -eq 0 && \$\{#PROJECT_DIRS\[@\]\} -eq 0 \]\]', SRC), \
    "defaults must not depend on PROJECT_DIRS after mods was appended"

gate = SRC[pos('missing_refs=()'):pos('if (( ${#missing_refs[@]} )); then')]
assert 'case "${rel}" in generated/*) continue ;; esac' in gate, \
    "references into generated/ are produced by first-run Generate"
assert "grep -vE '^[[:space:]]*#' \"${cml}\"" in gate, \
    "commented-out CMake lines are not references"
assert pos('rm -rf "${STAGE}/generated"') < pos('missing_refs=()'), \
    "the stage drops generated/ before the gate runs"
tree = SRC[pos('copy_tree_filtered "${ROOT}/psxrecomp"'):pos('copy_tree_filtered "${ROOT}/recomp-ui"')]
assert "--exclude '/generated'" in tree and "--exclude 'generated'" not in tree, \
    "only the framework's top-level generated/ is dropped; vendored generated/ headers ship"
print("PASS: package_setup_host project paths and reference gate")
