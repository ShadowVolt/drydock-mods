// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE):
// see hullvoxels.h and the citation above each function.
#include "hullvoxels.h"

#include <cstring>

namespace hullvoxels {

namespace {

double field(const quint8* sil, int offset)
{
    double d;
    std::memcpy(&d, sil + offset, sizeof d);
    return d;
}

double bits(quint64 u)
{
    double d;
    std::memcpy(&d, &u, sizeof d);
    return d;
}

void identity(Matrix* m)
{
    std::memset(m, 0, sizeof *m);
}

} // namespace

MatrixConstants constants209()
{
    MatrixConstants c;
    c.one = 1.0;
    c.half = 0.5;
    c.c30 = 0.0;
    c.c38 = bits(0x3c91a62633145c07ull);  // 6.123233995736766e-17
    c.c40 = -1.0;
    c.c50 = 0.0;
    c.c58 = 1.0;
    c.c60 = bits(0x3c91a62633145c07ull);
    c.c70 = bits(0x393377ce858a5d48ull);  // 3.749399456654644e-33
    c.c78 = bits(0xbc91a62633145c07ull);  // -6.123233995736766e-17
    c.c80 = 1.0;
    c.c88 = bits(0x3c91a62633145c07ull);
    c.c90 = bits(0xbc91a62633145c07ull);
    c.c98 = 1.0;
    return c;
}

// The matrices of AuScSilhouette3d::IsInside, OpenShoresMain@1c3109d src/lib/math/auscsilhouette.cpp:77-111
// (tXY.Translate(-Center()); tXZ.RotateX(-PI/2), Translate(-Center()); tYZ.RotateZ(-PI/2), RotateY(-PI/2),
// Translate(-Center())), with Center() from auscsilhouette.h:88-91. The source is only the outline: the client
// inlines all of it with the rotations folded to constants, so every element below is written in the order the
// 2.0.9 client's own instructions compute it (IsInside [clone .part.0], RVA 0x18e22e0: XY 0x18e23a8-0x18e2493,
// XZ 0x18e2508-0x18e2643, YZ 0x18e2659-0x18e2783). The order matters: XZ and YZ add terms of about 6e-17 of a
// coordinate, which can move a sum by its last bit. Products by 0.0 are kept (their sign can matter), and so
// is each trailing "+ 0.0". build.sh's -ffp-contract=off keeps every product and sum rounded on its own
// (hullvoxels.h stops a build with FMA or fast-math).
void planeMatrices(const quint8* sil, const MatrixConstants& c, Matrix* xy, Matrix* xz, Matrix* yz)
{
    const double zero = 0.0;
    const double xyMax = field(sil, kXYMax), xyMin = field(sil, kXYMin);
    const double xzMax = field(sil, kXZMax), xzMin = field(sil, kXZMin);
    const double yzMax = field(sil, kYZMax), yzMin = field(sil, kYZMin);

    {   // XY: identity with the translation.
        const double cy = (xzMin + xzMax) * c.half;
        const double cz = (xyMin + xyMax) * c.half;
        const double cx = (yzMin + yzMax) * c.half;
        const double ny0 = (-cy) * zero, nz0 = (-cz) * zero, nx0 = (-cx) * zero;
        const double s = nx0 + ny0;
        identity(xy);
        xy->m[0] = c.one;
        xy->m[5] = c.one;
        xy->m[10] = c.one;
        xy->m[12] = ((ny0 - cx) + nz0) + zero;
        xy->m[13] = ((nx0 - cy) + nz0) + zero;
        xy->m[14] = (s - cz) + zero;
        xy->m[15] = (nz0 + s) + c.one;
    }
    {   // XZ.
        const double cy = (xzMin + xzMax) * c.half;
        const double cz = (xyMin + xyMax) * c.half;
        const double cx = (yzMin + yzMax) * c.half;
        const double ny = -cy, nz = -cz;
        const double ny0 = ny * zero, nz0 = nz * zero, nx0 = (-cx) * zero;
        identity(xz);
        xz->m[0] = c.one;
        xz->m[4] = c.c30;
        xz->m[5] = c.c38;
        xz->m[6] = c.c40;
        xz->m[8] = c.c50;
        xz->m[9] = c.c58;
        xz->m[10] = c.c60;
        xz->m[12] = ((ny0 - cx) + nz0) + zero;
        xz->m[13] = (((ny * c.c38) + nx0) - cz) + zero;
        xz->m[14] = ((cy + nx0) + (nz * c.c38)) + zero;
        xz->m[15] = ((ny0 + nx0) + nz0) + c.one;
    }
    {   // YZ.
        const double cx = (yzMin + yzMax) * c.half;
        const double cy = (xzMin + xzMax) * c.half;
        const double cz = (xyMin + xyMax) * c.half;
        const double nx = -cx, ny = -cy;
        const double nx0 = nx * zero, ny0 = ny * zero, cz0 = cz * zero;
        const double czc = cz * c.c38;
        identity(yz);
        yz->m[0] = c.c70;
        yz->m[1] = c.c78;
        yz->m[2] = c.one;
        yz->m[4] = c.c80;
        yz->m[5] = c.c88;
        yz->m[8] = c.c90;
        yz->m[9] = c.c98;
        yz->m[10] = c.c60;
        yz->m[12] = (((nx * c.c70) - cy) + czc) + zero;
        yz->m[13] = (((cx * c.c38) + (ny * c.c38)) - cz) + zero;
        yz->m[14] = ((ny0 - cx) - czc) + zero;
        yz->m[15] = ((nx0 + ny0) - cz0) + c.one;
    }
}

// AuScVoxels::Count and Insert, draft.diff (auscparts.cpp, hunk C; written for the source fix, not game code).
quint32 Voxels::count() const
{
    quint32 n = 0;
    for (auto it = m_columns.cbegin(); it != m_columns.cend(); ++it)
        n += quint32(it->count(true));
    return n;
}

void Voxels::insert(double x, double y, double z)
{
    if (!m_heights.contains(z))
        m_heights.insert(z, m_heights.size());
    QBitArray& column = m_columns[qMakePair(x, y)];
    if (column.size() < m_heights.size())
        column.resize(m_heights.size());
    column.setBit(m_heights.value(z));
}

bool Voxels::contains(double x, double y, double z) const
{
    const auto c = m_columns.constFind(qMakePair(x, y));
    if (c == m_columns.cend())
        return false;
    const auto h = m_heights.constFind(z);
    return h != m_heights.cend() && *h < c->size() && c->testBit(*h);
}

// The per-plane halves of IsInside (draft.diff hunk A: IsInsideXY, IsInsideXZ, IsInsideYZ). Each keeps the box
// test for its own two axes (auscsilhouette.cpp:83-88; 2.0.9 compares with comisd/jae at 0x18e2344-0x18e23a2:
// on or past a face is outside) and then asks the client's IsPointInSilhouette with the client's matrix.
bool Classifier::plane(const double* p, int which) const
{
    const quint8* s = m_sil;
    switch (which) {
    case 0: // XY
        if (p[0] <= field(s, kYZMin) || p[0] >= field(s, kYZMax) || p[1] <= field(s, kXZMin) || p[1] >= field(s, kXZMax))
            return false;
        return m_fns.pointInSilhouette(p, s + kXYImage, &m_xy);
    case 1: // XZ
        if (p[0] <= field(s, kYZMin) || p[0] >= field(s, kYZMax) || p[2] <= field(s, kXYMin) || p[2] >= field(s, kXYMax))
            return false;
        return m_fns.pointInSilhouette(p, s + kXZImage, &m_xz);
    default: // YZ
        if (p[1] <= field(s, kXZMin) || p[1] >= field(s, kXZMax) || p[2] <= field(s, kXYMin) || p[2] >= field(s, kXYMax))
            return false;
        return m_fns.pointInSilhouette(p, s + kYZImage, &m_yz);
    }
}

// The two tables of draft.diff hunk E (auscparts.cpp, HullVolumeVoxels): for each (x, z), how many of the two
// ends of y pass the XZ test; for each (y, z), how many ends of x pass the YZ test.
bool Classifier::setup(const quint8* sil, const Grid& g, const MatrixConstants& c, const GameFns& fns)
{
    m_sil = sil;
    m_grid = g;
    m_fns = fns;
    m_insideXZ.clear();
    m_insideYZ.clear();
    if (fns.imageIsNull(sil + kXYImage) || fns.imageIsNull(sil + kXZImage) || fns.imageIsNull(sil + kYZImage))
        return false;
    planeMatrices(sil, c, &m_xy, &m_xz, &m_yz);
    const int xn = g.n[0], yn = g.n[1], zn = g.n[2];
    if (xn <= 0 || yn <= 0 || zn <= 0)
        return true;
    m_insideXZ.resize(xn * zn);
    for (int ix = 0; ix < xn; ++ix)
        for (int iz = 0; iz < zn; ++iz) {
            const double first[3] = {gridCoord(g, 0, ix), gridCoord(g, 1, 0), gridCoord(g, 2, iz)};
            const double last[3] = {gridCoord(g, 0, ix), gridCoord(g, 1, yn - 1), gridCoord(g, 2, iz)};
            m_insideXZ[ix * zn + iz] = quint8(int(plane(first, 1)) + int(plane(last, 1)));
        }
    m_insideYZ.resize(yn * zn);
    for (int iy = 0; iy < yn; ++iy)
        for (int iz = 0; iz < zn; ++iz) {
            const double first[3] = {gridCoord(g, 0, 0), gridCoord(g, 1, iy), gridCoord(g, 2, iz)};
            const double last[3] = {gridCoord(g, 0, xn - 1), gridCoord(g, 1, iy), gridCoord(g, 2, iz)};
            m_insideYZ[iy * zn + iz] = quint8(int(plane(first, 2)) + int(plane(last, 2)));
        }
    return true;
}

// XY once per column, at the bottom of the column (draft.diff hunk F).
bool Classifier::xy(int ix, int iy) const
{
    const double p[3] = {gridCoord(m_grid, 0, ix), gridCoord(m_grid, 1, iy), gridCoord(m_grid, 2, 0)};
    return plane(p, 0);
}

Classifier::Verdict Classifier::settle(int ix, int iy, int iz) const
{
    const int zn = m_grid.n[2];
    const int inXZ = m_insideXZ.at(ix * zn + iz);
    const int inYZ = m_insideYZ.at(iy * zn + iz);
    if (inXZ == 0 || inYZ == 0)
        return Outside;
    if (inXZ == 2 && inYZ == 2)
        return Inside;
    return Ask;
}

bool Classifier::ask(int ix, int iy, int iz) const
{
    const double p[3] = {gridCoord(m_grid, 0, ix), gridCoord(m_grid, 1, iy), gridCoord(m_grid, 2, iz)};
    return m_fns.isInside(m_sil, p);
}

bool Classifier::inside(int ix, int iy, int iz) const
{
    if (m_insideXZ.isEmpty() || !xy(ix, iy))
        return false;
    const Verdict v = settle(ix, iy, iz);
    return v == Inside || (v == Ask && ask(ix, iy, iz));
}

// The triple loop of AuScHull::HullVolumeVoxels, OpenShoresMain@1c3109d src/lib/data/designs/auscparts.cpp:9944-9958
// (2.0.9 RVA 0x16b4a18-0x16b4b03 and 0x16b4be0-0x16b4c4d), as draft.diff hunk F rewrites it: the same points
// (min + (ix, iy, iz) * size, in the same arithmetic), the same answers, without the per-point work.
void collect(const quint8* sil, const Grid& g, const MatrixConstants& c, const GameFns& fns, Voxels& out, Stats* stats)
{
    Classifier k;
    if (!k.setup(sil, g, c, fns))
        return;
    Stats local;
    Stats& st = stats ? *stats : local;
    for (int ix = 0; ix < g.n[0]; ++ix) {
        const double x = gridCoord(g, 0, ix);
        for (int iy = 0; iy < g.n[1]; ++iy) {
            st.points += quint64(g.n[2] > 0 ? g.n[2] : 0);
            if (g.n[2] <= 0)
                continue;
            if (!k.xy(ix, iy)) {
                ++st.columnsOut;
                continue;
            }
            const double y = gridCoord(g, 1, iy);
            for (int iz = 0; iz < g.n[2]; ++iz) {
                const Classifier::Verdict v = k.settle(ix, iy, iz);
                if (v == Classifier::Outside)
                    continue;
                if (v == Classifier::Inside)
                    ++st.settledIn;
                else
                    ++st.asked;
                if (v == Classifier::Inside || k.ask(ix, iy, iz))
                    out.insert(x, y, gridCoord(g, 2, iz));
            }
        }
    }
}

} // namespace hullvoxels
