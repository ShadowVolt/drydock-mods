// SPDX-License-Identifier: MIT
// The design thumbnail sent with a library save. The server drops a design whose thumbnail is over
// 256 px either way (atom/core/auatominterface.cpp:6768), so every path ends with thumbnailWithinLimit.
#pragma once

#include <QImage>
#include <QString>

// The pixel format the hook sends: RGB32, as the shipped 2.0.7 client converts its own spacecraft
// Finalize grab (DesignerFinalize, `mov $0x4,%edx` before convertToFormat at 0x140126970). The shipped
// binary is newer than the source, whose line says RGB16 (designer/core/audesignerview.cpp:14615); the
// shipped client is followed (controller ruling, 2026-12-01).
constexpr QImage::Format kThumbnailFormat = QImage::Format_RGB32;
constexpr int kThumbnailMax = 256;

// From the designer view's frame grab: scaled to fit 256x256 keeping the aspect ratio (up or down, as
// the stock `scaled(256, 256, Qt::KeepAspectRatio, Qt::SmoothTransformation)` does), then converted.
QImage thumbnailFromGrab(const QImage& grab, QString* error);

// From an image file, as the stock "Use picture file" does: at least 2x2, scaled down to fit 256x256
// only when larger, then converted.
QImage thumbnailFromFile(const QString& path, QString* error);
// The same, from the file's bytes (so the hook can also read the design hash in them, see pngstamp.h).
QImage thumbnailFromData(const QByteArray& bytes, QString* error);

// Reads a whole file of at most `maxBytes`; false with a plain message otherwise.
bool readWholeFile(const QString& path, qint64 maxBytes, QByteArray* out, QString* error);

bool thumbnailWithinLimit(const QImage& img);
