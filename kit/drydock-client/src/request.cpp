// SPDX-License-Identifier: MIT
#include "request.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLockFile>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>

bool isValidRequestId(const QString& id)
{
    static const QRegularExpression re(QStringLiteral("^[A-Za-z0-9_-]{1,64}$"));
    return re.match(id).hasMatch();
}

bool isAbsoluteDrivePath(const QString& path)
{
    static const QRegularExpression re(QStringLiteral("^[A-Za-z]:/"));
    return re.match(QDir::fromNativeSeparators(path)).hasMatch();
}

QString hookDirFrom(const QString& overrideDir, const QString& localAppData)
{
    QString d = overrideDir;
    if (d.isEmpty()) {
        if (localAppData.isEmpty())
            return QString();
        d = QDir(localAppData).filePath(QStringLiteral("Drydock/library-hook"));
    }
    if (!isAbsoluteDrivePath(d))
        return QString();
    return QDir::cleanPath(QDir::fromNativeSeparators(d));
}

QString hookLockPath(const QString& dir)
{
    return QDir(dir).filePath(QStringLiteral("hook.lock"));
}

bool claimHookDir(QLockFile* lock)
{
    // No age limit: a live holder keeps the folder however long it runs. A dead holder's lock is stale
    // by its process id and is taken over.
    lock->setStaleLockTime(0);
    return lock->tryLock(0);
}

bool parseRequest(const QString& id, const QByteArray& json, HookRequest* out, QString* error)
{
    auto fail = [&](const QString& why) {
        if (error)
            *error = why;
        return false;
    };
    if (!isValidRequestId(id))
        return fail(QStringLiteral("Bad request id."));

    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject())
        return fail(QStringLiteral("The request isn't a JSON object."));
    const QJsonObject o = doc.object();

    HookRequest r;
    r.id = id;
    const QString op = o.value(QStringLiteral("op")).toString();
    // "refresh" (library requests only): ask the server for the list once, even if this session's
    // automatic request is spent. Never more than one.
    if (o.contains(QStringLiteral("refresh"))) {
        if (op != QLatin1String("library") && op != QLatin1String("media-save") && op != QLatin1String("library-export"))
            return fail(QStringLiteral("\"refresh\" goes only with library, media-save or library-export."));
        if (!o.value(QStringLiteral("refresh")).isBool())
            return fail(QStringLiteral("\"refresh\" must be true or false."));
        r.refresh = o.value(QStringLiteral("refresh")).toBool();
    }
    if (op == QLatin1String("status")) {
        r.op = HookRequest::Status;
        *out = r;
        return true;
    }
    // "outsideStudio" (media-save only): skip the hook's own studio check and send the stock request anyway.
    if (o.contains(QStringLiteral("outsideStudio"))) {
        if (op != QLatin1String("media-save"))
            return fail(QStringLiteral("\"outsideStudio\" goes only with media-save."));
        if (!o.value(QStringLiteral("outsideStudio")).isBool())
            return fail(QStringLiteral("\"outsideStudio\" must be true or false."));
        r.outsideStudio = o.value(QStringLiteral("outsideStudio")).toBool();
    }
    if (op == QLatin1String("library") || op == QLatin1String("media-save")) {
        r.op = op == QLatin1String("library") ? HookRequest::Library : HookRequest::MediaSave;
        *out = r;
        return true;
    }
    if (op == QLatin1String("library-export")) {
        r.op = HookRequest::LibraryExport;
        r.file = o.value(QStringLiteral("file")).toString();
        if (r.file.isEmpty() || !r.file.endsWith(QLatin1String(".SoH"), Qt::CaseInsensitive))
            return fail(QStringLiteral("\"file\" must name the .SoH file to write."));
        if (!isAbsoluteDrivePath(r.file))
            return fail(QStringLiteral("\"file\" must be a full path with a drive letter."));
        if (o.contains(QStringLiteral("timeoutMs"))) {
            const double t = o.value(QStringLiteral("timeoutMs")).toDouble(-1);
            if (t < 1000 || t > 600000)
                return fail(QStringLiteral("\"timeoutMs\" must be between 1000 and 600000."));
            r.timeoutMs = int(t);
        }
        *out = r;
        return true;
    }
    if (op != QLatin1String("finalize"))
        return fail(QStringLiteral("Unknown op \"%1\". Use \"status\", \"finalize\", \"library\", \"media-save\" "
                                   "or \"library-export\".").arg(op));
    r.op = HookRequest::Finalize;

    const QString mode = o.value(QStringLiteral("mode")).toString();
    if (mode == QLatin1String("designer"))
        r.mode = HookRequest::InDesigner;
    else if (mode == QLatin1String("anywhere"))
        r.mode = HookRequest::Anywhere;
    else
        return fail(QStringLiteral("Unknown mode \"%1\". Use \"designer\" or \"anywhere\".").arg(mode));

    r.file = o.value(QStringLiteral("file")).toString();
    if (r.file.isEmpty() || !r.file.endsWith(QLatin1String(".SoH"), Qt::CaseInsensitive))
        return fail(QStringLiteral("\"file\" must be a .SoH file."));
    if (!isAbsoluteDrivePath(r.file))
        return fail(QStringLiteral("\"file\" must be a full path with a drive letter."));

    r.thumbnail = o.value(QStringLiteral("thumbnail")).toString();
    if (!r.thumbnail.isEmpty() && !isAbsoluteDrivePath(r.thumbnail))
        return fail(QStringLiteral("\"thumbnail\" must be a full path with a drive letter."));
    if (r.mode == HookRequest::Anywhere && r.thumbnail.isEmpty())
        return fail(QStringLiteral("From anywhere there is no designer view to take a picture from, so pass \"thumbnail\" (an image file)."));

    if (o.contains(QStringLiteral("timeoutMs"))) {
        const double t = o.value(QStringLiteral("timeoutMs")).toDouble(-1);
        if (t < 1000 || t > 600000)
            return fail(QStringLiteral("\"timeoutMs\" must be between 1000 and 600000."));
        r.timeoutMs = int(t);
    }
    *out = r;
    return true;
}

