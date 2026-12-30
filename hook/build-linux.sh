#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Builds the Linux x86_64 Qt 5 generic plugin (libdrydockmods.so) and hook tests.
#
#   ./build-linux.sh [plugin|test|all]
#
# Output goes to build/ beside this script:
#   build/plugins/generic/libdrydockmods.so
#   build/all_tests
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
what="${1:-all}"
build="$here/build"
mkdir -p "$build/gen" "$build/objects"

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

# shellcheck disable=SC2206
cxxflags=(
  -std=c++17 -O2 -fPIC -Wall -Wextra -Werror -Wno-unused-parameter -Wno-stringop-overflow -fno-strict-aliasing
  -DQT_NO_DEBUG -DQT_NO_KEYWORDS -DQT_CORE_LIB -DQT_GUI_LIB -DQT_WIDGETS_LIB -DQT_NETWORK_LIB -DQT_PLUGIN
  -iquote "$here/src" -iquote "$here/../api" -iquote "$here/third_party/audio"
  $qt_cflags -I"$build/gen"
)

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
all_libs=($qt_libs -lGL -ldl -lpthread -lm)

objects=()
compile_all() {
  local f o
  objects=()
  if [ -f "$hde_c" ]; then
    o="$build/objects/linux_hde64.o"
    objects+=("$o")
    "${CC:-gcc}" -O2 -fPIC -w -c "$hde_c" -o "$o"
  fi
  if [ -f "$vorbis_c" ]; then
    o="$build/objects/linux_stb_vorbis.o"
    objects+=("$o")
    "${CC:-gcc}" -std=c99 -O2 -fPIC -w -DSTB_VORBIS_NO_STDIO -DSTB_VORBIS_NO_PUSHDATA_API -c "$vorbis_c" -o "$o"
  fi
  for f in "${everything[@]}"; do
    o="${f#"$here"/}"
    o="$build/objects/linux_${o//\//_}.o"
    objects+=("$o")
    "$CXX" "${cxxflags[@]}" -c "$f" -o "$o"
  done
}

build_plugin() {
  local out="$build/plugins/generic/libdrydockmods.so"
  mkdir -p "$(dirname "$out")"
  "$MOC" $qt_moc_cflags "$here/src/plugin.h" -o "$build/gen/moc_plugin.cpp"
  "$CXX" "${cxxflags[@]}" -shared -o "$out" "$here/src/plugin.cpp" "$build/gen/moc_plugin.cpp" "${objects[@]}" "${all_libs[@]}"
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
      local id
      id="$(basename "$d")"
      mkdir -p "$test_mods/$id"
      cp -f "$d/mod.json" "$test_mods/$id/mod.json"
      if command -v node >/dev/null 2>&1; then
        node -e 'const fs=require("fs");const p=process.argv[1];const id=process.argv[2];const m=JSON.parse(fs.readFileSync(p,"utf8"));if(m.native&&!m.native_linux)m.native_linux=id+".so";fs.writeFileSync(p,JSON.stringify(m));' "$test_mods/$id/mod.json" "$id"
      elif command -v python3 >/dev/null 2>&1; then
        python3 -c 'import json,sys; p,i=sys.argv[1],sys.argv[2]; m=json.load(open(p)); m.get("native") and not m.get("native_linux") and m.__setitem__("native_linux", i+".so"); json.dump(m, open(p,"w"))' "$test_mods/$id/mod.json" "$id"
      fi
      local srcs=()
      for sf in "$d"/*.cpp; do [ -e "$sf" ] && srcs+=("$sf"); done
      if [ "${#srcs[@]}" -gt 0 ]; then
        "$CXX" -std=c++17 -O2 -fPIC -shared -Wall -Wextra -Werror -iquote "$repo/api" -o "$test_mods/$id/$id.so" "${srcs[@]}" -lpthread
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
  QT_QPA_PLATFORM="${QT_QPA_PLATFORM:-offscreen}" MODS_REPO="$repo" "$out"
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
    compile_all
    build_plugin
    ;;
  test)
    compile_all
    build_and_run_tests
    build_and_run_display_packs_test
    build_and_run_files_sandbox_test
    ;;
  all)
    compile_all
    build_plugin
    build_and_run_tests
    build_and_run_display_packs_test
    build_and_run_files_sandbox_test
    ;;
  *)
    echo "usage: $0 [plugin|test|all]" >&2
    exit 2
    ;;
esac
