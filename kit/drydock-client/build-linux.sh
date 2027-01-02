#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Builds the drydock-client OSM mod for Linux x86_64 (.so) and its Linux ELF unit tests.
#
#   ./kit/drydock-client/build-linux.sh [mod|test|all]
#
# Requires g++ 11+, Qt 5 development headers (Qt5Core, Qt5Gui, Qt5Widgets, Qt5Network), and moc.
# LINUX_TEST_ELF  optional path to a read-only Linux OpenShores ELF binary for bindImage tests
# OUT             output mod folder (default: <repo>/build/mods/drydock-client)
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../.." && pwd)"
what="${1:-all}"
out="${OUT:-$root/build/mods/drydock-client}"
build="$here/build-linux"
mkdir -p "$build/gen" "$out"

CXX="${LINUX_CXX:-g++}"
MOC="${MOC:-$(command -v moc || true)}"
if [ -z "$MOC" ] && [ -x /usr/lib/qt5/bin/moc ]; then
  MOC=/usr/lib/qt5/bin/moc
fi
[ -n "$MOC" ] || { echo "drydock-client: moc not found" >&2; exit 1; }

qt_raw="$(pkg-config --cflags Qt5Core Qt5Gui Qt5Widgets Qt5Network)"
read -r -a qt_moc_cflags <<< "$qt_raw"
qt_cflags=()
for flag in "${qt_moc_cflags[@]}"; do
  case "$flag" in
    -I*) qt_cflags+=("-isystem" "${flag#-I}") ;;
    *)   qt_cflags+=("$flag") ;;
  esac
done
read -r -a qt_libs <<< "$(pkg-config --libs Qt5Core Qt5Gui Qt5Widgets Qt5Network)"

# -ffp-contract=off: no fused multiply-add, so math matches the client bit for bit.
cxxflags=(-std=c++17 -O2 -fPIC -fvisibility=hidden -Wall -Wextra -Wno-unused-parameter
  -Wno-stringop-overflow -fno-strict-aliasing -ffp-contract=off
  -DQT_NO_DEBUG -DDRYDOCK_AS_MOD -I"$root/api" "${qt_cflags[@]}" -I"$build/gen")

"$MOC" "${qt_moc_cflags[@]}" "$here/src/libraryrefresh.h" -o "$build/gen/moc_libraryrefresh.cpp"
"$MOC" "${qt_moc_cflags[@]}" "$here/src/chatreply.h" -o "$build/gen/moc_chatreply.cpp"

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
  "$here/src/wayland_mouse.cpp"
  "$build/gen/moc_libraryrefresh.cpp"
  "$build/gen/moc_chatreply.cpp"
)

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

if [ "$what" = mod ] || [ "$what" = all ]; then
  # Preserve any existing drydockclient.dll / other targets when merging Linux .so output.
  rm -f "$out/mod.sig"
  "$CXX" "${cxxflags[@]}" -shared -o "$out/drydockclient.so" \
    "$here/src/modentry.cpp" "$here/src/gamebinding.cpp" "$here/src/hookjob.cpp" "$here/src/libraryjob.cpp" \
    "${common[@]}" "${qt_libs[@]}" -ldl -lpthread
  cp "$here/mod.json" "$out/mod.json"
  fill_manifest_files "$out"
  syms="$(nm -D --defined-only -g "$out/drydockclient.so" | awk '{print $3}' | sort -u)"
  for req in osm_mod_entry osm_mod_native; do
    if ! grep -qx "$req" <<< "$syms"; then
      echo "drydock-client: $out/drydockclient.so missing export $req" >&2
      exit 1
    fi
  done
  echo "built $out/drydockclient.so (exports ok)"
fi

if [ "$what" = test ] || [ "$what" = all ]; then
  test_flags=(-std=c++17 -O2 -fPIC -Wall -Wextra -Wno-unused-parameter -Wno-stringop-overflow
    -fno-strict-aliasing -ffp-contract=off -DQT_NO_DEBUG -I"$root/api" "${qt_cflags[@]}" -I"$build/gen")
  "$CXX" "${test_flags[@]}" -o "$build/linux_tests" \
    "$here/tests/linux_tests.cpp" "$here/src/gamebinding.cpp" \
    "${common[@]}" "${qt_libs[@]}" -ldl -lpthread
  echo "built $build/linux_tests"
  QT_QPA_PLATFORM=offscreen "$build/linux_tests"
fi
