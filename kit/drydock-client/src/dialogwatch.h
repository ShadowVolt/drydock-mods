// SPDX-License-Identifier: MIT
// Watches for one kind of game dialog while a stock function shows it, and reads the player's choice
// from it as it closes (before the stock code destroys it). Qt only: the dialog is recognised by its
// class name in its meta-object, and its QDialog::finished signal is used.
#pragma once

#include <QObject>

#include <functional>

class QDialog;

class DialogWatch : public QObject
{
public:
    // `onAccepted(dialog)` runs when a dialog of class `className` closes with Accepted, while it is
    // still alive. Watches until destroyed.
    DialogWatch(const char* className, std::function<void(QObject* dialog)> onAccepted);
    ~DialogWatch() override;

    bool seen() const { return m_seen; }         // such a dialog was shown
    bool accepted() const { return m_accepted; } // and closed with Accepted

protected:
    bool eventFilter(QObject* obj, QEvent* e) override;

private:
    QByteArray m_class;
    std::function<void(QObject*)> m_onAccepted;
    bool m_seen = false;
    bool m_accepted = false;
};
