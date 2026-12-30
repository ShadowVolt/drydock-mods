// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE): the packed form of a part.
#include "hull.h"

#include "calls.h"
#include "core/binding.h"
#include "design.h"
#include "faces.h"
#include "modlimits.h"

#include <QElapsedTimer>
#include <QMutexLocker>
#include <QThread>
#include <QWaitCondition>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

namespace ship {

namespace {

constexpr int kPartHull = 4;

class Worker final : public QThread
{
public:
    explicit Worker(std::function<void()> run) : m_run(std::move(run)) {}

protected:
    void run() override { m_run(); }

private:
    std::function<void()> m_run;
};

} // namespace

struct Hulls::Hull
{
    uint32_t design = 0;
    QVector<quint16> partIds;   // drawing thread only
    int nextPart = 0;           // drawing thread only
    bool listed = false;        // drawing thread only
    bool allCopied = false;     // drawing thread only
    QVector<QByteArray> packed; // copied on drawing thread, moved to worker
    QVector<float> xyz;         // written by worker, read under m_lock when isReady
    bool isReady = false;       // guarded by m_lock
    std::atomic<bool> cancelled{false};
};

struct Hulls::Queue
{
    QMutex lock;
    QWaitCondition wake;
    QVector<std::shared_ptr<Hull>> pending;
    bool stop = false;
};

bool trianglesOfPacked(const QByteArray& packed, QVector<float>* xyz)
{
    if (!xyz)
        return false;
    PackedPart pp;
    QVector<float> found;
    const bool ok = readPacked(packed, &pp, [&found](const PackedCorner c[3], float opacity) {
        if (!(opacity > 0.f) || uint32_t(found.size() / 9) >= limits::kTriangles)
            return;
        // Skip degenerate triangles.
        const double ax = c[2].at[0] - c[0].at[0], ay = c[2].at[1] - c[0].at[1], az = c[2].at[2] - c[0].at[2];
        const double bx = c[1].at[0] - c[0].at[0], by = c[1].at[1] - c[0].at[1], bz = c[1].at[2] - c[0].at[2];
        const double nx = ay * bz - az * by, ny = az * bx - ax * bz, nz = ax * by - ay * bx;
        const double area2 = nx * nx + ny * ny + nz * nz;
        if (!(area2 > 0.0) || !std::isfinite(area2))
            return;
        // API expects counterclockwise seen from outside; game stores clockwise (glFrontFace(GL_CW)).
        // Swap corners 1 and 2 to preserve the outward normal.
        const PackedCorner* order[3] = {&c[0], &c[2], &c[1]};
        for (const PackedCorner* corner : order) {
            found.append(float(corner->at[0]));
            found.append(float(corner->at[1]));
            found.append(float(corner->at[2]));
        }
    });
    if (!ok)
        return false;
    if (pp.isOmitted)
        return true;
    *xyz += found;
    return true;
}

Hulls::Hulls(const Binding& game, std::function<void(const QString&)> log)
    : m_game(game), m_log(std::move(log)), m_queue(std::make_shared<Queue>())
{
}

Hulls::~Hulls()
{
    if (m_queue) {
        QMutexLocker locked(&m_queue->lock);
        m_queue->stop = true;
        for (const auto& h : qAsConst(m_queue->pending))
            h->cancelled.store(true);
        m_queue->pending.clear();
        m_queue->wake.wakeAll();
    }
    if (m_thread)
        m_thread->wait();
}

uint32_t Hulls::triangles(OsmShip ship, uint32_t first, float* xyz, uint32_t most)
{
    if (!ship)
        return 0;
    QMutexLocker locked(&m_lock);
    const auto it = m_byShip.constFind(ship);
    if (it == m_byShip.constEnd()) {
        // First request for this ship: ask drawn() to copy its hull parts.
        m_byShip.insert(ship, 0);
        return 0;
    }
    const uint32_t design = it.value();
    if (!design)
        return 0;
    const auto dit = m_byDesign.constFind(design);
    if (dit == m_byDesign.constEnd() || !dit.value()->isReady)
        return 0;
    const QVector<float>& tris = dit.value()->xyz;
    const uint32_t total = uint32_t(tris.size() / 9);
    if (xyz && most > 0 && first < total) {
        const uint32_t count = std::min(most, total - first);
        std::memcpy(xyz, tris.constData() + size_t(first) * 9, size_t(count) * 9 * sizeof(float));
    }
    return total;
}

void Hulls::drawn(OsmShip ship, const DaSc* game, uint32_t design)
{
    if (!ship || !game || !m_game.build())
        return;

    std::shared_ptr<Hull> hull;
    {
        QMutexLocker locked(&m_lock);
        const auto sit = m_byShip.find(ship);
        if (sit == m_byShip.end())
            return; // Nobody asked for this ship's triangles.
        const uint32_t was = sit.value();
        if (was != design) {
            sit.value() = design;
            if (was && !m_byShip.values().contains(was)) {
                if (const auto old = m_byDesign.take(was))
                    old->cancelled.store(true);
            }
        }
        if (!design)
            return;
        auto dit = m_byDesign.find(design);
        if (dit == m_byDesign.end()) {
            hull = std::make_shared<Hull>();
            hull->design = design;
            m_byDesign.insert(design, hull);
        } else {
            hull = dit.value();
        }
        if (hull->isReady || hull->allCopied)
            return;
    }

    // Copy hull parts outside m_lock, bounded by limits::kHullMs per frame.
    const DesignCalls calls(m_game);
    if (!calls.lock || !calls.unlock || !calls.parts || !calls.pack || calls.type < 0)
        return;

    QElapsedTimer timer;
    timer.start();
    {
        const HeldDesign held(calls, game);
        const QHash<quint16, const void*>* parts = held.parts();
        if (!parts)
            return;
        if (!hull->listed) {
            hull->partIds.clear();
            for (auto it = parts->cbegin(); it != parts->cend(); ++it) {
                const void* const part = it.value();
                if (!part)
                    continue;
                const int type = entryOf<int (*)(const void*)>(part, calls.type)(part) & 0xff;
                if (type == kPartHull)
                    hull->partIds.append(it.key());
            }
            std::sort(hull->partIds.begin(), hull->partIds.end());
            hull->nextPart = 0;
            hull->listed = true;
        }
        int copiedNow = 0;
        while (hull->nextPart < hull->partIds.size()) {
            const quint16 pid = hull->partIds[hull->nextPart++];
            const void* const part = parts->value(pid, nullptr);
            if (part)
                hull->packed.append(calls.pack(part));
            ++copiedNow;
            if (copiedNow > 0 && double(timer.nsecsElapsed()) / 1e6 >= limits::kHullMs)
                break;
        }
        if (hull->nextPart < hull->partIds.size())
            return;
    }

    // All hull parts copied: hand copies to the worker thread.
    hull->allCopied = true;
    hull->partIds.clear();
    if (!m_thread) {
        std::shared_ptr<Queue> queue = m_queue;
        QMutex* stateLock = &m_lock;
        auto log = m_log;
        m_thread = std::make_unique<Worker>([queue, stateLock, log] {
            for (;;) {
                std::shared_ptr<Hull> job;
                {
                    QMutexLocker ql(&queue->lock);
                    while (!queue->stop && queue->pending.isEmpty())
                        queue->wake.wait(&queue->lock);
                    if (queue->stop)
                        return;
                    job = queue->pending.takeFirst();
                }
                if (job->cancelled.load()) {
                    job->packed.clear();
                    continue;
                }
                QVector<float> out;
                QVector<QByteArray> copies;
                copies.swap(job->packed);
                bool capped = false;
                for (const QByteArray& bytes : qAsConst(copies)) {
                    if (job->cancelled.load())
                        break;
                    QVector<float> one;
                    if (!trianglesOfPacked(bytes, &one))
                        continue;
                    const uint32_t have = uint32_t(out.size() / 9);
                    if (have >= limits::kTriangles) {
                        capped = true;
                        break;
                    }
                    const uint32_t take = std::min(uint32_t(one.size() / 9), limits::kTriangles - have);
                    if (take < uint32_t(one.size() / 9)) {
                        one.resize(int(take * 9));
                        capped = true;
                    }
                    out += one;
                }
                copies.clear();
                if (capped && log)
                    log(QStringLiteral("hull triangles capped at %1").arg(limits::kTriangles));
                if (!job->cancelled.load()) {
                    QMutexLocker sl(stateLock);
                    job->xyz = std::move(out);
                    job->isReady = true;
                }
            }
        });
        m_thread->start();
    }
    {
        QMutexLocker ql(&m_queue->lock);
        m_queue->pending.append(hull);
        m_queue->wake.wakeOne();
    }
}

void Hulls::forget(OsmShip ship)
{
    QMutexLocker locked(&m_lock);
    const auto it = m_byShip.find(ship);
    if (it == m_byShip.end())
        return;
    const uint32_t design = it.value();
    m_byShip.erase(it);
    if (design && !m_byShip.values().contains(design)) {
        if (const auto old = m_byDesign.take(design))
            old->cancelled.store(true);
    }
}

} // namespace ship
