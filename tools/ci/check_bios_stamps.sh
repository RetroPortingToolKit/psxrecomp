#!/usr/bin/env bash
# Compare each locally generated BIOS backend's stamp with the fingerprint
# computed on THIS machine, and on mismatch print the per-input digests so the
# disagreement is attributable (which file, not just "stale"). runtime.cmake
# performs the same comparison at configure (PSXRECOMP_BIOS_STALE_FATAL in
# CI); this runs first so the failure is readable.
#
# Usage: check_bios_stamps.sh [--framework psxrecomp] [stem...]
# Default: every stem that has a build/bios/<stem>.emitter.sha. Retail backends
# (SCPH1001, ...) are gitignored -- generated from a dump, never committed -- so
# a clean CI checkout checks inputs and runtime configure generates its stamp.
# Name a stem explicitly to require it.
set -euo pipefail
FRAMEWORK="psxrecomp"
if [[ "${1:-}" == "--framework" ]]; then FRAMEWORK="${2:?}"; shift 2; fi
FRAMEWORK="$(cd "${FRAMEWORK}" && pwd)"
GENERATED="${FRAMEWORK}/build/bios"
if [[ "${1:-}" == "--generated-dir" ]]; then GENERATED="${2:?}"; shift 2; fi
STEMS=("$@")
if [[ ${#STEMS[@]} -eq 0 ]]; then
  for f in "${GENERATED}"/*.emitter.sha; do
    [[ -f "${f}" ]] || continue
    b="$(basename "${f}")"; STEMS+=("${b%.emitter.sha}")
  done
  if [[ ${#STEMS[@]} -eq 0 ]]; then
    # A clean checkout has inputs, not recompiler output. Runtime configure
    # generates the backend and checks its stamp before compiling it.
    (cd "${FRAMEWORK}" && bash tools/bios_emitter_fingerprint.sh bios/OpenBIOS.toml)
    echo "OpenBIOS: inputs readable; generation and stamp check occur in the runtime build tree"
    exit 0
  fi
fi
rc=0
for stem in "${STEMS[@]}"; do
  stamp_file="${GENERATED}/${stem}.emitter.sha"
  profile="bios/${stem}.toml"
  if [[ ! -f "${stamp_file}" ]]; then echo "error: ${stamp_file} missing" >&2; rc=1; continue; fi
  stamp="$(tr -d '[:space:]' < "${stamp_file}")"
  now="$(cd "${FRAMEWORK}" && bash tools/bios_emitter_fingerprint.sh "${profile}")"
  if [[ "${stamp}" == "${now}" ]]; then
    echo "${stem}: stamp current (${now:0:12})"
  else
    echo "error: ${stem}: stamp ${stamp:0:12} != fingerprint ${now:0:12} on this machine" >&2
    echo "  for an expected output-neutral edit: bash tools/regen_bios.sh --compare --config ${profile}" >&2
    echo "  this rebuilds and byte-compares fresh output before refreshing the stamp; missing inputs remain unverified" >&2
    echo "  per-input digests on this machine:" >&2
    (cd "${FRAMEWORK}" && PSXRECOMP_FP_DEBUG=1 bash tools/bios_emitter_fingerprint.sh "${profile}" 2>&1 >/dev/null | sed 's/^/    /') >&2
    echo "  tools: $(command -v bash) $(bash --version | head -1); $(command -v sha256sum); $(command -v tr)" >&2
    echo "  core.autocrlf=$(git -C "${FRAMEWORK}" config --get core.autocrlf || echo unset)" >&2
    rc=1
  fi
done
exit "${rc}"
