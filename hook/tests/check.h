// SPDX-License-Identifier: MIT
// The tests' own few lines. TEST(name) { CHECK(x); } anywhere in a *_tests.cpp is found by all.cpp.
#pragma once

#include <QByteArray>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>

#include <cstdio>
#include <cstring>
#include <exception>
#include <stdexcept>
#include <vector>

namespace check {

struct Test
{
    const char* name;
    void (*run)();
};
inline std::vector<Test>& tests()
{
    static std::vector<Test> all;
    return all;
}
inline int& wrong()
{
    static int n = 0;
    return n;
}
struct Add
{
    Add(const char* name, void (*run)()) { tests().push_back({name, run}); }
};
inline bool that(bool right, const char* what, const char* file, int line)
{
    if (!right) {
        std::printf("  %s:%d: %s\n", file, line, what);
        wrong()++;
    }
    return right;
}

// The repository's folder, from the environment variable MODS_REPO that hook/build.sh sets; else two folders up from hook/tests.
inline QString repo()
{
    const QByteArray set = qgetenv("MODS_REPO");
    return set.isEmpty() ? QStringLiteral("../..") : QString::fromLocal8Bit(set);
}
inline QByteArray file(const QString& inRepo)
{
    QFile f(repo() + QLatin1Char('/') + inRepo);
    if (!f.open(QIODevice::ReadOnly))
        throw std::runtime_error("can't read " + inRepo.toStdString());
    return f.readAll();
}
// cases/<name>.json
inline QJsonObject cases(const char* name)
{
    return QJsonDocument::fromJson(file(QStringLiteral("cases/%1.json").arg(QLatin1String(name)))).object();
}

// Runs those whose name holds `only`; answers how many failed.
inline int run(const char* only)
{
    int failed = 0, ran = 0;
    for (const Test& t : tests()) {
        if (only && !std::strstr(t.name, only))
            continue;
        ran++;
        const int before = wrong();
        try {
            t.run();
        } catch (const std::exception& e) {
            std::printf("  %s\n", e.what());
            wrong()++;
        }
        const bool ok = wrong() == before;
        failed += !ok;
        std::printf("%s %s\n", ok ? "ok    " : "FAILED", t.name);
        std::fflush(stdout);
    }
    std::printf("%d of %d tests failed\n", failed, ran);
    return failed;
}

} // namespace check

#define TEST(name) \
    static void test_##name(); \
    static const check::Add add_##name(#name, test_##name); \
    static void test_##name()
#define CHECK(x) check::that(static_cast<bool>(x), #x, __FILE__, __LINE__)