bool writeJsonAtomically(const QString& path, const QJsonObject& obj, QString* error)
{
    const QString tmp = path + QStringLiteral(".tmp");
    QFile f(tmp);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (error)
            *error = f.errorString();
        return false;
    }
    f.write(QJsonDocument(obj).toJson(QJsonDocument::Indented));
    f.close();
    QFile::remove(path);
    if (!QFile::rename(tmp, path)) {
        if (error)
            *error = QStringLiteral("Couldn't rename %1.").arg(tmp);
        QFile::remove(tmp);
        return false;
    }
    return true;
}

bool requestIsStale(const QDateTime& fileWritten, const QDateTime& pluginLoaded)
{
    return fileWritten.isValid() && fileWritten < pluginLoaded;
}

QStringList expireStaleRequests(const QString& requestsDir, const QDateTime& pluginLoaded)
{
    QStringList ids;
    const QDir dir(requestsDir);
    if (!dir.exists())
        return ids;
    const QFileInfoList files = dir.entryInfoList({QStringLiteral("*.json")}, QDir::Files);
    for (const QFileInfo& fi : files) {
        if (!requestIsStale(fi.lastModified(), pluginLoaded))
            continue;
        const QString id = fi.completeBaseName();
        const QString expired = dir.filePath(id + QStringLiteral(".expired"));
        QFile::remove(expired);
        if (!QFile::rename(fi.filePath(), expired))
            continue; // someone else has it; it is looked at again on the next poll
        if (isValidRequestId(id))
            ids << id;
    }
    return ids;
}

QJsonObject expiredResult(const QString& id)
{
    return QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("ok"), false},
        {QStringLiteral("expired"), true},
        {QStringLiteral("error"),
         QStringLiteral("This request was written before the client started, so it was left from an earlier "
                        "session. Nothing was done. Send it again if you still want it.")}};
}
