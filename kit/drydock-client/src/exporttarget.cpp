// SPDX-License-Identifier: MIT
#include "exporttarget.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>

#ifdef _WIN32
#include <windows.h>
#elif defined(__linux__)
#include <cerrno>
#include <cstring>
#include <unistd.h>
#endif

namespace {

// A new, empty file in `dir` with a name no one else uses, made with NewOnly so nothing is replaced.
// Empty on failure, with the reason in *why.
QString makeNewFileIn(const QString& dir, const QString& stem, QString* why)
{
    static int counter = 0;
    for (int attempt = 0; attempt < 20; ++attempt) {
        const QString path = QDir(dir).filePath(QStringLiteral(".%1.drydock-%2-%3.part")
                                                    .arg(stem)
                                                    .arg(QCoreApplication::applicationPid())
                                                    .arg(++counter));
        QFile f(path);
        if (f.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
            f.close();
            return path;
        }
        if (QFileInfo::exists(path))
            continue; // taken; try the next name
        *why = f.errorString();
        return QString();
    }
    *why = QStringLiteral("no free temporary name");
    return QString();
}

} // namespace

QString newFileProblem(const QString& file)
{
    const QFileInfo target(file);
    const QString dir = target.absolutePath();
    const QFileInfo folder(dir);
    if (!folder.exists())
        return QStringLiteral("The folder %1 doesn't exist. Nothing was sent.").arg(QDir::toNativeSeparators(dir));
    if (!folder.isDir())
        return QStringLiteral("%1 isn't a folder. Nothing was sent.").arg(QDir::toNativeSeparators(dir));
    if (target.exists() || target.isSymLink())
        return QStringLiteral("%1 already exists. The hook never writes over a file; name a new one.")
            .arg(QDir::toNativeSeparators(file));
    QString why;
    const QString probe = makeNewFileIn(dir, QStringLiteral("write-check"), &why);
    if (probe.isEmpty())
        return QStringLiteral("The hook can't make a file in %1 (%2). Nothing was sent.")
            .arg(QDir::toNativeSeparators(dir), why);
    QFile::remove(probe);
    return QString();
}

bool writeNewFile(const QString& file, const std::function<bool(const QString&)>& write, QString* error)
{
    const QString problem = newFileProblem(file);
    if (!problem.isEmpty()) {
        *error = problem;
        return false;
    }
    const QFileInfo target(file);
    QString why;
    const QString temp = makeNewFileIn(target.absolutePath(), target.fileName(), &why);
    if (temp.isEmpty()) {
        *error = QStringLiteral("The hook can't make a temporary file beside %1 (%2).")
                     .arg(QDir::toNativeSeparators(file), why);
        return false;
    }
    bool wrote = false;
    try {
        wrote = write(temp);
    } catch (...) {
        QFile::remove(temp);
        throw;
    }
    if (!wrote) {
        QFile::remove(temp);
        *error = QStringLiteral("The game didn't write the file.");
        return false;
    }
#ifdef _WIN32
    // MoveFileExW without MOVEFILE_REPLACE_EXISTING fails if the target exists, in one step. QFile::rename
    // isn't used: when its rename fails it falls back to copying, which opens the target with Truncate.
    const std::wstring from = QDir::toNativeSeparators(temp).toStdWString();
    const std::wstring to = QDir::toNativeSeparators(target.absoluteFilePath()).toStdWString();
    if (!MoveFileExW(from.c_str(), to.c_str(), 0)) {
        const DWORD e = GetLastError();
        QFile::remove(temp);
        *error = (e == ERROR_ALREADY_EXISTS || e == ERROR_FILE_EXISTS)
                     ? QStringLiteral("%1 already exists: another file appeared there while the game wrote the "
                                      "design. It wasn't touched, and nothing was written.")
                           .arg(QDir::toNativeSeparators(file))
                     : QStringLiteral("The written design couldn't be moved to %1 (Windows error %2). Nothing "
                                      "was written.")
                           .arg(QDir::toNativeSeparators(file))
                           .arg(e);
        return false;
    }
#elif defined(__linux__)
    const QByteArray from = QFile::encodeName(temp);
    const QByteArray to = QFile::encodeName(target.absoluteFilePath());
    if (link(from.constData(), to.constData()) != 0) {
        const int e = errno;
        QFile::remove(temp);
        *error = (e == EEXIST)
                     ? QStringLiteral("%1 already exists: another file appeared there while the game wrote the "
                                      "design. It wasn't touched, and nothing was written.")
                           .arg(QDir::toNativeSeparators(file))
                     : QStringLiteral("The written design couldn't be moved to %1 (errno %2: %3). Nothing "
                                      "was written.")
                           .arg(QDir::toNativeSeparators(file))
                           .arg(e)
                           .arg(QString::fromLocal8Bit(std::strerror(e)));
        return false;
    }
    unlink(from.constData());
#else
    QFile::remove(temp);
    *error = QStringLiteral("Atomic non-overwriting file move isn't supported on this platform.");
    return false;
#endif
    return true;
}
