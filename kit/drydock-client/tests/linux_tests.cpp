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
#include "../src/wayland_mouse.h"

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QPoint>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QUdpSocket>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/mman.h>
#include <thread>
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

    // wayland_linux_2096_patch_sites_verified: verify all 6 Linux 2.0.9.6 Wayland mouse-look patch sites,
    // symbol addresses, and AuDesignerView offsets match the real binary.
    const WaylandMouseLayout& wml = gb.build()->waylandMouse;
    CHECK(wml.rawIsActiveRva != 0 && wml.rawTakeRva != 0);
    CHECK(wml.rawIsActiveRva == gb.symbols().rva("_ZN10AuRawMouse8IsActiveEv"));
    CHECK(wml.rawTakeRva == gb.symbols().rva("_ZN10AuRawMouse4TakeEv"));
    CHECK(wml.rawActiveVarRva == gb.symbols().rva("_ZL11s_RawActive"));
    CHECK(wml.rawXVarRva == gb.symbols().rva("_ZL6s_RawX"));
    CHECK(wml.rawYVarRva == gb.symbols().rva("_ZL6s_RawY"));
    CHECK(wml.grabMouseRva == gb.symbols().rva("_ZN14AuDesignerView9GrabMouseEv"));
    CHECK(wml.releaseMouseRva == gb.symbols().rva("_ZN14AuDesignerView12ReleaseMouseEv"));
    CHECK(wml.setCursorRva == gb.symbols().rva("_ZN14AuDesignerView9SetCursorEP8DaPerson"));
    CHECK(wml.gpAuGlobalRva == gb.symbols().rva("gp_AuGlobal"));
    CHECK(wml.isSceneConnectedRva == gb.symbols().rva("_ZNK5AuApp16IsSceneConnectedEv"));
    CHECK(wml.isInTransitionRva == gb.symbols().rva("_ZNK6DaAtom14IsInTransitionEv"));
    CHECK(wml.processPart0Rva == gb.symbols().rva("_ZN14AuDesignerView15ProcessControlsEv.part.0"));
    CHECK(wml.freeMouseOffset == 0x49u);
    CHECK(wml.mouseGrabbedOffset == 0xfdu);
    CHECK(wml.sceneRenderedOffset == 0x17cu);
    CHECK(wml.controlLockOffset == 0x9b0u);
    CHECK(wml.mouseVecAtomOffset == 0xa5cu);
    CHECK(checkWaylandMouseLayout(base, wml, &why));
    if (!why.isEmpty())
        std::fprintf(stderr, "  checkWaylandMouseLayout: %s\n", qPrintable(why));
    {
        // Pin instruction bytes proving offsets in ProcessControls .part.0 and SetCursor.
        const auto* imgBytes = reinterpret_cast<const quint8*>(base);
        CHECK(std::memcmp(imgBytes + wml.processPart0Rva + 0x06, "\x4c\x8d\xa7\xb0\x09\x00\x00", 7) == 0); // lea 0x9b0(%rdi),%r12
        CHECK(std::memcmp(imgBytes + wml.processPart0Rva + 0x30, "\x80\x7f\x49\x00", 4) == 0);             // cmpb $0,0x49(%rdi)
        CHECK(std::memcmp(imgBytes + wml.processPart0Rva + 0x42, "\x48\xc7\x85\x5c\x0a\x00\x00\x00\x00\x00\x00", 11) == 0); // movq $0,0xa5c(%rbp)
        CHECK(std::memcmp(imgBytes + wml.processPart0Rva + 0x1f8, "\x80\xbd\xfd\x00\x00\x00\x00", 7) == 0); // cmpb $0,0xfd(%rbp)
        CHECK(std::memcmp(imgBytes + wml.setCursorBlankRva + 0x1b, "\x80\xbd\x7c\x01\x00\x00\x00", 7) == 0); // cmpb $0,0x17c(%rbp)
    }
    {
        // Negative check: flipping a byte causes checkWaylandMouseLayout to refuse.
        auto* rawImg = reinterpret_cast<quint8*>(img);
        rawImg[wml.processGrabRva] ^= 0xff;
        QString badWhy;
        CHECK(!checkWaylandMouseLayout(base, wml, &badWhy));
        CHECK(!badWhy.isEmpty());
        rawImg[wml.processGrabRva] ^= 0xff;
    }
    // Negative check: zeroing any required field makes checkWaylandMouseLayout refuse.
    {
        QString badWhy;
        WaylandMouseLayout bad = wml;
        bad.isSceneConnectedRva = 0;
        CHECK(!checkWaylandMouseLayout(base, bad, &badWhy));
        bad = wml;
        bad.isInTransitionRva = 0;
        CHECK(!checkWaylandMouseLayout(base, bad, &badWhy));
        bad = wml;
        bad.freeMouseOffset = 0;
        CHECK(!checkWaylandMouseLayout(base, bad, &badWhy));
        bad = wml;
        bad.mouseGrabbedOffset = 0;
        CHECK(!checkWaylandMouseLayout(base, bad, &badWhy));
        bad = wml;
        bad.sceneRenderedOffset = 0;
        CHECK(!checkWaylandMouseLayout(base, bad, &badWhy));
    }
    {
        wayland_mouse::Controller ctrl;
        GuardState g;
        installWaylandMouseLook(base, wml, &ctrl, &g, dryWrite);
        CHECK(!g.installed && g.why == QStringLiteral("dry run: bytes as expected"));
        if (g.why != QStringLiteral("dry run: bytes as expected"))
            std::fprintf(stderr, "  installWaylandMouseLook: %s\n", qPrintable(g.why));
    }

    munmap(img, size_t(maxEnd));
}

