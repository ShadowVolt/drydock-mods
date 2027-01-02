// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE).
// Places are of OpenShoresMain: a bare ":n" is src/lib/data/biology/dpbody.cpp, "au3" src/lib/data/designs/au3dsglsl.cpp.
//
// Vertices are looked up in their groups by place, exactly, as in the game: a group read before a piece was stretched
// doesn't find the vertices after it, and the joining of pieces relies on that.
#include "draw/body.h"

#include <QSet>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <map>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace draw {
namespace body {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr float kPiF = 3.14159265358979323846f;
constexpr float kHalfPiF = 1.57079632679489661923f;
constexpr float kQuarterPiF = 0.78539816339744830962f;
constexpr float kDegF = kPiF / 180.0f;
constexpr double kFuzz = 0.00001;

constexpr uint8_t kChrFileType = 0x11u;
constexpr uint8_t kWingButterfly = 2u;
constexpr uint8_t kWingDragonfly = 3u;
constexpr uint8_t kWingFairy = 4u;
constexpr uint8_t kWingFeathered = 5u;
constexpr uint8_t kWingLeathery = 6u;

constexpr uint32_t kHeadBones[2] = {7u, 12u};
constexpr uint32_t kNeck0 = 8u;
constexpr uint32_t kNeck1 = 13u;
constexpr uint32_t kTail0 = 17u;
constexpr uint32_t kArms0 = 23u;
constexpr uint32_t kLegs0 = 41u;
constexpr float kNecksApartRad = 40.0f * kDegF;

// DpBody::SizeFactor (dpbody.cpp:10220-10253).
constexpr float kSizeFactors[32] = {
    0.312228f, 0.362515f, 0.41136f,  0.459014f, 0.505703f, 0.55164f,  0.597023f, 0.642042f,
    0.68688f,  0.731718f, 0.776737f, 0.82212f,  0.868057f, 0.914746f, 0.9624f,   1.01124f,
    1.06153f,  1.11354f,  1.16757f,  1.22399f,  1.28319f,  1.34564f,  1.41189f,  1.4826f,
    1.55853f,  1.64065f,  1.7301f,   1.82833f,  1.93716f,  2.05891f,  2.19663f,  2.35435f,
};

struct PieceMetrics
{
    float feet[8][2]; // [ahead, down]
    float hands[8];   // ahead
    float eye[2];     // [ahead, up]
};

// Measured from OpenShoresMain resources/bodies/shards/<0k>/data (matches drydock-public preview/figure.rs:36-77).
constexpr PieceMetrics kPieces[8] = {
    {{{0.474281f, 0.367023f}, {1.211567f, 0.161667f}, {0.616705f, 0.527003f}, {0.855472f, 0.238309f},
      {0.644448f, 0.067007f}, {0.563476f, 0.34165f},  {0.647308f, 0.085787f}, {0.560364f, 0.359519f}},
     {0.997775f, 0.854197f, 0.616705f, 0.856199f, 0.644448f, 0.563476f, 1.486838f, 0.762337f},
     {0.377791f, 0.537436f}},
    {{{1.063297f, 0.317048f}, {1.211567f, 0.161667f}, {0.598883f, 0.351331f}, {0.805777f, 0.235141f},
      {0.426294f, 0.197499f}, {0.563476f, 0.34165f},  {0.554587f, 0.177902f}, {0.560364f, 0.359519f}},
     {0.997775f, 0.854197f, 0.871532f, 0.850254f, 0.426294f, 0.563476f, 1.486838f, 0.762337f},
     {1.377009f, 0.537245f}},
    {{{1.063297f, 0.317048f}, {1.268212f, 0.300191f}, {0.598883f, 0.351331f}, {0.805777f, 0.235141f},
      {0.426294f, 0.197499f}, {0.563476f, 0.34165f},  {0.554587f, 0.177902f}, {0.560364f, 0.359519f}},
     {0.997775f, 1.297521f, 0.871532f, 0.850254f, 0.426294f, 0.563476f, 1.486838f, 0.762337f},
     {0.521225f, 0.434302f}},
    {{{0.598883f, 0.351331f}, {1.211567f, 0.161667f}, {1.063297f, 0.317048f}, {0.805777f, 0.235141f},
      {0.426294f, 0.197499f}, {0.563476f, 0.34165f},  {0.554587f, 0.177902f}, {0.826349f, 0.317048f}},
     {0.997775f, 0.854197f, 0.871532f, 0.850254f, 0.426294f, 0.563476f, 1.486838f, 0.887275f},
     {1.039698f, 0.518881f}},
    {{{0.563476f, 0.34165f},  {1.211567f, 0.161667f}, {0.765303f, 0.471905f}, {0.805777f, 0.235141f},
      {0.426294f, 0.197499f}, {0.598883f, 0.351331f}, {0.554587f, 0.177902f}, {0.826349f, 0.317048f}},
     {0.563476f, 0.854197f, 0.871532f, 0.850254f, 0.426294f, 0.926298f, 1.486838f, 0.887605f},
     {0.828347f, 0.419512f}},
    {{{0.679645f, 0.579704f}, {1.211567f, 0.161667f}, {0.661427f, 0.511845f}, {0.855472f, 0.238309f},
      {0.806177f, 0.083823f}, {0.563476f, 0.34165f},  {0.647308f, 0.085787f}, {0.560364f, 0.359519f}},
     {0.997775f, 0.854197f, 0.616705f, 1.486838f, 0.426294f, 0.563476f, 0.893633f, 0.856199f},
     {0.979993f, 0.572382f}},
    {{{1.09687f, 0.176355f},  {1.268212f, 0.300191f}, {1.063297f, 0.317048f}, {0.805777f, 0.235141f},
      {0.64728f, 0.181498f},  {0.670647f, 0.424496f}, {0.554587f, 0.177902f}, {0.826349f, 0.317048f}},
     {0.997775f, 1.297521f, 0.854197f, 0.850254f, 0.426294f, 0.887605f, 1.486838f, 0.762337f},
     {0.657104f, 0.725875f}},
    {{{1.063297f, 0.317048f}, {1.268212f, 0.300191f}, {1.211567f, 0.161667f}, {0.805777f, 0.235141f},
      {0.644448f, 0.067007f}, {0.670647f, 0.424496f}, {0.554587f, 0.177902f}, {0.826349f, 0.317048f}},
     {0.997775f, 1.297521f, 0.854197f, 0.850254f, 0.644448f, 0.887605f, 1.486838f, 0.762337f},
     {0.929212f, 0.588996f}},
};
constexpr float kSuitFeet[2][2] = {{0.644448f, 0.134015f}, {0.741703f, 0.477273f}};
constexpr float kSuitHand = 0.474857f;

inline float lengthF(int n) { return float(n) / 16.0f + 0.5f; }
inline float thicknessF(int n) { return (float(n) / 16.0f + 1.0f) * 0.25f; }
inline float torsoThickF(const DhDna& d, float seg)
{
    return seg / 3.0f + float(d.TorsoThickness) / 16.0f * 0.25f * seg;
}

inline uint8_t getBits(const uint8_t* b, size_t byte, unsigned from, unsigned count)
{
    return uint8_t((b[byte] >> from) & ((1u << count) - 1u));
}

inline void putBits(uint8_t* b, size_t byte, unsigned from, unsigned count, uint8_t val)
{
    const uint8_t mask = uint8_t((1u << count) - 1u);
    b[byte] = uint8_t((b[byte] & ~(mask << from)) | ((val & mask) << from));
}

using Vec3 = std::array<double, 3>;
using Vec3f = std::array<float, 3>;

struct Place
{
    uint32_t v[3];
    bool operator==(const Place& o) const { return v[0] == o.v[0] && v[1] == o.v[1] && v[2] == o.v[2]; }
};
struct PlaceHash
{
    size_t operator()(const Place& p) const
    {
        size_t h = 1469598103934665603ull;
        for (uint32_t x : p.v)
            h = (h ^ x) * 1099511628211ull;
        return h;
    }
};
using Points = std::unordered_map<Place, float, PlaceHash>;

Place place(const Vec3f& p)
{
    Place out;
    for (int i = 0; i < 3; ++i) {
        const float x = p[i] + 0.f; // -0 is 0
        std::memcpy(&out.v[i], &x, 4);
    }
    return out;
}
Vec3f at(const Place& p)
{
    Vec3f out;
    std::memcpy(out.data(), p.v, 12);
    return out;
}
Vec3 wide(const Vec3f& p) { return {double(p[0]), double(p[1]), double(p[2])}; }
Vec3f narrow(const Vec3& p) { return {float(p[0]), float(p[1]), float(p[2])}; }
Vec3 add(const Vec3& a, const Vec3& b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
Vec3 sub(const Vec3& a, const Vec3& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
Vec3 scaled(const Vec3& a, double k) { return {a[0] * k, a[1] * k, a[2] * k}; }
double distance(const Vec3& a, const Vec3& b)
{
    const Vec3 d = sub(a, b);
    return std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
}
Vec3 grown(const Vec3& p, const Vec3& about, const Vec3& k)
{
    Vec3 out;
    for (size_t i = 0; i < 3; ++i)
        out[i] = k[i] == 1.0 ? p[i] : (p[i] - about[i]) * k[i] + about[i];
    return out;
}

// Body sizes computed from DhDna (OneTimeCalcs :1779-1906, matching figure.rs).
struct Sizes
{
    const DhDna& d;
    bool suit = false;
    float thigh = 0.f;
    float calf = 0.f;
    float upperArm = 0.f;
    float foreArm = 0.f;
    float segment = 0.f;
    float back = 0.f;
    float torsoThick = 0.f;
    float torsoWide = 0.f;
    float scale = 1.f;

    Sizes(const DhDna& dna, bool isSuit) : d(dna), suit(isSuit)
    {
        const float size = kSizeFactors[dna.OverallSize & 31u];
        segment = lengthF(dna.TorsoSegmentLength) * size;
        const float around = torsoThickF(dna, segment);
        thigh = float(double(lengthF(dna.ThighLength) * size) * 1.3);
        calf = float(double(lengthF(dna.CalfLength) * size) * 1.3);
        upperArm = lengthF(dna.UpperArmLength) * size;
        foreArm = lengthF(dna.ForeArmLength) * size;
        back = float(dna.waistVertex()) * segment;
        torsoThick = (dna.LivesOnLand && dna.LegPairs < 2) ? (around * 0.75f) : around;
        torsoWide = dna.LivesInWater ? (around * 0.75f) : around;
        scale = size / 0.84f;
    }

    std::array<float, 2> foot(bool isSuit) const
    {
        const float ahead = isSuit ? kSuitFeet[d.bendsAtAnkle() ? 1 : 0][0] : kPieces[d.SkinType & 7u].feet[d.FootType & 7u][0];
        const float down = isSuit ? kSuitFeet[d.bendsAtAnkle() ? 1 : 0][1] : kPieces[d.SkinType & 7u].feet[d.FootType & 7u][1];
        const float thick = scale * (thicknessF(d.CalfThickness) / 0.5f * (lengthF(d.CalfLength) / 1.5f));
        return {ahead * thick * (lengthF(d.FootLength) / 4.0f / 0.5f), down * thick};
    }

    float hand(bool isSuit) const
    {
        const float ahead = isSuit ? kSuitHand : kPieces[d.SkinType & 7u].hands[d.HandType & 7u];
        const float thick = scale * (thicknessF(d.ForeArmThickness) / 0.5f * (lengthF(d.ForeArmLength) / 1.5f));
        return ahead * thick * (lengthF(d.HandLength) / 4.0f / 0.5f);
    }

    float standing(bool toSole) const
    {
        float least = torsoThick / 2.0f;
        if (d.LegPairs == 0)
            return least;
        const auto ft = foot(suit);
        const float leg = thigh + calf;
        float high = 0.f;
        if (d.bendsAtAnkle()) {
            const float sole = toSole ? ft[1] : 0.0f;
            least -= sole;
            switch (d.BodyCarriage & 3u) {
            case 0: high = sole + leg * 0.1f + ft[0]; break;
            case 1: high = sole + leg * 0.4f + ft[0]; break;
            case 2: high = sole + leg * 0.6f; break;
            default: high = sole + leg * 0.99f; break;
            }
        } else {
            constexpr float kCarr[4] = {0.1f, 0.4f, 0.6f, 0.9f};
            high = (leg + ft[0]) * kCarr[d.BodyCarriage & 3u];
        }
        return std::max(high, least);
    }

    float leanOnHands(float mid) const
    {
        if (!d.walksOnHands())
            return 0.0f;
        if (d.TorsoVertebrae == 0 || d.waistVertex() == 0)
            return kHalfPiF;
        float shoulder = upperArm + foreArm;
        if (!d.bendsAtWrist())
            shoulder += hand(suit);
        shoulder *= 0.95f;
        const float up = shoulder - mid;
        if (mid - back > shoulder || std::fabs(up) >= back)
            return 0.0f;
        return std::asin(std::clamp(up / back, -1.0f, 1.0f));
    }

    float backUpStand() const
    {
        if (d.waistVertex() == 0)
            return 0.0f;
        const float onHands = leanOnHands(standing(false));
        return onHands != 0.0f ? onHands : (kHalfPiF - 5.0f * kDegF);
    }
};

struct Limb
{
    uint32_t bones[3] = {};
    Vec3 joints[3] = {};
    bool left = true;
    int pair = 0;
    bool wing = false;
};

struct Rest
{
    int back = 0;
    int waist = 0;
    int heads = 1;
    int neck = 0;
    Vec3 footOfNeck{};
    Vec3 head{};
    bool hasTail = false;
    Vec3 tailRoot{};
    int tailCount = 0;
    std::vector<Limb> arms;
    std::vector<Limb> legs;
};

Limb makeLimb(uint32_t first, int pair, bool left, bool wing, const Vec3& root, double upper, double lower)
{
    const uint32_t end = first + uint32_t(pair) * 6u + (left ? 0u : 3u);
    const Vec3 mid = add(root, {0.0, upper, 0.0});
    Limb l;
    l.bones[0] = end + 2u;
    l.bones[1] = end + 1u;
    l.bones[2] = end;
    l.joints[0] = root;
    l.joints[1] = mid;
    l.joints[2] = add(mid, {0.0, lower, 0.0});
    l.left = left;
    l.pair = pair;
    l.wing = wing;
    return l;
}

std::pair<int, int> limbVertices(const DhDna& d)
{
    const int arms = int(d.ArmPairs);
    const int legs = int(d.LegPairs);
    const int all = int(d.TorsoVertebrae) + 1;
    if (all == 1)
        return {std::min(arms, 1), std::min(legs, 1)};
    int forArms = legs > 0 ? std::clamp(all * arms / (arms + legs), 1, all - 1) : all;
    forArms = std::min(forArms, arms);
    const int forLegs = std::min(std::max(all - forArms, 1), legs);
    return {forArms, forLegs};
}

Rest restOf(const Sizes& s)
{
    const DhDna& d = s.d;
    const double seg = double(s.segment);
    const int back = int(d.TorsoVertebrae);
    const int waist = d.waistVertex();
    const double wideVal = double(s.torsoWide);
    const double below = double(back - std::min(waist, back));
    const auto across = [&](double x) { return back == 0 ? (x / 3.0) : x; };
    const int armVerts = limbVertices(d).first;

    Rest r;
    r.back = back;
    r.waist = waist;
    r.heads = int(d.Heads) + 1;
    r.neck = d.neckCount();
    r.footOfNeck = {0.0, seg * double(waist), 0.0};
    const double shortLen = seg / 2.5;
    r.head = add(r.footOfNeck, {0.0, r.neck == 0 ? 0.0 : (shortLen * double(r.neck) - shortLen / 4.0), 0.0});
    if (d.TailType != 0) {
        r.hasTail = true;
        r.tailRoot = {0.0, -seg * below, 0.0};
        r.tailCount = std::max(int(d.TailVertebrae) * 2, 1);
    }

    for (int pair = 0; pair < int(d.ArmPairs); ++pair) {
        const bool wing = d.hasWings() && (pair + 1 == int(d.ArmPairs));
        for (int sideIdx = 0; sideIdx < 2; ++sideIdx) {
            const bool left = (sideIdx == 0);
            const double side = left ? -1.0 : 1.0;
            Vec3 root{};
            double longer = 1.0;
            if (wing) {
                const double y = seg * double(waist) - (back == 0 ? 0.0 : seg / 2.0);
                root = {side * across(wideVal / 4.0), y, across(double(s.torsoThick) / 2.0)};
                longer = 1.5;
            } else {
                const double thick = double(thicknessF(d.UpperArmThickness) * (s.upperArm * 0.5f));
                const int down = pair % std::max(armVerts, 1);
                root = {side * across(wideVal / 2.0 * 1.25 + thick / 3.0), seg * double(waist - down), 0.0};
            }
            r.arms.push_back(makeLimb(kArms0, pair, left, wing, root, double(s.upperArm) * longer, double(s.foreArm) * longer));
        }
    }

    for (int pair = 0; pair < int(d.LegPairs); ++pair) {
        double y = 0.0;
        if (pair == 1)
            y = -seg * below;
        else if (pair >= 2)
            y = -seg * std::floor(below / 2.0);
        const double thick = double(thicknessF(d.ThighThickness) * (s.thigh * 0.5f)) / 2.0;
        double hip = wideVal / 2.0;
        if (hip > thick)
            hip -= thick / 2.0;
        hip = across(std::max(hip, thick));
        for (int sideIdx = 0; sideIdx < 2; ++sideIdx) {
            const bool left = (sideIdx == 0);
            r.legs.push_back(makeLimb(kLegs0, pair, left, false, {left ? -hip : hip, y, 0.0}, double(s.thigh), double(s.calf)));
        }
    }
    return r;
}

// ---------- Rest-frame standing bone solver (ported from bones.rs) ----------

using At = std::array<double, 12>;
constexpr At kAtRest = {1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0};

enum class Axis { X, Y, Z };

Vec3 mulAt(const At& m, const Vec3& p)
{
    return {
        m[0] * p[0] + m[1] * p[1] + m[2] * p[2] + m[3],
        m[4] * p[0] + m[5] * p[1] + m[6] * p[2] + m[7],
        m[8] * p[0] + m[9] * p[1] + m[10] * p[2] + m[11],
    };
}
void moveAt(At& m, const Vec3& by)
{
    m[3] += by[0];
    m[7] += by[1];
    m[11] += by[2];
}
void turnAt(At& m, const Vec3& about, Axis axis, float a)
{
    if (a == 0.0f)
        return;
    const int i = (axis == Axis::X) ? 1 : (axis == Axis::Y ? 2 : 0);
    const int j = (axis == Axis::X) ? 2 : (axis == Axis::Y ? 0 : 1);
    const double c = std::cos(double(a));
    const double sn = std::sin(double(a));
    m[i * 4 + 3] -= about[size_t(i)];
    m[j * 4 + 3] -= about[size_t(j)];
    for (int k = 0; k < 4; ++k) {
        const double x = m[i * 4 + k];
        const double y = m[j * 4 + k];
        m[i * 4 + k] = x * c - y * sn;
        m[j * 4 + k] = x * sn + y * c;
    }
    m[i * 4 + 3] += about[size_t(i)];
    m[j * 4 + 3] += about[size_t(j)];
}

inline float acosfClamp(float x)
{
    return std::isnan(x) ? 0.0f : std::acos(std::clamp(x, -1.0f, 1.0f));
}
inline float asinfClamp(float x)
{
    return std::isnan(x) ? 0.0f : std::asin(std::clamp(x, -1.0f, 1.0f));
}
inline float lawCosAngle(float a, float b, float c)
{
    return acosfClamp((c * c - a * a - b * b) / (-2.0f * a * b));
}
inline std::pair<float, float> toToe(float calf, float foot)
{
    const float a = std::atan(foot / calf);
    return {calf / std::cos(a), a};
}
inline Vec3 tailJoint(const Vec3& root, double step, int k)
{
    return {root[0], root[1] - step * double(k), root[2]};
}
bool tailBendsAside(const DhDna& d)
{
    switch (d.SkinType) {
    case 0: case 5: return d.TailType == 2;
    case 1: return d.TailType == 1;
    case 3: case 7: return d.TailType == 3;
    default: return d.TailType != 2;
    }
}
bool tailBendsUp(const DhDna& d)
{
    switch (d.SkinType) {
    case 0: case 5: return d.TailType != 2;
    case 6: return d.TailType != 1;
    case 7: return d.TailType != 3;
    default: return true;
    }
}

std::array<float, 5> bonedWingStand(uint8_t armType)
{
    const bool feathers = (armType == kWingFeathered);
    const float spread = feathers ? -90.0f : (40.0f - 180.0f);
    if (feathers)
        return {80.0f * kDegF, -125.0f * kDegF, -30.0f * kDegF, 20.0f * kDegF, spread * kDegF};
    return {80.0f * kDegF, -115.0f * kDegF, -45.0f * kDegF, 10.0f * kDegF, spread * kDegF};
}

std::array<std::array<float, 3>, 2> lobeWingStand(uint8_t armType, bool left)
{
    const float lifted = left ? 0.5f : 1.0f;
    switch (armType) {
    case kWingButterfly: return {{{45.0f, 0.0f, -176.0f}, {-30.0f, 0.0f, -173.0f}}};
    case kWingDragonfly: return {{{0.0f, 0.0f, -97.0f}, {-10.0f, 0.0f, -94.0f}}};
    case kWingFairy:     return {{{60.0f, 0.0f, -137.0f}, {5.0f, 0.0f, -134.0f}}};
    default:             return {{{-75.0f, -3.0f * lifted, -90.0f}, {-80.0f, -lifted, -90.0f}}};
    }
}

// ---------- Mesh pieces, vertex groups, joining ----------

enum class Kind { ScalePoint, Middle, Upper, Lower, Belly, JoinsUp, JoinsDown, Torso, Hand, Foot, Neck, Tail, Head, Long };

// Au3dsGLSLVGroup::LoadChunk, au3:683-820.
Kind kindOf(const QString& name)
{
    const auto has = [&](const char* s) { return name.contains(QLatin1String(s)); };
    if (has("ScalePt")) return Kind::ScalePoint;
    if (has("MidPt")) return Kind::Middle;
    if (name == QLatin1String("Top")) return Kind::Upper;
    if (name == QLatin1String("Bottom")) return Kind::Lower;
    if (has("BottomSkin")) return Kind::Belly;
    if (name == QLatin1String("TopConnect")) return Kind::JoinsUp;
    if (name == QLatin1String("BottomConnect")) return Kind::JoinsDown;
    if (has("Torso")) return Kind::Torso;
    if (has("Hand")) return Kind::Hand;
    if (has("Foot")) return Kind::Foot;
    if (has("Neck")) return Kind::Neck;
    if (has("Tail")) return Kind::Tail;
    if (has("Head")) return Kind::Head;
    return Kind::Long;
}

// IsBone, au3:3170-3272: all 3 arm pairs, 3 leg pairs, 2 heads, tail, torso.
bool isBone(const QString& name, int bone)
{
    const auto has = [&](const char* s) { return name.contains(QLatin1String(s)); };
    const auto inLimb = [&](int first) {
        const int side = has("Left") ? 0 : 3;
        for (int pair = 0; pair < 3; ++pair)
            if (bone == first + 6 * pair + side) return true;
        return false;
    };
    if (has("Torso")) return bone >= 0 && bone < 7;
    if (has("Head")) return bone == 7 || bone == 12;
    if (has("Tail")) return bone >= 17 && bone < 23;
    if (has("Hand")) return inLimb(23);
    if (has("ForeArm")) return inLimb(24);
    if (has("UpperArm")) return inLimb(25);
    if (has("Foot")) return inLimb(41);
    if (has("Calf")) return inLimb(42);
    if (has("Thigh")) return inLimb(43);
    return false;
}

int tailBone(const QString& name)
{
    for (int k = 0; k < 6; ++k)
        if (name == QStringLiteral("Tail%1").arg(k)) return int(kTail0) + k;
    return int(kTail0);
}

int neckBone(const QString& name)
{
    for (int k = 0; k < 4; ++k) {
        if (name == QStringLiteral("Neck0%1").arg(k)) return int(kNeck0) + k;
        if (name == QStringLiteral("Neck1%1").arg(k)) return int(kNeck1) + k;
    }
    return 0;
}

struct Group
{
    Kind kind = Kind::ScalePoint;
    QString name;
    Points points;
    Vec3 about{};
};

struct Vertex
{
    Vec3f at{};
    float uv[2] = {0.f, 0.f};
    uint8_t bone[4] = {0, 0, 0, 0};
    float weight[4] = {0.f, 0.f, 0.f, 0.f};
};

struct Face
{
    uint32_t at[3] = {0, 0, 0};
    Vec3f normal[3] = {};
};

// How a piece is stretched, where it is set and on what it hangs (Au3dsGLSLModelDefinition).
struct Fit
{
    double overall = 1.0;
    double upper[2] = {1.0, 1.0}; // along the body and across it
    double lower[2] = {1.0, 1.0};
    double wingHand = 1.0;
    Vec3 at{};
    int bones[3] = {0, 0, 0};
};

struct Object
{
    bool twoSided = false;
    std::vector<Vertex> vertices;
    std::vector<Face> faces;
    std::vector<Group> groups;
    Vec3 connect{};
    Vec3 middle{};
    Vec3 wingHand{};
    Fit fit;
    bool stretched = false;

    const Group* first(Kind kind) const
    {
        for (const Group& g : groups)
            if (g.kind == kind) return &g;
        return nullptr;
    }

    // AverageWeights, au3:2979-3168.
    void weigh()
    {
        const int before = fit.bones[0], own = fit.bones[1], next = fit.bones[2];
        std::vector<const Group*> bones;
        for (const Group& g : groups)
            if (g.kind >= Kind::Torso) bones.push_back(&g);
        if (bones.empty())
            return;
        const auto on = [&](Kind kind, const Place& p) {
            for (const Group& g : groups)
                if (g.kind == kind && g.points.count(p)) return true;
            return false;
        };
        for (Vertex& v : vertices) {
            const Place p = place(v.at);
            const bool up = on(Kind::JoinsUp, p), down = on(Kind::JoinsDown, p);
            float weight[4] = {0.f, 0.f, 0.f, 0.f};
            int bone[4] = {0, 0, 0, 0};
            double all = 0.0;
            int count = 0;
            for (const Group* g : bones) {
                if (count > 3)
                    break;
                const auto it = g->points.find(p);
                if (it == g->points.end())
                    continue;
                const float w = it->second;
                if (g->kind == Kind::Neck || g->kind == Kind::Tail) {
                    weight[count] = w;
                    bone[count] = (g->kind == Kind::Tail) ? tailBone(g->name) : neckBone(g->name);
                    if ((count == 1 || count == 2) && bone[count] < bone[count - 1]) {
                        std::swap(weight[count], weight[count - 1]);
                        std::swap(bone[count], bone[count - 1]);
                    }
                    all += double(weight[count]);
                    ++count;
                    continue;
                }
                int k = -1;
                if (g->kind == Kind::Torso) {
                    if (isBone(g->name, own)) k = 1;
                } else {
                    for (int i = 0; i < 3 && k < 0; ++i)
                        if (isBone(g->name, fit.bones[i])) k = i;
                }
                if (k < 0)
                    continue;
                if (up || down) {
                    const int two[3] = {up ? before : own, up ? before : own, up ? own : next};
                    for (int i = 0; i < 3; ++i) {
                        weight[i] = w;
                        bone[i] = two[i];
                        all += double(w);
                    }
                } else {
                    weight[k] = w;
                    bone[k] = fit.bones[k];
                    all += double(w);
                    ++count;
                }
            }
            for (int i = 0; i < 4; ++i) {
                v.weight[i] = all > 0.0 ? float(double(weight[i]) / all) : 0.f;
                v.bone[i] = uint8_t(bone[i]);
            }
        }
    }

    // ApplyScaleFactor, au3:2586-2977 (matching skin3.rs including wings & tails).
    Vec3 stretch(const Vec3f& from) const
    {
        const double length = fit.upper[0], thick = fit.upper[1], lowLong = fit.lower[0], lowThick = fit.lower[1];
        const Place key = place(from);
        bool found = false, isWing = false, isWingHand = false, middleOne = false;
        bool hasUpper = false, hasLower = false, hasEnd = false;
        Vec3 upperAt{}, lowerAt{}, endAt{};
        Kind end = Kind::Long;
        for (const Group& g : groups) {
            if (!g.points.count(key))
                continue;
            found = true;
            if (g.name.contains(QLatin1String("Wing")))
                isWing = true;
            switch (g.kind) {
            case Kind::Middle: middleOne = true; break;
            case Kind::Upper: hasUpper = true; upperAt = g.about; break;
            case Kind::Lower: hasLower = true; lowerAt = g.about; break;
            case Kind::Torso: case Kind::Hand: case Kind::Foot: case Kind::Neck: case Kind::Tail: case Kind::Head:
                if (g.kind == Kind::Hand && g.name.contains(QLatin1String("Wing")))
                    isWingHand = true;
                hasEnd = true;
                end = g.kind;
                endAt = g.about;
                break;
            default: break;
            }
        }
        Vec3 p = scaled(wide(from), fit.overall);
        Vec3 joint = scaled(connect, fit.overall);
        if (!found)
            return add(p, sub(fit.at, joint));
        Vec3 mid = scaled(middle, fit.overall);
        const auto along = [](double k) { return Vec3{1.0, k, 1.0}; };
        const auto across = [](double k) { return Vec3{k, 1.0, k}; };
        const double both = (thick + lowThick) / 2.0;
        if (hasEnd) {
            const auto by = [&](const Vec3& k) {
                p = grown(p, endAt, k);
                joint = grown(joint, endAt, k);
            };
            if (end == Kind::Tail || end == Kind::Neck) {
                by(across(lowThick));
                by(along(lowLong));
            } else if (end == Kind::Head) {
                by(Vec3{lowThick, lowThick, lowThick});
            } else if (end == Kind::Torso) {
                by(across(thick));
                by(along(length));
            } else if (end == Kind::Hand && isWingHand) {
                const Vec3 moved = grown(mid, upperAt, along(length));
                p = add(p, sub(moved, mid));
                mid = moved;
                by(across(lowThick));
                p = grown(p, lowerAt, along(lowLong));
                p = add(p, sub(mid, grown(mid, lowerAt, along(lowLong))));
                const Vec3 handPt = scaled(wingHand, fit.overall);
                p = grown(p, endAt, along(fit.wingHand));
                p = add(p, sub(handPt, grown(handPt, endAt, along(fit.wingHand))));
            } else {
                by(Vec3{lowThick, lowThick, lowThick});
                by(along(lowLong));
            }
        } else if (hasUpper) {
            p = middleOne ? grown(p, mid, across(both)) : grown(p, upperAt, across((lowThick > thick && !isWing) ? both : thick));
            p = grown(p, upperAt, along(length));
        } else if (hasLower) {
            if (!isWing) {
                const Vec3 moved = grown(mid, upperAt, along(length));
                p = add(p, sub(moved, mid));
                mid = moved;
            }
            p = middleOne ? grown(p, mid, across(both)) : grown(p, lowerAt, across((thick > lowThick && !isWing) ? both : lowThick));
            p = grown(p, lowerAt, along(lowLong));
            p = add(p, sub(mid, grown(mid, lowerAt, along(lowLong))));
        }
        if ((!hasEnd && !isWing) || (isWing && hasUpper))
            joint = grown(joint, upperAt, along(length));
        return add(p, sub(fit.at, joint));
    }

    void settleGroups(std::initializer_list<Kind> kinds)
    {
        for (Group& g : groups) {
            if (std::find(kinds.begin(), kinds.end(), g.kind) == kinds.end())
                continue;
            Points moved;
            for (const auto& p : g.points)
                moved[place(narrow(stretch(at(p.first))))] = p.second;
            g.points = std::move(moved);
        }
    }
    void settle(std::initializer_list<Kind> kinds)
    {
        if (stretched)
            return;
        for (Vertex& v : vertices)
            v.at = narrow(stretch(v.at));
        settleGroups(kinds);
        stretched = true;
    }
};

using Hashed = std::tuple<uint32_t, uint32_t, uint32_t, uint32_t>;
Hashed hashed(const Vertex& v)
{
    const Place p = place(v.at);
    return Hashed{p.v[0], p.v[1], p.v[2], uint32_t(int64_t(v.uv[0] + v.uv[1]))};
}

struct Edge
{
    QSet<uint32_t> seen;
    std::unordered_map<uint32_t, uint32_t> standsFor;

    void add(uint32_t vertex, uint32_t stands)
    {
        seen.insert(vertex);
        standsFor.emplace(vertex, stands);
    }
    void close(Object& to, const std::vector<Face>& faces, const std::vector<uint32_t>& now) const
    {
        std::map<Hashed, Vec3f> normals;
        for (const Face& f : faces) {
            Face moved = f;
            for (int k = 0; k < 3; ++k) {
                moved.at[k] = now[f.at[k]];
                const auto it = standsFor.find(moved.at[k]);
                if (it != standsFor.end() && seen.contains(moved.at[k]))
                    normals.emplace(hashed(to.vertices[it->second]), f.normal[k]);
            }
            to.faces.push_back(moved);
        }
        for (Face& f : to.faces) {
            for (int k = 0; k < 3; ++k) {
                if (!seen.contains(f.at[k]))
                    continue;
                const auto it = normals.find(hashed(to.vertices[f.at[k]]));
                if (it != normals.end())
                    f.normal[k] = it->second;
            }
        }
    }
};

void joinSegment(Object& to, Object& from, double fuzz)
{
    bool known = !to.stretched;
    to.settle({Kind::JoinsDown, Kind::Belly});
    const Group* const up = from.first(Kind::JoinsUp);
    const Group* const down = to.first(Kind::JoinsDown);
    Edge edge;
    std::vector<uint32_t> now;
    for (const Vertex& source : from.vertices) {
        Vertex v = source;
        const bool joins = up && up->points.count(place(v.at));
        v.at = narrow(from.stretch(v.at));
        bool meets = false;
        uint32_t stands = 0;
        if (joins) {
            for (uint32_t n = 0; n < to.vertices.size(); ++n) {
                if (!(distance(wide(to.vertices[n].at), wide(v.at)) < fuzz))
                    continue;
                v.at = to.vertices[n].at;
                known |= down != nullptr;
                if (down && down->points.count(place(v.at))) {
                    edge.seen.insert(n);
                    meets = true;
                    stands = n;
                }
                break;
            }
        } else {
            meets = known && down && down->points.count(place(v.at));
        }
        const uint32_t n = uint32_t(to.vertices.size());
        to.vertices.push_back(v);
        if (joins || meets)
            edge.add(n, stands);
        now.push_back(n);
    }
    edge.close(to, from.faces, now);

    // Replace JoinsDown and union Belly groups so multi-segment torsos stay seamless.
    from.settleGroups({Kind::JoinsDown, Kind::Belly});
    for (Group& g : to.groups) {
        for (const Group& other : from.groups) {
            if (other.kind != g.kind)
                continue;
            if (g.kind == Kind::JoinsDown)
                g.points = other.points;
            else if (g.kind == Kind::Belly)
                g.points.insert(other.points.begin(), other.points.end());
        }
    }
}

void joinFace(Object& to, Object& from, double fuzz)
{
    to.settle({Kind::JoinsDown});
    from.connect = to.connect;
    const Group* const up = from.first(Kind::JoinsUp);
    const bool hasEdge = to.first(Kind::JoinsDown) != nullptr;
    Edge edge;
    std::vector<uint32_t> now;
    for (const Vertex& source : from.vertices) {
        Vertex v = source;
        const bool joins = up && up->points.count(place(v.at));
        v.at = narrow(from.stretch(v.at));
        const uint32_t n = uint32_t(to.vertices.size());
        if (joins) {
            uint32_t stands = n;
            for (uint32_t o = 0; o < to.vertices.size(); ++o) {
                const Vec3f other = to.vertices[o].at;
                bool close = true;
                for (size_t k = 0; k < 3; ++k)
                    close = close && std::fabs(double(other[k]) - double(v.at[k])) <= fuzz;
                if (!close)
                    continue;
                v.at = other;
                if (hasEdge) {
                    edge.seen.insert(o);
                    stands = o;
                    break;
                }
            }
            to.vertices.push_back(v);
            edge.add(n, stands);
            now.push_back(n);
            continue;
        }
        bool one = false;
        for (uint32_t o = 0; o < to.vertices.size(); ++o) {
            if (!(distance(wide(v.at), wide(to.vertices[o].at)) < fuzz))
                continue;
            if (to.vertices[o].uv[0] == v.uv[0] && to.vertices[o].uv[1] == v.uv[1]) {
                now.push_back(o);
                one = true;
            } else {
                v.at = to.vertices[o].at;
            }
            break;
        }
        if (one)
            continue;
        to.vertices.push_back(v);
        now.push_back(n);
    }
    edge.close(to, from.faces, now);
}

Object objectOf(const Mesh3dsObject& o, const Fit& fit)
{
    Object out;
    out.twoSided = o.name.contains(QLatin1String("TwoSided"));
    out.fit = fit;
    out.fit.at = wide(narrow(fit.at));
    const int n = o.positions.size() / 3;
    out.vertices.resize(size_t(n));
    for (int i = 0; i < n; ++i) {
        Vertex& v = out.vertices[size_t(i)];
        v.at = {o.positions[i * 3], o.positions[i * 3 + 1], o.positions[i * 3 + 2]};
        if (o.uvs.size() >= n * 2) {
            v.uv[0] = o.uvs[i * 2];
            v.uv[1] = o.uvs[i * 2 + 1];
        }
    }
    const int faces = o.indices.size() / 3;
    for (int f = 0; f < faces; ++f) {
        Face face;
        for (int k = 0; k < 3; ++k) {
            face.at[k] = o.indices[f * 3 + k];
            face.normal[k] = {o.normals[f * 9 + k * 3], o.normals[f * 9 + k * 3 + 1], o.normals[f * 9 + k * 3 + 2]};
        }
        out.faces.push_back(face);
    }
    for (const Mesh3dsGroup& g : o.groups) {
        const int count = g.points.size() / 3;
        const auto point = [&](int i) { return Vec3f{g.points[i * 3], g.points[i * 3 + 1], g.points[i * 3 + 2]}; };
        const Vec3 last = count ? wide(point(count - 1)) : Vec3{};
        if (!g.name.contains(QLatin1String("ScalePt"))) {
            if (g.name.contains(QLatin1String("ConnectPt"))) {
                out.connect = last;
                continue;
            }
            if (g.name == QLatin1String("HandWingPt")) {
                out.wingHand = last;
                continue;
            }
            if (g.name == QLatin1String("EyePosition"))
                continue;
        }
        Group made;
        made.kind = kindOf(g.name);
        made.name = g.name;
        const bool hasPlace = made.kind != Kind::Belly && made.kind != Kind::JoinsUp &&
                              made.kind != Kind::JoinsDown && made.kind != Kind::Long;
        int used = count > 1 ? count : 0;
        if (used && hasPlace) {
            --used;
            made.about = last;
        }
        for (int i = 0; i < used; ++i)
            made.points[place(point(i))] = g.weights[i];
        if (made.kind == Kind::Middle)
            out.middle = made.about;
        out.groups.push_back(std::move(made));
    }
    out.weigh();
    return out;
}

// TorsoSegment (:9943-10158, matching skin3.rs:857-916).
const char* segmentName(const DhDna& d, uint32_t k)
{
    enum class End { Plain, Arms, Legs };
    const uint32_t back = uint32_t(d.TorsoVertebrae);
    const uint32_t waist = uint32_t(d.waistVertex());
    uint32_t arms = uint32_t(d.armVertices());
    const uint32_t legs = (d.LegPairs > 0) ? std::min<uint32_t>(std::max<uint32_t>(back + 1u - arms, 1u), uint32_t(d.LegPairs)) : 0u;
    if (d.hasWings() && arms > 0u)
        --arms;
    const auto between = [&](uint32_t n) { return legs == 3u && n == ((back - waist) / 2u + waist); };
    const bool first = (k == 0u);
    const bool last = (k + 1u == back);
    const End upper = (k < arms) ? End::Arms : ((k >= waist && legs > 0u && (first || k == waist || between(k))) ? End::Legs : End::Plain);
    const uint32_t n = k + 1u;
    const End lower = (n < arms) ? End::Arms : ((n >= waist && legs > 0u && (n == waist || (last ? legs > 1u : between(n)))) ? End::Legs : End::Plain);

    if (first && upper == End::Plain && lower == End::Plain && last)
        return d.TailVertebrae > 0 ? "TopLimbToButt" : "NoLimbClosedToButt";
    if (first && upper == End::Plain && lower == End::Legs && last)
        return "NoLimbClosedToButt";
    if (first && upper == End::Plain && lower == End::Arms && last)
        return d.TailVertebrae > 0 ? "TopLimbToButt" : "NoLimbClosedToArmClosed";
    if (first && upper == End::Plain && lower == End::Arms && !last)
        return "NoLimbToArm";
    if (first && upper == End::Plain && lower == End::Plain && !last)
        return "NoLimbClosedToNoLimb";
    if (first && upper == End::Plain && lower == End::Legs && !last)
        return "TopLimbToLeg";

    if (first && upper == End::Arms && (lower == End::Plain || lower == End::Legs) && last)
        return "TopLimbToButt";
    if (first && upper == End::Arms && lower == End::Arms && last)
        return "TopToTop";
    if (first && upper == End::Arms && lower == End::Arms && !last)
        return "TopLimbToArm";
    if (first && upper == End::Arms && lower == End::Plain && !last)
        return "TopLimbToNoLimb";
    if (first && upper == End::Arms && lower == End::Legs && !last)
        return "TopLimbToLeg";

    if (first && upper == End::Legs && lower == End::Plain && last)
        return "LegToButt";
    if (first && upper == End::Legs && lower == End::Legs && last)
        return d.TailVertebrae > 0 ? "LegClosedToButt" : "NoLimbClosedToButt";
    if (first && upper == End::Legs && lower == End::Legs && !last)
        return "LegClosedToLeg";
    if (first && upper == End::Legs && lower == End::Plain && !last)
        return "LegClosedToNoLimb";

    if (!first && upper == End::Arms && (lower == End::Plain || lower == End::Legs) && last)
        return "ArmToButt";
    if (!first && upper == End::Arms && lower == End::Arms && last)
        return "ArmToArmClosed";
    if (!first && upper == End::Arms && lower == End::Arms && !last)
        return "ArmToArm";
    if (!first && upper == End::Arms && lower == End::Plain && !last)
        return "ArmToNoLimb";
    if (!first && upper == End::Arms && lower == End::Legs && !last)
        return "ArmToLeg";

    if (!first && upper == End::Plain && (lower == End::Plain || lower == End::Legs) && last)
        return "NoLimbToButt";
    if (!first && upper == End::Plain && lower == End::Arms && !last)
        return "NoLimbToArm";
    if (!first && upper == End::Plain && lower == End::Plain && !last)
        return "NoLimbToNoLimb";
    if (!first && upper == End::Plain && lower == End::Legs && !last)
        return "NoLimbToLeg";

    if (!first && upper == End::Legs && (lower == End::Plain || lower == End::Legs) && last)
        return "LegToButt";
    if (!first && upper == End::Legs && lower == End::Plain && !last)
        return "LegToNoLimb";
    if (!first && upper == End::Legs && lower == End::Legs && !last)
        return "LegToLeg";

    return "ModelMissing";
}

bool isKnownMissingPiece(const QString& name)
{
    return name.endsWith(QLatin1String("ModelMissing")) ||
           name.endsWith(QLatin1String("NoLimbToArm")) ||
           name.endsWith(QLatin1String("NoLimbClosedToArmClosed")) ||
           name.endsWith(QLatin1String("PALegClosedToLeg"));
}

int mainBone(const Figure& f, int v)
{
    int best = 0;
    for (int k = 1; k < 4; ++k)
        if (f.weight[v * 4 + k] > f.weight[v * 4 + best]) best = k;
    return f.bone[v * 4 + best];
}

void copyCorner(const Figure& from, int v, Figure* to)
{
    for (int k = 0; k < 3; ++k) {
        to->pos << from.pos[v * 3 + k];
        to->norm << from.norm[v * 3 + k];
    }
    to->uv << from.uv[v * 2] << from.uv[v * 2 + 1];
    for (int k = 0; k < 4; ++k) {
        to->bone << from.bone[v * 4 + k];
        to->weight << from.weight[v * 4 + k];
    }
    to->top << (v < from.top.size() ? from.top[v] : 1.f);
    to->slot << from.slot[v];
}

} // namespace

// ---------- DhDna ----------

DhDna DhDna::defaultHuman(int skinType)
{
    DhDna d;
    d.SkinType = uint8_t(std::clamp(skinType, 0, 7));
    return d;
}

bool DhDna::fromBytes(const uint8_t* data, size_t len, DhDna* out)
{
    if (!data || !out || len < kDnaBytes)
        return false;
    size_t off = 0;
    if (len >= 6u + kDnaBytes && data[0] == kChrFileType) {
        const uint32_t count = (uint32_t(data[2]) << 24) | (uint32_t(data[3]) << 16) |
                               (uint32_t(data[4]) << 8) | uint32_t(data[5]);
        if (count != kDnaBytes)
            return false;
        off = 6u;
    } else if (len != kDnaBytes && len != kDnaBytes + 2u) {
        return false;
    }
    const uint8_t* b = data + off;
    bool allZero = true;
    for (size_t i = 0; i < kDnaBytes; ++i)
        allZero = allZero && (b[i] == 0u);
    if (allZero)
        return false;

    DhDna d;
    d.Agility = getBits(b, 0, 0, 4);
    d.Endurance = getBits(b, 0, 4, 4);
    d.ArmPairs = getBits(b, 1, 0, 2);
    d.BodyCarriage = getBits(b, 1, 2, 2);
    d.WeaponType = getBits(b, 1, 4, 4);
    d.ArmType = getBits(b, 2, 0, 3);
    d.CalfLength = getBits(b, 2, 3, 5);
    d.BottomSkinSubtype = getBits(b, 3, 0, 3);
    d.CalfThickness = getBits(b, 3, 3, 5);
    d.BottomSkinThickness = getBits(b, 4, 0, 2);
    d.CrestSubtype = getBits(b, 4, 2, 2);
    d.EarSize = getBits(b, 4, 4, 2);
    d.EcologicalRole = getBits(b, 4, 6, 2);
    d.BrainLocation = getBits(b, 5, 0, 1);
    d.Heads = getBits(b, 5, 1, 1);
    d.LivesInAir = getBits(b, 5, 2, 1);
    d.LivesInWater = getBits(b, 5, 3, 1);
    d.LivesOnLand = getBits(b, 5, 4, 1);
    d.LivesUnderGround = getBits(b, 5, 5, 1);
    d.WeaponAltLocation = getBits(b, 5, 6, 1);
    d.EarType = getBits(b, 6, 0, 3);
    d.ForeArmLength = getBits(b, 6, 3, 5);
    d.EcologicalStrategy = getBits(b, 7, 0, 2);
    d.EyeSize = getBits(b, 7, 2, 2);
    d.HeadCrestSize = getBits(b, 7, 4, 2);
    d.HornBranches = getBits(b, 7, 6, 2);
    d.EyeType = getBits(b, 8, 0, 3);
    d.ForeArmThickness = getBits(b, 8, 3, 5);
    d.FightReflex = getBits(b, 9, 0, 4);
    d.FlightReflex = getBits(b, 9, 4, 4);
    d.FootLength = getBits(b, 10, 0, 5);
    d.FootType = getBits(b, 10, 5, 3);
    d.HandLength = getBits(b, 11, 0, 5);
    d.HandType = getBits(b, 11, 5, 3);
    d.HornSize = getBits(b, 12, 0, 2);
    d.LegPairs = getBits(b, 12, 2, 2);
    d.LegType = getBits(b, 12, 4, 2);
    d.MouthSize = getBits(b, 12, 6, 2);
    d.MouthType = getBits(b, 13, 0, 3);
    d.OverallSize = getBits(b, 13, 3, 5);
    d.NeckVertebrae = getBits(b, 14, 0, 2);
    d.NoseSize = getBits(b, 14, 2, 2);
    d.TailType = getBits(b, 14, 4, 2);
    d.TailVertebrae = getBits(b, 14, 6, 2);
    d.NoseType = getBits(b, 15, 0, 3);
    d.ThighLength = getBits(b, 15, 3, 5);
    d.SkinType = getBits(b, 16, 0, 3);
    d.ThighThickness = getBits(b, 16, 3, 5);
    d.Speed = getBits(b, 17, 0, 4);
    d.Strength = getBits(b, 17, 4, 4);
    d.TimeActive = getBits(b, 18, 0, 2);
    d.TopSkinThickness = getBits(b, 18, 2, 2);
    d.TorsoCrestSize = getBits(b, 18, 4, 2);
    d.WeaponMode = getBits(b, 18, 6, 2);
    d.TopSkinSubtype = getBits(b, 19, 0, 3);
    d.TorsoSegmentLength = getBits(b, 19, 3, 5);
    d.TorsoThickness = getBits(b, 20, 0, 5);
    d.TorsoVertebrae = getBits(b, 20, 5, 3);
    d.UpperArmLength = getBits(b, 21, 0, 5);
    d.WeaponSize = getBits(b, 21, 5, 3);
    d.UpperArmThickness = getBits(b, 22, 0, 5);
    d.WingSubType = getBits(b, 22, 5, 3);
    d.Unused1 = (b[23] == 0xD1u) ? 0xD1u : 0u;
    *out = d;
    return true;
}

void DhDna::encodeBytes(uint8_t out[kDnaBytes]) const
{
    std::memset(out, 0, kDnaBytes);
    putBits(out, 0, 0, 4, Agility);
    putBits(out, 0, 4, 4, Endurance);
    putBits(out, 1, 0, 2, ArmPairs);
    putBits(out, 1, 2, 2, BodyCarriage);
    putBits(out, 1, 4, 4, WeaponType);
    putBits(out, 2, 0, 3, ArmType);
    putBits(out, 2, 3, 5, CalfLength);
    putBits(out, 3, 0, 3, BottomSkinSubtype);
    putBits(out, 3, 3, 5, CalfThickness);
    putBits(out, 4, 0, 2, BottomSkinThickness);
    putBits(out, 4, 2, 2, CrestSubtype);
    putBits(out, 4, 4, 2, EarSize);
    putBits(out, 4, 6, 2, EcologicalRole);
    putBits(out, 5, 0, 1, BrainLocation);
    putBits(out, 5, 1, 1, Heads);
    putBits(out, 5, 2, 1, LivesInAir);
    putBits(out, 5, 3, 1, LivesInWater);
    putBits(out, 5, 4, 1, LivesOnLand);
    putBits(out, 5, 5, 1, LivesUnderGround);
    putBits(out, 5, 6, 1, WeaponAltLocation);
    putBits(out, 6, 0, 3, EarType);
    putBits(out, 6, 3, 5, ForeArmLength);
    putBits(out, 7, 0, 2, EcologicalStrategy);
    putBits(out, 7, 2, 2, EyeSize);
    putBits(out, 7, 4, 2, HeadCrestSize);
    putBits(out, 7, 6, 2, HornBranches);
    putBits(out, 8, 0, 3, EyeType);
    putBits(out, 8, 3, 5, ForeArmThickness);
    putBits(out, 9, 0, 4, FightReflex);
    putBits(out, 9, 4, 4, FlightReflex);
    putBits(out, 10, 0, 5, FootLength);
    putBits(out, 10, 5, 3, FootType);
    putBits(out, 11, 0, 5, HandLength);
    putBits(out, 11, 5, 3, HandType);
    putBits(out, 12, 0, 2, HornSize);
    putBits(out, 12, 2, 2, LegPairs);
    putBits(out, 12, 4, 2, LegType);
    putBits(out, 12, 6, 2, MouthSize);
    putBits(out, 13, 0, 3, MouthType);
    putBits(out, 13, 3, 5, OverallSize);
    putBits(out, 14, 0, 2, NeckVertebrae);
    putBits(out, 14, 2, 2, NoseSize);
    putBits(out, 14, 4, 2, TailType);
    putBits(out, 14, 6, 2, TailVertebrae);
    putBits(out, 15, 0, 3, NoseType);
    putBits(out, 15, 3, 5, ThighLength);
    putBits(out, 16, 0, 3, SkinType);
    putBits(out, 16, 3, 5, ThighThickness);
    putBits(out, 17, 0, 4, Speed);
    putBits(out, 17, 4, 4, Strength);
    putBits(out, 18, 0, 2, TimeActive);
    putBits(out, 18, 2, 2, TopSkinThickness);
    putBits(out, 18, 4, 2, TorsoCrestSize);
    putBits(out, 18, 6, 2, WeaponMode);
    putBits(out, 19, 0, 3, TopSkinSubtype);
    putBits(out, 19, 3, 5, TorsoSegmentLength);
    putBits(out, 20, 0, 5, TorsoThickness);
    putBits(out, 20, 5, 3, TorsoVertebrae);
    putBits(out, 21, 0, 5, UpperArmLength);
    putBits(out, 21, 5, 3, WeaponSize);
    putBits(out, 22, 0, 5, UpperArmThickness);
    putBits(out, 22, 5, 3, WingSubType);
    out[23] = (Unused1 == 0xD1u) ? 0xD1u : 0u;
}

int DhDna::armVertices() const
{
    if (ArmPairs == 0)
        return 0;
    if (TorsoVertebrae == 0)
        return 1;
    const int verts = int(TorsoVertebrae) + 1;
    int armVerts = verts;
    if (LegPairs > 0) {
        armVerts = verts * int(ArmPairs) / (int(ArmPairs) + int(LegPairs));
        if (armVerts >= verts) armVerts = verts - 1;
        if (armVerts < 1) armVerts = 1;
    }
    if (armVerts > int(ArmPairs))
        armVerts = int(ArmPairs);
    return armVerts;
}

int DhDna::waistVertex() const
{
    if (LegPairs == 1)
        return int(TorsoVertebrae);
    const int av = armVertices();
    if (av == 0)
        return 0;
    int waist = (LegPairs == 0 && walksOnHands()) ? (av - 1) : av;
    if (waist > int(TorsoVertebrae))
        waist = int(TorsoVertebrae);
    return waist;
}

int DhDna::skinFamily() const
{
    switch (SkinType & 7u) {
    case 2: case 7: return 0; // Skin
    case 0: case 5: return 1; // Exo
    case 1: case 6: return 2; // Scales
    default: return 3;        // FurFeathers
    }
}

// ---------- Build ----------

bool build(const DhDna& dna, bool suit, const Pieces& pieces, Figure* out, QString* why)
{
    if (!out || !pieces)
        return false;
    *out = {};
    const Sizes sizes(dna, suit);
    const Rest rest = restOf(sizes);
    const double overall = double(sizes.scale);
    const float torsoSegLenF = lengthF(dna.TorsoSegmentLength);
    const double torsoFit[2] = {double(torsoSegLenF / 1.5f), double(torsoThickF(dna, torsoSegLenF) / 0.875f)};

    QString missing;
    const auto loadPiece = [&](const QString& name, const Fit& fit, std::vector<Object>* into) -> bool {
        if (isKnownMissingPiece(name))
            return false;
        Mesh3dsData md;
        if (!pieces(name, &md) || md.objects.isEmpty()) {
            if (missing.isEmpty())
                missing = name;
            return false;
        }
        for (const Mesh3dsObject& o : qAsConst(md.objects))
            into->push_back(objectOf(o, fit));
        return true;
    };
    const auto fitOf = [&](const double* upper, const double* lower, const Vec3& where, int a, int b, int c, double wingHand = 1.0) {
        Fit f;
        f.overall = overall;
        for (int i = 0; i < 2; ++i) {
            f.upper[i] = upper ? upper[i] : 1.0;
            f.lower[i] = lower ? lower[i] : 1.0;
        }
        f.wingHand = wingHand;
        f.at = where;
        f.bones[0] = a; f.bones[1] = b; f.bones[2] = c;
        return f;
    };
    const auto halfFit = [](int longN, int thickN, std::array<double, 2>& dst) {
        const double l = double(lengthF(longN)) / 1.5;
        dst[0] = l;
        dst[1] = double(thicknessF(thickN)) / 0.5 * l;
    };
    const auto endScale = [](int n) { return double(lengthF(n) / 4.0f / 0.5f); };

    const QString skin = QString::number(int(dna.SkinType & 7u));
    const QString prefix = suit ? QStringLiteral("PA") : skin;

    // 1. Torso (DpTorso::CreateSkin, :11079-11259).
    std::vector<Object> torso;
    const double torsoFuzz = 0.05 * torsoFit[1] * overall;
    const double segD = double(sizes.segment);
    for (int k = 0; k < rest.back; ++k) {
        const Vec3 atPos = {0.0, segD * double(rest.waist - 1 - k), 0.0};
        const Fit f = fitOf(torsoFit, nullptr, atPos, std::max(0, k - 1), k, (k + 1 == rest.back) ? k : (k + 1));
        std::vector<Object> segObjs;
        const char* sName = segmentName(dna, uint32_t(k));
        if (loadPiece(prefix + QLatin1String(sName), f, &segObjs) && !segObjs.empty()) {
            if (torso.empty())
                torso.push_back(std::move(segObjs[0]));
            else
                joinSegment(torso[0], segObjs[0], torsoFuzz);
            for (size_t i = 1; i < segObjs.size(); ++i)
                torso.push_back(std::move(segObjs[i]));
        }
        if (!suit && dna.TorsoCrestSize > 0) {
            std::vector<Object> crest;
            const QString crestName = QStringLiteral("%1TorsoCrest%2%3").arg(skin).arg(int(dna.CrestSubtype)).arg(int(dna.TorsoCrestSize));
            if (loadPiece(crestName, f, &crest) && !crest.empty()) {
                const Vec3 conn = torso.empty() ? Vec3{} : torso[0].connect;
                for (Object& cObj : crest) {
                    cObj.connect = conn;
                    torso.push_back(std::move(cObj));
                }
            }
        }
    }

    // 2. Tail (DpTail::CreateSkin, :11445-11480) — always bare skin, even in a suit!
    std::vector<Object> tail;
    if (rest.hasTail) {
        const QString tailName = dna.TailVertebrae > 0
                                     ? QStringLiteral("%1Tail%2%3").arg(skin).arg(int(dna.TailVertebrae) * 2 - 1).arg(int(dna.TailType))
                                     : QStringLiteral("%1Tip%2").arg(skin).arg(int(dna.TailType));
        loadPiece(tailName, fitOf(nullptr, torsoFit, rest.tailRoot, int(kTail0), int(kTail0), int(kTail0)), &tail);
    }

    // 3. Heads & Neck (DpHeadAndNeck::CreateSkin, :12757-12988).
    std::vector<Object> heads, neck;
    const double faceFuzz = 0.001 * torsoFit[1] * overall;
    const bool crab = (dna.SkinType == 5u);
    for (int h = 0; h < rest.heads; ++h) {
        const int hBone = int(kHeadBones[h]);
        const Fit hFit = fitOf(nullptr, torsoFit, rest.head, hBone, hBone, hBone);
        if (suit) {
            loadPiece(QStringLiteral("PA") + skin + QStringLiteral("Skull"), hFit, &heads);
            continue;
        }
        std::vector<Object> headObjs;
        if (!loadPiece(skin + QStringLiteral("Skull"), hFit, &headObjs) || headObjs.empty())
            continue;
        const auto attach = [&](const QString& partName) {
            std::vector<Object> partObjs;
            if (loadPiece(partName, hFit, &partObjs) && !partObjs.empty())
                joinFace(headObjs[0], partObjs[0], faceFuzz);
        };
        if (!(crab && dna.EyeType == 4u))
            attach(QStringLiteral("%1Eye%2%3").arg(skin).arg(int(dna.EyeType)).arg(int(dna.EyeSize) + 1));
        if (!(crab && dna.EarType == 4u))
            attach(QStringLiteral("%1Ear%2%3").arg(skin).arg(int(dna.EarType)).arg(int(dna.EarSize) + 1));
        if (!(crab && dna.NoseType == 3u))
            attach(QStringLiteral("%1Nose%2%3").arg(skin).arg(int(dna.NoseType)).arg(int(dna.NoseSize) + 1));
        if (!(crab && dna.MouthType == 5u))
            attach(QStringLiteral("%1Mouth%2%3").arg(skin).arg(int(dna.MouthType)).arg(int(dna.MouthSize) + 1));
        if (dna.HornSize > 0u)
            attach(QStringLiteral("%1Horn%2%3").arg(skin).arg(int(dna.HornBranches)).arg(int(dna.HornSize)));
        if (dna.HeadCrestSize > 0u)
            attach(QStringLiteral("%1HeadCrest%2%3").arg(skin).arg(int(dna.CrestSubtype)).arg(int(dna.HeadCrestSize)));
        heads.push_back(std::move(headObjs[0]));
    }
    if (rest.neck > 0) {
        int nBefore = int(kNeck0), nOwn = int(kNeck0);
        if (rest.neck == 2 || rest.neck == 3)
            nOwn = int(kNeck0) + rest.neck - 1;
        const Vec3 neckAt = sub(rest.head, {0.0, segD / 2.5 * double(rest.neck), 0.0});
        const Fit nFit = fitOf(nullptr, torsoFit, neckAt, nBefore, nOwn, int(kHeadBones[rest.heads - 1]));
        loadPiece(QStringLiteral("%1Neck%2%3").arg(prefix).arg(rest.neck).arg(rest.heads), nFit, &neck);
    }

    // 4. Arms, Hands, Wings (DpArmAndHand::CreateSkin, :13761-13870) and Legs, Feet (DpLegAndFoot::CreateSkin, :16627-16705).
    std::vector<Object> limbs, wings;
    std::array<double, 2> armUp{}, armLow{}, legUp{}, legLow{};
    halfFit(dna.UpperArmLength, dna.UpperArmThickness, armUp);
    halfFit(dna.ForeArmLength, dna.ForeArmThickness, armLow);
    halfFit(dna.ThighLength, dna.ThighThickness, legUp);
    halfFit(dna.CalfLength, dna.CalfThickness, legLow);

    for (const Limb& l : rest.arms) {
        const QString side = l.left ? QStringLiteral("Left") : QStringLiteral("Right");
        if (l.wing) {
            const Fit wf = fitOf(armUp.data(), armLow.data(), l.joints[0], int(l.bones[0]), int(l.bones[1]), int(l.bones[2]),
                                 endScale(dna.HandLength));
            loadPiece(QStringLiteral("Wing%1%2").arg(side).arg(int(dna.ArmType)), wf, &wings);
            continue;
        }
        const int armSub = dna.ArmType > 1 ? 0 : int(dna.ArmType);
        const QString armName = suit ? (prefix + QStringLiteral("Arm") + side)
                                     : (prefix + QStringLiteral("Arm") + side + QString::number(armSub));
        const QString handName = suit ? (prefix + QStringLiteral("Hand") + side)
                                      : (prefix + QStringLiteral("Hand") + side + QString::number(int(dna.HandType)));
        const Fit af = fitOf(armUp.data(), armLow.data(), l.joints[0], int(l.bones[0]), int(l.bones[1]), int(l.bones[2]));
        const double handLow[2] = {endScale(dna.HandLength), armLow[1]};
        const Fit hf = fitOf(armUp.data(), handLow, l.joints[2], int(l.bones[0]), int(l.bones[1]), int(l.bones[2]));
        loadPiece(armName, af, &limbs);
        loadPiece(handName, hf, &limbs);
    }

    for (const Limb& l : rest.legs) {
        const QString side = l.left ? QStringLiteral("Left") : QStringLiteral("Right");
        const QString legName = suit ? (prefix + QStringLiteral("Leg") + side)
                                     : (prefix + QStringLiteral("Leg") + side + QString::number(int(dna.LegType)));
        const int footSub = suit ? (dna.bendsAtAnkle() ? 1 : 0) : int(dna.FootType);
        const QString footName = prefix + QStringLiteral("Foot") + side + QString::number(footSub);
        const Fit lf = fitOf(legUp.data(), legLow.data(), l.joints[0], int(l.bones[0]), int(l.bones[1]), int(l.bones[2]));
        const double footLow[2] = {endScale(dna.FootLength), legLow[1]};
        const Fit ff = fitOf(legUp.data(), footLow, l.joints[2], int(l.bones[0]), int(l.bones[1]), int(l.bones[2]));
        loadPiece(legName, lf, &limbs);
        loadPiece(footName, ff, &limbs);
    }

    if (why)
        *why = missing;
    if (torso.empty() && heads.empty() && limbs.empty() && wings.empty() && tail.empty())
        return false;

    using Key = std::array<uint32_t, 14>;
    const auto draw = [&](const Object& o, float slot) {
        std::vector<const Group*> bellyGroups;
        for (const Group& g : o.groups)
            if (g.kind == Kind::Belly) bellyGroups.push_back(&g);
        std::map<Key, uint32_t> known;
        std::vector<Vec3f> where;
        where.reserve(o.vertices.size());
        for (const Vertex& v : o.vertices)
            where.push_back(o.stretched ? v.at : narrow(o.stretch(v.at)));

        const auto emitTri = [&](const Face& f, const int order[3], float nSign) {
            for (int i = 0; i < 3; ++i) {
                const int k = order[i];
                const uint32_t c = f.at[k];
                const Vertex& v = o.vertices[c];
                const Vec3f nm = {f.normal[k][0] * nSign, f.normal[k][1] * nSign, f.normal[k][2] * nSign};
                bool isBelly = false;
                const Place vp = place(v.at);
                for (const Group* bg : bellyGroups)
                    if (bg->points.count(vp)) { isBelly = true; break; }
                const float topVal = isBelly ? 0.f : 1.f;
                Key key = {};
                std::memcpy(key.data(), where[c].data(), 12);
                std::memcpy(key.data() + 3, nm.data(), 12);
                std::memcpy(key.data() + 6, v.uv, 8);
                std::memcpy(key.data() + 8, v.weight, 16);
                std::memcpy(key.data() + 12, v.bone, 4);
                std::memcpy(key.data() + 13, &topVal, 4);
                const auto added = known.emplace(key, uint32_t(out->slot.size()));
                if (added.second) {
                    out->pos << where[c][0] << where[c][1] << where[c][2];
                    out->norm << nm[0] << nm[1] << nm[2];
                    out->uv << v.uv[0] << v.uv[1];
                    for (int bi = 0; bi < 4; ++bi) {
                        out->bone << v.bone[bi];
                        out->weight << v.weight[bi];
                    }
                    out->top << topVal;
                    out->slot << slot;
                }
                out->faces << added.first->second;
            }
        };

        const int frontOrder[3] = {0, 2, 1}; // game draws CW (au3:2180-2292)
        const int backOrder[3] = {0, 1, 2};
        for (const Face& f : o.faces) {
            bool hangs = true;
            for (uint32_t c : f.at) {
                const float* w = o.vertices[c].weight;
                hangs = hangs && (w[0] + w[1] + w[2] + w[3] > 0.f);
            }
            if (!hangs)
                continue;
            emitTri(f, frontOrder, 1.f);
            if (o.twoSided)
                emitTri(f, backOrder, -1.f);
        }
    };

    for (const Object& o : heads) draw(o, 2.f);
    for (const Object& o : neck) draw(o, suit ? 1.f : 2.f);
    for (const Object& o : tail) draw(o, 3.f);
    for (const Object& o : wings) draw(o, 4.f);
    for (const Object& o : torso) draw(o, 1.f);
    for (const Object& o : limbs) draw(o, 1.f);
    return !out->faces.isEmpty();
}

bool build(int skinType, bool suit, const Pieces& pieces, Figure* out, QString* why)
{
    return build(DhDna::defaultHuman(skinType), suit, pieces, out, why);
}

int skinTypeOfFamily(int family)
{
    const int types[4] = {2, 0, 1, 4};
    return types[std::clamp(family, 0, 3)];
}

void coarser(const Figure& full, float cell, Figure* out)
{
    *out = {};
    std::map<std::array<int, 8>, uint32_t> cells;
    const int n = full.slot.size();
    std::vector<uint32_t> now(size_t(n), 0u);
    const auto of = [](float x, float size) { return int(std::floor(x / size)); };
    for (int v = 0; v < n; ++v) {
        const std::array<int, 8> key = {of(full.pos[v * 3], cell), of(full.pos[v * 3 + 1], cell), of(full.pos[v * 3 + 2], cell),
                                        mainBone(full, v), int(std::round(full.slot[v])),
                                        of(full.uv[v * 2], 0.02f), of(full.uv[v * 2 + 1], 0.02f),
                                        full.norm[v * 3 + 2] > 0.f ? 1 : 0};
        const auto added = cells.emplace(key, uint32_t(out->slot.size()));
        if (added.second)
            copyCorner(full, v, out);
        now[size_t(v)] = added.first->second;
    }
    for (int f = 0; f + 2 < full.faces.size(); f += 3) {
        const uint32_t a = now[full.faces[f]], b = now[full.faces[f + 1]], c = now[full.faces[f + 2]];
        if (a != b && b != c && a != c)
            out->faces << a << b << c;
    }
}

void farFigure(const Figure& full, Figure* out)
{
    *out = {};
    struct Part { int bone, other; bool caps; };
    const Part parts[] = {
        {7, 8, true}, {12, 13, true}, {0, 1, true},
        {17, 18, false}, {19, 20, false}, {21, 22, false},
        {25, -1, false}, {24, 23, false}, {28, -1, false}, {27, 26, false},
        {31, -1, false}, {30, 29, false}, {34, -1, false}, {33, 32, false},
        {37, -1, false}, {36, 35, false}, {40, -1, false}, {39, 38, false},
        {43, -1, false}, {42, 41, false}, {46, -1, false}, {45, 44, false},
        {49, -1, false}, {48, 47, false}, {52, -1, false}, {51, 50, false},
        {55, -1, false}, {54, 53, false}, {58, -1, false}, {57, 56, false},
    };
    for (const Part& part : parts) {
        float low[3], high[3];
        std::fill_n(low, 3, std::numeric_limits<float>::max());
        std::fill_n(high, 3, std::numeric_limits<float>::lowest());
        QVector<int> mine;
        for (int v = 0; v < full.slot.size(); ++v) {
            const int b = mainBone(full, v);
            if (b != part.bone && b != part.other)
                continue;
            mine << v;
            if (b == 41 || b == 44 || b == 47 || b == 50 || b == 53 || b == 56)
                continue;
            for (int k = 0; k < 3; ++k) {
                low[k] = std::min(low[k], full.pos[v * 3 + k]);
                high[k] = std::max(high[k], full.pos[v * 3 + k]);
            }
        }
        if (mine.isEmpty() || low[0] > high[0])
            continue;
        for (int k : {0, 2}) {
            const float middle = (low[k] + high[k]) * 0.5f, half = (high[k] - low[k]) * 0.42f;
            low[k] = middle - half;
            high[k] = middle + half;
        }
        const auto cornerNear = [&](float side) {
            int best = mine[0];
            float least = std::numeric_limits<float>::max();
            for (int v : qAsConst(mine)) {
                const float* p = full.pos.constData() + v * 3;
                const float dx = p[0] - (low[0] + high[0]) * 0.5f, dy = p[1] - (low[1] + high[1]) * 0.5f;
                const float d = dx * dx + dy * dy + (full.norm[v * 3 + 2] * side > 0.2f ? 0.f : 100.f);
                if (d < least) {
                    least = d;
                    best = v;
                }
            }
            return best;
        };
        const auto quad = [&](int axis, float sign, int like) {
            const int u = (axis + 1) % 3, w = (axis + 2) % 3;
            const uint32_t base = uint32_t(out->slot.size());
            for (int i = 0; i < 4; ++i) {
                float p[3];
                p[axis] = sign > 0.f ? high[axis] : low[axis];
                p[u] = (i == 1 || i == 2) ? high[u] : low[u];
                p[w] = i >= 2 ? high[w] : low[w];
                copyCorner(full, like, out);
                const int c = int(base) + i;
                for (int k = 0; k < 3; ++k) {
                    out->pos[c * 3 + k] = p[k];
                    out->norm[c * 3 + k] = k == axis ? sign : 0.f;
                }
                for (int k = 0; k < 4; ++k) {
                    out->bone[c * 4 + k] = k == 0 ? uint8_t(part.bone) : uint8_t(0);
                    out->weight[c * 4 + k] = k == 0 ? 1.f : 0.f;
                }
            }
            if (sign > 0.f)
                out->faces << base << base + 2 << base + 1 << base << base + 3 << base + 2;
            else
                out->faces << base << base + 1 << base + 2 << base << base + 2 << base + 3;
        };
        const int front = cornerNear(1.f), back = cornerNear(-1.f);
        quad(0, 1.f, front);
        quad(0, -1.f, front);
        quad(2, 1.f, front);
        quad(2, -1.f, back);
        if (part.caps) {
            quad(1, 1.f, back);
            quad(1, -1.f, front);
        }
    }
}

void stand(const DhDna& dna, bool suit, float outBones[kBones * 12u], float outPivots[kBones * 3u])
{
    const Sizes sizes(dna, suit);
    const Rest rest = restOf(sizes);
    const float hip = sizes.standing(false);
    const float hipSole = sizes.standing(true);
    const bool shelled = dna.isExoskeletal();
    std::array<At, kBones> bones;
    bones.fill(kAtRest);

    const auto bendLimb = [&](const Limb& l, int joint, Axis axis, float a) {
        const Vec3 about = mulAt(bones[l.bones[joint]], l.joints[joint]);
        for (int k = joint; k < 3; ++k)
            turnAt(bones[l.bones[k]], about, axis, a);
    };

    const auto legVerticesCount = limbVertices(dna).second;
    const auto legUnderHip = [&](float h) {
        const float footLen = sizes.foot(suit)[0];
        if (shelled || int(dna.LegPairs) > legVerticesCount || (dna.bendsAtAnkle() && h < footLen))
            return false;
        const float shin = dna.bendsAtAnkle() ? toToe(sizes.calf, footLen).first : (sizes.calf + footLen);
        return !(sizes.thigh + shin <= h || h + shin <= sizes.thigh || h + sizes.thigh <= shin);
    };

    // 1. Legs (PositionLegs :5800-6230, Stand).
    {
        const float footLen = sizes.foot(suit)[0];
        const bool ankle = dna.bendsAtAnkle();
        float hipAng = 0.f, kneeAng = 0.f;
        const float ankleAng = ankle ? kHalfPiF : 0.f;
        if (legUnderHip(hip)) {
            float shin = 0.f, toeAng = 0.f;
            if (ankle && footLen < sizes.thigh && footLen < sizes.calf) {
                shin = sizes.calf;
                toeAng = 0.f;
            } else if (ankle) {
                auto tt = toToe(sizes.calf, footLen);
                shin = tt.first;
                toeAng = tt.second;
            } else {
                shin = sizes.calf + footLen;
            }
            hipAng = lawCosAngle(sizes.thigh, hip, shin) - kHalfPiF;
            kneeAng = lawCosAngle(sizes.thigh, shin, hip) - toeAng - kPiF;
        } else {
            auto tt = ankle ? toToe(sizes.calf, footLen) : std::make_pair(sizes.calf + footLen, 0.f);
            const float shin = tt.first;
            const float toeAng = tt.second;
            float raised = kQuarterPiF;
            float knee = 0.f;
            const float kneeHigh = hip + std::sin(raised) * sizes.thigh;
            if (kneeHigh <= shin) {
                knee = acosfClamp(kneeHigh / shin) + (kHalfPiF - raised) - toeAng;
            } else if (sizes.thigh + shin > hip) {
                raised = asinfClamp((shin - hip) / sizes.thigh);
                knee = kHalfPiF - raised - toeAng;
            }
            hipAng = raised;
            kneeAng = knee - kPiF;
        }

        const bool standUnder = legUnderHip(hip);
        for (const Limb& l : rest.legs) {
            int atHipCount = 0;
            int atHipGe = 0;
            for (const Limb& o : rest.legs) {
                if (o.joints[0] == l.joints[0]) {
                    ++atHipCount;
                    if (o.pair >= l.pair) ++atHipGe;
                }
            }
            const float each = standUnder ? (20.0f * kDegF) : (kPiF / float(atHipCount + 1));
            const float splay = each * float(atHipGe);
            bendLimb(l, 0, Axis::X, hipAng);
            bendLimb(l, 1, Axis::X, kneeAng);
            if (ankle)
                bendLimb(l, 2, Axis::X, ankleAng);
            bendLimb(l, 0, Axis::Z, l.left ? splay : -splay);
        }
    }

    // 2. Tail (PositionTail :6232-6463, Stand relax/slither).
    if (rest.hasTail && rest.tailCount > 0) {
        const bool aside = tailBendsAside(dna);
        const bool upright = tailBendsUp(dna);
        const double tailStep = double(sizes.segment * 2.0f / 3.0f);
        const auto ripple = [&](float rx, float rz, bool slither) {
            const int mid = (rest.tailCount - 1) / 2;
            for (int k = rest.tailCount - 1; k >= 0; --k) {
                const Vec3 about = mulAt(bones[kTail0 + uint32_t(k)], tailJoint(rest.tailRoot, tailStep, k));
                float ax = rx, az = rz;
                if (slither) {
                    const float a = (k <= mid && mid > 0) ? -rz : rz;
                    ax = 0.0f;
                    az = (k == 0) ? (a / 2.0f) : a;
                }
                for (int b = k; b < rest.tailCount; ++b) {
                    turnAt(bones[kTail0 + uint32_t(b)], about, Axis::Z, az);
                    turnAt(bones[kTail0 + uint32_t(b)], about, Axis::X, ax);
                }
            }
        };
        if (dna.LegPairs == 0 && dna.TailVertebrae > 0 && aside) {
            ripple(0.f, 35.0f * kDegF, true);
        } else if (upright && hip > 0.f) {
            ripple(15.0f * kDegF, 0.f, false);
            for (int iter = 0; iter < 240; ++iter) {
                bool belowFloor = false;
                for (int k = 1; k < rest.tailCount; ++k) {
                    if (mulAt(bones[kTail0 + uint32_t(k)], tailJoint(rest.tailRoot, tailStep, k))[2] < -double(hip)) {
                        belowFloor = true;
                        break;
                    }
                }
                if (!belowFloor)
                    break;
                ripple(-1.5f * kDegF, 0.f, false);
            }
        } else if (aside) {
            ripple(0.f, 10.0f * kDegF, true);
        }
    }

    // 3. Back (PositionTorso :6465-6763, Stand).
    const float backUp = sizes.backUpStand();
    if (rest.waist > 0 && backUp != 0.f) {
        for (int b = 0; b < rest.waist && b < 7; ++b)
            turnAt(bones[size_t(b)], {0.0, 0.0, 0.0}, Axis::X, backUp);
        At t = kAtRest;
        turnAt(t, {0.0, 0.0, 0.0}, Axis::X, backUp);
        for (const Limb& l : rest.arms) {
            const Vec3 by = sub(mulAt(t, l.joints[0]), l.joints[0]);
            for (uint32_t bk : l.bones)
                moveAt(bones[bk], by);
        }
    }

    // 4. Heads & Necks (PositionHeads :5391-5798, Stand).
    {
        const Vec3 footNow = mulAt(bones[0], rest.footOfNeck);
        const float along = float(std::atan2(bones[0][9], bones[0][5]));
        const int joints = rest.neck + 1;
        const double step = double(sizes.segment) / 2.0;
        for (int n = 0; n < rest.heads; ++n) {
            const uint32_t first = kHeadBones[n];
            for (int j = 0; j < joints && (first + uint32_t(j)) < kBones; ++j) {
                At& b = bones[first + uint32_t(j)];
                b = kAtRest;
                moveAt(b, sub(footNow, rest.footOfNeck));
                turnAt(b, footNow, Axis::X, along);
            }
            const float share = (-along + kHalfPiF) / float(joints);
            for (int k = 0; k < joints; ++k) {
                const uint32_t boneIdx = first + uint32_t(rest.neck - k);
                const Vec3 about = mulAt(bones[boneIdx], add(rest.footOfNeck, {0.0, double(k) * step, 0.0}));
                for (uint32_t b = first; b <= boneIdx; ++b)
                    turnAt(bones[b], about, Axis::X, share);
            }
            const Vec3 headNow = mulAt(bones[first], rest.head);
            At headMat = kAtRest;
            moveAt(headMat, {-rest.head[0], -rest.head[1], -rest.head[2]});
            moveAt(headMat, headNow);
            bones[first] = headMat;
            if (rest.heads > 1) {
                const float lean = (n == 0) ? (-kNecksApartRad / 2.0f) : (kNecksApartRad / 2.0f);
                for (int j = 0; j < joints && (first + uint32_t(j)) < kBones; ++j)
                    turnAt(bones[first + uint32_t(j)], footNow, Axis::Y, lean);
            }
        }
    }

    // 5. Arms (PositionArms :4926-5389, Stand).
    {
        const float splay = 20.0f;
        const float lift = dna.walksOnHands() ? 1.0f : 12.0f;
        for (const Limb& l : rest.arms) {
            if (l.wing)
                continue;
            int nth = 0;
            for (const Limb& o : rest.arms) {
                if (!o.wing && o.joints[0] == l.joints[0] && o.pair <= l.pair)
                    ++nth;
            }
            const float upper = sizes.upperArm;
            const float shin = sizes.foreArm + (dna.bendsAtWrist() ? 0.0f : sizes.hand(suit));
            const float overGround = float(bones[l.bones[0]][11]) + hip;
            float high = (upper + shin) * 0.95f;
            const bool reaches = (double(high) - double(overGround) >= -kFuzz);
            if (reaches)
                high = overGround;
            float shoulder = lawCosAngle(upper, high, shin);
            float elbow = lawCosAngle(upper, shin, high);
            if (reaches && (shelled || upper + shin <= high || high + shin <= upper || high + upper <= shin)) {
                float raised = kQuarterPiF;
                const float elbowHigh = high + std::sin(raised) * upper;
                if (elbowHigh > shin) {
                    raised = asinfClamp((shin - high) / upper);
                    elbow = kHalfPiF - raised;
                } else {
                    elbow = acosfClamp(elbowHigh / shin) + (kHalfPiF - raised);
                }
                shoulder = kHalfPiF + raised;
            }
            const float wrist = (reaches && dna.bendsAtWrist()) ? (elbow + shoulder - kHalfPiF) : (2.0f * kDegF);
            bendLimb(l, 0, Axis::X, -kHalfPiF - shoulder);
            bendLimb(l, 2, Axis::X, wrist);
            bendLimb(l, 1, Axis::X, kPiF - elbow);
            const float outAng = float(nth) * splay * kDegF;
            const float upAng = (0.75f + float(nth) / 4.0f) * lift * kDegF;
            bendLimb(l, 0, Axis::Z, l.left ? -outAng : outAng);
            bendLimb(l, 0, Axis::Y, l.left ? upAng : -upAng);
        }
    }

    // 6. Wings (PositionWings :6765-6958, Stand folded).
    {
        const float withBack = backUp - kHalfPiF;
        for (const Limb& l : rest.arms) {
            if (!l.wing)
                continue;
            const float side = l.left ? -1.0f : 1.0f;
            if (dna.ArmType == kWingFeathered || dna.ArmType == kWingLeathery) {
                const auto w = bonedWingStand(dna.ArmType);
                bendLimb(l, 0, Axis::X, w[0]);
                bendLimb(l, 1, Axis::X, w[1]);
                bendLimb(l, 2, Axis::X, w[2]);
                bendLimb(l, 1, Axis::Z, side * w[3]);
                bendLimb(l, 2, Axis::Z, side * w[3]);
                bendLimb(l, 0, Axis::Z, side * w[4]);
                bendLimb(l, 0, Axis::X, withBack);
            } else {
                const Vec3 about = mulAt(bones[l.bones[0]], l.joints[0]);
                const auto lobes = lobeWingStand(dna.ArmType, l.left);
                for (int k = 0; k < 2; ++k) {
                    At& b = bones[l.bones[k]];
                    turnAt(b, about, Axis::X, lobes[k][0] * kDegF);
                    turnAt(b, about, Axis::Y, side * lobes[k][1] * kDegF);
                    turnAt(b, about, Axis::Z, side * lobes[k][2] * kDegF);
                    turnAt(b, about, Axis::X, withBack);
                }
            }
        }
    }

    // Shift standing frame up so feet sit flush at z = 0.
    for (uint32_t b = 0; b < kBones; ++b) {
        bones[b][11] += double(hipSole);
        float* dst = outBones + b * 12u;
        for (int k = 0; k < 12; ++k)
            dst[k] = float(bones[b][k]);
        float* p = outPivots + b * 3u;
        p[0] = 0.f; p[1] = 0.f; p[2] = hipSole;
    }

    const auto setPivot = [&](uint32_t b, const Vec3& pt) {
        if (b >= kBones)
            return;
        const Vec3 wp = mulAt(bones[b], pt);
        outPivots[b * 3u + 0u] = float(wp[0]);
        outPivots[b * 3u + 1u] = float(wp[1]);
        outPivots[b * 3u + 2u] = float(wp[2]);
    };
    const double segD = double(sizes.segment);
    for (int k = 0; k < rest.back && k < 7; ++k)
        setPivot(uint32_t(k), {0.0, segD * double(rest.waist - 1 - k), 0.0});
    const double neckStep = segD / 2.0;
    for (int h = 0; h < rest.heads; ++h) {
        const uint32_t first = kHeadBones[h];
        setPivot(first, rest.head);
        for (int n = 0; n < rest.neck; ++n)
            setPivot(first + uint32_t(rest.neck - n), add(rest.footOfNeck, {0.0, double(n) * neckStep, 0.0}));
    }
    if (rest.hasTail) {
        const double tailStep = segD * 2.0 / 3.0;
        for (int k = 0; k < rest.tailCount && k < 6; ++k)
            setPivot(kTail0 + uint32_t(k), tailJoint(rest.tailRoot, tailStep, k));
    }
    for (const Limb& l : rest.arms) {
        for (int n = 0; n < 3; ++n)
            setPivot(l.bones[n], l.joints[n]);
    }
    for (const Limb& l : rest.legs) {
        for (int n = 0; n < 3; ++n)
            setPivot(l.bones[n], l.joints[n]);
    }
}

void stand(bool suit, float outBones[kBones * 12u], float outPivots[kBones * 3u])
{
    stand(DhDna::defaultHuman(2), suit, outBones, outPivots);
}

Actors::MorphologyInfo morphology(const DhDna& dna, bool suit)
{
    const Sizes sizes(dna, suit);
    const Rest rest = restOf(sizes);
    Actors::MorphologyInfo m;
    m.legPairs = dna.LegPairs;
    m.armPairs = dna.ArmPairs;
    m.torsoBack = dna.TorsoVertebrae;
    m.torsoWaist = uint8_t(dna.waistVertex());
    m.neckCount = uint8_t(rest.neck);
    m.headCount = uint8_t(rest.heads);
    m.tailCount = rest.hasTail ? uint8_t(std::min(rest.tailCount, 6)) : 0u;
    m.hasWings = dna.hasWings();
    m.hasArms = dna.hasArms();
    m.shelled = dna.isExoskeletal();
    m.walksOnHands = dna.walksOnHands();
    m.hipHeight = sizes.standing(true);
    m.torsoThick = sizes.torsoThick;
    m.backUpRad = sizes.backUpStand();
    return m;
}

Actors::MorphologyInfo morphology(bool suit)
{
    return morphology(DhDna::defaultHuman(2), suit);
}

} // namespace body
} // namespace draw
