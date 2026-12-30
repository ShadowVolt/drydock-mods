// SPDX-License-Identifier: MIT
#include "files.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>

#include <algorithm>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace FolderSandbox {

namespace {

void setError(QString* err, const QString& msg)
{
    if (err)
        *err = msg;
}

bool isReservedDeviceName(const QString& segment)
{
    const int dot = segment.indexOf(QLatin1Char('.'));
    const QString stem = (dot >= 0 ? segment.left(dot) : segment).toUpper();
    if (stem == QLatin1String("CON") || stem == QLatin1String("PRN") ||
        stem == QLatin1String("AUX") || stem == QLatin1String("NUL")) {
        return true;
    }
    if (stem.size() == 4) {
        const QString prefix = stem.left(3);
        const QChar digit = stem.at(3);
        if ((prefix == QLatin1String("COM") || prefix == QLatin1String("LPT")) &&
            digit >= QLatin1Char('1') && digit <= QLatin1Char('9')) {
            return true;
        }
    }
    return false;
}

bool isAllowedExtension(const QString& lowerName, QString* outExt = nullptr)
{
    static const char* const kExts[] = {
        ".ogg", ".wav", ".mp3", ".flac",
        ".png", ".jpg", ".jpeg", ".webp",
    };
    for (const char* ext : kExts) {
        const QString s = QString::fromLatin1(ext);
        if (lowerName.endsWith(s)) {
            if (outExt)
                *outExt = s;
            return true;
        }
    }
    return false;
}

bool verifyMagicBytes(const QString& lowerExt, const QByteArray& head)
{
    const auto* p = reinterpret_cast<const uint8_t*>(head.constData());
    const int n = head.size();
    if (lowerExt == QLatin1String(".ogg"))
        return n >= 4 && std::memcmp(p, "OggS", 4) == 0;
    if (lowerExt == QLatin1String(".wav"))
        return n >= 12 && std::memcmp(p, "RIFF", 4) == 0 && std::memcmp(p + 8, "WAVE", 4) == 0;
    if (lowerExt == QLatin1String(".mp3")) {
        if (n >= 3 && std::memcmp(p, "ID3", 3) == 0)
            return true;
        return n >= 2 && p[0] == 0xFFu && (p[1] & 0xE0u) == 0xE0u;
    }
    if (lowerExt == QLatin1String(".flac"))
        return n >= 4 && std::memcmp(p, "fLaC", 4) == 0;
    if (lowerExt == QLatin1String(".png")) {
        static const uint8_t kPng[8] = {0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au};
        return n >= 8 && std::memcmp(p, kPng, 8) == 0;
    }
    if (lowerExt == QLatin1String(".jpg") || lowerExt == QLatin1String(".jpeg"))
        return n >= 3 && p[0] == 0xFFu && p[1] == 0xD8u && p[2] == 0xFFu;
    if (lowerExt == QLatin1String(".webp"))
        return n >= 12 && std::memcmp(p, "RIFF", 4) == 0 && std::memcmp(p + 8, "WEBP", 4) == 0;
    return false;
}

bool isSymlinkOrReparse(const QFileInfo& info, const QString& fullPath)
{
    if (info.isSymLink())
        return true;
#ifdef _WIN32
    const DWORD attrs = GetFileAttributesW(reinterpret_cast<const wchar_t*>(fullPath.utf16()));
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
        return true;
#else
    Q_UNUSED(fullPath);
#endif
    return false;
}

bool isInsideCanonicalRoot(const QString& canonRoot, const QString& canonCandidate)
{
    if (canonRoot.isEmpty() || canonCandidate.isEmpty())
        return false;
    const QString prefix = canonRoot.endsWith(QLatin1Char('/')) ? canonRoot : (canonRoot + QLatin1Char('/'));
#ifdef _WIN32
    return canonCandidate.startsWith(prefix, Qt::CaseInsensitive);
#else
    return canonCandidate.startsWith(prefix, Qt::CaseSensitive);
#endif
}

bool isValidSegment(const QString& seg, QString* err)
{
    if (seg.isEmpty()) {
        setError(err, QStringLiteral("empty path segment"));
        return false;
    }
    if (seg == QLatin1String(".") || seg == QLatin1String("..")) {
        setError(err, QStringLiteral("path traversal segment rejected"));
        return false;
    }
    if (seg.startsWith(QLatin1Char('.'))) {
        setError(err, QStringLiteral("hidden segment rejected"));
        return false;
    }
    if (seg.endsWith(QLatin1Char('.')) || seg.endsWith(QLatin1Char(' '))) {
        setError(err, QStringLiteral("trailing dot or space in segment rejected"));
        return false;
    }
    for (const QChar c : seg) {
        const ushort u = c.unicode();
        if (u < 0x20u || c == QLatin1Char('\\') || c == QLatin1Char('/') || c == QLatin1Char(':')) {
            setError(err, QStringLiteral("invalid character in path segment"));
            return false;
        }
    }
    if (isReservedDeviceName(seg)) {
        setError(err, QStringLiteral("reserved device name rejected"));
        return false;
    }
    return true;
}

bool resolveCanonicalRoot(const QString& rootDir, QString* outCanonRoot, QString* err)
{
    if (rootDir.isEmpty() || rootDir.contains(QLatin1Char('\0'))) {
        setError(err, QStringLiteral("invalid root directory"));
        return false;
    }
    const QFileInfo rootInfo(rootDir);
    if (!rootInfo.exists() || !rootInfo.isDir()) {
        setError(err, QStringLiteral("root directory does not exist"));
        return false;
    }
    const QString canon = rootInfo.canonicalFilePath();
    if (canon.isEmpty()) {
        setError(err, QStringLiteral("failed to canonicalize root directory"));
        return false;
    }
    *outCanonRoot = canon;
    return true;
}

bool validateRelPath(const QString& relName, QStringList* outSegments, QString* outExt, QString* err)
{
    if (relName.isEmpty()) {
        setError(err, QStringLiteral("empty relative path"));
        return false;
    }
    if (relName.contains(QLatin1Char('\0'))) {
        setError(err, QStringLiteral("NUL byte in path rejected"));
        return false;
    }
    if (relName.contains(QLatin1Char('\\'))) {
        setError(err, QStringLiteral("backslash in path rejected"));
        return false;
    }
    if (relName.startsWith(QLatin1Char('/')) || relName.endsWith(QLatin1Char('/'))) {
        setError(err, QStringLiteral("leading or trailing slash rejected"));
        return false;
    }
    if (relName.contains(QLatin1Char(':'))) {
        setError(err, QStringLiteral("drive letter or stream colon rejected"));
        return false;
    }
    const QStringList segs = relName.split(QLatin1Char('/'), Qt::KeepEmptyParts);
    if (segs.isEmpty() || segs.size() > kMaxDepth) {
        setError(err, QStringLiteral("path depth exceeds maximum of 3"));
        return false;
    }
    for (const QString& seg : segs) {
        if (!isValidSegment(seg, err))
            return false;
    }
    QString ext;
    if (!isAllowedExtension(segs.last().toLower(), &ext)) {
        setError(err, QStringLiteral("file extension is not allowlisted"));
        return false;
    }
    if (outSegments)
        *outSegments = segs;
    if (outExt)
        *outExt = ext;
    return true;
}

void walkDir(const QString& canonRoot, const QString& currentDir, const QString& relPrefix, int depth, QStringList* results)
{
    if (depth > kMaxDepth || uint32_t(results->size()) >= kMaxEntries)
        return;

    const QDir dir(currentDir);
    const QFileInfoList entries = dir.entryInfoList(
        QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks,
        QDir::Name);

    for (const QFileInfo& info : entries) {
        if (uint32_t(results->size()) >= kMaxEntries)
            break;

        const QString name = info.fileName();
        if (!isValidSegment(name, nullptr))
            continue;

        const QString fullPath = currentDir + QLatin1Char('/') + name;
        if (isSymlinkOrReparse(info, fullPath))
            continue;

        const QString canonEntry = info.canonicalFilePath();
        if (!isInsideCanonicalRoot(canonRoot, canonEntry))
            continue;

        const QString relPath = relPrefix.isEmpty() ? name : (relPrefix + QLatin1Char('/') + name);

        if (info.isDir()) {
            if (depth < kMaxDepth)
                walkDir(canonRoot, fullPath, relPath, depth + 1, results);
        } else if (info.isFile()) {
            if (!isAllowedExtension(name.toLower()))
                continue;
            const qint64 sz = info.size();
            if (sz < 0 || uint64_t(sz) > kMaxFileBytes)
                continue;
            results->append(relPath);
        }
    }
}

} // namespace

