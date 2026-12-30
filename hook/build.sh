#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Builds the hook and its tests with a MinGW-w64 GCC 11 and Qt 5.15 headers.
#
#   MINGW_BIN=<GCC 11 mingw64 bin> QT_SDK=<Qt 5.15 mingw64 prefix> CLIENT_DIR=<client install> ./build.sh [plugin|test|look|all]
#
# plugin        the hook, from every .cpp in src/ and its folders, with MinHook
# test          the tests of tests/tests.cpp, against the same files, and runs them
# look          the test displays alone: the plugin and only the files it calls, into build/look, and their tests
# all           plugin and test
#
# MINGW_BIN     folder with g++, gendef and dlltool (x86_64-w64-mingw32, SEH, msvcrt runtime, like the client's GCC)
# QT_SDK        folder with include/ and bin/moc.exe for Qt 5.15 (headers only; nothing of it is linked or shipped)
# CLIENT_DIR    the client's install folder, only read: the import libraries are made from its own Qt5*.dll
# CLIENT_COPIES for the tests: folder with the saved clients, live-OpenShores-<version>.exe, only read as files
#
# Output goes to build/ beside this script: build/plugins/generic/drydockmods.dll and build/tests.exe.
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
what="${1:-all}"
: "${MINGW_BIN:?set MINGW_BIN to the MinGW-w64 GCC 11 bin folder}"
: "${QT_SDK:?set QT_SDK to the Qt 5.15 prefix that has include/ and bin/moc.exe}"
: "${CLIENT_DIR:?set CLIENT_DIR to the client install folder (only read)}"

export PATH="$MINGW_BIN:$PATH"
build="$here/build"
mkdir -p "$build/lib" "$build/gen"

for m in Qt5Core Qt5Gui Qt5Widgets Qt5Network; do
  if [ ! -f "$build/lib/lib$m.a" ]; then
    (cd "$build/lib" && gendef - "$CLIENT_DIR/$m.dll" > "$m.def" 2>/dev/null && dlltool -d "$m.def" -D "$m.dll" -l "lib$m.a")
  fi
done

# Only Qt's own headers: the prefix may hold another compiler's C headers beside them.
inc="$build/qt"
for m in QtCore QtGui QtWidgets QtNetwork; do
  if [ ! -d "$inc/$m" ]; then
    mkdir -p "$inc"
    cp -r "$QT_SDK/include/$m" "$inc/$m"
  fi
done

# -iquote: a file of ours must never stand in for a system header of the same name.
cxxflags=(-std=c++17 -O2 -Wall -Wextra -fno-strict-aliasing -DUNICODE -D_UNICODE -DQT_NO_DEBUG -DQT_NO_KEYWORDS -DQT_CORE_LIB -DQT_GUI_LIB
  -DQT_WIDGETS_LIB -DQT_NETWORK_LIB -DQT_PLUGIN -iquote "$here/src" -iquote "$here/../api"
  -iquote "$here/third_party/minhook/include" -iquote "$here/third_party/audio" -I"$inc" -I"$inc/QtCore" -I"$inc/QtGui" -I"$inc/QtWidgets" -I"$inc/QtNetwork"
  -I"$build/gen")

look=()
for f in binding builds coexist coffsymbols patterns swap testface testlook testpicture; do look+=("$here/src/core/$f.cpp"); done
lookLibs=(-L"$build/lib" -lQt5Gui -lQt5Core)
mapfile -t everything < <(find "$here/src" -mindepth 2 -name '*.cpp' | sort)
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
for f in buffer hook trampoline hde/hde64; do everything+=("$here/third_party/minhook/src/$f.c"); done
everything+=("$here/third_party/audio/stb_vorbis.c")
allLibs=(-L"$build/lib" -lQt5Widgets -lQt5Gui -lQt5Network -lQt5Core -lopengl32 -lbcrypt)

# Compiles what changed, side by side, and puts the object files' names into `objects`. A changed header means everything.
objects=()
compile() {
  local header f o running=() failed=0
  header="$(find "$here/src" "$here/../api" "$here/third_party" -name '*.h' -printf '%T@ %p\n' | sort -n | tail -1 | cut -d' ' -f2-)"
  mkdir -p "$build/objects"
  objects=()
  for f in "$@"; do
    o="${f#"$here"/}"
    o="$build/objects/${o//\//_}.o"
    objects+=("$o")
    if [ "$o" -nt "$f" ] && [ "$o" -nt "$header" ] && [ "$o" -nt "$here/build.sh" ]; then continue; fi
    rm -f "$o"
    case "$f" in
      *stb_vorbis.c) gcc -std=c99 -O2 -w -DSTB_VORBIS_NO_STDIO -DSTB_VORBIS_NO_PUSHDATA_API -c "$f" -o "$o" & ;;
      *.c) gcc -O2 -w -c "$f" -o "$o" & ;;
      *) g++ "${cxxflags[@]}" -c "$f" -o "$o" & ;;
    esac
    running+=($!)
    if [ "${#running[@]}" -ge 8 ]; then
      wait "${running[0]}" || failed=1
      running=("${running[@]:1}")
    fi
  done
  for f in "${running[@]}"; do wait "$f" || failed=1; done
  [ "$failed" = 0 ]
}

