// SPDX-License-Identifier: MIT
#include "confirmdialog.h"

#include <QCheckBox>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QPixmap>
#include <QPointer>
#include <QPushButton>
#include <QStyle>
#include <QTextBrowser>
#include <QTextDocument>
#include <QVBoxLayout>

namespace {

QLabel* plainLabel(const QString& text, QWidget* parent, const char* name)
{
    auto* l = new QLabel(parent);
    l->setTextFormat(Qt::PlainText);
    l->setText(text);
    l->setWordWrap(true);
    l->setObjectName(QString::fromLatin1(name));
    return l;
}

QString originLine(const SaveQuestion& q)
{
    switch (q.origin) {
    case ThumbnailOrigin::ThisFile:
        return QStringLiteral("The thumbnail was rendered from this file.");
    case ThumbnailOrigin::DesignerView:
        return QStringLiteral("The thumbnail is what the designer view showed just before finalize.");
    case ThumbnailOrigin::AnotherFile:
        return QStringLiteral("This thumbnail was made from a different version of %1, or from another design. "
                              "If you save, the library will show this picture for %2.")
            .arg(q.fileName, q.designName);
    case ThumbnailOrigin::NotMarked:
        return QStringLiteral("This thumbnail doesn't say which design it was made from, so it can't be checked "
                              "against %1. If you save, the library will show this picture for %2.")
            .arg(q.fileName, q.designName);
    }
    return QString();
}

QString runModeLine(int runMode)
{
    if (runMode == 6)
        return QStringLiteral("This is the offline designer, so nothing is really saved: the game's save "
                              "does nothing here.");
    if (runMode == 5)
        return QStringLiteral("Saving puts it in your single-player library.");
    return QStringLiteral("Saving sends it to the server. The server checks it and tells you in game whether "
                          "it was added to your library.");
}

// The report's text document. It never loads anything the HTML points at: no images or style sheets
// from disk, a network share or anywhere else. QTextDocument's own loadResource falls back to reading
// local files when the browser's returns nothing, so the document is the place to stop it.
class ReportDocument : public QTextDocument
{
public:
    using QTextDocument::QTextDocument;

protected:
    QVariant loadResource(int, const QUrl&) override { return QVariant(); }
};

} // namespace

QTextBrowser* newReportView(const QStringList& report, QWidget* parent)
{
    auto* text = new QTextBrowser(parent);
    text->setOpenLinks(false); // a click on a link goes nowhere
    text->setOpenExternalLinks(false);
    text->setDocument(new ReportDocument(text));
    text->setHtml(report.join(QStringLiteral("<br>")));
    return text;
}

