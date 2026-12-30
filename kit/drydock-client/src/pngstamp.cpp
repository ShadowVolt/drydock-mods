// SPDX-License-Identifier: MIT
#include "pngstamp.h"

#include <QCryptographicHash>

namespace {

const char kSignature[8] = {'\x89', 'P', 'N', 'G', '\r', '\n', '\x1a', '\n'};

quint32 crc32(const char* p, int n)
{
    static quint32 table[256];
    static bool ready = false;
    if (!ready) {
        for (quint32 i = 0; i < 256; ++i) {
            quint32 c = i;
            for (int k = 0; k < 8; ++k)
                c = (c & 1) ? 0xedb88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        ready = true;
    }
    quint32 c = 0xffffffffu;
    for (int i = 0; i < n; ++i)
        c = table[(c ^ quint8(p[i])) & 0xff] ^ (c >> 8);
    return c ^ 0xffffffffu;
}

quint32 be32(const char* p)
{
    return (quint32(quint8(p[0])) << 24) | (quint32(quint8(p[1])) << 16) | (quint32(quint8(p[2])) << 8) | quint8(p[3]);
}

void putBe32(QByteArray& out, quint32 v)
{
    out.append(char(v >> 24)).append(char(v >> 16)).append(char(v >> 8)).append(char(v));
}

bool startsWithIhdr(const QByteArray& png)
{
    return png.size() >= 33 && png.startsWith(QByteArray(kSignature, 8)) && be32(png.constData() + 8) == 13 &&
           png.mid(12, 4) == "IHDR";
}

} // namespace

QByteArray sha256Hex(const QByteArray& bytes)
{
    return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();
}

QList<QByteArray> pngTextValues(const QByteArray& png, const QByteArray& key)
{
    QList<QByteArray> found;
    if (!png.startsWith(QByteArray(kSignature, 8)))
        return found;
    const char* d = png.constData();
    qint64 at = 8;
    const qint64 size = png.size();
    // Each pass moves forward by at least 12 bytes, so this ends on any input.
    while (at + 12 <= size) {
        const quint32 len = be32(d + at);
        if (qint64(len) > size - at - 12)
            break; // runs past the end
        const char* type = d + at + 4;
        if (crc32(type, int(len) + 4) != be32(d + at + 8 + len))
            break; // damaged: trust nothing after it
        if (QByteArray(type, 4) == "tEXt") {
            const QByteArray body(type + 4, int(len));
            const int z = body.indexOf('\0');
            if (z > 0 && body.left(z) == key)
                found.append(body.mid(z + 1));
        }
        if (QByteArray(type, 4) == "IEND")
            break;
        at += 12 + qint64(len);
    }
    return found;
}

QByteArray pngWithText(const QByteArray& png, const QByteArray& key, const QByteArray& text)
{
    if (!startsWithIhdr(png) || key.isEmpty() || key.size() > 79 || key.contains('\0') || text.contains('\0'))
        return QByteArray();
    QByteArray chunk;
    putBe32(chunk, quint32(key.size() + 1 + text.size()));
    chunk.append("tEXt").append(key).append('\0').append(text);
    putBe32(chunk, crc32(chunk.constData() + 4, chunk.size() - 4));
    return png.left(33) + chunk + png.mid(33);
}

ThumbnailOrigin thumbnailOrigin(const QByteArray& png, const QByteArray& sohBytes, QByteArray* stamped)
{
    const QList<QByteArray> values = pngTextValues(png, kSohHashKey);
    if (values.isEmpty())
        return ThumbnailOrigin::NotMarked;
    if (stamped)
        *stamped = values.first();
    const QByteArray want = sha256Hex(sohBytes);
    for (const QByteArray& v : values)
        if (v.trimmed().toLower() != want)
            return ThumbnailOrigin::AnotherFile;
    return ThumbnailOrigin::ThisFile;
}

ThumbnailOrigin originAfterLoad(ThumbnailOrigin origin, const QByteArray& hashBefore, const QByteArray& hashAfter)
{
    if (hashBefore.isEmpty() || hashAfter == hashBefore)
        return origin;
    return ThumbnailOrigin::AnotherFile;
}

QString originName(ThumbnailOrigin o)
{
    switch (o) {
    case ThumbnailOrigin::ThisFile:
        return QStringLiteral("this file");
    case ThumbnailOrigin::AnotherFile:
        return QStringLiteral("another file");
    case ThumbnailOrigin::NotMarked:
        return QStringLiteral("not marked");
    case ThumbnailOrigin::DesignerView:
        return QStringLiteral("designer view");
    }
    return QString();
}
