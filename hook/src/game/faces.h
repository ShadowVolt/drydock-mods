// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE): the packed form of a part.
//
// The face of a part with a tag, from its packed form. Which parts have one: design.h.
#pragma once

#include "tags.h"

#include <QByteArray>
#include <QHash>
#include <QString>
#include <QVector>

#include <cstdint>
#include <optional>

namespace ship {

struct Face
{
    uint16_t part = 0;
    Tag tag;
    // From the face's frame to the ship's, in feet, row by row, the place at [3], [7] and [11]. The face's frame: its middle is 0, x goes to
    // the right for one who looks at it, y up by the direction of its texture, z out of it. A panel's picture lies on the face by it.
    double toShip[16] = {};
    float widthFt = 0, heightFt = 0; // its sides along x and y of the face's frame
    // A hologram, or one that rises: the display's own frame (api/osm.h, OsmDisplayInfo) has the ship's axes and only the place of toShip. Else it is the face's frame.
    bool level = false;

    // The display's own frame to the ship's, and the sides as OsmDisplayInfo has them: for a level one the width is the side nearer to the ship's x.
    void displayFrame(double out[16]) const;
    void displaySides(float* width, float* height) const;
};

struct RefusedFace
{
    uint16_t part = 0;
    QString group;
    QString why; // a word of api/manifest.md, Tags
};

// The one face of a part, from its packed form (AuScPart::Pack; Drydock documents the layout in packages/core-rs/rust/src/format/parts.rs).
// None, with the word in `refusal`, for a part that can't be a display; without a word for one that is left out of the ship. It touches nothing of the game: the tests run it on
// hook/tests/faces/. A part that isn't one face as a whole, and has paint on some of its triangles only, has its face in the others.
// Drydock finds the same face by the same steps (interior/display_tags.rs, face_round).
std::optional<Face> faceOfPacked(uint16_t part, const QByteArray& packed, const Tag& tag, bool level, QString* refusal);

// Extracts display quad faces from a building's packed parts: accepts both part type 4 (Hull, building exteriors)
// and part type 1 (Mesh), respecting the same flatness, fill, and level rules as faceOfPacked and supporting
// #osd1-, #osd2-, and #osm1- display tags embedded in each part's group string.
bool facesInBuilding(const QVector<QByteArray>& packedParts, const QHash<QString, bool>& kinds, QVector<Face>* out);

// A corner of a triangle as a packed part has it, and what of its face matters here.
struct PackedCorner
{
    double at[3];
    float uv[2];
    float normal[3] = {};
    uint8_t texIndex = 0;
    bool isPainted = false; // its face has a paint colour of its own (AuScFace::IsPainted)
};

// Reads the type, the bits and the faces of a packed part (AuScPart::operator>>, AuScFaceList; data/designs/auscparts.cpp:453-467, :534-542, math/auscface.cpp:4236-4279). `each` is given every triangle,
// clockwise seen from its front as the game has them, and its face's opacity. What comes after the faces is left. False for bytes that aren't a part of these types: a plain piece (1) or a hull (4).
struct PackedPart
{
    int type = 0;
    bool isOmitted = false;
};
template <class Each> bool readPacked(const QByteArray& packed, PackedPart* part, Each&& each);

} // namespace ship

#include "packed.inl"
