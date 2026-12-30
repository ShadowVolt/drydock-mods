// SPDX-License-Identifier: MIT
// Linux x86_64 unit tests for drydock-client: ELF64 symbol/build-id parsing, GameBinding::bindImage
// against a real Linux OpenShores ELF (when LINUX_TEST_ELF is set), POSIX codepatch, exporttarget,
// readServerState (/proc/net/tcp), palette gate dry-run, designer exit gate, shafts, wisps, trashAll,
// keepOnline, lateNebula, cloakPanelFix, and Windows-only stubs.
#include "../src/codepatch.h"
#include "../src/coffsymbols.h"
#include "../src/exporttarget.h"
#include "../src/gamebinding.h"
#include "../src/guards.h"
#include "../src/hullvolume.h"
#include "../src/knownbuilds.h"

#include <QApplication>
#include <QFile>
#include <QFileInfo>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QUdpSocket>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/mman.h>
#include <unistd.h>

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(expr)                                                                                 \
    do {                                                                                            \
        if (expr) {                                                                                 \
            ++g_pass;                                                                               \
        } else {                                                                                    \
            ++g_fail;                                                                               \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);                    \
        }                                                                                           \
    } while (0)

static bool dryWrite(quintptr at, const QByteArray& expect, const QByteArray& bytes, QString* why)
{
    if (expect.size() != bytes.size() || std::memcmp(reinterpret_cast<const void*>(at), expect.constData(), size_t(expect.size())) != 0) {
        *why = QStringLiteral("dryWrite mismatch");
        return false;
    }
    *why = QStringLiteral("dry run: bytes as expected");
    return false;
}

