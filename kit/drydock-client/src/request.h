// SPDX-License-Identifier: MIT
// The trigger and report path: request files in a folder the app owns, result files back.
// Nothing listens on a socket or a pipe. The app writes <dir>/requests/<id>.json (via a .tmp and a
// rename), the hook claims it by renaming it to <id>.taken, and writes <dir>/results/<id>.json the same
// atomic way, plus <id>.png with the thumbnail it used.
#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

class QLockFile;

struct HookRequest
{
    // Library: refresh and return the library list (read only, anywhere).
    // MediaSave: the stock "Save Spacecraft Blueprint to Gear" window, then the stock save (in a studio).
    // LibraryExport: the stock "Open from library" window, then the opened design to a .SoH (in a studio).
    enum Op { Status, Finalize, Library, MediaSave, LibraryExport };
    enum Mode { InDesigner, Anywhere };

    QString id;
    Op op = Status;
    Mode mode = InDesigner;
    QString file;      // the .SoH to finalize, or the new .SoH a library export writes
    QString thumbnail; // optional image file; required from anywhere (no designer view to grab)
    bool outsideStudio = false;
    // library, media-save, library-export: send one Refresh Blueprints even if the session's automatic one
    // is spent (libraryrefresh.h). Exactly one.
    bool refresh = false;
    int timeoutMs = 60000; // how long to wait for the studio to show the loaded or opened design
};

bool isValidRequestId(const QString& id);

// A full path with a drive letter ("C:/ships/a.SoH" or "C:\ships\a.SoH"). Relative paths would be
// read against the client's working folder, which is its install folder; network paths aren't accepted
// either (a choice: the hook reads only local files).
bool isAbsoluteDrivePath(const QString& path);

// The hook's folder: `overrideDir` (DRYDOCK_LIBRARY_HOOK_DIR) if set, else <localAppData>/Drydock/library-hook.
// Empty if neither is set or the one used isn't a full path: the hook then does nothing at all, rather
// than write next to the client.
QString hookDirFrom(const QString& overrideDir, const QString& localAppData);

// One hooked client per folder: takes the lock (made on hookLockPath(dir)) for this process. False if another live process
// holds it (a second client, or a child process that inherited the plugin variables). A lock left by a
// process that has gone is taken over.
bool claimHookDir(QLockFile* lock);
QString hookLockPath(const QString& dir);

bool parseRequest(const QString& id, const QByteArray& json, HookRequest* out, QString* error);

// Writes `obj` to `path` through `path`.tmp and a rename, so a reader never sees half a file.
bool writeJsonAtomically(const QString& path, const QJsonObject& obj, QString* error);

// Requests left waiting while the client was closed. A request file last written before the plugin loaded
// was meant for an earlier session, so it is never run: the app that sent it has stopped waiting, and
// running it now would pop a window (or send to the server) at the next login without anyone asking.
bool requestIsStale(const QDateTime& fileWritten, const QDateTime& pluginLoaded);

// Renames every stale <id>.json in `requestsDir` to <id>.expired and returns the ids that are valid request
// ids (a stale file with a bad name is set aside the same way, with nothing to report). Files still being
// written (.json.tmp) and newer requests are left alone. Reads and renames only in that folder.
QStringList expireStaleRequests(const QString& requestsDir, const QDateTime& pluginLoaded);

// The result written for an expired request, so the app can tell it was never run.
QJsonObject expiredResult(const QString& id);
