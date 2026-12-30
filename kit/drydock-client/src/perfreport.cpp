// SPDX-License-Identifier: MIT
#include "perfreport.h"

#include <QHash>
#include <QSet>
#include <QStringList>

#include <algorithm>
#include <cstdlib>
#include <cxxabi.h>

namespace perf {

namespace {

QVector<Counted> topOf(const QHash<QString, int>& counts, int keep)
{
    QVector<Counted> all;
    all.reserve(counts.size());
    for (auto it = counts.constBegin(); it != counts.constEnd(); ++it)
        all.push_back({it.key(), it.value()});
    std::sort(all.begin(), all.end(), [](const Counted& a, const Counted& b) {
        return a.count != b.count ? a.count > b.count : a.name < b.name;
    });
    if (all.size() > keep)
        all.resize(keep);
    return all;
}

QString pct(int count, int total)
{
    return total > 0 ? QString::number(100.0 * count / total, 'f', 1) + QLatin1Char('%') : QStringLiteral("-");
}

QString hex(quint64 v)
{
    return QStringLiteral("0x") + QString::number(v, 16);
}

} // namespace

Profile aggregate(const Sample* samples, int n, const NameFn& name, int topFunctions, int topStacks)
{
    Profile p;
    p.samples = n;
    QHash<quint64, QString> inner, caller; // an address is named once per profile
    auto nameOf = [&](quint64 ip, bool isCaller) -> const QString& {
        QHash<quint64, QString>& cache = isCaller ? caller : inner;
        auto it = cache.find(ip);
        if (it == cache.end())
            it = cache.insert(ip, name(ip, isCaller));
        return it.value();
    };

    QHash<QString, int> excl, incl, stacks;
    for (int i = 0; i < n; ++i) {
        const Sample& s = samples[i];
        const int depth = qMin<int>(s.depth, kMaxDepth);
        if (depth == 0)
            continue;
        ++p.usable;
        QStringList names;
        names.reserve(depth);
        for (int f = 0; f < depth; ++f)
            names.push_back(nameOf(s.ip[f], f > 0));
        ++excl[names.first()];
        QSet<QString> seen;
        for (const QString& nm : names) {
            if (!seen.contains(nm)) {
                seen.insert(nm);
                ++incl[nm];
            }
        }
        QStringList outerFirst;
        outerFirst.reserve(depth + 1);
        if (s.truncated) {
            outerFirst.push_back(QStringLiteral("..."));
            ++p.truncatedStacks;
        }
        for (int f = depth - 1; f >= 0; --f)
            outerFirst.push_back(names[f]);
        ++stacks[outerFirst.join(QLatin1Char(';'))];
    }
    p.exclusive = topOf(excl, topFunctions);
    p.inclusive = topOf(incl, topFunctions);
    p.stacks = topOf(stacks, topStacks);
    return p;
}

QString utcStamp(const QDateTime& when)
{
    return when.toUTC().toString(Qt::ISODate);
}

QString formatBlock(const FrameInfo& info, const Profile& p)
{
    QString out;
    out += QStringLiteral("%1 long frame #%2: %3 ms%4 (began %5, threshold %6 ms)\r\n")
               .arg(utcStamp(info.end))
               .arg(info.number)
               .arg(info.frameMs, 0, 'f', 1)
               .arg(info.capped ? QStringLiteral(", still running when sampling stopped at its cap") : QString())
               .arg(info.start.toUTC().toString(QStringLiteral("yyyy-MM-ddTHH:mm:ss.zzz")) + QLatin1Char('Z'))
               .arg(info.thresholdMs);
    out += QStringLiteral("  samples %1 usable of %2 taken, %3 skipped, longest hold of the thread %4 us, %5 slow hold(s) dropped")
               .arg(p.usable).arg(p.samples + info.skipped).arg(info.skipped).arg(info.maxSuspendUs).arg(info.slowHolds);
    if (p.truncatedStacks)
        out += QStringLiteral(", %1 stack(s) cut at %2 frames").arg(p.truncatedStacks).arg(kMaxDepth);
    out += QStringLiteral("\r\n");
    auto list = [&](const char* title, const QVector<Counted>& v) {
        out += QStringLiteral("  %1\r\n").arg(QLatin1String(title));
        for (const Counted& c : v)
            out += QStringLiteral("    %1 %2  %3\r\n").arg(c.count, 6).arg(pct(c.count, p.usable), 6).arg(c.name);
    };
    list("exclusive (the function the thread was executing):", p.exclusive);
    list("inclusive (the function was somewhere on the stack):", p.inclusive);
    list("stacks (outermost first):", p.stacks);
    out += QStringLiteral("\r\n");
    return out;
}

QString demangle(const QByteArray& mangled)
{
    if (mangled.startsWith("_Z")) {
        int status = 0;
        char* d = abi::__cxa_demangle(mangled.constData(), nullptr, nullptr, &status);
        if (d && status == 0) {
            const QString r = QString::fromUtf8(d);
            std::free(d);
            return r;
        }
        std::free(d);
    }
    return QString::fromLatin1(mangled);
}

QString shortName(const QString& s)
{
    static const QString anon = QStringLiteral("(anonymous namespace)");
    int angle = 0, brace = 0;
    for (int i = 0; i < s.size(); ++i) {
        const QChar c = s[i];
        if (c == QLatin1Char('<')) {
            ++angle;
        } else if (c == QLatin1Char('>')) {
            if (angle > 0)
                --angle;
        } else if (c == QLatin1Char('{')) {
            ++brace;
        } else if (c == QLatin1Char('}')) {
            if (brace > 0)
                --brace;
        } else if (c == QLatin1Char('o') && angle == 0 && brace == 0 && s.midRef(i).startsWith(QLatin1String("operator")) &&
                   (i == 0 || !(s[i - 1].isLetterOrNumber() || s[i - 1] == QLatin1Char('_'))) &&
                   (i + 8 >= s.size() || !(s[i + 8].isLetterOrNumber() || s[i + 8] == QLatin1Char('_')))) {
            // operator<, operator<<, operator->, ...: the symbol isn't a template bracket.
            int j = i + 8;
            while (j < s.size() && QStringLiteral("<>=!+-*/%&|^~[],").contains(s[j]))
                ++j;
            i = j - 1;
        } else if (c == QLatin1Char('(') && angle == 0 && brace == 0) {
            if (s.midRef(i).startsWith(anon)) {
                i += anon.size() - 1;
                continue;
            }
            if (s.leftRef(i).endsWith(QLatin1String("operator")) && i + 1 < s.size() && s[i + 1] == QLatin1Char(')')) {
                ++i; // operator()
                continue;
            }
            return s.left(i);
        }
    }
    return s;
}

void WorstFrames::add(const FrameInfo& info, const Profile& p)
{
    ++m_count;
    m_totalMs += info.frameMs;
    Entry e;
    e.info = info;
    e.usable = p.usable;
    e.exclusive = p.exclusive.mid(0, 3);
    e.inclusive = p.inclusive.mid(0, 5);
    m_entries.push_back(e);
    std::stable_sort(m_entries.begin(), m_entries.end(),
                     [](const Entry& a, const Entry& b) { return a.info.frameMs > b.info.frameMs; });
    if (m_entries.size() > m_keep)
        m_entries.resize(m_keep);
}

QString WorstFrames::text(const QDateTime& sessionStart) const
{
    QString out;
    out += QStringLiteral("long-frame sampler, session from %1\r\n").arg(utcStamp(sessionStart));
    out += QStringLiteral("%1 long frame(s) so far, %2 ms in total; the %3 longest:\r\n\r\n")
               .arg(m_count).arg(m_totalMs, 0, 'f', 0).arg(m_entries.size());
    for (const Entry& e : m_entries) {
        out += QStringLiteral("%1 frame #%2: %3 ms, %4 samples\r\n")
                   .arg(utcStamp(e.info.end)).arg(e.info.number).arg(e.info.frameMs, 0, 'f', 1).arg(e.usable);
        for (const Counted& c : e.exclusive)
            out += QStringLiteral("    executing %1  %2  %3\r\n").arg(c.count, 6).arg(pct(c.count, e.usable), 6).arg(c.name);
        for (const Counted& c : e.inclusive)
            out += QStringLiteral("    on stack  %1  %2  %3\r\n").arg(c.count, 6).arg(pct(c.count, e.usable), 6).arg(c.name);
        out += QStringLiteral("\r\n");
    }
    return out;
}

void AddressResolver::setExe(quint64 exeBase, const CoffSymbols* exeSymbols)
{
    m_exeBase = exeBase;
    m_exe = exeSymbols;
}

void AddressResolver::setModules(const QVector<Module>& modules)
{
    m_modules = modules;
    std::sort(m_modules.begin(), m_modules.end(), [](const Module& a, const Module& b) { return a.base < b.base; });
}

QString AddressResolver::name(quint64 ip, bool caller) const
{
    const quint64 addr = (caller && ip > 0) ? ip - 1 : ip;
    auto it = std::upper_bound(m_modules.begin(), m_modules.end(), addr,
                               [](quint64 v, const Module& m) { return v < m.base; });
    if (it == m_modules.begin())
        return QStringLiteral("?") + hex(ip);
    --it;
    if (addr >= it->base + it->size)
        return QStringLiteral("?") + hex(ip);

    const quint64 fs = m_funcStart ? m_funcStart(addr) : 0;
    const bool haveStart = fs >= it->base && fs < it->base + it->size && fs <= addr;
    const quint64 at = haveStart ? fs : addr;
    const quint32 rva = quint32(at - it->base);
    if (it->base == m_exeBase && m_exe) {
        QByteArray sym;
        quint32 off = 0;
        if (m_exe->nearest(rva, &sym, &off)) {
            QString nm = shortName(demangle(sym));
            if (!haveStart && off)
                nm += QStringLiteral("+") + hex(off);
            return nm;
        }
    }
    return it->name + QStringLiteral("+") + hex(rva);
}

} // namespace perf
