// SPDX-License-Identifier: MIT
// Reads a PE32+ image's COFF symbol table, so the hook can find functions in the client by their
// exact mangled names instead of guessing addresses. The shipped client keeps its full symbol table.
#pragma once

#include <QByteArray>
#include <QHash>
#include <QString>
#include <QVector>

#ifdef _WIN32
#include <windows.h>
#endif

class CoffSymbols
{
public:
    // Parses the file's headers and symbol table. Returns false, with a reason, on anything malformed.
    bool load(const QByteArray& file, QString* error);

    // RVA of a symbol (section address + value), or 0 if it isn't there.
    quint32 rva(const QByteArray& name) const;

    // RVA of the first section-defined symbol after `rva` in the same section: the end of that function.
    quint32 functionEnd(quint32 rva) const;

    // The code symbol at or before `rva`, in the executable section that holds it: its name and how far
    // `rva` is past it. False if `rva` isn't in an executable section or no symbol comes before it in that
    // section. Section symbols (".text") are skipped. Used by the long-frame sampler to name a function.
    bool nearest(quint32 rva, QByteArray* name, quint32* offset) const;

    quint32 timestamp() const { return m_timestamp; }
    quint64 imageBase() const { return m_imageBase; }
    quint32 sizeOfImage() const { return m_sizeOfImage; }
    QString buildId() const { return m_buildId; }
    bool isElf() const { return m_isElf; }
    quint32 symbolSize(quint32 rva) const { return m_symSizes.value(rva, 0); }
    int symbolCount() const { return m_byName.size(); }

    struct SectionInfo
    {
        QByteArray name;
        quint32 va = 0;
        quint32 vsize = 0;
        bool code = false;
    };
    const QVector<SectionInfo>& sections() const { return m_sectionInfos; }

private:
    struct Section
    {
        quint32 va = 0;
        quint32 vsize = 0;
        bool code = false; // IMAGE_SCN_CNT_CODE or IMAGE_SCN_MEM_EXECUTE / SHF_EXECINSTR
    };
    struct CodeSymbol
    {
        quint32 rva = 0;
        QByteArray name;
    };
    quint32 m_timestamp = 0;
    quint64 m_imageBase = 0;
    quint32 m_sizeOfImage = 0;
    QString m_buildId;
    bool m_isElf = false;
    QVector<Section> m_sections;
    QVector<SectionInfo> m_sectionInfos;
    QHash<QByteArray, quint32> m_byName;
    QHash<quint32, quint32> m_symSizes;
    QVector<quint32> m_sorted; // every section-defined symbol RVA, sorted
    QVector<CodeSymbol> m_code; // symbols in code sections, sorted by RVA (stable, so aliases keep file order)
};
