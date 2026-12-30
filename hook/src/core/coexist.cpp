// SPDX-License-Identifier: MIT
#include "coexist.h"

#if defined(__linux__)
#include <link.h>
#elif defined(_WIN32)
#include <windows.h>
#endif

namespace {

QString baseNameOf(const QString& path)
{
    int lastSlash = path.lastIndexOf(QLatin1Char('/'));
    const int lastBack = path.lastIndexOf(QLatin1Char('\\'));
    if (lastBack > lastSlash)
        lastSlash = lastBack;
    return lastSlash >= 0 ? path.mid(lastSlash + 1) : path;
}

bool containsStandAloneHookMarker(const QString& text)
{
    static const QLatin1String kMarkers[] = {
        QLatin1String("live-displays"),
        QLatin1String("hull-volume"),
        QLatin1String("civilian-traffic"),
        QLatin1String("ingame-settings"),
        QLatin1String("openshores-hook"),
    };
    for (const QLatin1String& marker : kMarkers) {
        if (text.contains(marker, Qt::CaseInsensitive))
            return true;
    }
    return false;
}

QStringList splitPreloadEntries(const QString& ldPreload)
{
    QStringList out;
    int start = 0;
    const int len = ldPreload.size();
    for (int i = 0; i <= len; ++i) {
        const bool sep = (i == len) || ldPreload.at(i) == QLatin1Char(':') || ldPreload.at(i).isSpace();
        if (!sep)
            continue;
        if (i > start)
            out.append(ldPreload.mid(start, i - start));
        start = i + 1;
    }
    return out;
}

#if defined(__linux__)
int collectBasenameCallback(struct dl_phdr_info* info, size_t /*size*/, void* data)
{
    if (!info->dlpi_name || info->dlpi_name[0] == '\0')
        return 0;
    const QString base = baseNameOf(QString::fromLocal8Bit(info->dlpi_name));
    auto* list = static_cast<QStringList*>(data);
    if (!base.isEmpty() && !list->contains(base))
        list->append(base);
    return 0;
}
#endif

} // namespace

bool shouldStayIdleForOtherHooks(const QString& qtPlugins, const QString& ldPreload, const QStringList& loadedBasenames,
                                 QString* reason, const QString& openShoresHooks)
{
    for (const QString& raw : loadedBasenames) {
        const QString base = baseNameOf(raw.trimmed());
        if (base.isEmpty())
            continue;
        if (base == QLatin1String("libdrydocklibraryhook.so") ||
            base.compare(QLatin1String("drydocklibraryhook.dll"), Qt::CaseInsensitive) == 0) {
            if (reason)
                *reason = QStringLiteral("another Drydock library hook is already loaded (%1)").arg(base);
            return true;
        }
        if (containsStandAloneHookMarker(base)) {
            if (reason)
                *reason = QStringLiteral("another OpenShores hook library is already loaded (%1)").arg(base);
            return true;
        }
    }

    if (qtPlugins.contains(QLatin1String("openshoreshooks"), Qt::CaseInsensitive)) {
        if (reason)
            *reason = QStringLiteral("QT_QPA_GENERIC_PLUGINS references openshoreshooks (%1)").arg(qtPlugins);
        return true;
    }

    for (const QString& entry : splitPreloadEntries(ldPreload)) {
        if (containsStandAloneHookMarker(entry)) {
            if (reason)
                *reason = QStringLiteral("LD_PRELOAD includes another OpenShores hook (%1)").arg(entry);
            return true;
        }
    }

    for (const QString& entry : openShoresHooks.split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
        if (!entry.trimmed().isEmpty()) {
            if (reason)
                *reason = QStringLiteral("OPENSHORES_HOOKS lists another hook (%1)").arg(entry.trimmed());
            return true;
        }
    }

    return false;
}

QStringList loadedLibraryBasenames()
{
    QStringList names;
#if defined(__linux__)
    dl_iterate_phdr(collectBasenameCallback, &names);
#elif defined(_WIN32)
    static const wchar_t* const kKnownDlls[] = {
        L"drydocklibraryhook.dll",
        L"openshoreshooks.dll",
        L"live-displays.dll",
        L"hull-volume.dll",
        L"civilian-traffic.dll",
        L"ingame-settings.dll",
    };
    for (const wchar_t* dll : kKnownDlls) {
        if (GetModuleHandleW(dll) != nullptr)
            names.append(QString::fromWCharArray(dll));
    }
#endif
    return names;
}

bool shouldStartLoader(quintptr table, int slot, quintptr theirs, bool swapped)
{
    return table != 0 && slot >= 0 && theirs != 0 && swapped;
}
