// SPDX-License-Identifier: MIT
#include "coffsymbols.h"

#include <algorithm>
#include <cstring>

namespace {

template <typename T>
bool readAt(const QByteArray& f, qint64 off, T* out)
{
    if (off < 0 || off + qint64(sizeof(T)) > f.size())
        return false;
    std::memcpy(out, f.constData() + off, sizeof(T));
    return true;
}

} // namespace

bool CoffSymbols::load(const QByteArray& f, QString* error)
{
#ifndef _WIN32
    Q_UNUSED(f);
    if (error)
        *error = QStringLiteral("COFF symbols are only available on Windows");
    return false;
#else
    auto fail = [&](const char* why) {
        if (error)
            *error = QString::fromLatin1(why);
        m_byName.clear();
        m_sorted.clear();
        m_code.clear();
        m_sections.clear();
        return false;
    };

    if (f.size() < 0x40 || f[0] != 'M' || f[1] != 'Z')
        return fail("not a PE file (no MZ header)");
    quint32 pe = 0;
    if (!readAt(f, 0x3c, &pe) || qint64(pe) + 24 > f.size())
        return fail("PE header offset is outside the file");
    if (std::memcmp(f.constData() + pe, "PE\0\0", 4) != 0)
        return fail("no PE signature");

    const qint64 fh = qint64(pe) + 4; // IMAGE_FILE_HEADER
    quint16 machine = 0, nsec = 0, optSize = 0;
    quint32 ts = 0, symPtr = 0, nsym = 0;
    readAt(f, fh + 0, &machine);
    readAt(f, fh + 2, &nsec);
    readAt(f, fh + 4, &ts);
    readAt(f, fh + 8, &symPtr);
    readAt(f, fh + 12, &nsym);
    readAt(f, fh + 16, &optSize);
    if (machine != 0x8664)
        return fail("not an x86-64 image");

    const qint64 opt = fh + 20;
    quint16 magic = 0;
    if (!readAt(f, opt, &magic) || magic != 0x20b)
        return fail("not a PE32+ optional header");
    if (!readAt(f, opt + 24, &m_imageBase) || !readAt(f, opt + 56, &m_sizeOfImage))
        return fail("optional header is truncated");
    m_timestamp = ts;

    const qint64 sh = opt + optSize;
    m_sections.clear();
    for (int i = 0; i < nsec; ++i) {
        Section s;
        quint32 flags = 0;
        if (!readAt(f, sh + i * 40 + 8, &s.vsize) || !readAt(f, sh + i * 40 + 12, &s.va) ||
            !readAt(f, sh + i * 40 + 36, &flags))
            return fail("section table is truncated");
        s.code = (flags & (0x20u | 0x20000000u)) != 0;
        m_sections.push_back(s);
    }

    if (symPtr == 0 || nsym == 0)
        return fail("the image has no COFF symbol table (stripped build)");
    const qint64 strTab = qint64(symPtr) + qint64(nsym) * 18;
    quint32 strSize = 0;
    if (!readAt(f, strTab, &strSize) || strTab + strSize > f.size())
        return fail("COFF string table is outside the file");

    m_byName.clear();
    m_sorted.clear();
    m_code.clear();
    m_byName.reserve(int(nsym / 2));
    for (quint32 i = 0; i < nsym; ++i) {
        const qint64 rec = qint64(symPtr) + qint64(i) * 18;
        quint32 value = 0;
        qint16 secNum = 0;
        quint8 storage = 0, aux = 0;
        readAt(f, rec + 8, &value);
        readAt(f, rec + 12, &secNum);
        readAt(f, rec + 16, &storage);
        readAt(f, rec + 17, &aux);

        QByteArray name;
        quint32 zero = 0, off = 0;
        readAt(f, rec, &zero);
        if (zero == 0) {
            readAt(f, rec + 4, &off);
            if (off < 4 || off >= strSize)
                return fail("symbol name offset is outside the string table");
            const char* s = f.constData() + strTab + off;
            name = QByteArray(s, int(qstrnlen(s, strSize - off)));
        } else {
            const char* s = f.constData() + rec;
            name = QByteArray(s, int(qstrnlen(s, 8)));
        }

        if (secNum >= 1 && secNum <= m_sections.size() && (storage == 2 || storage == 3)) {
            const quint32 r = m_sections[secNum - 1].va + value;
            if (!name.isEmpty() && !m_byName.contains(name))
                m_byName.insert(name, r);
            m_sorted.push_back(r);
            if (m_sections[secNum - 1].code && !name.isEmpty() && name[0] != '.')
                m_code.push_back({r, name});
        }
        i += aux;
    }
    std::stable_sort(m_code.begin(), m_code.end(),
                     [](const CodeSymbol& a, const CodeSymbol& b) { return a.rva < b.rva; });
    std::sort(m_sorted.begin(), m_sorted.end());
    m_sorted.erase(std::unique(m_sorted.begin(), m_sorted.end()), m_sorted.end());
    if (m_byName.isEmpty())
        return fail("the COFF symbol table has no defined symbols");
    return true;
#endif
}

quint32 CoffSymbols::rva(const QByteArray& name) const
{
    return m_byName.value(name, 0);
}

quint32 CoffSymbols::functionEnd(quint32 r) const
{
    auto it = std::upper_bound(m_sorted.begin(), m_sorted.end(), r);
    quint32 end = 0;
    for (const Section& s : m_sections) {
        if (r >= s.va && r < s.va + s.vsize) {
            end = s.va + s.vsize;
            break;
        }
    }
    if (it != m_sorted.end() && (end == 0 || *it < end))
        end = *it;
    return end;
}

bool CoffSymbols::nearest(quint32 r, QByteArray* name, quint32* offset) const
{
    const Section* sec = nullptr;
    for (const Section& s : m_sections) {
        if (s.code && r >= s.va && r < s.va + s.vsize) {
            sec = &s;
            break;
        }
    }
    if (!sec)
        return false;
    auto it = std::upper_bound(m_code.begin(), m_code.end(), r,
                               [](quint32 v, const CodeSymbol& s) { return v < s.rva; });
    if (it == m_code.begin())
        return false;
    --it;
    if (it->rva < sec->va)
        return false;
    // Several names can share an address; report the first one in the file.
    it = std::lower_bound(m_code.begin(), it + 1, it->rva, [](const CodeSymbol& s, quint32 v) { return s.rva < v; });
    if (name)
        *name = it->name;
    if (offset)
        *offset = r - it->rva;
    return true;
}
