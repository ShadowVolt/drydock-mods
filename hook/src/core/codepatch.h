// SPDX-License-Identifier: MIT
// In-memory code patches for the crash guards: memory near a module for the guard's own code, and a
// checked write of a few bytes into the client's code. Nothing here knows the game; guards.cpp says
// what to patch.
#pragma once

#include <QByteArray>
#include <QString>
#include <QtGlobal>

namespace codepatch {

// Two pages within reach of a rel32 jump from `target`: `code` (made read+execute by finishCode) and `data`
// (read+write, for counters). Null on failure.
struct NearBlock
{
    quint8* code = nullptr;
    quint8* data = nullptr;
};
NearBlock allocNear(quintptr target);
// Makes the code page read+execute and flushes the instruction cache. False on failure.
bool finishCode(const NearBlock& b);
void freeNear(const NearBlock& b);

// rel32 from the end of a `len`-byte instruction at `from` to `to`; false if out of reach.
bool rel32(quintptr from, int len, quintptr to, qint32* out);

// Writes `bytes` at `at` only if the bytes there are still `expect` (same length), then flushes the
// instruction cache. False, with nothing written, otherwise. True with `why` set means the bytes are in but
// the page's old protection couldn't be restored.
bool writeChecked(quintptr at, const QByteArray& expect, const QByteArray& bytes, QString* why);

} // namespace codepatch