static void testWaylandAccumulatorPreservesSubpixelMotion()
{
    wayland_mouse::Accumulator acc;
    int dx = -99, dy = -99;
    acc.take(&dx, &dy);
    CHECK(dx == 0 && dy == 0);

    // 4 x +64 (0.25 px in 24.8 wl_fixed_t) -> 0, 0, 0, +1.
    for (int i = 0; i < 3; ++i) {
        acc.addFixed(64, 64);
        acc.take(&dx, &dy);
        CHECK(dx == 0 && dy == 0);
    }
    acc.addFixed(64, 64);
    acc.take(&dx, &dy);
    CHECK(dx == 1 && dy == 1);
    acc.take(&dx, &dy);
    CHECK(dx == 0 && dy == 0);

    // Negative sub-pixel motion: 4 x -64 -> 0, 0, 0, -1.
    for (int i = 0; i < 3; ++i) {
        acc.addFixed(-64, -64);
        acc.take(&dx, &dy);
        CHECK(dx == 0 && dy == 0);
    }
    acc.addFixed(-64, -64);
    acc.take(&dx, &dy);
    CHECK(dx == -1 && dy == -1);

    // Large deltas retain fractional remainder across calls.
    acc.addFixed(500 * 256 + 192, -(300 * 256 + 128));
    acc.take(&dx, &dy);
    CHECK(dx == 500 && dy == -300);
    acc.addFixed(64, -128);
    acc.take(&dx, &dy);
    CHECK(dx == 1 && dy == -1);

    // reset() clears both fractional remainder and pending whole pixels.
    acc.addFixed(256 + 192, -256 - 192);
    acc.reset();
    acc.take(&dx, &dy);
    CHECK(dx == 0 && dy == 0);
    acc.addFixed(64, -64);
    acc.take(&dx, &dy);
    CHECK(dx == 0 && dy == 0);

    // Concurrent addFixed / reset never resurrects stale pre-reset whole steps after reset returns.
    std::atomic<bool> stop{false};
    std::thread producer([&] {
        for (int i = 0; i < 20000 && !stop.load(std::memory_order_relaxed); ++i)
            acc.addFixed(256, -256);
    });
    for (int i = 0; i < 500; ++i) {
        acc.reset();
        acc.take(&dx, &dy);
    }
    stop.store(true, std::memory_order_relaxed);
    producer.join();
    acc.reset();
    acc.take(&dx, &dy);
    CHECK(dx == 0 && dy == 0);
}