SaveToLibraryDialog::SaveToLibraryDialog(QWidget* parent, const SaveQuestion& q) : QDialog(parent)
{
    setWindowTitle(QStringLiteral("Save to library?"));
    setWindowFlag(Qt::WindowContextHelpButtonHint, false); // no "?" button: the window has no help to give
    const bool doubtful = q.origin == ThumbnailOrigin::AnotherFile || q.origin == ThumbnailOrigin::NotMarked;

    // The thumbnail at its own size (at most 256 px a side), in a fixed 256x256 box.
    auto* picture = new QLabel(this);
    picture->setObjectName(QStringLiteral("thumbnail"));
    picture->setPixmap(QPixmap::fromImage(q.thumbnail));
    picture->setAlignment(Qt::AlignTop | Qt::AlignHCenter);
    picture->setFixedSize(256, 256);

    auto* heading = plainLabel(QStringLiteral("%1 passed the game's finalize.").arg(q.designName), this, "heading");
    QFont bold = heading->font();
    bold.setBold(true);
    heading->setFont(bold);
    auto* design = plainLabel(QStringLiteral("Design: %1").arg(q.designName), this, "designName");
    auto* file = plainLabel(QStringLiteral("File: %1").arg(q.fileName), this, "fileName");
    auto* character = plainLabel(QStringLiteral("Character: %1").arg(q.characterName), this, "characterName");

    auto* origin = plainLabel(originLine(q), this, "thumbnailCheck");
    auto* originRow = new QHBoxLayout;
    if (doubtful) {
        origin->setFont(bold);
        auto* icon = new QLabel(this);
        icon->setObjectName(QStringLiteral("warningIcon"));
        icon->setPixmap(style()->standardIcon(QStyle::SP_MessageBoxWarning).pixmap(32, 32));
        icon->setAlignment(Qt::AlignTop);
        originRow->addWidget(icon);
    }
    originRow->addWidget(origin, 1);

    // The report is the game's own text, which the stock dialog shows as HTML joined with <br>.
    auto* text = newReportView(q.report, this);
    text->setObjectName(QStringLiteral("report"));
    text->setMinimumSize(420, 200);
    text->setFocusPolicy(Qt::NoFocus);

    auto* note = plainLabel(runModeLine(q.runMode), this, "runModeNote");

    m_save = new QPushButton(QStringLiteral("Save to library"), this);
    m_save->setObjectName(QStringLiteral("saveButton"));
    m_save->setAutoDefault(false);
    m_save->setDefault(false);
    m_save->setFocusPolicy(Qt::NoFocus); // a mouse click only
    m_cancel = new QPushButton(QStringLiteral("Cancel"), this);
    m_cancel->setObjectName(QStringLiteral("cancelButton"));
    m_cancel->setAutoDefault(true);
    m_cancel->setDefault(true);
    connect(m_save, &QPushButton::clicked, this, &QDialog::accept);
    connect(m_cancel, &QPushButton::clicked, this, &QDialog::reject);

    auto* right = new QVBoxLayout;
    right->addWidget(heading);
    right->addWidget(design);
    right->addWidget(file);
    right->addWidget(character);
    right->addLayout(originRow);
    if (doubtful) {
        m_saveAnyway = new QCheckBox(QStringLiteral("Save anyway"), this);
        m_saveAnyway->setObjectName(QStringLiteral("saveAnyway"));
        m_save->setEnabled(false);
        connect(m_saveAnyway, &QCheckBox::toggled, m_save, &QPushButton::setEnabled);
        right->addWidget(m_saveAnyway);
    }
    right->addWidget(text, 1);
    right->addWidget(note);

    auto* row = new QHBoxLayout;
    row->addWidget(picture, 0, Qt::AlignTop);
    row->addLayout(right, 1);

    // Save on the far left, Cancel on the far right, with the window's width between them.
    auto* buttons = new QHBoxLayout;
    buttons->addWidget(m_save);
    buttons->addStretch(1);
    buttons->addWidget(m_cancel);

    auto* outer = new QVBoxLayout(this);
    outer->addLayout(row, 1);
    outer->addSpacing(12);
    outer->addLayout(buttons);
    setMinimumWidth(760);

    m_cancel->setFocus();
}

bool SaveToLibraryDialog::saveAnywayTicked() const
{
    return m_saveAnyway && m_saveAnyway->isChecked();
}

void SaveToLibraryDialog::accept()
{
    if (!m_save->isEnabled())
        return;
    if (m_saveAnyway && !m_saveAnyway->isChecked())
        return;
    QDialog::accept();
}

void SaveToLibraryDialog::keyPressEvent(QKeyEvent* e)
{
    // Enter and Return cancel, wherever the focus is; so does Esc (as in any QDialog).
    switch (e->key()) {
    case Qt::Key_Return:
    case Qt::Key_Enter:
    case Qt::Key_Escape:
        e->accept();
        reject();
        return;
    default:
        QDialog::keyPressEvent(e);
    }
}

