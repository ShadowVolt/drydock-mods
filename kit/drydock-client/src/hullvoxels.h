// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE):
// the AuScSilhouette3d field layout and the matrices AuScSilhouette3d::IsInside builds, as the 2.0.9 client
// compiles them (citations at each function in hullvoxels.cpp).
//
// The hull volume voxel count, done the fast way (matching the upstream obstruction-hang fix) but asking the client's own code for every answer
// that matters:
// - the XY silhouette once per vertical column, since it doesn't depend on height;
// - the XZ and YZ silhouettes once per hull at both ends of the axis each one ignores (0, 1 or 2 ends inside);
//   0 in either table means outside, 2 in both means inside, anything else asks the client's own IsInside;
// - one bit per point, keyed on the point's exact doubles, so points that two overlapping hulls reach with a
//   different last digit are still counted twice, as the client counts them.
// Each per-plane answer is the client's own AuScSilhouette3d::IsPointInSilhouette, called with the matrix the
// client's IsInside builds for that plane (planeMatrices, checked bit for bit against the client's code in the
// unit tests). Nothing here knows where the client is; hullvolume.cpp binds it.
#pragma once

#include <QBitArray>
#include <QHash>
#include <QPair>
#include <QVector>
#include <QtGlobal>

// Every count depends on the grid points being the client's exact doubles: double(i) * size + min, one
// multiply and one add, each rounded (the client: cvtsi2sd, mulsd/mulpd, addsd/addpd). A fused multiply-add
// rounds once and gives a different last bit for some points, and fast-math may reorder the matrices'
// sums. build.sh passes -ffp-contract=off; this stops a build whose flags would allow either.
#if defined(__FMA__) || defined(__FMA4__) || defined(__FAST_MATH__) || !defined(__SSE2_MATH__)
#error "hullvoxels needs plain SSE2 double arithmetic: no -mfma/-march with FMA, no -ffast-math, no x87"
#endif

namespace hullvoxels {

// AuScSilhouette3d (math/auscsilhouette.h:19-31): float m_Margin, then three times two doubles and a QImage
// (0x20 bytes). The offsets are the ones IsInside reads in 2.0.9 (RVA 0x18e22e0).
constexpr int kXYMax = 0x08;   // m_XYMax, extrusion max +Z
constexpr int kXYMin = 0x10;   // m_XYMin
constexpr int kXYImage = 0x18; // m_XYSilhouette
constexpr int kXZMax = 0x38;   // m_XZMax, extrusion max +Y
constexpr int kXZMin = 0x40;   // m_XZMin
constexpr int kXZImage = 0x48; // m_XZSilhouette
constexpr int kYZMax = 0x68;   // m_YZMax, extrusion max +X
constexpr int kYZMin = 0x70;   // m_YZMin
constexpr int kYZImage = 0x78; // m_YZSilhouette
constexpr int kSilhouetteSize = 0x98;

// AuMatrix4x4 (math/aumatrix4x4.h:60-62): C[16] (translation in C[12..14]), the inverse I[16] (IsInside leaves
// it as it is) and the flag Iok at +0x100, which IsInside sets to false. IsPointInSilhouette reads only C
// (2.0.9 RVA 0x18e1dae-0x18e1f6a).
struct Matrix
{
    double m[16];
    double inverse[16];
    quint8 inverseOk;
    quint8 pad[15];
};
static_assert(sizeof(Matrix) == 0x110, "AuMatrix4x4 is 0x101 bytes; room to spare");

// The doubles IsInside takes from .rdata for its matrices (2.0.9: 0x1429789d0 onward, pinned in knownbuilds.cpp).
// half is the 0.5 of Center(); c30 to c98 are the folded sines and cosines of the two rotations by -PI/2.
struct MatrixConstants
{
    double one, half;
    double c30, c38, c40, c50, c58, c60;      // XZ: RotateX(-PI/2)
    double c70, c78, c80, c88, c90, c98;      // YZ: RotateZ(-PI/2) then RotateY(-PI/2)
};
// The values above as the 2.0.9 client has them (the pinned block, as doubles).
MatrixConstants constants209();

// The three matrices IsInside builds from a silhouette's fields, in the order it uses them.
void planeMatrices(const quint8* silhouette, const MatrixConstants& c, Matrix* xy, Matrix* xz, Matrix* yz);

// The client's functions the count asks. pointInSilhouette is AuScSilhouette3d::IsPointInSilhouette (static);
// isInside is AuScSilhouette3d::IsInside; imageIsNull is QImage::isNull.
struct GameFns
{
    bool (*pointInSilhouette)(const double* loc, const void* image, const Matrix* model) = nullptr;
    bool (*isInside)(const void* silhouette, const double* loc) = nullptr;
    bool (*imageIsNull)(const void* image) = nullptr;
};

// One bit per point, a column per exact (x, y), a bit number per exact z (AuScVoxels, draft.diff hunks B and C).
// Equality is exact `==` on the doubles, as QMap<AuPoint, bool> compares them (AuPoint::operator<, z then y
// then x, no tolerance; QMapData<AuPoint,bool>::findNode at 2.0.9 RVA 0x1d7b690).
class Voxels
{
public:
    quint32 count() const;
    void insert(double x, double y, double z);
    bool contains(double x, double y, double z) const;
    int columns() const { return m_columns.size(); }
    int heights() const { return m_heights.size(); }

private:
    QHash<QPair<double, double>, QBitArray> m_columns;
    QHash<double, int> m_heights;
};

// The grid HullVolumeVoxels walks: point (i, j, k) is min + (i, j, k) * size, n[0] by n[1] by n[2] points.
struct Grid
{
    double min[3];
    double size;
    int n[3];
};
inline double gridCoord(const Grid& g, int axis, int i)
{
    return double(i) * g.size + g.min[axis]; // as the client: cvtsi2sd, mulsd, addsd (no FMA: see above)
}

// Version B's per-hull state: the matrices, the two tables, and the test for one point.
class Classifier
{
public:
    // False (and nothing set up) if any of the three images is null: the client's IsInside then says
    // "outside" for every point (IsValid).
    bool setup(const quint8* silhouette, const Grid& g, const MatrixConstants& c, const GameFns& fns);
    bool xy(int ix, int iy) const;                  // the column passes the XY silhouette
    enum Verdict { Outside, Inside, Ask };
    Verdict settle(int ix, int iy, int iz) const;   // from the two tables alone
    bool ask(int ix, int iy, int iz) const;         // the client's own IsInside
    // The whole answer for one point, as collect() decides it.
    bool inside(int ix, int iy, int iz) const;

private:
    bool plane(const double* loc, int which) const;
    const quint8* m_sil = nullptr;
    Grid m_grid{};
    GameFns m_fns;
    Matrix m_xy{}, m_xz{}, m_yz{};
    QVector<quint8> m_insideXZ, m_insideYZ;
};

struct Stats
{
    quint64 points = 0;      // grid points
    quint64 columnsOut = 0;  // columns the XY test ruled out
    quint64 settledIn = 0;   // points both tables put inside
    quint64 asked = 0;       // points handed to the client's IsInside
};

// Adds every point of the grid inside the silhouette to `out` (the triple loop of AuScHull::HullVolumeVoxels).
void collect(const quint8* silhouette, const Grid& g, const MatrixConstants& c, const GameFns& fns, Voxels& out,
             Stats* stats = nullptr);

} // namespace hullvoxels
