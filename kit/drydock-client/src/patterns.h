// SPDX-License-Identifier: MIT
// Exact byte-sequence search, used to check the client's code still has the layout facts the hook
// relies on (field offsets, vtable slots, allocation sizes) before anything is called.
#pragma once

#include <QByteArray>
#include <QtGlobal>
#include <QVector>

// Number of (possibly overlapping) places `needle` occurs in `hay`. 0 for an empty needle.
int countBytes(const QByteArray& hay, const QByteArray& needle);

// Where a stock function goes when a call returns true. Finds the one place in `code` (whose first byte is
// at `codeRva`) where `call calleeRva` (e8 rel32) is followed at once by `test al,al` (84 c0) and `jne`
// (75 rel8 or 0f 85 rel32), and puts the jne's target RVA in *target. False if there is no such place or
// more than one.
bool branchWhenCallReturnsTrue(const QByteArray& code, quint32 codeRva, quint32 calleeRva, quint32* target);

// Places (offsets into `hay`) where `pattern` occurs, reading `mask` byte by byte: '?' in the mask matches any
// byte, anything else must match exactly. `mask` is as long as `pattern`. Overlapping places count.
QVector<int> findMasked(const QByteArray& hay, const QByteArray& pattern, const QByteArray& mask);

// Number of `call rel32` (e8) instructions in `code` (first byte at `codeRva`) that land on `calleeRva`.
int countCallsTo(const QByteArray& code, quint32 codeRva, quint32 calleeRva);

// Offsets into `code` (first byte at `codeRva`) of the `call calleeRva` (e8 rel32) instructions that are
// followed at once by exactly the bytes `tail`.
QVector<int> callSitesFollowedBy(const QByteArray& code, quint32 codeRva, quint32 calleeRva, const QByteArray& tail);
