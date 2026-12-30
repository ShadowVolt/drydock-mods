// SPDX-License-Identifier: MIT
// Which design a thumbnail was made for. `soh render --for-library` writes the .SoH file's SHA-256
// (lower-case hex) into the PNG as a tEXt chunk with the key below; the hook reads it back and compares
// it with the file it is about to save.
#pragma once

#include <QByteArray>
#include <QList>
#include <QString>

constexpr const char* kSohHashKey = "drydock-soh-sha256";

enum class ThumbnailOrigin {
    ThisFile,     // the PNG carries the hash of the file being saved
    AnotherFile,  // the PNG carries a different hash (or two that disagree)
    NotMarked,    // no hash in it (or not a PNG at all)
    DesignerView, // the hook took it from the designer view after the design loaded
};

// Lower-case hex SHA-256 of `bytes`.
QByteArray sha256Hex(const QByteArray& bytes);

// The text of every tEXt chunk named `key`, in file order. Chunks with a bad CRC or length are not
// trusted: reading stops there and what was found before is returned. Not a PNG: empty.
QList<QByteArray> pngTextValues(const QByteArray& png, const QByteArray& key);

// `png` with a tEXt chunk (key, text) added straight after IHDR. Empty if `png` doesn't start with
// the PNG signature and IHDR, or the key isn't 1-79 bytes without NUL. Used by the tests; the stamp
// itself is written by `soh render --for-library`.
QByteArray pngWithText(const QByteArray& png, const QByteArray& key, const QByteArray& text);

// Compares the hash in `png` with the SHA-256 of `sohBytes`. `stamped` gets the hash found, if any.
ThumbnailOrigin thumbnailOrigin(const QByteArray& png, const QByteArray& sohBytes, QByteArray* stamped = nullptr);

// The origin once the game has loaded the file. `hashBefore` is the file's SHA-256 taken when the
// thumbnail was checked, `hashAfter` the same right after the game's load (empty if it couldn't be read).
// If the file changed in between, the picture can't be shown to match what was loaded: AnotherFile.
// With no `hashBefore` (no thumbnail file was checked) the origin is returned as it is.
ThumbnailOrigin originAfterLoad(ThumbnailOrigin origin, const QByteArray& hashBefore, const QByteArray& hashAfter);

// "this file", "another file", "not marked", "designer view": the result file's words.
QString originName(ThumbnailOrigin o);
