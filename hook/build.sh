#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Builds the hook and its tests with a MinGW-w64 GCC 11 and Qt 5.15 headers.
#
#   MINGW_BIN=<GCC 11 mingw64 bin> QT_SDK=<Qt 5.15 mingw64 prefix> [CLIENT_DIR=<client install>] ./build.sh [plugin|test|look|all|verify <dll>]
#
# plugin        the hook, from every .cpp in src/ and its folders, with MinHook
# test          the tests of tests/tests.cpp, against the same files, and runs them
# look          the test displays alone: the plugin and only the files it calls, into build/look, and their tests
# all           plugin and test
# verify <dll>  only the checks that every built hook has to pass: its imports, and loading it with the client's own DLLs
#
# MINGW_BIN     folder with g++, gendef and dlltool (x86_64-w64-mingw32, SEH, msvcrt runtime, like the client's GCC)
# QT_SDK        folder with include/ and bin/moc.exe for Qt 5.15 (and bin/Qt5*.dll + platforms plugin when CLIENT_DIR is unset)
# CLIENT_DIR    optional: the client's install folder, only read. When set, import libraries come from its Qt5*.dll and strict import/load checks run. When unset, Stage 1 CI mode builds and load-tests against QT_SDK.
# CLIENT_COPIES optional: folder with the saved clients, live-OpenShores-<version>.exe, only read as files. When unset, saved-client tests are skipped.
#
# Output goes to build/ beside this script, or to BUILD_DIR: plugins/generic/drydockmods.dll and tests.exe.
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
what="${1:-all}"
: "${MINGW_BIN:?set MINGW_BIN to the MinGW-w64 GCC 11 bin folder}"
: "${QT_SDK:?set QT_SDK to the Qt 5.15 prefix that has include/ and bin/moc.exe}"
CLIENT_DIR="${CLIENT_DIR:-}"
CLIENT_COPIES="${CLIENT_COPIES:-}"

MINGW_BIN_U="$(cygpath -u "$MINGW_BIN")"
export PATH="$MINGW_BIN_U:$PATH"
build="${BUILD_DIR:-$here/build}"
mkdir -p "$build/lib" "$build/gen" "$build/objects"

if [ -n "$CLIENT_DIR" ]; then
  CLIENT_DIR_U="$(cygpath -u "$CLIENT_DIR")"
  runtime_qt_dir="$CLIENT_DIR"
  runtime_platforms="$CLIENT_DIR/platforms"
  runtime_qpa="windows"
else
  CLIENT_DIR_U=""
  runtime_qt_dir="$QT_SDK/bin"
  if [ -d "$QT_SDK/plugins/platforms" ]; then
    runtime_platforms="$QT_SDK/plugins/platforms"
  elif [ -d "$QT_SDK/share/qt5/plugins/platforms" ]; then
    runtime_platforms="$QT_SDK/share/qt5/plugins/platforms"
  else
    runtime_platforms="$QT_SDK/plugins/platforms"
  fi
  if [ -f "$runtime_platforms/qoffscreen.dll" ]; then
    runtime_qpa="offscreen"
  elif [ -f "$runtime_platforms/qwindows.dll" ]; then
    runtime_qpa="windows"
  else
    runtime_qpa="minimal"
  fi
fi

# The client ships the runtime of GCC 11. A newer compiler makes a hook that needs names this runtime lacks, and Windows refuses it.
version="$(g++ -dumpfullversion -dumpversion | tr -d '\r')"
case "$version" in
  11 | 11.*) ;;
  *) echo "hook/build.sh: $(command -v g++) is GCC $version. The client needs a hook built with GCC 11: set MINGW_BIN to its bin folder." >&2; exit 1 ;;
esac

# Object files of another compiler are no good here. The ones build-linux.sh keeps beside them stay.
compiler="$(g++ --version | head -1 | tr -d '\r') $(g++ -dumpmachine | tr -d '\r')"
if [ "$(cat "$build/objects/compiler.txt" 2>/dev/null || true)" != "$compiler" ]; then
  find "$build/objects" -maxdepth 1 -name '*.o' ! -name 'linux_*' -delete
  printf '%s\n' "$compiler" > "$build/objects/compiler.txt"
fi

# Track import-lib origin so switching between strict client builds and SDK CI builds always rebuilds libQt5*.a.
if [ -n "$CLIENT_DIR" ]; then
  qt_lib_source="client:$CLIENT_DIR"
else
  qt_lib_source="sdk:$QT_SDK"
