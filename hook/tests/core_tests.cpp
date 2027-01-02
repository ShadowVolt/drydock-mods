// SPDX-License-Identifier: MIT
// Mixins and fingerprints, on functions of this program and on the saved clients.
#include "../third_party/minhook/src/hde/hde64.h"
#include "check.h"
#include "core/binding.h"
#include "core/builds.h"
#include "core/coexist.h"
#include "core/coffsymbols.h"
#include "core/fingerprint.h"
#include "core/mixins.h"
#include "osm_native.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QDir>
#include <QProcess>
#include <QTemporaryDir>
#include <QUrl>

#include <algorithm>
#include <functional>
#include <random>
#include <windows.h>

// This program stands in for a mod: what OSM_MAIN has in one.
extern "C" {
const OsmHost* osm_host = nullptr;
const OsmNative* osm_native = nullptr;
}

// ---------------------------------------------------------------------------------------- the game's part, played by this program

static QString g_trace;

// Changed under the compiler's feet, so it may assume nothing about them.
#define GAME extern "C" __attribute__((noinline, noclone, noipa, used))
GAME int mods_test_sum(int a, int b)
{
    g_trace += QStringLiteral("game ");
    return a + b;
}
GAME int mods_test_shared(int a)
{
    g_trace += QStringLiteral("shared ");
    return a * 3;
}
GAME int mods_test_patched(int a)
{
    g_trace += QStringLiteral("patched ");
    return a * 5;
}
GAME int mods_test_dropped(int a)
{
    g_trace += QStringLiteral("dropped ");
    return a * 7;
}