static bool testMemWrite(quintptr at, const QByteArray& expect, const QByteArray& bytes, QString* why)
{
    if (expect.size() != bytes.size() ||
        std::memcmp(reinterpret_cast<const void*>(at), expect.constData(), size_t(expect.size())) != 0) {
        if (why)
            *why = QStringLiteral("testMemWrite mismatch");
        return false;
    }
    std::memcpy(reinterpret_cast<void*>(at), bytes.constData(), size_t(bytes.size()));
    __builtin___clear_cache(reinterpret_cast<char*>(at), reinterpret_cast<char*>(at + bytes.size()));
    return true;
}

static void testWaylandHookRuntimeAndTrampolines()
{
    // Synthesize a page holding all 6 patch sites with the real 2.0.9.6 byte sequences
    // plus tiny epilogues so patched IsActive/Take/Grab/Release can execute live.
    const long ps = sysconf(_SC_PAGESIZE);
    const size_t page = ps > 0 ? size_t(ps) : 4096;
    void* codeMem = mmap(nullptr, 2 * page, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(codeMem != MAP_FAILED);
    if (codeMem == MAP_FAILED)
        return;
    std::memset(codeMem, 0xc3, 2 * page); // ret everywhere by default
    auto* c = static_cast<quint8*>(codeMem);
    auto* d = c + page;
    const quintptr base = reinterpret_cast<quintptr>(codeMem);

    WaylandMouseLayout l{};
    l.rawIsActiveRva = 0x10;
    l.rawTakeRva = 0x30;
    l.grabMouseRva = 0x60;
    l.releaseMouseRva = 0x90;
    l.setCursorRva = 0xc0;
    l.setCursorBlankRva = 0xe0;
    l.processPart0Rva = 0x120;
    l.processUiRva = 0x130;
    l.processGrabRva = 0x150;
    l.rawActiveVarRva = quint32(page + 0x00);
    l.rawXVarRva = quint32(page + 0x04);
    l.rawYVarRva = quint32(page + 0x08);
    l.gpAuGlobalRva = quint32(page + 0x10);
    l.isSceneConnectedRva = 0x180;
    l.isInTransitionRva = 0x190;
    l.freeMouseOffset = 0x49;
    l.mouseGrabbedOffset = 0xfd;
    l.sceneRenderedOffset = 0x17c;
    l.controlLockOffset = 0x9b0;
    l.mouseVecAtomOffset = 0xa5c;

    // 1. IsActive: endbr64; mov s_RawActive(%rip),%eax; test %eax,%eax; setne %al; ret
    std::memcpy(c + l.rawIsActiveRva, "\xf3\x0f\x1e\xfa\x8b\x05\x6e\x93\x71\x02\x85\xc0\x0f\x95\xc0\xc3", 16);
    // 2. Take: endbr64; xor %edx,%edx; mov %edx,%eax; xchg %eax,s_RawX(%rip)
    std::memcpy(c + l.rawTakeRva, "\xf3\x0f\x1e\xfa\x31\xd2\x89\xd0\x87\x05\x62\x93\x71\x02", 14);
    // 3. GrabMouse: endbr64; cmpb $0,0xfd(%rdi); je +0; ret
    std::memcpy(c + l.grabMouseRva, "\xf3\x0f\x1e\xfa\x80\xbf\xfd\x00\x00\x00\x00\x74\x01\xc3\xc3", 15);
    // 4. ReleaseMouse: endbr64; push %r12; push %rbx; sub $8,%rsp; add $8,%rsp; pop %rbx; pop %r12; ret
    std::memcpy(c + l.releaseMouseRva, "\xf3\x0f\x1e\xfa\x41\x54\x53\x48\x83\xec\x08\x48\x83\xc4\x08\x5b\x41\x5c\xc3", 19);
    // 5. SetCursor blank site: lea gp_AuGlobal(%rip),%rax; ret
    std::memcpy(c + l.setCursorBlankRva, "\x48\x8d\x05\xcd\x1d\x84\x02\xc3", 8);
    // 6. ProcessControls .part.0 grab site: mov 0x28(%rdi),%rax; lea 0x18(%rsp),%rsi; ret
    std::memcpy(c + l.processGrabRva, "\x48\x8b\x47\x28\x48\x8d\x74\x24\x18\xc3", 10);
    // Helper epilogues for Stub 6 live execution:
    //   processUiRva (locked path): mov $1,%eax; add $0x30,%rsp; pop %rbp; ret
    std::memcpy(c + l.processUiRva, "\xb8\x01\x00\x00\x00\x48\x83\xc4\x30\x5d\xc3", 11);
    //   processGrabRva+9 (unlocked path): xor %eax,%eax; add $0x30,%rsp; pop %rbp; ret
    std::memcpy(c + l.processGrabRva + 9, "\x31\xc0\x48\x83\xc4\x30\x5d\xc3", 8);
    //   processCaller trampoline at 0x1a0: push %rbp; sub $0x30,%rsp; mov %rdi,%rbp; jmp processGrabRva
    const quint32 processCallerRva = 0x1a0;
    std::memcpy(c + processCallerRva, "\x55\x48\x83\xec\x30\x48\x89\xfd\xe9", 9);
    //   setCursorCaller trampoline at 0x1c0: push %rbp; push %r12; sub $0x10,%rsp; mov %rdi,%rbp; mov %rsi,%r12; call setCursorBlankRva; add $0x10,%rsp; pop %r12; pop %rbp; ret
    //   (sub $0x10 + call aligns %rsp to 0 mod 16 inside setCursorBlankRva, matching real SetCursor(DaPerson*).)
    const quint32 setCursorCallerRva = 0x1c0;
    std::memcpy(c + setCursorCallerRva, "\x55\x41\x54\x48\x83\xec\x10\x48\x89\xfd\x49\x89\xf4\xe8", 14);
    std::memcpy(c + setCursorCallerRva + 18, "\x48\x83\xc4\x10\x41\x5c\x5d\xc3", 8);
    //   isSceneConnected: mov $1,%eax; ret; isInTransition: xor %eax,%eax; ret
    std::memcpy(c + l.isSceneConnectedRva, "\xb8\x01\x00\x00\x00\xc3", 6);
    std::memcpy(c + l.isInTransitionRva, "\x31\xc0\xc3", 3);

    auto putDisp = [&](quint32 instrEnd, quint32 target, quint32 patchAt) {
        const qint32 rel = qint32(qint64(target) - qint64(instrEnd));
        std::memcpy(c + patchAt, &rel, 4);
    };
    putDisp(l.rawIsActiveRva + 10, l.rawActiveVarRva, l.rawIsActiveRva + 6);
    putDisp(l.rawTakeRva + 14, l.rawXVarRva, l.rawTakeRva + 10);
    putDisp(l.setCursorBlankRva + 7, l.gpAuGlobalRva, l.setCursorBlankRva + 3);
    putDisp(processCallerRva + 13, l.processGrabRva, processCallerRva + 9);
    putDisp(setCursorCallerRva + 18, l.setCursorBlankRva, setCursorCallerRva + 14);

    QByteArray origIsActive(reinterpret_cast<const char*>(c + l.rawIsActiveRva + 4), 6);
    QByteArray origTake(reinterpret_cast<const char*>(c + l.rawTakeRva + 4), 10);
    QByteArray origGrab(reinterpret_cast<const char*>(c + l.grabMouseRva + 4), 7);
    QByteArray origRelease(reinterpret_cast<const char*>(c + l.releaseMouseRva + 4), 7);
    QByteArray origSetCursor(reinterpret_cast<const char*>(c + l.setCursorBlankRva), 7);
    QByteArray origProc(reinterpret_cast<const char*>(c + l.processGrabRva), 9);

    wayland_mouse::Controller ctrl;
    GuardState g;
    const bool installed = installWaylandMouseLook(base, l, &ctrl, &g, testMemWrite);
    CHECK(installed && g.installed);
    if (!g.why.isEmpty())
        std::fprintf(stderr, "  testWaylandHookRuntimeAndTrampolines: %s\n", qPrintable(g.why));

    // Verify endbr64 stayed intact at all 4 function entries.
    CHECK(std::memcmp(c + l.rawIsActiveRva, "\xf3\x0f\x1e\xfa", 4) == 0);
    CHECK(std::memcmp(c + l.rawTakeRva, "\xf3\x0f\x1e\xfa", 4) == 0);
    CHECK(std::memcmp(c + l.grabMouseRva, "\xf3\x0f\x1e\xfa", 4) == 0);
    CHECK(std::memcmp(c + l.releaseMouseRva, "\xf3\x0f\x1e\xfa", 4) == 0);

    // Execute patched AuRawMouse::IsActive() and Take() while unlocked -> fallback to s_Raw*.
    auto* rawActive = reinterpret_cast<qint32*>(d + 0x00);
    auto* rawX = reinterpret_cast<qint32*>(d + 0x04);
    auto* rawY = reinterpret_cast<qint32*>(d + 0x08);
    *rawActive = 0;
    *rawX = -17;
    *rawY = 23;
    auto isActiveFn = reinterpret_cast<bool (*)()>(base + l.rawIsActiveRva);
    auto takeFn = reinterpret_cast<QPoint (*)()>(base + l.rawTakeRva);
    auto grabFn = reinterpret_cast<void (*)(void*)>(base + l.grabMouseRva);
    auto releaseFn = reinterpret_cast<void (*)(void*)>(base + l.releaseMouseRva);
    auto setCursorBlankFn = reinterpret_cast<quintptr (*)(void*, void*)>(base + setCursorCallerRva);
    auto processCallerFn = reinterpret_cast<int (*)(void*)>(base + processCallerRva);
    CHECK(!isActiveFn());
    *rawActive = 1;
    CHECK(isActiveFn());
    const QPoint pt = takeFn();
    CHECK(pt.x() == -17 && pt.y() == 23);
    CHECK(*rawX == 0 && *rawY == 0);

    // Fake view buffer verifying applyDeltaToView locks m_ControlLock and adds into m_MouseVecAtom.
    QByteArray fakeView(0xb00, '\0');
    auto* mutex = new (fakeView.data() + l.controlLockOffset) QMutex();
    auto* vec = reinterpret_cast<QPoint*>(fakeView.data() + l.mouseVecAtomOffset);
    *vec = QPoint(10, -5);
    waylandMouseHook::applyDeltaToView(fakeView.data(), -3, 12, l);
    CHECK(vec->x() == 7 && vec->y() == 7);

    // Unlocked Stub 6 executes original path (returns 0) and leaves m_MouseVecAtom untouched.
    CHECK(processCallerFn(fakeView.data()) == 0);
    CHECK(vec->x() == 7 && vec->y() == 7);

    // Exercise locked paths and Stubs 3-6 via StateOps override.
    static std::atomic<bool> s_fakeLocked{false};
    static std::atomic<int> s_fakeDx{0}, s_fakeDy{0};
    static std::atomic<int> s_fakeLocks{0}, s_fakeUnlocks{0};
    static std::atomic<bool> s_fakeFocus{true};
    s_fakeLocked = true;
    s_fakeDx = 19;
    s_fakeDy = -41;
    s_fakeLocks = 0;
    s_fakeUnlocks = 0;
    s_fakeFocus = true;
    static const waylandMouseHook::StateOps kFakeOps = {
        [](wayland_mouse::Controller*) { return s_fakeLocked.load(std::memory_order_acquire); },
        [](wayland_mouse::Controller*, int* dx, int* dy) {
            *dx = s_fakeDx.exchange(0, std::memory_order_acq_rel);
            *dy = s_fakeDy.exchange(0, std::memory_order_acq_rel);
        },
        [](wayland_mouse::Controller*, QWidget*) {
            s_fakeLocks.fetch_add(1, std::memory_order_acq_rel);
            return true;
        },
        [](wayland_mouse::Controller*) { s_fakeUnlocks.fetch_add(1, std::memory_order_acq_rel); },
        [](QWidget*) { return s_fakeFocus.load(std::memory_order_acquire); },
    };
    waylandMouseHook::setStateOps(&kFakeOps);

    // Locked Stub 1 (IsActive) overrides s_RawActive == 0.
    *rawActive = 0;
    CHECK(isActiveFn());

    // Locked Stub 2 (Take) returns fake delta and leaves s_RawX/Y untouched.
    *rawX = 55;
    *rawY = -66;
    const long takesBefore = *waylandMouseHook::rawTakeCounter();
    const QPoint lockedPt = takeFn();
    CHECK(lockedPt.x() == 19 && lockedPt.y() == -41);
    CHECK(*rawX == 55 && *rawY == -66);
    CHECK(*waylandMouseHook::rawTakeCounter() == takesBefore + 1);

    // Locked Stub 6 (ProcessControls .part.0) consumes delta into m_MouseVecAtom and jumps to processUiRva (returns 1).
    s_fakeDx = -4;
    s_fakeDy = 9;
    const long procBefore = *waylandMouseHook::processControlsCounter();
    CHECK(processCallerFn(fakeView.data()) == 1);
    CHECK(vec->x() == 3 && vec->y() == 16);
    CHECK(*waylandMouseHook::processControlsCounter() == procBefore + 1);

    // Stub 5 (SetCursor blank) -> Stub 4 (ReleaseMouse) with MouseGrab == false: keeps lock, counts once.
    fakeView[l.freeMouseOffset] = 0;
    fakeView[l.sceneRenderedOffset] = 1;
    fakeView[l.mouseGrabbedOffset] = 0;
    int fakeAtom = 1;
    const long lockReqBefore = *waylandMouseHook::lockRequestCounter();
    CHECK(setCursorBlankFn(fakeView.data(), &fakeAtom) == base + l.gpAuGlobalRva);
    CHECK(s_fakeLocks.load() == 1);
    CHECK(*waylandMouseHook::lockRequestCounter() == lockReqBefore + 1);
    releaseFn(fakeView.data());
    CHECK(s_fakeUnlocks.load() == 0);
    // Direct ReleaseMouse (not following SetCursor blank) unlocks.
    releaseFn(fakeView.data());
    CHECK(s_fakeUnlocks.load() == 1);

    // Stub 5 (SetCursor blank) -> Stub 3 (GrabMouse) with MouseGrab == true: does NOT double-count lockRequestCount.
    const long lockReqBeforeGrab = *waylandMouseHook::lockRequestCounter();
    CHECK(setCursorBlankFn(fakeView.data(), &fakeAtom) == base + l.gpAuGlobalRva);
    grabFn(fakeView.data());
    CHECK(*waylandMouseHook::lockRequestCounter() == lockReqBeforeGrab + 1);
    // Standalone GrabMouse increments lockRequestCount once.
    grabFn(fakeView.data());
    CHECK(*waylandMouseHook::lockRequestCounter() == lockReqBeforeGrab + 2);

    // Concurrent hook execution + uninstallWaylandMouseLook() deterministically waits until s_inFlight == 0
    // before returning and clearing s_wayland (no UAF on Controller teardown).
    static std::atomic<bool> s_blockInIsLocked{false};
    static std::atomic<bool> s_enteredIsLocked{false};
    static std::atomic<bool> s_allowExitIsLocked{false};
    static std::atomic<bool> s_exitedIsLocked{false};
    s_blockInIsLocked = true;
    s_enteredIsLocked = false;
    s_allowExitIsLocked = false;
    s_exitedIsLocked = false;
    static const waylandMouseHook::StateOps kBlockingOps = {
        [](wayland_mouse::Controller*) {
            if (s_blockInIsLocked.exchange(false, std::memory_order_acq_rel)) {
                s_enteredIsLocked.store(true, std::memory_order_release);
                while (!s_allowExitIsLocked.load(std::memory_order_acquire))
                    std::this_thread::yield();
                s_exitedIsLocked.store(true, std::memory_order_release);
            }
            return s_fakeLocked.load(std::memory_order_acquire);
        },
        kFakeOps.takeDelta,
        kFakeOps.lockForWidget,
        kFakeOps.unlock,
        kFakeOps.hasFocus,
    };
    waylandMouseHook::setStateOps(&kBlockingOps);
    std::thread reader([&] { (void)waylandMouseHook::rawMouseIsActive(); });
    while (!s_enteredIsLocked.load(std::memory_order_acquire))
        std::this_thread::yield();
    std::thread releaser([&] {
        usleep(10000);
        s_allowExitIsLocked.store(true, std::memory_order_release);
    });
    uninstallWaylandMouseLook(testMemWrite);
    CHECK(s_exitedIsLocked.load(std::memory_order_acquire));
    CHECK(waylandMouseHook::inFlightCount() == 0);
    releaser.join();
    reader.join();
    waylandMouseHook::setStateOps(nullptr);
    mutex->~QMutex();

    // Uninstall restored all 6 original byte sequences cleanly.
    CHECK(QByteArray(reinterpret_cast<const char*>(c + l.rawIsActiveRva + 4), 6) == origIsActive);
    CHECK(QByteArray(reinterpret_cast<const char*>(c + l.rawTakeRva + 4), 10) == origTake);
    CHECK(QByteArray(reinterpret_cast<const char*>(c + l.grabMouseRva + 4), 7) == origGrab);
    CHECK(QByteArray(reinterpret_cast<const char*>(c + l.releaseMouseRva + 4), 7) == origRelease);
    CHECK(QByteArray(reinterpret_cast<const char*>(c + l.setCursorBlankRva), 7) == origSetCursor);
    CHECK(QByteArray(reinterpret_cast<const char*>(c + l.processGrabRva), 9) == origProc);

    munmap(codeMem, 2 * page);
}

static void testWaylandControllerGracefulWithoutWayland()
{
    QString logLine;
    wayland_mouse::Controller ctrl([&logLine](const QString& s) { logLine = s; });
    CHECK(!ctrl.init());
    CHECK(!ctrl.available());
    CHECK(!ctrl.isLocked());
    CHECK(!ctrl.lockForWidget(nullptr));
    CHECK(!ctrl.isLocked());
    int dx = 42, dy = -42;
    ctrl.takeDelta(&dx, &dy);
    CHECK(dx == 0 && dy == 0);
    ctrl.unlock();
    ctrl.shutdown();
    CHECK(!ctrl.available());
    CHECK(!ctrl.isLocked());
    CHECK(!logLine.isEmpty());

    // HookOptions default and JSON round-trip.
    HookOptions defaults;
    CHECK(defaults.waylandMouseLook);
    CHECK(defaults.toJson().value(QStringLiteral("waylandMouseLook")).toBool(false));
    QString note;
    const HookOptions disabled = parseOptions(QByteArrayLiteral(R"({"waylandMouseLook": false})"), &note);
    CHECK(!disabled.waylandMouseLook);
    CHECK(note.isEmpty());
}

static void testManifestWaylandOptionSchema()
{
    const QString manifestPath = QDir(QFileInfo(QString::fromUtf8(__FILE__)).absolutePath())
                                     .filePath(QStringLiteral("../mod.json"));
    QFile f(manifestPath);
    CHECK(f.open(QIODevice::ReadOnly));
    if (!f.isOpen())
        return;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    CHECK(doc.isObject());
    const QJsonArray options = doc.object().value(QStringLiteral("options")).toArray();
    bool found = false;
    for (const QJsonValue& v : options) {
        const QJsonObject o = v.toObject();
        if (o.value(QStringLiteral("id")).toString() == QStringLiteral("wayland-mouse-look")) {
            found = true;
            CHECK(o.value(QStringLiteral("name")).toString() == QStringLiteral("Wayland Mouse Look"));
            CHECK(o.value(QStringLiteral("default")).toString() == QStringLiteral("on"));
            CHECK(o.value(QStringLiteral("choices")).toArray().size() == 2);
        }
    }
    CHECK(found);
}

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    testCodepatchAndStubs();
    testExportTarget();
    testReadServerState();
    testWaylandAccumulatorPreservesSubpixelMotion();
    testWaylandHookRuntimeAndTrampolines();
    testWaylandControllerGracefulWithoutWayland();
    testManifestWaylandOptionSchema();
    testLinuxClientElf();
    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
