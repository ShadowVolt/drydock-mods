// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE):
// the fields a library list entry offers (AuScDesignListEntry, client/core/auclientglobal.h:93-134 under
// the game source's src/lib) and the states a design can be in (AuDesign::STATE, data/designs/audesign.h:204-210).
//
// Reading the client's library list once it has been refreshed (libraryrefresh.h). The list is read
// under the client's own mutex, the way DesignerGearSaveSc reads it (designer/core/audesignerview.cpp:14583-14594).
// A template over the binding, so the tests can drive it with a fake game.
#pragma once

#include "gamebinding.h"

#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QMutexLocker>

#include <functional>

namespace librarylist {

// AuDesign::STATE values.
constexpr int kStateEdit = 0;
constexpr int kStateFinal = 1;
constexpr int kStateFinalAssembly = 3;

// What DesignerGearSaveSc accepts before writing to media: Final or FinalAssembly
// (audesignerview.cpp:14585-14586; the shipped client tests `(state & 0xfd) == 1`).
inline bool canGoOnMedia(int state)
{
    return state == kStateFinal || state == kStateFinalAssembly;
}

// One entry as plain data, copied out while the list is locked.
struct Item
{
    quint32 id = 0;
    QString name;
    int state = 0;
    QString stateName;
    QString architect;
    QString report; // the game's HTML report, as the library windows show it
    QImage thumbnail;
};

// Copies the whole list (ordered by design id) under `mutex`. Every value is copied before the lock is
// released; nothing in the list is changed.
template <class Binding>
QList<Item> readAll(const Binding& game, QMutex* mutex, const ScDesignList& list)
{
    QMutexLocker lock(mutex);
    QMap<quint32, Item> byId;
    for (auto it = list.constBegin(); it != list.constEnd(); ++it) {
        Item i;
        i.id = it.key();
        i.name = game.entryName(it.value());
        i.state = it.value().state;
        i.stateName = game.entryStateName(it.value());
        i.architect = game.entryArchitectName(it.value());
        i.report = game.entryReportText(it.value());
        i.thumbnail = it.value().thumb.copy(); // a deep copy, so nothing outside the lock shares the game's pixels
        byId.insert(i.id, i);
    }
    return byId.values();
}

// A digest of everything the result reports about the list, to tell whether two reads agree.
inline QByteArray fingerprint(const QList<Item>& items)
{
    QCryptographicHash h(QCryptographicHash::Sha256);
    const auto addInt = [&](qint64 v) { h.addData(reinterpret_cast<const char*>(&v), sizeof v); };
    const auto addText = [&](const QString& t) {
        addInt(t.size());
        h.addData(reinterpret_cast<const char*>(t.constData()), t.size() * int(sizeof(QChar)));
    };
    addInt(items.size());
    for (const Item& i : items) {
        addInt(i.id);
        addInt(i.state);
        addText(i.name);
        addText(i.stateName);
        addText(i.architect);
        addText(i.report);
        addInt(i.thumbnail.width());
        addInt(i.thumbnail.height());
        addInt(i.thumbnail.format());
        if (!i.thumbnail.isNull())
            h.addData(reinterpret_cast<const char*>(i.thumbnail.constBits()), int(i.thumbnail.sizeInBytes()));
    }
    return h.result();
}

// The result file's words for one entry. `thumbnailFile` is the PNG written for it, or empty.
inline QJsonObject toJson(const Item& i, const QString& thumbnailFile)
{
    QJsonObject o;
    o[QStringLiteral("id")] = double(i.id);
    o[QStringLiteral("name")] = i.name;
    o[QStringLiteral("state")] = i.state;
    o[QStringLiteral("stateName")] = i.stateName;
    o[QStringLiteral("architect")] = i.architect;
    o[QStringLiteral("canGoOnMedia")] = canGoOnMedia(i.state);
    o[QStringLiteral("report")] = i.report;
    if (!thumbnailFile.isEmpty())
        o[QStringLiteral("thumbnail")] = thumbnailFile;
    return o;
}

} // namespace librarylist
