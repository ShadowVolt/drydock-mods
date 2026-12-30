// SPDX-License-Identifier: MIT
#include "trashall.h"

#include <QBoxLayout>
#include <QEvent>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QWidget>

#include <climits>
#include <exception>

namespace {

QBoxLayout* boxHolding(QLayout* l, QWidget* w)
{
    if (!l)
        return nullptr;
    if (auto* box = qobject_cast<QBoxLayout*>(l))
        if (box->indexOf(w) >= 0)
            return box;
    for (int i = 0; i < l->count(); ++i)
        if (QBoxLayout* found = boxHolding(l->itemAt(i)->layout(), w))
            return found;
    return nullptr;
}

} // namespace

TrashAll::TrashAll(TrashAllAccess access, QObject* parent)
    : QObject(parent), m_a(std::move(access))
{
}

QString TrashAll::question(const QString& item, quint32 count)
{
    return QStringLiteral("Trash the whole stack?\n\n%1\nAmount: %2\n\nThe game sends one Trash request for all of "
                          "them. It can't be undone.")
        .arg(item.isEmpty() ? QStringLiteral("(the selected item)") : item)
        .arg(count);
}

QPushButton* TrashAll::buttonAfter(QWidget* window, QWidget* w, int steps)
{
    QBoxLayout* box = window ? boxHolding(window->layout(), w) : nullptr;
    if (!box)
        return nullptr;
    QLayoutItem* it = box->itemAt(box->indexOf(w) + steps);
    return it ? qobject_cast<QPushButton*>(it->widget()) : nullptr;
}

QString TrashAll::selectedListText(QWidget* window)
{
    QString text;
    int found = 0;
    for (QListWidget* lw : window->findChildren<QListWidget*>()) {
        const QList<QListWidgetItem*> sel = lw->selectedItems();
        if (sel.size() == 1) {
            text = sel.first()->text();
            ++found;
        }
    }
    return found == 1 ? text.simplified() : QString();
}

bool TrashAll::invokeSlot(QWidget* window, const char* slot)
{
    return QMetaObject::invokeMethod(window, slot, Qt::DirectConnection);
}

bool TrashAll::askCancelDefault(QWidget* window, const QString& text)
{
    // On the heap and held by a QPointer: the box is a child of the window, so if the window is deleted while
    // the question is open the box goes with it, and nothing here touches either afterwards.
    QPointer<QMessageBox> box(
        new QMessageBox(QMessageBox::Warning, QStringLiteral("Trash All"), text, QMessageBox::NoButton, window));
    QPushButton* yes = box->addButton(QStringLiteral("Trash All"), QMessageBox::DestructiveRole);
    QPushButton* no = box->addButton(QMessageBox::Cancel);
    box->setDefaultButton(no);
    box->setEscapeButton(no);
    box->exec();
    if (!box)
        return false;
    const bool answeredYes = box->clickedButton() == yes;
    delete box;
    return answeredYes;
}

bool TrashAll::attach(QWidget* window)
{
    if (!window || window->findChild<QPushButton*>(QLatin1String(kButtonName)))
        return false;
    QPushButton* trash = m_a.trashButton(window);
    QSpinBox* amount = m_a.amountBox(window);
    if (!trash || !amount)
        return false;
    QBoxLayout* box = boxHolding(window->layout(), trash);
    if (!box)
        return false;
    auto* ours = new QPushButton(QStringLiteral("Trash All"), window);
    ours->setObjectName(QLatin1String(kButtonName));
    ours->setToolTip(QStringLiteral("<html>Discards the whole selected stack, after you confirm. The amount box "
                                    "keeps its own value for Take.<br>Added by the Drydock library hook.</html>"));
    box->insertWidget(box->indexOf(trash) + 1, ours);
    mirror(trash, ours);
    trash->installEventFilter(this);
    QPointer<QWidget> w(window);
    connect(ours, &QPushButton::clicked, this, [this, w] {
        if (!w)
            return;
        QString line;
        try {
            line = click(w);
        } catch (const std::exception& e) {
            line = QStringLiteral("Trash All: error: %1; nothing more done").arg(QString::fromLocal8Bit(e.what()));
        } catch (...) {
            line = QStringLiteral("Trash All: error; nothing more done");
        }
        if (m_a.log && !line.isEmpty())
            m_a.log(line);
    });
    return true;
}