namespace {

QByteArray readFile(const QString& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        throw std::runtime_error("can't read " + path.toStdString());
    return f.readAll();
}

const CoffSymbols& ownSymbols()
{
    static CoffSymbols s;
    static const bool isRead = [] {
        QString why;
        return s.load(readFile(QCoreApplication::applicationFilePath()), &why);
    }();
    if (!isRead)
        throw std::runtime_error("this program's own symbols can't be read; it mustn't be stripped");
    return s;
}

core::Functions ownFunctions()
{
    const auto at = [](const QByteArray& name) -> quintptr {
        const quint32 rva = ownSymbols().rva(name);
        return rva ? reinterpret_cast<quintptr>(GetModuleHandleW(nullptr)) + rva : 0;
    };
    return {at, [at](const QByteArray& name) {
                const quint32 rva = ownSymbols().rva(name);
                return rva ? QByteArray(reinterpret_cast<const char*>(at(name)), int(ownSymbols().functionEnd(rva) - rva)) : QByteArray();
            }};
}

QString printOf(const char* function)
{
    const QByteArray code = ownFunctions().code(function);
    return QString::fromLatin1(core::fingerprint(reinterpret_cast<const uint8_t*>(code.constData()), size_t(code.size())));
}

struct Log
{
    QStringList lines;
    std::function<void(const QString&)> to()
    {
        return [this](const QString& line) { lines << line; };
    }
    int with(const QStringList& words) const
    {
        return int(std::count_if(lines.cbegin(), lines.cend(), [&](const QString& l) { return std::all_of(words.cbegin(), words.cend(), [&](const QString& w) { return l.contains(w); }); }));
    }
};

// The table that a mod gets, for the mod whose turn it is.
struct AsMod
{
    core::Mixins& mixins;
    QString mod;
    OsmNative table;
    AsMod(core::Mixins& m, const char* id) : mixins(m), mod(QLatin1String(id))
    {
        table = {sizeof(OsmNative), OSM_API_VERSION, this,
                 [](void* self, const char* function, void* mine, void** next) -> int { return static_cast<AsMod*>(self)->mixins.add(static_cast<AsMod*>(self)->mod, function, mine, next); },
                 [](void* self, uintptr_t at, const uint8_t* expect, const uint8_t* bytes, uint32_t size) -> int {
                     return static_cast<AsMod*>(self)->mixins.patch(static_cast<AsMod*>(self)->mod, at, QByteArray(reinterpret_cast<const char*>(expect), int(size)), QByteArray(reinterpret_cast<const char*>(bytes), int(size)));
                 },
                 [](void*, const void*) -> OsmShip { return 0; }};
        osm_native = &table;
    }
    ~AsMod() { osm_native = nullptr; }
};

void before(int a, int b) { g_trace += QStringLiteral("before(%1,%2) ").arg(a).arg(b); }
void after(int result, int, int) { g_trace += QStringLiteral("after(%1) ").arg(result); }
int around(int (*next)(int, int), int a, int b)
{
    g_trace += QStringLiteral("in ");
    const int result = next(a, b);
    g_trace += QStringLiteral("out ");
    return result;
}
int neverCalled(int) { return -1; }

QByteArray bytesOf(const char* hex) { return QByteArray::fromHex(QByteArray(hex).replace(' ', "")); }
QByteArray printOfBytes(const QByteArray& code) { return core::fingerprint(reinterpret_cast<const uint8_t*>(code.constData()), size_t(code.size())); }

QByteArray node(const QStringList& args)
{
    QProcess p;
    p.start(QStringLiteral("node"), args);
    if (!p.waitForFinished(120000) || p.exitCode() != 0)
        throw std::runtime_error("node: " + p.errorString().toStdString() + " " + p.readAllStandardError().toStdString());
    return p.readAllStandardOutput();
}
QString tool(const char* name) { return QUrl::fromLocalFile(QDir(check::repo()).absoluteFilePath(QStringLiteral("tools/") + QLatin1String(name))).toString(); }

QString savedClient(const char* version)
{
    return QDir(QString::fromLocal8Bit(qgetenv("CLIENT_COPIES"))).filePath(QStringLiteral("live-OpenShores-%1.exe").arg(QLatin1String(version)));
}

// A function's bytes out of the file, not from memory.
QByteArray codeInFile(const QByteArray& exe, const CoffSymbols& symbols, const char* name)
{
    const quint32 rva = symbols.rva(name), end = symbols.functionEnd(rva);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(exe.constData());
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(exe.constData() + dos->e_lfanew);
    const IMAGE_SECTION_HEADER* s = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; rva && i < nt->FileHeader.NumberOfSections; ++i)
        if (rva >= s[i].VirtualAddress && rva < s[i].VirtualAddress + s[i].Misc.VirtualSize)
            return exe.mid(int(s[i].PointerToRawData + (rva - s[i].VirtualAddress)), int(end - rva));
    return QByteArray();
}

} // namespace

TEST(mixins_run_in_the_declared_order)
{
    Log log;
    core::Mixins mixins(ownFunctions(), log.to());
    const char* const f = "mods_test_sum";
    const QStringList prints{printOf(f)};
    // By `order` first, and by id where that is the same: last, then b, then c.
    mixins.declare(QStringLiteral("c"), {{f, prints, 100, false}});
    mixins.declare(QStringLiteral("b"), {{f, prints, 100, false}});
    mixins.declare(QStringLiteral("last"), {{f, prints, 50, false}});
    CHECK(log.lines.isEmpty());
    {
        AsMod mod(mixins, "c");
        CHECK(OSM_AROUND(f, int(int, int), around));
        CHECK(!OSM_AROUND(f, int(int, int), around)); // twice
    }
    {
        AsMod mod(mixins, "b");
        CHECK(OSM_BEFORE(f, int(int, int), before));
        CHECK(!OSM_BEFORE("mods_test_shared", int(int, int), before)); // not declared
    }
    {
        AsMod mod(mixins, "last");
        CHECK(OSM_AFTER(f, int(int, int), after));
    }
    g_trace.clear();
    CHECK(mods_test_sum(2, 3) == 5);
    CHECK(g_trace == QLatin1String("game ")); // nothing is in before commit()

    mixins.commit();
    g_trace.clear();
    CHECK(mods_test_sum(2, 3) == 5);
    CHECK(g_trace == QLatin1String("before(2,3) in game out after(5) "));
    CHECK(mixins.changed().size() == 3);
    for (const core::Changed& c : mixins.changed())
        CHECK(c.at == reinterpret_cast<quintptr>(&mods_test_sum));
}

