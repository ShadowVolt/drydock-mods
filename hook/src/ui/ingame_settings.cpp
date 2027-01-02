// SPDX-License-Identifier: MIT
#include "ingame_settings.h"

#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QPushButton>
#include <QSaveFile>
#include <QScrollArea>
#include <QSet>
#include <QStackedLayout>
#include <QTabBar>
#include <QTabWidget>
#include <QVBoxLayout>
#include <QWidget>

#include <memory>

namespace ui {

namespace {

const char* const kModsTabObjectName = "drydockModsTab";
const char* const kModsTabAddedProp = "drydockModsTabAdded";

QString signerBadgeText(const ModEntry& entry)
{
    if (entry.signerStatus == QLatin1String("signed")) {
        return entry.signerLabel.isEmpty()
                   ? QStringLiteral("Signed")
                   : QStringLiteral("Signed: %1").arg(entry.signerLabel);
    }
    if (entry.signerStatus == QLatin1String("broken"))
        return QStringLiteral("Broken");
    return QStringLiteral("Unsigned");
}

QByteArray readFileBytes(const QString& path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

} // namespace

InGameSettings::InGameSettings(QObject* parent) : QObject(parent)
{
}

InGameSettings::~InGameSettings()
{
    uninstall();
}

void InGameSettings::install(const QDir& hookDir,
                             std::function<QVector<ModEntry>()> listMods,
                             std::function<QVector<PackEntry>()> listPacks,
                             std::function<void()> onSettingsSaved,
                             std::function<void(const QString&)> log)
{
    m_hookDir = hookDir;
    m_listMods = std::move(listMods);
    m_listPacks = std::move(listPacks);
    m_onSettingsSaved = std::move(onSettingsSaved);
    m_log = std::move(log);

    if (!m_installed && QCoreApplication::instance()) {
        QCoreApplication::instance()->installEventFilter(this);
        m_installed = true;
    }
}

void InGameSettings::uninstall()
{
    if (m_installed && QCoreApplication::instance()) {
        QCoreApplication::instance()->removeEventFilter(this);
    }
    m_installed = false;
}

bool InGameSettings::eventFilter(QObject* obj, QEvent* event)
{
    if (obj && event && (event->type() == QEvent::Show || event->type() == QEvent::Polish)) {
        if (obj->isWidgetType() && obj->inherits("AuSettingsDialog"))
            injectIntoDialog(static_cast<QWidget*>(obj));
    }
    return QObject::eventFilter(obj, event);
}

QByteArray InGameSettings::mergeSettingsJson(const QByteArray& existingJson, const QJsonObject& patch)
{
    QJsonObject merged;
    if (!existingJson.trimmed().isEmpty()) {
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(existingJson, &err);
        if (err.error == QJsonParseError::NoError && doc.isObject())
            merged = doc.object();
    }
    for (auto it = patch.begin(); it != patch.end(); ++it)
        merged.insert(it.key(), it.value());
    return QJsonDocument(merged).toJson(QJsonDocument::Indented);
}

QJsonObject InGameSettings::loadSettingsFromDisk() const
{
    const QByteArray bytes = readFileBytes(m_hookDir.filePath(QStringLiteral("mods.json")));
    if (bytes.trimmed().isEmpty())
        return {};
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(bytes, &err);
    if (err.error == QJsonParseError::NoError && doc.isObject())
        return doc.object();
    return {};
}

bool InGameSettings::saveSettingsToDisk(const QJsonObject& patch, QString* err) const
{
    if (err)
        err->clear();
    if (!m_hookDir.mkpath(QStringLiteral("."))) {
        if (err)
            *err = QStringLiteral("Failed to create hook directory");
        return false;
    }
    const QString path = m_hookDir.filePath(QStringLiteral("mods.json"));
    const QByteArray existing = readFileBytes(path);
    const QByteArray output = mergeSettingsJson(existing, patch);

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (err)
            *err = file.errorString();
        return false;
    }
    if (file.write(output) != output.size() || !file.commit()) {
        if (err)
            *err = file.errorString();
        return false;
    }
    if (m_onSettingsSaved)
        m_onSettingsSaved();
    return true;
}

bool InGameSettings::injectIntoDialog(QWidget* dialog)
{
    if (!dialog)
        return false;
    if (dialog->property(kModsTabAddedProp).toBool())
        return false;
    if (dialog->findChild<QWidget*>(QLatin1String(kModsTabObjectName))) {
        dialog->setProperty(kModsTabAddedProp, true);
        return false;
    }

    // The client's dialog has a QTabBar beside a QStackedLayout, whose pages go by the tabs' numbers; a QTabWidget is taken too.
    auto* tabs = dialog->findChild<QTabWidget*>();
    QTabBar* bar = nullptr;
    QStackedLayout* pages = nullptr;
    if (!tabs) {
        bar = dialog->findChild<QTabBar*>(QString(), Qt::FindDirectChildrenOnly);
        const auto stacks = dialog->findChildren<QStackedLayout*>();
        for (QStackedLayout* stack : stacks)
            if (bar && stack->parentWidget() == dialog && stack->count() == bar->count())
                pages = stack;
        if (!pages) {
            if (m_log && !m_saidNoTabs)
                m_log(QStringLiteral("the client's Settings window isn't as expected: it has no Mods tab"));
            m_saidNoTabs = true;
            return false;
        }
    }

    const QVector<ModEntry> entries = m_listMods ? m_listMods() : QVector<ModEntry>{};
    const QVector<PackEntry> packs = m_listPacks ? m_listPacks() : QVector<PackEntry>{};
    const QJsonObject current = loadSettingsFromDisk();

    QSet<QString> offSet;
    for (const QJsonValue& v : current.value(QStringLiteral("off")).toArray()) {
        if (v.isString())
            offSet.insert(v.toString());
    }
    QSet<QString> onSet;
    for (const QJsonValue& v : current.value(QStringLiteral("on")).toArray()) {
        if (v.isString())
            onSet.insert(v.toString());
    }
    const QJsonObject currentOptions = current.value(QStringLiteral("options")).toObject();
    const QJsonObject currentOwners = current.value(QStringLiteral("display_owners")).toObject();
    const bool currentHideUnnamed = current.value(QStringLiteral("hide_unnamed_systems")).toBool(false);

    struct UiState
    {
        QHash<QString, QCheckBox*> enabledBoxes;
        QHash<QString, bool> initialChecked;
        QHash<QString, QHash<QString, QComboBox*>> comboOptions;
        QHash<QString, QHash<QString, QString>> folderOptions;
        QHash<QString, QComboBox*> ownerCombos;
        QCheckBox* hideUnnamedCheck = nullptr;
        QLabel* statusLabel = nullptr;
        QSet<QString> initialOff;
        QSet<QString> initialOn;
        QJsonObject initialOptions;
        QJsonObject initialOwners;
    };
    auto state = std::make_shared<UiState>();
    state->initialOff = offSet;
    state->initialOn = onSet;
    state->initialOptions = currentOptions;
    state->initialOwners = currentOwners;

    auto* tabRoot = new QWidget(tabs ? static_cast<QWidget*>(tabs) : dialog);
    tabRoot->setObjectName(QLatin1String(kModsTabObjectName));
    tabRoot->setCursor(Qt::ArrowCursor); // else it keeps the resize arrows of the client's dialog
    auto* rootLayout = new QVBoxLayout(tabRoot);

    auto* scroll = new QScrollArea(tabRoot);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto* content = new QWidget(scroll);
    auto* contentLayout = new QVBoxLayout(content);

    // Host settings group
    auto* hostGroup = new QGroupBox(QStringLiteral("Host Settings"), content);
    auto* hostLayout = new QVBoxLayout(hostGroup);
    state->hideUnnamedCheck = new QCheckBox(QStringLiteral("Hide unnamed system names on star map"), hostGroup);
    state->hideUnnamedCheck->setChecked(currentHideUnnamed);
    hostLayout->addWidget(state->hideUnnamedCheck);
    contentLayout->addWidget(hostGroup);

    // Default #osd1- / #osd2- display owner dropdowns (shown only when 2+ mods declare the same kind)
    QHash<QString, QVector<ModEntry>> modsByKind;
    for (const ModEntry& entry : entries) {
        for (const QString& kind : entry.displayKinds)
            modsByKind[kind].append(entry);
    }
    QStringList sharedKinds;
    for (auto it = modsByKind.cbegin(); it != modsByKind.cend(); ++it) {
        if (it.value().size() >= 2)
            sharedKinds.append(it.key());
    }
    sharedKinds.sort();
    if (!sharedKinds.isEmpty()) {
        auto* ownersGroup = new QGroupBox(QStringLiteral("Default Display Owners (#osd1- / #osd2-)"), content);
        auto* ownersForm = new QFormLayout(ownersGroup);
        for (const QString& kind : sharedKinds) {
            auto* combo = new QComboBox(ownersGroup);
            combo->addItem(QStringLiteral("Auto (alphabetical)"), QString());
            const QString savedOwner = currentOwners.value(kind).toString();
            int selectedIdx = 0;
            for (const ModEntry& m : modsByKind.value(kind)) {
                const QString label = QStringLiteral("%1 (%2)").arg(m.name.isEmpty() ? m.id : m.name, m.id);
                combo->addItem(label, m.id);
                if (m.id == savedOwner)
                    selectedIdx = combo->count() - 1;
            }
            combo->setCurrentIndex(selectedIdx);
            ownersForm->addRow(kind, combo);
            state->ownerCombos.insert(kind, combo);
        }
        contentLayout->addWidget(ownersGroup);
    }

    // Installed mods list
    auto* modsGroup = new QGroupBox(QStringLiteral("Installed Mods"), content);
    auto* modsLayout = new QVBoxLayout(modsGroup);
    if (entries.isEmpty()) {
        modsLayout->addWidget(new QLabel(QStringLiteral("No mods installed."), modsGroup));
    }

    for (const ModEntry& entry : entries) {
        auto* card = new QGroupBox(modsGroup);
        const QString title = entry.version.isEmpty()
                                  ? QStringLiteral("%1 (%2)").arg(entry.name.isEmpty() ? entry.id : entry.name, entry.id)
                                  : QStringLiteral("%1 %2 (%3)").arg(entry.name.isEmpty() ? entry.id : entry.name, entry.version, entry.id);
        card->setTitle(title);
        auto* cardLayout = new QVBoxLayout(card);

        auto* headerRow = new QHBoxLayout();
        auto* enabledBox = new QCheckBox(QStringLiteral("Enabled"), card);
        const bool isEnabled = entry.enabled && !offSet.contains(entry.id);
        enabledBox->setChecked(isEnabled);
        headerRow->addWidget(enabledBox);
        state->enabledBoxes.insert(entry.id, enabledBox);
        state->initialChecked.insert(entry.id, isEnabled);

        if (entry.isCodeMod) {
            auto* restartNote = new QLabel(QStringLiteral("(Takes effect on restart)"), card);
            headerRow->addWidget(restartNote);
        }

        headerRow->addStretch(1);
        auto* badge = new QLabel(signerBadgeText(entry), card);
        badge->setFrameShape(QFrame::StyledPanel);
        badge->setMargin(3);
        headerRow->addWidget(badge);
        cardLayout->addLayout(headerRow);

        if (!entry.options.isEmpty()) {
            auto* optsForm = new QFormLayout();
            const QJsonObject savedModOpts = currentOptions.value(entry.id).toObject();

            for (const ModOptionSpec& opt : entry.options) {
                const QString optLabel = opt.name.isEmpty() ? opt.id : opt.name;
                const QString savedVal = savedModOpts.contains(opt.id)
                                             ? savedModOpts.value(opt.id).toString()
                                             : opt.byDefault;

                if (opt.type == QLatin1String("folder")) {
                    auto* row = new QWidget(card);
                    auto* rowLayout = new QHBoxLayout(row);
                    rowLayout->setContentsMargins(0, 0, 0, 0);

                    auto* pathLabel = new QLabel(savedVal.isEmpty() ? QStringLiteral("Not set") : savedVal, row);
                    pathLabel->setWordWrap(false);
                    auto* chooseBtn = new QPushButton(QStringLiteral("Choose..."), row);
                    auto* clearBtn = new QPushButton(QStringLiteral("Clear"), row);

                    state->folderOptions[entry.id].insert(opt.id, savedVal);

                    const QString modId = entry.id;
                    const QString optId = opt.id;
                    const QString optTitle = optLabel;
                    QObject::connect(chooseBtn, &QPushButton::clicked, tabRoot, [state, tabRoot, pathLabel, modId, optId, optTitle]() {
                        QFileDialog::Options opts = QFileDialog::ShowDirsOnly;
#ifdef Q_OS_LINUX
                        // Avoid native KDE portal hang/quirk when picking folders in-game.
                        opts |= QFileDialog::DontUseNativeDialog;
#endif
                        const QString startDir = state->folderOptions[modId].value(optId);
                        const QString chosen = QFileDialog::getExistingDirectory(tabRoot, optTitle, startDir, opts);
                        if (!chosen.isEmpty()) {
                            state->folderOptions[modId].insert(optId, chosen);
                            pathLabel->setText(chosen);
                        }
                    });
                    QObject::connect(clearBtn, &QPushButton::clicked, tabRoot, [state, pathLabel, modId, optId]() {
                        state->folderOptions[modId].insert(optId, QString());
                        pathLabel->setText(QStringLiteral("Not set"));
                    });

                    rowLayout->addWidget(pathLabel, 1);
                    rowLayout->addWidget(chooseBtn);
                    rowLayout->addWidget(clearBtn);
                    optsForm->addRow(optLabel, row);
                } else if (opt.type == QLatin1String("pack-ref")) {
                    auto* combo = new QComboBox(card);
                    combo->addItem(QStringLiteral("Default / Auto"), QString());
                    int selectedIdx = 0;
                    bool foundSaved = savedVal.isEmpty();
                    for (const PackEntry& p : packs) {
                        if (!opt.packType.isEmpty() && p.packType != opt.packType)
                            continue;
                        const QString label = QStringLiteral("%1 (%2)").arg(p.name.isEmpty() ? p.id : p.name, p.id);
                        combo->addItem(label, p.id);
                        if (p.id == savedVal) {
                            selectedIdx = combo->count() - 1;
                            foundSaved = true;
                        }
                    }
                    if (!foundSaved) {
                        combo->addItem(QStringLiteral("%1 (missing)").arg(savedVal), savedVal);
                        selectedIdx = combo->count() - 1;
                    }
                    combo->setCurrentIndex(selectedIdx);
                    state->comboOptions[entry.id].insert(opt.id, combo);
                    optsForm->addRow(optLabel, combo);
                } else {
                    auto* combo = new QComboBox(card);
                    int selectedIdx = 0;
                    for (int i = 0; i < opt.choices.size(); ++i) {
                        const auto& c = opt.choices.at(i);
                        combo->addItem(c.second.isEmpty() ? c.first : c.second, c.first);
                        if (c.first == savedVal)
                            selectedIdx = i;
                    }
                    combo->setCurrentIndex(selectedIdx);
                    state->comboOptions[entry.id].insert(opt.id, combo);
                    optsForm->addRow(optLabel, combo);
                }
            }
            cardLayout->addLayout(optsForm);
        }

        modsLayout->addWidget(card);
    }

    contentLayout->addWidget(modsGroup);
    contentLayout->addStretch(1);
    scroll->setWidget(content);
    rootLayout->addWidget(scroll, 1);

    auto* footer = new QHBoxLayout();
    state->statusLabel = new QLabel(tabRoot);
    auto* saveBtn = new QPushButton(QStringLiteral("Save Mod Settings"), tabRoot);
    footer->addWidget(state->statusLabel, 1);
    footer->addWidget(saveBtn);
    rootLayout->addLayout(footer);

    QObject::connect(saveBtn, &QPushButton::clicked, tabRoot, [this, state]() {
        // Preserve any entries in `off` and `on` for mods not currently listed.
        QSet<QString> newOff = state->initialOff;
        QSet<QString> newOn = state->initialOn;
        QHash<QString, bool> nextChecked;
        for (auto it = state->enabledBoxes.cbegin(); it != state->enabledBoxes.cend(); ++it) {
            const QString& id = it.key();
            const bool checked = it.value()->isChecked();
            const bool wasChecked = state->initialChecked.value(id, checked);
            nextChecked.insert(id, checked);
            if (checked) {
                newOff.remove(id);
                if (!wasChecked || state->initialOn.contains(id))
                    newOn.insert(id);
            } else {
                newOn.remove(id);
                if (wasChecked || state->initialOff.contains(id))
                    newOff.insert(id);
            }
        }
        QStringList offList = newOff.values();
        offList.sort();
        QJsonArray offArr;
        for (const QString& id : offList)
            offArr.append(id);
        QStringList onList = newOn.values();
        onList.sort();
        QJsonArray onArr;
        for (const QString& id : onList)
            onArr.append(id);

        // Preserve existing options for mods/options not shown.
        QJsonObject newOpts = state->initialOptions;
        for (auto mit = state->comboOptions.cbegin(); mit != state->comboOptions.cend(); ++mit) {
            QJsonObject modObj = newOpts.value(mit.key()).toObject();
            for (auto oit = mit.value().cbegin(); oit != mit.value().cend(); ++oit)
                modObj.insert(oit.key(), oit.value()->currentData().toString());
            newOpts.insert(mit.key(), modObj);
        }
        for (auto mit = state->folderOptions.cbegin(); mit != state->folderOptions.cend(); ++mit) {
            QJsonObject modObj = newOpts.value(mit.key()).toObject();
            for (auto oit = mit.value().cbegin(); oit != mit.value().cend(); ++oit)
                modObj.insert(oit.key(), oit.value());
            newOpts.insert(mit.key(), modObj);
        }

        // Preserve existing display_owners entries for kinds not shown.
        QJsonObject newOwners = state->initialOwners;
        for (auto it = state->ownerCombos.cbegin(); it != state->ownerCombos.cend(); ++it) {
            const QString owner = it.value()->currentData().toString();
            if (owner.isEmpty())
                newOwners.remove(it.key());
            else
                newOwners.insert(it.key(), owner);
        }

        QJsonObject patch;
        patch.insert(QStringLiteral("off"), offArr);
        patch.insert(QStringLiteral("on"), onArr);
        patch.insert(QStringLiteral("options"), newOpts);
        patch.insert(QStringLiteral("display_owners"), newOwners);
        patch.insert(QStringLiteral("hide_unnamed_systems"), state->hideUnnamedCheck->isChecked());

        QString err;
        if (saveSettingsToDisk(patch, &err)) {
            state->statusLabel->setText(QStringLiteral("Saved."));
            state->initialOff = newOff;
            state->initialOn = newOn;
            state->initialChecked = nextChecked;
            state->initialOptions = newOpts;
            state->initialOwners = newOwners;
        } else {
            state->statusLabel->setText(QStringLiteral("Save failed: %1").arg(err));
        }
    });

    if (tabs) {
        tabs->addTab(tabRoot, QStringLiteral("Mods"));
    } else {
        pages->addWidget(tabRoot);
        bar->addTab(QStringLiteral("Mods"));
    }
    dialog->setProperty(kModsTabAddedProp, true);
    return true;
}

} // namespace ui
