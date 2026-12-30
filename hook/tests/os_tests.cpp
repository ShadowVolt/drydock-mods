// SPDX-License-Identifier: MIT
// Cross-platform OS layer tests (Windows SEH/MinHook/PE and Linux sigaction/ELF detour/Build-ID).
#include "check.h"
#include "core/builds.h"
#include "os/elf_detour.h"
#include "os/elf_symbols.h"
#include "os/os.h"

#include <QCoreApplication>
#include <QString>

#include <cstring>

namespace {

volatile int g_sink = 0;

void nullDeref(void* /*ctx*/)
{
    volatile int* p = nullptr;
    g_sink = *p;
}

#if defined(__GNUC__)
__attribute__((noinline, aligned(32)))
#endif
int sampleTarget(int x)
{
    volatile int a = x + 3;
    volatile int b = a + 4;
    volatile int c = b + 3;
    return c;
}

using SampleFn = int (*)(int);
SampleFn volatile g_samplePtr = &sampleTarget;
SampleFn g_origSample = nullptr;

int sampleReplacement(int x)
{
    return g_origSample ? g_origSample(x) * 2 : -1;
}

} // namespace

TEST(os_run_guarded_catches_fault)
{
    QString fault;
    CHECK(!os::runGuarded(nullDeref, nullptr, &fault));
    CHECK(!fault.isEmpty());

    int okVal = 0;
    CHECK(os::runGuarded([](void* ctx) { *static_cast<int*>(ctx) = 42; }, &okVal, &fault));
    CHECK(okVal == 42 && fault.isEmpty());
}

TEST(os_detour_install_and_remove)
{
    CHECK(g_samplePtr(5) == 15);
    void* orig = nullptr;
    const bool installed = os::detourInstall(reinterpret_cast<void*>(&sampleTarget), reinterpret_cast<void*>(&sampleReplacement), &orig);
#if defined(_WIN32) || defined(__linux__)
    CHECK(installed);
    if (installed) {
        g_origSample = reinterpret_cast<SampleFn>(orig);
        CHECK(g_samplePtr(5) == 30);
        CHECK(os::detourRemove(reinterpret_cast<void*>(&sampleTarget)));
        g_origSample = nullptr;
        CHECK(g_samplePtr(5) == 15);
    }
#else
    (void)installed;
#endif
}

TEST(os_read_build_id_and_ext)
{
    const char* ext = os::managedPluginExt();
#ifdef _WIN32
    CHECK(std::strcmp(ext, ".dll") == 0);
#else
    CHECK(std::strcmp(ext, ".so") == 0);
#endif

    QString md5, id;
    const QString exe = QCoreApplication::applicationFilePath();
    CHECK(os::readBuildId(exe, &md5, &id));
    CHECK(md5.size() == 32);
    CHECK(!id.isEmpty());
}

TEST(builds_register_win_and_linux_2091)
{
    int count = 0;
    const Build* list = builds(&count);
    CHECK(list != nullptr && count >= 3);
    CHECK(findBuild(QStringLiteral("c1a90aaf6c7f40afb9d62d6159a0e116"), 0x6B1AEF11u) != nullptr);
    CHECK(findBuild(QStringLiteral("e101e5507cedcdeba8b73f8fd502c2ca"), 0x6B1C95ADu) != nullptr);
    const Build* lin = findBuildById(QStringLiteral("e363171b389cac03f83eb208b839e076"), QStringLiteral("ba9aed75302ada88c939d7b7730de68d6613ea6f"));
    CHECK(lin != nullptr && std::strcmp(lin->platform, "linux") == 0);
    CHECK(findBuildById(QStringLiteral("00000000000000000000000000000000"), QStringLiteral("deadbeef")) == nullptr);
}