TEST(a_mod_that_does_not_run_has_no_mixin)
{
    Log log;
    core::Mixins mixins(ownFunctions(), log.to());
    const char* const f = "mods_test_dropped";
    mixins.declare(QStringLiteral("a"), {{f, {printOf(f)}, 0, false}});
    void* next = nullptr;
    CHECK(mixins.add(QStringLiteral("a"), f, reinterpret_cast<void*>(&neverCalled), &next));
    CHECK(next == reinterpret_cast<void*>(&mods_test_dropped));
    mixins.drop(QStringLiteral("a"));
    mixins.commit();
    CHECK(mods_test_dropped(2) == 14);
    CHECK(mixins.changed().isEmpty());
}

TEST(two_alone_are_refused)
{
    Log log;
    core::Mixins mixins(ownFunctions(), log.to());
    const char* const f = "mods_test_shared";
    mixins.declare(QStringLiteral("first"), {{f, {printOf(f)}, 0, true}});
    CHECK(log.lines.isEmpty());
    mixins.declare(QStringLiteral("second"), {{f, {printOf(f)}, 0, false}});
    CHECK(log.with({QStringLiteral("first"), QStringLiteral("second"), QLatin1String(f)}) == 1);
    void *a = nullptr, *b = nullptr;
    CHECK(!mixins.add(QStringLiteral("first"), f, reinterpret_cast<void*>(&neverCalled), &a));
    CHECK(!mixins.add(QStringLiteral("second"), f, reinterpret_cast<void*>(&neverCalled), &b));
    mixins.commit();
    CHECK(mods_test_shared(2) == 6);
    CHECK(mixins.changed().isEmpty());
    CHECK(mixins.waiting().isEmpty());
}

TEST(a_function_that_was_not_checked_is_refused)
{
    Log log;
    core::Mixins mixins(ownFunctions(), log.to());
    const char* const f = "mods_test_shared";
    mixins.declare(QStringLiteral("old"), {{f, {QString(64, QLatin1Char('0'))}, 0, false}, {"mods_test_no_such", {printOf(f)}, 0, false}});
    CHECK(log.with({QStringLiteral("old"), QLatin1String(f), printOf(f)}) == 1);
    CHECK(log.with({QStringLiteral("old"), QStringLiteral("mods_test_no_such")}) == 1);
    void* next = nullptr;
    CHECK(!mixins.add(QStringLiteral("old"), f, reinterpret_cast<void*>(&neverCalled), &next));
    CHECK(!mixins.add(QStringLiteral("old"), "mods_test_no_such", reinterpret_cast<void*>(&neverCalled), &next));
    CHECK(log.lines.size() == 2);
    CHECK(mixins.waiting().value(QStringLiteral("old")) == QStringList({QLatin1String(f), QStringLiteral("mods_test_no_such")}));
}

