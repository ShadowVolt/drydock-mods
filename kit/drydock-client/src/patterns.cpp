// SPDX-License-Identifier: MIT
#include "patterns.h"

#include <cstring>

int countBytes(const QByteArray& hay, const QByteArray& needle)
{
    if (needle.isEmpty())
        return 0;
    int n = 0;
    for (int i = hay.indexOf(needle); i >= 0; i = hay.indexOf(needle, i + 1))
        ++n;
    return n;
}

bool branchWhenCallReturnsTrue(const QByteArray& code, quint32 codeRva, quint32 calleeRva, quint32* target)
{
    const auto byte = [&](int i) { return quint8(code.at(i)); };
    const auto rel32 = [&](int i) {
        qint32 v;
        std::memcpy(&v, code.constData() + i, 4);
        return v;
    };
    int found = 0;
    quint32 where = 0;
    // e8 rel32, 84 c0, then 75 rel8 (2 bytes) or 0f 85 rel32 (6 bytes).
    for (int i = 0; i + 9 <= code.size(); ++i) {
        if (byte(i) != 0xe8 || quint32(qint64(codeRva) + i + 5 + rel32(i + 1)) != calleeRva)
            continue;
        if (byte(i + 5) != 0x84 || byte(i + 6) != 0xc0)
            continue;
        const int j = i + 7;
        if (byte(j) == 0x75) {
            where = quint32(qint64(codeRva) + j + 2 + qint8(byte(j + 1)));
            ++found;
        } else if (byte(j) == 0x0f && j + 6 <= code.size() && byte(j + 1) == 0x85) {
            where = quint32(qint64(codeRva) + j + 6 + rel32(j + 2));
            ++found;
        }
    }
    if (found != 1)
        return false;
    *target = where;
    return true;
}

QVector<int> findMasked(const QByteArray& hay, const QByteArray& pattern, const QByteArray& mask)
{
    QVector<int> at;
    if (pattern.isEmpty() || mask.size() != pattern.size())
        return at;
    for (int i = 0; i + pattern.size() <= hay.size(); ++i) {
        bool same = true;
        for (int j = 0; j < pattern.size() && same; ++j)
            same = mask.at(j) == '?' || hay.at(i + j) == pattern.at(j);
        if (same)
            at.append(i);
    }
    return at;
}

int countCallsTo(const QByteArray& code, quint32 codeRva, quint32 calleeRva)
{
    int n = 0;
    for (int i = 0; i + 5 <= code.size(); ++i) {
        if (quint8(code.at(i)) != 0xe8)
            continue;
        qint32 rel;
        std::memcpy(&rel, code.constData() + i + 1, 4);
        if (quint32(qint64(codeRva) + i + 5 + rel) == calleeRva)
            ++n;
    }
    return n;
}

QVector<int> callSitesFollowedBy(const QByteArray& code, quint32 codeRva, quint32 calleeRva, const QByteArray& tail)
{
    QVector<int> at;
    for (int i = 0; i + 5 + tail.size() <= code.size(); ++i) {
        if (quint8(code.at(i)) != 0xe8)
            continue;
        qint32 rel;
        std::memcpy(&rel, code.constData() + i + 1, 4);
        if (quint32(qint64(codeRva) + i + 5 + rel) == calleeRva &&
            std::memcmp(code.constData() + i + 5, tail.constData(), size_t(tail.size())) == 0)
            at.append(i);
    }
    return at;
}
