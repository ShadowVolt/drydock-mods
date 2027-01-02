// SPDX-License-Identifier: MIT
// Pure Qt 5 in-game "Mods" tab injector for AuSettingsDialog (API 1.2, E4).
// Locates the settings dialog by Qt class name with zero hardcoded client struct offsets.
#pragma once

#include <QDir>
#include <QJsonObject>
#include <QObject>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QVector>

#include <functional>

class QEvent;
class QWidget;

namespace ui {

struct ModOptionSpec
{
    QString id;
    QString name;
    QString type;     // "choice" (default), "pack-ref", or "folder"
    QString packType; // for "pack-ref": "voice", "klaxon", "models", "displays"
    QString byDefault;
    QVector<QPair<QString, QString>> choices; // (value, label) for "choice"
};

struct PackEntry
{
    QString id;
    QString name;
    QString packType; // "voice", "klaxon", "models", "displays"
};

struct ModEntry
{
    QString id;
    QString name;
    QString version;
    QString signerStatus; // "signed", "unsigned", or "broken"
    QString signerLabel;  // e.g. "drydock-official", "crazykristi drydock mods"
    bool isCodeMod = true;
    bool enabled = true;
    QStringList displayKinds;
    QVector<ModOptionSpec> options;
};

class InGameSettings : public QObject
{
public:
    explicit InGameSettings(QObject* parent = nullptr);
    ~InGameSettings() override;

    // Installs this event filter onto QCoreApplication::instance() and reads/writes <hookDir>/mods.json.
    void install(const QDir& hookDir,
                 std::function<QVector<ModEntry>()> listMods,
                 std::function<QVector<PackEntry>()> listPacks = {},
                 std::function<void()> onSettingsSaved = {},
                 std::function<void(const QString&)> log = {});

    void uninstall();

    // Idempotently injects the "Mods" tab into an AuSettingsDialog: a QTabBar with a QStackedLayout, or a QTabWidget.
    // Returns true if injected on this call, false if already injected or its tabs weren't found (the log says so, once).
    bool injectIntoDialog(QWidget* dialog);

    // Pure JSON merge helper: updates only keys present in `patch`, preserving all unknown keys.
    static QByteArray mergeSettingsJson(const QByteArray& existingJson, const QJsonObject& patch);

    // Reads / atomically writes <hookDir>/mods.json (temp file + rename via QSaveFile).
    QJsonObject loadSettingsFromDisk() const;
    bool saveSettingsToDisk(const QJsonObject& patch, QString* err = nullptr) const;

protected:
    bool eventFilter(QObject* obj, QEvent* event) override;

private:
    QDir m_hookDir;
    std::function<QVector<ModEntry>()> m_listMods;
    std::function<QVector<PackEntry>()> m_listPacks;
    std::function<void()> m_onSettingsSaved;
    std::function<void(const QString&)> m_log;
    bool m_saidNoTabs = false;
    bool m_installed = false;
};

} // namespace ui
