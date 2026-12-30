// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE):
// the layout of a packed part and its faces.
//
// Finds out which pieces of a ship ask for a display, and where their face lies. This is as much as the test
// picture needs: the tag in a part's group name, and one flat rectangle out of the part's packed form.
#pragma once

#include <QByteArray>
#include <QString>

// A tag is "#osd<version>-<kind>", with a look and a size behind it that the test picture doesn't use.
struct TestTag
{
    QString text;       // as found
    QString kind;
    bool hologram = false; // the kind stands above a level face
};

enum class TagFound { None, Good, Refused };

// Looks for a tag anywhere in a part's group name. For Refused, `refusal` says why; `tag->text` is set then too.
TagFound findTestTag(const QString& group, TestTag* tag, QString* refusal);

// A flat rectangle in the ship's frame: feet, x starboard, y bow, z up.
struct TestFace
{
    quint16 part = 0;
    TestTag tag;
    double corner[3] = {}; // bottom left, seen from the front
    double right[3] = {};  // unit vectors: along the bottom edge, up along the left edge, out of the front
    double up[3] = {};
    double front[3] = {};
    double width = 0, height = 0;
    bool level = false;       // lies flat, front up, within 2 degrees
    bool upFromTexture = true; // false: the texture has no direction, so up is the ship's (on a level face, its bow)
};

// Reads the face from what AuScPart::Pack gives. Fills all but `part` and `tag`. False, with the reason, if the
// part isn't one flat rectangle that can be seen from one side.
bool readTestFace(const QByteArray& packed, TestFace* face, QString* refusal);
