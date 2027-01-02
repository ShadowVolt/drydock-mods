// SPDX-License-Identifier: MIT
#include "signature.h"

#include "manifest.h"
#include "os/os.h"

#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>

#include <cstring>

namespace mods {

const TrustedKey kTrustedKeys[] = {
    {"drydock-official", "b603f50ebdfcd2171be3e8fa78d58039d4389d2a85380bb85a972ad1c44d898d4755bc46ac008a4c1b9f8efb4314a7b8d1ee3b5a96df4053bbfea93513ef23bb"},
    {"crazykristi drydock mods", "d7c5b462e7941138309df63d65c4bd538e5cb11f1fd3da3f5462296b3d01043414be895415a2b35b96cb40a2363b7d0ef4fbff15386ae2673a2a738a1938f08b"},
};
const int kTrustedKeyCount = 2;
const char* const kModsKeyHex = kTrustedKeys[0].hex128;

namespace {

constexpr int kHalf = 32; // bytes of x, y, r and s

// ECDSA on P-256 via the platform OS boundary. `signature` is raw r and s.
bool isSignedBy(const QByteArray& publicKey, const QByteArray& bytes, const QByteArray& signature)
{
    return os::verifyP256(publicKey, bytes, signature);
}

QByteArray sha256Of(const QString& path)
{
    QFile f(path);
    QCryptographicHash sum(QCryptographicHash::Sha256);
    return f.open(QIODevice::ReadOnly) && sum.addData(&f) ? sum.result().toHex() : QByteArray();
}

QString labelForKey(const QByteArray& publicKey)
{
    for (int i = 0; i < kTrustedKeyCount; ++i) {
        if (QByteArray::fromHex(kTrustedKeys[i].hex128) == publicKey)
            return QString::fromLatin1(kTrustedKeys[i].label);
    }
    return QString();
}

bool readSigAndManifest(const QDir& mod, QByteArray* outSig, QByteArray* outBytes, QString* why)
{
    const auto fail = [why](const QString& what) {
        if (why)
            *why = what;
        return false;
    };
    QFile sig(mod.filePath(QStringLiteral("mod.sig")));
    if (!sig.open(QIODevice::ReadOnly))
        return fail(QStringLiteral("mod.sig can't be read"));
    QByteArray line = sig.read(256);
    if (line.endsWith('\n'))
        line.chop(1);
    if (line.endsWith('\r'))
        line.chop(1);
    const QByteArray signature = QByteArray::fromBase64(line);
    if (signature.size() != 2 * kHalf || signature.toBase64() != line)
        return fail(QStringLiteral("mod.sig isn't a signature"));

    QFile manifest(mod.filePath(QStringLiteral("mod.json")));
    if (!manifest.open(QIODevice::ReadOnly))
        return fail(QStringLiteral("mod.json can't be read"));
    const QByteArray bytes = manifest.read(kMostManifestBytes + 1);
    if (bytes.size() > kMostManifestBytes)
        return fail(QStringLiteral("mod.json is over 256 KB"));

    *outSig = signature;
    *outBytes = bytes;
    return true;
}

bool checkModFiles(const QDir& mod, const QByteArray& manifestBytes, QString* why)
{
    const auto fail = [why](const QString& what) {
        if (why)
            *why = what;
        return false;
    };
    const QJsonValue listed = QJsonDocument::fromJson(manifestBytes).object().value(QStringLiteral("files"));
    if (!listed.isObject())
        return fail(QStringLiteral("mod.json has no files"));
    const QJsonObject files = listed.toObject();
    QSet<QString> there;
    const QFileInfoList all = mod.entryInfoList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
    for (const QFileInfo& f : all) {
        const QString name = f.fileName();
        if (name == QLatin1String("mod.json") || name == QLatin1String("mod.sig"))
            continue;
        if (!f.isFile() || f.isSymLink() || !files.contains(name))
            return fail(QStringLiteral("%1 isn't in mod.json").arg(name));
        there.insert(name);
    }
    for (auto f = files.begin(); f != files.end(); ++f) {
        if (!there.contains(f.key()))
            return fail(QStringLiteral("%1 is missing").arg(f.key()));
        const QByteArray sum = sha256Of(mod.filePath(f.key()));
        if (sum.isEmpty() || QString::fromLatin1(sum) != f.value().toString())
            return fail(QStringLiteral("%1 was changed").arg(f.key()));
    }
    return true;
}

} // namespace

Signed checkMod(const QDir& mod, const QByteArray& publicKey, QString* why, QString* signerLabel)
{
    if (why)
        why->clear();
    if (signerLabel)
        signerLabel->clear();
    const QFileInfo place(mod.filePath(QStringLiteral("mod.sig")));
    if (!place.exists() && !place.isSymLink())
        return Signed::No;
    if (publicKey.size() != 2 * kHalf)
        return Signed::No; // there is no key to check it with

    QByteArray signature, bytes;
    if (!readSigAndManifest(mod, &signature, &bytes, why))
        return Signed::Broken;
    if (!isSignedBy(publicKey, bytes, signature)) {
        if (why)
            *why = QStringLiteral("the signature isn't right for this mod.json");
        return Signed::Broken;
    }
    if (!checkModFiles(mod, bytes, why))
        return Signed::Broken;
    if (signerLabel)
        *signerLabel = labelForKey(publicKey);
    return Signed::Yes;
}

Signed checkModTrusted(const QDir& mod, QString* why, QString* signerLabel)
{
    if (why)
        why->clear();
    if (signerLabel)
        signerLabel->clear();
    const QFileInfo place(mod.filePath(QStringLiteral("mod.sig")));
    if (!place.exists() && !place.isSymLink())
        return Signed::No;

    QByteArray signature, bytes;
    if (!readSigAndManifest(mod, &signature, &bytes, why))
        return Signed::Broken;

    QString matchedLabel;
    bool matched = false;
    for (int i = 0; i < kTrustedKeyCount; ++i) {
        const QByteArray pubKey = QByteArray::fromHex(kTrustedKeys[i].hex128);
        if (pubKey.size() == 2 * kHalf && isSignedBy(pubKey, bytes, signature)) {
            matchedLabel = QString::fromLatin1(kTrustedKeys[i].label);
            matched = true;
            break;
        }
    }
    if (!matched) {
        if (why)
            *why = QStringLiteral("the signature isn't right for this mod.json");
        return Signed::Broken;
    }
    if (!checkModFiles(mod, bytes, why))
        return Signed::Broken;
    if (signerLabel)
        *signerLabel = matchedLabel;
    return Signed::Yes;
}

} // namespace mods