static void testCodepatchAndStubs()
{
    const long ps = sysconf(_SC_PAGESIZE);
    const size_t page = ps > 0 ? size_t(ps) : 4096;
    void* mem = mmap(nullptr, page, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(mem != MAP_FAILED);
    if (mem == MAP_FAILED)
        return;
    const quintptr target = reinterpret_cast<quintptr>(mem);
    const codepatch::NearBlock blk = codepatch::allocNear(target);
    CHECK(blk.code != nullptr && blk.data != nullptr);
    if (blk.code) {
        qint32 rel = 0;
        CHECK(codepatch::rel32(target, 5, reinterpret_cast<quintptr>(blk.code), &rel));
        blk.code[0] = 0xc3;
        CHECK(codepatch::finishCode(blk));
        codepatch::freeNear(blk);
    }
    munmap(mem, page);

    // Windows-only features refuse cleanly on Linux.
    GuardState g;
    int sizes[kHullHashedFunctions] = {};
    CHECK(!installHullVolumeFix(0, HullVolumeLayout{}, sizes, {}, &g, dryWrite) && !g.installed);
    CHECK(!g.why.isEmpty());
    CHECK(!installMemoryLogFix(0, MemoryLogLayout{}, 0, {}, &g, dryWrite) && !g.installed);
    int cnSizes[6] = {};
    CHECK(!installCloudNoiseSkip(0, CloudNoiseLayout{}, cnSizes, {}, &g, dryWrite) && !g.installed);
}

static void testExportTarget()
{
    QTemporaryDir dir;
    CHECK(dir.isValid());
    const QString target = dir.filePath(QStringLiteral("ship.SoH"));
    QString err;
    CHECK(writeNewFile(target, [](const QString& tmp) {
        QFile f(tmp);
        return f.open(QIODevice::WriteOnly) && f.write("first") == 5;
    }, &err));
    CHECK(QFileInfo::exists(target));
    // Must not overwrite existing file.
    const bool second = writeNewFile(target, [](const QString& tmp) {
        QFile f(tmp);
        return f.open(QIODevice::WriteOnly) && f.write("second") == 6;
    }, &err);
    CHECK(!second);
    QFile f(target);
    CHECK(f.open(QIODevice::ReadOnly) && f.readAll() == "first");
}

static void testReadServerState()
{
    QUdpSocket udp;
    udp.connectToHost(QHostAddress::LocalHost, 40123);
    const ServerModeInput in = readServerState(&udp);
    CHECK(in.socketReadable);
    CHECK(in.socketConnected);
    CHECK(in.socketPeer == 0x7f000001u);
    CHECK(in.tcpReadable);
}

static void testLinuxClientElf()
{
    const QString elfPath = qEnvironmentVariable("LINUX_TEST_ELF");
    if (elfPath.isEmpty()) {
        std::printf("skipped: LINUX_TEST_ELF not set\n");
        return;
    }
    QFile f(elfPath);
    CHECK(f.open(QIODevice::ReadOnly));
    if (!f.isOpen())
        return;
    const QByteArray fileBytes = f.readAll();
    f.close();

    // Parse ELF64 symbols & build-id.
    CoffSymbols syms;
    QString err;
    CHECK(syms.load(fileBytes, &err));
    if (!err.isEmpty())
        std::fprintf(stderr, "  CoffSymbols error: %s\n", qPrintable(err));
    CHECK(syms.isElf());
    CHECK(!syms.buildId().isEmpty());
    CHECK(syms.symbolCount() > 1000);
    std::printf("ELF loaded: %d symbols, build-id %s\n", syms.symbolCount(), qPrintable(syms.buildId()));

    // Allocate virtual layout mirroring PT_LOAD segments (file vaddr == offset for .text/.rodata/.data/.bss?
    // Read program headers to map accurately!).
    const auto* raw = reinterpret_cast<const quint8*>(fileBytes.constData());
    quint64 e_phoff = 0;
    quint16 e_phentsize = 0, e_phnum = 0;
    std::memcpy(&e_phoff, raw + 32, 8);
    std::memcpy(&e_phentsize, raw + 54, 2);
    std::memcpy(&e_phnum, raw + 56, 2);
    quint64 maxEnd = 0;
    struct Seg { quint64 p_offset, p_vaddr, p_filesz, p_memsz; };
    QVector<Seg> segs;
    for (int i = 0; i < e_phnum; ++i) {
        const quint8* ph = raw + e_phoff + quint64(i) * e_phentsize;
        quint32 p_type = 0;
        std::memcpy(&p_type, ph, 4);
        if (p_type != 1) // PT_LOAD
            continue;
        Seg s{};
        std::memcpy(&s.p_offset, ph + 8, 8);
        std::memcpy(&s.p_vaddr, ph + 16, 8);
        std::memcpy(&s.p_filesz, ph + 32, 8);
        std::memcpy(&s.p_memsz, ph + 40, 8);
        segs.append(s);
        if (s.p_vaddr + s.p_memsz > maxEnd)
            maxEnd = s.p_vaddr + s.p_memsz;
    }
    CHECK(!segs.isEmpty() && maxEnd > 0);
    void* img = mmap(nullptr, size_t(maxEnd), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(img != MAP_FAILED);
    if (img == MAP_FAILED)
        return;
    for (const Seg& s : segs)
        if (s.p_filesz > 0 && s.p_offset + s.p_filesz <= quint64(fileBytes.size()))
            std::memcpy(static_cast<quint8*>(img) + s.p_vaddr, raw + s.p_offset, size_t(s.p_filesz));

    // Apply R_X86_64_RELATIVE relocations (type 8) from .rela.dyn so vtable slot checks match runtime!
    quint64 e_shoff = 0;
    quint16 e_shentsize = 0, e_shnum = 0;
    std::memcpy(&e_shoff, raw + 40, 8);
    std::memcpy(&e_shentsize, raw + 58, 2);
    std::memcpy(&e_shnum, raw + 60, 2);
    const quintptr base = reinterpret_cast<quintptr>(img);
    for (int i = 0; i < e_shnum; ++i) {
        const quint8* sh = raw + e_shoff + quint64(i) * e_shentsize;
        quint32 sh_type = 0;
        quint64 sh_off = 0, sh_size = 0, sh_entsize = 0;
        std::memcpy(&sh_type, sh + 4, 4);
        std::memcpy(&sh_off, sh + 24, 8);
        std::memcpy(&sh_size, sh + 32, 8);
        std::memcpy(&sh_entsize, sh + 56, 8);
        if (sh_type != 4 || sh_entsize != 24) // SHT_RELA
            continue;
        const quint64 count = sh_size / 24;
        for (quint64 k = 0; k < count; ++k) {
            const quint8* r = raw + sh_off + k * 24;
            quint64 r_offset = 0, r_info = 0;
            qint64 r_addend = 0;
            std::memcpy(&r_offset, r, 8);
            std::memcpy(&r_info, r + 8, 8);
            std::memcpy(&r_addend, r + 16, 8);
            if ((r_info & 0xffffffffu) == 8 && r_offset + 8 <= maxEnd) { // R_X86_64_RELATIVE
                const quint64 val = base + quint64(r_addend);
                std::memcpy(static_cast<quint8*>(img) + r_offset, &val, 8);
            }
        }
    }

    GameBinding gb;
    const bool bound = gb.bindImage(fileBytes, base);
    if (!bound)
        std::fprintf(stderr, "  bindImage refused: %s\n", qPrintable(gb.refusal()));
    CHECK(bound);
    CHECK(gb.knownBuild());
    if (!bound) {
        munmap(img, size_t(maxEnd));
        return;
    }

    QString why;
    CHECK(gb.checkKeepOnline(&why));
    if (!why.isEmpty()) std::fprintf(stderr, "  checkKeepOnline: %s\n", qPrintable(why));
    CHECK(gb.checkLateNebula(&why));
    if (!why.isEmpty()) std::fprintf(stderr, "  checkLateNebula: %s\n", qPrintable(why));
    CHECK(gb.checkTrashAll(&why));
    if (!why.isEmpty()) std::fprintf(stderr, "  checkTrashAll: %s\n", qPrintable(why));
    CHECK(gb.sceneSocketPinned(gb.build()->paletteRepair, &why));
    if (!why.isEmpty()) std::fprintf(stderr, "  sceneSocketPinned: %s\n", qPrintable(why));

    // Palette layout resolution + dry-run gate check + cap pin check.
    PaletteRepairLayout pal{};
    CHECK(gb.resolvePaletteLayout(gb.build()->paletteRepair, &pal, &why));
    if (!why.isEmpty()) std::fprintf(stderr, "  resolvePaletteLayout: %s\n", qPrintable(why));
    int palSizes[kPaletteSizes] = {};
    QByteArray text;
    quint32 textRva = 0;
    QVector<QByteArray> data;
    const volatile int* runState = nullptr;
    int fakeRun = 6;
    const bool palOk = gb.paletteTargets(pal, palSizes, &text, &textRva, &data, &runState, &why);
    if (!palOk) std::fprintf(stderr, "  paletteTargets: %s\n", qPrintable(why));
    CHECK(palOk);
    if (palOk) {
        CHECK(paletteCapPinned(text, textRva, pal, &why));
        if (!why.isEmpty()) std::fprintf(stderr, "  paletteCapPinned: %s\n", qPrintable(why));
        GuardState g;
        installPaletteGate(base, pal, palSizes, text, textRva, data, &fakeRun, &g, dryWrite);
        CHECK(!g.installed && g.why == QStringLiteral("dry run: bytes as expected"));
        if (g.why != QStringLiteral("dry run: bytes as expected"))
            std::fprintf(stderr, "  installPaletteGate: %s\n", qPrintable(g.why));
    }

    // Designer exit gate dry-run.
    DesignerExitTarget dt;
    const bool dtOk = gb.designerExitTarget(&dt, &runState, &why);
    CHECK(dtOk);
    if (dtOk) {
        GuardState g;
        installDesignerExitGate(base, dt, &fakeRun, &g, dryWrite);
        CHECK(!g.installed && g.why == QStringLiteral("dry run: bytes as expected"));
        if (g.why != QStringLiteral("dry run: bytes as expected"))
            std::fprintf(stderr, "  installDesignerExitGate: %s\n", qPrintable(g.why));
    }

    // Cloak panel fix dry-run.
    CloakPanelTarget ct;
    const bool ctOk = gb.cloakPanelTarget(&ct, &why);
    CHECK(ctOk);
    if (ctOk) {
        GuardState g;
        installCloakPanelFix(base, ct, &g, dryWrite);
        CHECK(!g.installed && g.why == QStringLiteral("dry run: bytes as expected"));
        if (g.why != QStringLiteral("dry run: bytes as expected"))
            std::fprintf(stderr, "  installCloakPanelFix: %s\n", qPrintable(g.why));
    }

    // Shaft smoothing & wisp fix dry-run (using dynamically resolved ELF symbol RVAs).
    ShaftLayout sl{};
    sl.readyRva = gb.symbols().rva("_ZN9AuExpPost5ReadyEv");
    sl.holdRva = gb.symbols().rva("_Z16AuGLSLHoldSourceb");
    sl.sourcesRva = gb.symbols().rva("s_GLSLProgramSrc");
    const int readySize = int(gb.symbols().functionEnd(sl.readyRva) - sl.readyRva);
    {
        GuardState g;
        installShaftSmoothing(base, sl, readySize, {}, &g, dryWrite);
        CHECK(!g.installed && g.why == QStringLiteral("dry run: bytes as expected"));
        if (g.why != QStringLiteral("dry run: bytes as expected"))
            std::fprintf(stderr, "  installShaftSmoothing: %s\n", qPrintable(g.why));
    }
    WispLayout wl{};
    wl.drawRva = gb.symbols().rva("_ZN14AuExpParticles4DrawER11AuGLEffectsRK11AuMatrix4x4S4_ijby");
    const int drawSize = int(gb.symbols().functionEnd(wl.drawRva) - wl.drawRva);
    {
        GuardState g;
        installWispFix(base, wl, sl, drawSize, &g, dryWrite);
        CHECK(!g.installed && g.why == QStringLiteral("dry run: bytes as expected"));
        if (g.why != QStringLiteral("dry run: bytes as expected"))
            std::fprintf(stderr, "  installWispFix: %s\n", qPrintable(g.why));
    }

    munmap(img, size_t(maxEnd));
}

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    testCodepatchAndStubs();
    testExportTarget();
    testReadServerState();
    testLinuxClientElf();
    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
