#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Builds the Linux x86_64 Qt 5 generic plugin (libdrydockmods.so) and hook tests.
#
#   ./build-linux.sh [plugin|test|all|verify <so>]
#
# CLIENT_LINUX   optional: the client's folder (bin and lib), only read; the library is held against what the client itself asks for
#
# Output goes to build/ beside this script, or to BUILD_DIR:
#   build/plugins/generic/libdrydockmods.so
#   build/all_tests
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
what="${1:-all}"
build="${BUILD_DIR:-$here/build}"
mkdir -p "$build/lib" "$build/gen" "$build/objects"

CXX="${CXX:-g++}"
MOC="${MOC:-$(command -v moc || true)}"
if [ -z "$MOC" ] && [ -x /usr/lib/qt5/bin/moc ]; then
  MOC="/usr/lib/qt5/bin/moc"
fi

if ! command -v pkg-config >/dev/null 2>&1; then
  echo "pkg-config is required to locate Qt 5 headers and libraries" >&2
  exit 1
fi
if [ -z "$MOC" ]; then
  echo "Qt 5 moc not found (set MOC=/path/to/moc)" >&2
  exit 1
fi

qt_moc_cflags="$(pkg-config --cflags Qt5Core Qt5Gui Qt5Widgets Qt5Network)"
qt_cflags="$(printf '%s\n' "$qt_moc_cflags" | sed 's/-I/-isystem /g')"
qt_libs="$(pkg-config --libs Qt5Core Qt5Gui Qt5Widgets Qt5Network)"

wasmtime_version="v52.0.1"
wasmtime_sha256="a700878350b2bd6ac51396504acb7c5ef89817dd8e72f9e8a7be5888396c65e2"
wasmtime_url="https://github.com/bytecodealliance/wasmtime/releases/download/${wasmtime_version}/wasmtime-${wasmtime_version}-x86_64-linux-c-api.tar.xz"
wasmtime_dir="${WASMTIME_DIR:-$build/wasmtime}"
wasmtime_inc="$wasmtime_dir/include"
wasmtime_lib="$wasmtime_dir/lib/libwasmtime.a"

# shellcheck disable=SC2206
cxxflags=(
  -std=c++17 -O2 -fPIC -Wall -Wextra -Werror -Wno-unused-parameter -Wno-stringop-overflow -fno-strict-aliasing
  -DQT_NO_DEBUG -DQT_NO_KEYWORDS -DQT_CORE_LIB -DQT_GUI_LIB -DQT_WIDGETS_LIB -DQT_NETWORK_LIB -DQT_PLUGIN
  -iquote "$here/src" -iquote "$here/../api" -iquote "$here/third_party/audio"
  -isystem "$wasmtime_inc"
  $qt_cflags -I"$build/gen"
)

ensure_wasmtime() {
  local stamp="${wasmtime_version}-${wasmtime_sha256}"
  if [ -n "${WASMTIME_DIR:-}" ]; then
    if [ -f "$wasmtime_inc/wasmtime.h" ] && [ -f "$wasmtime_lib" ]; then
      return 0
    fi
    echo "hook/build-linux.sh: WASMTIME_DIR=$WASMTIME_DIR missing include/wasmtime.h or lib/libwasmtime.a" >&2
    exit 1
  fi
  if [ -f "$wasmtime_inc/wasmtime.h" ] && [ -f "$wasmtime_lib" ] \
     && [ "$(cat "$wasmtime_dir/.version" 2>/dev/null || true)" = "$stamp" ]; then
    return 0
  fi
  (
    set -euo pipefail
    tmp="$(mktemp)"
    trap 'rm -f "$tmp"' EXIT
    echo "downloading wasmtime ${wasmtime_version} (x86_64-linux-c-api)..."
    curl -fsSL "$wasmtime_url" -o "$tmp"
    if ! echo "${wasmtime_sha256}  $tmp" | sha256sum -c -; then
      echo "hook/build-linux.sh: SHA-256 mismatch for wasmtime archive" >&2
      exit 1
    fi
    rm -rf "$wasmtime_dir"
    mkdir -p "$wasmtime_dir"
    tar -xJf "$tmp" --strip-components=1 -C "$wasmtime_dir"
    printf '%s\n' "$stamp" > "$wasmtime_dir/.version"
    echo "installed $wasmtime_lib"
  )
}

mapfile -t everything < <(find "$here/src" -mindepth 2 -name '*.cpp' ! -name 'os_win.cpp' | sort)
# Explicit registration check for API 1.2 modules (avoids double-link with find above).
for req in \
  src/core/coexist.cpp \
  src/game/privacy.cpp \
  src/game/starmap.cpp \
  src/game/building.cpp \
  src/game/music.cpp \
  src/draw/viewscreen.cpp \
  src/mods/display_packs.cpp \
  src/mods/files.cpp \
  src/ui/ingame_settings.cpp; do
  if ! printf '%s\n' "${everything[@]}" | grep -qx "$here/$req"; then
    everything+=("$here/$req")
  fi
