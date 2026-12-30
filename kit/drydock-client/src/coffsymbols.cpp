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

bool containsCold(const QByteArray& name)
{
    return name.contains(".cold");
}

bool parseNoteBuildId(const char* ptr, size_t size, QString* outHex)
{
    size_t pos = 0;
    while (pos + 12 <= size) {
        quint32 namesz = 0, descsz = 0, type = 0;
        std::memcpy(&namesz, ptr + pos, 4);
        std::memcpy(&descsz, ptr + pos + 4, 4);
        std::memcpy(&type, ptr + pos + 8, 4);
        pos += 12;
        const size_t namePad = (size_t(namesz) + 3u) & ~size_t(3u);
        const size_t descPad = (size_t(descsz) + 3u) & ~size_t(3u);
        if (pos + namePad > size || pos + namePad + descPad > size)
            return false;
        if (type == 3u /* NT_GNU_BUILD_ID */ && namesz == 4u && std::memcmp(ptr + pos, "GNU\0", 4) == 0 && descsz > 0) {
            *outHex = QString::fromLatin1(QByteArray(ptr + pos + namePad, int(descsz)).toHex());
            return true;
        }
        pos += namePad + descPad;
    }
    return false;
}

} // namespace

bool CoffSymbols::load(const QByteArray& f, QString* error)
{
    auto fail = [&](const char* why) {
        if (error)
            *error = QString::fromLatin1(why);
        m_byName.clear();
        m_symSizes.clear();
        m_sorted.clear();
        m_code.clear();
        m_sections.clear();
        m_sectionInfos.clear();
        m_buildId.clear();
        m_isElf = false;
        m_timestamp = 0;
        m_imageBase = 0;
        m_sizeOfImage = 0;
        return false;
    };

    // ELF64 x86-64 (Linux client) path.
    if (f.size() >= 64 && quint8(f[0]) == 0x7f && f[1] == 'E' && f[2] == 'L' && f[3] == 'F') {
        if (quint8(f[4]) != 2 || quint8(f[5]) != 1)
            return fail("not a 64-bit little-endian ELF image");
        quint16 machine = 0, phentsize = 0, phnum = 0, shentsize = 0, shnum = 0, shstrndx = 0;
        quint64 phoff = 0, shoff = 0;
        readAt(f, 18, &machine);
        readAt(f, 32, &phoff);
        readAt(f, 40, &shoff);
        readAt(f, 54, &phentsize);
        readAt(f, 56, &phnum);
        readAt(f, 58, &shentsize);
        readAt(f, 60, &shnum);
        readAt(f, 62, &shstrndx);
        if (machine != 62 /* EM_X86_64 */)
            return fail("not an x86-64 ELF image");
        if (shentsize < 64 || shnum == 0 || qint64(shoff) + qint64(shnum) * shentsize > f.size())
            return fail("ELF section table is invalid");

        m_isElf = true;
        m_timestamp = 0;
        m_imageBase = 0;
        m_sizeOfImage = 0;
        m_buildId.clear();
        m_sections.clear();
        m_sectionInfos.clear();
        m_byName.clear();
        m_symSizes.clear();
        m_sorted.clear();
        m_code.clear();

        if (phentsize >= 56 && qint64(phoff) + qint64(phnum) * phentsize <= f.size()) {
            quint64 maxEnd = 0;
            for (quint16 i = 0; i < phnum; ++i) {
                const qint64 p = qint64(phoff) + qint64(i) * phentsize;
                quint32 pType = 0;
                quint64 pOffset = 0, pVaddr = 0, pFilesz = 0, pMemsz = 0;
                readAt(f, p + 0, &pType);
                readAt(f, p + 8, &pOffset);
                readAt(f, p + 16, &pVaddr);
                readAt(f, p + 32, &pFilesz);
                readAt(f, p + 40, &pMemsz);
                if (pType == 1 /* PT_LOAD */ && pVaddr + pMemsz > maxEnd)
                    maxEnd = pVaddr + pMemsz;
                if (pType == 4 /* PT_NOTE */ && m_buildId.isEmpty() && pOffset + pFilesz <= quint64(f.size()))
                    parseNoteBuildId(f.constData() + pOffset, size_t(pFilesz), &m_buildId);
            }
            m_sizeOfImage = quint32(maxEnd);
        }

        // Section name string table.
        QByteArray shstr;
        if (shstrndx < shnum) {
            const qint64 so = qint64(shoff) + qint64(shstrndx) * shentsize;
            quint64 sOff = 0, sSize = 0;
            readAt(f, so + 24, &sOff);
            readAt(f, so + 32, &sSize);
            if (qint64(sOff + sSize) <= f.size())
                shstr = QByteArray::fromRawData(f.constData() + sOff, int(sSize));
        }

        for (quint16 i = 0; i < shnum; ++i) {
            const qint64 so = qint64(shoff) + qint64(i) * shentsize;
            quint32 shName = 0, shType = 0, shLink = 0;
            quint64 shFlags = 0, shAddr = 0, shOffset = 0, shSize = 0, shEntsize = 0;
            readAt(f, so + 0, &shName);
            readAt(f, so + 4, &shType);
            readAt(f, so + 8, &shFlags);
            readAt(f, so + 16, &shAddr);
            readAt(f, so + 24, &shOffset);
            readAt(f, so + 32, &shSize);
            readAt(f, so + 40, &shLink);
            readAt(f, so + 56, &shEntsize);
            if (shType == 7 /* SHT_NOTE */ && m_buildId.isEmpty() && shOffset + shSize <= quint64(f.size()))
                parseNoteBuildId(f.constData() + shOffset, size_t(shSize), &m_buildId);
            if (shFlags & 0x2u /* SHF_ALLOC */) {
                QByteArray sname;
                if (int(shName) < shstr.size())
                    sname = QByteArray(shstr.constData() + shName, int(qstrnlen(shstr.constData() + shName, shstr.size() - int(shName))));
                const bool isCode = (shFlags & 0x4u /* SHF_EXECINSTR */) != 0;
                m_sections.push_back({quint32(shAddr), quint32(shSize), isCode});
                m_sectionInfos.push_back({sname, quint32(shAddr), quint32(shSize), isCode});
            }
            if ((shType == 2 /* SHT_SYMTAB */ || shType == 11 /* SHT_DYNSYM */) && shEntsize >= 24 && shLink < shnum) {
                const qint64 lo = qint64(shoff) + qint64(shLink) * shentsize;
                quint64 strOff = 0, strSize = 0;
                readAt(f, lo + 24, &strOff);
                readAt(f, lo + 32, &strSize);
                if (shOffset + shSize > quint64(f.size()) || strOff + strSize > quint64(f.size()))
                    continue;
                const char* strTab = f.constData() + strOff;
                const quint64 count = shSize / shEntsize;
                for (quint64 k = 0; k < count; ++k) {
                    const qint64 sy = qint64(shOffset) + qint64(k * shEntsize);
                    quint32 stName = 0;
                    quint16 stShndx = 0;
                    quint64 stValue = 0, stSize = 0;
                    readAt(f, sy + 0, &stName);
                    readAt(f, sy + 6, &stShndx);
                    readAt(f, sy + 8, &stValue);
                    readAt(f, sy + 16, &stSize);
                    if (stValue == 0 || stShndx == 0 /* SHN_UNDEF */ || stName >= strSize)
                        continue;
                    const char* s = strTab + stName;
                    const QByteArray name(s, int(qstrnlen(s, strSize - stName)));
                    if (name.isEmpty() || containsCold(name))
                        continue;
                    const quint32 r = quint32(stValue);
                    if (!m_byName.contains(name))
                        m_byName.insert(name, r);
                    if (stSize > 0 && !m_symSizes.contains(r))
                        m_symSizes.insert(r, quint32(stSize));
                    m_sorted.push_back(r);
                    if (name[0] != '.')
                        m_code.push_back({r, name});
                }
            }
        }
        std::stable_sort(m_code.begin(), m_code.end(),
                         [](const CodeSymbol& a, const CodeSymbol& b) { return a.rva < b.rva; });
        std::sort(m_sorted.begin(), m_sorted.end());
        m_sorted.erase(std::unique(m_sorted.begin(), m_sorted.end()), m_sorted.end());
        if (m_byName.isEmpty())
            return fail("the ELF image has no defined symbols");
        return true;
    }

    if (f.size() < 0x40 || f[0] != 'M' || f[1] != 'Z')
        return fail("not a PE or ELF file");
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
    m_isElf = false;
    m_buildId.clear();

    const qint64 sh = opt + optSize;
    m_sections.clear();
    m_sectionInfos.clear();
    for (int i = 0; i < nsec; ++i) {
        Section s;
        quint32 flags = 0;
        char secName[8] = {};
        if (!readAt(f, sh + i * 40, &secName) ||
            !readAt(f, sh + i * 40 + 8, &s.vsize) || !readAt(f, sh + i * 40 + 12, &s.va) ||
            !readAt(f, sh + i * 40 + 36, &flags))
            return fail("section table is truncated");
        s.code = (flags & (0x20u | 0x20000000u)) != 0;
        m_sections.push_back(s);
        m_sectionInfos.push_back({QByteArray(secName, int(qstrnlen(secName, 8))), s.va, s.vsize, s.code});
    }

    if (symPtr == 0 || nsym == 0)
        return fail("the image has no COFF symbol table (stripped build)");
    const qint64 strTab = qint64(symPtr) + qint64(nsym) * 18;
    quint32 strSize = 0;
    if (!readAt(f, strTab, &strSize) || strTab + strSize > f.size())
        return fail("COFF string table is outside the file");

    m_byName.clear();
    m_symSizes.clear();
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
}

quint32 CoffSymbols::rva(const QByteArray& name) const
{
    return m_byName.value(name, 0);
}

quint32 CoffSymbols::functionEnd(quint32 r) const
{
    if (m_isElf) {
        const quint32 sz = m_symSizes.value(r, 0);
        if (sz > 0)
            return r + sz;
    }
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
