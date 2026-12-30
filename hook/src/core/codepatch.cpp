// SPDX-License-Identifier: MIT
#include "codepatch.h"

#include "os/os.h"

#include <cstring>

namespace codepatch {

namespace {
constexpr quintptr kPage = 0x1000;
} // namespace

NearBlock allocNear(quintptr target)
{
    NearBlock b;
    void* p = os::allocNearMemory(target, 2 * kPage);
    if (!p)
        return b;
    b.code = static_cast<quint8*>(p);
    b.data = b.code + kPage;
    std::memset(b.code, 0xcc, kPage); // int3 anywhere the guard doesn't write
    return b;
}

bool finishCode(const NearBlock& b)
{
    return b.code && os::makeExecutable(b.code, kPage);
}

void freeNear(const NearBlock& b)
{
    if (b.code)
        os::freeMemory(b.code, 2 * kPage);
}

bool rel32(quintptr from, int len, quintptr to, qint32* out)
{
    const qint64 d = qint64(to) - qint64(from + len);
    if (d < INT32_MIN || d > INT32_MAX)
        return false;
    *out = qint32(d);
    return true;
}

bool writeChecked(quintptr at, const QByteArray& expect, const QByteArray& bytes, QString* why)
{
    if (expect.size() != bytes.size()) {
        *why = QStringLiteral("patch and original differ in length");
        return false;
    }
    if (std::memcmp(reinterpret_cast<const void*>(at), expect.constData(), size_t(expect.size())) != 0) {
        *why = QStringLiteral("the code at the patch site isn't what was checked");
        return false;
    }
    return os::writeCodeBytes(reinterpret_cast<void*>(at), bytes.constData(), size_t(bytes.size()), why);
}

} // namespace codepatch
