// SPDX-License-Identifier: MIT
#include "swap.h"

#include "os/os.h"

bool swapSlot(quintptr table, int slot, quintptr expect, quintptr to, QString* why)
{
    why->clear();
    if (!table || slot < 0 || !expect || !to) {
        *why = QStringLiteral("there is no such entry");
        return false;
    }
    void* volatile* entry = reinterpret_cast<void* volatile*>(table) + slot;
    void* const from = reinterpret_cast<void*>(expect);
    if (*entry != from) {
        *why = QStringLiteral("entry %1 of the table holds another function").arg(slot);
        return false;
    }
    return os::swapTablePointer(entry, from, reinterpret_cast<void*>(to), why);
}