# plugin <output> <libraries...>, from `objects`
plugin() {
  mkdir -p "$(dirname "$1")"
  "$QT_SDK/bin/moc.exe" -I"$inc" -I"$inc/QtCore" -I"$inc/QtGui" "$here/src/plugin.h" -o "$build/gen/moc_plugin.cpp"
  g++ "${cxxflags[@]}" -shared -o "$1" "$here/src/plugin.cpp" "$build/gen/moc_plugin.cpp" "${objects[@]}" "${@:2}"
  echo "built $1"
}

# tests <output> <libraries...>, from `objects`
tests() {
  : "${CLIENT_COPIES:?set CLIENT_COPIES to the folder with the saved clients (only read)}"
  local repo test_mods
  repo="$(cd "$here/.." && pwd)"
  g++ "${cxxflags[@]}" -o "$1" "$here/tests/tests.cpp" "${objects[@]}" "${@:2}"
  echo "built $1"
  # With the client's own Qt DLLs. The windows platform gives a graphics context without a window.
  PATH="$CLIENT_DIR:$PATH" QT_QPA_PLATFORM_PLUGIN_PATH="$CLIENT_DIR/platforms" QT_QPA_PLATFORM=windows \
    MODS_REPO="$repo" TEST_PICTURES="$(dirname "$1")" "$1"
}

# all_tests <output> <libraries...>, from `objects`
all_tests() {
  : "${CLIENT_COPIES:?set CLIENT_COPIES to the folder with the saved clients (only read)}"
  local repo test_mods mod_dirs=() d
  repo="$(cd "$here/.." && pwd)"
  test_mods="$build/test-mods"
  if [ -x "$repo/kit/build.sh" ] || [ -f "$repo/kit/build.sh" ]; then
    for d in "$here"/tests/mods/*; do [ -d "$d" ] && [ -f "$d/mod.json" ] && mod_dirs+=("$d"); done
    [ -d "$repo/examples/mixin" ] && [ -f "$repo/examples/mixin/mod.json" ] && mod_dirs+=("$repo/examples/mixin")
    if [ "${#mod_dirs[@]}" -gt 0 ]; then
      OUT="$test_mods" MINGW_BIN="$MINGW_BIN" bash "$repo/kit/build.sh" "${mod_dirs[@]}"
    fi
  fi
  local sources=("$here/tests/all.cpp")
  for f in "$here"/tests/*_tests.cpp; do [ -e "$f" ] && sources+=("$f"); done
  g++ "${cxxflags[@]}" -o "$1" "${sources[@]}" "${objects[@]}" "${@:2}"
  echo "built $1"
  PATH="$CLIENT_DIR:$PATH" QT_QPA_PLATFORM_PLUGIN_PATH="$CLIENT_DIR/platforms" QT_QPA_PLATFORM=windows \
    MODS_REPO="$repo" TEST_MODS="$test_mods" CLIENT_COPIES="$CLIENT_COPIES" TEST_PICTURES="$(dirname "$1")" "$1"
}

# display_packs_test <output>: standalone pure C++17 unit test (no Qt dependency).
display_packs_test() {
  g++ -std=c++17 -O2 -Wall -Wextra -Werror -iquote "$here/src" -iquote "$here/../api" \
    -o "$1" "$here/tests/display_packs_test.cpp" "$here/src/mods/display_packs.cpp"
  echo "built $1"
  "$1"
}

# files_sandbox_test <output>: standalone Qt5Core unit test for FolderSandbox.
files_sandbox_test() {
  g++ "${cxxflags[@]}" -o "$1" "$here/tests/files_sandbox_test.cpp" "$here/src/mods/files.cpp" -L"$build/lib" -lQt5Core
  echo "built $1"
  PATH="$CLIENT_DIR:$PATH" "$1"
}

case "$what" in
  look)
    cxxflags+=(-DDRYDOCK_LOOK)
    compile "${look[@]}"
    plugin "$build/look/plugins/generic/drydockmods.dll" "${lookLibs[@]}"
    tests "$build/look/tests.exe" "${lookLibs[@]}"
    ;;
  plugin) compile "${everything[@]}" && plugin "$build/plugins/generic/drydockmods.dll" "${allLibs[@]}" ;;
  test)
    compile "${everything[@]}"
    tests "$build/tests.exe" "${allLibs[@]}"
    all_tests "$build/all_tests.exe" "${allLibs[@]}"
    display_packs_test "$build/display_packs_test.exe"
    files_sandbox_test "$build/files_sandbox_test.exe"
    ;;
  all)
    compile "${everything[@]}"
    plugin "$build/plugins/generic/drydockmods.dll" "${allLibs[@]}"
    tests "$build/tests.exe" "${allLibs[@]}"
    all_tests "$build/all_tests.exe" "${allLibs[@]}"
    display_packs_test "$build/display_packs_test.exe"
    files_sandbox_test "$build/files_sandbox_test.exe"
    ;;
  *) echo "usage: $0 [plugin|test|look|all]" >&2; exit 2 ;;
esac