bool listFiles(const QString& rootDir, QStringList* outNames, QString* err)
{
    if (outNames)
        outNames->clear();
    QString canonRoot;
    if (!resolveCanonicalRoot(rootDir, &canonRoot, err))
        return false;

    QStringList results;
    walkDir(canonRoot, canonRoot, QString(), 1, &results);
    std::sort(results.begin(), results.end());
    while (uint32_t(results.size()) > kMaxEntries)
        results.removeLast();
    if (outNames)
        *outNames = std::move(results);
    return true;
}

bool readFile(const QString& rootDir, const QString& relName, uint32_t offset, QByteArray* out, uint32_t maxBytes, QString* err)
{
    if (!out) {
        setError(err, QStringLiteral("output buffer is null"));
        return false;
    }
    out->clear();

    QString canonRoot;
    if (!resolveCanonicalRoot(rootDir, &canonRoot, err))
        return false;

    QStringList segs;
    QString lowerExt;
    if (!validateRelPath(relName, &segs, &lowerExt, err))
        return false;

    QString current = canonRoot;
    for (int i = 0; i < segs.size(); ++i) {
        current += QLatin1Char('/') + segs.at(i);
        const QFileInfo fi(current);
        if (!fi.exists()) {
            setError(err, QStringLiteral("file does not exist"));
            return false;
        }
        if (isSymlinkOrReparse(fi, current)) {
            setError(err, QStringLiteral("symlinks and reparse points are rejected"));
            return false;
        }
        const QString canonCur = fi.canonicalFilePath();
        if (!isInsideCanonicalRoot(canonRoot, canonCur)) {
            setError(err, QStringLiteral("path escapes sandbox root"));
            return false;
        }
        if (i + 1 < segs.size()) {
            if (!fi.isDir()) {
                setError(err, QStringLiteral("intermediate path component is not a directory"));
                return false;
            }
        } else {
            if (!fi.isFile()) {
                setError(err, QStringLiteral("target is not a regular file"));
                return false;
            }
            const qint64 sz = fi.size();
            if (sz < 0 || uint64_t(sz) > kMaxFileBytes) {
                setError(err, QStringLiteral("file exceeds 64 MB limit"));
                return false;
            }
        }
    }

    QFile file(current);
    if (!file.open(QIODevice::ReadOnly)) {
        setError(err, QStringLiteral("failed to open file"));
        return false;
    }

    const qint64 fileSize = file.size();
    if (fileSize < 0 || uint64_t(fileSize) > kMaxFileBytes) {
        setError(err, QStringLiteral("file exceeds 64 MB limit"));
        return false;
    }

    const QByteArray head = file.read(16);
    if (!verifyMagicBytes(lowerExt, head)) {
        setError(err, QStringLiteral("file contents do not match declared extension"));
        return false;
    }

    const uint32_t cappedMax = std::min(maxBytes, kMaxReadBytes);
    if (cappedMax == 0 || uint64_t(offset) >= uint64_t(fileSize))
        return true;

    if (!file.seek(qint64(offset))) {
        setError(err, QStringLiteral("failed to seek to offset"));
        return false;
    }

    *out = file.read(qint64(cappedMax));
    return true;
}

} // namespace FolderSandbox
