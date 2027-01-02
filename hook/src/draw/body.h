// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE).
// Gen III (DhDNA / DpBody) body assembly from the game's .3dsN pieces, rest skeleton, and morphology.
#pragma once

#include "draw/actors.h"

#include <cstddef>
#include <cstdint>
#include <functional>

namespace draw {
namespace body {

constexpr uint32_t kBones = 61u;
constexpr size_t kDnaBytes = 24u;

// Decoded DhDNA_ (OpenShoresMain src/lib/data/biology/dhdna.h:154-232).
// Field names match OpenShoresMain; decoding/encoding uses explicit byte-level bit extraction.
struct DhDna
{
    uint8_t Agility = 5;
    uint8_t Endurance = 6;
    uint8_t ArmPairs = 1;
    uint8_t BodyCarriage = 3;
    uint8_t WeaponType = 0;
    uint8_t ArmType = 0;            // 0=Limb, 1=Tentacle, 2..7=Wings
    uint8_t CalfLength = 16;
    uint8_t BottomSkinSubtype = 2;
    uint8_t CalfThickness = 18;
    uint8_t BottomSkinThickness = 0;
    uint8_t CrestSubtype = 0;
    uint8_t EarSize = 0;
    uint8_t EcologicalRole = 2;
    uint8_t BrainLocation = 0;
    uint8_t Heads = 0;              // 0=1 head, 1=2 heads
    uint8_t LivesInAir = 0;
    uint8_t LivesInWater = 0;
    uint8_t LivesOnLand = 1;
    uint8_t LivesUnderGround = 0;
    uint8_t WeaponAltLocation = 0;
    uint8_t EarType = 1;
    uint8_t ForeArmLength = 14;
    uint8_t EcologicalStrategy = 2;
    uint8_t EyeSize = 1;
    uint8_t HeadCrestSize = 1;
    uint8_t HornBranches = 0;
    uint8_t EyeType = 2;
    uint8_t ForeArmThickness = 16;
    uint8_t FightReflex = 7;
    uint8_t FlightReflex = 7;
    uint8_t FootLength = 24;
    uint8_t FootType = 2;
    uint8_t HandLength = 10;
    uint8_t HandType = 3;
    uint8_t HornSize = 0;
    uint8_t LegPairs = 1;
    uint8_t LegType = 1;
    uint8_t MouthSize = 1;
    uint8_t MouthType = 6;
    uint8_t OverallSize = 8;
    uint8_t NeckVertebrae = 1;
    uint8_t NoseSize = 1;
    uint8_t TailType = 0;
    uint8_t TailVertebrae = 0;
    uint8_t NoseType = 2;
    uint8_t ThighLength = 16;
    uint8_t SkinType = 2;           // 0=DryExo, 1=DryScales, 2=DrySkin, 3=Feathers, 4=Fur, 5=WetExo, 6=WetScales, 7=WetSkin
    uint8_t ThighThickness = 20;
    uint8_t Speed = 4;
    uint8_t Strength = 5;
    uint8_t TimeActive = 2;
    uint8_t TopSkinThickness = 0;
    uint8_t TorsoCrestSize = 0;
    uint8_t WeaponMode = 3;
    uint8_t TopSkinSubtype = 2;
    uint8_t TorsoSegmentLength = 14;
    uint8_t TorsoThickness = 22;
    uint8_t TorsoVertebrae = 2;
    uint8_t UpperArmLength = 20;
    uint8_t WeaponSize = 0;
    uint8_t UpperArmThickness = 20;
    uint8_t WingSubType = 0;
    uint8_t Unused1 = 0;

    static DhDna defaultHuman(int skinType = 2);
    // Parses raw 24-byte DhDNA_ or a .chr-wrapped buffer (0x11, ver, be32(24), [24 bytes]...).
    static bool fromBytes(const uint8_t* data, size_t len, DhDna* out);
    void encodeBytes(uint8_t out[kDnaBytes]) const;

    bool hasWings() const { return ArmPairs > 0 && ArmType > 1; }
    bool hasArms() const { return ArmPairs > (hasWings() ? 1u : 0u); }
    bool canFly() const { return LivesInAir != 0 && hasWings(); }
    int neckCount() const { return int(NeckVertebrae) + int(Heads); }
    bool bendsAtAnkle() const { return FootType != 4 && FootType != 6; }
    bool bendsAtWrist() const { return HandType != 4 && HandType != 6; }
    bool walksOnHands() const { return HandType != 3 && HandType != 6 && hasArms(); }
    bool isExoskeletal() const { return SkinType == 0 || SkinType == 5; }
    int armVertices() const;
    int waistVertex() const;
    // 0=Skin(2,7), 1=Exo(0,5), 2=Scales(1,6), 3=FurFeathers(3,4)
    int skinFamily() const;
};

struct Figure
{
    QVector<float> pos;      // 3 per corner, at rest: the back along +y, the front +z
    QVector<float> norm;     // 3
    QVector<float> uv;       // 2, v = 0 at the picture's bottom
    QVector<uint8_t> bone;   // 4
    QVector<float> weight;   // 4
    QVector<float> top;      // 1 = top skin, 0 = belly skin
    // Material slot: 1 body (skin+outfit or suit), 2 head/neck (bare skin or suit helmet),
    // 3 tail/tip (always bare skin), 4 wings (always Wings.png).
    QVector<float> slot;
    QVector<uint32_t> faces; // clockwise seen from outside, as the game draws
};

// Gives the piece of that name ("2Skull"), or false.
using Pieces = std::function<bool(const QString& name, Mesh3dsData* out)>;

bool build(const DhDna& dna, bool suit, const Pieces& pieces, Figure* out, QString* why = nullptr);
bool build(int skinType, bool suit, const Pieces& pieces, Figure* out, QString* why = nullptr);

// The bones of somebody standing with their feet at z = 0 and looking along +y, and where each of them turns.
void stand(const DhDna& dna, bool suit, float outBones[kBones * 12u], float outPivots[kBones * 3u]);
void stand(bool suit, float outBones[kBones * 12u], float outPivots[kBones * 3u]);
Actors::MorphologyInfo morphology(const DhDna& dna, bool suit);
Actors::MorphologyInfo morphology(bool suit);

// Skin, exoskeleton, scales, fur and feathers (the 4 columns of an outfit's picture) to the game's kind of skin.
int skinTypeOfFamily(int family);

// Corners nearer to one another than `cell` become one, per bone, material slot, and part of the picture.
void coarser(const Figure& full, float cell, Figure* out);
// A few dozen triangles for somebody far away: a box per long bone, as large as the figure is there.
void farFigure(const Figure& full, Figure* out);

} // namespace body
} // namespace draw