fi
if [ "$(cat "$build/lib/source.txt" 2>/dev/null || true)" != "$qt_lib_source" ]; then
  rm -f "$build/lib"/libQt5*.a "$build/lib"/Qt5*.def
  printf '%s\n' "$qt_lib_source" > "$build/lib/source.txt"
fi

for m in Qt5Core Qt5Gui Qt5Widgets Qt5Network; do
  if [ ! -f "$build/lib/lib$m.a" ]; then
    if [ -n "$CLIENT_DIR" ]; then
      [ -f "$CLIENT_DIR/$m.dll" ] || { echo "hook/build.sh: missing $CLIENT_DIR/$m.dll" >&2; exit 1; }
      (cd "$build/lib" && gendef - "$CLIENT_DIR/$m.dll" > "$m.def" 2>/dev/null && dlltool -d "$m.def" -D "$m.dll" -l "lib$m.a")
    elif [ -f "$QT_SDK/lib/lib$m.a" ]; then
      cp "$QT_SDK/lib/lib$m.a" "$build/lib/lib$m.a"
    elif [ -f "$QT_SDK/lib/lib$m.dll.a" ]; then
      cp "$QT_SDK/lib/lib$m.dll.a" "$build/lib/lib$m.a"
    elif [ -f "$QT_SDK/bin/$m.dll" ]; then
      (cd "$build/lib" && gendef - "$QT_SDK/bin/$m.dll" > "$m.def" 2>/dev/null && dlltool -d "$m.def" -D "$m.dll" -l "lib$m.a")
    else
      echo "hook/build.sh: $m import library or DLL not found under QT_SDK=$QT_SDK" >&2
      exit 1
    fi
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

wasmtime_version="v52.0.1"
wasmtime_sha256="0225cb1e9f4a2f7f6f6dbba68c17dd24df80821aeb4908fc7d54d717701b6294"
wasmtime_url="https://github.com/bytecodealliance/wasmtime/releases/download/${wasmtime_version}/wasmtime-${wasmtime_version}-x86_64-mingw-c-api.zip"
wasmtime_dir="${WASMTIME_DIR:-$build/wasmtime}"
wasmtime_inc="$wasmtime_dir/include"
wasmtime_lib="$wasmtime_dir/lib/libwasmtime.a"

# -iquote: a file of ours must never stand in for a system header of the same name.
cxxflags=(-std=c++17 -O2 -Wall -Wextra -fno-strict-aliasing -DUNICODE -D_UNICODE -DQT_NO_DEBUG -DQT_NO_KEYWORDS -DQT_CORE_LIB -DQT_GUI_LIB
  -DQT_WIDGETS_LIB -DQT_NETWORK_LIB -DQT_PLUGIN -iquote "$here/src" -iquote "$here/../api"
  -iquote "$here/third_party/minhook/include" -iquote "$here/third_party/audio"
  -isystem "$wasmtime_inc"
  -I"$inc" -I"$inc/QtCore" -I"$inc/QtGui" -I"$inc/QtWidgets" -I"$inc/QtNetwork"
  -I"$build/gen")

ensure_wasmtime() {
  local stamp="${wasmtime_version}-${wasmtime_sha256}"
  if [ -n "${WASMTIME_DIR:-}" ]; then
    if [ -f "$wasmtime_inc/wasmtime.h" ] && [ -f "$wasmtime_lib" ]; then
      return 0
    fi
    echo "hook/build.sh: WASMTIME_DIR=$WASMTIME_DIR missing include/wasmtime.h or lib/libwasmtime.a" >&2
    exit 1
  fi
  if [ -f "$wasmtime_inc/wasmtime.h" ] && [ -f "$wasmtime_lib" ] \
     && [ "$(cat "$wasmtime_dir/.version" 2>/dev/null || true)" = "$stamp" ]; then
    return 0
  fi
  (
    set -euo pipefail
    tmp="$(mktemp --suffix=.zip)"
    ex="$(mktemp -d)"
    trap 'rm -rf "$tmp" "$ex"' EXIT
    echo "downloading wasmtime ${wasmtime_version} (x86_64-mingw-c-api)..."
    curl -fsSL "$wasmtime_url" -o "$tmp"
    if ! echo "${wasmtime_sha256}  $tmp" | sha256sum -c -; then
      echo "hook/build.sh: SHA-256 mismatch for wasmtime archive" >&2
      exit 1
    fi
    sys_tar="$(cygpath -u "${SYSTEMROOT:-C:\\Windows}" 2>/dev/null || echo /c/Windows)/System32/tar.exe"
    if command -v unzip >/dev/null 2>&1; then
      unzip -q "$tmp" -d "$ex"
    elif [ -x "$sys_tar" ]; then
      "$sys_tar" -xf "$(cygpath -w "$tmp")" -C "$(cygpath -w "$ex")"
    else
      powershell.exe -NoProfile -Command "Expand-Archive -LiteralPath '$(cygpath -w "$tmp")' -DestinationPath '$(cygpath -w "$ex")' -Force"
    fi
    rm -rf "$wasmtime_dir"
    mkdir -p "$wasmtime_dir"
    cp -r "$ex/wasmtime-${wasmtime_version}-x86_64-mingw-c-api/." "$wasmtime_dir/"
    printf '%s\n' "$stamp" > "$wasmtime_dir/.version"
    echo "installed $wasmtime_lib"
  )
}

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
allLibs=(-L"$build/lib" -lQt5Widgets -lQt5Gui -lQt5Network -lQt5Core -lopengl32 "$wasmtime_lib" -lws2_32 -ladvapi32 -luserenv -lntdll -lbcrypt -lole32)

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