done
hde_c="$here/third_party/minhook/src/hde/hde64.c"
vorbis_c="$here/third_party/audio/stb_vorbis.c"
all_libs=($qt_libs "$wasmtime_lib" -lGL -ldl -lpthread -lm)

objects=()
compile_all() {
  local header f o running=() failed=0
  local compiler
  compiler="$("$CXX" --version | head -1 | tr -d '\r') $("$CXX" -dumpmachine | tr -d '\r')"
  if [ "$(cat "$build/objects/linux_compiler.txt" 2>/dev/null || true)" != "$compiler" ]; then
    find "$build/objects" -maxdepth 1 -name 'linux_*.o' -delete
    printf '%s\n' "$compiler" > "$build/objects/linux_compiler.txt"
  fi
  header="$(find "$here/src" "$here/../api" "$here/third_party" -name '*.h' -printf '%T@ %p\n' | sort -n | tail -1 | cut -d' ' -f2-)"
  objects=()
  if [ -f "$hde_c" ]; then
    o="$build/objects/linux_hde64.o"
    objects+=("$o")
    if [ ! "$o" -nt "$hde_c" ] || [ ! "$o" -nt "$here/build-linux.sh" ]; then
      "${CC:-gcc}" -O2 -fPIC -w -c "$hde_c" -o "$o" &
      running+=($!)
    fi
  fi
  if [ -f "$vorbis_c" ]; then
    o="$build/objects/linux_stb_vorbis.o"
    objects+=("$o")
    if [ ! "$o" -nt "$vorbis_c" ] || [ ! "$o" -nt "$here/build-linux.sh" ]; then
      "${CC:-gcc}" -std=c99 -O2 -fPIC -w -DSTB_VORBIS_NO_STDIO -DSTB_VORBIS_NO_PUSHDATA_API -c "$vorbis_c" -o "$o" &
      running+=($!)
    fi
  fi
  for f in "${everything[@]}"; do
    o="${f#"$here"/}"
    o="$build/objects/linux_${o//\//_}.o"
    objects+=("$o")
    if [ "$o" -nt "$f" ] && [ "$o" -nt "$header" ] && [ "$o" -nt "$here/build-linux.sh" ]; then continue; fi
    rm -f "$o"
    "$CXX" "${cxxflags[@]}" -c "$f" -o "$o" &
    running+=($!)
    if [ "${#running[@]}" -ge 8 ]; then
      wait "${running[0]}" || failed=1
      running=("${running[@]:1}")
    fi
  done
  for f in "${running[@]}"; do wait "$f" || failed=1; done
  [ "$failed" = 0 ]
}

# verify <libdrydockmods.so>: would the client load it? By what it asks for, and by loading it the way Play with Mods has the client do it.
verify() {
  local work code=0
  [ -f "$1" ] || { echo "hook/build-linux.sh: $1 isn't there" >&2; return 1; }
  bash "$here/check-imports-linux.sh" "$1" || code=1
  local lt_ok=1
  if ! "$CXX" "${cxxflags[@]}" -o "$build/load_test" "$here/tests/load_test.cpp" $qt_libs; then
    code=1
    lt_ok=0
  fi
  work="$(mktemp -d)"
  mkdir -p "$work/plugins/generic" "$work/mods"
  cp "$1" "$work/plugins/generic/libdrydockmods.so"
  if [ "$lt_ok" = 1 ]; then
    LD_LIBRARY_PATH="${CLIENT_LINUX:+$CLIENT_LINUX/lib}" LD_BIND_NOW=1 QT_QPA_PLATFORM=offscreen QT_PLUGIN_PATH="$work/plugins" \
      QT_QPA_GENERIC_PLUGINS=drydockmods DRYDOCK_MODS_DIR="$work/mods" \
      "$build/load_test" "$work/plugins/generic/libdrydockmods.so" "${CLIENT_LINUX:-.}" || code=1
  fi
  rm -rf "$work"
  [ "$code" = 0 ] || { echo "hook/build-linux.sh: REFUSED, the client would start without this hook: $1" >&2; return 1; }
}

build_plugin() {
  local out="$build/plugins/generic/libdrydockmods.so"
  mkdir -p "$(dirname "$out")"
  "$MOC" $qt_moc_cflags "$here/src/plugin.h" -o "$build/gen/moc_plugin.cpp"
  "$CXX" "${cxxflags[@]}" -shared -o "$out" "$here/src/plugin.cpp" "$build/gen/moc_plugin.cpp" "${objects[@]}" "${all_libs[@]}"
  strip --strip-unneeded "$out"
  verify "$out" || { mv -f "$out" "$out.refused"; return 1; }
  echo "built $out"
}

