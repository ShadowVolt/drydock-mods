// SPDX-License-Identifier: MIT
// Is the built hook loaded the way the client loads it? hook/build.sh runs this with the client's own DLLs, QT_PLUGIN_PATH and
// QT_QPA_GENERIC_PLUGINS set as Play with Mods sets them, and DRYDOCK_MODS_DIR on an empty folder.
// load_test <the hook> <client folder>. Ends with 0 only if the file loads and the hook has written its line into mods.log.
// On Linux (hook/build-linux.sh) the client uses the system's Qt, so there is no folder to hold the libraries against.
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QPluginLoader>
#include <QTimer>

#include <cstdio>
#ifdef _WIN32
#include <windows.h>

static QString folderOf(const char* dll)
{
    wchar_t path[1024] = {};
    const HMODULE m = GetModuleHandleA(dll);
    if (!m || !GetModuleFileNameW(m, path, 1023))
        return QString();
    return QFileInfo(QString::fromWCharArray(path)).canonicalPath();
}
#endif

int main(int argc, char** argv)
{
    QGuiApplication app(argc, argv);
    const QStringList args = QCoreApplication::arguments();
    if (args.size() != 3) {
        std::fprintf(stderr, "load_test <the hook> <client folder>\n");
        return 2;
    }
#ifdef _WIN32
    const QString clientArg = args[2].trimmed();
    if (!clientArg.isEmpty() && clientArg != QLatin1String(".")) {
        const QString client = QFileInfo(clientArg).canonicalFilePath();
        for (const char* dll : {"libstdc++-6.dll", "libgcc_s_seh-1.dll", "libwinpthread-1.dll", "Qt5Core.dll", "Qt5Gui.dll"}) {
            if (folderOf(dll).compare(client, Qt::CaseInsensitive) != 0) {
                std::fprintf(stderr, "load test: %s isn't the client's, so this would prove nothing\n", dll);
                return 2;
            }
        }
    }
#endif
    QPluginLoader loader(args[1]);
    if (!loader.load()) {
        std::fprintf(stderr, "load test: the client can't load it: %s\n", loader.errorString().toLocal8Bit().constData());
        return 1;
    }
    int result = 1;
    QTimer::singleShot(1000, &app, [&] {
        QFile log(QDir(qEnvironmentVariable("DRYDOCK_MODS_DIR")).filePath(QStringLiteral("mods.log")));
        const QString me = QStringLiteral("(process %1)").arg(QCoreApplication::applicationPid());
        if (log.open(QIODevice::ReadOnly)) {
            const QList<QByteArray> lines = log.readAll().split('\n');
            for (const QByteArray& line : lines) {
                if (line.contains(me.toUtf8())) {
                    std::printf("load test: loaded, and it says: %s\n", line.trimmed().constData());
                    result = 0;
                }
            }
        }
        if (result != 0)
            std::fprintf(stderr, "load test: it loads, but the hook never wrote its line into mods.log\n");
        app.quit();
    });
    app.exec();
    return result;
}
