#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Builds mods from one source each, for Windows (DLL), Linux x86_64 (.so), and Drydock's Preview (WebAssembly).
#
#   kit/build.sh [folder ...]
#     With no arguments, builds the full kit:
#     displays announcer part-fx immersion voice-default immersive-npcs
#
# A mod's folder has mod.json and its .c and .cpp files. Out come build/mods/<id>/ with mod.json and the built
# binaries for the selected targets; not signed (tools/sign.mjs). A mod without `wasm` or `preview` in mod.json gets no .wasm.
# Existing API 1.0 mods (status, radar, damage, empty) build unchanged; when building .so for a mod without
# `native_linux` in mod.json, the output filename defaults to <id>.so without modifying mod.json.
#
# MINGW_BIN   folder of a MinGW-w64 GCC 11 or later (g++, gcc, objdump)
# LINUX_CXX   Linux x86_64 C++ compiler (default: g++ on Linux, or x86_64-linux-gnu-g++ if found)
# LINUX_CC    Linux x86_64 C compiler (default: gcc on Linux, or x86_64-linux-gnu-gcc if found)
# WASI_SDK    folder of a wasi-sdk 25 or later (bin/clang++, share/wasi-sysroot)
# TARGETS     comma-separated subset of dll,so,wasm (default: auto-detect available toolchains)
# CLIENT_DIR  the client's install folder, only read: what each DLL imports is looked up in the client's own DLLs
# CLIENT_LINUX the Linux client's folder, only read: what each .so asks for is held against what the client asks for
# OUT         where it goes in place of build/mods
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
root="$(dirname "$here")"
MINGW_BIN="${MINGW_BIN:-/c/Tools/msys2/mingw64/bin}"
WASI_SDK="${WASI_SDK:-$HOME/Projects/tools-dl/wasi-sdk-35/sdk}"
out="${OUT:-$root/build/mods}"
export PATH="$MINGW_BIN:$PATH"

# Detect host OS and compilers.
host_os="$(uname -s)"
win_cxx=""
win_cc=""
if [ -x "$MINGW_BIN/g++" ] || [ -x "$MINGW_BIN/g++.exe" ]; then
  win_cxx="$MINGW_BIN/g++"
  win_cc="$MINGW_BIN/gcc"
elif command -v x86_64-w64-mingw32-g++ >/dev/null 2>&1; then
  win_cxx="x86_64-w64-mingw32-g++"
  win_cc="x86_64-w64-mingw32-gcc"
fi

linux_cxx="${LINUX_CXX:-}"
linux_cc="${LINUX_CC:-}"
if [ -z "$linux_cxx" ]; then
  if [ "$host_os" = "Linux" ] && command -v g++ >/dev/null 2>&1; then
    linux_cxx="g++"
    linux_cc="${linux_cc:-gcc}"
  elif command -v x86_64-linux-gnu-g++ >/dev/null 2>&1; then
    linux_cxx="x86_64-linux-gnu-g++"
    linux_cc="${linux_cc:-x86_64-linux-gnu-gcc}"
  fi
fi

has_wasi=0
[ -x "$WASI_SDK/bin/clang++" ] || [ -x "$WASI_SDK/bin/clang++.exe" ] && has_wasi=1

want_dll=0
want_so=0
want_wasm=0
if [ -n "${TARGETS:-}" ]; then
  IFS=',' read -r -a req_targets <<< "$TARGETS"
  for t in "${req_targets[@]}"; do
    case "$t" in
      dll) want_dll=1 ;;
      so) want_so=1 ;;
      wasm) want_wasm=1 ;;
      *) echo "kit/build.sh: unknown target '$t' (expected dll, so, wasm)" >&2; exit 1 ;;
    esac
  done
  [ "$want_dll" = 0 ] || [ -n "$win_cxx" ] || { echo "kit/build.sh: dll target requested but no MinGW compiler found" >&2; exit 1; }
  [ "$want_so" = 0 ] || [ -n "$linux_cxx" ] || { echo "kit/build.sh: so target requested but no Linux x86_64 compiler found" >&2; exit 1; }
  [ "$want_wasm" = 0 ] || [ "$has_wasi" = 1 ] || { echo "kit/build.sh: wasm target requested but WASI_SDK not found at $WASI_SDK" >&2; exit 1; }