SaveAnswer confirmLibrarySave(QWidget* parent, const SaveQuestion& q, bool* savedAnyway)
{
    if (savedAnyway)
        *savedAnyway = false;
    // On the heap and watched: if the game deletes `parent` while the question is up, Qt deletes the
    // window with it and exec() returns; a stack window would then be destroyed a second time.
    QPointer<SaveToLibraryDialog> dlg = new SaveToLibraryDialog(parent, q);
    struct DeleteIfAlive
    {
        QPointer<SaveToLibraryDialog>& p;
        ~DeleteIfAlive() { delete p.data(); }
    } deleteAfter{dlg};
    const QPointer<QWidget> parentAlive = parent;

    const int r = dlg->exec();
    if (!dlg || (parent && !parentAlive))
        return SaveAnswer::WindowClosed;
    if (r != QDialog::Accepted)
        return SaveAnswer::Cancel;
    if (savedAnyway)
        *savedAnyway = dlg->saveAnywayTicked();
    return SaveAnswer::Save;
}

// --- Writing to storage media ---

MediaKind mediaKindFor(int commodityId)
{
    if (commodityId < 0)
        return MediaKind::Unknown;
    if (commodityId == 112)
        return MediaKind::BlankDisk;
    if (commodityId == 282)
        return MediaKind::Paper;
    return MediaKind::StorageMedia;
}

QString mediaEffectLine(MediaKind kind)
{
    switch (kind) {
    case MediaKind::BlankDisk:
        return QStringLiteral("This uses up one blank disk: it comes back as a design disk with the blueprint on it. "
                              "A defective disk fails and is used up all the same. The server tells you in game how it went.");
    case MediaKind::Paper:
        return QStringLiteral("This uses up one sheet of paper: it comes back as a drawing of the blueprint. "
                              "A defective sheet fails and is used up all the same. The server tells you in game how it went.");
    case MediaKind::StorageMedia:
        return QStringLiteral("This stores a copy on the storage media and uses nothing up. The server refuses if the "
                              "media has no free space, already holds this blueprint, or holds another blueprint with "
                              "the same name and architect. It tells you in game how it went.");
    case MediaKind::Unknown:
        break;
    }
    return QStringLiteral("A blank disk or sheet of paper: this uses up the one you picked, and it comes back as the blueprint. Other "
                          "storage media: this stores a copy and uses nothing up, unless it has no free space or already "
                          "holds this blueprint or one with the same name and architect. The server tells you in game "
                          "how it went.");
}

QString mediaRightsLine(const MediaSaveQuestion& q)
{
    // The stock window's radio buttons (designer/core/audesignergearsave.cpp:65-91): CanCopy() is the
    // first, CanView() is the first or the second, neither is "manufactured" only.
    if (q.canCopy)
        return QStringLiteral("Can be copied: it opens in a design studio, and parts can be copied and saved.");
    if (q.canView)
        return QStringLiteral("Can be viewed: it opens in a design studio, but nothing can be copied or saved.");
    return QStringLiteral("Can be manufactured only: it can't be opened in a design studio.");
}

QString mediaAccessLine(int minStance)
{
    // The stock window's access list (audesignergearsave.cpp:102-106), by POLITICAL_STANCE (util/audef.h:558-565).
    switch (minStance) {
    case 2:
        return QStringLiteral("All empires can use it.");
    case 1:
        return QStringLiteral("Enemy empires can't use it.");
    case 0:
        return QStringLiteral("Only friendly empires and your own can use it.");
    case 3:
        return QStringLiteral("Only your empire can use it.");
    }
    return QStringLiteral("Access setting %1.").arg(minStance);
}

