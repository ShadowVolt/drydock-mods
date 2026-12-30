// SPDX-License-Identifier: MIT
// Pure helpers for coexisting with other OpenShores/Drydock hook binaries and guarding loader startup.
#pragma once

#include <QString>
#include <QStringList>
#include <QtGlobal>

// Returns true when environment variables or loaded libraries indicate another hook build is already active.
// When returning true and `reason` is non-null, writes a human-readable explanation into `*reason`.
bool shouldStayIdleForOtherHooks(const QString& qtPlugins, const QString& ldPreload, const QStringList& loadedBasenames,
                                 QString* reason = nullptr, const QString& openShoresHooks = QString());

// Lists basenames of loaded shared objects (Linux: dl_iterate_phdr; Windows: known hook DLLs via GetModuleHandleW).
QStringList loadedLibraryBasenames();

// Returns true only when the vtable, slot index, original entry pointer, and pointer swap all succeeded.
bool shouldStartLoader(quintptr table, int slot, quintptr theirs, bool swapped);
