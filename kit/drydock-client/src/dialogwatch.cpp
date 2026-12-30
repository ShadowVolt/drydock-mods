// SPDX-License-Identifier: MIT
#include "dialogwatch.h"

#include <QCoreApplication>
#include <QDialog>
#include <QEvent>

DialogWatch::DialogWatch(const char* className, std::function<void(QObject*)> onAccepted)
    : m_class(className), m_onAccepted(std::move(onAccepted))
{
    QCoreApplication::instance()->installEventFilter(this);
}

DialogWatch::~DialogWatch()
{
    if (QCoreApplication::instance())
        QCoreApplication::instance()->removeEventFilter(this);
}

bool DialogWatch::eventFilter(QObject* obj, QEvent* e)
{
    if (e->type() == QEvent::Show && obj->metaObject()->className() == m_class) {
        if (auto* dlg = qobject_cast<QDialog*>(obj)) {
            if (!m_seen) {
                m_seen = true;
                connect(dlg, &QDialog::finished, this, [this, dlg](int result) {
                    if (result == QDialog::Accepted) {
                        m_accepted = true;
                        m_onAccepted(dlg);
                    }
                });
            }
        }
    }
    return false; // never takes the event
}
