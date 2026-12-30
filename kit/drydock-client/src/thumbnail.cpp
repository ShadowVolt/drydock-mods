// SPDX-License-Identifier: MIT
#include "thumbnail.h"

#include <QFile>
#include <QFileInfo>

QImage thumbnailFromGrab(const QImage& grab, QString* error)
{
    if (grab.isNull() || grab.width() < 2 || grab.height() < 2) {
        if (error)
            *error = QStringLiteral("The designer view gave an empty picture.");
        return QImage();
    }
    return grab.scaled(kThumbnailMax, kThumbnailMax, Qt::KeepAspectRatio, Qt::SmoothTransformation)
        .convertToFormat(kThumbnailFormat);
}

bool readWholeFile(const QString& path, qint64 maxBytes, QByteArray* out, QString* error)
{
    QFile f(path);
    if (!QFileInfo(path).isFile() || !f.open(QIODevice::ReadOnly)) {
        if (error)
            *error = QStringLiteral("Couldn't open %1.").arg(path);
        return false;
    }
    if (f.size() > maxBytes) {
        if (error)
            *error = QStringLiteral("%1 is too large (over %2 MB).").arg(path).arg(maxBytes / (1024 * 1024));
        return false;
    }
    *out = f.read(maxBytes + 1);
    if (out->size() > maxBytes) {
        if (error)
            *error = QStringLiteral("%1 is too large (over %2 MB).").arg(path).arg(maxBytes / (1024 * 1024));
        return false;
    }
    return true;
}

QImage thumbnailFromFile(const QString& path, QString* error)
{
    QByteArray bytes;
    if (!readWholeFile(path, 64LL * 1024 * 1024, &bytes, nullptr)) {
        if (error)
            *error = QStringLiteral("Couldn't read the thumbnail image %1.").arg(path);
        return QImage();
    }
    return thumbnailFromData(bytes, error);
}

QImage thumbnailFromData(const QByteArray& bytes, QString* error)
{
    QImage img;
    if (!img.loadFromData(bytes)) {
        if (error)
            *error = QStringLiteral("Couldn't read the thumbnail image.");
        return QImage();
    }
    if (img.width() < 2 || img.height() < 2) {
        if (error)
            *error = QStringLiteral("The thumbnail image is too small (it needs at least 2x2 pixels).");
        return QImage();
    }
    if (img.width() > kThumbnailMax || img.height() > kThumbnailMax)
        img = img.scaled(kThumbnailMax, kThumbnailMax, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    return img.convertToFormat(kThumbnailFormat);
}

bool thumbnailWithinLimit(const QImage& img)
{
    return !img.isNull() && img.width() <= kThumbnailMax && img.height() <= kThumbnailMax;
}