else
  [ -n "$win_cxx" ] && want_dll=1
  [ -n "$linux_cxx" ] && want_so=1
  [ "$has_wasi" = 1 ] && want_wasm=1
fi

# No contracted products and no fast math: all targets must produce the same numbers (tests/same-draws).
both=(-O2 -Wall -Wextra -ffp-contract=off -fno-fast-math -I"$root/api")
cxx=(-std=c++17 -fno-exceptions -fno-rtti)
base_exports=osm_mod_start,osm_mod_stop,osm_display_open,osm_display_close,osm_display_draw,osm_event,osm_mod_scratch,_initialize

field() {
  if command -v node >/dev/null 2>&1; then
    node -e 'const m = JSON.parse(require("fs").readFileSync(process.argv[1], "utf8")); console.log(m[process.argv[2]] ?? "")' "$1/mod.json" "$2"
  else
    python3 -c 'import json,sys; m=json.load(open(sys.argv[1], encoding="utf-8")); v=m.get(sys.argv[2]); print("" if v is None else v)' "$1/mod.json" "$2"
  fi
}

# Fill in SHA-256 `files` hashes for unsigned local builds so Drydock Mod Manager does not report unlisted files.
fill_manifest_files() {
  local folder="$1"
  [ -f "$folder/mod.sig" ] && return 0
  if command -v node >/dev/null 2>&1; then
    node --input-type=module -e '
      import { createHash } from "node:crypto";
      import { readdirSync, readFileSync, writeFileSync } from "node:fs";
      import { join } from "node:path";
      import { pathToFileURL } from "node:url";
      const [folder, manifestTool] = process.argv.slice(1);
      const { oneForm } = await import(pathToFileURL(manifestTool).href);
      const manifestPath = join(folder, "mod.json");
      const manifest = JSON.parse(readFileSync(manifestPath, "utf8"));
      const names = readdirSync(folder, { withFileTypes: true })
        .filter((e) => e.isFile() && e.name !== "mod.json" && e.name !== "mod.sig")
        .map((e) => e.name)
        .sort((a, b) => (a < b ? -1 : a > b ? 1 : 0));
      const files = {};
      for (const name of names) {
        files[name] = createHash("sha256").update(readFileSync(join(folder, name))).digest("hex");
      }
      manifest.files = files;
      writeFileSync(manifestPath, oneForm(manifest), "utf8");
    ' "$folder" "$root/tools/manifest.mjs"
  else
    python3 -c '
import hashlib, json, os, sys
folder = sys.argv[1]
mp = os.path.join(folder, "mod.json")
with open(mp, "r", encoding="utf-8") as f:
    manifest = json.load(f)
names = sorted(n for n in os.listdir(folder) if n not in ("mod.json", "mod.sig") and os.path.isfile(os.path.join(folder, n)))
manifest["files"] = {n: hashlib.sha256(open(os.path.join(folder, n), "rb").read()).hexdigest() for n in names}
with open(mp, "w", encoding="utf-8", newline="\n") as f:
    json.dump(manifest, f, indent=2, ensure_ascii=False)
    f.write("\n")
' "$folder"
  fi
}

check_so_exports() {
  local so_path="$1" mod_json="$2"
  local syms
  if command -v nm >/dev/null 2>&1; then
    syms="$(nm -D --defined-only -g "$so_path" | awk '{print $3}' | sort -u)"
  elif command -v objdump >/dev/null 2>&1; then
    syms="$(objdump -T "$so_path" | awk '$4 == ".text" {print $NF}' | sort -u)"
  else
    return 0
  fi
  if ! grep -qx 'osm_mod_entry' <<< "$syms"; then
    echo "kit/build.sh: $so_path does not export osm_mod_entry" >&2
    exit 1
  fi
  local has_mixins
  if command -v node >/dev/null 2>&1; then
    has_mixins="$(node -e 'const m = JSON.parse(require("fs").readFileSync(process.argv[1], "utf8")); console.log((m.uses || []).includes("mixins") ? 1 : 0)' "$mod_json")"
  else
    has_mixins="$(python3 -c 'import json,sys; m=json.load(open(sys.argv[1], encoding="utf-8")); print(1 if "mixins" in (m.get("uses") or []) else 0)' "$mod_json")"
  fi
  if [ "$has_mixins" = "1" ] && ! grep -qx 'osm_mod_native' <<< "$syms"; then
    echo "kit/build.sh: $so_path uses mixins but does not export osm_mod_native" >&2
    exit 1
  fi
}

