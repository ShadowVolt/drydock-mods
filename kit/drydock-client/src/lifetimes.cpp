// SPDX-License-Identifier: MIT
#include "lifetimes.h"

#include <exception>

FinalizeDialogOwner::FinalizeDialogOwner() : m_uncaughtAtStart(std::uncaught_exceptions()) {}

FinalizeDialogOwner::~FinalizeDialogOwner()
{
    if (!m_dialog || m_leak || std::uncaught_exceptions() > m_uncaughtAtStart)
        return;
    delete m_dialog.data(); // AuScFinalizeDlg's deleting destructor (checked vtable slot)
}

void FinalizeDialogOwner::adopt(QObject* dialog)
{
    m_dialog = dialog;
    if (dialog && dialog->isWidgetType()) {
        auto* w = static_cast<QWidget*>(dialog);
        if (w->parentWidget())
            w->setParent(nullptr, w->windowFlags()); // keeps its window flags; it is never shown
    } else if (dialog && dialog->parent()) {
        dialog->setParent(nullptr);
    }
}

void FinalizeDialogOwner::leak()
{
    m_leak = true;
}

SaveContext saveContext(QWidget* view, int runMode)
{
    SaveContext c;
    c.view = view;
    c.viewAddress = view;
    c.runMode = runMode;
    return c;
}

bool sameSaveContext(const SaveContext& asked, QWidget* viewNow, int runModeNow)
{
    return asked.viewAddress && asked.view && viewNow == asked.viewAddress && runModeNow == asked.runMode;
}

bool requestsWait(bool modalWindowUp, int loopLevel, int startLoopLevel)
{
    return modalWindowUp || loopLevel > startLoopLevel;
}

bool requestRunsNow(bool isStatus, bool busy)
{
    return isStatus || !busy;
}

RequestPlan planRequests(const QVector<bool>& isStatus, const QVector<bool>& stale, bool busy)
{
    RequestPlan p;
    for (int i = 0; i < isStatus.size(); ++i) {
        if (i < stale.size() && stale[i])
            continue;
        if (isStatus[i]) {
            p.answerNow.append(i);
        } else if (p.run < 0 && !p.waiting) {
            if (requestRunsNow(false, busy))
                p.run = i;
            else
                p.waiting = true;
        }
    }
    return p;
}
