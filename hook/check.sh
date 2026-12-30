#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Lets the compiler read the hook's files and their tests, and builds nothing.
#
#   MINGW_BIN=<GCC 11 mingw64 bin> QT_SDK=<Qt 5.15 mingw64 prefix> hook/check.sh [file ...]     none: all of game, draw, mods, core and tests
set -uo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
: "${MINGW_BIN:?set MINGW_BIN to the MinGW-w64 GCC 11 bin folder}"
: "${QT_SDK:?set QT_SDK to the Qt 5.15 prefix that has include/}"
export PATH="$MINGW_BIN:$PATH"
q="$QT_SDK/include"
# -idirafter: the prefix may hold another compiler's C headers beside Qt's.
flags=(-std=c++17 -Wall -Wextra -fno-strict-aliasing -DUNICODE -D_UNICODE -DQT_NO_DEBUG -DQT_NO_KEYWORDS -DQT_CORE_LIB -DQT_GUI_LIB -DQT_WIDGETS_LIB -DQT_NETWORK_LIB
  -iquote "$here/src" -iquote "$here/../api" -iquote "$here/tests" -I"$here/../api" -iquote "$here/third_party/minhook/include" -iquote "$here/third_party/audio"
  -isystem "$q/QtCore" -isystem "$q/QtGui" -isystem "$q/QtWidgets" -isystem "$q/QtNetwork" -idirafter "$q")
[ $# -gt 0 ] || set -- "$here"/src/{core,game,draw,mods,ui}/*.cpp "$here"/tests/*.cpp
failed=0
for f in "$@"; do g++ "${flags[@]}" -fsyntax-only "$f" || { echo "FAILED $f"; failed=1; }; done
echo "read $# files"
exit $failed