void TrashAll::mirror(QPushButton* trash, QPushButton* ours)
{
    ours->setEnabled(trash->isEnabled());
    ours->setVisible(!trash->isHidden());
}

bool TrashAll::eventFilter(QObject* watched, QEvent* event)
{
    const QEvent::Type t = event->type();
    if (t == QEvent::EnabledChange || t == QEvent::ShowToParent || t == QEvent::HideToParent) {
        auto* trash = qobject_cast<QPushButton*>(watched);
        QWidget* win = trash ? trash->parentWidget() : nullptr;
        auto* ours = win ? win->findChild<QPushButton*>(QLatin1String(kButtonName)) : nullptr;
        if (ours)
            mirror(trash, ours);
    }
    return QObject::eventFilter(watched, event);
}

QString TrashAll::click(QWidget* window)
{
    QPointer<QWidget> win(window); // the question runs a nested event loop; the window could go during it
    QPushButton* trash = m_a.trashButton(window);
    QSpinBox* amount = m_a.amountBox(window);
    if (!trash || !amount || !trash->isEnabled() || trash->isHidden())
        return QStringLiteral("Trash All: the window's own Trash isn't available; nothing sent");
    const quint32 count = m_a.fullCount(window);
    if (count == 0)
        return QStringLiteral("Trash All: nothing selected; nothing sent");
    const QString item = m_a.itemName(window);
    if (count > quint32(INT_MAX) || int(count) > amount->maximum() || int(count) < amount->minimum()) {
        m_a.inform(window, QStringLiteral("The amount box can't hold %1. Nothing was trashed.").arg(count));
        return QStringLiteral("Trash All: count %1 doesn't fit the amount box; nothing sent").arg(count);
    }
    const bool yes = m_a.confirm(window, question(item, count));
    if (!win)
        return QStringLiteral("Trash All: the window closed during the question; nothing sent");
    if (!yes)
        return QStringLiteral("Trash All: cancelled; nothing sent");
    // The window refreshes its list on a timer, so check nothing moved while the question was open. Look the
    // widgets up again: they are the window's and may have been rebuilt.
    trash = m_a.trashButton(window);
    amount = m_a.amountBox(window);
    if (!trash || !amount || m_a.fullCount(window) != count || m_a.itemName(window) != item || !trash->isEnabled()) {
        m_a.inform(window, QStringLiteral("The selection changed while the question was open. Nothing was trashed."));
        return QStringLiteral("Trash All: the selection changed during the question; nothing sent");
    }
    // Whatever happens next, the box goes back to 1, so Take keeps starting at 1.
    struct PutBack
    {
        QPointer<QSpinBox> box;
        ~PutBack()
        {
            if (box)
                box->setValue(1);
        }
    } putBack{amount};
    amount->setValue(int(count));
    if (amount->value() != int(count))
        return QStringLiteral("Trash All: the amount box refused %1; nothing sent").arg(count);
    bool sent = false;
    try {
        sent = m_a.pressTrash(window);
    } catch (const std::exception& e) {
        return QStringLiteral("Trash All: the game threw an error while pressing Trash (%1); the request may or may "
                              "not have been sent")
            .arg(QString::fromLocal8Bit(e.what()));
    } catch (...) {
        return QStringLiteral("Trash All: the game threw an error while pressing Trash; the request may or may not "
                              "have been sent");
    }
    if (!sent)
        return QStringLiteral("Trash All: the window's Trash couldn't be pressed; nothing sent");
    ++m_pressed;
    return QStringLiteral("Trash All: pressed the window's Trash with %1 of \"%2\" (one request)").arg(count).arg(item);
}
