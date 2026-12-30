#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Runs each display mod of the kit over its case set (cases/ships.json for API 1.0 displays, tests/same-draws/ships_v11.json
# for API 1.1 displays) across every built target (.dll, .so, .wasm) and compares what they draw with each other and with
# the stored baseline beside this file, <mod>.txt.
#
#   tests/same-draws/run.sh [--store] [mod ...]     --store writes the stored baselines anew
#
# Env:
#   MINGW_BIN   as kit/build.sh takes it
#   LINUX_CXX   Linux x86_64 C++ compiler (for building .so and native Linux runner)
#   WASI_SDK    as kit/build.sh takes it
#   TARGETS     optional subset passed to kit/build.sh (dll,so,wasm)
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../.." && pwd)"
export MINGW_BIN="${MINGW_BIN:-/c/Tools/msys2/mingw64/bin}"
export PATH="$MINGW_BIN:$PATH"

store=0
[ "${1:-}" = "--store" ] && { store=1; shift; }
[ $# -gt 0 ] || set -- displays

tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

OUT="$tmp/mods" "$root/kit/build.sh" "$@" >&2

host_os="$(uname -s)"
has_win=0
has_linux=0
if [ -x "$MINGW_BIN/g++" ] || [ -x "$MINGW_BIN/g++.exe" ]; then
  "$MINGW_BIN/g++" -std=c++17 -O2 -Wall -Wextra -static -I"$root/api" -o "$tmp/native.exe" "$here/native.cpp"
  has_win=1
fi
if [ "$host_os" = "Linux" ] && command -v g++ >/dev/null 2>&1; then
  g++ -std=c++17 -O2 -Wall -Wextra -I"$root/api" -o "$tmp/native_so" "$here/native.cpp" -ldl
  has_linux=1
fi

failed=0
compared=()
for id in "$@"; do
  mod_json="$tmp/mods/$id/mod.json"
  dll="$(node -e 'console.log(JSON.parse(require("fs").readFileSync(process.argv[1], "utf8")).native ?? "")' "$mod_json")"
  so="$(node -e 'const m = JSON.parse(require("fs").readFileSync(process.argv[1], "utf8")); console.log(m.native_linux || (m.id + ".so"))' "$mod_json")"
  preview="$(node -e 'console.log(JSON.parse(require("fs").readFileSync(process.argv[1], "utf8")).preview ?? "")' "$mod_json")"

  # Determine which ship case sets overlap this mod's declared display kinds.
  case_sets="$(node -e '
    const fs = require("fs"), path = require("path");
    const [modJson, v10Path, v11Path] = process.argv.slice(1);
    const mod = JSON.parse(fs.readFileSync(modJson, "utf8"));
    const kinds = new Set((mod.displays || []).map((d) => d.kind));
    const hasV10 = JSON.parse(fs.readFileSync(v10Path, "utf8")).displays.some((d) => kinds.has(d.kind));
    const hasV11 = JSON.parse(fs.readFileSync(v11Path, "utf8")).displays.some((d) => kinds.has(d.kind));
    if (hasV10 && hasV11) {
      console.log(`v10|${v10Path}|`);
      console.log(`v11|${v11Path}|_v11`);
    } else if (hasV10) {
      console.log(`v10|${v10Path}|`);
    } else if (hasV11) {
      console.log(`v11|${v11Path}|`);
    }
  ' "$mod_json" "$root/cases/ships.json" "$here/ships_v11.json")"

  if [ -z "$case_sets" ]; then
    echo "same-draws: $id has no matching display cases" >&2
    failed=1
    continue
  fi

  while IFS='|' read -r tag ships_path suffix; do
    [ -n "$tag" ] || continue
    stem="${id}${suffix}"
    node "$here/pack.mjs" "$mod_json" "$tmp/$stem.cases" "$ships_path"

    ref=""
    ref_label=""
    targets_run=()

    if [ "$has_win" = 1 ] && [ -n "$dll" ] && [ -f "$tmp/mods/$id/$dll" ]; then
      "$tmp/native.exe" "$tmp/mods/$id/$dll" "$tmp/$stem.cases" > "$tmp/$stem.dll.txt"
      targets_run+=("dll")
      [ -z "$ref" ] && { ref="$tmp/$stem.dll.txt"; ref_label="dll"; }
    fi

    if [ "$has_linux" = 1 ] && [ -f "$tmp/mods/$id/$so" ]; then
      "$tmp/native_so" "$tmp/mods/$id/$so" "$tmp/$stem.cases" > "$tmp/$stem.so.txt"
      targets_run+=("so")
      if [ -z "$ref" ]; then
        ref="$tmp/$stem.so.txt"; ref_label="so"
      elif ! diff --strip-trailing-cr "$ref" "$tmp/$stem.so.txt" > "$tmp/$stem.so.diff"; then
        echo "same-draws: $stem differs between $ref_label (<) and so (>):" >&2
        head -n 20 "$tmp/$stem.so.diff" | cut -c1-300 >&2
        failed=1
      fi
    fi

    if [ -n "$preview" ] && [ -f "$tmp/mods/$id/$preview" ]; then
      node "$here/preview.mjs" "$tmp/mods/$id" "$ships_path" > "$tmp/$stem.wasm.txt"
      targets_run+=("wasm")
      if [ -z "$ref" ]; then
        ref="$tmp/$stem.wasm.txt"; ref_label="wasm"
      elif ! diff --strip-trailing-cr "$ref" "$tmp/$stem.wasm.txt" > "$tmp/$stem.wasm.diff"; then
        echo "same-draws: $stem differs between $ref_label (<) and wasm (>):" >&2
        head -n 20 "$tmp/$stem.wasm.diff" | cut -c1-300 >&2
        failed=1
      fi
    fi

    if [ -z "$ref" ]; then
      echo "same-draws: $stem produced no runnable target" >&2
      failed=1
      continue
    fi

    compared=("${targets_run[@]}")
    if [ "$store" = 1 ]; then
      cp "$ref" "$here/$stem.txt"
    elif ! diff --strip-trailing-cr "$here/$stem.txt" "$ref" > "$tmp/$stem.diff"; then
      echo "same-draws: $stem doesn't match stored $stem.txt (stored <, $ref_label >):" >&2
      head -n 20 "$tmp/$stem.diff" | cut -c1-300 >&2
      failed=1
    fi
  done <<< "$case_sets"
done
[ "$failed" = 0 ] || exit 1
echo "same-draws: $# mods, targets=[${compared[*]}], equal"