MediaSaveDialog::MediaSaveDialog(QWidget* parent, const MediaSaveQuestion& q) : QDialog(parent)
{
    setWindowTitle(QStringLiteral("Write to storage media?"));
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);

    auto* picture = new QLabel(this);
    picture->setObjectName(QStringLiteral("thumbnail"));
    if (!q.thumbnail.isNull())
        picture->setPixmap(QPixmap::fromImage(q.thumbnail));
    picture->setAlignment(Qt::AlignTop | Qt::AlignHCenter);
    picture->setFixedSize(256, 256);

    auto* heading = plainLabel(QStringLiteral("Write blueprint %1 %2 to %3?").arg(q.designId).arg(q.designName, q.mediaName),
                               this, "heading");
    QFont bold = heading->font();
    bold.setBold(true);
    heading->setFont(bold);
    auto* state = plainLabel(QStringLiteral("State: %1").arg(q.stateName), this, "state");
    auto* character = plainLabel(QStringLiteral("Character: %1").arg(q.characterName), this, "characterName");
    auto* rights = plainLabel(mediaRightsLine(q), this, "rights");
    auto* once = plainLabel(q.useOnce ? QStringLiteral("Use once: after one use at a factory, the blueprint is gone.")
                                      : QStringLiteral("Not use once: it can be used at a factory any number of times."),
                            this, "useOnce");
    auto* access = plainLabel(mediaAccessLine(q.minStance), this, "access");
    auto* note = plainLabel(mediaEffectLine(q.mediaKind), this, "note");
    QLabel* outside = nullptr;
    if (q.outsideStudio)
        outside = plainLabel(QStringLiteral("You are not in a Design Studio or a ship's designer terminal. The game's own "
                                            "menu only sends this from one, and the public server source ignores it "
                                            "anywhere else. This sends the same request anyway, to try what the live "
                                            "server does."),
                             this, "outsideStudio");

    m_write = new QPushButton(QStringLiteral("Write to media"), this);
    m_write->setObjectName(QStringLiteral("writeButton"));
    m_write->setAutoDefault(false);
    m_write->setDefault(false);
    m_write->setFocusPolicy(Qt::NoFocus);
    m_cancel = new QPushButton(QStringLiteral("Cancel"), this);
    m_cancel->setObjectName(QStringLiteral("cancelButton"));
    m_cancel->setAutoDefault(true);
    m_cancel->setDefault(true);
    connect(m_write, &QPushButton::clicked, this, &QDialog::accept);
    connect(m_cancel, &QPushButton::clicked, this, &QDialog::reject);

    auto* right = new QVBoxLayout;
    for (QWidget* w : {static_cast<QWidget*>(heading), static_cast<QWidget*>(state), static_cast<QWidget*>(character),
                       static_cast<QWidget*>(rights), static_cast<QWidget*>(once), static_cast<QWidget*>(access),
                       static_cast<QWidget*>(note)})
        right->addWidget(w);
    if (outside)
        right->addWidget(outside);
    right->addStretch(1);

    auto* row = new QHBoxLayout;
    row->addWidget(picture, 0, Qt::AlignTop);
    row->addLayout(right, 1);

    auto* buttons = new QHBoxLayout;
    buttons->addWidget(m_write);
    buttons->addStretch(1);
    buttons->addWidget(m_cancel);

    auto* outer = new QVBoxLayout(this);
    outer->addLayout(row, 1);
    outer->addSpacing(12);
    outer->addLayout(buttons);
    setMinimumWidth(700);
    m_cancel->setFocus();
}

void MediaSaveDialog::accept()
{
    if (!m_write->isEnabled())
        return;
    QDialog::accept();
}

void MediaSaveDialog::keyPressEvent(QKeyEvent* e)
{
    switch (e->key()) {
    case Qt::Key_Return:
    case Qt::Key_Enter:
    case Qt::Key_Escape:
        e->accept();
        reject();
        return;
    default:
        QDialog::keyPressEvent(e);
    }
}

SaveAnswer confirmMediaSave(QWidget* parent, const MediaSaveQuestion& q)
{
    // Heap and watched, as confirmLibrarySave: the game may delete `parent` while the question is up.
    QPointer<MediaSaveDialog> dlg = new MediaSaveDialog(parent, q);
    struct DeleteIfAlive
    {
        QPointer<MediaSaveDialog>& p;
        ~DeleteIfAlive() { delete p.data(); }
    } deleteAfter{dlg};
    const QPointer<QWidget> parentAlive = parent;
    const int r = dlg->exec();
    if (!dlg || (parent && !parentAlive))
        return SaveAnswer::WindowClosed;
    return r == QDialog::Accepted ? SaveAnswer::Save : SaveAnswer::Cancel;
}
