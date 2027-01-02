#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Can everybody who can start the Linux client load this library too? Run on Linux.
#
#   [CLIENT_LINUX=<the client's folder, with bin and lib>] hook/check-imports-linux.sh <file.so> ...
#
# The client brings no Qt, no C and no C++ library of its own: those are the system's. So a library may ask for nothing newer than the
# client's own program asks for, may need no library that the client does without, and every symbol has to be found.
# Without CLIENT_LINUX the numbers are those of 2.0.9.6. Ends with 1 and names what is wrong.
set -euo pipefail
export LC_ALL=C

versions_of() { objdump -T "$1" | grep -oE '\((GLIBC|GLIBCXX|CXXABI|GCC|Qt)_[0-9][0-9.]*\)|[ (](GLIBC|GLIBCXX|CXXABI|GCC|Qt)_[0-9][0-9.]*' | tr -d ' ()' | sort -u; }
newest() { grep "^$1_" | sed "s/^$1_//" | sort -V | tail -1; }
needed_by() { readelf -d "$1" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p'; }

declare -A most=([GLIBC]=2.35 [GLIBCXX]=3.4.29 [CXXABI]=1.3.13 [GCC]=4.2.0 [Qt]=5.15)
allowed="libQt5Widgets.so.5 libQt5Gui.so.5 libQt5Network.so.5 libQt5Core.so.5 libopenal.so.1 libstdc++.so.6 libm.so.6 libgcc_s.so.1 libc.so.6 ld-linux-x86-64.so.2"
if [ -n "${CLIENT_LINUX:-}" ]; then
  program="$CLIENT_LINUX/bin/OpenShores"
  [ -f "$program" ] || { echo "$program isn't there" >&2; exit 1; }
  asked="$(versions_of "$program")"
  for family in "${!most[@]}"; do
    v="$(newest "$family" <<< "$asked" || true)"
    if [ -n "$v" ]; then
      if [ "$family" = "GCC" ] && [ "$(printf '%s\n%s\n' "$v" "${most[$family]}" | sort -V | tail -1)" = "${most[$family]}" ]; then
        continue
      fi
      most[$family]="$v"
    fi
  done
  allowed="$(needed_by "$program" | tr '\n' ' ')"
fi
# Part of glibc everywhere, or asked for by the system's own Qt5Gui.
allowed="$allowed libdl.so.2 libpthread.so.0 librt.so.1 libGL.so.1"

failed=0
for file in "$@"; do
  [ -f "$file" ] || { echo "$file isn't there" >&2; exit 1; }
  bad=0
  asked="$(versions_of "$file")"
  [ -n "$asked" ] || { echo "$file: no versions found, so nothing was checked" >&2; exit 1; }
  for family in "${!most[@]}"; do
    v="$(newest "$family" <<< "$asked" || true)"
    [ -n "$v" ] || continue
    if [ "$(printf '%s\n%s\n' "$v" "${most[$family]}" | sort -V | tail -1)" != "${most[$family]}" ]; then
      bad=1
      echo "$file asks for ${family}_$v; the client itself asks for no more than ${family}_${most[$family]}" >&2
    fi
  done
  while read -r lib; do
    [ -n "$lib" ] || continue
    grep -qw -- "$lib" <<< "$allowed" || { bad=1; echo "$file needs $lib, which the client does without" >&2; }
  done < <(needed_by "$file")
  stack_flags="$(readelf -lW "$file" | awk '$1 == "GNU_STACK" { fl = ""; for (i = 7; i < NF; ++i) fl = fl (fl ? " " : "") $i; print fl; exit }')"
  if [ "$stack_flags" != "RW" ]; then
    bad=1
    echo "$file: GNU_STACK must be RW (non-executable), got '${stack_flags:-missing}'" >&2
  fi
  missing="$(LD_LIBRARY_PATH="${CLIENT_LINUX:+$CLIENT_LINUX/lib}" ldd -r "$file" 2>&1 | grep -E 'undefined symbol|not found' || true)"
  if [ -n "$missing" ]; then
    bad=1
    echo "$file: $missing" >&2
  fi
  [ "$bad" = 1 ] && failed=1 || echo "$file: asks for nothing that the client does without ($(newest GLIBC <<< "$asked" | sed 's/^/glibc /'))"
done
exit "$failed"
