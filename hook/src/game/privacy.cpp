// SPDX-License-Identifier: MIT
#include "privacy.h"

#include <QRegularExpression>

namespace ship {

QString scrubUnnamedSystem(const QString& text)
{
    if (text.isEmpty())
        return text;

    static const QRegularExpression kSystemCode(
        QStringLiteral("(?<![A-Za-z0-9])[A-Z0-9]{1,8}'[A-Z0-9]{1,8}'[A-Z0-9]{1,8}'[a-h](?![A-Za-z0-9])"));
    static const QRegularExpression kCoords(
        QStringLiteral("\\(-?[0-9.]+(e[-+]?[0-9]+)?, -?[0-9.]+(e[-+]?[0-9]+)?, -?[0-9.]+(e[-+]?[0-9]+)?\\)"));

    const QString trimmed = text.trimmed();
    const QRegularExpressionMatch whole = kSystemCode.match(trimmed);
    if (whole.hasMatch() && whole.capturedStart() == 0 && whole.capturedLength() == trimmed.size())
        return QString();

    QString out = text;
    out.replace(kSystemCode, QStringLiteral("UNNAMED"));
    out.replace(kCoords, QStringLiteral("(-, -, -)"));
    return out;
}

} // namespace ship
