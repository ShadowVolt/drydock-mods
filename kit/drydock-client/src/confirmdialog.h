// SPDX-License-Identifier: MIT
// The "Save to library?" step: shows what is about to be saved and saves only on a deliberate click.
//
// Built so a slip can't save: Cancel is the default button, Enter and Esc both cancel, "Save to library"
// sits at the far side of the window from Cancel, takes no keyboard focus (so Tab, Enter and Space can't
// reach it) and is not a default button. Nothing in the window closes it on a timer. When the thumbnail
// isn't proven to belong to this design, a warning says so and "Save to library" stays disabled until
// "Save anyway" is ticked.
#pragma once

#include "pngstamp.h"

#include <QDialog>
#include <QImage>
#include <QString>
#include <QStringList>

class QCheckBox;
class QKeyEvent;
class QPushButton;
class QTextBrowser;

struct SaveQuestion
{
    QString designName;
    QString fileName;   // the .SoH's file name (no folder)
    QString characterName; // the avatar the save goes out as
    QImage thumbnail;   // at most 256x256, shown at its own size
    QStringList report; // the game's finalize report (HTML fragments)
    int runMode = 0;    // picks the line that says what saving does here
    ThumbnailOrigin origin = ThumbnailOrigin::NotMarked;
};

class SaveToLibraryDialog : public QDialog
{
public:
    SaveToLibraryDialog(QWidget* parent, const SaveQuestion& q);

    // The thumbnail needs "Save anyway" (another file's, or not marked).
    bool needsSaveAnyway() const { return m_saveAnyway != nullptr; }
    bool saveAnywayTicked() const;

    void accept() override; // only through an enabled "Save to library"

protected:
    void keyPressEvent(QKeyEvent* e) override;

private:
    QPushButton* m_save = nullptr;
    QPushButton* m_cancel = nullptr;
    QCheckBox* m_saveAnyway = nullptr;
};

enum class SaveAnswer {
    Save,         // "Save to library" was clicked
    Cancel,       // anything else the player did
    WindowClosed, // the game deleted the window's parent while the question was up: treat as Cancel
};

// Shows the window modally. `savedAnyway` (optional) says whether a Save went past the thumbnail warning.
SaveAnswer confirmLibrarySave(QWidget* parent, const SaveQuestion& q, bool* savedAnyway = nullptr);

// The report box: the game's HTML, with links that go nowhere and nothing loaded from disk or a share.
QTextBrowser* newReportView(const QStringList& report, QWidget* parent);

// --- Writing a library blueprint to storage media (round 3) ---

// What the server does with the chosen gear slot (AuAtomInterface::DesignerGearSaveSc,
// atom/core/auatominterface.cpp:7220-7290 under the game source's src/lib): a blank disk or a sheet of
// paper is used up and comes back as a design disk or drawing; any other storage media (a computer, a
// storage crystal, a thumb drive, or the bracelet, necklace and ring kinds, data/economy/auitem.cpp:1313-1322)
// stores a copy and uses nothing up, or refuses.
enum class MediaKind { Unknown, BlankDisk, Paper, StorageMedia };
// By the item's commodity id: CID_BlankDisk 112, CID_Paper 282 (global/world/dbcommodity.h:370, 479);
// -1 (no item read) is Unknown. Anything else the stock window lists is storage media
// (AuDesignerGearSave::ListMedia, designer/core/audesignergearsave.cpp:364-410).
MediaKind mediaKindFor(int commodityId);
// The window's line on what will happen to the media.
QString mediaEffectLine(MediaKind kind);

// What the stock "Save Spacecraft Blueprint to Gear" window was filled in with, read back from it.
struct MediaSaveQuestion
{
    quint32 designId = 0;
    QString designName;
    QString stateName;
    QString mediaName;     // the media picked in the stock window
    QString characterName;
    bool canCopy = true;   // copy, view, or manufacture only (the stock window's three choices)
    bool canView = true;
    bool useOnce = false;
    int minStance = 2;     // AuDef::POLITICAL_STANCE: 0 friend, 1 neutral, 2 enemy (all access), 3 empire
    QImage thumbnail;      // the library's thumbnail, may be null
    MediaKind mediaKind = MediaKind::Unknown;
    bool outsideStudio = false; // sent with --outside-studio, from outside a studio
};

// The last step before the stock save to media. Built like the library save window: Cancel is the
// default, Enter and Esc cancel, "Write to media" is at the far left, takes no focus and is never default.
class MediaSaveDialog : public QDialog
{
public:
    MediaSaveDialog(QWidget* parent, const MediaSaveQuestion& q);
    void accept() override;

protected:
    void keyPressEvent(QKeyEvent* e) override;

private:
    QPushButton* m_write = nullptr;
    QPushButton* m_cancel = nullptr;
};

// Plain words for the stock window's choices, in the stock window's own terms.
QString mediaRightsLine(const MediaSaveQuestion& q);
QString mediaAccessLine(int minStance);

SaveAnswer confirmMediaSave(QWidget* parent, const MediaSaveQuestion& q);