# verify <drydockmods.dll>: would the client load it? By its imports, and by loading it with the client's own DLLs (or QT_SDK in CI mode).
verify() {
  local work code=0
  [ -f "$1" ] || { echo "hook/build.sh: $1 isn't there" >&2; return 1; }
  if [ -n "$CLIENT_DIR" ]; then
    CLIENT_DIR="$CLIENT_DIR" bash "$here/check-imports.sh" "$1" || code=1
  else
    echo "[ci] CLIENT_DIR unset: skipping client DLL import diff; running load_test against QT_SDK"
  fi
  local lt_ok=1
  if ! g++ "${cxxflags[@]}" -o "$build/load_test.exe" "$here/tests/load_test.cpp" "${lookLibs[@]}"; then
    code=1
    lt_ok=0
  fi
  # Qt looks for the plugin in a folder named generic; the log's folder has to be empty before.
  work="$(mktemp -d)"
  mkdir -p "$work/plugins/generic" "$work/mods"
  cp "$1" "$work/plugins/generic/drydockmods.dll"
  if [ "$lt_ok" = 1 ]; then
    if [ -n "$CLIENT_DIR" ]; then
      PATH="$CLIENT_DIR_U:$PATH" QT_QPA_PLATFORM_PLUGIN_PATH="$(cygpath -m "$CLIENT_DIR/platforms")" QT_QPA_PLATFORM=windows QT_ASSUME_STDERR_HAS_CONSOLE=1 \
        QT_PLUGIN_PATH="$(cygpath -m "$work/plugins")" QT_QPA_GENERIC_PLUGINS=drydockmods DRYDOCK_MODS_DIR="$(cygpath -m "$work/mods")" \
        "$build/load_test.exe" "$(cygpath -m "$work/plugins/generic/drydockmods.dll")" "$(cygpath -am "$CLIENT_DIR")" || code=1
    else
      if [ ! -f "$runtime_qt_dir/Qt5Core.dll" ]; then
        echo "hook/build.sh: Qt5Core.dll not found in $runtime_qt_dir; cannot run load_test" >&2
        code=1
      else
        local qt_u
        qt_u="$(cygpath -u "$runtime_qt_dir")"
        PATH="$qt_u:$MINGW_BIN_U:$PATH" QT_QPA_PLATFORM_PLUGIN_PATH="$(cygpath -m "$runtime_platforms")" QT_QPA_PLATFORM="$runtime_qpa" QT_ASSUME_STDERR_HAS_CONSOLE=1 \
          QT_PLUGIN_PATH="$(cygpath -m "$work/plugins")" QT_QPA_GENERIC_PLUGINS=drydockmods DRYDOCK_MODS_DIR="$(cygpath -m "$work/mods")" \
          "$build/load_test.exe" "$(cygpath -m "$work/plugins/generic/drydockmods.dll")" . || code=1
      fi
    fi
  fi
  rm -rf "$work"
  [ "$code" = 0 ] || { echo "hook/build.sh: REFUSED, the client would start without this hook: $1" >&2; return 1; }
}

# plugin <output> <libraries...>, from `objects`. A hook that fails the checks doesn't stay where a release would take it from.
plugin() {
  mkdir -p "$(dirname "$1")"
  "$QT_SDK/bin/moc.exe" -I"$inc" -I"$inc/QtCore" -I"$inc/QtGui" "$here/src/plugin.h" -o "$build/gen/moc_plugin.cpp"
  g++ "${cxxflags[@]}" -shared -o "$1" "$here/src/plugin.cpp" "$build/gen/moc_plugin.cpp" "${objects[@]}" "${@:2}"
  strip --strip-unneeded "$1"
  verify "$1" || { mv -f "$1" "$1.refused"; return 1; }
  echo "built $1"
}