TEST(an_overlapping_patch_is_refused)
{
    Log log;
    core::Mixins mixins(ownFunctions(), log.to());
    static quint8 place[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    const auto at = reinterpret_cast<quintptr>(place);
    const QString a = QStringLiteral("mod-a"), b = QStringLiteral("mod-b");

    CHECK(!mixins.patch(a, at, QByteArray("\x09\x09", 2), QByteArray("\x20\x21", 2))); // something else stands there
    CHECK(place[0] == 1 && place[1] == 2);
    CHECK(log.lines.size() == 1);
    CHECK(!mixins.patch(a, at, QByteArray("\x01", 1), QByteArray("\x20\x21", 2)));

    CHECK(mixins.patch(a, at + 2, QByteArray("\x03\x04\x05\x06", 4), QByteArray("\x30\x31\x32\x33", 4)));
    CHECK(place[2] == 0x30 && place[5] == 0x33 && place[6] == 7);
    log.lines.clear();
    CHECK(!mixins.patch(b, at + 5, QByteArray("\x33\x07", 2), QByteArray("\x40\x41", 2)));
    CHECK(place[5] == 0x33 && place[6] == 7);
    CHECK(log.with({a, b}) == 1);
    CHECK(mixins.patch(b, at + 6, QByteArray("\x07", 1), QByteArray("\x50", 1))); // beside it
    CHECK(!mixins.claim(at + 4, 8, QStringLiteral("hook")));

    // A mod may put its own back, and then the place is free.
    CHECK(mixins.patch(a, at + 2, QByteArray("\x30\x31\x32\x33", 4), QByteArray("\x03\x04\x05\x06", 4)));
    CHECK(mixins.changed().size() == 1);
    CHECK(mixins.patch(b, at + 4, QByteArray("\x05", 1), QByteArray("\x60", 1)));

    // Nor in a function that has a mixin.
    const char* const f = "mods_test_patched";
    mixins.declare(b, {{f, {printOf(f)}, 0, false}});
    const auto code = reinterpret_cast<quintptr>(&mods_test_patched);
    const QByteArray stands(reinterpret_cast<const char*>(code) + 1, 1);
    log.lines.clear();
    CHECK(!mixins.patch(a, code + 1, stands, QByteArray("\xcc", 1)));
    CHECK(log.with({a, b, QLatin1String(f)}) == 1);
    CHECK(mods_test_patched(2) == 10);
}

TEST(fingerprint_goes_by_the_code_alone)
{
    // sub rsp,28; call out; mov eax,[rip+x]; je over; xor eax,eax; add eax,1; add rsp,28; ret
    const QByteArray code = bytesOf("4883ec28 e811223344 8b0555667788 7402 31c0 83c001 4883c428 c3");
    const QByteArray print = printOfBytes(code);
    CHECK(print.size() == 64 && print == print.toLower());
    CHECK(printOfBytes(bytesOf("4883ec28 e8aabbcc0d 8b0510203040 7402 31c0 83c001 4883c428 c3")) == print); // elsewhere
    CHECK(printOfBytes(code + bytesOf("90")) == print);
    CHECK(printOfBytes(code + bytesOf("6690 0f1f4000 662e0f1f840000000000 cc")) == print); // padding
    CHECK(printOfBytes(bytesOf("4883ec28 e811223344 8b0555667788 7402 31c0 83c002 4883c428 c3")) != print); // one instruction
    CHECK(printOfBytes(bytesOf("4883ec28 e811223344 8b0555667788 7405 31c0 83c001 4883c428 c3")) != print); // a jump inside
    CHECK(printOfBytes(bytesOf("c5f877 c3")).isEmpty()); // vzeroupper: hde64 can't read it
    CHECK(printOfBytes(bytesOf("4883ec")).isEmpty());    // cut off
    CHECK(printOfBytes(bytesOf("9090")).isEmpty());
    CHECK(printOfBytes(QByteArray()).isEmpty());
}

// The tool's own reading of instructions against MinHook's, on bytes that mean nothing.
TEST(the_tool_reads_instructions_as_the_hook_does)
{
    std::mt19937 random(20261228);
    QByteArray bytes;
    for (int i = 0; i < 20000 * 48; ++i)
        bytes.append(char(random()));
    // Half of them begin as common code does.
    const char* const starts[] = {"48", "0f", "66", "f3", "f2", "e8", "f0", "440f", "660f", "4c8b", "f7", "f6", "c7", "0f38", "48b8", "67"};
    for (int i = 0; i < 20000; i += 2) {
        const QByteArray s = QByteArray::fromHex(starts[(i / 2) % 16]);
        bytes.replace(i * 48, s.size(), s);
    }
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("bytes"));
    QFile f(path);
    CHECK(f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size());
    f.close();
    const QList<QByteArray> said = node({QStringLiteral("--input-type=module"), QStringLiteral("-e"),
                                         QStringLiteral("import { readFileSync } from 'node:fs'; const { disasm } = await import(process.argv[1]); const b = readFileSync(process.argv[2]);"
                                                        "let out = ''; for (let at = 0; at < b.length; at += 48) { const i = disasm(b, at); out += i.len + ' ' + i.flags + '\\n'; } process.stdout.write(out);"),
                                         tool("hde64.mjs"), path})
                                       .split('\n');
    int differ = 0;
    for (int i = 0; i < 20000; ++i) {
        hde64s in;
        hde64_disasm(bytes.constData() + i * 48, &in);
        const uint32_t flags = in.flags & (F_MODRM | F_SIB | F_IMM8 | F_IMM16 | F_IMM32 | F_IMM64 | F_DISP8 | F_DISP16 | F_DISP32 | F_RELATIVE | F_ERROR);
        const QList<QByteArray> one = said.value(i).split(' ');
        const bool isWrong = in.flags & F_ERROR;
        // Of one that can't be read, only that it can't be counts.
        if (one.size() != 2 || bool(one[1].toUInt() & F_ERROR) != isWrong || (!isWrong && (one[0].toUInt() != in.len || one[1].toUInt() != flags)))
            differ++;
    }
    CHECK(differ == 0);
}

