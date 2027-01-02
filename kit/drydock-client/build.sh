#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Builds the drydock-client OSM mod (and its unit tests) with MinGW-w64 GCC 11+ and Qt 5.15 headers.
#
#   QT_SDK=<Qt 5.15 mingw64 prefix> CLIENT_DIR=<client install> ./kit/drydock-client/build.sh [mod|test|all]
#
# MINGW_BIN   folder with g++, gendef, dlltool, objdump (default: /c/Tools/msys2/mingw64/bin)
# QT_SDK      folder with include/ and bin/moc.exe for Qt 5.15.x (headers only; nothing from it is linked or shipped)
# CLIENT_DIR  the game client's install folder, read only: import libraries are generated from its own Qt5*.dll
# OUT         output mod folder (default: <repo>/build/mods/drydock-client)
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../.." && pwd)"
what="${1:-all}"
MINGW_BIN="${MINGW_BIN:-/c/Tools/msys2/mingw64/bin}"
: "${QT_SDK:?set QT_SDK to the Qt 5.15 prefix that has include/ and bin/moc.exe}"
: "${CLIENT_DIR:?set CLIENT_DIR to the client install folder (read only)}"
out="${OUT:-$root/build/mods/drydock-client}"

export PATH="$MINGW_BIN:$PATH"
build="$here/build"
mkdir -p "$build/lib" "$build/gen" "$out"

# Import libraries from the client's own Qt DLLs (read only; output stays in build/lib).
for m in Qt5Core Qt5Gui Qt5Widgets Qt5Network; do
  if [ ! -f "$build/lib/lib$m.a" ]; then
    (cd "$build/lib" && gendef - "$CLIENT_DIR/$m.dll" > "$m.def" && dlltool -d "$m.def" -D "$m.dll" -l "lib$m.a")
  fi
done

inc="$QT_SDK/include"
# -ffp-contract=off: no fused multiply-add, so hullVolumeFix grid points and matrices match the client bit for bit.
cxxflags=(-std=c++17 -O2 -Wall -Wextra -Wno-unused-parameter -fno-strict-aliasing -ffp-contract=off
  -DUNICODE -D_UNICODE -DQT_NO_DEBUG -DQT_CORE_LIB -DQT_GUI_LIB -DQT_WIDGETS_LIB -DQT_NETWORK_LIB
  -DDRYDOCK_AS_MOD -I"$root/api"
  -isystem "$inc/QtCore" -isystem "$inc/QtGui" -isystem "$inc/QtWidgets" -isystem "$inc/QtNetwork" -idirafter "$inc" -I"$build/gen")
libs=(-L"$build/lib" -lQt5Widgets -lQt5Gui -lQt5Network -lQt5Core -lpsapi -lwinmm -liphlpapi -lws2_32)

common=(
  "$here/src/coffsymbols.cpp"
  "$here/src/patterns.cpp"
  "$here/src/request.cpp"
  "$here/src/thumbnail.cpp"
  "$here/src/pngstamp.cpp"
  "$here/src/confirmdialog.cpp"
  "$here/src/lifetimes.cpp"
  "$here/src/libraryrefresh.cpp"
  "$here/src/dialogwatch.cpp"
  "$here/src/exporttarget.cpp"
  "$here/src/chatreply.cpp"
  "$here/src/codepatch.cpp"
  "$here/src/guards.cpp"
  "$here/src/hullvoxels.cpp"
  "$here/src/hullvolume.cpp"
  "$here/src/knownbuilds.cpp"
  "$here/src/perfreport.cpp"
  "$here/src/stacksampler.cpp"
  "$here/src/trashall.cpp"
  "$build/gen/moc_libraryrefresh.cpp"
  "$build/gen/moc_chatreply.cpp"
)

"$QT_SDK/bin/moc.exe" -I"$inc" -I"$inc/QtCore" "$here/src/libraryrefresh.h" -o "$build/gen/moc_libraryrefresh.cpp"
"$QT_SDK/bin/moc.exe" -I"$inc" -I"$inc/QtCore" "$here/src/chatreply.h" -o "$build/gen/moc_chatreply.cpp"

fill_manifest_files() {
  local folder="$1"
  [ -f "$folder/mod.sig" ] && return 0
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
}

if [ "$what" = mod ] || [ "$what" = all ]; then
  rm -f "$out/mod.sig"
  g++ "${cxxflags[@]}" -shared -o "$out/drydockclient.dll" \
    "$here/src/modentry.cpp" "$here/src/gamebinding.cpp" "$here/src/hookjob.cpp" "$here/src/libraryjob.cpp" \
    "${common[@]}" "${libs[@]}" -lversion
  cp "$here/mod.json" "$out/mod.json"
  fill_manifest_files "$out"
  exports="$(objdump -p "$out/drydockclient.dll" | awk '/^\t\[[ ]*[0-9]+\] / {print $NF}' | tr '\n' ' ')"
  for req in osm_mod_entry osm_mod_native; do
    if ! grep -qw "$req" <<< "$exports"; then
      echo "drydock-client: $out/drydockclient.dll missing export $req" >&2
      exit 1
    fi
  done
  echo "built $out/drydockclient.dll (exports ok)"
fi

if [ "$what" = test ] || [ "$what" = all ]; then
  g++ "${cxxflags[@]}" -o "$build/unit_tests_mod.exe" "$here/tests/unit_tests.cpp" "$here/src/gamebinding.cpp" \
    "${common[@]}" "${libs[@]}"
  echo "built $build/unit_tests_mod.exe"
  PATH="$CLIENT_DIR:$PATH" QT_QPA_PLATFORM_PLUGIN_PATH="$CLIENT_DIR/platforms" QT_QPA_PLATFORM=minimal \
    "$build/unit_tests_mod.exe"
fi
