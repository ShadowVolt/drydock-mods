// SPDX-License-Identifier: MIT
#include "building.h"

#include "core/binding.h"
#include "core/swap.h"
#include "faces.h"
#include "tags.h"

#include <QMutexLocker>
#include <QString>

#include <cmath>

namespace game {

namespace {

constexpr const char* kBdTable = "_ZTV4DaBd";
constexpr const char* kBdRenderLast =
    "_ZN4DaBd10RenderLastERK11AuMatrix4x4R16AuAtomRenderInfoR17AuModelMatrixHashPK8DaPersonR10DaAtomListSB_SB_SB_SB_SB_";
constexpr const char* kBdLockDesign = "_ZNK4DaBd10LockDesignEv";
constexpr const char* kBdUnlockDesign = "_ZNK4DaBd12UnlockDesignEv";
constexpr const char* kBdDesignParts = "_ZNK10AuBdDesign5PartsEv";
constexpr const char* kBdDesignId = "_ZNK10AuBdDesign2IdEv";

} // namespace

Buildings::~Buildings()
{
    removeRenderHook();
}

void Buildings::bind(const Binding& game)
{
    removeRenderHook();

    m_table = game.table(kBdTable);
    m_origRender = game.fn(kBdRenderLast);
    m_renderSlot = (m_table && m_origRender) ? game.slotOf(kBdTable, kBdRenderLast) : -1;
    if (m_renderSlot < 0)
        m_origRender = 0;

    m_lockDesign = reinterpret_cast<const void* (*)(const void*)>(game.fn(kBdLockDesign));
    m_unlockDesign = reinterpret_cast<void (*)(const void*)>(game.fn(kBdUnlockDesign));
    m_designParts = reinterpret_cast<const void* (*)(const void*)>(game.fn(kBdDesignParts));
    m_designId = reinterpret_cast<uint32_t (*)(const void*)>(game.fn(kBdDesignId));
    m_partPack = reinterpret_cast<QByteArray (*)(const void*)>(game.fn(game::kPartPack));
    m_partGroupOffset = game.at().partGroup;
}

OsmBuilding Buildings::handleFor(const void* bd)
{
    if (!bd)
        return 0;
    const quintptr key = reinterpret_cast<quintptr>(bd);

    QMutexLocker locker(&m_lock);
    const auto it = m_byPtr.constFind(key);
    if (it != m_byPtr.constEnd())
        return it.value();

    OsmBuilding id = m_nextHandle++;
    if (id == 0)
        id = m_nextHandle++;
    Entry entry;
    entry.ptr = bd;
    m_byPtr.insert(key, id);
    m_entries.insert(id, entry);
    return id;
}

bool Buildings::aboard(OsmBuilding id) const
{
    if (!id)
        return false;
    QMutexLocker locker(&m_lock);
    const auto it = m_entries.constFind(id);
    if (it == m_entries.constEnd())
        return false;
    return it.value().inside;
}

void Buildings::setAboard(OsmBuilding id, bool inside)
{
    if (!id)
        return;
    QMutexLocker locker(&m_lock);
    Entry& entry = m_entries[id];
    entry.inside = inside;
}

void Buildings::updateAboard(OsmBuilding id, uint32_t bdAtomId, uint32_t playerParentId)
{
    setAboard(id, bdAtomId != 0 && playerParentId == bdAtomId);
}

void Buildings::setAboardForTest(OsmBuilding id, bool inside)
{
    setAboard(id, inside);
}

bool Buildings::readBuildingParts(const void* bd, const Binding& game, uint32_t* designIdOut, QVector<QByteArray>* packedPartsOut)
{
    if (!bd || (!designIdOut && !packedPartsOut))
        return false;

    const auto lockFn = m_lockDesign ? m_lockDesign : reinterpret_cast<const void* (*)(const void*)>(game.fn(kBdLockDesign));
    const auto unlockFn = m_unlockDesign ? m_unlockDesign : reinterpret_cast<void (*)(const void*)>(game.fn(kBdUnlockDesign));
    const auto partsFn = m_designParts ? m_designParts : reinterpret_cast<const void* (*)(const void*)>(game.fn(kBdDesignParts));
    const auto idFn = m_designId ? m_designId : reinterpret_cast<uint32_t (*)(const void*)>(game.fn(kBdDesignId));
    const auto packFn = m_partPack ? m_partPack : reinterpret_cast<QByteArray (*)(const void*)>(game.fn(game::kPartPack));
    const int groupOff = m_partGroupOffset ? m_partGroupOffset : game.at().partGroup;

    if (!lockFn || !unlockFn || !partsFn || !packFn || groupOff <= 0)
        return false;

    struct UnlockGuard
    {
        void (*fn)(const void*) = nullptr;
        const void* bd = nullptr;
        ~UnlockGuard()
        {
            if (fn && bd)
                fn(bd);
        }
    };

    const void* const design = lockFn(bd);
    const UnlockGuard unlock{unlockFn, bd};
    if (!design)
        return false;

    const auto* parts = static_cast<const QHash<quint16, const void*>*>(partsFn(design));
    if (!parts)
        return false;
    const int partCount = parts->size();
    if (partCount < 0 || partCount > 0x10000)
        return false;

    const uint32_t designId = idFn ? idFn(design) : 0u;
    const OsmBuilding id = handleFor(bd);

    if (id != 0) {
        QMutexLocker locker(&m_lock);
        const auto it = m_entries.constFind(id);
        if (it != m_entries.constEnd() && it.value().hasCachedParts && it.value().cachedPartCount == partCount &&
            (designId != 0 && it.value().cachedDesignId == designId)) {
            if (designIdOut)
                *designIdOut = it.value().cachedDesignId;
            if (packedPartsOut)
                *packedPartsOut = it.value().cachedPackedParts;
            return true;
        }
    }

    QVector<QByteArray> packed;
    for (auto it = parts->cbegin(); it != parts->cend(); ++it) {
        const void* const part = it.value();
        if (!part)
            continue;
        const QString& group = *reinterpret_cast<const QString*>(static_cast<const char*>(part) + groupOff);
        if (ship::mayHaveDisplayTag(group))
            packed.append(packFn(part));
    }

    if (id != 0) {
        QMutexLocker locker(&m_lock);
        Entry& entry = m_entries[id];
        entry.hasCachedParts = true;
        entry.cachedDesignId = designId;
        entry.cachedPartCount = partCount;
        entry.cachedPackedParts = packed;
    }

    if (designIdOut)
        *designIdOut = designId;
    if (packedPartsOut)
        *packedPartsOut = std::move(packed);
    return true;
}

void Buildings::setOrigin(OsmBuilding id, const float origin[3])
{
    if (!id || !origin)
        return;
    QMutexLocker locker(&m_lock);
    Entry& entry = m_entries[id];
    for (int i = 0; i < 3; ++i)
        entry.origin[i] = std::isfinite(origin[i]) ? origin[i] : 0.f;
}

void Buildings::placeOf(OsmBuilding id, const ship::Face& face, float out[3]) const
{
    if (!out)
        return;
    float ox = 0.f, oy = 0.f, oz = 0.f;
    if (id) {
        QMutexLocker locker(&m_lock);
        const auto it = m_entries.constFind(id);
        if (it != m_entries.constEnd()) {
            ox = it.value().origin[0];
            oy = it.value().origin[1];
            oz = it.value().origin[2];
        }
    }
    const double raw[3] = {
        double(ox) + face.toShip[3],
        double(oy) + face.toShip[7],
        double(oz) + face.toShip[11],
    };
    for (int i = 0; i < 3; ++i)
        out[i] = std::isfinite(raw[i]) ? float(raw[i]) : 0.f;
}

bool Buildings::installRenderHook(void* replacement, void** originalOut)
{
    if (!replacement || !m_table || m_renderSlot < 0 || !m_origRender || m_hooked)
        return false;

    QString why;
    if (!swapSlot(m_table, m_renderSlot, m_origRender, reinterpret_cast<quintptr>(replacement), &why))
        return false;

    m_installedReplacement = reinterpret_cast<quintptr>(replacement);
    m_hooked = true;
    if (originalOut)
        *originalOut = reinterpret_cast<void*>(m_origRender);
    return true;
}

void Buildings::removeRenderHook()
{
    if (!m_hooked)
        return;

    QString why;
    swapSlot(m_table, m_renderSlot, m_installedReplacement, m_origRender, &why);
    m_hooked = false;
    m_installedReplacement = 0;
}

void Buildings::forget(OsmBuilding id)
{
    if (!id)
        return;
    QMutexLocker locker(&m_lock);
    const auto it = m_entries.find(id);
    if (it == m_entries.end())
        return;
    if (it.value().ptr)
        m_byPtr.remove(reinterpret_cast<quintptr>(it.value().ptr));
    m_entries.erase(it);
}

} // namespace game