TEST(fingerprints_of_the_clients)
{
    if (qgetenv("CLIENT_COPIES").trimmed().isEmpty()) {
        std::printf("SKIP fingerprints_of_the_clients: CLIENT_COPIES unset\n");
        return;
    }
    const char* const names[] = {"_ZNK8DaVessel14AlertConditionEv", "_ZN4DaSc17SetAlertConditionEN5AuDef15ALERT_CONDITIONE", game::kRenderLast, game::kLockDesign,
                                 game::kPartWrite, game::kHighestPartId, game::kMatrix, game::kCloakLook};
    QStringList perClient[2];
    int client = 0;
    for (const char* version : {"2.0.9", "2.0.9.1"}) {
        const QString path = savedClient(version);
        const QByteArray exe = readFile(path);
        CoffSymbols symbols;
        QString why;
        CHECK(symbols.load(exe, &why));
        QStringList args{QStringLiteral("--input-type=module"), QStringLiteral("-e"),
                         QStringLiteral("import { readFileSync } from 'node:fs'; const { codeOf, fingerprint } = await import(process.argv[1]); const exe = readFileSync(process.argv[2]);"
                                        "for (const f of process.argv.slice(3)) { const code = codeOf(exe, f); console.log(code ? fingerprint(code) ?? 'unread' : 'none'); }"),
                         tool("fingerprint.mjs"), path};
        for (const char* name : names)
            args << QLatin1String(name);
        const QList<QByteArray> said = node(args).split('\n');
        int i = 0;
        for (const char* name : names) {
            const QByteArray code = codeInFile(exe, symbols, name);
            CHECK(!code.isEmpty());
            const QByteArray print = printOfBytes(code);
            CHECK(print == printOfBytes(code));
            CHECK((print.isEmpty() ? QByteArray("unread") : print) == said.value(i++).trimmed());
            perClient[client] << QString::fromLatin1(print);
        }
        client++;
    }
    // The example's mixin and AlertCondition were the same code in both, wherever they lie.
    CHECK(!perClient[0][0].isEmpty() && perClient[0][0] == perClient[1][0]);
    const QJsonObject example = QJsonDocument::fromJson(check::file(QStringLiteral("examples/mixin/mod.json"))).object();
    const QJsonArray prints = example.value(QStringLiteral("mixins")).toArray().at(0).toObject().value(QStringLiteral("fingerprints")).toArray();
    CHECK(prints.contains(perClient[0][1]) && prints.contains(perClient[1][1]));
}