build_and_run_tests() {
  local out="$build/all_tests"
  local repo
  repo="$(cd "$here/.." && pwd)"
  local test_mods="$build/test-mods"
  if [ -d "$here/tests/mods" ]; then
    for d in "$here"/tests/mods/*; do
      [ -f "$d/mod.json" ] || continue
      local id has_so=0
      id="$(basename "$d")"
      rm -rf "$test_mods/$id"
      mkdir -p "$test_mods/$id"
      cp -f "$d/mod.json" "$test_mods/$id/mod.json"
      local srcs=()
      for sf in "$d"/*.cpp; do [ -e "$sf" ] && srcs+=("$sf"); done
      if [ "${#srcs[@]}" -gt 0 ]; then
        "$CXX" -std=c++17 -O2 -fPIC -shared -Wall -Wextra -Werror -iquote "$repo/api" -o "$test_mods/$id/$id.so" "${srcs[@]}" -lpthread
        has_so=1
      fi
      if command -v node >/dev/null 2>&1; then
        node -e 'const fs=require("fs"),path=require("path");const p=process.argv[1],id=process.argv[2],hasSo=process.argv[3]==="1";const dir=path.dirname(p);const m=JSON.parse(fs.readFileSync(p,"utf8"));if(hasSo)m.native_linux=id+".so";m.native=null;if(m.preview&&!fs.existsSync(path.join(dir,m.preview)))m.preview=null;if(m.wasm&&!fs.existsSync(path.join(dir,m.wasm)))m.wasm=null;fs.writeFileSync(p,JSON.stringify(m));' "$test_mods/$id/mod.json" "$id" "$has_so"
      elif command -v python3 >/dev/null 2>&1; then
        python3 -c 'import json,os,sys; p,i,hs=sys.argv[1],sys.argv[2],sys.argv[3]=="1"; d=os.path.dirname(p);
with open(p,"r",encoding="utf-8") as f: m=json.load(f)
if hs: m["native_linux"]=i+".so"
m["native"]=None
if m.get("preview") and not os.path.exists(os.path.join(d,m["preview"])): m["preview"]=None
if m.get("wasm") and not os.path.exists(os.path.join(d,m["wasm"])): m["wasm"]=None
with open(p,"w",encoding="utf-8") as f: json.dump(m,f)' "$test_mods/$id/mod.json" "$id" "$has_so"
      else
        echo "hook/build-linux.sh: node or python3 is required to stage test mods" >&2
        return 1
      fi
    done
  fi
  local sources=("$here/tests/all.cpp")
  local f
  for f in "$here"/tests/*_tests.cpp; do
    [ -e "$f" ] || continue
    # core_tests.cpp covers Windows PE/COFF/MinHook internals directly.
    [ "$(basename "$f")" = "core_tests.cpp" ] && continue
    sources+=("$f")
  done
  "$CXX" "${cxxflags[@]}" -o "$out" "${sources[@]}" "${objects[@]}" "${all_libs[@]}"
  echo "built $out"
  QT_QPA_PLATFORM="${QT_QPA_PLATFORM:-offscreen}" MODS_REPO="$repo" TEST_MODS="$test_mods" "$out"
}

build_and_run_display_packs_test() {
  local out="$build/display_packs_test"
  "$CXX" -std=c++17 -O2 -Wall -Wextra -Werror -iquote "$here/src" -iquote "$here/../api" \
    -o "$out" "$here/tests/display_packs_test.cpp" "$here/src/mods/display_packs.cpp"
  echo "built $out"
  "$out"
}

build_and_run_files_sandbox_test() {
  local out="$build/files_sandbox_test"
  "$CXX" "${cxxflags[@]}" -o "$out" "$here/tests/files_sandbox_test.cpp" "$here/src/mods/files.cpp" $qt_libs
  echo "built $out"
  "$out"
}

case "$what" in
  plugin)
    ensure_wasmtime
    compile_all
    build_plugin
    ;;
  test)
    ensure_wasmtime
    compile_all
    build_and_run_tests
    build_and_run_display_packs_test
    build_and_run_files_sandbox_test
    ;;
  all)
    ensure_wasmtime
    compile_all
    build_plugin
    build_and_run_tests
    build_and_run_display_packs_test
    build_and_run_files_sandbox_test
    ;;
  verify)
    verify "${2:?verify which library?}"
    ;;
  *)
    echo "usage: $0 [plugin|test|all|verify <so>]" >&2
    exit 2
    ;;
esac