# tests <output> <libraries...>, from `objects`
tests() {
  if [ -z "$CLIENT_COPIES" ]; then
    echo "[ci] CLIENT_COPIES unset: skipping saved-client tests.exe"
    return 0
  fi
  local repo test_mods qt_u
  repo="$(cd "$here/.." && pwd)"
  qt_u="$(cygpath -u "$runtime_qt_dir")"
  g++ "${cxxflags[@]}" -o "$1" "$here/tests/tests.cpp" "${objects[@]}" "${@:2}"
  echo "built $1"
  # With the client's own Qt DLLs (or QT_SDK when CLIENT_DIR is unset). The windows platform gives a graphics context without a window.
  PATH="$qt_u:$MINGW_BIN_U:$PATH" QT_QPA_PLATFORM_PLUGIN_PATH="$(cygpath -m "$runtime_platforms")" QT_QPA_PLATFORM=windows \
    MODS_REPO="$repo" TEST_PICTURES="$(dirname "$1")" "$1"
}

# all_tests <output> <libraries...>, from `objects`
all_tests() {
  local repo test_mods mod_dirs=() d
  repo="$(cd "$here/.." && pwd)"
  test_mods="$build/test-mods"
  if [ -x "$repo/kit/build.sh" ] || [ -f "$repo/kit/build.sh" ]; then
    for d in "$here"/tests/mods/*; do [ -d "$d" ] && [ -f "$d/mod.json" ] && mod_dirs+=("$d"); done
    [ -d "$repo/examples/mixin" ] && [ -f "$repo/examples/mixin/mod.json" ] && mod_dirs+=("$repo/examples/mixin")
    if [ "${#mod_dirs[@]}" -gt 0 ]; then
      OUT="$test_mods" MINGW_BIN="$MINGW_BIN" CLIENT_DIR="$CLIENT_DIR" bash "$repo/kit/build.sh" "${mod_dirs[@]}"
    fi
  fi
  local sources=("$here/tests/all.cpp")
  for f in "$here"/tests/*_tests.cpp; do [ -e "$f" ] && sources+=("$f"); done
  local qt_u
  qt_u="$(cygpath -u "$runtime_qt_dir")"
  g++ "${cxxflags[@]}" -o "$1" "${sources[@]}" "${objects[@]}" "${@:2}"
  echo "built $1"
  PATH="$qt_u:$MINGW_BIN_U:$PATH" QT_QPA_PLATFORM_PLUGIN_PATH="$(cygpath -m "$runtime_platforms")" QT_QPA_PLATFORM="$runtime_qpa" \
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
  local qt_u
  qt_u="$(cygpath -u "$runtime_qt_dir")"
  g++ "${cxxflags[@]}" -o "$1" "$here/tests/files_sandbox_test.cpp" "$here/src/mods/files.cpp" -L"$build/lib" -lQt5Core
  echo "built $1"
  PATH="$qt_u:$MINGW_BIN_U:$PATH" "$1"
}

case "$what" in
  look)
    cxxflags+=(-DDRYDOCK_LOOK)
    compile "${look[@]}"
    plugin "$build/look/plugins/generic/drydockmods.dll" "${lookLibs[@]}"
    tests "$build/look/tests.exe" "${lookLibs[@]}"
    ;;
  plugin)
    ensure_wasmtime
    compile "${everything[@]}"
    plugin "$build/plugins/generic/drydockmods.dll" "${allLibs[@]}"
    ;;
  test)
    ensure_wasmtime
    compile "${everything[@]}"
    tests "$build/tests.exe" "${allLibs[@]}"
    all_tests "$build/all_tests.exe" "${allLibs[@]}"
    display_packs_test "$build/display_packs_test.exe"
    files_sandbox_test "$build/files_sandbox_test.exe"
    ;;
  all)
    ensure_wasmtime
    compile "${everything[@]}"
    plugin "$build/plugins/generic/drydockmods.dll" "${allLibs[@]}"
    tests "$build/tests.exe" "${allLibs[@]}"
    all_tests "$build/all_tests.exe" "${allLibs[@]}"
    display_packs_test "$build/display_packs_test.exe"
    files_sandbox_test "$build/files_sandbox_test.exe"
    ;;
  verify) verify "${2:?verify which dll?}" ;;
  *) echo "usage: $0 [plugin|test|look|all|verify <dll>]" >&2; exit 2 ;;
esac
