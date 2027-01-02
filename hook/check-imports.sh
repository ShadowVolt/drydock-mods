#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Does the client's folder have everything a built DLL asks for? Windows refuses a DLL with one name missing, and Qt says nothing.
#
#   MINGW_BIN=<GCC 11 mingw64 bin> CLIENT_DIR=<client install> hook/check-imports.sh <file.dll> ...
#
# Every imported name is looked up in the client's own DLL of that name (only read). A DLL the client doesn't ship has to be one of
# Windows'. Ends with 1 and names what is missing.
set -euo pipefail

: "${CLIENT_DIR:?set CLIENT_DIR to the client install folder (only read)}"
[ -z "${MINGW_BIN:-}" ] || export PATH="$MINGW_BIN:$PATH"
export LC_ALL=C
windows="$(cygpath -u "${SYSTEMROOT:-C:\\Windows}" 2>/dev/null || echo /c/Windows)/System32"

exports_of() { objdump -p "$1" | tr -d '\r' | awk '/^\[Ordinal\/Name Pointer\] Table/ { on = 1; next } on && /^[ \t]*\[ *[0-9]+\]/ { print $NF; next } on && NF == 0 { exit }' || true; }
imports_of() { objdump -p "$1" | tr -d '\r' | awk '/^[ \t]*DLL Name: / { dll = $3; print dll, "."; next } dll && /^[ \t]*[0-9a-f]+[ \t]+[0-9]+[ \t]+[^ \t]+/ { print dll, $3; next } dll && NF == 0 { dll = "" }'; }

work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
failed=0
for file in "$@"; do
  [ -f "$file" ] || { echo "$file isn't there" >&2; exit 1; }
  imports_of "$file" > "$work/imports"
  [ -s "$work/imports" ] || { echo "$file: no imports found, so nothing was checked" >&2; exit 1; }
  bad=0
  count=0
  while read -r dll; do
    awk -v d="$dll" '$1 == d && $2 != "." { print $2 }' "$work/imports" | sort -u > "$work/wanted"
    if [ -f "$CLIENT_DIR/$dll" ]; then
      [ -s "$work/exports-$dll" ] || exports_of "$CLIENT_DIR/$dll" | sort -u > "$work/exports-$dll"
      missing="$(comm -23 "$work/wanted" "$work/exports-$dll")"
      count=$((count + $(wc -l < "$work/wanted")))
      if [ -n "$missing" ]; then
        bad=1
        failed=1
        while read -r name; do echo "$file needs $name, which the client's $dll doesn't have" >&2; done <<< "$missing"
      fi
    elif [ "${dll,,}" = "api-ms-win-core-synch-l1-2-0.dll" ] && [ -f "$windows/kernelbase.dll" ]; then
      # Windows 8+ API-set forwarder resolved by the OS loader to kernelbase.dll (WaitOnAddress / WakeByAddress*).
      [ -s "$work/exports-kernelbase.dll" ] || exports_of "$windows/kernelbase.dll" | sort -u > "$work/exports-kernelbase.dll"
      missing="$(comm -23 "$work/wanted" "$work/exports-kernelbase.dll")"
      count=$((count + $(wc -l < "$work/wanted")))
      if [ -n "$missing" ]; then
        bad=1
        failed=1
        while read -r name; do echo "$file needs $name (via $dll), which Windows kernelbase.dll doesn't have" >&2; done <<< "$missing"
      fi
    elif [ ! -f "$windows/$dll" ]; then
      bad=1
      failed=1
      echo "$file needs $dll, which neither the client nor Windows has" >&2
    fi
  done < <(cut -d' ' -f1 "$work/imports" | sort -u)
  [ "$bad" = 1 ] || echo "$file: all $count names it takes from the client's DLLs are there"
done
exit "$failed"
