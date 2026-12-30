// SPDX-License-Identifier: MIT
// "Trash All" for the building window (AuBldBuilding, client/buildings/aubldbuilding.cpp under the game
// source's src/lib). A button next to the window's own Trash Items. A click asks first (Cancel is the
// default), then sets the window's amount box to the selected stack's full count and presses the window's
// own TrashPressed slot (aubldbuilding.cpp:905-917), so the game sends its one stock BuildingTrashItem
// request. Afterwards the amount box goes back to 1, so Take still starts at 1.
//
// The window-specific reads (which windows, the stack's count, the amount box) come in through
// TrashAllAccess, so the tests can run it on a stand-in window.
#pragma once

#include <QObject>
#include <QPointer>
#include <QString>

#include <functional>

class QPushButton;
class QSpinBox;
class QWidget;

struct TrashAllAccess
{
    std::function<quint32(QWidget*)> fullCount;     // the selected stack's count; 0 when nothing is selected
    std::function<QSpinBox*(QWidget*)> amountBox;
    std::function<QPushButton*(QWidget*)> trashButton;
    std::function<QString(QWidget*)> itemName;
    std::function<bool(QWidget*)> pressTrash;       // the window's own TrashPressed; false if it couldn't be called
    std::function<bool(QWidget*, const QString&)> confirm; // true only on an explicit yes
    std::function<void(QWidget*, const QString&)> inform;
    std::function<void(const QString&)> log;
};

class TrashAll : public QObject
{
public:
    explicit TrashAll(TrashAllAccess access, QObject* parent = nullptr);

    // Adds the button beside the window's Trash Items, once. False (and nothing added) if the window isn't
    // laid out as expected.
    bool attach(QWidget* window);
    // What a click on the button does. Returns a line for the log.
    QString click(QWidget* window);
    int requestsSent() const { return m_pressed; }

    static QString question(const QString& item, quint32 count);
    static constexpr const char* kButtonName = "drydockTrashAll";

    // Helpers for the real window: the push button `steps` places after `w` in the box layout that holds it,
    // the text of the one selected item in the window's list, and a call of a slot by name.
    static QPushButton* buttonAfter(QWidget* window, QWidget* w, int steps);
    static QString selectedListText(QWidget* window);
    static bool invokeSlot(QWidget* window, const char* slot);
    // The confirmation the real button shows: Cancel is the default and Escape answers it.
    static bool askCancelDefault(QWidget* window, const QString& text);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void mirror(QPushButton* trash, QPushButton* ours);

    TrashAllAccess m_a;
    int m_pressed = 0;
};
