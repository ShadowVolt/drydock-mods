// SPDX-License-Identifier: MIT
// Privacy scrubber for unnamed / procedurally named star systems and coordinates (API 1.2).
// Pure string helper with zero hooks or QSettings access; the host passes hideUnnamedSystems explicitly.
#pragma once

#include <QString>

namespace ship {

// Replaces procedurally generated system codes (e.g. A12'B3'C45'd) with "UNNAMED"
// (or returns an empty QString if the code matches the entire trimmed input) and
// replaces coordinate tuples (x, y, z) with "(-, -, -)".
QString scrubUnnamedSystem(const QString& text);

} // namespace ship
