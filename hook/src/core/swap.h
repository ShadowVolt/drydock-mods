// SPDX-License-Identifier: MIT
// Changes one entry of a table of virtual functions.
#pragma once

#include <QString>
#include <QtGlobal>

// `table` is the address of the table's first function (what an object points to, 16 bytes into the _ZTV symbol).
// Writes `to` into entry `slot` only if it still holds `expect`, in one step, so another thread that calls
// through the table finds either the one function or the other. The page's protection is put back. False, with
// nothing changed and the reason in `why`, otherwise. True with `why` set means the entry is changed but the
// page stayed writable.
bool swapSlot(quintptr table, int slot, quintptr expect, quintptr to, QString* why);