TEST(a1_newer_2091_builds_registered)
{
    int count = 0;
    const Build* list = builds(&count);
    CHECK(count >= 5 && list != nullptr);
    bool sawWin = false, sawLinux = false;
    for (int i = 0; i < count; ++i) {
        if (list[i].timestamp == 0x6B2B0B16u && QString::fromLatin1(list[i].platform) == QLatin1String("win32"))
            sawWin = true;
        if (QString::fromLatin1(list[i].gnuBuildId) == QLatin1String("f8266591c6b08ebd974ebab40949342381c9b7f2") &&
            QString::fromLatin1(list[i].platform) == QLatin1String("linux"))
            sawLinux = true;
    }
    CHECK(sawWin);
    CHECK(sawLinux);
    CHECK(findBuild(QStringLiteral("6fde3a18f14b5d77ae3935d19c4aab90"), 0x6B2B0B16u) != nullptr);
    CHECK(findBuildById(QStringLiteral("de5ba6336e2b115dc7394c1950f6223f"),
                        QStringLiteral("f8266591c6b08ebd974ebab40949342381c9b7f2")) != nullptr);
}

TEST(a4_coexist_and_a5_loader_guard)
{
    QString why;
    CHECK(!shouldStayIdleForOtherHooks(QString(), QString(), {}, &why, QString()));
    CHECK(shouldStayIdleForOtherHooks(QStringLiteral("openshoreshooks"), QString(), {}, &why) &&
          why.contains(QStringLiteral("openshoreshooks")) &&
          why.contains(QStringLiteral("QT_QPA_GENERIC_PLUGINS")));
    CHECK(shouldStayIdleForOtherHooks(QString(), QStringLiteral("/opt/liblive-displays.so"), {}, &why));
    CHECK(shouldStayIdleForOtherHooks(QString(), QStringLiteral("foo.so:/tmp/hull-volume.so"), {}, &why));
    CHECK(shouldStayIdleForOtherHooks(QString(), QStringLiteral("/tmp/civilian-traffic.so"), {}, &why));
    CHECK(shouldStayIdleForOtherHooks(QString(), QStringLiteral("/tmp/ingame-settings.so"), {}, &why));
    CHECK(shouldStayIdleForOtherHooks(QString(), QString(), {QStringLiteral("libdrydocklibraryhook.so")}, &why));
    CHECK(shouldStayIdleForOtherHooks(QString(), QString(), {QStringLiteral("drydocklibraryhook.dll")}, &why));
    CHECK(shouldStayIdleForOtherHooks(QString(), QString(), {QStringLiteral("live-displays.dll")}, &why));
    CHECK(shouldStayIdleForOtherHooks(QString(), QString(), {QStringLiteral("hull-volume.dll")}, &why));
    CHECK(shouldStayIdleForOtherHooks(QString(), QString(), {QStringLiteral("civilian-traffic.dll")}, &why));
    CHECK(shouldStayIdleForOtherHooks(QString(), QString(), {QStringLiteral("ingame-settings.dll")}, &why));
    CHECK(shouldStayIdleForOtherHooks(QString(), QString(), {}, &why, QStringLiteral("live-displays.dll;hull-volume.dll")));
    CHECK(shouldStayIdleForOtherHooks(QString(), QString(), {}, &why, QStringLiteral(";; ;")) == false);

    // A5: shouldStartLoader strictly requires table, slot >= 0, theirs, and swapped.
    CHECK(!shouldStartLoader(0, 1, 0x1000, true));
    CHECK(!shouldStartLoader(0x1000, -1, 0x1000, true));
    CHECK(!shouldStartLoader(0x1000, 1, 0, true));
    CHECK(!shouldStartLoader(0x1000, 1, 0x1000, false));
    CHECK(shouldStartLoader(0x1000, 0, 0x1000, true));
}