# A name that the client's own DLLs lack keeps Windows from loading the mod, so such a build is taken away again.
check_dll_imports() {
  CLIENT_DIR="$CLIENT_DIR" MINGW_BIN="$MINGW_BIN" bash "$root/hook/check-imports.sh" "$1" && return 0
  rm -f "$1"
  echo "kit/build.sh: REFUSED, the client can't load $1" >&2
  exit 1
}

# The same on Linux: nothing newer than the client itself asks for. Cross-built elsewhere, where the file can't be loaded, it is left to
# hook/check-imports-linux.sh on a Linux machine.
check_so_imports() {
  [ "$host_os" = "Linux" ] || return 0
  bash "$root/hook/check-imports-linux.sh" "$1" && return 0
  rm -f "$1"
  echo "kit/build.sh: REFUSED, the client can't load $1" >&2
  exit 1
}

build() {
  local dir="$1" id native native_linux preview wasm wasm_out kind files=() cs=() f
  [ -f "$dir/mod.json" ] || { echo "$dir has no mod.json" >&2; exit 1; }
  id="$(field "$dir" id)"
  kind="$(field "$dir" kind)"
  native="$(field "$dir" native)"
  native_linux="$(field "$dir" native_linux)"
  preview="$(field "$dir" preview)"
  wasm="$(field "$dir" wasm)"
  wasm_out="${wasm:-$preview}"
  if [ "$kind" = "assets" ]; then
    local to="$out/$id"
    rm -rf "$to"; mkdir -p "$to"
    cp -r "$dir"/. "$to/"
    fill_manifest_files "$to"
    echo "$id: assets"
    return 0
  fi
  if [ -x "$dir/build.sh" ] || [ -f "$dir/build.sh" ]; then
    local id_custom
    id_custom="$(field "$dir" id)"
    if [ "$want_dll" = 1 ]; then
      if [ -n "${QT_SDK:-}" ] && [ -n "${CLIENT_DIR:-}" ]; then
        OUT="$out/$id_custom" bash "$dir/build.sh" mod
        check_dll_imports "$out/$id_custom/$native"
      else
        echo "$id_custom (dll): skipped (set QT_SDK and CLIENT_DIR to build)"
      fi
    fi
    if [ "$want_so" = 1 ] && [ -f "$dir/build-linux.sh" ]; then
      if command -v pkg-config >/dev/null 2>&1 && pkg-config --exists Qt5Core Qt5Gui Qt5Widgets Qt5Network; then
        OUT="$out/$id_custom" bash "$dir/build-linux.sh" mod
        check_so_imports "$out/$id_custom/${native_linux:-$id_custom.so}"
      else
        echo "$id_custom (so): skipped (Qt5 dev packages not found)"
      fi
    fi
    return 0
  fi
  for f in "$dir"/*.cpp "$dir"/src/*.cpp; do [ -e "$f" ] && files+=("$f"); done
  for f in "$dir"/*.c "$dir"/src/*.c; do [ -e "$f" ] && cs+=("$f"); done
  [ $((${#files[@]} + ${#cs[@]})) -gt 0 ] || { echo "$dir has no source" >&2; exit 1; }

  local exports="$base_exports"
  if grep -Eq '^[[:space:]]*#[[:space:]]*define[[:space:]]+OSM_HAS_SHIP_DRAW([[:space:]]|$)' "${files[@]}" "${cs[@]}" 2>/dev/null; then
    exports="$exports,osm_ship_draw"
  fi
  if grep -Eq '^[[:space:]]*#[[:space:]]*define[[:space:]]+OSM_HAS_WORLD_TICK([[:space:]]|$)' "${files[@]}" "${cs[@]}" 2>/dev/null; then
    exports="$exports,osm_world_tick"
  fi
  if grep -Eq '^[[:space:]]*#[[:space:]]*define[[:space:]]+OSM_HAS_BUILDING_DRAW([[:space:]]|$)' "${files[@]}" "${cs[@]}" 2>/dev/null; then
    exports="$exports,osm_building_draw"
  fi

  local to="$out/$id" tmp
  if [ -n "${TARGETS:-}" ]; then
    mkdir -p "$to"
    rm -f "$to/mod.sig"
  else
    rm -rf "$to"; mkdir -p "$to"
  fi
  tmp="$(mktemp -d)"

  # Windows DLL. Static compiler runtime so the mod needs only Windows' C library.
  if [ "$want_dll" = 1 ] && [ -n "$native" ]; then
    local objects=() n=0
    for f in "${cs[@]}"; do n=$((n + 1)); "$win_cc" -std=c11 "${both[@]}" -c "$f" -o "$tmp/w$n.o"; objects+=("$tmp/w$n.o"); done
    for f in "${files[@]}"; do n=$((n + 1)); "$win_cxx" "${cxx[@]}" "${both[@]}" -c "$f" -o "$tmp/w$n.o"; objects+=("$tmp/w$n.o"); done
    "$win_cxx" -shared -s -static -static-libgcc -static-libstdc++ -Wl,--no-insert-timestamp -o "$to/$native" "${objects[@]}"
  fi

  # Linux x86_64 shared object (.so). Skip when native_linux is explicitly null, or for WASM-only mods that omit native_linux.
  local native_linux_is_null=0
  if command -v node >/dev/null 2>&1; then
    native_linux_is_null="$(node -e 'const m = JSON.parse(require("fs").readFileSync(process.argv[1], "utf8")); console.log(m.native_linux === null ? 1 : 0)' "$dir/mod.json")"
  else
    native_linux_is_null="$(python3 -c 'import json,sys; m=json.load(open(sys.argv[1], encoding="utf-8")); print(1 if "native_linux" in m and m["native_linux"] is None else 0)' "$dir/mod.json")"
  fi
  if [ "$want_so" = 1 ] && [ "$native_linux_is_null" = 0 ] && { [ -n "$native_linux" ] || [ -n "$native" ] || [ -z "$wasm_out" ]; }; then
    local so_name="${native_linux:-$id.so}"
    local lobjects=() n=0
    for f in "${cs[@]}"; do n=$((n + 1)); "$linux_cc" -std=c11 -fPIC -fvisibility=hidden "${both[@]}" -c "$f" -o "$tmp/l$n.o"; lobjects+=("$tmp/l$n.o"); done
    for f in "${files[@]}"; do n=$((n + 1)); "$linux_cxx" "${cxx[@]}" -fPIC -fvisibility=hidden "${both[@]}" -c "$f" -o "$tmp/l$n.o"; lobjects+=("$tmp/l$n.o"); done
    "$linux_cxx" -shared -fPIC -s -Wl,--no-undefined -o "$to/$so_name" "${lobjects[@]}" -lm
    check_so_exports "$to/$so_name" "$dir/mod.json"
    check_so_imports "$to/$so_name"
  fi

  # Portable / Drydock Preview WebAssembly (.wasm).
  if [ "$want_wasm" = 1 ] && [ -n "$wasm_out" ]; then
    local wasm_flags=(--target=wasm32-wasip1 "${both[@]}") wobjects=() n=0
    for f in "$root/api/osm_preview.c" "${cs[@]}"; do n=$((n + 1)); "$WASI_SDK/bin/clang++" -x c -std=c11 "${wasm_flags[@]}" -c "$f" -o "$tmp/p$n.wo"; wobjects+=("$tmp/p$n.wo"); done
    for f in "${files[@]}"; do n=$((n + 1)); "$WASI_SDK/bin/clang++" "${cxx[@]}" "${wasm_flags[@]}" -c "$f" -o "$tmp/p$n.wo"; wobjects+=("$tmp/p$n.wo"); done
    "$WASI_SDK/bin/clang++" --target=wasm32-wasip1 -nostartfiles -Wl,--no-entry -Wl,--strip-all -Wl,-z,stack-size=262144 -Wl,--max-memory=268435456 \
      -o "$to/$wasm_out" "${wobjects[@]}"
    if [ -n "$preview" ] && [ "$preview" != "$wasm_out" ]; then
      cp "$to/$wasm_out" "$to/$preview"
    fi
  fi

  rm -rf "$tmp"
  cp "$dir/mod.json" "$to/mod.json"
  if [ -d "$dir/assets" ]; then
    for f in "$dir/assets"/*; do
      [ -e "$f" ] || continue
      if [ -d "$f" ]; then
        echo "kit/build.sh: subdirectories are not allowed inside assets/ (found $(basename "$f") in $id)" >&2
        exit 1
      fi
      [ -f "$f" ] || continue
      local base="$(basename "$f")"
      local so_out="${native_linux:-$id.so}"
      if [ "$base" = "mod.json" ] || [ "$base" = "mod.sig" ] || [ "$base" = "$native" ] || [ "$base" = "$so_out" ] || [ "$base" = "$preview" ] || [ "$base" = "$wasm" ] || { [ -z "${TARGETS:-}" ] && [ -e "$to/$base" ]; }; then
        echo "kit/build.sh: asset filename collision for $base in $id" >&2
        exit 1
      fi
      cp "$f" "$to/$base"
    done
  fi
  if [ "$id" = "announcer" ]; then
    for f in "$dir"/*.ogg "$dir/klaxon.json"; do [ -e "$f" ] && cp "$f" "$to/"; done
  elif [ "$id" = "immersion" ]; then
    for f in "$dir"/*.ogg; do [ -e "$f" ] && cp "$f" "$to/"; done
  fi
  fill_manifest_files "$to"
  if [ "$want_dll" = 1 ] && [ -n "$native" ] && [ -f "$to/$native" ]; then
    node "$here/check-build.mjs" "$to" "$exports"
    [ -z "${CLIENT_DIR:-}" ] || check_dll_imports "$to/$native"
  elif [ "$want_wasm" = 1 ] && [ -n "$wasm_out" ] && [ -f "$to/$wasm_out" ]; then
    node -e '
      const fs = require("fs"), path = require("path");
      const [folder, wanted] = process.argv.slice(1);
      const mod = JSON.parse(fs.readFileSync(path.join(folder, "mod.json"), "utf8"));
      const wasmFiles = [...new Set([mod.wasm, mod.preview].filter(Boolean))];
      for (const wf of wasmFiles) {
        const m = new WebAssembly.Module(fs.readFileSync(path.join(folder, wf)));
        const bad = [];
        for (const i of WebAssembly.Module.imports(m)) if (i.module !== "osm" || i.kind !== "function") bad.push("imports " + i.module + "." + i.name);
        const has = WebAssembly.Module.exports(m);
        for (const n of wanted.split(",")) if (!has.some((e) => e.name === n && e.kind === "function")) bad.push("missing export " + n);
        if (!has.some((e) => e.name === "memory" && e.kind === "memory")) bad.push("missing memory export");
        if (bad.length) { console.error(mod.id + ": " + wf + ": " + bad.join(", ")); process.exit(1); }
        console.log(mod.id + ": " + wf + " checked");
      }
    ' "$to" "$exports"
  else
    echo "$id: built"
  fi
}

if [ $# -eq 0 ]; then
  set -- displays announcer part-fx immersion voice-default immersive-npcs
  if { [ "$want_dll" = 1 ] && [ -n "${QT_SDK:-}" ] && [ -n "${CLIENT_DIR:-}" ]; } || [ "$want_so" = 1 ]; then
    set -- "$@" drydock-client
  fi
fi
for m in "$@"; do
  if [ -d "$here/$m" ]; then build "$here/$m"; else build "$(cd "$m" && pwd)"; fi
done
