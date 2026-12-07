#!/usr/bin/env bash
# Regenerate the BIOS sources linked by one configured runtime build.
# Usage: tools/regen_bios.sh --runtime-build <build> [--config bios/OpenBIOS.toml] [--compare]
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"
PROFILE="bios/OpenBIOS.toml"
COMPARE_ONLY=0
RUNTIME_BUILD="${PSXRECOMP_RUNTIME_BUILD:-}"
while [ $# -gt 0 ]; do
    case "$1" in
        --compare) COMPARE_ONLY=1; shift ;;
        --config|--runtime-build)
            [ $# -ge 2 ] || { echo "regen_bios: $1 requires a value" >&2; exit 2; }
            if [ "$1" = --config ]; then PROFILE="$2"; else RUNTIME_BUILD="$2"; fi
            shift 2 ;;
        *) echo "regen_bios: unrecognized argument: $1" >&2; exit 2 ;;
    esac
done
[ -f "$RUNTIME_BUILD/CMakeCache.txt" ] || {
    echo "regen_bios: --runtime-build must name a configured runtime build" >&2; exit 2;
}
cache_value() {
    sed -n "s/^$1:[^=]*=//p" "$RUNTIME_BUILD/CMakeCache.txt" | tr -d '\r' | head -1
}
toml_value() {
    sed -n "s/^[[:space:]]*$1[[:space:]]*=[[:space:]]*\"\([^\"]*\)\".*/\1/p" "$PROFILE" | head -1
}
OUT="$(cache_value PSXRECOMP_BIOS_GENERATED_DIR)"
BUILD="$(cache_value PSXRECOMP_BIOS_EMITTER_BUILD_DIR)"
[ -n "$OUT" ] && [ -f "$BUILD/CMakeCache.txt" ] || {
    echo "regen_bios: runtime cache lacks its BIOS output or configured emitter tree" >&2; exit 2;
}
if [ "$COMPARE_ONLY" -eq 1 ]; then
    if [ -n "${PSXRECOMP_BIOS_ROM:-}${PSXRECOMP_BIOS_SEEDS:-}${PSXRECOMP_BIOS_OUT:-}" ]; then
        echo "regen_bios: unverified: --compare requires a pinned profile, not legacy env overrides" >&2
        exit 4
    fi
    [ -f "$PROFILE" ] || { echo "regen_bios: unverified: profile missing: $PROFILE" >&2; exit 4; }
    _compare_pin="$(toml_value sha256)"
    if [[ ! "$_compare_pin" =~ ^[[:xdigit:]]{64}$ ]]; then
        echo "regen_bios: unverified: --compare requires the profile's quoted image sha256 pin" >&2
        exit 4
    fi
    # A configured tree for another checkout can build successfully but cannot
    # certify this checkout's fingerprint. Resolve native Windows paths too.
    _compare_source_dir=$(sed -n 's/^CMAKE_HOME_DIRECTORY:INTERNAL=//p' "$BUILD/CMakeCache.txt" | tr -d '\r' | head -1)
    if command -v cygpath >/dev/null 2>&1; then
        _compare_source_dir=$(cygpath -u "$_compare_source_dir")
    fi
    if [ ! -d "$_compare_source_dir" ] ||
       [ "$(cd "$_compare_source_dir" && pwd -P)" != "$(cd "$ROOT/recompiler" && pwd -P)" ]; then
        echo "regen_bios: unverified: $BUILD is configured for another recompiler source tree" >&2
        exit 4
    fi
    _compare_before=$("$BASH" "$ROOT/tools/bios_emitter_fingerprint.sh" "$PROFILE")
fi

# 1. Build the emitter FRESH so the regen always reflects current source.
echo "regen_bios: building psxrecomp-bios in $BUILD"
cmake --build "$BUILD" --target psxrecomp-bios >/dev/null

EXE="$BUILD/psxrecomp-bios.exe"; [ -f "$EXE" ] || EXE="$BUILD/psxrecomp-bios"
[ -f "$EXE" ] || { echo "regen_bios: psxrecomp-bios not found in $BUILD after build"; exit 1; }

if [ -n "${PSXRECOMP_BIOS_ROM:-}${PSXRECOMP_BIOS_SEEDS:-}${PSXRECOMP_BIOS_OUT:-}" ]; then
    # 2a. Legacy env-override regen (positional invocation, profile bypassed).
    BIOS="${PSXRECOMP_BIOS_ROM:-bios/SCPH1001.BIN}"
    SEEDS="${PSXRECOMP_BIOS_SEEDS:-recompiler/seeds/phase2_ghidra_seeds.json}"
    OUT="${PSXRECOMP_BIOS_OUT:-generated}"
    STEM="${PSXRECOMP_BIOS_STEM:-SCPH1001}"
    echo "regen_bios: emit-full $BIOS -> $OUT (seeds: $SEEDS) [env-override mode]"
    mkdir -p "$OUT"
    "$EXE" "$BIOS" "$OUT" --emit-full "$SEEDS"
