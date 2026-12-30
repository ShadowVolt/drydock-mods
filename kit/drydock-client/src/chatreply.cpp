// SPDX-License-Identifier: MIT
#include "chatreply.h"

#include <QMetaMethod>
#include <QtEndian>

namespace {

// The result sentences of AuAtomInterface::DesignerGearSaveSc (auatominterface.cpp:7244-7297), or the
// fixed part of each, with the outcome the hook reports.
struct Phrase
{
    const char* text;
    const char* outcome;
};
const Phrase kPhrases[] = {
    {" burned to disk successfully.", "saved"},
    {" printed on paper successfully.", "saved"},
    {" blueprint stored to ", "saved"},
    {" was defective; it failed during the save.", "mediaDefective"},
    {"The storage media has no free space.", "noFreeSpace"},
    {"The storage media already contains the blueprint.", "alreadyStored"},
    {"The storage media already contains a blueprint with the same name and architect.", "sameNameAndArchitect"},
    {"The storage media reported an error.", "mediaError"},
    {"I need a blank disk or paper or other storage media to store a copy of the blueprint.", "noMedia"},
};

QByteArray utf16be(const QString& s)
{
    QByteArray b;
    b.reserve(s.size() * 2);
    for (QChar c : s) {
        b.append(char(c.unicode() >> 8));
        b.append(char(c.unicode() & 0xff));
    }
    return b;
}

QString fromUtf16be(const char* p, int bytes)
{
    QString s;
    s.reserve(bytes / 2);
    for (int i = 0; i + 1 < bytes; i += 2)
        s.append(QChar(ushort((quint8(p[i]) << 8) | quint8(p[i + 1]))));
    return s;
}

// The QDataStream QString (a big-endian byte count, then UTF-16BE) that holds bytes [at, at+len) of
// `blob`, nearest first. Empty if there is none.
QString enclosingString(const QByteArray& blob, int at, int len)
{
    const int lowest = qMax(0, at - 4 - 4096);
    for (int s = at - 4; s >= lowest; s -= 2) {
        const quint32 n = qFromBigEndian<quint32>(reinterpret_cast<const uchar*>(blob.constData() + s));
        if (n % 2 || qint64(s) + 4 + n > blob.size() || qint64(s) + 4 + n < qint64(at) + len)
            continue;
        return fromUtf16be(blob.constData() + s + 4, int(n));
    }
    return QString();
}

} // namespace

bool findMediaSaveReply(const QByteArray& blob, MediaReply* out)
{
    for (const Phrase& p : kPhrases) {
        const QByteArray needle = utf16be(QString::fromLatin1(p.text));
        const int at = blob.indexOf(needle);
        if (at < 0)
            continue;
        const QString whole = enclosingString(blob, at, needle.size());
        out->text = whole.isEmpty() ? QString::fromLatin1(p.text).trimmed() : whole;
        out->outcome = QLatin1String(p.outcome);
        return true;
    }
    return false;
}

bool MediaReplyWatch::watch(QObject* sender, const char* signature)
{
    if (!sender)
        return false;
    const QMetaObject* mo = sender->metaObject();
    const int si = mo->indexOfSignal(QMetaObject::normalizedSignature(signature).constData());
    if (si < 0)
        return false;
    const int ri = metaObject()->indexOfSlot("received(QByteArray)");
    return bool(QObject::connect(sender, mo->method(si), this, metaObject()->method(ri)));
}

void MediaReplyWatch::received(const QByteArray& blob)
{
    if (m_replied)
        return;
    MediaReply r;
    if (findMediaSaveReply(blob, &r)) {
        m_reply = r;
        m_replied = true;
    }
}