else
    # 2b. Profile-driven regen (the canonical path).
    [ -f "$PROFILE" ] || { echo "regen_bios: profile not found: $PROFILE"; exit 1; }
    # OUT comes from the runtime cache, never the profile default.
    STEM="$(toml_value out_stem)"
    [ -n "$STEM" ] || { echo "regen_bios: no out_stem in $PROFILE"; exit 1; }
    if [ "$COMPARE_ONLY" -eq 1 ] && [[ ! "$STEM" =~ ^[A-Za-z0-9_][A-Za-z0-9_.-]*$ ]]; then
        echo "regen_bios: unverified: --compare requires a flat out_stem, without path separators" >&2
        exit 4
    fi
    echo "regen_bios: emit-full --config $PROFILE (stem: $STEM)"
    mkdir -p "$OUT"
    if [ "$COMPARE_ONLY" -eq 1 ]; then
        # Compare a genuinely fresh output set: emitting over generated/ would
        # conceal files the generator stopped producing. Include underscore
        # and dot suffixes so an added/removed C file or header is not ignored.
        shopt -s nullglob
        _compare_old=("$OUT/${STEM}_"*.c "$OUT/${STEM}_"*.h "$OUT/${STEM}."*.c "$OUT/${STEM}."*.h)
        if [ ${#_compare_old[@]} -eq 0 ]; then
            echo "regen_bios: unverified: no previous $STEM C/h output; run normal regeneration first" >&2
            exit 4
        fi
        _compare_tmp_root=$(cd "${TMPDIR:-/tmp}" && pwd -P)
        # A PATH utility may come from another MSYS installation, whose /tmp
        # names a different directory. Use this shell's own converter so the
        # native emitter and every comparison utility see the same files.
        if [ -x "${BASH%/*}/cygpath" ]; then
            _compare_tmp_root=$("${BASH%/*}/cygpath" -m "$_compare_tmp_root")
        fi
        _compare_dir=$(mktemp -d "$_compare_tmp_root/psx-bios-compare.XXXXXXXX")
        _compare_stamp_tmp=""
        cleanup_compare() {
            # Only this fresh directory is owned. Never recurse through an
            # unexpected directory/link or remove protected/unexpected trees.
            if [[ "$_compare_dir" != "$_compare_tmp_root"/psx-bios-compare.* ]] ||
               [ -L "$_compare_dir" ]; then
                echo "regen_bios: retained unexpected comparison path $_compare_dir" >&2
                return
            fi
            _compare_entries=("$_compare_dir"/* "$_compare_dir"/.[!.]* "$_compare_dir"/..?*)
            for _entry in "${_compare_entries[@]}"; do
                if [ ! -f "$_entry" ] || [ -L "$_entry" ]; then
                    echo "regen_bios: retained comparison directory with unexpected entry: $_compare_dir" >&2
                    return
                fi
            done
            if [ ${#_compare_entries[@]} -gt 0 ]; then rm -- "${_compare_entries[@]}"; fi
            rmdir -- "$_compare_dir"
            if [ -n "$_compare_stamp_tmp" ] && [ -f "$_compare_stamp_tmp" ]; then
                rm -- "$_compare_stamp_tmp"
            fi
        }
        trap cleanup_compare EXIT
        if ! "$EXE" --config "$PROFILE" --out-dir "$_compare_dir"; then
            echo "regen_bios: $STEM unverified: regeneration failed; previous output/stamp unchanged" >&2
            exit 4
        fi
        _compare_after=$("$BASH" "$ROOT/tools/bios_emitter_fingerprint.sh" "$PROFILE")
        if [ "$_compare_before" != "$_compare_after" ]; then
            echo "regen_bios: $STEM unverified: inputs changed during build/regeneration; stamp unchanged" >&2
            exit 4
        fi
        _compare_new=("$_compare_dir/${STEM}_"*.c "$_compare_dir/${STEM}_"*.h "$_compare_dir/${STEM}."*.c "$_compare_dir/${STEM}."*.h)
        if [ ${#_compare_new[@]} -eq 0 ]; then
            echo "regen_bios: $STEM unverified: no fresh C/h output; stamp unchanged" >&2
            exit 4
        fi
        _compare_changed=0
        for _file in "${_compare_new[@]}"; do
            _name=${_file##*/}
            _compare_result=0
            if [ -L "$_file" ] || [ ! -f "$OUT/$_name" ] || [ -L "$OUT/$_name" ]; then
                _compare_result=1
            else
                cmp -s "$_file" "$OUT/$_name" || _compare_result=$?
                if [ "$_compare_result" -gt 1 ]; then
                    echo "regen_bios: $STEM unverified: cannot compare $_name; previous output/stamp unchanged" >&2
                    exit 4
                fi
            fi
            if [ "$_compare_result" -eq 1 ]; then
                echo "regen_bios: $STEM generated output changed: $_name" >&2
                _compare_changed=1
            fi
        done
        for _file in "${_compare_old[@]}"; do
            if [ ! -f "$_compare_dir/${_file##*/}" ]; then
                echo "regen_bios: $STEM generated output removed: ${_file##*/}" >&2
                _compare_changed=1
            fi
        done
        if [ "$_compare_changed" -ne 0 ]; then
            echo "regen_bios: $STEM output changed; previous output/stamp unchanged. Run normal regeneration and review the change." >&2
            exit 3
        fi
        _compare_stamp_tmp=$(mktemp "$OUT/${STEM}.emitter.sha.XXXXXXXX")
        printf '%s\n' "$_compare_after" > "$_compare_stamp_tmp"
        mv -- "$_compare_stamp_tmp" "$OUT/$STEM.emitter.sha"
        _compare_stamp_tmp=""
        echo "regen_bios: $STEM output-neutral (${#_compare_new[@]} C/h files); verified fingerprint refreshed"
        exit 0
    fi
    "$EXE" --config "$PROFILE" --out-dir "$OUT"
fi

# 3. Record the emitter fingerprint so the build can detect future drift. MUST
#    match runtime/runtime.cmake's staleness check invocation (same profile arg).
"$BASH" "$ROOT/tools/bios_emitter_fingerprint.sh" "$PROFILE" > "$OUT/$STEM.emitter.sha"
echo "regen_bios: wrote fingerprint $OUT/$STEM.emitter.sha"
echo "regen_bios: done ($(grep -m1 -o 'Dispatch entries: [0-9]*' "$OUT/${STEM}_dispatch.c" || echo '?'))"
