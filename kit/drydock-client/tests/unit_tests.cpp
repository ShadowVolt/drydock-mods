// SPDX-License-Identifier: MIT
// Unit tests for the parts of the library hook that don't need the game: the PE/COFF symbol
// reader, the byte-pattern search, the thumbnail rules, the design hash in a thumbnail, the save window
// and the request/result files.
// Built and run by build.sh (`./build.sh test`). Plain asserts, no test framework.

#include "../src/coffsymbols.h"
#include "../src/confirmdialog.h"
#include "../src/dialogwatch.h"
#include "../src/chatreply.h"
#include "../src/exporttarget.h"
#include "../src/librarytext.h"
#include "../src/librarylist.h"
#include "../src/libraryrefresh.h"
#include "../src/gamelocks.h"
#include "../src/gamebinding.h"
#include "../src/guards.h"
#include "../src/knownbuilds.h"
#include "../src/trashall.h"
#include "../src/lifetimes.h"
#include "../src/pngstamp.h"
#include "../src/patterns.h"
#include "../src/perfreport.h"
#include "../src/request.h"
#include "../src/stacksampler.h"
#include "../src/thumbnail.h"
#ifdef DRYDOCK_AS_MOD
#include "osm_native.h"
#endif

#include <QApplication>
#include <QBuffer>
#include <QDataStream>
#include <QCheckBox>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QKeyEvent>
#include <QMessageBox>
#include <QPainter>
#include <QLabel>
#include <QBoxLayout>
#include <QListWidget>
#include <QSpinBox>
#include <QPushButton>
#include <QTimer>
#include <QDateTime>
#include <QElapsedTimer>
#include <QMutex>
#include <cstddef>
#include <thread>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QPointer>
#include <QRegularExpression>
#include <QSysInfo>
#include <QTemporaryDir>
#include <QTextBrowser>
#include <QTextDocument>
#include <QUrl>
#include <cstdio>
#include <functional>
#include <atomic>
#include <cmath>
#include <cstring>
#include <vector>
#include <new>
#include <stdexcept>
#include <windows.h>

static int g_failed = 0;
static int g_passed = 0;

#ifdef DRYDOCK_AS_MOD
extern "C" {
const OsmHost* osm_host = nullptr;
const OsmNative* osm_native = nullptr;
}

static int g_modPatchCalls = 0;
static bool g_modPatchRefuse = false;

static int testHostPatch(void*, uintptr_t at, const uint8_t* expect, const uint8_t* bytes, uint32_t size)
{
    ++g_modPatchCalls;
    if (g_modPatchRefuse)
        return 0;
    if (std::memcmp(reinterpret_cast<const void*>(at), expect, size) != 0)
        return 0;
    DWORD old = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(at), size, PAGE_EXECUTE_READWRITE, &old))
        return 0;
    std::memcpy(reinterpret_cast<void*>(at), bytes, size);
    DWORD ignored = 0;
    VirtualProtect(reinterpret_cast<void*>(at), size, old, &ignored);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(at), size);
    return 1;
}

static const OsmNative kTestOsmNative = {sizeof(OsmNative), OSM_API_VERSION, nullptr, nullptr, testHostPatch, nullptr};
#endif

#define CHECK(cond)                                                                    \
    do {                                                                               \
        if (cond) {                                                                    \
            ++g_passed;                                                                \
        } else {                                                                       \
            ++g_failed;                                                                \
            std::fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);       \
        }                                                                              \
    } while (0)

// A function with a name we can look up in this test exe's own COFF symbol table.
extern "C" __attribute__((noinline, used)) int drydock_test_marker_function(int x)
{
    return x * 7 + 3;
}

static void testCoffReadsOwnSymbols()
{
    QFile f(QCoreApplication::applicationFilePath());
    CHECK(f.open(QIODevice::ReadOnly));
    const QByteArray bytes = f.readAll();

    CoffSymbols syms;
    QString err;
    CHECK(syms.load(bytes, &err));
    CHECK(err.isEmpty());
    CHECK(syms.symbolCount() > 100);
    CHECK(syms.imageBase() != 0);
    CHECK(syms.timestamp() != 0);

    // The symbol's RVA plus the running module's base must be the function's address.
    const quint32 rva = syms.rva("drydock_test_marker_function");
    CHECK(rva != 0);
    const quintptr base = reinterpret_cast<quintptr>(GetModuleHandleW(nullptr));
    CHECK(base + rva == reinterpret_cast<quintptr>(&drydock_test_marker_function));

    // A function's end is the next text symbol after it.
    const quint32 end = syms.functionEnd(rva);
    CHECK(end > rva);
    CHECK(end - rva < 0x1000);

    CHECK(syms.rva("no_such_symbol_anywhere_12345") == 0);
}

static void testCoffRejectsGarbage()
{
    CoffSymbols syms;
    QString err;
    CHECK(!syms.load(QByteArray("not a PE file at all"), &err));
    CHECK(!err.isEmpty());

    QByteArray truncated(0x100, '\0');
    truncated[0] = 'M';
    truncated[1] = 'Z';
    truncated[0x3c] = char(0xf0); // e_lfanew past the end
    err.clear();
    CHECK(!syms.load(truncated, &err));
    CHECK(!err.isEmpty());
}

static void testPatterns()
{
    const QByteArray hay = QByteArray::fromHex("90 90 b9 b8 00 00 00 e8 25 7c 89 01 c3");
    CHECK(countBytes(hay, QByteArray::fromHex("b9 b8 00 00 00")) == 1);
    CHECK(countBytes(hay, QByteArray::fromHex("90")) == 2);
    CHECK(countBytes(hay, QByteArray::fromHex("b9 b8 00 00 01")) == 0);
    CHECK(countBytes(hay, QByteArray()) == 0);
    CHECK(countBytes(QByteArray(), QByteArray::fromHex("90")) == 0);
}

static void testThumbnailFromGrab()
{
    // A wide grab is scaled to fit 256x256, keeping its aspect ratio, and converted to RGB32
    // (the shipped client's own grab format).
    QImage grab(1920, 1080, QImage::Format_ARGB32);
    grab.fill(Qt::red);
    QString err;
    const QImage t = thumbnailFromGrab(grab, &err);
    CHECK(err.isEmpty());
    CHECK(t.width() == 256);
    CHECK(t.height() == 144);
    CHECK(t.format() == QImage::Format_RGB32);

    // A small grab is scaled up to fit, like the stock dialog's scaled(256, 256).
    QImage small(64, 32, QImage::Format_RGB32);
    small.fill(Qt::blue);
    const QImage t2 = thumbnailFromGrab(small, &err);
    CHECK(t2.width() == 256);
    CHECK(t2.height() == 128);
    CHECK(t2.format() == QImage::Format_RGB32);

    // Tall and square grabs: never over 256 either way.
    const QImage t3 = thumbnailFromGrab(QImage(300, 1200, QImage::Format_RGB32), &err);
    CHECK(t3.width() == 64 && t3.height() == 256);
    const QImage t4 = thumbnailFromGrab(QImage(1000, 1000, QImage::Format_ARGB32), &err);
    CHECK(t4.width() == 256 && t4.height() == 256 && t4.format() == QImage::Format_RGB32);

    CHECK(thumbnailFromGrab(QImage(), &err).isNull());
    CHECK(!err.isEmpty());
}

static void testThumbnailFromFile()
{
    QTemporaryDir dir;
    CHECK(dir.isValid());

    // Larger than 256: scaled down to fit.
    QImage big(600, 300, QImage::Format_RGB32);
    big.fill(Qt::green);
    const QString bigPath = dir.filePath("big.png");
    CHECK(big.save(bigPath));
    QString err;
    QImage t = thumbnailFromFile(bigPath, &err);
    CHECK(err.isEmpty());
    CHECK(t.width() == 256 && t.height() == 128);
    CHECK(t.format() == QImage::Format_RGB32);

    // 256 or smaller: kept at its size, as the stock "Use picture file" does.
    QImage mid(200, 100, QImage::Format_RGB32);
    mid.fill(Qt::green);
    const QString midPath = dir.filePath("mid.png");
    CHECK(mid.save(midPath));
    t = thumbnailFromFile(midPath, &err);
    CHECK(t.width() == 200 && t.height() == 100);
    CHECK(t.format() == QImage::Format_RGB32);

    // The same rules from the file's bytes.
    QFile bf(bigPath);
    CHECK(bf.open(QIODevice::ReadOnly));
    t = thumbnailFromData(bf.readAll(), &err);
    CHECK(t.width() == 256 && t.height() == 128 && t.format() == QImage::Format_RGB32);
    CHECK(thumbnailFromData(QByteArray("not a picture"), &err).isNull());

    // Too small (the stock dialog refuses under 2 px) or missing: an error, no image.
    QImage tiny(1, 1, QImage::Format_RGB32);
    tiny.fill(Qt::green);
    const QString tinyPath = dir.filePath("tiny.png");
    CHECK(tiny.save(tinyPath));
    err.clear();
    CHECK(thumbnailFromFile(tinyPath, &err).isNull());
    CHECK(!err.isEmpty());
    err.clear();
    CHECK(thumbnailFromFile(dir.filePath("missing.png"), &err).isNull());
    CHECK(!err.isEmpty());
}

static QByteArray pngOf(const QImage& img)
{
    QByteArray b;
    QBuffer buf(&b);
    buf.open(QIODevice::WriteOnly);
    img.save(&buf, "PNG");
    return b;
}

static void testPngText()
{
    QImage img(4, 3, QImage::Format_RGB32);
    img.fill(Qt::darkCyan);
    const QByteArray plain = pngOf(img);
    CHECK(pngTextValues(plain, kSohHashKey).isEmpty());

    // Added after IHDR; the picture still loads, unchanged, and Qt's own reader sees the same text.
    const QByteArray hash = sha256Hex("design bytes");
    const QByteArray tagged = pngWithText(plain, kSohHashKey, hash);
    CHECK(tagged.size() == plain.size() + 12 + int(qstrlen(kSohHashKey)) + 1 + hash.size());
    CHECK(tagged.mid(37, 4) == "tEXt");
    CHECK(pngTextValues(tagged, kSohHashKey) == QList<QByteArray>{hash});
    CHECK(pngTextValues(tagged, "other-key").isEmpty());
    QImage back;
    CHECK(back.loadFromData(tagged));
    CHECK(back.convertToFormat(QImage::Format_RGB32) == img);
    CHECK(back.text(QString::fromLatin1(kSohHashKey)) == QString::fromLatin1(hash));

    // A tEXt chunk Qt writes is read too (a writer that isn't ours).
    QImage withText = img;
    withText.setText(QString::fromLatin1(kSohHashKey), QStringLiteral("0123abcd"));
    CHECK(pngTextValues(pngOf(withText), kSohHashKey) == QList<QByteArray>{"0123abcd"});

    // The bytes `soh render --for-library` writes (withPngText in packages/core, a 2x1 image).
    const QByteArray fromCore = QByteArray::fromHex(
        "89504e470d0a1a0a0000000d49484452000000020000000108020000007b40e8dd0000005374455874647279646f636b2d"
        "736f682d73686132353600633066666565633066666565633066666565633066666565633066666565633066666565633066"
        "666565633066666565633066666565633066666565616263640c1d90d70000000f49444154789c63fccfc0c0c8f01f0007"
        "0a0201d25498140000000049454e44ae426082");
    CHECK(pngTextValues(fromCore, kSohHashKey) == QList<QByteArray>{QByteArray("c0ffee").repeated(10) + "abcd"});
    QImage core;
    CHECK(core.loadFromData(fromCore) && core.width() == 2 && core.height() == 1);

    // Damage: a bad CRC, a length past the end, a cut file, not a PNG. Nothing is trusted from there on.
    QByteArray badCrc = tagged;
    badCrc[33 + 8 + 3] = 'X'; // inside the tEXt chunk's key
    CHECK(pngTextValues(badCrc, kSohHashKey).isEmpty());
    QByteArray longLen = tagged;
    longLen[33] = char(0x7f);
    CHECK(pngTextValues(longLen, kSohHashKey).isEmpty());
    CHECK(pngTextValues(tagged.left(60), kSohHashKey).isEmpty());
    CHECK(pngTextValues(QByteArray("GIF89a and so on"), kSohHashKey).isEmpty());
    CHECK(pngTextValues(QByteArray(), kSohHashKey).isEmpty());

    // The writer refuses what isn't a PNG, and keys PNG doesn't allow.
    CHECK(pngWithText(QByteArray("nope"), kSohHashKey, hash).isEmpty());
    CHECK(pngWithText(plain, "", hash).isEmpty());
    CHECK(pngWithText(plain, QByteArray(80, 'k'), hash).isEmpty());
}

static void testThumbnailOrigin()
{
    QImage img(8, 8, QImage::Format_RGB32);
    img.fill(Qt::gray);
    const QByteArray plain = pngOf(img);
    const QByteArray mine("the design that is being saved"), other("a different design");

    QByteArray stamped;
    CHECK(thumbnailOrigin(pngWithText(plain, kSohHashKey, sha256Hex(mine)), mine, &stamped) == ThumbnailOrigin::ThisFile);
    CHECK(stamped == sha256Hex(mine));
    CHECK(sha256Hex(mine).size() == 64);
    // Upper-case hex is the same hash.
    CHECK(thumbnailOrigin(pngWithText(plain, kSohHashKey, sha256Hex(mine).toUpper()), mine) == ThumbnailOrigin::ThisFile);
    // Made for another file: the case from the online test.
    CHECK(thumbnailOrigin(pngWithText(plain, kSohHashKey, sha256Hex(other)), mine, &stamped) == ThumbnailOrigin::AnotherFile);
    CHECK(stamped == sha256Hex(other));
    // The same file changed after the render counts as another file too.
    CHECK(thumbnailOrigin(pngWithText(plain, kSohHashKey, sha256Hex(mine)), mine + "x") == ThumbnailOrigin::AnotherFile);
    // Two stamps that disagree: not trusted.
    const QByteArray two = pngWithText(pngWithText(plain, kSohHashKey, sha256Hex(mine)), kSohHashKey, sha256Hex(other));
    CHECK(thumbnailOrigin(two, mine) == ThumbnailOrigin::AnotherFile);
    // No stamp, or not a PNG: not marked.
    CHECK(thumbnailOrigin(plain, mine) == ThumbnailOrigin::NotMarked);
    QByteArray bmp;
    {
        QBuffer buf(&bmp);
        buf.open(QIODevice::WriteOnly);
        img.save(&buf, "BMP");
    }
    CHECK(thumbnailOrigin(bmp, mine) == ThumbnailOrigin::NotMarked);
    CHECK(originName(ThumbnailOrigin::ThisFile) == "this file");
    CHECK(originName(ThumbnailOrigin::AnotherFile) == "another file");
    CHECK(originName(ThumbnailOrigin::NotMarked) == "not marked");
    CHECK(originName(ThumbnailOrigin::DesignerView) == "designer view");
}

static SaveQuestion question(ThumbnailOrigin origin)
{
    SaveQuestion q;
    q.designName = QStringLiteral("Marram Light");
    q.fileName = QStringLiteral("Marram Light (V13).SoH");
    q.characterName = QStringLiteral("Ada Quill");
    q.thumbnail = QImage(256, 144, QImage::Format_RGB32);
    q.thumbnail.fill(Qt::darkBlue);
    q.report = QStringList{QStringLiteral("Data 6,373,473 bytes"), QStringLiteral("<b>Success!</b>")};
    q.runMode = 1;
    q.origin = origin;
    return q;
}

static void sendKey(QWidget* to, int key)
{
    QKeyEvent press(QEvent::KeyPress, key, Qt::NoModifier);
    QCoreApplication::sendEvent(to, &press);
    QKeyEvent release(QEvent::KeyRelease, key, Qt::NoModifier);
    QCoreApplication::sendEvent(to, &release);
}

static void testSaveDialogLayout()
{
    for (ThumbnailOrigin o : {ThumbnailOrigin::ThisFile, ThumbnailOrigin::DesignerView, ThumbnailOrigin::AnotherFile,
                              ThumbnailOrigin::NotMarked}) {
        const bool doubtful = o == ThumbnailOrigin::AnotherFile || o == ThumbnailOrigin::NotMarked;
        SaveToLibraryDialog dlg(nullptr, question(o));
        auto* save = dlg.findChild<QPushButton*>("saveButton");
        auto* cancel = dlg.findChild<QPushButton*>("cancelButton");
        CHECK(save && cancel);
        if (!save || !cancel)
            continue;
        CHECK(save->text() == "Save to library");
        CHECK(cancel->text() == "Cancel");
        CHECK(cancel->isDefault());
        CHECK(!save->isDefault() && !save->autoDefault());
        CHECK(save->focusPolicy() == Qt::NoFocus);
        CHECK(dlg.findChildren<QTimer*>().isEmpty()); // nothing closes it by itself
        CHECK(!(dlg.windowFlags() & Qt::WindowContextHelpButtonHint)); // no "?" in the title bar

        // The design's name, the file name, the thumbnail at its own size.
        CHECK(dlg.findChild<QLabel*>("designName")->text() == "Design: Marram Light");
        CHECK(dlg.findChild<QLabel*>("fileName")->text() == "File: Marram Light (V13).SoH");
        CHECK(dlg.findChild<QLabel*>("characterName") &&
              dlg.findChild<QLabel*>("characterName")->text() == "Character: Ada Quill");
        auto* report = dlg.findChild<QTextBrowser*>("report");
        CHECK(report && !report->openLinks() && !report->openExternalLinks());
        auto* pic = dlg.findChild<QLabel*>("thumbnail");
        CHECK(pic && pic->pixmap(Qt::ReturnByValue).size() == QSize(256, 144));
        CHECK(pic && pic->size() == QSize(256, 256));
        const QString check = dlg.findChild<QLabel*>("thumbnailCheck")->text();

        // A doubtful thumbnail: warned in plain words, Save disabled until "Save anyway" is ticked.
        auto* anyway = dlg.findChild<QCheckBox*>("saveAnyway");
        CHECK(dlg.needsSaveAnyway() == doubtful);
        CHECK(bool(anyway) == doubtful);
        CHECK(bool(dlg.findChild<QLabel*>("warningIcon")) == doubtful);
        CHECK(save->isEnabled() == !doubtful);
        if (o == ThumbnailOrigin::AnotherFile)
            CHECK(check == "This thumbnail was made from a different version of Marram Light (V13).SoH, or from "
                           "another design. If you save, the library will show this picture for Marram Light.");
        if (o == ThumbnailOrigin::NotMarked)
            CHECK(check.contains("doesn't say which design") && check.contains("Marram Light (V13).SoH"));
        if (o == ThumbnailOrigin::ThisFile)
            CHECK(check == "The thumbnail was rendered from this file.");
        if (o == ThumbnailOrigin::DesignerView)
            CHECK(check == "The thumbnail is what the designer view showed just before finalize.");
        if (anyway) {
            CHECK(!anyway->isChecked());
            dlg.accept(); // what a click on the disabled button can't do is refused here too
            CHECK(dlg.result() != QDialog::Accepted);
            anyway->setChecked(true);
            CHECK(save->isEnabled());
            anyway->setChecked(false);
            CHECK(!save->isEnabled());
        }

        // Save sits far from Cancel: Save at the left edge, Cancel at the right.
        dlg.show();
        QCoreApplication::processEvents();
        const QRect s = save->geometry(), c = cancel->geometry();
        CHECK(s.right() < c.left());
        CHECK(c.left() - s.right() >= 300);
        CHECK(dlg.width() >= 760);
        dlg.hide();
    }
}

static void testSaveDialogKeys()
{
    // Enter, Return and Esc all cancel, whether they reach the window, Cancel or the tick box.
    for (int key : {int(Qt::Key_Return), int(Qt::Key_Enter), int(Qt::Key_Escape)}) {
        for (const char* target : {"", "cancelButton", "saveAnyway"}) {
            SaveToLibraryDialog dlg(nullptr, question(ThumbnailOrigin::AnotherFile));
            dlg.show();
            QCoreApplication::processEvents();
            dlg.findChild<QCheckBox*>("saveAnyway")->setChecked(true); // even with the warning passed
            QWidget* to = *target ? dlg.findChild<QWidget*>(target) : static_cast<QWidget*>(&dlg);
            CHECK(to);
            if (!to)
                continue;
            sendKey(to, key);
            CHECK(dlg.result() == QDialog::Rejected);
            CHECK(!dlg.isVisible());
        }
    }
    // Cancel cancels.
    {
        SaveToLibraryDialog dlg(nullptr, question(ThumbnailOrigin::ThisFile));
        dlg.show();
        QCoreApplication::processEvents();
        dlg.findChild<QPushButton*>("cancelButton")->click();
        CHECK(dlg.result() == QDialog::Rejected);
    }
    // Only a click on Save saves.
    {
        SaveToLibraryDialog dlg(nullptr, question(ThumbnailOrigin::ThisFile));
        dlg.show();
        QCoreApplication::processEvents();
        dlg.findChild<QPushButton*>("saveButton")->click();
        CHECK(dlg.result() == QDialog::Accepted);
    }
    // confirmLibrarySave runs the window modally: Enter or Esc at the focused widget answers no.
    for (int key : {int(Qt::Key_Return), int(Qt::Key_Escape)}) {
        bool anyway = true;
        QTimer::singleShot(50, [key] {
            if (QWidget* w = QApplication::activeModalWidget())
                sendKey(w->focusWidget() ? w->focusWidget() : w, key);
        });
        QTimer::singleShot(5000, [] { // a backstop, so a broken key path fails instead of hanging
            if (auto* w = qobject_cast<QDialog*>(QApplication::activeModalWidget()))
                w->done(99);
        });
        CHECK(confirmLibrarySave(nullptr, question(ThumbnailOrigin::ThisFile), &anyway) == SaveAnswer::Cancel);
        CHECK(!anyway);
    }
}

// --- Lifetimes and locks (fix round 2) ---

// A stand-in for the game binding: counts the lock calls and can throw where told.
struct FakeGame
{
    mutable int sceneLocks = 0, sceneUnlocks = 0, designLocks = 0, designUnlocks = 0;
    bool hasPerson = true, hasStudio = true, hasDesign = true;
    bool unlockDesignThrows = false;
    bool lockSceneThrows = false;  // the game's lock call throws after taking the lock
    bool lockDesignThrows = false;
    game::DaPerson person;
    game::DaDesigner studio;
    game::AuDesign design;

    bool lockSceneAtom(QWidget*, game::DaPerson** p) const
    {
        ++sceneLocks;
        if (lockSceneThrows)
            throw std::runtime_error("lock call failed");
        *p = hasPerson ? const_cast<game::DaPerson*>(&person) : nullptr;
        return *p != nullptr;
    }
    void unlockSceneAtom(QWidget*) const { ++sceneUnlocks; }
    game::DaDesigner* parentDesigner(game::DaPerson*) const
    {
        return hasStudio ? const_cast<game::DaDesigner*>(&studio) : nullptr;
    }
    const game::AuDesign* lockDesignForRead(game::DaDesigner*) const
    {
        ++designLocks;
        if (lockDesignThrows)
            throw std::runtime_error("design lock call failed");
        return hasDesign ? &design : nullptr;
    }
    void unlockDesign(game::DaDesigner*) const
    {
        ++designUnlocks;
        if (unlockDesignThrows)
            throw std::runtime_error("unlock failed");
    }
};

static void testGameLocksReleasedOnThrow()
{
    // The work under both locks throws (say Clone or Pack runs out of memory): both are released,
    // the design lock first, and the exception still reaches the job's catch.
    {
        FakeGame g;
        bool caught = false;
        int ran = 0;
        try {
            gamelocks::withStudioDesignLocked(g, nullptr, [&](const game::AuDesign* d, game::DaPerson* p) {
                ++ran;
                CHECK(d == &g.design && p == &g.person);
                CHECK(g.sceneUnlocks == 0 && g.designUnlocks == 0); // still held while the work runs
                throw std::bad_alloc();
            });
        } catch (const std::bad_alloc&) {
            caught = true;
        }
        CHECK(caught && ran == 1);
        CHECK(g.sceneLocks == 1 && g.sceneUnlocks == 1);
        CHECK(g.designLocks == 1 && g.designUnlocks == 1);
    }
    // Normal exit: each lock released once.
    {
        FakeGame g;
        gamelocks::withStudioDesignLocked(g, nullptr, [&](const game::AuDesign*, game::DaPerson*) {});
        CHECK(g.sceneLocks == 1 && g.sceneUnlocks == 1 && g.designLocks == 1 && g.designUnlocks == 1);
    }
    // No avatar: the scene lock is still released (as DesignerFinalize does), the work doesn't run.
    {
        FakeGame g;
        g.hasPerson = false;
        bool ran = false;
        gamelocks::withStudioDesignLocked(g, nullptr, [&](const game::AuDesign*, game::DaPerson*) { ran = true; });
        CHECK(!ran && g.sceneUnlocks == 1 && g.designLocks == 0 && g.designUnlocks == 0);
    }
    // No studio: the same.
    {
        FakeGame g;
        g.hasStudio = false;
        bool ran = false;
        gamelocks::withStudioDesignLocked(g, nullptr, [&](const game::AuDesign*, game::DaPerson*) { ran = true; });
        CHECK(!ran && g.sceneUnlocks == 1 && g.designLocks == 0);
    }
    // The studio has no design: the design lock is released anyway.
    {
        FakeGame g;
        g.hasDesign = false;
        const game::AuDesign* seen = &g.design;
        gamelocks::withStudioDesignLocked(g, nullptr, [&](const game::AuDesign* d, game::DaPerson*) { seen = d; });
        CHECK(seen == nullptr && g.designUnlocks == 1 && g.sceneUnlocks == 1);
    }
    // An unlock that throws can't stop the other unlock, and can't end the process mid-unwind.
    {
        FakeGame g;
        g.unlockDesignThrows = true;
        bool caught = false;
        try {
            gamelocks::withStudioDesignLocked(g, nullptr, [&](const game::AuDesign*, game::DaPerson*) {
                throw std::runtime_error("work failed");
            });
        } catch (const std::runtime_error& e) {
            caught = QByteArray(e.what()) == "work failed";
        }
        CHECK(caught);
        CHECK(g.designUnlocks == 1 && g.sceneUnlocks == 1);
    }
    // The scene lock alone (anywhere mode), with the work throwing.
    {
        FakeGame g;
        bool caught = false;
        try {
            gamelocks::withSceneLocked(g, nullptr, [&](game::DaPerson*) { throw 42; });
        } catch (int) {
            caught = true;
        }
        CHECK(caught && g.sceneLocks == 1 && g.sceneUnlocks == 1);
    }
    // N1: the game's own lock call throws after it took the lock. The unlock still runs, as the stock
    // code's unlock runs whatever the lock call found; the work never runs.
    {
        FakeGame g;
        g.lockSceneThrows = true;
        bool caught = false, ran = false;
        try {
            gamelocks::withSceneLocked(g, nullptr, [&](game::DaPerson*) { ran = true; });
        } catch (const std::runtime_error&) {
            caught = true;
        }
        CHECK(caught && !ran && g.sceneLocks == 1 && g.sceneUnlocks == 1);
    }
    {
        FakeGame g;
        g.lockDesignThrows = true;
        bool caught = false, ran = false;
        try {
            gamelocks::withStudioDesignLocked(g, nullptr, [&](const game::AuDesign*, game::DaPerson*) { ran = true; });
        } catch (const std::runtime_error&) {
            caught = true;
        }
        CHECK(caught && !ran && g.designLocks == 1 && g.designUnlocks == 1 && g.sceneUnlocks == 1);
    }
}

// Stands in for the stock finalize dialog: a QDialog the game makes with the view as its parent.
class FakeFinalizeDialog : public QDialog
{
public:
    using QDialog::QDialog;
};

static void testFinalizeDialogOwner()
{
    // Adopting takes it off the view at once: when the game replaces the view, the dialog survives,
    // and the owner deletes it when its scope ends normally.
    {
        auto* view = new QWidget;
        QPointer<QDialog> dlg = new FakeFinalizeDialog(view);
        const Qt::WindowFlags flags = dlg->windowFlags();
        {
            FinalizeDialogOwner owner;
            owner.adopt(dlg);
            CHECK(dlg->parent() == nullptr);
            CHECK(dlg->windowFlags() == flags);
            CHECK(view->findChildren<QDialog*>().isEmpty());
            delete view; // the game drops the view while the job still runs
            CHECK(dlg && owner.alive() && owner.get() == dlg.data());
        }
        CHECK(dlg.isNull()); // destroyed by the hook
    }
    // A throw (as from FinalizeDesign or the save) while the owner holds it: the dialog is left alone,
    // with no parent, so its unknown-state clone is never destroyed by anyone.
    {
        auto* view = new QWidget;
        QPointer<QDialog> dlg = new FakeFinalizeDialog(view);
        bool caught = false;
        try {
            FinalizeDialogOwner owner;
            owner.adopt(dlg);
            throw std::runtime_error("finalize threw");
        } catch (const std::runtime_error&) {
            caught = true;
        }
        CHECK(caught);
        CHECK(dlg && dlg->parent() == nullptr);
        delete view; // the view going later must not take it with it
        CHECK(!dlg.isNull());
        delete dlg.data(); // test cleanup only
    }
    // leak(): the job caught the throw itself and returns normally; still never deleted.
    {
        auto* view = new QWidget;
        QPointer<QDialog> dlg = new FakeFinalizeDialog(view);
        {
            FinalizeDialogOwner owner;
            owner.adopt(dlg);
            owner.leak();
        }
        delete view;
        CHECK(!dlg.isNull() && dlg->parent() == nullptr);
        delete dlg.data();
    }
    // An owner made inside a catch block (an exception already in flight) still deletes on a normal exit.
    {
        QPointer<QDialog> dlg = new FakeFinalizeDialog;
        try {
            throw 1;
        } catch (int) {
            FinalizeDialogOwner owner;
            owner.adopt(dlg);
        }
        CHECK(dlg.isNull());
    }
    // If something else deleted it, the owner doesn't touch it again.
    {
        QPointer<QDialog> dlg = new FakeFinalizeDialog;
        {
            FinalizeDialogOwner owner;
            owner.adopt(dlg);
            delete dlg.data();
            CHECK(!owner.alive());
        }
        CHECK(dlg.isNull());
    }
}

static void testSaveContext()
{
    auto* view = new QWidget;
    const SaveContext asked = saveContext(view, 1);
    CHECK(sameSaveContext(asked, view, 1));
    CHECK(!sameSaveContext(asked, view, 5));     // run mode changed
    auto* other = new QWidget;
    CHECK(!sameSaveContext(asked, other, 1));    // the view was replaced
    CHECK(!sameSaveContext(asked, nullptr, 1));  // no view now
    delete view;
    CHECK(!sameSaveContext(asked, other, 1));
    CHECK(!sameSaveContext(asked, nullptr, 1));
    delete other;
    CHECK(!sameSaveContext(saveContext(nullptr, 1), nullptr, 1)); // no view when asked: never the same
}

static void testSaveWindowParentDeleted()
{
    // The game deletes the window's parent while the question is up: the window goes with it, the
    // answer is "closed" (a cancel), and nothing is freed twice.
    {
        auto* parent = new QWidget;
        parent->show();
        QTimer::singleShot(50, [parent] { delete parent; });
        bool anyway = true;
        CHECK(confirmLibrarySave(parent, question(ThumbnailOrigin::ThisFile), &anyway) == SaveAnswer::WindowClosed);
        CHECK(!anyway);
    }
    // Answered normally: the window is deleted afterwards, not left on its parent.
    {
        QWidget parent;
        parent.show();
        QTimer::singleShot(50, [] {
            if (QWidget* w = QApplication::activeModalWidget())
                sendKey(w, Qt::Key_Escape);
        });
        CHECK(confirmLibrarySave(&parent, question(ThumbnailOrigin::ThisFile)) == SaveAnswer::Cancel);
        QCoreApplication::processEvents();
        CHECK(parent.findChildren<SaveToLibraryDialog*>().isEmpty());
    }
    // Only a click on Save is a Save.
    {
        QWidget parent;
        parent.show();
        QTimer::singleShot(50, [] {
            if (QWidget* w = QApplication::activeModalWidget())
                if (auto* b = w->findChild<QPushButton*>("saveButton"))
                    b->click();
        });
        CHECK(confirmLibrarySave(&parent, question(ThumbnailOrigin::ThisFile)) == SaveAnswer::Save);
        CHECK(parent.findChildren<SaveToLibraryDialog*>().isEmpty());
    }
}

static void testReportView()
{
    // The report's HTML can't load files or follow links.
    QTemporaryDir dir;
    const QString pic = dir.filePath("pic.png");
    QImage(4, 4, QImage::Format_RGB32).save(pic);
    const QUrl url = QUrl::fromLocalFile(pic);
    const QString html = QStringLiteral("<img src=\"%1\"><a href=\"%1\">x</a>").arg(url.toString());

    QTextBrowser plain; // what a stock QTextBrowser does, so this test can tell the difference
    plain.setHtml(html);
    CHECK(!plain.document()->resource(QTextDocument::ImageResource, url).isNull());

    QWidget host;
    QTextBrowser* view = newReportView(QStringList{html, QStringLiteral("<b>Success!</b>")}, &host);
    CHECK(!view->openLinks());
    CHECK(!view->openExternalLinks());
    CHECK(view->document()->resource(QTextDocument::ImageResource, url).isNull());
    CHECK(view->document()->resource(QTextDocument::StyleSheetResource, url).isNull());
    CHECK(view->toPlainText().contains("Success!"));
    const QUrl share(QStringLiteral("file://server/share/pic.png"));
    CHECK(view->document()->resource(QTextDocument::ImageResource, share).isNull());
}

static void testOriginAfterLoad()
{
    const QByteArray a = sha256Hex("one"), b = sha256Hex("two");
    CHECK(originAfterLoad(ThumbnailOrigin::ThisFile, a, a) == ThumbnailOrigin::ThisFile);
    CHECK(originAfterLoad(ThumbnailOrigin::ThisFile, a, b) == ThumbnailOrigin::AnotherFile);
    CHECK(originAfterLoad(ThumbnailOrigin::ThisFile, a, QByteArray()) == ThumbnailOrigin::AnotherFile); // gone
    CHECK(originAfterLoad(ThumbnailOrigin::NotMarked, a, b) == ThumbnailOrigin::AnotherFile);
    CHECK(originAfterLoad(ThumbnailOrigin::NotMarked, a, a) == ThumbnailOrigin::NotMarked);
    CHECK(originAfterLoad(ThumbnailOrigin::DesignerView, QByteArray(), b) == ThumbnailOrigin::DesignerView);
}

static void testHookDirAndPaths()
{
    CHECK(isAbsoluteDrivePath("C:/ships/a.SoH"));
    CHECK(isAbsoluteDrivePath("d:\\ships\\a.SoH"));
    CHECK(!isAbsoluteDrivePath("a.SoH"));
    CHECK(!isAbsoluteDrivePath("ships/a.SoH"));
    CHECK(!isAbsoluteDrivePath("C:a.SoH"));        // drive-relative
    CHECK(!isAbsoluteDrivePath("/ships/a.SoH"));   // root of whatever drive the client runs on
    CHECK(!isAbsoluteDrivePath("//server/share/a.SoH"));
    CHECK(!isAbsoluteDrivePath("\\\\server\\share\\a.SoH"));
    CHECK(!isAbsoluteDrivePath(""));

    CHECK(hookDirFrom("", "C:\\Local") == "C:/Local/Drydock/library-hook");
    CHECK(hookDirFrom("D:/hook", "C:/Local") == "D:/hook");
    CHECK(hookDirFrom("", "").isEmpty());          // nowhere to go: the hook does nothing
    CHECK(hookDirFrom("hook", "C:/Local").isEmpty()); // relative: would land in the install folder
    CHECK(hookDirFrom("", "Local").isEmpty());

    // Requests must give full paths.
    HookRequest r;
    QString err;
    CHECK(!parseRequest("p1", R"({"op":"finalize","mode":"designer","file":"a.SoH"})", &r, &err));
    CHECK(err.contains("full path"));
    err.clear();
    CHECK(!parseRequest("p2", R"({"op":"finalize","mode":"anywhere","file":"C:/x/a.SoH","thumbnail":"t.png"})", &r, &err));
    CHECK(err.contains("full path"));
    CHECK(parseRequest("p3", R"({"op":"finalize","mode":"anywhere","file":"C:/x/a.SoH","thumbnail":"C:/x/t.png"})", &r, &err));
}

static void testHookDirClaim()
{
    QTemporaryDir dir;
    const QString path = hookLockPath(dir.path());
    // The first hooked process takes the folder; a second one is refused while the first runs.
    {
        QLockFile first(path), second(path);
        CHECK(claimHookDir(&first));
        CHECK(!claimHookDir(&second));
        first.unlock();
        CHECK(claimHookDir(&second));
    }
    // A live holder keeps it however long it has run (a client open for hours): no age limit.
    {
        QLockFile first(path), second(path);
        CHECK(claimHookDir(&first));
        // Back-date the held lock by an hour (attribute access only, which the holder's share mode allows).
        bool aged = false;
        HANDLE h = CreateFileW(reinterpret_cast<const wchar_t*>(QDir::toNativeSeparators(path).utf16()),
                               FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            FILETIME now, old;
            GetSystemTimeAsFileTime(&now);
            ULARGE_INTEGER t;
            t.LowPart = now.dwLowDateTime;
            t.HighPart = now.dwHighDateTime;
            t.QuadPart -= 3600ULL * 10000000ULL;
            old.dwLowDateTime = t.LowPart;
            old.dwHighDateTime = t.HighPart;
            aged = SetFileTime(h, nullptr, nullptr, &old) != 0;
            CloseHandle(h);
        }
        CHECK(aged);
        CHECK(QFileInfo(path).lastModified().secsTo(QDateTime::currentDateTime()) > 3000);
        CHECK(!claimHookDir(&second));
    }
    // A lock left by a process that has gone (a crash) is taken over, however recent it is.
    {
        QFile f(path);
        CHECK(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(QByteArray("999999\n") + QCoreApplication::applicationName().toUtf8() + "\n" +
                QSysInfo::machineHostName().toUtf8() + "\n");
        f.close();
        QLockFile lock(path);
        CHECK(claimHookDir(&lock));
    }
}

static void testThumbnailLimit()
{
    CHECK(thumbnailWithinLimit(QImage(256, 256, QImage::Format_RGB32)));
    CHECK(thumbnailWithinLimit(QImage(256, 10, QImage::Format_RGB32)));
    CHECK(!thumbnailWithinLimit(QImage(257, 10, QImage::Format_RGB32)));
    CHECK(!thumbnailWithinLimit(QImage(10, 257, QImage::Format_RGB32)));
    CHECK(!thumbnailWithinLimit(QImage()));
}

static QByteArray json(const char* text)
{
    return QByteArray(text);
}

static void testRequestParsing()
{
    HookRequest r;
    QString err;

    CHECK(parseRequest("job1", json(R"({"op":"status"})"), &r, &err));
    CHECK(r.op == HookRequest::Status);
    CHECK(r.id == "job1");

    CHECK(parseRequest("job-2", json(R"({"op":"finalize","mode":"designer","file":"C:/x/a.SoH"})"), &r, &err));
    CHECK(r.op == HookRequest::Finalize);
    CHECK(r.mode == HookRequest::InDesigner);
    CHECK(r.file == "C:/x/a.SoH");
    CHECK(r.thumbnail.isEmpty());
    CHECK(r.timeoutMs == 60000);

    CHECK(parseRequest("j3", json(R"({"op":"finalize","mode":"anywhere","file":"C:/x/a.soh","thumbnail":"C:/x/t.png","timeoutMs":5000})"), &r, &err));
    CHECK(r.mode == HookRequest::Anywhere);
    CHECK(r.thumbnail == "C:/x/t.png");
    CHECK(r.timeoutMs == 5000);

    // From anywhere there is no designer view to grab, so a thumbnail file is required.
    err.clear();
    CHECK(!parseRequest("j4", json(R"({"op":"finalize","mode":"anywhere","file":"C:/x/a.SoH"})"), &r, &err));
    CHECK(!err.isEmpty());

    // Only .SoH files, as File|Open accepts.
    err.clear();
    CHECK(!parseRequest("j5", json(R"({"op":"finalize","mode":"designer","file":"C:/x/a.ship"})"), &r, &err));
    CHECK(!err.isEmpty());

    err.clear();
    CHECK(!parseRequest("j6", json(R"({"op":"finalize","mode":"sideways","file":"C:/x/a.SoH"})"), &r, &err));
    err.clear();
    CHECK(!parseRequest("j7", json(R"({"op":"publish"})"), &r, &err));
    err.clear();
    CHECK(!parseRequest("j8", json("not json"), &r, &err));
    err.clear();
    CHECK(!parseRequest("j9", json(R"({"op":"finalize","mode":"designer","file":"C:/x/a.SoH","timeoutMs":-1})"), &r, &err));
    err.clear();
    CHECK(!parseRequest("j10", json(R"({"op":"finalize","mode":"designer","file":"C:/x/a.SoH","timeoutMs":100000000})"), &r, &err));
}

static void testRequestIds()
{
    CHECK(isValidRequestId("abc-DEF_123"));
    CHECK(!isValidRequestId(""));
    CHECK(!isValidRequestId("../evil"));
    CHECK(!isValidRequestId("a b"));
    CHECK(!isValidRequestId(QString(65, 'a')));
}

static void testResultFileIsAtomic()
{
    QTemporaryDir dir;
    CHECK(dir.isValid());
    QJsonObject o;
    o["ok"] = true;
    o["messages"] = QJsonArray{QStringLiteral("one"), QStringLiteral("two")};
    QString err;
    CHECK(writeJsonAtomically(dir.filePath("r.json"), o, &err));
    QFile f(dir.filePath("r.json"));
    CHECK(f.open(QIODevice::ReadOnly));
    const QJsonObject back = QJsonDocument::fromJson(f.readAll()).object();
    CHECK(back["ok"].toBool());
    CHECK(back["messages"].toArray().size() == 2);
    CHECK(!QFile::exists(dir.filePath("r.json.tmp")));
}

// --- Round 3: the library list, storage media and open-from-library ---

static void testSignalLatch()
{
    QObject sender;
    SignalLatch latch;
    CHECK(!latch.watch(&sender, "noSuchSignal()"));
    CHECK(!latch.watch(nullptr, "objectNameChanged(QString)"));
    CHECK(latch.watch(&sender, "objectNameChanged(QString)"));
    CHECK(latch.count() == 0);
    sender.setObjectName("a");
    sender.setObjectName("b");
    CHECK(latch.count() == 2);
    latch.reset();
    CHECK(latch.count() == 0);
}

static void testRefreshPolicy()
{
    // After the one request, the only choices are to wait, to take the answer, or to stop. There is no
    // "send again" for a timer to reach.
    RefreshPolicy p;
    p.waitMs = 1000;
    CHECK(waitAction(10, false, p) == RefreshAction::Wait);
    CHECK(waitAction(10, true, p) == RefreshAction::Answered);
    CHECK(waitAction(999, false, p) == RefreshAction::Wait);
    CHECK(waitAction(1000, false, p) == RefreshAction::GiveUp); // never "an empty library"
    CHECK(waitAction(5000, true, p) == RefreshAction::Answered);
    RefreshPolicy d;
    CHECK(d.waitMs >= 2000);
}

static void runUntil(const bool& flag, int ms)
{
    QElapsedTimer t;
    t.start();
    while (!flag && t.elapsed() < ms)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
}

// Runs the event loop for `ms` whatever happens, so any timer that could send has had its chance.
static void runFor(int ms)
{
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
}

static void testLibraryRefresher()
{
    RefreshPolicy p;
    p.waitMs = 150;
    // The answer comes a moment after the one request.
    {
        QObject app;
        int sent = 0;
        bool finished = false, answered = false;
        LibraryRefresher r(&app, "objectNameChanged(QString)",
                           [&] {
                               ++sent;
                               QTimer::singleShot(20, &app, [&] { app.setObjectName("list"); });
                           },
                           [&](bool a) { finished = true; answered = a; }, p);
        CHECK(r.start());
        CHECK(sent == 1);
        runUntil(finished, 3000);
        CHECK(finished && answered && sent == 1 && !r.answeredInCall());
    }
    // No answer at all: one request, then it stops after the wait and says so. Nothing is sent on a
    // timer, however long the loop runs afterwards.
    {
        QObject app;
        int sent = 0, doneCalls = 0;
        bool finished = false, answered = true;
        QElapsedTimer t;
        t.start();
        LibraryRefresher r(&app, "objectNameChanged(QString)", [&] { ++sent; },
                           [&](bool a) { finished = true; answered = a; ++doneCalls; }, p);
        CHECK(r.start());
        runUntil(finished, 3000);
        CHECK(finished && !answered && sent == 1);
        CHECK(t.elapsed() >= p.waitMs);
        runFor(5 * p.waitMs);
        CHECK(sent == 1 && doneCalls == 1);
    }
    // Single player: the answer is emitted inside the request call itself.
    {
        QObject app;
        int sent = 0;
        bool finished = false, answered = false;
        LibraryRefresher r(&app, "objectNameChanged(QString)",
                           [&] {
                               ++sent;
                               app.setObjectName("now");
                           },
                           [&](bool a) { finished = true; answered = a; }, p);
        CHECK(r.start());
        CHECK(finished && answered && sent == 1 && r.answeredInCall());
    }
    // An answer that came before the request doesn't count, and later emissions after the end are ignored.
    {
        QObject app;
        app.setObjectName("old");
        int sent = 0, doneCalls = 0;
        bool answered = true;
        bool finished = false;
        LibraryRefresher r(&app, "objectNameChanged(QString)", [&] { ++sent; },
                           [&](bool a) { ++doneCalls; answered = a; finished = true; }, p);
        CHECK(r.start());
        runUntil(finished, 3000);
        CHECK(!answered && sent == 1);
        app.setObjectName("late");
        QCoreApplication::processEvents();
        CHECK(doneCalls == 1);
    }
    // No such signal: nothing is sent.
    {
        QObject app;
        int sent = 0;
        LibraryRefresher r(&app, "ScLibraryUpdated()", [&] { ++sent; }, [&](bool) {}, p);
        CHECK(!r.start());
        CHECK(sent == 0);
    }
}

// One user action through the gate, as LibraryJob runs it: how many list requests it sent, and what it
// reported. `answer` is what the client does when asked: nothing (a server's first answer is only a
// thought), fill the list a moment later (a server), or fill it inside the call (single player).
enum class FakeAnswer { None, Later, InCall };

struct FakeLibraryClient
{
    QObject app; // stands in for AuApp; objectNameChanged stands in for ScLibraryUpdated
    int entries = 0;
    int requests = 0;
    FakeAnswer answer = FakeAnswer::None;
    void send()
    {
        ++requests;
        if (answer == FakeAnswer::InCall) {
            entries = 3;
            app.setObjectName(QString::number(requests));
        } else if (answer == FakeAnswer::Later) {
            QTimer::singleShot(20, &app, [this] {
                entries = 3;
                app.setObjectName(QString::number(requests));
            });
        }
    }
};

static LibraryListGate::Outcome runAction(LibrarySession& session, FakeLibraryClient& c, bool askedToRefresh,
                                          const RefreshPolicy& p, int* sentByAction)
{
    const int before = c.requests;
    bool finished = false;
    LibraryListGate::Outcome out;
    {
        LibraryListGate gate(session, &c.app, "objectNameChanged(QString)", [&] { return c.entries > 0; },
                             [&] { c.send(); }, [&](const LibraryListGate::Outcome& o) { out = o; finished = true; }, p);
        CHECK(gate.start(askedToRefresh));
        runUntil(finished, 3000);
        CHECK(finished);
        runFor(3 * p.waitMs); // no timer may send after the action is answered
    }
    *sentByAction = c.requests - before;
    CHECK(out.sent == (*sentByAction == 1));
    return out;
}

static void testLibrarySession()
{
    RefreshPolicy p;
    p.waitMs = 100;
    // The plan on its own.
    {
        LibrarySession s;
        CHECK(planLibraryRefresh(s, false, false) == RefreshPlan::Send);      // first action, empty list
        CHECK(planLibraryRefresh(s, true, false) == RefreshPlan::ReadLocal);  // the player already refreshed
        CHECK(planLibraryRefresh(s, true, true) == RefreshPlan::Send);        // --refresh
        s.automatic = AutomaticRefresh::OneMore;                              // the first one brought no list
        CHECK(planLibraryRefresh(s, false, false) == RefreshPlan::Send);
        CHECK(planLibraryRefresh(s, true, false) == RefreshPlan::ReadLocal);  // filled meanwhile: nothing
        s.automatic = AutomaticRefresh::Spent;
        CHECK(planLibraryRefresh(s, false, false) == RefreshPlan::ReadLocal); // never a third automatic one
        CHECK(planLibraryRefresh(s, true, false) == RefreshPlan::ReadLocal);
        CHECK(planLibraryRefresh(s, false, true) == RefreshPlan::Send);
    }
    // A server that only says "a librarian is retrieving" and sends no list: the first action sends one
    // request, the second (list still empty) one more, the third and later none.
    {
        LibrarySession s;
        FakeLibraryClient c;
        int n = -1;
        LibraryListGate::Outcome o = runAction(s, c, false, p, &n);
        CHECK(n == 1 && o.sent && !o.answered && !o.listHasEntries && o.oneMoreAllowed);
        CHECK(s.automatic == AutomaticRefresh::OneMore);
        o = runAction(s, c, false, p, &n);
        CHECK(n == 1 && o.sent && !o.listHasEntries && !o.oneMoreAllowed);
        CHECK(s.automatic == AutomaticRefresh::Spent);
        o = runAction(s, c, false, p, &n);
        CHECK(n == 0 && !o.sent && !o.oneMoreAllowed);
        o = runAction(s, c, false, p, &n);
        CHECK(n == 0 && !o.sent);
        CHECK(s.requestsSent == 2 && s.automaticSent == 2 && c.requests == 2);
        // The player presses Refresh Blueprints in the game and the list fills: the next action reads it,
        // still sending nothing.
        c.entries = 5;
        o = runAction(s, c, false, p, &n);
        CHECK(n == 0 && !o.sent && o.listHasEntries);
        // --refresh: exactly one.
        c.answer = FakeAnswer::Later;
        o = runAction(s, c, true, p, &n);
        CHECK(n == 1 && o.sent && o.answered && !o.answeredInCall);
        o = runAction(s, c, false, p, &n);
        CHECK(n == 0 && !o.sent);
        CHECK(s.requestsSent == 3 && s.automaticSent == 2 && c.requests == 3);
    }
    // The first request brings no list, then the player fills the list (Refresh Blueprints) before the
    // next action: that action sends nothing, and the extra one is gone for good.
    {
        LibrarySession s;
        FakeLibraryClient c;
        int n = -1;
        runAction(s, c, false, p, &n);
        CHECK(n == 1 && s.automatic == AutomaticRefresh::OneMore);
        c.entries = 4;
        LibraryListGate::Outcome o = runAction(s, c, false, p, &n);
        CHECK(n == 0 && !o.sent && o.listHasEntries && !o.oneMoreAllowed);
        c.entries = 0; // even if the list empties again
        o = runAction(s, c, false, p, &n);
        CHECK(n == 0 && !o.sent && c.requests == 1 && s.requestsSent == 1);
    }
    // The second, automatic request gets the list (the server finished loading).
    {
        LibrarySession s;
        FakeLibraryClient c;
        int n = -1;
        runAction(s, c, false, p, &n);
        c.answer = FakeAnswer::Later;
        LibraryListGate::Outcome o = runAction(s, c, false, p, &n);
        CHECK(n == 1 && o.sent && o.answered && o.listHasEntries && !o.oneMoreAllowed);
        o = runAction(s, c, false, p, &n);
        CHECK(n == 0 && c.requests == 2);
    }
    // --refresh after a first request that brought no list: exactly one, and it uses up the extra one
    // (the player has already asked again).
    {
        LibrarySession s;
        FakeLibraryClient c;
        int n = -1;
        runAction(s, c, false, p, &n);
        LibraryListGate::Outcome o = runAction(s, c, true, p, &n);
        CHECK(n == 1 && o.sent && !o.oneMoreAllowed && s.automatic == AutomaticRefresh::Spent);
        runAction(s, c, false, p, &n);
        CHECK(n == 0 && c.requests == 2 && s.automaticSent == 1);
    }
    // A server that answers: one request on the first action, none on the next.
    {
        LibrarySession s;
        FakeLibraryClient c;
        c.answer = FakeAnswer::Later;
        int n = -1;
        LibraryListGate::Outcome o = runAction(s, c, false, p, &n);
        CHECK(n == 1 && o.sent && o.answered && o.listHasEntries && !o.oneMoreAllowed);
        o = runAction(s, c, false, p, &n);
        CHECK(n == 0 && !o.sent && o.listHasEntries);
        c.entries = 0;
        o = runAction(s, c, false, p, &n);
        CHECK(n == 0 && c.requests == 1);
    }
    // The player pressed Refresh Blueprints before the first action: nothing is sent, then or later.
    {
        LibrarySession s;
        FakeLibraryClient c;
        c.entries = 2;
        int n = -1;
        runAction(s, c, false, p, &n);
        CHECK(n == 0);
        c.entries = 0; // even if the list empties again
        runAction(s, c, false, p, &n);
        CHECK(n == 0 && c.requests == 0 && s.requestsSent == 0);
    }
    // Single player: the list is filled inside the call.
    {
        LibrarySession s;
        FakeLibraryClient c;
        c.answer = FakeAnswer::InCall;
        int n = -1;
        LibraryListGate::Outcome o = runAction(s, c, false, p, &n);
        CHECK(n == 1 && o.answered && o.answeredInCall && o.listHasEntries && !o.oneMoreAllowed);
    }
    // --refresh on the very first action: exactly one, and nothing automatic after it.
    {
        LibrarySession s;
        FakeLibraryClient c;
        int n = -1;
        runAction(s, c, true, p, &n);
        CHECK(n == 1);
        runAction(s, c, false, p, &n);
        CHECK(n == 0 && c.requests == 1);
    }
    // Nothing on a timer: with the extra request allowed and no action, nothing is sent however long
    // the client runs.
    {
        LibrarySession s;
        FakeLibraryClient c;
        int n = -1;
        runAction(s, c, false, p, &n);
        CHECK(s.automatic == AutomaticRefresh::OneMore);
        runFor(10 * p.waitMs);
        CHECK(c.requests == 1 && s.requestsSent == 1);
    }
    // No such signal: nothing sent, and the session is untouched.
    {
        LibrarySession s;
        FakeLibraryClient c;
        LibraryListGate gate(s, &c.app, "ScLibraryUpdated()", [&] { return false; }, [&] { c.send(); },
                             [&](const LibraryListGate::Outcome&) {}, p);
        CHECK(!gate.start(false));
        CHECK(c.requests == 0 && s.automatic == AutomaticRefresh::Unused && s.requestsSent == 0);
    }
}

// The messages for a list that didn't come: plain, and they say exactly what the hook will do next.
static void testLoadingWording()
{
    for (const QString& m : {libraryText::listNotArrived(8, true, false), libraryText::listNotArrived(8, false, false),
                             libraryText::listNotArrived(8, true, true), libraryText::listNotArrived(8, false, true),
                             libraryText::listEmptyNothingSent()}) {
        CHECK(m.contains("Refresh Blueprints in the game"));
        CHECK(m.contains("--refresh"));
        CHECK(m.contains("nothing more was sent") || m.contains("sent nothing"));
        CHECK(m.contains("says nothing about what is in your library"));
        CHECK(!m.contains("in a minute"));
        CHECK(!m.contains("only once a session"));
        CHECK(m.contains("8 s") || m == libraryText::listEmptyNothingSent());
    }
    // In a studio, entering it already started the server's load (dtchatchannel.cpp:8280-8302): no list in time
    // there is a slow load, so the plain advice.
    CHECK(libraryText::listNotArrived(8, true, false).contains("may still be loading"));
    CHECK(!libraryText::listNotArrived(8, true, false).contains("next request"));
    // Outside a studio, the session's first request: the server only started loading (7965-7976). The
    // message says so and says the same command fetches it.
    const QString first = libraryText::listNotArrived(8, false, true);
    CHECK(first.contains("the server has started loading your library; run the same command again to fetch it"));
    CHECK(first.contains("A librarian is retrieving my spacecraft designs"));
    CHECK(first.contains("the same request the game's Refresh Blueprints button sends"));
    CHECK(first.contains("from the next request on"));
    CHECK(first.contains("asks once more by itself"));
    // In a studio with the extra request still allowed: run again, and the hook asks once more.
    const QString studioFirst = libraryText::listNotArrived(8, true, true);
    CHECK(studioFirst.contains("may still be loading") && studioFirst.contains("asks once more by itself"));
    // Outside a studio, after the second automatic request: no more by itself, --refresh or the button.
    const QString out = libraryText::listNotArrived(8, false, false);
    CHECK(out.contains("A librarian is retrieving my spacecraft designs"));
    CHECK(out.contains("Entering a Design Studio starts that load without the thought"));
    CHECK(out.contains("library --refresh"));
    CHECK(out.contains("sends nothing more by itself"));
    CHECK(!out.contains("run the same command again to fetch it"));
    CHECK(libraryText::listEmptyNothingSent().contains("twice"));
}

// A request file written before the plugin loaded (left waiting while the client was closed) is never
// run: it is renamed to <id>.expired and reported, so it can't pop up at the next login.
static void testStaleRequestsExpire()
{
    QTemporaryDir dir;
    CHECK(dir.isValid());
    const QDateTime loadedAt = QDateTime::currentDateTimeUtc();
    auto make = [&](const QString& name, const QDateTime& when) {
        QFile f(dir.filePath(name));
        CHECK(f.open(QIODevice::WriteOnly));
        f.write("{\"op\":\"library\"}");
        CHECK(f.setFileTime(when, QFileDevice::FileModificationTime));
        f.close();
    };
    make("old-1.json", loadedAt.addSecs(-3600));
    make("old-2.json", loadedAt.addDays(-2));
    make("new-1.json", loadedAt.addSecs(2));
    make("bad name.json", loadedAt.addSecs(-60));
    make("old-3.json.tmp", loadedAt.addSecs(-60)); // still being written by the app: not a request yet
    CHECK(requestIsStale(loadedAt.addMSecs(-1), loadedAt));
    CHECK(!requestIsStale(loadedAt, loadedAt));
    CHECK(!requestIsStale(loadedAt.addSecs(1), loadedAt));

    QStringList ids = expireStaleRequests(dir.path(), loadedAt);
    ids.sort();
    CHECK(ids == QStringList({QStringLiteral("old-1"), QStringLiteral("old-2")}));
    CHECK(!QFile::exists(dir.filePath("old-1.json")) && QFile::exists(dir.filePath("old-1.expired")));
    CHECK(!QFile::exists(dir.filePath("old-2.json")) && QFile::exists(dir.filePath("old-2.expired")));
    CHECK(QFile::exists(dir.filePath("new-1.json")));
    CHECK(QFile::exists(dir.filePath("old-3.json.tmp")));
    // A bad name is never run either; it is set aside without an id to report.
    CHECK(!QFile::exists(dir.filePath("bad name.json")) && QFile::exists(dir.filePath("bad name.expired")));
    // Nothing left to expire on the next poll.
    CHECK(expireStaleRequests(dir.path(), loadedAt).isEmpty());
    CHECK(QFile::exists(dir.filePath("new-1.json")));
    // A missing folder is nothing to do.
    CHECK(expireStaleRequests(dir.filePath("nope"), loadedAt).isEmpty());

    const QJsonObject r = expiredResult(QStringLiteral("old-1"));
    CHECK(r["id"].toString() == "old-1" && !r["ok"].toBool() && r["expired"].toBool());
    CHECK(r["error"].toString().contains("before the client started") && r["error"].toString().contains("Nothing was done"));
}

// A stand-in for the binding's list-entry calls. The entry's report pointer points at one of these.
struct FakeReport
{
    QString name, architect, report;
};

struct FakeListGame
{
    QMutex* mutex = nullptr;
    mutable bool lockedDuringRead = true;
    void sawLock() const
    {
        // The list's own mutex must be held while the game's entry calls run.
        if (mutex->tryLock()) {
            lockedDuringRead = false;
            mutex->unlock();
        }
    }
    QString entryName(const ScListEntryMirror& e) const
    {
        sawLock();
        return static_cast<const FakeReport*>(e.report)->name;
    }
    QString entryStateName(const ScListEntryMirror& e) const
    {
        return e.state == 1 ? QStringLiteral("Final") : e.state == 3 ? QStringLiteral("Final Assembly") : QStringLiteral("Edit");
    }
    QString entryArchitectName(const ScListEntryMirror& e) const { return static_cast<const FakeReport*>(e.report)->architect; }
    QString entryReportText(const ScListEntryMirror& e) const { return static_cast<const FakeReport*>(e.report)->report; }
};

static void testLibraryListRead()
{
    // The mirror's layout: report pointer, state byte, thumbnail at +0x10 (auclientglobal.h:95-97).
    {
        ScListEntryMirror m{nullptr, 0, QImage()};
        const char* base = reinterpret_cast<const char*>(&m);
        CHECK(reinterpret_cast<const char*>(&m.state) - base == 8);
        CHECK(reinterpret_cast<const char*>(&m.thumb) - base == 0x10);
    }

    FakeReport a{"Marram Light", "Ada Quill", "<b>Final</b>"};
    FakeReport b{"Hook Test Box", "Ada Quill", "box"};
    FakeReport c{"Draft", "Ada Quill", "draft"};
    QImage pic(64, 32, QImage::Format_RGB32);
    pic.fill(Qt::red);
    ScDesignList list;
    list.insert(9001, ScListEntryMirror{&a, 1, pic});
    list.insert(12, ScListEntryMirror{&b, 3, QImage()});
    list.insert(500, ScListEntryMirror{&c, 0, QImage()});

    QMutex mutex;
    FakeListGame g;
    g.mutex = &mutex;
    const QList<librarylist::Item> items = librarylist::readAll(g, &mutex, list);
    CHECK(g.lockedDuringRead);
    CHECK(mutex.tryLock()); // released afterwards
    mutex.unlock();
    CHECK(items.size() == 3);
    if (items.size() == 3) {
        CHECK(items[0].id == 12 && items[1].id == 500 && items[2].id == 9001); // by design id
        CHECK(items[2].name == "Marram Light" && items[2].architect == "Ada Quill" && items[2].state == 1);
        CHECK(items[2].stateName == "Final" && items[2].report == "<b>Final</b>");
        CHECK(items[2].thumbnail.size() == QSize(64, 32));
        // Changing the copy doesn't touch the game's image.
        QImage copy = items[2].thumbnail;
        copy.fill(Qt::blue);
        CHECK(list.value(9001).thumb.pixelColor(0, 0) == QColor(Qt::red));
        CHECK(items[0].thumbnail.isNull());

        const QJsonObject j = librarylist::toJson(items[2], "r1-9001.png");
        CHECK(j["id"].toDouble() == 9001 && j["name"].toString() == "Marram Light");
        CHECK(j["canGoOnMedia"].toBool() && j["thumbnail"].toString() == "r1-9001.png");
        CHECK(librarylist::toJson(items[1], QString())["canGoOnMedia"].toBool() == false);
        CHECK(!librarylist::toJson(items[1], QString()).contains("thumbnail"));
        CHECK(librarylist::toJson(items[0], QString())["canGoOnMedia"].toBool()); // a final assembly
    }
    // An empty list reads as empty (the refresh decides whether it was an answer at all).
    ScDesignList none;
    CHECK(librarylist::readAll(g, &mutex, none).isEmpty());
    // The states DesignerGearSaveSc accepts.
    CHECK(librarylist::canGoOnMedia(1) && librarylist::canGoOnMedia(3));
    CHECK(!librarylist::canGoOnMedia(0) && !librarylist::canGoOnMedia(2));
}

static MediaSaveQuestion mediaQuestion()
{
    MediaSaveQuestion q;
    q.designId = 9001;
    q.designName = "Marram Light";
    q.stateName = "Final";
    q.mediaName = "Blank Disk";
    q.characterName = "Ada Quill";
    QImage pic(256, 144, QImage::Format_RGB32);
    pic.fill(Qt::darkGray);
    q.thumbnail = pic;
    return q;
}

static void testMediaSaveDialog()
{
    MediaSaveDialog dlg(nullptr, mediaQuestion());
    auto* write = dlg.findChild<QPushButton*>("writeButton");
    auto* cancel = dlg.findChild<QPushButton*>("cancelButton");
    CHECK(write && cancel);
    if (!write || !cancel)
        return;
    CHECK(write->text() == "Write to media");
    CHECK(cancel->isDefault() && !write->isDefault() && !write->autoDefault());
    CHECK(write->focusPolicy() == Qt::NoFocus);
    CHECK(!(dlg.windowFlags() & Qt::WindowContextHelpButtonHint));
    CHECK(dlg.findChildren<QTimer*>().isEmpty());
    CHECK(dlg.findChild<QLabel*>("heading")->text() == "Write blueprint 9001 Marram Light to Blank Disk?");
    CHECK(dlg.findChild<QLabel*>("characterName")->text() == "Character: Ada Quill");
    CHECK(dlg.findChild<QLabel*>("access")->text() == "All empires can use it.");
    dlg.show();
    QCoreApplication::processEvents();
    CHECK(cancel->geometry().left() - write->geometry().right() >= 300);
    dlg.hide();

    // The stock window's three rights and four access levels, in words.
    MediaSaveQuestion q = mediaQuestion();
    CHECK(mediaRightsLine(q).startsWith("Can be copied"));
    q.canCopy = false;
    CHECK(mediaRightsLine(q).startsWith("Can be viewed"));
    q.canView = false;
    CHECK(mediaRightsLine(q).startsWith("Can be manufactured only"));
    CHECK(mediaAccessLine(1) == "Enemy empires can't use it.");
    CHECK(mediaAccessLine(0) == "Only friendly empires and your own can use it.");
    CHECK(mediaAccessLine(3) == "Only your empire can use it.");

    // Enter, Return and Esc cancel.
    for (int key : {int(Qt::Key_Return), int(Qt::Key_Enter), int(Qt::Key_Escape)}) {
        QWidget parent;
        int answer = -1;
        QTimer::singleShot(0, [&] {
            if (auto* d = dynamic_cast<MediaSaveDialog*>(QApplication::activeModalWidget()))
                sendKey(d, key);
        });
        answer = int(confirmMediaSave(&parent, mediaQuestion()));
        CHECK(answer == int(SaveAnswer::Cancel));
        CHECK(parent.findChildren<QDialog*>().isEmpty());
    }
    // A click on "Write to media" is the only way to Save.
    {
        QWidget parent;
        QTimer::singleShot(0, [&] {
            if (auto* d = dynamic_cast<MediaSaveDialog*>(QApplication::activeModalWidget()))
                d->findChild<QPushButton*>("writeButton")->click();
        });
        CHECK(confirmMediaSave(&parent, mediaQuestion()) == SaveAnswer::Save);
        CHECK(parent.findChildren<QDialog*>().isEmpty());
    }
    // The game deletes the window's parent while it is up.
    {
        auto* parent = new QWidget;
        QTimer::singleShot(0, [&] { delete parent; });
        CHECK(confirmMediaSave(parent, mediaQuestion()) == SaveAnswer::WindowClosed);
    }
}

static void testDialogWatch()
{
    // Accepted: the choice is read while the dialog is alive.
    {
        QString readFrom;
        DialogWatch watch("QDialog", [&](QObject* d) { readFrom = d->objectName(); });
        QDialog dlg;
        dlg.setObjectName("library window");
        QTimer::singleShot(0, &dlg, [&] { dlg.accept(); });
        dlg.exec();
        CHECK(watch.seen() && watch.accepted() && readFrom == "library window");
    }
    // Rejected: seen, not accepted, nothing read.
    {
        bool read = false;
        DialogWatch watch("QDialog", [&](QObject*) { read = true; });
        QDialog dlg;
        QTimer::singleShot(0, &dlg, [&] { dlg.reject(); });
        dlg.exec();
        CHECK(watch.seen() && !watch.accepted() && !read);
    }
    // Another class of window: ignored.
    {
        bool read = false;
        DialogWatch watch("AuDesignLibOpenDlg", [&](QObject*) { read = true; });
        QDialog dlg;
        QTimer::singleShot(0, &dlg, [&] { dlg.accept(); });
        dlg.exec();
        CHECK(!watch.seen() && !read);
    }
    // Once the watch is gone, nothing is watched.
    {
        bool read = false;
        {
            DialogWatch watch("QDialog", [&](QObject*) { read = true; });
        }
        QDialog dlg;
        QTimer::singleShot(0, &dlg, [&] { dlg.accept(); });
        dlg.exec();
        CHECK(!read);
    }
}

static void testLibraryRequests()
{
    HookRequest r;
    QString err;
    CHECK(parseRequest("l1", json(R"({"op":"library"})"), &r, &err));
    CHECK(r.op == HookRequest::Library);
    CHECK(parseRequest("m1", json(R"({"op":"media-save"})"), &r, &err));
    CHECK(r.op == HookRequest::MediaSave);
    CHECK(parseRequest("e1", json(R"({"op":"library-export","file":"C:/ships/out.SoH","timeoutMs":5000})"), &r, &err));
    CHECK(r.op == HookRequest::LibraryExport && r.file == "C:/ships/out.SoH" && r.timeoutMs == 5000);
    err.clear();
    CHECK(!parseRequest("e2", json(R"({"op":"library-export"})"), &r, &err) && !err.isEmpty());
    err.clear();
    CHECK(!parseRequest("e3", json(R"({"op":"library-export","file":"out.SoH"})"), &r, &err) && !err.isEmpty());
    err.clear();
    CHECK(!parseRequest("e4", json(R"({"op":"library-export","file":"C:/ships/out.txt"})"), &r, &err));
    err.clear();
    CHECK(!parseRequest("e5", json(R"({"op":"library-export","file":"C:/a.SoH","timeoutMs":10})"), &r, &err));
    err.clear();
    CHECK(!parseRequest("x", json(R"({"op":"library-delete"})"), &r, &err)); // not in scope
    CHECK(err.contains("library-export"));
}

// --- Round 3 fixes ---

// I1: what a library answer may claim.
static void testLibraryVerdict()
{
    // The client's own list (single player, filled inside the request call): complete, even when empty.
    {
        const ListVerdict v = judgeLibraryList(true, true, 0);
        CHECK(v.ok && !v.mayBeIncomplete && v.error.isEmpty());
        CHECK(judgeLibraryList(true, true, 4).ok && !judgeLibraryList(true, true, 4).mayBeIncomplete);
    }
    // A server's list: never claimed complete.
    {
        const ListVerdict v = judgeLibraryList(false, true, 40);
        CHECK(v.ok && v.mayBeIncomplete);
    }
    // An empty server list is never "ok, no designs".
    {
        const ListVerdict v = judgeLibraryList(false, true, 0);
        CHECK(!v.ok && v.mayBeIncomplete);
        CHECK(v.error.contains("still be loading") && v.error.contains("doesn't mean"));
        CHECK(v.error.contains("press Refresh Blueprints in the game") && v.error.contains("--refresh"));
    }
    // A list that kept changing while it was read is not an answer.
    {
        const ListVerdict v = judgeLibraryList(false, false, 12);
        CHECK(!v.ok && v.mayBeIncomplete && v.error.contains("changed"));
    }
}

// M1: a read is kept only when two reads a moment apart agree and no new answer came between them.
static void testListSettler()
{
    SettlePolicy sp;
    sp.gapMs = 40;
    sp.maxReads = 5;
    // Steady list: two reads.
    {
        QObject app;
        int reads = 0, n = 0;
        bool finished = false, settled = false;
        ListSettler s(&app, "objectNameChanged(QString)", [&] { ++reads; return QByteArray("same"); },
                      [&](bool ok, int r) { finished = true; settled = ok; n = r; }, sp);
        CHECK(s.start());
        CHECK(reads == 0); // waits first: an answer may still be filling the list
        runUntil(finished, 2000);
        CHECK(finished && settled && n == 2 && reads == 2);
    }
    // A later answer refilling the list: the first read differs, then it settles.
    {
        QObject app;
        int reads = 0;
        bool finished = false, settled = false;
        ListSettler s(&app, "objectNameChanged(QString)",
                      [&] { ++reads; return reads == 1 ? QByteArray("partial") : QByteArray("full"); },
                      [&](bool ok, int) { finished = true; settled = ok; }, sp);
        CHECK(s.start());
        runUntil(finished, 2000);
        CHECK(finished && settled && reads == 3);
    }
    // Same contents, but another answer arrived between the reads: read again.
    {
        QObject app;
        int reads = 0;
        bool finished = false, settled = false;
        ListSettler s(&app, "objectNameChanged(QString)",
                      [&] {
                          ++reads;
                          if (reads == 1)
                              app.setObjectName("another answer");
                          return QByteArray("same");
                      },
                      [&](bool ok, int) { finished = true; settled = ok; }, sp);
        CHECK(s.start());
        runUntil(finished, 2000);
        CHECK(finished && settled && reads == 3);
    }
    // Never steady: gives up after maxReads and says so.
    {
        QObject app;
        int reads = 0, n = 0;
        bool finished = false, settled = true;
        ListSettler s(&app, "objectNameChanged(QString)", [&] { ++reads; return QByteArray::number(reads); },
                      [&](bool ok, int r) { finished = true; settled = ok; n = r; }, sp);
        CHECK(s.start());
        runUntil(finished, 3000);
        CHECK(finished && !settled && n == sp.maxReads && reads == sp.maxReads);
    }
    // No such signal: nothing read.
    {
        QObject app;
        int reads = 0;
        ListSettler s(&app, "ScLibraryUpdated()", [&] { ++reads; return QByteArray(); }, [&](bool, int) {}, sp);
        CHECK(!s.start());
        CHECK(reads == 0);
    }
    // The list's fingerprint changes with any field the result reports.
    {
        librarylist::Item a;
        a.id = 7;
        a.name = "A";
        a.state = 1;
        const QList<librarylist::Item> one{a};
        const QByteArray f = librarylist::fingerprint(one);
        CHECK(f == librarylist::fingerprint(one));
        librarylist::Item b = a;
        b.state = 0;
        CHECK(librarylist::fingerprint({b}) != f);
        b = a;
        b.name = "B";
        CHECK(librarylist::fingerprint({b}) != f);
        b = a;
        b.report = "r";
        CHECK(librarylist::fingerprint({b}) != f);
        b = a;
        b.thumbnail = QImage(4, 4, QImage::Format_RGB32);
        b.thumbnail.fill(Qt::red);
        CHECK(librarylist::fingerprint({b}) != f);
        CHECK(librarylist::fingerprint({a, a}) != f);
        CHECK(librarylist::fingerprint({}) != f);
    }
}

// M2 and M9: the export's target is checked before anything is sent, and the write never replaces a file.
static void testExportTarget()
{
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    const QString dir = tmp.path();
    const QString target = dir + "/new.SoH";
    CHECK(newFileProblem(target).isEmpty());
    CHECK(QDir(dir).entryList(QDir::Files | QDir::Hidden | QDir::System).isEmpty()); // the probe is gone
    // A missing folder.
    CHECK(newFileProblem(dir + "/no such folder/new.SoH").contains("doesn't exist"));
    // A "folder" that is a file.
    {
        QFile f(dir + "/plain");
        CHECK(f.open(QIODevice::WriteOnly));
        f.close();
        CHECK(!newFileProblem(dir + "/plain/new.SoH").isEmpty());
    }
    // An existing file.
    {
        QFile f(dir + "/old.SoH");
        CHECK(f.open(QIODevice::WriteOnly));
        f.write("old");
        f.close();
        CHECK(newFileProblem(dir + "/old.SoH").contains("already exists"));
    }

    // Written through a temporary file in the same folder, then moved into place.
    {
        QString err, usedTemp;
        CHECK(writeNewFile(target,
                           [&](const QString& t) {
                               usedTemp = t;
                               QFile f(t);
                               if (!f.open(QIODevice::WriteOnly))
                                   return false;
                               f.write("design");
                               return true;
                           },
                           &err));
        CHECK(err.isEmpty());
        CHECK(QFileInfo(usedTemp).absolutePath() == QFileInfo(target).absolutePath() && usedTemp != target);
        CHECK(!QFile::exists(usedTemp));
        QFile f(target);
        CHECK(f.open(QIODevice::ReadOnly) && f.readAll() == "design");
    }
    // A file that appears at the target while the game writes is never replaced.
    {
        const QString t2 = dir + "/race.SoH";
        QString err, usedTemp;
        CHECK(!writeNewFile(t2,
                            [&](const QString& t) {
                                usedTemp = t;
                                QFile other(t2);
                                other.open(QIODevice::WriteOnly);
                                other.write("another file");
                                other.close();
                                QFile f(t);
                                f.open(QIODevice::WriteOnly);
                                f.write("design");
                                return true;
                            },
                            &err));
        CHECK(err.contains("already exists"));
        QFile f(t2);
        CHECK(f.open(QIODevice::ReadOnly) && f.readAll() == "another file");
        CHECK(!QFile::exists(usedTemp));
    }
    // The writer fails: nothing is left behind.
    {
        const QString t3 = dir + "/fail.SoH";
        QString err, usedTemp;
        CHECK(!writeNewFile(t3, [&](const QString& t) { usedTemp = t; return false; }, &err));
        CHECK(!err.isEmpty() && !QFile::exists(t3) && !QFile::exists(usedTemp));
    }
    // The writer throws (a game call failing): the temporary file goes, and the error passes on.
    {
        const QString t4 = dir + "/throw.SoH";
        QString err, usedTemp;
        bool threw = false;
        try {
            writeNewFile(t4, [&](const QString& t) -> bool { usedTemp = t; throw std::runtime_error("game"); }, &err);
        } catch (const std::runtime_error&) {
            threw = true;
        }
        CHECK(threw && !usedTemp.isEmpty() && !QFile::exists(usedTemp) && !QFile::exists(t4));
    }
    // A target that already exists is refused before the writer runs.
    {
        bool ran = false;
        QString err;
        CHECK(!writeNewFile(dir + "/old.SoH", [&](const QString&) { ran = true; return true; }, &err));
        CHECK(!ran && err.contains("already exists"));
    }
}

// M3: finding what a stock function does when a call returns true.
static void testBranchWhenTrue()
{
    // At rva 0x1000: nop; nop; mov rcx,r12; call 0x2000; test al,al; jne -0x23 (short); mov rax,[r12].
    QByteArray code = QByteArray::fromHex("90 90 4c 89 e1 e8 00 00 00 00 84 c0 75 dd 49 8b 04 24");
    const quint32 base = 0x1000;
    const qint32 rel = qint32(0x2000 - (base + 10)); // the call ends at offset 10
    std::memcpy(code.data() + 6, &rel, 4);
    quint32 target = 0;
    CHECK(branchWhenCallReturnsTrue(code, base, 0x2000, &target));
    CHECK(target == base + 14 - 0x23);
    // The wrong callee: not found.
    CHECK(!branchWhenCallReturnsTrue(code, base, 0x2004, &target));
    // "je" (stop when false) is not "stop when true".
    QByteArray je = code;
    je[12] = char(0x74);
    CHECK(!branchWhenCallReturnsTrue(je, base, 0x2000, &target));
    // The near form, jne rel32.
    QByteArray nearForm = QByteArray::fromHex("e8 00 00 00 00 84 c0 0f 85 10 00 00 00 c3");
    const qint32 rel2 = qint32(0x2000 - (base + 5));
    std::memcpy(nearForm.data() + 1, &rel2, 4);
    CHECK(branchWhenCallReturnsTrue(nearForm, base, 0x2000, &target));
    CHECK(target == base + 13 + 0x10);
    // Two such places: ambiguous, refused.
    QByteArray twice = nearForm + nearForm;
    const qint32 rel3 = qint32(0x2000 - (base + nearForm.size() + 5));
    std::memcpy(twice.data() + nearForm.size() + 1, &rel3, 4);
    CHECK(!branchWhenCallReturnsTrue(twice, base, 0x2000, &target));
    // Cut short: nothing read past the end.
    CHECK(!branchWhenCallReturnsTrue(code.left(13), base, 0x2000, &target));
}

// The window says what the chosen slot will do: blank disk and paper are used up, storage media keeps a copy.
static void testMediaKinds()
{
    CHECK(mediaKindFor(112) == MediaKind::BlankDisk); // CID_BlankDisk, global/world/dbcommodity.h:370
    CHECK(mediaKindFor(282) == MediaKind::Paper);     // CID_Paper, dbcommodity.h:479
    CHECK(mediaKindFor(-1) == MediaKind::Unknown);
    // Anything else the stock window offers is storage media (a computer, crystal, thumb drive, bracelet,
    // necklace or ring): the hook doesn't limit the slot to disks and paper.
    for (int cid : {1, 200, 300, 999})
        CHECK(mediaKindFor(cid) == MediaKind::StorageMedia);

    const QString disk = mediaEffectLine(MediaKind::BlankDisk);
    CHECK(disk.contains("uses up") && disk.contains("blank disk") && !disk.contains("paper"));
    const QString paper = mediaEffectLine(MediaKind::Paper);
    CHECK(paper.contains("uses up") && paper.contains("paper") && !paper.contains("disk"));
    const QString store = mediaEffectLine(MediaKind::StorageMedia);
    CHECK(store.contains("uses nothing up") && !store.contains("uses up"));
    CHECK(store.contains("no free space") && store.contains("already holds this blueprint") &&
          store.contains("same name and architect"));
    const QString unknown = mediaEffectLine(MediaKind::Unknown);
    CHECK(unknown.contains("uses up") && unknown.contains("uses nothing up"));

    // In the window.
    MediaSaveQuestion q = mediaQuestion();
    q.mediaKind = MediaKind::StorageMedia;
    q.mediaName = "Storage Bracelet";
    {
        MediaSaveDialog dlg(nullptr, q);
        CHECK(dlg.findChild<QLabel*>("note")->text() == mediaEffectLine(MediaKind::StorageMedia));
        CHECK(dlg.findChild<QLabel*>("heading")->text() == "Write blueprint 9001 Marram Light to Storage Bracelet?");
        CHECK(!dlg.findChild<QLabel*>("outsideStudio"));
    }
    q.mediaKind = MediaKind::BlankDisk;
    {
        MediaSaveDialog dlg(nullptr, q);
        CHECK(dlg.findChild<QLabel*>("note")->text() == mediaEffectLine(MediaKind::BlankDisk));
    }
    // Sent from outside a studio (the opt-in): the window says so.
    q.outsideStudio = true;
    {
        MediaSaveDialog dlg(nullptr, q);
        auto* outside = dlg.findChild<QLabel*>("outsideStudio");
        CHECK(outside && outside->text().contains("not in a Design Studio") && outside->text().contains("try"));
        auto* cancel = dlg.findChild<QPushButton*>("cancelButton");
        CHECK(cancel && cancel->isDefault()); // still Cancel first
    }
}

// The server's in-game answer to a media save, found in a chat packet.
static QByteArray chatBlob(const QString& text)
{
    QByteArray b;
    QDataStream out(&b, QIODevice::WriteOnly);
    out.setVersion(QDataStream::Qt_4_1);
    out << quint8(7) << quint32(12345) << QString("Ada Quill") << text << quint32(0);
    return b;
}

static void testMediaSaveReply()
{
    struct Case
    {
        QString text, outcome;
    };
    const Case cases[] = {
        {"Marram Light burned to disk successfully.", "saved"},
        {"Marram Light printed on paper successfully.", "saved"},
        {"Marram Light blueprint stored to Storage Bracelet.", "saved"},
        {"The Blank Disk was defective; it failed during the save. The operation was not completed. I should try "
         "again with another blank disk or paper.",
         "mediaDefective"},
        {"The storage media has no free space.", "noFreeSpace"},
        {"The storage media already contains the blueprint.", "alreadyStored"},
        {"The storage media already contains a blueprint with the same name and architect.", "sameNameAndArchitect"},
        {"The storage media reported an error.", "mediaError"},
        {"I need a blank disk or paper or other storage media to store a copy of the blueprint.", "noMedia"},
    };
    for (const Case& c : cases) {
        MediaReply r;
        CHECK(findMediaSaveReply(chatBlob(c.text), &r));
        CHECK(r.outcome == c.outcome);
        CHECK(r.text == c.text);
    }
    // Other chat is ignored, and nothing of it is kept.
    MediaReply r;
    CHECK(!findMediaSaveReply(chatBlob("Hello there, want to trade?"), &r));
    CHECK(r.text.isEmpty());
    CHECK(!findMediaSaveReply(QByteArray(), &r));
    CHECK(!findMediaSaveReply(QByteArray("\x00\x00", 2), &r));

    // The watch keeps the first media-save reply and ignores other chat.
    MediaReplyWatch w;
    QObject plain;
    CHECK(!w.watch(&plain, "ChatReceived(QByteArray)"));
    CHECK(!w.watch(nullptr, "ChatReceived(QByteArray)"));
    w.received(chatBlob("Hello there"));
    CHECK(!w.replied());
    w.received(chatBlob("The storage media has no free space."));
    w.received(chatBlob("Marram Light burned to disk successfully."));
    CHECK(w.replied() && w.reply().outcome == "noFreeSpace");
}

static void testOutsideStudioRequest()
{
    HookRequest r;
    QString err;
    CHECK(parseRequest("m2", json(R"({"op":"media-save"})"), &r, &err));
    CHECK(!r.outsideStudio); // the studio check is the default
    CHECK(parseRequest("m3", json(R"({"op":"media-save","outsideStudio":true})"), &r, &err));
    CHECK(r.op == HookRequest::MediaSave && r.outsideStudio);
    CHECK(parseRequest("m4", json(R"({"op":"media-save","outsideStudio":false})"), &r, &err) && !r.outsideStudio);
    err.clear();
    CHECK(!parseRequest("m5", json(R"({"op":"media-save","outsideStudio":"yes"})"), &r, &err) && !err.isEmpty());
    err.clear();
    CHECK(!parseRequest("l2", json(R"({"op":"library","outsideStudio":true})"), &r, &err) && err.contains("media-save"));
    err.clear();
    CHECK(!parseRequest("e6", json(R"({"op":"library-export","file":"C:/ships/a.SoH","outsideStudio":true})"), &r, &err));
}

// "refresh": the one way to have the hook send Refresh Blueprints again in a session.
static void testRefreshRequest()
{
    HookRequest r;
    QString err;
    CHECK(parseRequest("r1", json(R"({"op":"library"})"), &r, &err) && !r.refresh); // off by default
    CHECK(parseRequest("r2", json(R"({"op":"library","refresh":true})"), &r, &err) && r.refresh);
    CHECK(parseRequest("r3", json(R"({"op":"media-save","refresh":true})"), &r, &err) && r.refresh);
    CHECK(parseRequest("r4", json(R"({"op":"library-export","file":"C:/ships/a.SoH","refresh":true})"), &r, &err) && r.refresh);
    CHECK(parseRequest("r5", json(R"({"op":"library","refresh":false})"), &r, &err) && !r.refresh);
    err.clear();
    CHECK(!parseRequest("r6", json(R"({"op":"library","refresh":1})"), &r, &err) && !err.isEmpty());
    err.clear();
    CHECK(!parseRequest("r7", json(R"({"op":"finalize","mode":"designer","file":"C:/a.SoH","refresh":true})"), &r, &err)
          && err.contains("refresh"));
    err.clear();
    CHECK(!parseRequest("r8", json(R"({"op":"status","refresh":true})"), &r, &err) && err.contains("refresh"));
}

// A ship's designer terminal enters the same kind of studio as a Design Studio building, and the refusals say so.
static void testStudioWording()
{
    for (const QString& m : {libraryText::studioOnlyMedia(), libraryText::studioOnlyOpen()}) {
        CHECK(m.contains("a Design Studio or a ship's designer terminal"));
        CHECK(m.contains("Nothing was sent."));
    }
    CHECK(libraryText::studioOnlyMedia().contains("--outside-studio"));
    CHECK(libraryText::leftStudio().contains("a ship's designer terminal"));
}

// --- round 4: crash guards, keep-online, autosave names, Trash All, review minors ---------------------

static void testOptions()
{
    QString note;
    HookOptions d = parseOptions("{}", &note);
    CHECK(d.floraGuard && d.keepDesignerOnline && d.trashAll && !d.autosaveOnFocusLoss && note.isEmpty());
    HookOptions o = parseOptions(R"({"floraGuard": false, "autosaveOnFocusLoss": true})", &note);
    CHECK(!o.floraGuard && o.keepDesignerOnline && o.trashAll && o.autosaveOnFocusLoss);
    o = parseOptions(R"({"trashAll": "no"})", &note);
    CHECK(o.trashAll && note.contains("trashAll"));
    o = parseOptions("not json", &note);
    CHECK(o.floraGuard && !o.autosaveOnFocusLoss && note.contains("defaults"));
    // A missing file is the defaults, silently.
    QTemporaryDir dir;
    note.clear();
    o = loadOptions(QDir(dir.path()).filePath("options.json"), &note);
    CHECK(o.floraGuard && note.isEmpty());
    const QJsonObject j = HookOptions().toJson();
    CHECK(j.value("autosaveOnFocusLoss") == false && j.value("floraGuard") == true);
    CHECK(d.hullVolumeFix && j.value("hullVolumeFix") == true);
    o = parseOptions(R"({"hullVolumeFix": false})", &note);
    CHECK(!o.hullVolumeFix && o.floraGuard && note.isEmpty());
}

static void testMaskedPatterns()
{
    const QByteArray hay = QByteArray::fromHex("0011223344aa2233");
    CHECK(findMasked(hay, QByteArray::fromHex("2233"), "xx") == QVector<int>({2, 6}));
    CHECK(findMasked(hay, QByteArray::fromHex("11003344"), "x?xx") == QVector<int>({1}));
    CHECK(findMasked(hay, QByteArray::fromHex("2233"), "x").isEmpty()); // mask length must match
    // e8 rel32 calls: two to 0x1010, one elsewhere. Code at RVA 0x1000.
    QByteArray code = QByteArray::fromHex("e80b000000" "90" "e805000000" "e800010000");
    // first: 0x1000+5+0x0b = 0x1010; second at 6: 0x1006+5+5 = 0x1010; third at 11: 0x100b+5+0x100 = 0x1110
    CHECK(countCallsTo(code, 0x1000, 0x1010) == 2);
    CHECK(countCallsTo(code, 0x1000, 0x1110) == 1);
    CHECK(countCallsTo(code, 0x1000, 0x2000) == 0);
}

// A stand-in for the inlined AuGLVAO::DeleteGL loop: the same loop-body bytes as the shipped
// DaWorldGlobe::DeleteFloraDeviceObjects (guards.h), around a fake VAO table.
namespace floramimic {
struct FakeGlf
{
    char pad[0x38];
    void** table;
};
struct FakeVao
{
    unsigned count;
    unsigned pad;
    unsigned* buffers;
    FakeGlf* glf; // m_GLf at +0x10
};
static_assert(offsetof(FakeVao, glf) == 0x10, "m_GLf at +0x10");
static_assert(offsetof(FakeGlf, table) == 0x38, "functions table at +0x38");
static int g_calls = 0;
static unsigned g_lastCount = 0;
static void fakeDeleteBuffers(unsigned n, unsigned* buffers)
{
    ++g_calls;
    g_lastCount = n;
    Q_UNUSED(buffers);
}
static QByteArray code()
{
    return QByteArray::fromHex("5657415641554883ec28" // push rsi,rdi,r14,r13; sub rsp,0x28
                               "4989ce" "4189d5" "31ff"   // mov r14,rcx; mov r13d,edx; xor edi,edi
                               "4585ed" "7e23"            // test r13d,r13d; jle end
                               "498b34fe4885f67411488b46108b0e488b5608488b4038ff5058" // the loop body
                               "4883c701" "4139fd" "7fdd" // add rdi,1; cmp r13d,edi; jg loop
                               "4883c428415d415e5f5ec3"); // end
}
} // namespace floramimic

static void testNullVaoGuard()
{
    using namespace floramimic;
    const QByteArray bytes = code();
    CHECK(bytes.size() == 69);
    auto* mem = static_cast<quint8*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    CHECK(mem != nullptr);
    if (!mem)
        return;
    std::memcpy(mem, bytes.constData(), size_t(bytes.size()));
    const quintptr start = reinterpret_cast<quintptr>(mem);

    // The sites: one loop here, its skip target the `add rdi,1`.
    const QVector<LoopSite> sites = findNullVaoSites(bytes, start);
    CHECK(sites.size() == 1);
    CHECK(sites.value(0).patchAt == start + 32 && sites.value(0).resumeAt == start + 38 &&
          sites.value(0).skipTo == start + 49);

    void* table[12] = {};
    table[0x58 / 8] = reinterpret_cast<void*>(&fakeDeleteBuffers);
    FakeGlf glf{};
    glf.table = table;
    unsigned bufs[3] = {1, 2, 3};
    FakeVao made{3, 0, bufs, &glf};
    FakeVao neverCreated{0, 0, nullptr, nullptr}; // `new AuGLVAO` that CreateGL never ran on: m_GLf == 0
    FakeVao made2{1, 0, bufs, &glf};
    void* vaos[4] = {&made, nullptr, &made2, &made};
    using Loop = void (*)(void**, int);
    const Loop run = reinterpret_cast<Loop>(mem);

    // Unguarded, a table without a never-created VAO runs as before.
    g_calls = 0;
    run(vaos, 4);
    CHECK(g_calls == 3 && g_lastCount == 3);

    // Refuses when the expected number of loops isn't there; nothing written.
    GuardState wrong;
    CHECK(!installNullVaoGuard(start, bytes.size(), 2, &wrong));
    CHECK(!wrong.installed && wrong.why.contains("found 1") && std::memcmp(mem, bytes.constData(), 69) == 0);
    // Refuses a function without the loop.
    GuardState none;
    QByteArray other = bytes;
    other[36] = char(0x90); // break the pattern
    std::memcpy(mem, other.constData(), size_t(other.size()));
    CHECK(!installNullVaoGuard(start, other.size(), 1, &none) && none.why.contains("found 0"));
    std::memcpy(mem, bytes.constData(), size_t(bytes.size()));

    // Installed: the never-created VAO is skipped and counted, the others are deleted as before.
    GuardState g;
    g.name = "floraGuard";
    CHECK(installNullVaoGuard(start, bytes.size(), 1, &g));
    CHECK(g.installed && g.fired && *g.fired == 0);
    CHECK(quint8(mem[32]) == 0xe9 && quint8(mem[37]) == 0x90); // jmp to the guard, then a nop
    void* withNull[5] = {&made, &neverCreated, nullptr, &made2, &neverCreated};
    g_calls = 0;
    run(withNull, 5);
    CHECK(g_calls == 2 && g_lastCount == 1);
    CHECK(*g.fired == 2);
    run(vaos, 4);
    CHECK(g_calls == 5 && *g.fired == 2);
    CHECK(g.toJson().value("fired").toInt() == 2 && g.toJson().value("installed").toBool());
    // A second install finds no unpatched loop and writes nothing.
    GuardState again;
    CHECK(!installNullVaoGuard(start, bytes.size(), 1, &again));
    VirtualFree(mem, 0, MEM_RELEASE); // the guard's own block stays: it is small and never freed in the client either
}

// Review minor 1 (round 4): a guard that can't undo its first site must keep its code.
namespace undotest {
static int g_calls = 0;
static int g_failCall = 0;       // the write call number that fails (1-based); 0 = none
static int g_failFrom = 0;       // every call from this number on fails; 0 = none
static quintptr g_block = 0;     // where the first site's jump leads
static bool g_noteOnSuccess = false;
static bool writeFailing(quintptr at, const QByteArray& expect, const QByteArray& bytes, QString* why)
{
    ++g_calls;
    if (g_calls == 1 && bytes.size() == 6 && quint8(bytes.at(0)) == 0xe9) {
        qint32 rel = 0;
        std::memcpy(&rel, bytes.constData() + 1, 4);
        g_block = at + 5 + quintptr(qint64(rel));
    }
    if (g_calls == g_failCall || (g_failFrom && g_calls >= g_failFrom)) {
        *why = QStringLiteral("couldn't make the code writable");
        return false;
    }
    const bool ok = codepatch::writeChecked(at, expect, bytes, why);
    if (ok && g_noteOnSuccess)
        *why = QStringLiteral("page protection not restored");
    return ok;
}
static QByteArray twoLoopCode()
{
    const QByteArray body = QByteArray::fromHex("498b34fe4885f67411488b46108b0e488b5608488b4038ff5058");
    const QByteArray seg = QByteArray::fromHex("31ff4585ed7e23") + body + QByteArray::fromHex("4883c701" "4139fd" "7fdd");
    return QByteArray::fromHex("5657415641554883ec28" "4989ce4189d5") + seg + seg +
           QByteArray::fromHex("4883c428415d415e5f5ec3");
}
static DWORD stateOf(quintptr addr)
{
    MEMORY_BASIC_INFORMATION mbi{};
    return VirtualQuery(reinterpret_cast<void*>(addr), &mbi, sizeof mbi) ? mbi.State : 0;
}
} // namespace undotest

static void testNullVaoGuardUndo()
{
    using namespace floramimic;
    const QByteArray bytes = undotest::twoLoopCode();
    auto fresh = [&](quint8** out) {
        auto* mem = static_cast<quint8*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
        CHECK(mem != nullptr);
        if (mem)
            std::memcpy(mem, bytes.constData(), size_t(bytes.size()));
        *out = mem;
        return reinterpret_cast<quintptr>(mem);
    };
    quint8* mem = nullptr;
    quintptr start = fresh(&mem);
    if (!mem)
        return;
    CHECK(findNullVaoSites(bytes, start).size() == 2);
    const QByteArray before(reinterpret_cast<const char*>(mem), bytes.size());

    // Second site fails, the first is undone: nothing is left patched and the block is freed.
    undotest::g_calls = 0; undotest::g_failCall = 2; undotest::g_failFrom = 0; undotest::g_block = 0;
    undotest::g_noteOnSuccess = false;
    GuardState a;
    CHECK(!installNullVaoGuard(start, bytes.size(), 2, &a, undotest::writeFailing));
    CHECK(!a.installed && !a.fired && undotest::g_calls == 3 && undotest::g_block != 0);
    CHECK(std::memcmp(mem, before.constData(), size_t(before.size())) == 0);
    CHECK(undotest::stateOf(undotest::g_block) == MEM_FREE);

    // Second site fails and the undo fails too: the first site still jumps to the block, so the block stays.
    undotest::g_calls = 0; undotest::g_failCall = 0; undotest::g_failFrom = 2; undotest::g_block = 0;
    GuardState b;
    CHECK(installNullVaoGuard(start, bytes.size(), 2, &b, undotest::writeFailing));
    CHECK(b.installed && b.fired && b.why.contains("partially installed") && b.why.contains("kept"));
    CHECK(undotest::g_block != 0 && undotest::stateOf(undotest::g_block) == MEM_COMMIT);
    // The code still runs through the kept block: the first loop jumps into it, the second is as before.
    void* table[12] = {};
    table[0x58 / 8] = reinterpret_cast<void*>(&fakeDeleteBuffers);
    FakeGlf glf{};
    glf.table = table;
    unsigned bufs[1] = {1};
    FakeVao made{1, 0, bufs, &glf};
    void* vaos[2] = {&made, nullptr};
    using Loop = void (*)(void**, int);
    floramimic::g_calls = 0;
    reinterpret_cast<Loop>(mem)(vaos, 2);
    CHECK(floramimic::g_calls == 2);
    VirtualFree(mem, 0, MEM_RELEASE);

    // Both writes work but a page's protection can't be put back: installed, with the note.
    start = fresh(&mem);
    undotest::g_calls = 0; undotest::g_failCall = 0; undotest::g_failFrom = 0; undotest::g_noteOnSuccess = true;
    GuardState c;
    CHECK(installNullVaoGuard(start, bytes.size(), 2, &c, undotest::writeFailing));
    CHECK(c.installed && c.why.contains("not restored"));
    undotest::g_noteOnSuccess = false;
    VirtualFree(mem, 0, MEM_RELEASE);

    // The first site fails: nothing written, block freed, not installed.
    start = fresh(&mem);
    undotest::g_calls = 0; undotest::g_failCall = 1; undotest::g_block = 0;
    GuardState d;
    CHECK(!installNullVaoGuard(start, bytes.size(), 2, &d, undotest::writeFailing));
    CHECK(!d.installed && undotest::g_calls == 1 && d.why.contains("writable"));
    CHECK(std::memcmp(mem, before.constData(), size_t(before.size())) == 0);
    VirtualFree(mem, 0, MEM_RELEASE);
}

// The known builds' own entries (knownbuilds.cpp), oldest first: 2.0.7 is the one the stand-in tests use.
static const KnownBuild& build207()
{
    int n = 0;
    const KnownBuild* b = knownBuilds(&n);
    return b[0];
}

// The installed client's entry in the known builds, by the exe file's md5 and PE timestamp; null (after saying
// why the `what` check is skipped) when there is no client or it isn't a build the hook knows.
static const KnownBuild* installedKnownBuild(const QByteArray& file, const CoffSymbols& syms, const char* what)
{
    const QString md5 = QString::fromLatin1(QCryptographicHash::hash(file, QCryptographicHash::Md5).toHex());
    const KnownBuild* b = findKnownBuild(md5, syms.timestamp());
    if (!b)
        std::printf("skipped: installed-client %s check (not a build the hook knows: md5 %s)\n", what, qPrintable(md5));
    else
        std::printf("installed client: %s (%s check)\n", b->label, what);
    return b;
}

// --- the building scan fix (guards.h) ---------------------------------------------------------------------
namespace scantest {
// A stand-in image: BuildingChanged-like code at RVA 0x100, the pinned sequence at 0x140, constants at 0x400.
constexpr BuildingScanLayout kL = {0x100, 0x140, 0x400, 0x408, 0x410, 0x418};
constexpr int kFuncSize = 0x100;
static void putD(quint8* mem, quint32 rva, double d) { std::memcpy(mem + rva, &d, sizeof d); }
static quint8* image()
{
    auto* mem = static_cast<quint8*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    if (!mem)
        return nullptr;
    std::memset(mem + kL.funcRva, 0x90, kFuncSize);
    const QByteArray seq = buildingScanSequence(kL, false);
    std::memcpy(mem + kL.seqRva, seq.constData(), size_t(seq.size()));
    putD(mem, kL.c20, 20.0);
    putD(mem, kL.cFeet, 3.28083989501312);
    putD(mem, kL.cOne, 1.0);
    putD(mem, kL.cScaled, 65.6167979002624);
    return mem;
}
// What the sequence computes for `radius`: decode the three RIP-relative operands and read the constants
// they point at, as the cpu would, then cvttsd2si.
static int radits(const quint8* mem, const BuildingScanLayout& l, double radius)
{
    const quint8* q = mem + l.seqRva;
    auto operand = [&](int dispAt, int instrEnd) {
        qint32 d;
        std::memcpy(&d, q + dispAt, 4);
        double v;
        std::memcpy(&v, mem + l.seqRva + quint32(instrEnd) + quint32(d), sizeof v);
        return v;
    };
    double x = radius;
    x /= operand(13, 17); // divsd
    x *= operand(21, 25); // mulsd
    x += operand(29, 33); // addsd
    return int(x);
}
static bool failSecond(quintptr at, const QByteArray& expect, const QByteArray& bytes, QString* why)
{
    static int calls = 0;
    if (++calls == 2) {
        *why = QStringLiteral("couldn't make the code writable");
        return false;
    }
    return codepatch::writeChecked(at, expect, bytes, why);
}
static bool failFromSecond(quintptr at, const QByteArray& expect, const QByteArray& bytes, QString* why)
{
    static int calls = 0;
    if (++calls >= 2) {
        *why = QStringLiteral("couldn't make the code writable");
        return false;
    }
    return codepatch::writeChecked(at, expect, bytes, why);
}
} // namespace scantest

static void testBuildingScanFix()
{
    using namespace scantest;
    // The live layout's pinned bytes, read from the live exe (md5 054f2be7...): 33 bytes from 0x140db256e.
    CHECK(buildingScanSequence(build207().buildingScan, false) ==
          QByteArray::fromHex("f20f10842430020000" "f20f5e0501ef7501" "f20f590589e67501" "f20f580561e67501"));
    // The fix changes only the two displacements, to 65.6168 (0x142510f10) and 1.0 (0x142510bf0).
    const QByteArray live = buildingScanSequence(build207().buildingScan, true);
    CHECK(live == QByteArray::fromHex("f20f10842430020000" "f20f5e05" "91e97501" "f20f5905" "69e67501" "f20f580561e67501"));
    CHECK(live.size() == kBuildingScanSeqSize);

    quint8* mem = image();
    CHECK(mem != nullptr);
    if (!mem)
        return;
    const quintptr base = reinterpret_cast<quintptr>(mem);
    const QByteArray before(reinterpret_cast<const char*>(mem), 0x1000);

    // Before: radius/20 * 3.28084 + 1, the published source's bug. After: radius/(20*3.28084) + 1.
    CHECK(radits(mem, kL, 100.0) == 17);   // 100/20*3.28084 + 1 = 17.4
    CHECK(radits(mem, kL, 1000.0) == 165); // 164.04 + 1
    GuardState g;
    g.name = "buildingScanFix";
    CHECK(installBuildingScanFix(base, kL, kFuncSize, &g));
    CHECK(g.installed && g.why.isEmpty());
    CHECK(std::memcmp(mem, before.constData(), 0x140) == 0 && std::memcmp(mem + 0x140 + 33, before.constData() + 0x140 + 33, 0x1000 - 0x140 - 33) == 0);
    CHECK(QByteArray(reinterpret_cast<const char*>(mem) + 0x140, 33) == buildingScanSequence(kL, true));
    for (double r : {5.0, 20.0, 65.0, 66.0, 100.0, 333.3, 1000.0, 2500.0}) {
        const int want = int(r / (20.0 * 3.28083989501312) + 1.0);
        CHECK(radits(mem, kL, r) == want);
    }
    CHECK(radits(mem, kL, 100.0) == 2 && radits(mem, kL, 1000.0) == 16 && radits(mem, kL, 65.0) == 1);
    // A second install finds the patched bytes, not the pinned ones, and writes nothing.
    GuardState again;
    CHECK(!installBuildingScanFix(base, kL, kFuncSize, &again) && !again.installed && again.why.contains("pinned"));

    // Refusals leave the image untouched: a changed byte, a changed constant, the sequence outside the function,
    // the sequence twice, a function too long.
    auto refuse = [&](const char* what, const QString& wants, auto&& damage, int funcSize = kFuncSize) {
        quint8* m = image();
        damage(m);
        const QByteArray snap(reinterpret_cast<const char*>(m), 0x1000);
        GuardState s;
        const bool ok = installBuildingScanFix(reinterpret_cast<quintptr>(m), kL, funcSize, &s);
        const bool same = std::memcmp(m, snap.constData(), 0x1000) == 0;
        if (!(!ok && !s.installed && same && s.why.contains(wants))) {
            std::printf("  (refusal case: %s -> %s)\n", what, qPrintable(s.why));
            CHECK(false);
        } else {
            CHECK(true);
        }
        VirtualFree(m, 0, MEM_RELEASE);
    };
    refuse("byte", "pinned", [](quint8* m) { m[kL.seqRva + 3] ^= 1; });
    refuse("operand", "pinned", [](quint8* m) { m[kL.seqRva + 13] ^= 1; });
    refuse("c20", "constants", [](quint8* m) { putD(m, kL.c20, 21.0); });
    refuse("feet", "constants", [](quint8* m) { putD(m, kL.cFeet, 3.0); });
    refuse("one", "constants", [](quint8* m) { putD(m, kL.cOne, 2.0); });
    refuse("scaled", "constants", [](quint8* m) { putD(m, kL.cScaled, 20.0 * 3.2808); });
    refuse("short function", "size", [](quint8*) {}, 0x20);
    refuse("zero size", "size", [](quint8*) {}, 0);
    refuse("twice", "2 times", [](quint8* m) {
        const QByteArray seq = buildingScanSequence(kL, false);
        std::memcpy(m + 0x100 + 0x90, seq.constData(), size_t(seq.size())); // a copy at a different offset
    });

    // The second write fails: the first is put back, nothing is left patched.
    VirtualFree(mem, 0, MEM_RELEASE);
    mem = image();
    const quintptr b2 = reinterpret_cast<quintptr>(mem);
    GuardState f;
    CHECK(!installBuildingScanFix(b2, kL, kFuncSize, &f, failSecond) && !f.installed && f.why.contains("writable"));
    CHECK(QByteArray(reinterpret_cast<const char*>(mem) + 0x140, 33) == buildingScanSequence(kL, false));
    // The second write fails and so does the undo: installed, saying it is partial.
    GuardState h;
    CHECK(installBuildingScanFix(b2, kL, kFuncSize, &h, failFromSecond) && h.installed && h.why.contains("partially"));
    // The first write fails: nothing written.
    VirtualFree(mem, 0, MEM_RELEASE);

    // The options switch: on by default, off by options.json, written back by toJson.
    QString note;
    CHECK(parseOptions("{}", &note).buildingScanFix);
    CHECK(!parseOptions(R"({"buildingScanFix": false})", &note).buildingScanFix);
    parseOptions(R"({"buildingScanFix": 1})", &note);
    CHECK(note.contains("buildingScanFix"));
    CHECK(HookOptions().toJson().value("buildingScanFix") == true);
}

// The same check on the installed client, read from its file: the symbol, the 33 pinned bytes, the constants.
static void testBuildingScanFixOnInstalledClient()
{
    const QString dir = QString::fromLocal8Bit(qgetenv("CLIENT_DIR"));
    QFile f(QDir(dir).filePath(QStringLiteral("OpenShores.exe")));
    if (dir.isEmpty() || !f.open(QIODevice::ReadOnly)) {
        std::printf("skipped: installed-client buildingScanFix check (CLIENT_DIR has no OpenShores.exe)\n");
        return;
    }
    const QByteArray file = f.readAll();
    CoffSymbols syms;
    QString err;
    if (!syms.load(file, &err)) {
        std::printf("skipped: installed-client buildingScanFix check (%s)\n", qPrintable(err));
        return;
    }
    const quint32 fn = syms.rva("_ZN12DaWorldGlobe15BuildingChangedERK11AuMatrix4x4dR14AuGLModelMaker");
    if (!fn) {
        std::printf("skipped: installed-client buildingScanFix check (symbol not in this build)\n");
        return;
    }
    auto u16 = [&](int at) { quint16 v; std::memcpy(&v, file.constData() + at, 2); return v; };
    auto u32 = [&](int at) { quint32 v; std::memcpy(&v, file.constData() + at, 4); return v; };
    const int pe = int(u32(0x3c));
    const int nSec = u16(pe + 6);
    const int sec0 = pe + 24 + u16(pe + 20);
    auto fileOff = [&](quint32 rva) -> qint64 {
        for (int i = 0; i < nSec; ++i) {
            const int s = sec0 + i * 40;
            const quint32 va = u32(s + 12), raw = u32(s + 20), rawSize = u32(s + 16);
            if (rva >= va && rva < va + rawSize)
                return qint64(raw) + (rva - va);
        }
        return -1;
    };
    const KnownBuild* kb = installedKnownBuild(file, syms, "buildingScanFix");
    if (!kb)
        return;
    const BuildingScanLayout& l = kb->buildingScan;
    if (!l.funcRva) {
        std::printf("skipped: buildingScanFix not needed on %s (already fixed upstream)\n", kb->label);
        return;
    }
    const qint64 seqOff = fileOff(l.seqRva);
    const bool inFile = seqOff >= 0 && seqOff + kBuildingScanSeqSize <= file.size();
    CHECK(inFile);
    if (!inFile)
        return;
    // A known build must match its own entry: the function where pinned and the 33 bytes as pinned.
    CHECK(fn == l.funcRva);
    CHECK(file.mid(int(seqOff), kBuildingScanSeqSize) == buildingScanSequence(l, false));
    auto dbl = [&](quint32 rva) { double d; std::memcpy(&d, file.constData() + fileOff(rva), sizeof d); return d; };
    CHECK(dbl(l.c20) == 20.0 && dbl(l.cOne) == 1.0);
    CHECK(std::fabs(dbl(l.cFeet) - 3.28084) < 1e-5 && std::fabs(dbl(l.cScaled) - 65.6168) < 1e-4);
    CHECK(std::fabs(dbl(l.cScaled) - 20.0 * dbl(l.cFeet)) < 1e-9);
    // The sequence occurs once in the function.
    const quint32 end = syms.functionEnd(fn);
    CHECK(end > fn && end - fn <= 0x10000);
    CHECK(countBytes(file.mid(int(fileOff(fn)), int(end - fn)), buildingScanSequence(l, false)) == 1);
}

// --- the memory log line's thread count (guards.h) ----------------------------------------------------------
namespace memlogtest {
// A stand-in image: a LogLine-like function at RVA 0x100 (0x100 bytes) with the pinned call site at 0x140,
// and a ThreadCount stand-in at 0x400 that returns 1337.
constexpr MemoryLogLayout kL = {0x100, 0x140, 0x400, "4c89b424d8000000" "41ffd6", "488db42440010000", "b839050000c3"};
constexpr int kLogLineSize = 0x100;
static QByteArray fakeThreadCount() { return QByteArray::fromHex("b839050000c3"); } // mov eax,1337; ret
static quint8* image()
{
    auto* mem = static_cast<quint8*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    if (!mem)
        return nullptr;
    std::memset(mem, 0xcc, 0x1000);
    std::memset(mem + kL.logLineRva, 0x90, kLogLineSize);
    const QByteArray site = memoryLogCallSite(kL, kL.threadCountRva);
    std::memcpy(mem + kL.callRva - kMemoryLogSiteBefore, site.constData(), size_t(site.size()));
    const QByteArray tc = fakeThreadCount();
    std::memcpy(mem + kL.threadCountRva, tc.constData(), size_t(tc.size()));
    return mem;
}
// Calls whatever the call at callRva now calls, as the game would.
static int callSite(const quint8* mem)
{
    qint32 r;
    std::memcpy(&r, mem + kL.callRva + 1, 4);
    auto fn = reinterpret_cast<int (*)()>(reinterpret_cast<quintptr>(mem) + kL.callRva + 5 + qint64(r));
    return fn();
}
static bool failWrite(quintptr, const QByteArray&, const QByteArray&, QString* why)
{
    *why = QStringLiteral("couldn't make the code writable");
    return false;
}
static DWORD WINAPI waitOn(void* ev)
{
    WaitForSingleObject(static_cast<HANDLE>(ev), INFINITE);
    return 0;
}
} // namespace memlogtest

static void testMemoryLogFix()
{
    using namespace memlogtest;
    // The live call site, read from the live exe (md5 054f2be7...): 24 bytes from 0x14094f834.
    const MemoryLogLayout& m207 = build207().memoryLog;
    CHECK(memoryLogCallSite(m207, m207.threadCountRva) ==
          QByteArray::fromHex("4c89b424d800000041ffd6e84cf5ffff488db42440010000"));
    // Every known build: a 24-byte site and ThreadCount's 146 bytes with the same start and end.
    int nb = 0;
    const KnownBuild* kbs = knownBuilds(&nb);
    CHECK(nb >= 2);
    for (int i = 0; i < nb; ++i) {
        if (kbs[i].gnuBuildId && kbs[i].gnuBuildId[0] != '\0')
            continue;
        const MemoryLogLayout& m = kbs[i].memoryLog;
        CHECK(memoryLogCallSite(m, m.threadCountRva).size() == kMemoryLogSiteSize);
        CHECK(threadCountCode(m).size() == 146);
        CHECK(threadCountCode(m).startsWith(QByteArray::fromHex("41554154565348")) &&
              threadCountCode(m).endsWith(QByteArray::fromHex("41bcffffffffebea")));
    }
    // A layout whose pinned byte strings are the wrong length gives no site at all (so the fix refuses).
    const MemoryLogLayout bad = {0x100, 0x140, 0x400, "41ffd6", "488db42440010000", "c3"};
    CHECK(memoryLogCallSite(bad, bad.threadCountRva).isEmpty());

    // The count itself, the game's way: four more threads of ours, four more counted. Pool threads can come and
    // go meanwhile, so a few tries.
    CHECK(threadcount::countNow() >= 1);
    bool four = false;
    for (int attempt = 0; attempt < 5 && !four; ++attempt) {
        HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        const int before = threadcount::countNow();
        HANDLE th[4];
        for (HANDLE& t : th)
            t = CreateThread(nullptr, 0, waitOn, ev, 0, nullptr);
        const int after = threadcount::countNow();
        SetEvent(ev);
        WaitForMultipleObjects(4, th, TRUE, INFINITE);
        for (HANDLE t : th)
            CloseHandle(t);
        CloseHandle(ev);
        four = after - before == 4;
    }
    CHECK(four);

    quint8* mem = image();
    CHECK(mem != nullptr);
    if (!mem)
        return;
    const quintptr base = reinterpret_cast<quintptr>(mem);
    CHECK(callSite(mem) == 1337); // the stand-in ThreadCount, before

    // Refusals leave the image untouched.
    auto refuse = [&](const char* what, const QString& wants, auto&& damage, int size = kLogLineSize,
                      QByteArray tc = fakeThreadCount(), PatchWriteFn w = codepatch::writeChecked) {
        quint8* m = image();
        damage(m);
        const QByteArray snap(reinterpret_cast<const char*>(m), 0x1000);
        GuardState s;
        const bool ok = installMemoryLogFix(reinterpret_cast<quintptr>(m), kL, size, tc, &s, w);
        const bool same = std::memcmp(m, snap.constData(), 0x1000) == 0;
        if (!(!ok && !s.installed && same && s.why.contains(wants))) {
            std::printf("  (refusal case: %s -> %s)\n", what, qPrintable(s.why));
            CHECK(false);
        } else {
            CHECK(true);
        }
        VirtualFree(m, 0, MEM_RELEASE);
    };
    refuse("site byte", "pinned", [](quint8* m) { m[kL.callRva - 3] ^= 1; });
    refuse("call operand", "pinned", [](quint8* m) { m[kL.callRva + 1] ^= 1; });
    refuse("ThreadCount", "Toolhelp", [](quint8* m) { m[kL.threadCountRva + 1] ^= 1; });
    refuse("empty pin", "Toolhelp", [](quint8*) {}, kLogLineSize, QByteArray());
    refuse("short function", "size", [](quint8*) {}, 0x40);
    refuse("zero size", "size", [](quint8*) {}, 0);
    refuse("two calls", "2 times", [](quint8* m) {
        // a second `call ThreadCount` elsewhere in LogLine
        const quint32 at = kL.logLineRva + 0x80;
        m[at] = 0xe8;
        const qint32 r = qint32(qint64(kL.threadCountRva) - qint64(at + 5));
        std::memcpy(m + at + 1, &r, 4);
    });
    refuse("write fails", "writable", [](quint8*) {}, kLogLineSize, fakeThreadCount(), failWrite);

    // Installed: only the call's 4-byte operand changed, and the call now returns the background count.
    const QByteArray before(reinterpret_cast<const char*>(mem), 0x1000);
    GuardState g;
    g.name = "memoryLogHitch";
    CHECK(installMemoryLogFix(base, kL, kLogLineSize, fakeThreadCount(), &g));
    CHECK(g.installed && g.why.isEmpty());
    CHECK(std::memcmp(mem, before.constData(), kL.callRva + 1) == 0);
    CHECK(std::memcmp(mem + kL.callRva + 5, before.constData() + kL.callRva + 5, 0x1000 - kL.callRva - 5) == 0);
    CHECK(std::memcmp(mem + kL.callRva + 1, before.constData() + kL.callRva + 1, 4) != 0);
    // The stand-in ThreadCount is never run again; the pool thread's count comes back instead (-1 only until
    // the first count is in).
    const long calls0 = *threadcount::callCounter();
    int got = callSite(mem);
    CHECK(got == -1 || got >= 1);
    QElapsedTimer t;
    t.start();
    while (threadcount::cached() < 1 && t.elapsed() < 5000)
        Sleep(10);
    got = callSite(mem);
    CHECK(got >= 1 && got != 1337);
    CHECK(*threadcount::callCounter() == calls0 + 2);
    // A second install finds the call already pointing elsewhere and writes nothing.
    GuardState again;
    CHECK(!installMemoryLogFix(base, kL, kLogLineSize, fakeThreadCount(), &again) && again.why.contains("pinned"));
    // The image stays allocated: the patched call reaches the hook's jump, as in the client.

    // The options switch: on by default, off by options.json, written back by toJson.
    QString note;
    CHECK(parseOptions("{}", &note).memoryLogHitch);
    CHECK(!parseOptions(R"({"memoryLogHitch": false})", &note).memoryLogHitch);
    parseOptions(R"({"memoryLogHitch": "no"})", &note);
    CHECK(note.contains("memoryLogHitch"));
    CHECK(HookOptions().toJson().value("memoryLogHitch") == true);
}

// The same check on the installed client, read from its file: the two symbols, the call site, ThreadCount,
// and that ThreadCount has no other caller.
static void testMemoryLogFixOnInstalledClient()
{
    const QString dir = QString::fromLocal8Bit(qgetenv("CLIENT_DIR"));
    QFile f(QDir(dir).filePath(QStringLiteral("OpenShores.exe")));
    if (dir.isEmpty() || !f.open(QIODevice::ReadOnly)) {
        std::printf("skipped: installed-client memoryLogHitch check (CLIENT_DIR has no OpenShores.exe)\n");
        return;
    }
    const QByteArray file = f.readAll();
    CoffSymbols syms;
    QString err;
    if (!syms.load(file, &err)) {
        std::printf("skipped: installed-client memoryLogHitch check (%s)\n", qPrintable(err));
        return;
    }
    const quint32 logLine = syms.rva("_ZN13AuWorldMemory7LogLineER17AuOpenGLFunctionsi");
    const quint32 tc = syms.rva("_ZN13AuWorldMemory11ThreadCountEv");
    const KnownBuild* kb = installedKnownBuild(file, syms, "memoryLogHitch");
    if (!kb)
        return;
    const MemoryLogLayout& l = kb->memoryLog;
    CHECK(logLine == l.logLineRva && tc == l.threadCountRva);
    auto u16 = [&](int at) { quint16 v; std::memcpy(&v, file.constData() + at, 2); return v; };
    auto u32 = [&](int at) { quint32 v; std::memcpy(&v, file.constData() + at, 4); return v; };
    const int pe = int(u32(0x3c));
    const int nSec = u16(pe + 6);
    const int sec0 = pe + 24 + u16(pe + 20);
    auto fileOff = [&](quint32 rva) -> int {
        for (int i = 0; i < nSec; ++i) {
            const int s = sec0 + i * 40;
            const quint32 va = u32(s + 12), raw = u32(s + 20), rawSize = u32(s + 16);
            if (rva >= va && rva < va + rawSize)
                return int(raw + (rva - va));
        }
        return -1;
    };
    const quint32 end = syms.functionEnd(logLine);
    CHECK(end > logLine && end - logLine <= 0x10000 && l.callRva + 13 <= end);
    CHECK(file.mid(fileOff(l.callRva - kMemoryLogSiteBefore), kMemoryLogSiteSize) == memoryLogCallSite(l, tc));
    CHECK(file.mid(fileOff(tc), 146) == threadCountCode(l));
    CHECK(syms.functionEnd(tc) - tc >= 146);
    // ThreadCount is called from exactly one place in the whole .text: LogLine's call.
    int calls = 0;
    const quint32 textVa = u32(sec0 + 12), textRaw = u32(sec0 + 20), textSize = u32(sec0 + 16);
    for (quint32 i = 0; i + 5 <= textSize; ++i) {
        if (quint8(file.at(int(textRaw + i))) != 0xe8)
            continue;
        qint32 r;
        std::memcpy(&r, file.constData() + textRaw + i + 1, 4);
        if (qint64(textVa) + i + 5 + r == qint64(tc))
            ++calls;
    }
    CHECK(calls == 1);
}

// --- the star light shafts without the grain (guards.h) -----------------------------------------------------
namespace shafttest {
// A stand-in image: an AuExpPost::Ready at 0x100 that only makes the pinned call, an AuGLSLHoldSource at 0x400
// that jumps to gameHold below, and the shader table at 0x600.
constexpr ShaftLayout kL = {0x100, 0x109, 0x400, 0x600};
constexpr int kReadySize = 0x40;
static QHash<QString, QByteArray>* s_table = nullptr;
static int s_loads = 0, s_drops = 0;
// Not the game's shader: only the names and expressions the fix looks for.
static QByteArray shader()
{
    return "uniform sampler2D src; uniform vec4 sun[2]; uniform float aspect; uniform vec4 srcRegion;\n"
           "uniform float clampL; uniform vec2 visLevel; uniform vec4 occ[4]; uniform int occCount;\n"
           "in vec2 vertUV; out vec4 fragColor;\nvoid main()\n{\n"
           "vec2 d = (sun[k].xy - vertUV)/40.;\n"
           "vec2 p = vertUV + d*fract(sin(dot(gl_FragCoord.xy, vec2(12.9898, 78.233)))*43758.5453);\n"
           "for(int i=0; i<40; i++) decay *= .965;\nacc += s/40.*sun[k].z;\n}\n";
}
static QByteArray s_source;
static void gameHold(bool load)
{
    if (!load) {
        ++s_drops;
        s_table->clear();
        return;
    }
    ++s_loads;
    s_table->insert(QStringLiteral("Other.f.glsl"), qCompress(QByteArray("other")));
    if (!s_source.isEmpty())
        s_table->insert(QStringLiteral("ExpShafts.f.glsl"), qCompress(s_source));
}
static quint8* image()
{
    auto* mem = static_cast<quint8*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    if (!mem)
        return nullptr;
    std::memset(mem, 0xcc, 0x1000);
    const QByteArray ready = QByteArray::fromHex("4883ec28") + shaftCallSite(kL, kL.holdRva) + // sub rsp,0x28; ...
                             QByteArray::fromHex("4883c428c3");                                // add rsp,0x28; ret
    std::memcpy(mem + kL.readyRva, ready.constData(), size_t(ready.size()));
    QByteArray jump = QByteArray::fromHex("ff2500000000");
    const quint64 fn = quint64(reinterpret_cast<quintptr>(&gameHold));
    jump.append(reinterpret_cast<const char*>(&fn), 8);
    std::memcpy(mem + kL.holdRva, jump.constData(), size_t(jump.size()));
    return mem;
}
static bool failWrite(quintptr, const QByteArray&, const QByteArray&, QString* why)
{
    *why = QStringLiteral("couldn't make the code writable");
    return false;
}
} // namespace shafttest

static void testShaftSmoothing()
{
    using namespace shafttest;
    // The live call site in 2.0.9: 14 bytes from 0x141920882.
    int nb = 0;
    const KnownBuild* kbs = knownBuilds(&nb);
    const KnownBuild& b209 = kbs[3];
    CHECK(QString(b209.label).contains("2.0.9"));
    CHECK(shaftCallSite(b209.shafts, b209.shafts.holdRva) == QByteArray::fromHex("b901000000e874fe0500488d5310"));
    // 2.0.9.1: 14 bytes from 0x141921ee2, the same bytes (Ready and AuGLSLHoldSource moved together).
    const KnownBuild& b2091 = kbs[4];
    CHECK(QString(b2091.label).contains("2.0.9.1"));
    CHECK(shaftCallSite(b2091.shafts, b2091.shafts.holdRva) == QByteArray::fromHex("b901000000e874fe0500488d5310"));

    // The text: the declarations kept, main() replaced, and a refusal if anything is missing or doubled.
    QString why;
    const QByteArray smooth = smoothShaftSource(shader(), 45, 100, 35, &why);
    CHECK(!smooth.isEmpty() && why.isEmpty());
    CHECK(smooth.startsWith(shader().left(shader().indexOf("void main()"))));
    CHECK(smooth.count("void main()") == 1 && !smooth.contains("43758") && !smooth.contains("i<40"));
    CHECK(smooth.contains("*0.45;") && smooth.contains("*4.00;") && smooth.contains("min(0.00420, far)") && !smooth.contains("_STRENGTH") && !smooth.contains("SHAFT_SOFTNESS"));
    CHECK(smoothShaftSource(shader(), 45, 0, 35, &why).contains("*0.00;"));
    CHECK(smoothShaftSource(shader(), 120, 100, 35, &why).contains("*1.20;"));
    CHECK(smooth.count('{') == smooth.count('}') && smooth.count('(') == smooth.count(')'));
    CHECK(smoothShaftSource(smooth, 45, 100, 35, &why).isEmpty() && why.contains("0 times"));
    CHECK(smoothShaftSource(shader() + "i<40;", 45, 100, 35, &why).isEmpty() && why.contains("2 times"));
    CHECK(smoothShaftSource(QByteArray(), 45, 100, 35, &why).isEmpty());

    auto refuse = [&](const QString& wants, auto&& damage, int size = kReadySize,
                      PatchWriteFn w = codepatch::writeChecked) {
        quint8* m = image();
        damage(m);
        const QByteArray snap(reinterpret_cast<const char*>(m), 0x1000);
        GuardState s;
        CHECK(!installShaftSmoothing(reinterpret_cast<quintptr>(m), kL, size, {true, 45, 100, 100}, &s, w));
        CHECK(!s.installed && s.why.contains(wants) && std::memcmp(m, snap.constData(), 0x1000) == 0);
        VirtualFree(m, 0, MEM_RELEASE);
    };
    refuse("pinned", [](quint8* m) { m[kL.callRva - 1] ^= 1; });
    refuse("pinned", [](quint8* m) { m[kL.callRva + 1] ^= 1; });
    refuse("size", [](quint8*) {}, 0x10);
    refuse("size", [](quint8*) {}, 0);
    refuse("writable", [](quint8*) {}, kReadySize, failWrite);

    quint8* mem = image();
    CHECK(mem != nullptr);
    if (!mem)
        return;
    s_table = new (mem + kL.sourcesRva) QHash<QString, QByteArray>();
    auto ready = reinterpret_cast<void (*)()>(mem + kL.readyRva);
    const QString key = QStringLiteral("ExpShafts.f.glsl");
    GuardState g;
    CHECK(installShaftSmoothing(reinterpret_cast<quintptr>(mem), kL, kReadySize, {true, 45, 100, 100}, &g));
    CHECK(g.installed && g.why.isEmpty());

    // Ready's call loads the table as before, and only the shaft shader in it is changed.
    const long smoothed0 = *shafts::smoothedCounter(), left0 = *shafts::leftCounter();
    s_source = shader();
    ready();
    CHECK(s_loads == 1 && s_table->size() == 2);
    CHECK(qUncompress(s_table->value(key)) == smooth);
    CHECK(qUncompress(s_table->value(QStringLiteral("Other.f.glsl"))) == "other");
    CHECK(*shafts::smoothedCounter() == smoothed0 + 1 && *shafts::leftCounter() == left0);
    // A changed shader, or none, is left alone and the reason is kept.
    s_source = "something else";
    ready();
    CHECK(qUncompress(s_table->value(key)) == "something else");
    CHECK(*shafts::leftCounter() == left0 + 1 && shafts::leftWhy().contains("expected 1"));
    s_source.clear();
    s_table->clear();
    ready();
    CHECK(s_table->size() == 1 && *shafts::leftCounter() == left0 + 2 && shafts::leftWhy().contains("isn't among"));
    // hold(false) is the game's own.
    shafts::hold(false);
    CHECK(s_drops == 1 && s_table->isEmpty() && *shafts::smoothedCounter() == smoothed0 + 1);
    GuardState again;
    CHECK(!installShaftSmoothing(reinterpret_cast<quintptr>(mem), kL, kReadySize, {true, 45, 100, 100}, &again) && again.why.contains("pinned"));
    // The image stays allocated: the patched call reaches the hook's jump, as in the client.

    QString note;
    CHECK(parseOptions("{}", &note).smoothStarShafts);
    CHECK(!parseOptions(R"({"smoothStarShafts": false})", &note).smoothStarShafts);
    CHECK(HookOptions().toJson().value("smoothStarShafts") == true);
    CHECK(parseOptions("{}", &note).starShaftPercent == 45 && HookOptions().toJson().value("starShaftPercent") == 45);
    CHECK(parseOptions(R"({"starShaftPercent": 80})", &note).starShaftPercent == 80 && note.isEmpty());
    CHECK(parseOptions(R"({"starShaftPercent": 500})", &note).starShaftPercent == 45 && note.contains("starShaftPercent"));
}

static void testStreaks()
{
    using namespace shafttest;
    const QByteArray gather = "if(streakGain > 0.)\n\tr += (ridge(h) + ridge(v))*streakGain;\n";
    QString why;
    CHECK(streakSource(gather, 0, &why) == "if(streakGain > 0.)\n\tr += (ridge(h) + ridge(v))*(streakGain*0.00);\n");
    CHECK(streakSource(gather, 50, &why).contains("*(streakGain*0.50);") && why.isEmpty());
    CHECK(streakSource("none", 0, &why).isEmpty() && why.contains("0 times"));

    // Both shaders change in the one call, and each only if it is asked for.
    const QString shaftKey = QStringLiteral("ExpShafts.f.glsl"), gatherKey = QStringLiteral("ExpPsfUp.f.glsl");
    for (const ShaftOptions& o : {ShaftOptions{true, 45, 0, 100}, ShaftOptions{false, 45, 0, 100}, ShaftOptions{true, 45, 100, 100}}) {
        quint8* mem = image();
        CHECK(mem != nullptr);
        if (!mem)
            return;
        s_table = new (mem + kL.sourcesRva) QHash<QString, QByteArray>();
        s_source = shader();
        s_table->insert(gatherKey, qCompress(gather));
        GuardState g;
        CHECK(installShaftSmoothing(reinterpret_cast<quintptr>(mem), kL, kReadySize, o, &g));
        const long streaks0 = *shafts::streakCounter();
        reinterpret_cast<void (*)()>(mem + kL.readyRva)();
        CHECK((qUncompress(s_table->value(shaftKey)) != shader()) == o.smooth);
        CHECK((qUncompress(s_table->value(gatherKey)) != gather) == (o.streakPercent != 100));
        CHECK(*shafts::streakCounter() == streaks0 + (o.streakPercent != 100 ? 1 : 0));
    }
    QString note;
    CHECK(parseOptions("{}", &note).starStreakPercent == 0 && HookOptions().toJson().value("starStreakPercent") == 0);
    CHECK(parseOptions(R"({"starStreakPercent": 100})", &note).starStreakPercent == 100);
    CHECK(parseOptions("{}", &note).starCrossPercent == 100 && HookOptions().toJson().value("starCrossPercent") == 100);
    CHECK(parseOptions("{}", &note).starShaftSoftness == 35 && HookOptions().toJson().value("starShaftSoftness") == 35);
    CHECK(parseOptions(R"({"starShaftSoftness": 60})", &note).starShaftSoftness == 60);
    CHECK(parseOptions(R"({"starCrossPercent": 250})", &note).starCrossPercent == 250 && note.isEmpty());
}

static void testSteadyHalo()
{
    using namespace shafttest;
    QString why;
    const QByteArray up = "void main()\n{\n\tvec3 r = texture(src, vertUV).rgb*gain.y;\n\tr += (ridge(h) + ridge(v))*streakGain;\n}\n";
    const QByteArray upOut = steadyHaloSource("ExpPsfUp.f.glsl", up, &why);
    CHECK(upOut.contains("vec3 r = smoothSrc(vertUV)*gain.y;") && upOut.count("vec3 smoothSrc(vec2 p)") == 1 && why.isEmpty());
    CHECK(steadyHaloSource("ExpPsfUp.f.glsl", upOut, &why).isEmpty() && why.contains("expected 1"));
    CHECK(steadyHaloSource("ExpPsfA.f.glsl", up, &why).isEmpty() && steadyHaloSource("ExpPsfB.f.glsl", up, &why).isEmpty());
    CHECK(steadyHaloSource("ExpTone.f.glsl", up, &why).isEmpty() && why.contains("isn't one of"));

    // The streaks and the halo both change ExpPsfUp.f.glsl: one load leaves both changes in it.
    quint8* mem = image();
    CHECK(mem != nullptr);
    if (!mem)
        return;
    s_table = new (mem + kL.sourcesRva) QHash<QString, QByteArray>();
    s_source = shader();
    const QString key = QStringLiteral("ExpPsfUp.f.glsl");
    s_table->insert(key, qCompress(up));
    GuardState g;
    ShaftOptions o;
    o.streakPercent = 0;
    o.steadyHalo = true;
    CHECK(installShaftSmoothing(reinterpret_cast<quintptr>(mem), kL, kReadySize, o, &g));
    const long changed0 = *shafts::haloCounter(), left0 = *shafts::haloLeftCounter();
    reinterpret_cast<void (*)()>(mem + kL.readyRva)();
    const QByteArray both = qUncompress(s_table->value(key));
    CHECK(both.contains("smoothSrc(vertUV)") && both.contains("(streakGain*0.00)"));
    CHECK(*shafts::haloCounter() == changed0 + 1 && *shafts::haloLeftCounter() == left0 + 2); // A and B aren't there
    QString note;
    CHECK(parseOptions("{}", &note).steadyStarHalo && HookOptions().toJson().value("steadyStarHalo") == true);
    CHECK(!parseOptions(R"({"steadyStarHalo": false})", &note).steadyStarHalo);
}

static void testLateNebula()
{
    // Every sector has exactly one neighbor (or itself) with all three coordinates divisible by 3, and this finds it
    // as the game's loops do, on both sides of zero.
    for (int x = -70; x <= 70; x += 10)
        for (int y = -40; y <= 40; y += 10) {
            const double loc[3] = {double(x), double(y), double(-x)};
            int hits = 0;
            double want[3] = {};
            for (int i = -10; i <= 10; i += 10)
                for (int j = -10; j <= 10; j += 10)
                    for (int k = -10; k <= 10; k += 10) {
                        const double p[3] = {loc[0] + i, loc[1] + j, loc[2] + k};
                        if (int(p[0] / 10.) % 3 == 0 && int(p[1] / 10.) % 3 == 0 && int(p[2] / 10.) % 3 == 0) {
                            ++hits;
                            std::memcpy(want, p, sizeof want);
                        }
                    }
            double got[3];
            nebulaSectorFor(loc, got);
            CHECK(hits == 1 && std::memcmp(got, want, sizeof want) == 0);
        }
    // The dice as the client computes them: 1 + int(next * 2 * 2^-32).
    for (quint32 seed : {0u, 1u, 2u, 3u, 12345u, 0x7fffffffu, 0x80000000u, 0xffffffffu}) {
        const quint32 next = seed * 0x41c64e6du + 0x3039u;
        CHECK(seedHasNebula(seed) == (int(double(next) * 2. * 2.3283064365386963e-10) == 1));
    }
    QString note;
    CHECK(parseOptions("{}", &note).lateNebula && !parseOptions(R"({"lateNebula": false})", &note).lateNebula);
    CHECK(HookOptions().toJson().value("lateNebula") == true);
}

static void testWispFix()
{
    using namespace shafttest;
    // The live call site in 2.0.9: 31 bytes from 0x14191b755.
    int nb = 0;
    const KnownBuild& b209 = knownBuilds(&nb)[3];
    CHECK(wispCallSite(b209.wisps, b209.shafts.holdRva) ==
          QByteArray::fromHex("b901000000488944244848899c24b0010000e8944f0600488d8424b0010000"));
    // 2.0.9.1: 31 bytes from 0x14191cdb5, the same bytes.
    const KnownBuild& b2091 = knownBuilds(&nb)[4];
    CHECK(QString(b2091.label).contains("2.0.9.1"));
    CHECK(wispCallSite(b2091.wisps, b2091.shafts.holdRva) ==
          QByteArray::fromHex("b901000000488944244848899c24b0010000e8944f0600488d8424b0010000"));
    const QByteArray vert = "void main()\n{\n\tgl_Position = pmv*vec4(w, 1.);\n}\n";
    QString why;
    const QByteArray steady = steadyWispSource(vert, &why);
    CHECK(steady == "void main()\n{\n\tgl_Position = pmv*vec4(w, 1.);\n\tgl_Position.z = min(gl_Position.z, gl_Position.w);\n}\n");
    CHECK(steadyWispSource("void main() {}", &why).isEmpty() && why.contains("0 times"));
    CHECK(steadyWispSource(vert + vert, &why).isEmpty() && why.contains("2 times"));

    // An AuExpParticles::Draw at 0x200 that only makes the pinned call; the rest is the shaft test's image.
    constexpr WispLayout kW = {0x200, 0x200 + 7 + kWispSiteBefore};
    constexpr int kDrawSize = 0x40;
    const QByteArray draw = QByteArray::fromHex("4881ecf8010000") + wispCallSite(kW, kL.holdRva) + // sub rsp,0x1f8; ...
                            QByteArray::fromHex("4881c4f8010000c3");                               // add rsp,0x1f8; ret
    quint8* mem = image();
    CHECK(mem != nullptr);
    if (!mem)
        return;
    std::memcpy(mem + kW.drawRva, draw.constData(), size_t(draw.size()));
    const quintptr base = reinterpret_cast<quintptr>(mem);
    s_table = new (mem + kL.sourcesRva) QHash<QString, QByteArray>();
    GuardState g;
    mem[kW.callRva - 1] ^= 1;
    CHECK(!installWispFix(base, kW, kL, kDrawSize, &g) && g.why.contains("pinned"));
    mem[kW.callRva - 1] ^= 1;
    CHECK(!installWispFix(base, kW, kL, 0x10, &g) && g.why.contains("size"));
    CHECK(!installWispFix(base, kW, kL, kDrawSize, &g, failWrite) && g.why.contains("writable"));
    CHECK(installWispFix(base, kW, kL, kDrawSize, &g) && g.installed && g.why.isEmpty());

    const QString key = QStringLiteral("ExpWisp.v.glsl");
    s_source = shader();
    s_table->insert(key, qCompress(vert));
    const long changed0 = *wisps::steadiedCounter(), smoothed0 = *shafts::smoothedCounter();
    reinterpret_cast<void (*)()>(mem + kW.drawRva)();
    CHECK(qUncompress(s_table->value(key)) == steady && *wisps::steadiedCounter() == changed0 + 1);
    // Only its own shader: the shafts' is as the game has it.
    CHECK(qUncompress(s_table->value(QStringLiteral("ExpShafts.f.glsl"))) == shader());
    CHECK(*shafts::smoothedCounter() == smoothed0);
    s_table->remove(key);
    reinterpret_cast<void (*)()>(mem + kW.drawRva)();
    CHECK(*wisps::leftCounter() == 1 && wisps::leftWhy().contains("isn't among"));
    // The image stays allocated: the patched call reaches the hook's jump, as in the client.
    QString note;
    CHECK(parseOptions("{}", &note).steadyDustWisps);
    CHECK(!parseOptions(R"({"steadyDustWisps": false})", &note).steadyDustWisps);
    CHECK(HookOptions().toJson().value("steadyDustWisps") == true);
}

// The installed client's own shader (and the wisps'), read from its exe at run time (nothing of it is stored), takes the change.
static void testShaftSourceOnInstalledClient()
{
    QFile f(QDir(QString::fromLocal8Bit(qgetenv("CLIENT_DIR"))).filePath(QStringLiteral("OpenShores.exe")));
    const QByteArray file = f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    CoffSymbols syms;
    QString err;
    if (file.isEmpty() || !syms.load(file, &err)) {
        std::printf("skipped: installed-client smoothStarShafts check (no readable OpenShores.exe)\n");
        return;
    }
    const KnownBuild* kb = installedKnownBuild(file, syms, "smoothStarShafts");
    if (!kb)
        return;
    if (!kb->shafts.readyRva) {
        std::printf("skipped: smoothStarShafts, this build has no -exp graphics\n");
        return;
    }
    // Each shader is stored as qCompress writes it: a big-endian length, then a zlib stream.
    int found = 0, wispsFound = 0, gathersFound = 0, halosFound[3] = {};
    const char* const kHaloNames[3] = {"ExpPsfA.f.glsl", "ExpPsfB.f.glsl", "ExpPsfUp.f.glsl"};
    const char* const kHaloMarks[3] = {"vec3 box(", "uniform float							weight[15];", "streakGain"};
    for (int at = file.indexOf('\x78', 4); at > 0; at = file.indexOf('\x78', at + 1)) {
        const auto* p = reinterpret_cast<const uchar*>(file.constData() + at - 4);
        if (p[0] || p[1] || p[2] < 2 || p[2] > 16 || ((p[4] << 8) | p[5]) % 31)
            continue;
        const int len = int((p[2] << 8) | p[3]);
        const QByteArray text = qUncompress(p, int(qMin<qint64>(file.size() - at + 4, len + 64)));
        QString wispWhy;
        if (text.contains("out float								kind;") && !steadyWispSource(text, &wispWhy).isEmpty())
            ++wispsFound;
        if (text.contains("uniform float							streakGain;") && !streakSource(text, 0, &wispWhy).isEmpty())
            ++gathersFound;
        for (int h = 0; h < 3; ++h)
            if (!steadyHaloSource(QLatin1String(kHaloNames[h]), text, &wispWhy).isEmpty() && text.contains(kHaloMarks[h]))
                ++halosFound[h];
        if (!text.contains("uniform vec2							visLevel"))
            continue;
        ++found;
        QString why;
        CHECK(!smoothShaftSource(text, 45, 100, 35, &why).isEmpty());
        if (!why.isEmpty())
            std::fprintf(stderr, "  %s\n", qPrintable(why));
    }
    CHECK(found == 1);
    CHECK(wispsFound == 1);
    CHECK(gathersFound == 1);
    CHECK(halosFound[0] == 1 && halosFound[1] == 1 && halosFound[2] == 1);
}

// --- the volumetric cloud noise, built on first read (guards.h) ---------------------------------------------
namespace noisetest {
// A stand-in image: Ready at 0x100 with the pinned site, a CreateCloudNoise at 0x400 that stamps 0x77 into
// +0x640 and counts its runs at +0x700, a CreateBlueNoise at 0x480 that returns, the three readers at
// 0x600/0x700/0x800 (each: the pinned call bytes, the pinned read, ret), and small harnesses from 0x1000 that
// call into them with the object in the right register, the way the game reaches them.
constexpr CloudNoiseLayout kL = {0x100, 0x140, 0x400, 0x480, 0x600, 0x640, 0x700, 0x740, 0x800, 0x840,
                                 "ff9090000000", "e856f6feff", "e8d65dfeff"};
const int kSizes[6] = {0x100, 0x40, 0x10, 0x80, 0x80, 0x80};
constexpr int kImage = 0x2000;
enum Harness { HReady = 0x1000, HSetCommon = 0x1040, HNebula = 0x1080, HWormhole = 0x10c0 };

static void put(quint8* mem, quint32 at, const QByteArray& b) { std::memcpy(mem + at, b.constData(), size_t(b.size())); }
static void harness(quint8* mem, quint32 at, const char* pre, quint32 target, const char* post)
{
    QByteArray h = QByteArray::fromHex(pre);
    h.append(char(0xe8));
    const qint32 r = qint32(qint64(target) - qint64(at + quint32(h.size()) + 4));
    h.append(reinterpret_cast<const char*>(&r), 4);
    h.append(QByteArray::fromHex(post));
    put(mem, at, h);
}
static quint8* image()
{
    auto* mem = static_cast<quint8*>(VirtualAlloc(nullptr, kImage, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    if (!mem)
        return nullptr;
    std::memset(mem, 0xcc, kImage);
    std::memset(mem + kL.readyRva, 0x90, size_t(kSizes[0]));
    const QByteArray site = cloudNoiseReadySite(kL, kL.createNoiseRva);
    put(mem, kL.readyCallRva - kCloudNoiseReadyBefore, site);
    mem[kL.readyCallRva - kCloudNoiseReadyBefore + kCloudNoiseReadySiteSize] = 0xc3;
    // inc dword [rcx+0x700]; mov dword [rcx+0x640],0x77; ret; then the +0x640 mark (never run)
    put(mem, kL.createNoiseRva, QByteArray::fromHex("ff8100070000" "c7814006000077000000" "c3") + cloudNoiseCreateMark());
    mem[kL.createBlueRva] = 0xc3;
    const int fs[3] = {kSizes[3], kSizes[4], kSizes[5]};
    const QVector<CloudNoiseRead> reads = cloudNoiseReads(kL);
    for (int i = 0; i < 3; ++i) {
        std::memset(mem + reads[i].funcRva, 0x90, size_t(fs[i]));
        put(mem, reads[i].siteRva - quint32(reads[i].before.size()), reads[i].before);
        put(mem, reads[i].siteRva, reads[i].original);
        mem[reads[i].siteRva + quint32(reads[i].original.size())] = 0xc3;
    }
    // Ready from its `mov rcx,rbx` before the call: push rbx; mov rbx,rcx; sub rsp,0x20; call; add rsp,0x20; pop rbx
    harness(mem, HReady, "534889cb4883ec20", kL.readyCallRva - 3, "4883c4205bc3");
    // push rsi; push r13; push rbx; mov rsi,rcx; ...; mov eax,r13d; pop rbx; pop r13; pop rsi
    harness(mem, HSetCommon, "56415553" "4889ce4883ec20", kL.setCommonSiteRva, "4883c420" "4489e8" "5b415d5ec3");
    // push r12; push rbx; push rbp; mov r12,rcx; ...; pop rbp; pop rbx; pop r12
    harness(mem, HNebula, "41545355" "4989cc4883ec20", kL.nebulaSiteRva, "4883c420" "5d5b415cc3");
    // push rbx; push r14; push rbp; mov rbx,rcx; ...; mov eax,r14d; pop rbp; pop r14; pop rbx
    harness(mem, HWormhole, "53415655" "4889cb4883ec20", kL.wormholeSiteRva, "4883c420" "4489f0" "5d415e5bc3");
    return mem;
}
static quint32 run(quint8* mem, Harness h, quint8* obj)
{
    return reinterpret_cast<quint32 (*)(void*)>(mem + h)(obj);
}
struct Obj
{
    alignas(16) quint8 b[0x900] = {};
    quint32 noise() const { quint32 v; std::memcpy(&v, b + 0x640, 4); return v; }
    quint32 builds() const { quint32 v; std::memcpy(&v, b + 0x700, 4); return v; }
    void gate(quint32 g) { std::memcpy(b + 0x648, &g, 4); }
};
// Stand-ins for the three GL calls: the 3D binding reads 0x1234, the unpack alignment 8.
static int g_gets = 0, g_binds = 0, g_stores = 0;
static unsigned g_bindTarget = 0, g_bindName = 0, g_storeName = 0;
static int g_storeValue = 0;
static void fakeGet(unsigned pname, int* v) { ++g_gets; *v = pname == 0x806a ? 0x1234 : pname == 0x0cf5 ? 8 : -1; }
static void fakeBind(unsigned target, unsigned name) { ++g_binds; g_bindTarget = target; g_bindName = name; }
static void fakeStore(unsigned pname, int v) { ++g_stores; g_storeName = pname; g_storeValue = v; }
static CloudNoiseGl fakeGl()
{
    CloudNoiseGl gl;
    gl.getIntegerv = fakeGet;
    gl.bindTexture = fakeBind;
    gl.pixelStorei = fakeStore;
    return gl;
}
static int g_writes = 0, g_failAt = 0, g_undoFailFrom = 0;
static bool countedWrite(quintptr at, const QByteArray& expect, const QByteArray& bytes, QString* why)
{
    ++g_writes;
    if (g_writes == g_failAt || (g_undoFailFrom && g_writes >= g_undoFailFrom)) {
        *why = QStringLiteral("couldn't make the code writable");
        return false;
    }
    return codepatch::writeChecked(at, expect, bytes, why);
}
} // namespace noisetest

static void testCloudNoiseSkip()
{
    using namespace noisetest;
    // The live bytes, read from the live exe (md5 054f2be7...): Ready from 0x14195aef4 (42 bytes), and the three
    // reads with the call before each (0x14195eae6, 0x1419656b5, 0x14196ef35).
    const CloudNoiseLayout& c207 = build207().cloudNoise;
    CHECK(cloudNoiseReadySite(c207, c207.createNoiseRva) ==
          QByteArray::fromHex("488b8328010000488d9348060000b901000000488b4050ff50184889d9e87aafffff4889d9e822e8ffff"));
    const QVector<CloudNoiseRead> live = cloudNoiseReads(c207);
    CHECK(live.size() == 3);
    CHECK(live[0].before + live[0].original == QByteArray::fromHex("ff9090000000488b8628010000b9cc840000448bae40060000"));
    CHECK(live[1].before + live[1].original == QByteArray::fromHex("e856f6feff418b842440060000"));
    CHECK(live[2].before + live[2].original == QByteArray::fromHex("e8d65dfeff488b8328010000448bb340060000"));
    for (const CloudNoiseRead& r : live)
        CHECK(r.original.size() >= 5 && r.original.right(4) == QByteArray::fromHex("40060000"));

    quint8* mem = image();
    CHECK(mem != nullptr);
    if (!mem)
        return;
    const quintptr base = reinterpret_cast<quintptr>(mem);

    // Unpatched, the stand-ins behave as the game: Ready builds the noise, every read sees it.
    {
        Obj o;
        o.gate(0x55);
        run(mem, HReady, o.b);
        CHECK(o.noise() == 0x77 && o.builds() == 1);
        CHECK(run(mem, HSetCommon, o.b) == 0x77 && run(mem, HNebula, o.b) == 0x77 && run(mem, HWormhole, o.b) == 0x77);
        Obj fresh;
        CHECK(run(mem, HSetCommon, fresh.b) == 0 && run(mem, HNebula, fresh.b) == 0 && fresh.builds() == 0);
    }

    // Refusals leave the image untouched.
    auto refuse = [&](const char* what, const QString& wants, auto&& damage, const int* sizes = kSizes,
                      CloudNoiseGl gl = fakeGl()) {
        quint8* m = image();
        damage(m);
        const QByteArray snap(reinterpret_cast<const char*>(m), kImage);
        GuardState s;
        const bool ok = installCloudNoiseSkip(reinterpret_cast<quintptr>(m), kL, sizes, gl, &s);
        const bool same = std::memcmp(m, snap.constData(), kImage) == 0;
        if (!(!ok && !s.installed && same && s.why.contains(wants))) {
            std::printf("  (refusal case: %s -> %s)\n", what, qPrintable(s.why));
            CHECK(false);
        } else {
            CHECK(true);
        }
        VirtualFree(m, 0, MEM_RELEASE);
    };
    refuse("ready byte", "pinned", [](quint8* m) { m[kL.readyCallRva - 20] ^= 1; });
    refuse("ready operand", "pinned", [](quint8* m) { m[kL.readyCallRva + 1] ^= 1; });
    refuse("blue operand", "pinned", [](quint8* m) { m[kL.readyCallRva + 9] ^= 1; });
    refuse("two calls", "2 times", [](quint8* m) {
        const quint32 at = kL.readyRva + 0x10;
        m[at] = 0xe8;
        const qint32 r = qint32(qint64(kL.createNoiseRva) - qint64(at + 5));
        std::memcpy(m + at + 1, &r, 4);
    });
    refuse("no mark", "+0x640", [](quint8* m) { m[kL.createNoiseRva + 17 + 3] ^= 1; });
    refuse("two marks", "+0x640", [](quint8* m) { put(m, kL.createNoiseRva + 0x20, cloudNoiseCreateMark()); });
    refuse("SetCommon read", "SetCommon", [](quint8* m) { m[kL.setCommonSiteRva + 16] ^= 1; });
    refuse("SetCommon call", "SetCommon", [](quint8* m) { m[kL.setCommonSiteRva - 2] ^= 1; });
    refuse("nebula read", "DrawNebulaFog", [](quint8* m) { m[kL.nebulaSiteRva + 3] ^= 1; });
    refuse("wormhole read", "DrawWormhole", [](quint8* m) { m[kL.wormholeSiteRva + 9] ^= 1; });
    refuse("wormhole call", "DrawWormhole", [](quint8* m) { m[kL.wormholeSiteRva - 5] ^= 1; });
    refuse("nebula twice", "2 times", [](quint8* m) { put(m, kL.nebulaRva + 0x10, cloudNoiseReads(kL)[1].original); });
    static const int zero[6] = {0x100, 0x40, 0x10, 0, 0x80, 0x80};
    refuse("zero size", "size", [](quint8*) {}, zero);
    static const int shortWorm[6] = {0x100, 0x40, 0x10, 0x80, 0x80, 0x44};
    refuse("short function", "inside DrawWormhole", [](quint8*) {}, shortWorm);
    refuse("no GL", "opengl32", [](quint8*) {}, kSizes, CloudNoiseGl());

    // A write fails: the first, or Ready's (the 4th) after the reads went in. Either way nothing is left changed.
    for (int failAt : {1, 4}) {
        quint8* m = image();
        const QByteArray snap(reinterpret_cast<const char*>(m), kImage);
        g_writes = 0;
        g_failAt = failAt;
        g_undoFailFrom = 0;
        GuardState s;
        CHECK(!installCloudNoiseSkip(reinterpret_cast<quintptr>(m), kL, kSizes, fakeGl(), &s, countedWrite));
        CHECK(!s.installed && s.why.contains("writable") && std::memcmp(m, snap.constData(), kImage) == 0);
        VirtualFree(m, 0, MEM_RELEASE);
    }
    {
        // Ready's write fails and so do the undos: installed, saying it is partial (the reads alone are harmless).
        quint8* m = image();
        g_writes = 0;
        g_failAt = 0;
        g_undoFailFrom = 4;
        GuardState s;
        CHECK(installCloudNoiseSkip(reinterpret_cast<quintptr>(m), kL, kSizes, fakeGl(), &s, countedWrite));
        CHECK(s.installed && s.why.contains("partially"));
        g_undoFailFrom = 0;
        // The reads still behave: Ready builds the noise as shipped, the reads see it.
        Obj o;
        o.gate(9);
        run(m, HReady, o.b);
        CHECK(o.noise() == 0x77 && run(m, HSetCommon, o.b) == 0x77 && o.builds() == 1);
    }

    // Installed.
    const QByteArray before(reinterpret_cast<const char*>(mem), kImage);
    GuardState g;
    g.name = "skipCloudNoise";
    CHECK(installCloudNoiseSkip(base, kL, kSizes, fakeGl(), &g));
    CHECK(g.installed && g.why.isEmpty() && g.fired == cloudnoise::skippedCounter());
    // Only Ready's operand and the three reads changed; each read is now a call and nops.
    auto changedOnly = [&](quint32 from, quint32 to) {
        return std::memcmp(mem + from, before.constData() + from, to - from) == 0;
    };
    CHECK(changedOnly(0, kL.readyCallRva + 1) && changedOnly(kL.readyCallRva + 5, kL.setCommonSiteRva));
    CHECK(changedOnly(kL.setCommonSiteRva + 19, kL.nebulaSiteRva) && changedOnly(kL.nebulaSiteRva + 8, kL.wormholeSiteRva));
    CHECK(changedOnly(kL.wormholeSiteRva + 14, kImage));
    for (const CloudNoiseRead& r : cloudNoiseReads(kL)) {
        CHECK(mem[r.siteRva] == 0xe8);
        const QByteArray tail(reinterpret_cast<const char*>(mem) + r.siteRva + 5, r.original.size() - 5);
        CHECK(!tail.contains(char(0xcc)) && tail != r.original.mid(5));
    }
    const long skipped0 = *cloudnoise::skippedCounter(), built0 = *cloudnoise::builtCounter();

    // The game's case with the clouds off: Ready runs, the noise isn't built, and nothing reads it.
    Obj o1;
    o1.gate(0x55);
    run(mem, HReady, o1.b);
    CHECK(o1.noise() == 0 && o1.builds() == 0 && *cloudnoise::skippedCounter() == skipped0 + 1);
    // A pass reads it: built once, then and there, with the GL state put back; the read sees it.
    g_gets = g_binds = g_stores = 0;
    CHECK(run(mem, HSetCommon, o1.b) == 0x77);
    CHECK(o1.builds() == 1 && *cloudnoise::builtCounter() == built0 + 1);
    CHECK(g_gets == 2 && g_binds == 1 && g_bindTarget == 0x806f && g_bindName == 0x1234);
    CHECK(g_stores == 1 && g_storeName == 0x0cf5 && g_storeValue == 8);
    CHECK(run(mem, HNebula, o1.b) == 0x77 && run(mem, HWormhole, o1.b) == 0x77 && run(mem, HSetCommon, o1.b) == 0x77);
    CHECK(o1.builds() == 1 && g_gets == 2);
    // The other two reads build it too, when they are first.
    Obj o5, o6;
    o5.gate(0x501);
    o6.gate(0x601);
    run(mem, HReady, o5.b);
    run(mem, HReady, o6.b);
    CHECK(run(mem, HNebula, o5.b) == 0x77 && o5.builds() == 1);
    CHECK(run(mem, HWormhole, o6.b) == 0x77 && o6.builds() == 1);

    // An object whose Ready never reached the noise reads 0, as in the unpatched game, and nothing is built.
    Obj o2;
    CHECK(run(mem, HSetCommon, o2.b) == 0 && run(mem, HNebula, o2.b) == 0 && run(mem, HWormhole, o2.b) == 0);
    CHECK(o2.builds() == 0);

    // A new object at a freed one's address: the old one's debt isn't paid to it.
    Obj o3;
    o3.gate(0x66);
    run(mem, HReady, o3.b);
    o3.gate(0); // "destroyed, and a new one constructed here": +0x648 is 0 until its own Ready
    CHECK(run(mem, HWormhole, o3.b) == 0 && o3.builds() == 0);
    o3.gate(0x67);
    run(mem, HReady, o3.b); // its own Ready reaches the noise
    CHECK(run(mem, HNebula, o3.b) == 0x77 && o3.builds() == 1);
    // ... and the same when the new object's Ready got as far as a different +0x648 name but no further.
    Obj o7;
    o7.gate(0x70);
    run(mem, HReady, o7.b);
    o7.gate(0x71);
    CHECK(run(mem, HSetCommon, o7.b) == 0 && o7.builds() == 0);

    // No +0x648 name at Ready (the object can't be told apart later): built at once, as shipped.
    Obj o4;
    const long skipped1 = *cloudnoise::skippedCounter();
    run(mem, HReady, o4.b);
    CHECK(o4.noise() == 0x77 && o4.builds() == 1 && *cloudnoise::skippedCounter() == skipped1);

    // The list of owed objects is full: the next one is built at once, as shipped; the others when read.
    std::vector<Obj> many(9);
    for (size_t i = 0; i < many.size(); ++i) {
        many[i].gate(0x1000 + quint32(i));
        run(mem, HReady, many[i].b);
    }
    for (size_t i = 0; i < 8; ++i)
        CHECK(many[i].noise() == 0 && many[i].builds() == 0);
    CHECK(many[8].noise() == 0x77 && many[8].builds() == 1);
    for (size_t i = 0; i < 8; ++i)
        CHECK(run(mem, HSetCommon, many[i].b) == 0x77 && many[i].builds() == 1);

    // The reads' slow paths carry unwind data (a frame on rbp), the fast paths are leaves.
    {
        qint32 r;
        std::memcpy(&r, mem + kL.setCommonSiteRva + 1, 4);
        const quintptr fast = base + kL.setCommonSiteRva + 5 + quintptr(qint64(r));
        const quintptr slow = fast + 7 + 6 + 19 + 1;
        DWORD64 imageBase = 0;
        const RUNTIME_FUNCTION* rf = RtlLookupFunctionEntry(DWORD64(slow + 2), &imageBase, nullptr);
        CHECK(rf != nullptr && rf && imageBase + rf->BeginAddress == slow);
        CHECK(RtlLookupFunctionEntry(DWORD64(fast), &imageBase, nullptr) == nullptr);
    }

    // A second install finds the patched bytes and writes nothing.
    GuardState again;
    CHECK(!installCloudNoiseSkip(base, kL, kSizes, fakeGl(), &again) && again.why.contains("pinned"));

    // opengl32.dll has the three functions the hook uses.
    const CloudNoiseGl real = openGl32Functions();
    CHECK(real.getIntegerv && real.bindTexture && real.pixelStorei);

    // The options switch: on by default, off by options.json, written back by toJson.
    QString note;
    CHECK(parseOptions("{}", &note).skipCloudNoise);
    CHECK(!parseOptions(R"({"skipCloudNoise": false})", &note).skipCloudNoise);
    parseOptions(R"({"skipCloudNoise": 0})", &note);
    CHECK(note.contains("skipCloudNoise"));
    CHECK(HookOptions().toJson().value("skipCloudNoise") == true);
}

// The same checks on the installed client, read from its file: the six symbols, Ready's bytes, the three reads,
// the +0x640 mark, and that Ready is CreateCloudNoise's only caller.
static void testCloudNoiseSkipOnInstalledClient()
{
    const QString dir = QString::fromLocal8Bit(qgetenv("CLIENT_DIR"));
    QFile f(QDir(dir).filePath(QStringLiteral("OpenShores.exe")));
    if (dir.isEmpty() || !f.open(QIODevice::ReadOnly)) {
        std::printf("skipped: installed-client skipCloudNoise check (CLIENT_DIR has no OpenShores.exe)\n");
        return;
    }
    const QByteArray file = f.readAll();
    CoffSymbols syms;
    QString err;
    if (!syms.load(file, &err)) {
        std::printf("skipped: installed-client skipCloudNoise check (%s)\n", qPrintable(err));
        return;
    }
    const KnownBuild* kb = installedKnownBuild(file, syms, "skipCloudNoise");
    if (!kb)
        return;
    const CloudNoiseLayout& l = kb->cloudNoise;
    if (!l.readyRva) {
        std::printf("skipped: skipCloudNoise isn't ported to this build\n");
        return;
    }
    const char* names[6] = {"_ZN11AuVolClouds5ReadyEv", "_ZN11AuVolClouds16CreateCloudNoiseEv",
                            "_ZN11AuVolClouds15CreateBlueNoiseEv",
                            "_ZN11AuVolClouds9SetCommonER14AuGLSLVolCloudRK15AuVolCloudWorld",
                            "_ZN11AuVolClouds13DrawNebulaFogERK11AuVolNebFogRK11AuMatrix4x4S5_",
                            "_ZN11AuVolClouds12DrawWormholeERK13AuVolWormholejRK11AuMatrix4x4S5_"};
    const quint32 want[6] = {l.readyRva, l.createNoiseRva, l.createBlueRva, l.setCommonRva, l.nebulaRva, l.wormholeRva};
    bool where = true;
    for (int i = 0; i < 6; ++i)
        where = where && syms.rva(names[i]) == want[i];
    CHECK(where);
    if (!where)
        return;
    auto u16 = [&](int at) { quint16 v; std::memcpy(&v, file.constData() + at, 2); return v; };
    auto u32 = [&](int at) { quint32 v; std::memcpy(&v, file.constData() + at, 4); return v; };
    const int pe = int(u32(0x3c));
    const int nSec = u16(pe + 6);
    const int sec0 = pe + 24 + u16(pe + 20);
    auto fileOff = [&](quint32 rva) -> int {
        for (int i = 0; i < nSec; ++i) {
            const int s = sec0 + i * 40;
            const quint32 va = u32(s + 12), raw = u32(s + 20), rawSize = u32(s + 16);
            if (rva >= va && rva < va + rawSize)
                return int(raw + (rva - va));
        }
        return -1;
    };
    auto fn = [&](int i) { return file.mid(fileOff(want[i]), int(syms.functionEnd(want[i]) - want[i])); };
    CHECK(file.mid(fileOff(l.readyCallRva - kCloudNoiseReadyBefore), kCloudNoiseReadySiteSize) ==
          cloudNoiseReadySite(l, l.createNoiseRva));
    CHECK(countBytes(fn(1), cloudNoiseCreateMark()) == 1);
    const QVector<CloudNoiseRead> reads = cloudNoiseReads(l);
    for (int i = 0; i < 3; ++i) {
        const CloudNoiseRead& r = reads[i];
        CHECK(r.funcRva == want[3 + i]);
        CHECK(file.mid(fileOff(r.siteRva) - r.before.size(), r.before.size() + r.original.size()) == r.before + r.original);
        CHECK(countBytes(fn(3 + i), r.original) == 1);
    }
    // CreateCloudNoise is called from exactly one place in the whole .text: Ready's call.
    int calls = 0;
    const quint32 textVa = u32(sec0 + 12), textRaw = u32(sec0 + 20), textSize = u32(sec0 + 16);
    for (quint32 i = 0; i + 5 <= textSize; ++i) {
        if (quint8(file.at(int(textRaw + i))) != 0xe8)
            continue;
        qint32 r;
        std::memcpy(&r, file.constData() + textRaw + i + 1, 4);
        if (qint64(textVa) + i + 5 + r == qint64(l.createNoiseRva))
            ++calls;
    }
    CHECK(calls == 1);
}

static void testKeepOnlineDecision()
{
    // Only single player (run modes 5 and 6), only in the background, only in a designer.
    CHECK(shouldKeepOnline(6, false, true));
    CHECK(shouldKeepOnline(5, false, true));
    CHECK(!shouldKeepOnline(6, true, true));   // active: the view paints and AuModel keeps it online
    CHECK(!shouldKeepOnline(6, false, false)); // not in a designer: nothing to protect
    CHECK(!shouldKeepOnline(0, false, true));  // online: the server keeps you online, the hook stays out
    CHECK(!shouldKeepOnline(2, false, true));
    CHECK(kKeepOnlineIntervalMs < 30000 / 3);  // several refreshes inside the game's 30 s
    // Review minor 2: AuModel::run stamps nothing while the controlled atom exists and isn't Normal (0).
    CHECK(!controlBlocksKeepOnline(false, 0));
    CHECK(!controlBlocksKeepOnline(false, 3)); // no controlled atom: the state is never read
    CHECK(!controlBlocksKeepOnline(true, 0));
    CHECK(controlBlocksKeepOnline(true, 1));
    CHECK(controlBlocksKeepOnline(true, 4));
}

// The keepDesignerOnline check, replayed on a function body built here. No bytes of the client are stored in the
// repo: the buffer has the structure the check reads (one SyncAtomCount call and `cmp eax,0x63`, one SetOnLine
// call with the time stored at rsp+0x98, two ParentControlAtom calls of which only the first is followed by the
// pinned control-state test with an in-function jump), with filler around them. The real function is checked
// by testKeepOnlineCheckOnInstalledClient when a client is installed.
namespace keepOnlineSynth {
constexpr quint32 kRunRva = 0x610bf0;
constexpr quint32 kSyncRva = 0x605900;
constexpr quint32 kSetOnLineRva = 0xa83d50;
constexpr quint32 kParentRva = 0xa8e890;

struct Built
{
    QByteArray code;
    int siteA = 0; // the stamp-gate call (pinned tail)
    int siteB = 0; // the online-branch call (eax, je)
    int syncAt = 0;
};

static void filler(QByteArray& c, int n)
{
    for (int i = 0; i < n; ++i)
        c.append(char(i % 3 == 0 ? 0x90 : (i % 3 == 1 ? 0x31 : 0xc0))); // no 0xe8 in the filler
}

static void callTo(QByteArray& c, quint32 callee)
{
    const qint32 rel = qint32(qint64(callee) - (qint64(kRunRva) + c.size() + 5));
    c.append(char(0xe8));
    c.append(reinterpret_cast<const char*>(&rel), 4);
}

static Built build()
{
    Built b;
    QByteArray& c = b.code;
    filler(c, 40);
    b.syncAt = c.size();
    callTo(c, kSyncRva);
    c.append(QByteArray::fromHex("83f863"));
    filler(c, 300);
    callTo(c, kSetOnLineRva);
    filler(c, 60);
    c.append(QByteArray::fromHex("4889842498000000"));
    filler(c, 500);
    b.siteA = c.size();
    callTo(c, kParentRva);
    c.append(QByteArray::fromHex("4889442460" "4885c0" "740b" "8b501c" "85d2" "0f85"));
    const qint32 rel = 0x200; // lands inside the body
    c.append(reinterpret_cast<const char*>(&rel), 4);
    filler(c, 1500);
    b.siteB = c.size();
    callTo(c, kParentRva);
    c.append(QByteArray::fromHex("8b401c" "85c0" "0f84"));
    const qint32 rel2 = -0x100;
    c.append(reinterpret_cast<const char*>(&rel2), 4);
    filler(c, 400);
    c.append(char(0xc3));
    return b;
}
} // namespace keepOnlineSynth

static void testKeepOnlineCheckOnBuiltCode()
{
    using namespace keepOnlineSynth;
    const Built built = build();
    const QByteArray code = built.code;
    CHECK(countCallsTo(code, kRunRva, kParentRva) == 2); // the shape that broke round 4's exactly-one pin

    // The pinned tail: `mov [rsp+0x60],rax; test rax,rax; je +0x0b; mov edx,[rax+0x1c]; test edx,edx; jne`.
    const QByteArray tail = QByteArray::fromHex("4889442460" "4885c0" "740b" "8b501c" "85d2" "0f85");
    const QVector<int> sites = callSitesFollowedBy(code, kRunRva, kParentRva, tail);
    CHECK(sites.size() == 1 && sites.value(0) == built.siteA);

    QString why;
    CHECK(checkModelRunForKeepOnline(code, kRunRva, kSyncRva, kSetOnLineRva, kParentRva, &why));
    CHECK(why.isEmpty());

    // Refusals. The control state test changed (edx -> eax: the :162 shape at the :93 site).
    QByteArray bad = code;
    bad[built.siteA + 5 + 10 + 1] = char(0x40); // mov edx,[rax+0x1c] -> mov eax,[rax+0x1c]
    CHECK(!checkModelRunForKeepOnline(bad, kRunRva, kSyncRva, kSetOnLineRva, kParentRva, &why));
    CHECK(why.contains("ParentControlAtom"));
    // The jne's target outside the function.
    bad = code;
    const qint32 away = 0x100000;
    std::memcpy(bad.data() + built.siteA + 5 + 17, &away, 4);
    CHECK(!checkModelRunForKeepOnline(bad, kRunRva, kSyncRva, kSetOnLineRva, kParentRva, &why));
    CHECK(why.contains("ParentControlAtom"));
    // A second matching site (the :162 call given the :93 tail) is refused too: the site must be unique.
    bad = code;
    bad.replace(built.siteB + 5, tail.size() + 4, code.mid(built.siteA + 5, tail.size() + 4));
    CHECK(callSitesFollowedBy(bad, kRunRva, kParentRva, tail).size() == 2);
    CHECK(!checkModelRunForKeepOnline(bad, kRunRva, kSyncRva, kSetOnLineRva, kParentRva, &why));
    // No matching site at all.
    bad = code;
    bad[built.siteA + 5] = char(0x90);
    CHECK(!checkModelRunForKeepOnline(bad, kRunRva, kSyncRva, kSetOnLineRva, kParentRva, &why));
    // The other facts: the SyncAtomCount gate, the SetOnLine call and its time slot.
    bad = code;
    bad.replace(bad.indexOf(QByteArray::fromHex("83f863")), 3, QByteArray::fromHex("83f864"));
    CHECK(!checkModelRunForKeepOnline(bad, kRunRva, kSyncRva, kSetOnLineRva, kParentRva, &why));
    CHECK(why.contains("SyncAtomCount"));
    CHECK(!checkModelRunForKeepOnline(code, kRunRva, kSyncRva, kSetOnLineRva + 1, kParentRva, &why));
    CHECK(why.contains("SetOnLine"));
    bad = code;
    bad.replace(bad.indexOf(QByteArray::fromHex("4889842498000000")), 8, QByteArray::fromHex("4889842490000000"));
    CHECK(!checkModelRunForKeepOnline(bad, kRunRva, kSyncRva, kSetOnLineRva, kParentRva, &why));
    CHECK(why.contains("SetOnLine"));
    // A second SyncAtomCount call is refused (the count is exact).
    bad = code;
    bad.replace(10, 5, code.mid(built.syncAt, 5)); // same relative target needs the same rel: fix it up below
    {
        const qint32 rel = qint32(qint64(kSyncRva) - (qint64(kRunRva) + 10 + 5));
        std::memcpy(bad.data() + 11, &rel, 4);
    }
    CHECK(countCallsTo(bad, kRunRva, kSyncRva) == 2);
    CHECK(!checkModelRunForKeepOnline(bad, kRunRva, kSyncRva, kSetOnLineRva, kParentRva, &why));
    // Another build (code moved by one byte): every call lands elsewhere.
    CHECK(!checkModelRunForKeepOnline(code, kRunRva + 1, kSyncRva, kSetOnLineRva, kParentRva, &why));
    CHECK(!checkModelRunForKeepOnline(QByteArray(), kRunRva, kSyncRva, kSetOnLineRva, kParentRva, &why));
}

// Opt-in: the same check on AuModel::run in the installed client, read at run time (nothing is stored).
// Runs when CLIENT_DIR names a folder holding OpenShores.exe; otherwise it says it skipped.
static void testKeepOnlineCheckOnInstalledClient()
{
    const QString dir = QString::fromLocal8Bit(qgetenv("CLIENT_DIR"));
    QFile f(QDir(dir).filePath(QStringLiteral("OpenShores.exe")));
    if (dir.isEmpty() || !f.open(QIODevice::ReadOnly)) {
        std::printf("skipped: installed-client keepDesignerOnline check (CLIENT_DIR has no OpenShores.exe)\n");
        return;
    }
    const QByteArray file = f.readAll();
    CoffSymbols syms;
    QString err;
    if (!syms.load(file, &err)) {
        std::printf("skipped: installed-client keepDesignerOnline check (%s)\n", qPrintable(err));
        return;
    }
    const quint32 run = syms.rva("_ZN7AuModel3runEv");
    const quint32 sync = syms.rva("_ZNK14AuClientGlobal13SyncAtomCountEv");
    const quint32 setOnLine = syms.rva("_ZN8DaPerson9SetOnLineEN5AuDef7ACCOUNTEjRK6AuTime");
    const quint32 parent = syms.rva("_ZNK8DaPerson17ParentControlAtomEv");
    if (!run || !sync || !setOnLine || !parent) {
        std::printf("skipped: installed-client keepDesignerOnline check (symbols not in this build)\n");
        return;
    }
    const quint32 end = syms.functionEnd(run);
    // RVA -> file offset through the section table.
    auto u16 = [&](int at) { quint16 v; std::memcpy(&v, file.constData() + at, 2); return v; };
    auto u32 = [&](int at) { quint32 v; std::memcpy(&v, file.constData() + at, 4); return v; };
    const int pe = int(u32(0x3c));
    const int nSec = u16(pe + 6);
    const int sec0 = pe + 24 + u16(pe + 20);
    qint64 off = -1;
    for (int i = 0; i < nSec; ++i) {
        const int s = sec0 + i * 40;
        const quint32 va = u32(s + 12), raw = u32(s + 20), rawSize = u32(s + 16);
        if (run >= va && run < va + rawSize) {
            off = qint64(raw) + (run - va);
            break;
        }
    }
    const bool sized = off >= 0 && end > run && end - run <= 0x10000 && off + (end - run) <= file.size();
    CHECK(sized);
    if (!sized)
        return;
    const QByteArray code = file.mid(int(off), int(end - run));
    QString why;
    CHECK(checkModelRunForKeepOnline(code, run, sync, setOnLine, parent, &why));
    CHECK(why.isEmpty());
}

namespace designerexittest {
static void* s_lastExited = nullptr;
static int s_exitCalls = 0;
static void fakeExit(void* person)
{
    s_lastExited = person;
    ++s_exitCalls;
}

static quint8* makeImage(quint32* tockRva, int* tockSize, quint32* exitRva, quint32* callRva)
{
    auto* mem = static_cast<quint8*>(VirtualAlloc(nullptr, 0x2000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!mem)
        return nullptr;
    std::memset(mem, 0xcc, 0x2000);
    // Stub at 0x100: jmp [rip+0]; dq &fakeExit (rcx = person).
    *exitRva = 0x100;
    const QByteArray jmp = QByteArray::fromHex("ff2500000000");
    std::memcpy(mem + *exitRva, jmp.constData(), size_t(jmp.size()));
    const quint64 fn = quint64(reinterpret_cast<quintptr>(&fakeExit));
    std::memcpy(mem + *exitRva + 6, &fn, 8);

    // Stand-in DaPerson::Tock at 0x200: sub rsp, 0x28; call 0x100; add rsp, 0x28; ret.
    *tockRva = 0x200;
    *tockSize = 0x40;
    quint8* t = mem + *tockRva;
    t[0] = 0x48; t[1] = 0x83; t[2] = 0xec; t[3] = 0x28; // sub rsp, 0x28
    *callRva = *tockRva + 4;
    t[4] = 0xe8;
    const qint32 rel = qint32(qint64(*exitRva) - qint64(*callRva + 5));
    std::memcpy(t + 5, &rel, 4);
    t[9] = 0x48; t[10] = 0x83; t[11] = 0xc4; t[12] = 0x28; // add rsp, 0x28
    t[13] = 0xc3;                                           // ret
    return mem;
}
} // namespace designerexittest

static void testDesignerExitGate()
{
    // Single-user modes only (5 Solitaire, 6 Designer).
    for (int rs = -1; rs <= 8; ++rs)
        CHECK(designerExitBlocked(rs) == (rs == 5 || rs == 6));

    // longFrameSampler watches only the 3D world/designer view, never dialog preview QOpenGLWidgets.
    CHECK(isSamplerViewClass("AuDesignerView"));
    CHECK(isSamplerViewClass("AuClientView"));
    CHECK(!isSamplerViewClass("AuBodyRenderWidget"));
    CHECK(!isSamplerViewClass("AuDNAView"));
    CHECK(!isSamplerViewClass("AuItemView"));
    CHECK(!isSamplerViewClass("AuStarMapGL"));
    CHECK(!isSamplerViewClass("AuContrailSample"));
    CHECK(!isSamplerViewClass(""));
    CHECK(!isSamplerViewClass(nullptr));

    using namespace designerexittest;
    volatile int runState = 6;

    // Refusals: write nothing and leave the gate off.
    auto refuses = [&](const char* wants, auto&& setup, bool nullRunState = false) {
        quint32 tockRva = 0, exitRva = 0, callRva = 0;
        int tockSize = 0;
        quint8* mem = makeImage(&tockRva, &tockSize, &exitRva, &callRva);
        CHECK(mem != nullptr);
        if (!mem)
            return;
        DesignerExitTarget target{tockRva, tockSize, exitRva};
        setup(mem, &target, callRva);
        const QByteArray before(reinterpret_cast<const char*>(mem), 0x2000);
        GuardState g;
        CHECK(!installDesignerExitGate(quintptr(mem), target, nullRunState ? nullptr : &runState, &g) && !g.installed);
        CHECK(g.why.contains(QLatin1String(wants)));
        CHECK(QByteArray(reinterpret_cast<const char*>(mem), 0x2000) == before);
        CHECK(!designerExit::live());
        VirtualFree(mem, 0, MEM_RELEASE);
    };
    refuses("isn't valid", [](quint8*, DesignerExitTarget* t, quint32) { t->tockRva = 0; });
    refuses("isn't valid", [](quint8*, DesignerExitTarget* t, quint32) { t->exitRva = 0; });
    refuses("isn't valid", [](quint8*, DesignerExitTarget* t, quint32) { t->tockSize = 0; });
    refuses("run state", [](quint8*, DesignerExitTarget*, quint32) {}, true);
    refuses("0 call(s) and 0 jmp(s)", [](quint8* m, DesignerExitTarget*, quint32 callRva) { m[callRva] = 0x90; });
    refuses("0 call(s) and 1 jmp(s)", [](quint8* m, DesignerExitTarget*, quint32 callRva) { m[callRva] = 0xe9; });
    refuses("2 call(s) and 0 jmp(s)", [](quint8* m, DesignerExitTarget* t, quint32) {
        const quint32 second = t->tockRva + 0x20;
        m[second] = 0xe8;
        const qint32 rel = qint32(qint64(t->exitRva) - qint64(second + 5));
        std::memcpy(m + second + 1, &rel, 4);
    });

    // Write failure: leaves original bytes and gate off.
    {
        quint32 tockRva = 0, exitRva = 0, callRva = 0;
        int tockSize = 0;
        quint8* mem = makeImage(&tockRva, &tockSize, &exitRva, &callRva);
        CHECK(mem != nullptr);
        if (mem) {
            const QByteArray before(reinterpret_cast<const char*>(mem), 0x2000);
            GuardState g;
            auto failWrite = [](quintptr, const QByteArray&, const QByteArray&, QString* why) {
                *why = QStringLiteral("simulated write failure");
                return false;
            };
            CHECK(!installDesignerExitGate(quintptr(mem), {tockRva, tockSize, exitRva}, &runState, &g, failWrite));
            CHECK(!g.installed && g.why == QLatin1String("simulated write failure"));
            CHECK(!designerExit::live());
            CHECK(QByteArray(reinterpret_cast<const char*>(mem), 0x2000) == before);
            VirtualFree(mem, 0, MEM_RELEASE);
        }
    }

    // Installed: blocks in Solitaire (5) and Designer (6), passes through in online/other states.
    {
        quint32 tockRva = 0, exitRva = 0, callRva = 0;
        int tockSize = 0;
        quint8* mem = makeImage(&tockRva, &tockSize, &exitRva, &callRva);
        CHECK(mem != nullptr);
        if (mem) {
            GuardState g;
            CHECK(installDesignerExitGate(quintptr(mem), {tockRva, tockSize, exitRva}, &runState, &g) && g.installed);
            CHECK(designerExit::live() && g.fired == designerExit::blockedCounter());
            auto tock = reinterpret_cast<void (*)(void*)>(mem + tockRva);
            const long blocked0 = *designerExit::blockedCounter();
            const long passed0 = *designerExit::passedCounter();
            s_exitCalls = 0;
            s_lastExited = nullptr;
            int sentinel = 42;

            runState = 6; // Designer
            tock(&sentinel);
            runState = 5; // Solitaire
            tock(&sentinel);
            CHECK(s_exitCalls == 0 && s_lastExited == nullptr);
            CHECK(*designerExit::blockedCounter() == blocked0 + 2);
            CHECK(*designerExit::passedCounter() == passed0);

            for (int rs : {0, 1, 4, 7}) {
                s_lastExited = nullptr;
                runState = rs;
                tock(&sentinel);
                CHECK(s_lastExited == &sentinel);
            }
            CHECK(s_exitCalls == 4);
            CHECK(*designerExit::blockedCounter() == blocked0 + 2);
            CHECK(*designerExit::passedCounter() == passed0 + 4);

            // Second install on already-patched code refuses cleanly.
            GuardState again;
            CHECK(!installDesignerExitGate(quintptr(mem), {tockRva, tockSize, exitRva}, &runState, &again) &&
                  !again.installed);
            designerExit::configure(false, nullptr, nullptr);
            VirtualFree(mem, 0, MEM_RELEASE);
        }
    }
}

namespace cloakpaneltest {
static int s_origCalls = 0;
static void fakeVesselCopyCtor(void* self, const void* rhs)
{
    ++s_origCalls;
    auto* d = static_cast<quint8*>(self);
    const auto* s = static_cast<const quint8*>(rhs);
    // Simulate DaVessel::DaVessel(const DaVessel&): zeroes cloak fields, copies m_CloakView/m_CloakLook.
    d[0xc58] = 0;
    std::memset(d + 0xc60, 0, 24);
    std::memset(d + 0xc78, 0, 24);
    d[0xc90] = s[0xc90];
    d[0xc91] = s[0xc91];
}

static void put32(quint8* p, qint32 v) { std::memcpy(p, &v, 4); }
static void appendHex(QByteArray& b, const char* hex) { b.append(QByteArray::fromHex(hex)); }
static void appendDisp32(QByteArray& b, const char* pre, quint32 off, const char* suf = "")
{
    appendHex(b, pre);
    const qint32 v = qint32(off);
    b.append(reinterpret_cast<const char*>(&v), 4);
    if (*suf)
        appendHex(b, suf);
}

static quint8* makeImage(CloakPanelTarget* out, quint32* callRva)
{
    auto* mem = static_cast<quint8*>(VirtualAlloc(nullptr, 0x3000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!mem)
        return nullptr;
    std::memset(mem, 0xcc, 0x3000);
    *out = CloakPanelTarget();

    // 0x100: stand-in DaVessel::DaVessel(const DaVessel&) — jumps to fakeVesselCopyCtor and includes the pinned
    // zeroing instructions (unreachable after jmp, only checked by the byte scanner).
    out->vesselCopyRva = 0x100;
    QByteArray vcopy = QByteArray::fromHex("ff2500000000");
    const quint64 fn = quint64(reinterpret_cast<quintptr>(&fakeVesselCopyCtor));
    vcopy.append(reinterpret_cast<const char*>(&fn), 8);
    appendDisp32(vcopy, "41c68424", out->cloakedOffset, "00");
    appendDisp32(vcopy, "410f118424", out->cooldownOffset);
    appendDisp32(vcopy, "49c78424", out->refusedOffset, "00000000");
    std::memcpy(mem + out->vesselCopyRva, vcopy.constData(), size_t(vcopy.size()));
    out->vesselCopySize = vcopy.size();

    // 0x300: stand-in DaVessel::Refresh with the pinned field-copy sequences.
    out->vesselRefreshRva = 0x300;
    QByteArray vref;
    appendDisp32(vref, "0fb686", out->cloakedOffset);
    appendDisp32(vref, "8883", out->cloakedOffset);
    appendDisp32(vref, "f30f1086", out->strainOffset);
    appendDisp32(vref, "f30f1183", out->strainOffset);
    appendDisp32(vref, "4c8da6", out->strainOffset + 8);
    appendDisp32(vref, "488d8b", out->strainOffset + 8);
    appendDisp32(vref, "488b86", out->cooldownOffset);
    appendDisp32(vref, "488983", out->cooldownOffset);
    appendDisp32(vref, "488b86", out->refusedOffset);
    appendDisp32(vref, "488983", out->refusedOffset);
    std::memcpy(mem + out->vesselRefreshRva, vref.constData(), size_t(vref.size()));
    out->vesselRefreshSize = vref.size();

    // 0x500: stand-in DaSc::DaSc(const DaSc&): sub rsp, 0x28; call 0x100; add rsp, 0x28; ret.
    out->scCopyRva = 0x500;
    out->scCopySize = 0x40;
    quint8* sc = mem + out->scCopyRva;
    sc[0] = 0x48; sc[1] = 0x83; sc[2] = 0xec; sc[3] = 0x28;
    *callRva = out->scCopyRva + 4;
    sc[4] = 0xe8;
    put32(sc + 5, qint32(qint64(out->vesselCopyRva) - qint64(*callRva + 5)));
    sc[9] = 0x48; sc[10] = 0x83; sc[11] = 0xc4; sc[12] = 0x28;
    sc[13] = 0xc3;
    return mem;
}
} // namespace cloakpaneltest

static void testCloakPanelFix()
{
    QString note;
    CHECK(HookOptions().cloakPanelFix);
    CHECK(!parseOptions(R"({"cloakPanelFix": false})", &note).cloakPanelFix && note.isEmpty());
    CHECK(parseOptions("{}", &note).cloakPanelFix);
    CHECK(HookOptions().toJson().value("cloakPanelFix") == true);

    using namespace cloakpaneltest;
    auto refuses = [&](const char* wants, auto&& damage) {
        CloakPanelTarget t;
        quint32 callRva = 0;
        quint8* mem = makeImage(&t, &callRva);
        CHECK(mem != nullptr);
        if (!mem)
            return;
        damage(mem, &t, callRva);
        const QByteArray before(reinterpret_cast<const char*>(mem), 0x3000);
        GuardState g;
        CHECK(!installCloakPanelFix(quintptr(mem), t, &g) && !g.installed);
        CHECK(g.why.contains(QLatin1String(wants)));
        CHECK(QByteArray(reinterpret_cast<const char*>(mem), 0x3000) == before);
        CHECK(!cloakPanel::live());
        VirtualFree(mem, 0, MEM_RELEASE);
    };
    refuses("isn't valid", [](quint8*, CloakPanelTarget* t, quint32) { t->scCopyRva = 0; });
    refuses("offsets aren't set", [](quint8*, CloakPanelTarget* t, quint32) { t->cloakedOffset = 0; });
    refuses("m_Cloaked", [](quint8* m, CloakPanelTarget* t, quint32) { m[t->vesselRefreshRva] = 0x90; });
    refuses("already fixed", [](quint8* m, CloakPanelTarget* t, quint32) { m[t->vesselCopyRva + 14] = 0x90; });
    refuses("0 call(s) and 0 jmp(s)", [](quint8* m, CloakPanelTarget*, quint32 callRva) { m[callRva] = 0x90; });
    refuses("0 call(s) and 1 jmp(s)", [](quint8* m, CloakPanelTarget*, quint32 callRva) { m[callRva] = 0xe9; });

    // Installed: copies m_Cloaked, m_CloakStrain, m_CloakCooldownEndMs, m_DecloakMs, m_CloakRefusedEndMs.
    {
        CloakPanelTarget t;
        quint32 callRva = 0;
        quint8* mem = makeImage(&t, &callRva);
        CHECK(mem != nullptr);
        if (mem) {
            GuardState g;
            CHECK(installCloakPanelFix(quintptr(mem), t, &g) && g.installed && cloakPanel::live());
            QByteArray src(0xd00, '\0'), dst(0xd00, '\x55');
            src[0xc58] = 1; // m_Cloaked = true
            const float strain = 0.75f;
            std::memcpy(src.data() + 0xc60, &strain, 4);
            const qint64 t1 = 123456789LL, t2 = 987654321LL;
            std::memcpy(src.data() + 0xc68, &t1, 8);
            std::memcpy(src.data() + 0xc70, &t2, 8);
            const qint64 cooldown = 5000001LL, decloak = 5000002LL, refused = 5000003LL;
            std::memcpy(src.data() + 0xc78, &cooldown, 8);
            std::memcpy(src.data() + 0xc80, &decloak, 8);
            std::memcpy(src.data() + 0xc88, &refused, 8);
            src[0xc90] = 2; // m_CloakView
            src[0xc91] = 3; // m_CloakLook

            const long copied0 = *cloakPanel::copiedCounter();
            s_origCalls = 0;
            auto scCopy = reinterpret_cast<void (*)(void*, const void*)>(mem + t.scCopyRva);
            scCopy(dst.data(), src.constData());
            CHECK(s_origCalls == 1 && *cloakPanel::copiedCounter() == copied0 + 1);
            CHECK(dst.at(0xc58) == 1);
            float gotStrain = 0.f;
            qint64 gotT1 = 0, gotT2 = 0, gotCool = 0, gotDecloak = 0, gotRefused = 0;
            std::memcpy(&gotStrain, dst.constData() + 0xc60, 4);
            std::memcpy(&gotT1, dst.constData() + 0xc68, 8);
            std::memcpy(&gotT2, dst.constData() + 0xc70, 8);
            std::memcpy(&gotCool, dst.constData() + 0xc78, 8);
            std::memcpy(&gotDecloak, dst.constData() + 0xc80, 8);
            std::memcpy(&gotRefused, dst.constData() + 0xc88, 8);
            CHECK(gotStrain == strain && gotT1 == t1 && gotT2 == t2);
            CHECK(gotCool == cooldown && gotDecloak == decloak && gotRefused == refused);
            CHECK(dst.at(0xc90) == 2 && dst.at(0xc91) == 3);

            // Second install on already-patched code refuses cleanly.
            GuardState again;
            CHECK(!installCloakPanelFix(quintptr(mem), t, &again) && !again.installed);
            cloakPanel::configure(false, nullptr, CloakPanelTarget{});
            VirtualFree(mem, 0, MEM_RELEASE);
        }
    }
}

// --- every feature's checks on the installed client, through the hook's own binding -------------------------
namespace bindtest {
// Maps the exe file as the loader would: headers and sections at their RVAs, and the base relocations applied
// for where this copy sits, so its vtables hold this copy's addresses. Read/write memory; nothing runs from it.
static quint8* mapImage(const QByteArray& f)
{
    auto u16 = [&](qint64 at) { quint16 v = 0; if (at >= 0 && at + 2 <= f.size()) std::memcpy(&v, f.constData() + at, 2); return v; };
    auto u32 = [&](qint64 at) { quint32 v = 0; if (at >= 0 && at + 4 <= f.size()) std::memcpy(&v, f.constData() + at, 4); return v; };
    const qint64 pe = u32(0x3c);
    const qint64 opt = pe + 24;
    const int nSec = u16(pe + 6);
    const qint64 sec0 = opt + u16(pe + 20);
    quint64 imageBase = 0;
    std::memcpy(&imageBase, f.constData() + opt + 24, 8);
    const quint32 sizeOfImage = u32(opt + 56), sizeOfHeaders = u32(opt + 60);
    auto* mem = static_cast<quint8*>(VirtualAlloc(nullptr, sizeOfImage, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (!mem || sizeOfHeaders > quint32(f.size()))
        return nullptr;
    std::memcpy(mem, f.constData(), sizeOfHeaders);
    for (int i = 0; i < nSec; ++i) {
        const qint64 s = sec0 + i * 40;
        const quint32 vsize = u32(s + 8), va = u32(s + 12), rawSize = u32(s + 16), raw = u32(s + 20);
        const quint32 n = qMin(vsize ? vsize : rawSize, rawSize);
        if (va + n > sizeOfImage || qint64(raw) + n > f.size())
            return nullptr;
        std::memcpy(mem + va, f.constData() + raw, n);
    }
    // IMAGE_DIRECTORY_ENTRY_BASERELOC (5): blocks of {page RVA, block size, u16 entries}; type 10 is DIR64.
    const quint32 relVa = u32(opt + 112 + 5 * 8), relSize = u32(opt + 112 + 5 * 8 + 4);
    const quint64 delta = quint64(reinterpret_cast<quintptr>(mem)) - imageBase;
    for (quint32 at = 0; at + 8 <= relSize;) {
        quint32 page, size;
        std::memcpy(&page, mem + relVa + at, 4);
        std::memcpy(&size, mem + relVa + at + 4, 4);
        if (size < 8)
            break;
        for (quint32 e = 8; e + 2 <= size; e += 2) {
            quint16 entry;
            std::memcpy(&entry, mem + relVa + at + e, 2);
            if ((entry >> 12) == 10) {
                quint64 v;
                std::memcpy(&v, mem + page + (entry & 0xfff), 8);
                v += delta;
                std::memcpy(mem + page + (entry & 0xfff), &v, 8);
            }
        }
        at += size;
    }
    return mem;
}
// Writes nothing: says whether the bytes it would have replaced are the ones expected, and fails, so each
// install runs every check it makes before its first write and then stops there.
static bool dryWrite(quintptr at, const QByteArray& expect, const QByteArray&, QString* why)
{
    const bool same = std::memcmp(reinterpret_cast<const void*>(at), expect.constData(), size_t(expect.size())) == 0;
    *why = same ? QStringLiteral("dry run: bytes as expected") : QStringLiteral("dry run: bytes differ");
    return false;
}
static void glGetIntegervStub(unsigned, int* v) { *v = 0; }
static void glBindTextureStub(unsigned, unsigned) {}
static void glPixelStoreiStub(unsigned, int) {}
} // namespace bindtest

// The installed client's file, mapped (not run): GameBinding's own checks (fingerprint, symbols, vtable slots,
// field offsets) pass for it, and every feature's target and pinned bytes check out up to its first write.
// --- offlinePaletteFullSize (guards.h) --------------------------------------------------------------------
namespace palettetest {
// A stand-in image: "RepairTexturePalette" at 0x100 returns 7; nine callers from 0x200, 0x40 apart, each
// sub rsp,0x28; call repair; add rsp,0x28; ret (the call at +4), so a caller returns what the call gave it.
constexpr quint32 kRepair = 0x100;
constexpr quint32 kSlotRepair = 0x180; // "AuDesignTex::RepairPalette": returns 9
constexpr quint32 kInnerCall = 0x106;  // RepairTexturePalette's own call to it (after its ret, never run here)
constexpr int kImage = 0x4000;
constexpr int kCallerSize = 0x40;
static PaletteRepairLayout layout()
{
    PaletteRepairLayout l{};
    l.repairRva = kRepair;
    for (int i = 0; i < kPaletteRepairSites; ++i) {
        l.callerRva[i] = 0x200 + quint32(i) * kCallerSize;
        l.callRva[i] = l.callerRva[i] + 4;
    }
    l.slotRepairRva = kSlotRepair;
    for (int i = 0; i < kPaletteSlotSites; ++i) {
        l.slotCallerRva[i] = 0x600 + quint32(i) * kCallerSize;
        l.slotCallRva[i] = l.slotCallerRva[i] + 4;
    }
    l.innerCallRva = kInnerCall;
    return l;
}
static void putCall(quint8* mem, quint32 at, quint8 op, quint32 target)
{
    mem[at] = op;
    const qint32 r = qint32(qint64(target) - qint64(at + 5));
    std::memcpy(mem + at + 1, &r, 4);
}
static quint8* image()
{
    auto* mem = static_cast<quint8*>(VirtualAlloc(nullptr, kImage, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    if (!mem)
        return nullptr;
    std::memset(mem, 0xcc, kImage);
    const QByteArray repair = QByteArray::fromHex("b807000000c3"); // mov eax,7; ret
    std::memcpy(mem + kRepair, repair.constData(), size_t(repair.size()));
    const PaletteRepairLayout l = layout();
    for (int i = 0; i < kPaletteRepairSites; ++i) {
        const quint32 c = l.callerRva[i];
        std::memcpy(mem + c, "\x48\x83\xec\x28", 4);
        putCall(mem, l.callRva[i], 0xe8, kRepair);
        std::memcpy(mem + c + 9, "\x48\x83\xc4\x28\xc3", 5);
    }
    const QByteArray slot = QByteArray::fromHex("b809000000c3"); // mov eax,9; ret
    std::memcpy(mem + kSlotRepair, slot.constData(), size_t(slot.size()));
    putCall(mem, kInnerCall, 0xe8, kSlotRepair);
    for (int i = 0; i < kPaletteSlotSites; ++i) {
        const quint32 c = l.slotCallerRva[i];
        std::memcpy(mem + c, "\x48\x83\xec\x28", 4);
        putCall(mem, l.slotCallRva[i], 0xe8, kSlotRepair);
        std::memcpy(mem + c + 9, "\x48\x83\xc4\x28\xc3", 5);
    }
    return mem;
}
static bool callsToRepairNone(const quint8* mem)
{
    const PaletteRepairLayout l = layout();
    for (int i = 0; i < kPaletteRepairSites; ++i) {
        qint32 r;
        std::memcpy(&r, mem + l.callRva[i] + 1, 4);
        if (mem[l.callRva[i]] != 0xe8 || qint64(l.callRva[i]) + 5 + r == qint64(kRepair))
            return false;
    }
    return true;
}
static int callCaller(quint8* mem, int i)
{
    using Fn = int (*)(void*);
    return reinterpret_cast<Fn>(mem + layout().callerRva[i])(nullptr);
}
static int callSlotCaller(quint8* mem, int i)
{
    using Fn = int (*)(void*);
    return reinterpret_cast<Fn>(mem + layout().slotCallerRva[i])(nullptr);
}
static ServerModeInput s_fakeState;
static ServerModeInput fakeReader(const QObject*) { return s_fakeState; }
static ServerModeInput connectedTo(quint32 peer, QVector<quint32> tcp)
{
    ServerModeInput in;
    in.socketReadable = true;
    in.socketConnected = true;
    in.socketPeer = peer;
    in.tcpReadable = true;
    in.tcpRemotes = tcp;
    return in;
}
constexpr quint32 kLocal = (10u << 24) | (0u << 16) | (1u << 8) | 8u; // 10.0.1.8
constexpr quint32 kOther = (192u << 24) | (168u << 16) | (1u << 8) | 20u; // 192.168.1.20
constexpr quint32 kPublic = (203u << 24) | (0u << 16) | (113u << 8) | 7u; // 203.0.113.7 (documentation range)
static int s_writes = 0;
static int s_failAt = 0;      // the write number that fails (1-based); 0: none
static bool s_failUndo = false;
static bool failingWrite(quintptr at, const QByteArray& expect, const QByteArray& bytes, QString* why)
{
    ++s_writes;
    const bool undo = s_failAt && s_writes > s_failAt; // after the failure, the writes put things back
    if (s_writes == s_failAt || (undo && s_failUndo)) {
        *why = QStringLiteral("couldn't make the code writable");
        return false;
    }
    return codepatch::writeChecked(at, expect, bytes, why);
}
} // namespace palettetest

// --- paletteFullSizeLive: the repo's 2048 px rule online, on any server ------------------------------------
namespace livetest {
// A palette laid out as 2.0.9.1's: 15 slots of 0x30 bytes, QImage at +0, the library texture id at +0x28, in a
// design at +0x40.
constexpr quint32 kSlots = 15, kSize = 0x30, kTexLib = 0x28, kPalette = 0x40;
static PaletteRepairLayout capLayout()
{
    PaletteRepairLayout l{};
    l.paletteOffset = kPalette;
    l.texSize = kSize;
    l.texLibOffset = kTexLib;
    l.texCount = kSlots;
    return l;
}
struct FakeDesign
{
    alignas(16) quint8 bytes[kPalette + kSlots * kSize] = {};
    FakeDesign()
    {
        for (quint32 i = 0; i < kSlots; ++i)
            new (image(i)) QImage();
    }
    ~FakeDesign()
    {
        for (quint32 i = 0; i < kSlots; ++i)
            image(i)->~QImage();
    }
    quint8* palette() { return bytes + kPalette; }
    QImage* image(quint32 i) { return reinterpret_cast<QImage*>(palette() + i * kSize); }
    quint16& texLib(quint32 i) { return *reinterpret_cast<quint16*>(palette() + i * kSize + kTexLib); }
};
// The game's RepairPalette as the client has it, on null images: a library id over 100 gets the default 1000 + i.
static int s_gameRepairCalls = 0;
static int fakeGameRepair(void* p)
{
    ++s_gameRepairCalls;
    auto* b = static_cast<quint8*>(p);
    int n = 0;
    for (quint32 i = 0; i < kSlots; ++i) {
        auto* img = reinterpret_cast<QImage*>(b + i * kSize);
        auto* id = reinterpret_cast<quint16*>(b + i * kSize + kTexLib);
        if (img->isNull() && *id > 100) {
            *id = quint16(1000 + i);
            ++n;
        } else if (!img->isNull() && (img->width() > 256 || img->height() > 256)) {
            *img = img->scaled(256, 256, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            ++n;
        }
    }
    return n;
}
static int fakeDesignRepair(void*) { return 7; } // the game's RepairTexturePalette, as the gate tests have it
static ServerModeInput s_state;
static ServerModeInput reader(const QObject*) { return s_state; }
static ServerModeInput connected(quint32 peer, QVector<quint32> tcp)
{
    ServerModeInput in;
    in.socketReadable = true;
    in.socketConnected = true;
    in.socketPeer = peer;
    in.tcpReadable = true;
    in.tcpRemotes = tcp;
    return in;
}
constexpr quint32 kListed = (10u << 24) | (0u << 16) | (1u << 8) | 8u;     // 10.0.1.8
constexpr quint32 kLive = (198u << 24) | (51u << 16) | (100u << 8) | 9u;   // 198.51.100.9 (documentation range)
constexpr quint32 kElse = (203u << 24) | (0u << 16) | (113u << 8) | 7u;    // 203.0.113.7
} // namespace livetest

static void testPaletteLiveSwitch()
{
    using namespace livetest;
    // The option: on by default, off when options.json says so, written back in the status JSON.
    QString note;
    CHECK(HookOptions().paletteFullSizeLive);
    CHECK(parseOptions("{}", &note).paletteFullSizeLive && note.isEmpty());
    CHECK(!parseOptions(R"({"paletteFullSizeLive": false})", &note).paletteFullSizeLive && note.isEmpty());
    CHECK(parseOptions(R"({"paletteFullSizeLive": "no"})", &note).paletteFullSizeLive &&
          note.contains("paletteFullSizeLive"));
    CHECK(HookOptions().toJson().value("paletteFullSizeLive") == true);
    HookOptions offOpts;
    offOpts.paletteFullSizeLive = false;
    CHECK(offOpts.toJson().value("paletteFullSizeLive") == false);

    // The repo's rule on one image: a side over 2048 px is scaled to fit 2048 x 2048, aspect kept.
    {
        QImage wide(4096, 1024, QImage::Format_ARGB32);
        wide.fill(Qt::red);
        CHECK(capPaletteImage(&wide) && wide.size() == QSize(2048, 512));
        QImage small(1024, 1024, QImage::Format_ARGB32);
        small.fill(Qt::blue);
        const qint64 key = small.cacheKey();
        CHECK(!capPaletteImage(&small) && small.size() == QSize(1024, 1024) && small.cacheKey() == key);
        QImage edge(2048, 2048, QImage::Format_Indexed8);
        CHECK(!capPaletteImage(&edge) && edge.size() == QSize(2048, 2048));
        QImage tall(300, 2049, QImage::Format_RGB32);
        CHECK(capPaletteImage(&tall) && tall.height() == 2048 && tall.width() == 300 * 2048 / 2049);
        QImage none;
        CHECK(!capPaletteImage(&none) && !capPaletteImage(nullptr));
        CHECK(kRepoMaxImageDimension == 2048);
    }
    // The whole palette: images by the repo's rule, slots without one by the game's own repair (its default for
    // a bad library id), and a slot with an image keeps its library id.
    {
        FakeDesign d;
        *d.image(0) = QImage(4096, 1024, QImage::Format_ARGB32);
        *d.image(1) = QImage(1024, 1024, QImage::Format_ARGB32);
        *d.image(2) = QImage(512, 300, QImage::Format_Indexed8);
        d.texLib(1) = 500; // an image slot's id isn't touched
        d.texLib(3) = 500; // no image, bad id: the game's default
        d.texLib(4) = 50;  // no image, good id
        s_gameRepairCalls = 0;
        int scaled = -1;
        const int n = capPalette(d.palette(), capLayout(), fakeGameRepair, &scaled);
        CHECK(n == 2 && scaled == 1 && s_gameRepairCalls == 1);
        CHECK(d.image(0)->size() == QSize(2048, 512) && d.image(1)->size() == QSize(1024, 1024) &&
              d.image(2)->size() == QSize(512, 300));
        CHECK(d.texLib(1) == 500 && d.texLib(3) == 1003 && d.texLib(4) == 50);
        // A second run changes nothing.
        CHECK(capPalette(d.palette(), capLayout(), fakeGameRepair, &scaled) == 0 && scaled == 0);
        // A layout that isn't set does nothing.
        CHECK(capPalette(d.palette(), PaletteRepairLayout{}, fakeGameRepair) == 0);
    }

    // The pins: built from the values, each inside its function.
    {
        PaletteRepairLayout l = capLayout();
        l.repairRva = 0x1100;
        l.innerCallRva = 0x1114;
        l.slotRepairRva = 0x1000;
        l.pinPaletteLea = 0x1110;
        l.pinTexSize = 0x1060;
        l.pinTexLib = 0x1050;
        l.pinSlotsStart = 0x1010;
        l.pinSlotsEnd = 0x1018;
        QByteArray text(0x200, char(0x90));
        auto put = [&](quint32 rva, const char* hex) {
            const QByteArray b = QByteArray::fromHex(hex);
            text.replace(int(rva - 0x1000), b.size(), b);
        };
        put(0x1110, "488d4940");
        put(0x1060, "4883c330");
        put(0x1050, "440fb77b28");
        put(0x1010, "488d742440");
        put(0x1018, "488d6c245e");
        QString why;
        CHECK(paletteCapPinned(text, 0x1000, l, &why) && why.isEmpty());
        QByteArray bad = text;
        bad[0x1060 - 0x1000 + 3] = char(0x28);
        CHECK(!paletteCapPinned(bad, 0x1000, l, &why) && why.contains("step"));
        bad = text;
        bad[0x1018 - 0x1000 + 4] = char(0x5c); // 14 slots
        CHECK(!paletteCapPinned(bad, 0x1000, l, &why) && why.contains("15 slots"));
        PaletteRepairLayout off = l;
        off.pinTexLib = 0x1180; // outside RepairPalette's first 0x140 bytes
        CHECK(!paletteCapPinned(text, 0x1000, off, &why) && why.contains("isn't inside"));
        CHECK(!paletteCapPinned(text, 0x1000, PaletteRepairLayout{}, &why) && why.contains("isn't pinned"));
    }

    // serverModeSkips with the switch: only "private" and "listed" are lifted.
    {
        QString why;
        CHECK(!serverModeSkips({}, connected(kLive, {kLive}), &why) && why.contains("no servers listed"));
        CHECK(serverModeSkips({}, connected(kLive, {kLive}), &why, true) && why.isEmpty());
        CHECK(!serverModeSkips({kListed}, connected(kLive, {kLive}), &why) && why.contains("isn't a private"));
        CHECK(serverModeSkips({kListed}, connected(kLive, {kLive}), &why, true));
        ServerModeInput in = connected(kLive, {kLive});
        in.socketConnected = false;
        CHECK(!serverModeSkips({}, in, &why, true) && why.contains("isn't connected"));
        CHECK(!serverModeSkips({}, connected(kLive, {kLive, kElse}), &why, true) && why.contains("also connected"));
        in = connected(kLive, {kLive});
        in.tcpOtherFamily = true;
        CHECK(!serverModeSkips({}, in, &why, true) && why.contains("IPv6"));
        in = connected(kLive, {kLive});
        in.tcpReadable = false;
        CHECK(!serverModeSkips({}, in, &why, true) && why.contains("from Windows"));
        CHECK(!serverModeSkips({}, connected(0, {kLive}), &why, true) && why.contains("isn't an IPv4"));
        CHECK(!serverModeSkips({}, connected(kLive, {}), &why, true) && why.contains("no connection"));
        CHECK(!serverModeSkips({}, ServerModeInput(), &why, true) && why.contains("can't read"));
    }

    // Through the gates (online, state 1): with the switch on a public server the repo's rule runs; off, the
    // game's repair; a listed private server keeps the list's own rule either way.
    {
        volatile int runState = 1;
        palette::configure(true, &runState, fakeDesignRepair, fakeGameRepair);
        palette::setServerReader(reader);
        QObject socket;
        const quint32 tid = quint32(GetCurrentThreadId());
        const PaletteRepairLayout l = capLayout();
        auto fresh = [](FakeDesign& d) {
            *d.image(0) = QImage(4096, 1024, QImage::Format_ARGB32);
            *d.image(1) = QImage(1024, 1024, QImage::Format_ARGB32);
        };
        const long capped0 = *palette::liveCappedCounter(), scaled0 = *palette::liveScaledCounter();
        const long server0 = *palette::serverSkippedCounter();

        // On, a public server: Cap, both gates.
        palette::setServerMode({}, &socket, tid, &l);
        CHECK(palette::liveSwitchSet());
        s_state = connected(kLive, {kLive});
        QString why;
        palette::Mode mode = palette::Mode::Game;
        CHECK(palette::modeNow(&why) == palette::Mode::Cap && !palette::skipsNow());
        CHECK(palette::serverModeNow(&why, &mode) && mode == palette::Mode::Cap && palette::lastServer() == kLive);
        {
            FakeDesign d;
            fresh(d);
            CHECK(palette::gate(d.bytes) == 1);
            CHECK(d.image(0)->size() == QSize(2048, 512) && d.image(1)->size() == QSize(1024, 1024));
            FakeDesign e;
            fresh(e);
            CHECK(palette::slotGate(e.palette()) == 1 && e.image(0)->size() == QSize(2048, 512));
            FakeDesign c;
            fresh(c);
            CHECK(palette::capDesign(c.bytes) == 1 && c.image(0)->size() == QSize(2048, 512)); // the library copy
        }
        CHECK(*palette::liveCappedCounter() == capped0 + 2 && *palette::liveScaledCounter() == scaled0 + 2);
        CHECK(*palette::serverSkippedCounter() == server0);

        // On, but a check other than private/listed fails: the game's repair (256 px) runs.
        for (int k = 0; k < 3; ++k) {
            s_state = connected(kLive, {kLive});
            if (k == 0)
                s_state.socketConnected = false;
            if (k == 1)
                s_state.tcpRemotes.append(kElse);
            if (k == 2)
                s_state.tcpOtherFamily = true;
            FakeDesign d;
            fresh(d);
            CHECK(palette::modeNow() == palette::Mode::Game && palette::gate(d.bytes) == 7);
            CHECK(palette::slotGate(d.palette()) == 2 && d.image(0)->size() == QSize(256, 64)); // the game's own (both images)
            CHECK(!palette::serverModeNow(&why) && !why.isEmpty());
        }
        CHECK(*palette::liveCappedCounter() == capped0 + 2);
        // Off the client's main thread: the game's repair.
        s_state = connected(kLive, {kLive});
        {
            palette::Mode fromThread = palette::Mode::Cap;
            std::thread t([&] { fromThread = palette::modeNow(); });
            t.join();
            CHECK(fromThread == palette::Mode::Game);
        }

        // Off (no cap), a public server: the game's repair, exactly as before.
        palette::setServerMode({}, &socket, tid, nullptr);
        CHECK(!palette::liveSwitchSet());
        {
            FakeDesign d;
            fresh(d);
            CHECK(palette::modeNow(&why) == palette::Mode::Game && why.contains("no servers listed"));
            CHECK(palette::gate(d.bytes) == 7 && d.image(0)->size() == QSize(4096, 1024));
        }
        palette::setServerMode({kListed}, &socket, tid, nullptr);
        CHECK(palette::modeNow(&why) == palette::Mode::Game && why.contains("isn't a private address"));

        // The list is unchanged: a listed private server keeps the images' size, with the switch on or off.
        for (const PaletteRepairLayout* cap : {static_cast<const PaletteRepairLayout*>(nullptr), &l}) {
            palette::setServerMode({kListed}, &socket, tid, cap);
            s_state = connected(kListed, {kListed});
            FakeDesign d;
            fresh(d);
            CHECK(palette::modeNow() == palette::Mode::Keep && palette::skipsNow());
            CHECK(palette::gate(d.bytes) == 0 && d.image(0)->size() == QSize(4096, 1024));
            CHECK(palette::serverModeNow(&why, &mode) && mode == palette::Mode::Keep);
        }
        CHECK(*palette::serverSkippedCounter() == server0 + 2);

        // Single player: offlinePaletteFullSize decides, the switch doesn't.
        runState = 5;
        CHECK(palette::modeNow() == palette::Mode::Keep);
        palette::setSinglePlayerKeep(false);
        CHECK(palette::modeNow() == palette::Mode::Game);
        palette::setSinglePlayerKeep(true);

        palette::setServerMode({}, nullptr, 0, nullptr);
        palette::setServerReader(nullptr);
        palette::configure(false, nullptr, nullptr);
    }
}

static void testPaletteGate()
{
    using namespace palettetest;
    // The option: on by default, read from options.json.
    QString note;
    CHECK(HookOptions().offlinePaletteFullSize);
    CHECK(!parseOptions(R"({"offlinePaletteFullSize": false})", &note).offlinePaletteFullSize && note.isEmpty());
    CHECK(parseOptions("{}", &note).offlinePaletteFullSize);
    CHECK(HookOptions().toJson().value("offlinePaletteFullSize") == true);
    // Only single player (Solitaire 5, Designer 6) skips, and only with the option on.
    for (int rs = -1; rs <= 8; ++rs) {
        CHECK(paletteRepairSkipped(true, rs) == (rs == 5 || rs == 6));
        CHECK(!paletteRepairSkipped(false, rs));
    }
    for (int i = 0; i < kPaletteRepairSites; ++i)
        CHECK(paletteRepairCaller(i) != nullptr);
    CHECK(paletteRepairCaller(kPaletteRepairSites) == nullptr);

    volatile int runState = 5;
    const PaletteRepairLayout l = layout();
    int sizes[kPaletteSizes];
    for (int& z : sizes)
        z = kCallerSize;
    const QVector<QByteArray> noData;
    auto textOf = [](quint8* mem) { return QByteArray::fromRawData(reinterpret_cast<const char*>(mem), kImage); };
    auto snapshot = [](quint8* mem) { return QByteArray(reinterpret_cast<const char*>(mem), kImage); };

    // Refusals write nothing.
    auto refuses = [&](const char* wants, auto&& damage, PaletteRepairLayout lay) {
        quint8* mem = image();
        CHECK(mem != nullptr);
        if (!mem)
            return;
        damage(mem);
        const QByteArray before = snapshot(mem);
        GuardState g;
        CHECK(!installPaletteGate(quintptr(mem), lay, sizes, textOf(mem), 0, noData, &runState, &g) && !g.installed);
        CHECK(g.why.contains(QLatin1String(wants)));
        if (!g.why.contains(QLatin1String(wants)))
            std::fprintf(stderr, "  palette refusal: %s\n", qPrintable(g.why));
        CHECK(snapshot(mem) == before);
        CHECK(!palette::skipsNow());
        VirtualFree(mem, 0, MEM_RELEASE);
    };
    refuses("nothing to keep", [](quint8*) {}, PaletteRepairLayout{});
    refuses("isn't the pinned instruction", [&](quint8* m) { putCall(m, l.callRva[4], 0xe8, kRepair + 1); }, l);
    refuses("isn't the pinned instruction", [&](quint8* m) { m[l.callRva[8]] = 0xe9; }, l);
    refuses("calls RepairTexturePalette 2 times", [&](quint8* m) { putCall(m, l.callerRva[2] + 0x20, 0xe8, kRepair); }, l);
    refuses("RepairTexturePalette is reached from 1 place(s) besides its 9 pinned calls (the first at RVA 0x3001)",
            [](quint8* m) { putCall(m, 0x3000, 0xe8, kRepair); }, l);
    refuses("RepairTexturePalette is reached from 1 place(s)", [](quint8* m) { putCall(m, 0x3000, 0xe9, kRepair); }, l);
    // Any other way in (review minor 2): a conditional jump, a short jump, a RIP-relative lea.
    refuses("RepairTexturePalette is reached from 1 place(s)", [](quint8* m) {
        m[0x3000] = 0x0f; // je rel32
        putCall(m, 0x3001, 0x84, kRepair);
    }, l);
    refuses("RepairTexturePalette is reached from 1 place(s)", [](quint8* m) {
        m[0xa0] = 0xeb; // jmp short to 0x100
        m[0xa1] = 0x5e;
    }, l);
    refuses("RepairTexturePalette is reached from 1 place(s)", [](quint8* m) {
        m[0x3000] = 0x48; // lea rax,[rip+disp32]
        m[0x3001] = 0x8d;
        putCall(m, 0x3002, 0x05, kRepair);
    }, l);
    // The palette dialog's repair: its two calls and RepairTexturePalette's own, pinned the same way.
    refuses("RepairPalette call in _ZN15AuAtomInterface25DesignerSetTexturePalette",
            [&](quint8* m) { putCall(m, l.slotCallRva[1], 0xe8, kSlotRepair + 1); }, l);
    refuses("RepairPalette call in _ZN8AuDesign20RepairTexturePalette", [](quint8* m) { m[kInnerCall] = 0x90; }, l);
    refuses("RepairPalette is reached from 1 place(s) besides its 3 pinned calls",
            [](quint8* m) { putCall(m, 0x3000, 0xe8, kSlotRepair); }, l);
    refuses("RepairPalette is reached from 1 place(s)", [](quint8* m) { putCall(m, 0x3000, 0xe9, kSlotRepair); }, l);
    // A pointer to either function in the data.
    {
        quint8* mem = image();
        const QByteArray before = snapshot(mem);
        QByteArray table(64, '\0');
        const quint64 ptr = quint64(quintptr(mem)) + kSlotRepair;
        std::memcpy(table.data() + 24, &ptr, 8);
        GuardState g;
        CHECK(!installPaletteGate(quintptr(mem), l, sizes, textOf(mem), 0, {table}, &runState, &g) &&
              g.why.contains("data holds a pointer to RepairPalette") && snapshot(mem) == before);
        VirtualFree(mem, 0, MEM_RELEASE);
    }
    // Four zero bytes right before a function (padding) are not a reference.
    {
        quint8* mem = image();
        std::memset(mem + kRepair - 4, 0, 4);
        GuardState g;
        CHECK(installPaletteGate(quintptr(mem), l, sizes, textOf(mem), 0, noData, &runState, &g) && g.installed);
        palette::configure(false, nullptr, nullptr);
        // The mapping stays: the gate's jump is in it.
    }
    {
        PaletteRepairLayout noSlot = l;
        noSlot.slotRepairRva = 0;
        refuses("palette dialog's repair isn't pinned", [](quint8*) {}, noSlot);
    }
    {
        PaletteRepairLayout moved = l;
        moved.callRva[3] = moved.callerRva[3] + kCallerSize; // outside its caller
        refuses("isn't inside", [](quint8*) {}, moved);
    }
    {
        quint8* mem = image();
        GuardState g;
        CHECK(!installPaletteGate(quintptr(mem), l, sizes, textOf(mem), 0, noData, nullptr, &g) &&
              g.why.contains("run state"));
        VirtualFree(mem, 0, MEM_RELEASE);
    }

    // A failed fifth write puts the first four back.
    {
        quint8* mem = image();
        const QByteArray before = snapshot(mem);
        s_writes = 0;
        s_failAt = 5;
        s_failUndo = false;
        GuardState g;
        CHECK(!installPaletteGate(quintptr(mem), l, sizes, textOf(mem), 0, noData, &runState, &g, failingWrite));
        CHECK(!g.installed && g.why.contains("writable") && snapshot(mem) == before && !palette::skipsNow());
        CHECK(callCaller(mem, 0) == 7);
        VirtualFree(mem, 0, MEM_RELEASE);
    }
    // ... and if they can't be put back, the gate stays in those four but never skips: the game's repair runs.
    {
        quint8* mem = image();
        s_writes = 0;
        s_failAt = 5;
        s_failUndo = true;
        runState = 5;
        GuardState g;
        CHECK(installPaletteGate(quintptr(mem), l, sizes, textOf(mem), 0, noData, &runState, &g, failingWrite));
        CHECK(g.installed && g.why.contains("partially") && !palette::skipsNow());
        {
            // Even with a listed server and a connection there, a gate that isn't live claims nothing.
            QObject standIn;
            palette::setServerReader(fakeReader);
            palette::setServerMode({kLocal}, &standIn, quint32(GetCurrentThreadId()));
            s_fakeState = connectedTo(kLocal, {kLocal});
            runState = 1;
            QString why;
            CHECK(!palette::serverModeNow(&why) && why.contains("aren't live"));
            palette::setServerMode({}, nullptr, 0);
            palette::setServerReader(nullptr);
            runState = 5;
        }
        const long passed = *palette::passedCounter();
        CHECK(callCaller(mem, 0) == 7 && callCaller(mem, 8) == 7);
        CHECK(*palette::passedCounter() == passed + 1); // caller 0 went through the gate, caller 8 didn't
        // The mapping stays: the gate's jump is still in it.
    }
    // A failed tenth write (the first palette-dialog call) puts all nine others back too.
    {
        quint8* mem = image();
        const QByteArray before = snapshot(mem);
        s_writes = 0;
        s_failAt = kPaletteRepairSites + 1;
        s_failUndo = false;
        GuardState g;
        CHECK(!installPaletteGate(quintptr(mem), l, sizes, textOf(mem), 0, noData, &runState, &g, failingWrite));
        CHECK(!g.installed && snapshot(mem) == before && !palette::skipsNow());
        VirtualFree(mem, 0, MEM_RELEASE);
    }
    s_failAt = 0;

    // Installed: in single player every call skips the repair; online, or in any other state, it runs.
    {
        quint8* mem = image();
        runState = 1;
        GuardState g;
        CHECK(installPaletteGate(quintptr(mem), l, sizes, textOf(mem), 0, noData, &runState, &g));
        CHECK(g.installed && g.why.isEmpty() && g.fired == palette::skippedCounter());
        CHECK(callsToRepairNone(mem));
        const long skipped0 = *palette::skippedCounter();
        for (int i = 0; i < kPaletteRepairSites; ++i)
            CHECK(callCaller(mem, i) == 7); // online: the game's repair
        CHECK(!palette::skipsNow() && *palette::skippedCounter() == skipped0);
        for (int state : {5, 6}) {
            runState = state;
            CHECK(palette::skipsNow());
            for (int i = 0; i < kPaletteRepairSites; ++i)
                CHECK(callCaller(mem, i) == 0); // single player: nothing repaired
        }
        CHECK(*palette::skippedCounter() == skipped0 + 2 * kPaletteRepairSites);
        // The palette dialog: 0 (nothing shrunk) in single player, the game's 9 otherwise.
        const long slot0 = *palette::slotSkippedCounter();
        for (int state : {5, 6}) {
            runState = state;
            for (int i = 0; i < kPaletteSlotSites; ++i)
                CHECK(callSlotCaller(mem, i) == 0);
        }
        CHECK(*palette::slotSkippedCounter() == slot0 + 2 * kPaletteSlotSites);
        for (int state : {0, 1, 4, 7}) {
            runState = state;
            for (int i = 0; i < kPaletteSlotSites; ++i)
                CHECK(callSlotCaller(mem, i) == 9);
        }
        CHECK(*palette::slotSkippedCounter() == slot0 + 2 * kPaletteSlotSites);
        CHECK(mem[kInnerCall] == 0xe8); // RepairTexturePalette's own call is left as it was

        // paletteFullSizeServers: online (state 1) on a listed private server, every repair is skipped; on any
        // other server, or when the connection can't be read for certain, the game's repair runs.
        QObject socketStandIn;
        palette::setServerReader(fakeReader);
        palette::setServerMode({kLocal}, &socketStandIn, quint32(GetCurrentThreadId()));
        runState = 1;
        auto allSkip = [&](bool skip) {
            bool ok = true;
            for (int i = 0; i < kPaletteRepairSites; ++i)
                ok = ok && callCaller(mem, i) == (skip ? 0 : 7);
            for (int i = 0; i < kPaletteSlotSites; ++i)
                ok = ok && callSlotCaller(mem, i) == (skip ? 0 : 9);
            return ok;
        };
        const long server0 = *palette::serverSkippedCounter();
        const long single0 = *palette::skippedCounter();
        s_fakeState = connectedTo(kLocal, {kLocal});
        CHECK(palette::skipsNow() && allSkip(true));
        CHECK(*palette::serverSkippedCounter() == server0 + kPaletteRepairSites + kPaletteSlotSites);
        CHECK(*palette::skippedCounter() == single0 && palette::lastServer() == kLocal); // counted as online skips
        // A reconnect from the listed server to the live one: the very next call repairs again.
        s_fakeState = connectedTo(kPublic, {kPublic});
        QString why;
        CHECK(!palette::serverModeNow(&why) && why.contains("isn't a private address") && allSkip(false));
        // Back on the listed server, but also connected elsewhere (the live login or chat): not certain.
        s_fakeState = connectedTo(kLocal, {kLocal, kPublic});
        CHECK(!palette::serverModeNow(&why) && why.contains("also connected to 203.0.113.7") && allSkip(false));
        // An unlisted private server.
        s_fakeState = connectedTo(kOther, {kOther});
        CHECK(!palette::serverModeNow(&why) && why.contains("isn't in paletteFullSizeServers") && allSkip(false));
        // An address that can't be read: the socket isn't connected, isn't IPv4, or Windows won't say.
        s_fakeState = connectedTo(kLocal, {kLocal});
        s_fakeState.socketConnected = false;
        CHECK(!palette::serverModeNow(&why) && why.contains("isn't connected") && allSkip(false));
        s_fakeState = connectedTo(0, {kLocal});
        CHECK(!palette::serverModeNow(&why) && why.contains("isn't an IPv4 address") && allSkip(false));
        s_fakeState = ServerModeInput();
        CHECK(!palette::serverModeNow(&why) && why.contains("can't read the game's scene connection") && allSkip(false));
        s_fakeState = connectedTo(kLocal, {kLocal});
        s_fakeState.tcpReadable = false;
        CHECK(!palette::serverModeNow(&why) && why.contains("from Windows") && allSkip(false));
        s_fakeState = connectedTo(kLocal, {kLocal});
        s_fakeState.tcpOtherFamily = true;
        CHECK(!palette::serverModeNow(&why) && why.contains("IPv6") && allSkip(false));
        s_fakeState = connectedTo(kLocal, {});
        CHECK(!palette::serverModeNow(&why) && why.contains("no connection") && allSkip(false));
        // Off the client's main thread it never skips online.
        s_fakeState = connectedTo(kLocal, {kLocal});
        {
            int fromThread = -1;
            std::thread t([&] { fromThread = callCaller(mem, 0); });
            t.join();
            CHECK(fromThread == 7 && allSkip(true));
        }
        // Offline the server list doesn't matter: single player skips whatever the connection says.
        s_fakeState = connectedTo(kPublic, {kPublic});
        runState = 5;
        CHECK(palette::skipsNow() && allSkip(true));
        // Nothing listed: online repairs as the game does.
        runState = 1;
        palette::setServerMode({}, &socketStandIn, quint32(GetCurrentThreadId()));
        s_fakeState = connectedTo(kLocal, {kLocal});
        CHECK(!palette::serverModeNow(&why) && why.contains("no servers listed") && allSkip(false));
        palette::setServerMode({}, nullptr, 0);
        palette::setServerReader(nullptr);
        {
            qint32 r;
            std::memcpy(&r, mem + kInnerCall + 1, 4);
            CHECK(qint64(kInnerCall) + 5 + r == qint64(kSlotRepair));
        }
        for (int state : {0, 2, 3, 4, 7, -1}) { // not single player, or not a state the game has: the repair
            runState = state;
            CHECK(!palette::skipsNow() && callCaller(mem, 3) == 7);
        }
        // Installed again on the patched code: refused, nothing written.
        GuardState again;
        const QByteArray before = snapshot(mem);
        CHECK(!installPaletteGate(quintptr(mem), l, sizes, textOf(mem), 0, noData, &runState, &again) &&
              again.why.contains("already patched") && snapshot(mem) == before);
    }
    // The switch off: no install, so the gate is never reached and the library copy repairs as the game does.
    palette::configure(false, &runState, nullptr);
    runState = 5;
    CHECK(!palette::skipsNow());
    palette::configure(false, nullptr, nullptr);

    // The server list: only private IPv4 literals are kept; a listed public peer still never passes.
    CHECK(isPrivateIPv4(kLocal) && isPrivateIPv4(kOther) && isPrivateIPv4((172u << 24) | (16u << 16) | 1u) &&
          isPrivateIPv4((172u << 24) | (31u << 16) | 1u));
    CHECK(!isPrivateIPv4((127u << 24) | 1u)); // loopback isn't accepted: most likely a tunnel to elsewhere
    CHECK(!isPrivateIPv4(kPublic) && !isPrivateIPv4((172u << 24) | (32u << 16) | 1u) &&
          !isPrivateIPv4((11u << 24) | 1u) && !isPrivateIPv4((192u << 24) | (169u << 16) | 1u));
    {
        QStringList notes;
        const QVector<quint32> kept = parsePaletteServers(
            {"10.0.1.8", "203.0.113.7", "server.example", "::1", "10.0.1.8", "192.168.1.20", "127.0.0.1"}, &notes);
        CHECK(kept == QVector<quint32>({kLocal, kOther}) && notes.size() == 4);
        CHECK(notes.join(" ").contains("203.0.113.7 isn't a private address"));
        CHECK(ipv4Text(kLocal) == "10.0.1.8");
        QString why;
        CHECK(serverModeSkips({kLocal}, connectedTo(kLocal, {kLocal, kLocal}), &why) && why.isEmpty());
        CHECK(!serverModeSkips({kPublic}, connectedTo(kPublic, {kPublic}), &why) && why.contains("isn't a private"));
        CHECK(!serverModeSkips({}, connectedTo(kLocal, {kLocal}), &why) && why.contains("no servers listed"));
    }
    CHECK(HookOptions().paletteFullSizeServers.isEmpty());
    {
        QString n;
        const HookOptions o = parseOptions(R"({"paletteFullSizeServers": ["10.0.1.8", 5]})", &n);
        CHECK(o.paletteFullSizeServers == QStringList({"10.0.1.8"}) && n.contains("isn't text"));
        CHECK(parseOptions(R"({"paletteFullSizeServers": "10.0.1.8"})", &n).paletteFullSizeServers.isEmpty() &&
              n.contains("isn't a list"));
        CHECK(o.toJson().value("paletteFullSizeServers").toArray().size() == 1);
    }

    // Requests wait while a modal window is up or the poll runs in a nested event loop (Minor 1).
    CHECK(!requestsWait(false, 1, 1));
    CHECK(requestsWait(true, 1, 1));
    CHECK(requestsWait(false, 2, 1));
    CHECK(!requestsWait(false, 1, 2));
    // Status never waits (review minor 1); everything else waits while busy.
    CHECK(requestRunsNow(true, true) && requestRunsNow(true, false));
    CHECK(!requestRunsNow(false, true) && requestRunsNow(false, false));
    // A request queued ahead of a status request (review 2, Important 1): the status is answered at once.
    {
        const RequestPlan busy = planRequests({false, true}, {false, false}, true);
        CHECK(busy.answerNow == QVector<int>({1}) && busy.run == -1 && busy.waiting);
        const RequestPlan idle = planRequests({false, true}, {false, false}, false);
        CHECK(idle.answerNow == QVector<int>({1}) && idle.run == 0 && !idle.waiting);
        // Several statuses around two queued requests: all answered, only the oldest other one runs, in order.
        const RequestPlan mixed = planRequests({true, false, true, false, true}, {false, false, false, false, false}, false);
        CHECK(mixed.answerNow == QVector<int>({0, 2, 4}) && mixed.run == 1);
        // A stale file is left for the expiry pass, status or not.
        const RequestPlan stale = planRequests({false, true, false}, {true, false, false}, false);
        CHECK(stale.answerNow == QVector<int>({1}) && stale.run == 2);
        CHECK(planRequests({}, {}, true).answerNow.isEmpty() && !planRequests({}, {}, true).waiting);
    }
}

static void testBindingOnInstalledClient()
{
    using namespace bindtest;
    const QString dir = QString::fromLocal8Bit(qgetenv("CLIENT_DIR"));
    QFile f(QDir(dir).filePath(QStringLiteral("OpenShores.exe")));
    if (dir.isEmpty() || !f.open(QIODevice::ReadOnly)) {
        std::printf("skipped: installed-client binding check (CLIENT_DIR has no OpenShores.exe)\n");
        return;
    }
    const QByteArray file = f.readAll();
    CoffSymbols syms;
    QString err;
    if (!syms.load(file, &err)) {
        std::printf("skipped: installed-client binding check (%s)\n", qPrintable(err));
        return;
    }
    const KnownBuild* kb = installedKnownBuild(file, syms, "binding");
    if (!kb)
        return;
    quint8* mem = mapImage(file);
    CHECK(mem != nullptr);
    if (!mem)
        return;
    const quintptr base = reinterpret_cast<quintptr>(mem);
    GameBinding g;
    const bool bound = g.bindImage(file, base);
    CHECK(bound);
    if (!bound)
        std::fprintf(stderr, "  binding refused: %s\n", qPrintable(g.refusal()));
    CHECK(g.ready() && g.knownBuild() && g.build() == kb);
    if (!g.knownBuild())
        return; // the image stays mapped: a guard's state may still point into it
    const QString asExpected = QStringLiteral("dry run: bytes as expected");

    // floraGuard: two DeleteGL loops, both patchable (fixed upstream in 2.0.9.6+).
    quintptr start = 0;
    int size = 0;
    QString why;
    CHECK(g.floraGuardTarget(&start, &size, &why));
    const int floraSites = findNullVaoSites(QByteArray(reinterpret_cast<const char*>(start), size), start).size();
    if (QByteArray(kb->label).contains("2.0.9.6")) {
        CHECK(floraSites == 0);
    } else {
        CHECK(floraSites == 2);
        GuardState flora;
        installNullVaoGuard(start, size, 2, &flora, dryWrite);
        CHECK(!flora.installed && flora.why == asExpected);
    }

    // buildingScanFix (fixed upstream in 2.0.9.6+).
    GuardState scan;
    if (!kb->buildingScan.funcRva) {
        CHECK(!g.buildingScanTarget(kb->buildingScan.funcRva, &size, &why));
    } else {
        CHECK(g.buildingScanTarget(kb->buildingScan.funcRva, &size, &why));
        installBuildingScanFix(base, kb->buildingScan, size, &scan, dryWrite);
        CHECK(!scan.installed && scan.why == asExpected);
    }

    // memoryLogHitch.
    GuardState mem2;
    CHECK(g.memoryLogTarget(kb->memoryLog.logLineRva, kb->memoryLog.threadCountRva, &size, &why));
    installMemoryLogFix(base, kb->memoryLog, size, threadCountCode(kb->memoryLog), &mem2, dryWrite);
    CHECK(!mem2.installed && mem2.why == asExpected);

    // smoothStarShafts.
    GuardState shaft;
    if (!kb->shafts.readyRva) { // a build without the -exp graphics: the feature must refuse
        CHECK(!g.shaftTarget(kb->shafts, &size, &why));
    } else {
        CHECK(g.shaftTarget(kb->shafts, &size, &why));
        installShaftSmoothing(base, kb->shafts, size, {true, 45, 0, 100}, &shaft, dryWrite);
        CHECK(!shaft.installed && shaft.why == asExpected);
        GuardState wisp;
        CHECK(g.wispTarget(kb->wisps, kb->shafts, &size, &why));
        installWispFix(base, kb->wisps, kb->shafts, size, &wisp, dryWrite);
        CHECK(!wisp.installed && wisp.why == asExpected);
        if (wisp.why != asExpected)
            std::fprintf(stderr, "  steadyDustWisps: %s (size %d)\n", qPrintable(wisp.why), size);
    }

    // skipCloudNoise (stand-in GL functions: nothing is drawn).
    const CloudNoiseLayout& c = kb->cloudNoise;
    int sizes[6] = {};
    if (!c.readyRva) { // not ported to this build: the feature must refuse
        CHECK(!g.cloudNoiseTargets(c.readyRva, c.createNoiseRva, c.createBlueRva, c.setCommonRva, c.nebulaRva,
                                   c.wormholeRva, sizes, &why));
    } else {
        CHECK(g.cloudNoiseTargets(c.readyRva, c.createNoiseRva, c.createBlueRva, c.setCommonRva, c.nebulaRva,
                                  c.wormholeRva, sizes, &why));
        CloudNoiseGl gl;
        gl.getIntegerv = glGetIntegervStub;
        gl.bindTexture = glBindTextureStub;
        gl.pixelStorei = glPixelStoreiStub;
        GuardState noise;
        installCloudNoiseSkip(base, c, sizes, gl, &noise, dryWrite);
        CHECK(!noise.installed && noise.why == asExpected);
    }

    // offlinePaletteFullSize: every pinned call site as expected, or refused where the build has no repair.
    {
        int psizes[kPaletteSizes] = {};
        QByteArray text;
        quint32 textRva = 0;
        QVector<QByteArray> pdata;
        const volatile int* runState = nullptr;
        why.clear();
        if (!kb->paletteRepair.repairRva) {
            CHECK(!g.paletteTargets(kb->paletteRepair, psizes, &text, &textRva, &pdata, &runState, &why) &&
                  why.contains("nothing to keep"));
        } else {
            const bool found = g.paletteTargets(kb->paletteRepair, psizes, &text, &textRva, &pdata, &runState, &why);
            CHECK(found && runState != nullptr && textRva == 0x1000 && text.size() > 0x1000000);
            if (!found)
                std::fprintf(stderr, "  paletteTargets: %s\n", qPrintable(why));
            GuardState pal;
            installPaletteGate(base, kb->paletteRepair, psizes, text, textRva, pdata, runState, &pal, dryWrite);
            CHECK(!pal.installed && pal.why == asExpected);
            if (pal.why != asExpected)
                std::fprintf(stderr, "  offlinePaletteFullSize: %s\n", qPrintable(pal.why));
            CHECK(!palette::skipsNow()); // a dry run never makes the gate live
            // paletteFullSizeLive's palette layout is pinned by the game's own repair, and the client's limit is
            // 256: AuDesignTex::MaxImageDimension is mov eax,0x100; ret.
            QString capWhy;
            CHECK(paletteCapPinned(text, textRva, kb->paletteRepair, &capWhy));
            if (!capWhy.isEmpty())
                std::fprintf(stderr, "  paletteFullSizeLive: %s\n", qPrintable(capWhy));
            if (kb->paletteRepair.repairRva == 0x1619560)
                CHECK(text.mid(0x160e280 - int(textRva), 6) == QByteArray::fromHex("b800010000c3"));
            QString sockWhy;
            CHECK(g.sceneSocketPinned(kb->paletteRepair, &sockWhy));
            if (!sockWhy.isEmpty())
                std::fprintf(stderr, "  scene socket: %s\n", qPrintable(sockWhy));
        }
    }

    // lateNebula patches nothing; a build it isn't checked in must refuse.
    why.clear();
    CHECK(g.checkLateNebula(&why) == (kb->nebula.sectorSky != 0));
    if (kb->nebula.sectorSky && !why.isEmpty())
        std::fprintf(stderr, "  lateNebula: %s\n", qPrintable(why));

    // keepDesignerOnline: AuModel::run check plus DaPerson::Tock ejection-gate dry run.
    why.clear();
    CHECK(g.checkKeepOnline(&why));
    if (!why.isEmpty())
        std::fprintf(stderr, "  keepDesignerOnline: %s\n", qPrintable(why));
    {
        DesignerExitTarget exitTarget;
        const volatile int* exitRunState = nullptr;
        why.clear();
        CHECK(g.designerExitTarget(&exitTarget, &exitRunState, &why) && exitRunState != nullptr);
        if (!why.isEmpty())
            std::fprintf(stderr, "  designerExitTarget: %s\n", qPrintable(why));
        GuardState exitGate;
        installDesignerExitGate(base, exitTarget, exitRunState, &exitGate, dryWrite);
        CHECK(!exitGate.installed && exitGate.why == asExpected);
        if (exitGate.why != asExpected)
            std::fprintf(stderr, "  designerExitGate: %s\n", qPrintable(exitGate.why));
        CHECK(!designerExit::live());
    }
    {
        CloakPanelTarget cloakTarget;
        why.clear();
        CHECK(g.cloakPanelTarget(&cloakTarget, &why));
        if (!why.isEmpty())
            std::fprintf(stderr, "  cloakPanelTarget: %s\n", qPrintable(why));
        GuardState cloak;
        installCloakPanelFix(base, cloakTarget, &cloak, dryWrite);
        CHECK(!cloak.installed && cloak.why == asExpected);
        if (cloak.why != asExpected)
            std::fprintf(stderr, "  cloakPanelFix: %s\n", qPrintable(cloak.why));
        CHECK(!cloakPanel::live());
    }
    why.clear();
    CHECK(g.checkTrashAll(&why));
    if (!why.isEmpty())
        std::fprintf(stderr, "  trashAll: %s\n", qPrintable(why));
    // The mapping is left in place: the cloud fix's state names CreateCloudNoise in it (never called here).
}

#include "../src/hullvolume.h"
#include "../src/hullvoxels.h"
#include "clientimage.h"
#include <QMap>
#include <QProgressDialog>
#include <random>

// --- hullVolumeFix (hullvolume.h, hullvoxels.h) -------------------------------------------------------------
namespace hulltest {
using namespace hullvoxels;

static void putD(quint8* p, int off, double d) { std::memcpy(p + off, &d, sizeof d); }

// The bit set: exact keys, so two doubles a bit apart are two points; 0.0 and -0.0 are one (as QMap's
// operator< sees them); a repeat changes nothing.
static void testVoxelSet()
{
    Voxels v;
    CHECK(v.count() == 0 && !v.contains(0, 0, 0));
    v.insert(1.5, 2.5, 3.5);
    v.insert(1.5, 2.5, 3.5);
    CHECK(v.count() == 1 && v.contains(1.5, 2.5, 3.5));
    const double next = std::nextafter(3.5, 4.0);
    v.insert(1.5, 2.5, next);
    CHECK(v.count() == 2 && v.contains(1.5, 2.5, next));
    v.insert(std::nextafter(1.5, 2.0), 2.5, 3.5);
    CHECK(v.count() == 3 && v.columns() == 2);
    v.insert(0.0, 0.0, -0.0);
    v.insert(-0.0, 0.0, 0.0);
    CHECK(v.count() == 4 && v.contains(-0.0, -0.0, -0.0));
    // A height first seen in a later column grows the earlier columns only when they need it.
    v.insert(9.0, 9.0, 1.0);
    v.insert(1.5, 2.5, 1.0);
    CHECK(v.count() == 6 && v.contains(1.5, 2.5, 1.0) && !v.contains(0.0, 0.0, 1.0));
    CHECK(v.heights() == 4);
}

// --- the client's own IsInside, run from a mapped copy of the exe, as the oracle for the matrices ------------
static QVector<QVector<double>> s_models; // the model matrix IsPointInSilhouette got, per call
struct PixelCall
{
    const void* image;
    int x, y;
};
static QVector<PixelCall> s_pixels;
static int s_size = 1 << 30; // image width and height
static bool s_pattern = false;
static const quint8* s_sil = nullptr;
static quintptr s_firstHeightReturn = 0; // where IsPointInSilhouette's first height() call returns to
static int fakeHeight(const void*, const double* model, quintptr ret)
{
    if (ret == s_firstHeightReturn) // its second call (the bounds check) has rbx = a pixel row, not the model
        s_models.append(QVector<double>(model, model + 16));
    return s_size;
}
static int fakeWidth(const void*) { return s_size; }
static quint32 fakePixel(const void* image, int x, int y)
{
    s_pixels.append({image, x, y});
    if (!s_pattern)
        return 0xffffffffu;
    const int plane = int(static_cast<const quint8*>(image) - s_sil);
    return ((x * 7 + y * 13 + plane) % 11) < 8 ? 0xffffffffu : 0xff000000u;
}
static bool fakeIsNull(const void*) { return false; }

// A client exe to test against: the installed one, or HOOK_TEST_EXES (paths separated by ';').
static QStringList clientExes()
{
    QStringList out;
    const QString dir = QString::fromLocal8Bit(qgetenv("CLIENT_DIR"));
    if (!dir.isEmpty())
        out << QDir(dir).filePath(QStringLiteral("OpenShores.exe"));
    for (const QString& p : QString::fromLocal8Bit(qgetenv("HOOK_TEST_EXES")).split(QLatin1Char(';'), Qt::SkipEmptyParts))
        out << p;
    return out;
}

static quint8* mapForMatrices(const QByteArray& file)
{
    // QImage::height is reached through a few bytes of ours that also pass IsPointInSilhouette's rbx, which holds
    // its `model` argument at the first call (mov rbx,r8 at its start, pinned by the function's hash), and the
    // return address, to tell that call from the later one.
    auto* thunk = static_cast<quint8*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    QByteArray t = QByteArray::fromHex("4889da" "4c8b0424" "48b8"); // mov rdx,rbx; mov r8,[rsp]; mov rax,imm64
    const quint64 fn = quint64(reinterpret_cast<quintptr>(&fakeHeight));
    t.append(reinterpret_cast<const char*>(&fn), 8);
    t.append(QByteArray::fromHex("ffe0")); // jmp rax
    std::memcpy(thunk, t.constData(), size_t(t.size()));
    return clientimage::map(file, [thunk](const char*, const char* name) -> void* {
        if (!std::strcmp(name, "_ZNK6QImage6heightEv"))
            return thunk;
        if (!std::strcmp(name, "_ZNK6QImage5widthEv"))
            return reinterpret_cast<void*>(&fakeWidth);
        if (!std::strcmp(name, "_ZNK6QImage5pixelEii"))
            return reinterpret_cast<void*>(&fakePixel);
        if (!std::strcmp(name, "_ZNK6QImage6isNullEv"))
            return reinterpret_cast<void*>(&fakeIsNull);
        return nullptr;
    });
}

// planeMatrices against the client's own IsInside, bit for bit, over silhouettes of every kind of position:
// centered on 0 on some axes, on the voxel grid, far out, tiny and huge. Then the version-B verdict for every
// point of small grids against the client's IsInside, with images whose pixels follow a pattern.
// The first client exe given whose build has a hullVolumeFix entry.
static const KnownBuild* hullClient(QByteArray* file, CoffSymbols* syms = nullptr)
{
    for (const QString& path : clientExes()) {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly))
            continue;
        const QByteArray bytes = f.readAll();
        CoffSymbols s;
        QString err;
        if (!s.load(bytes, &err))
            continue;
        const QString md5 = QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Md5).toHex());
        const KnownBuild* b = findKnownBuild(md5, s.timestamp());
        if (b && b->hullVolume.isInsideRva) {
            *file = bytes;
            if (syms)
                *syms = s;
            return b;
        }
    }
    return nullptr;
}

static void testMatricesAgainstClient()
{
    QByteArray file;
    const KnownBuild* kb = hullClient(&file);
    if (!kb) {
        std::printf("skipped: hull volume matrices against the client (no client build with hullVolumeFix)\n");
        return;
    }
    std::printf("hull volume matrices against %s\n", kb->label);
    const HullVolumeLayout& l = kb->hullVolume;
    quint8* mem = mapForMatrices(file);
    CHECK(mem != nullptr);
    if (!mem)
        return;
    // IsPointInSilhouette's first call: `call rsi` (QImage::height) at +0x7b, returning to +0x7d.
    CHECK(QByteArray(reinterpret_cast<const char*>(mem + l.pointInSilhouetteRva + 0x7b), 2) == QByteArray::fromHex("ffd6"));
    s_firstHeightReturn = reinterpret_cast<quintptr>(mem + l.pointInSilhouetteRva + 0x7d);
    MatrixConstants c{};
    CHECK(hullConstantsFromBlock(QByteArray(reinterpret_cast<const char*>(mem + l.constantsRva), kHullConstantsSize), &c));
    const MatrixConstants c209 = constants209();
    CHECK(std::memcmp(&c, &c209, sizeof c) == 0);
    auto isInside = reinterpret_cast<bool (*)(const void*, const double*)>(mem + l.isInsideRva);
    auto pointIn = reinterpret_cast<bool (*)(const double*, const void*, const Matrix*)>(mem + l.pointInSilhouetteRva);

    std::mt19937_64 rng(20261212);
    std::uniform_real_distribution<double> unit(0.0, 1.0);
    const double feet = 3.28083989501312;
    auto center = [&](int kind) {
        switch (kind) {
        case 0: return 0.0;
        case 1: return std::floor((unit(rng) - 0.5) * 2000) * feet / 2;
        case 2: return (unit(rng) - 0.5) * 5000;
        default: return (unit(rng) - 0.5) * 1e-3;
        }
    };
    quint8 sil[kSilhouetteSize + 0x10] = {};
    s_sil = sil;
    int compared = 0, differ = 0, pixelDiffer = 0;
    for (int n = 0; n < 20000; ++n) {
        double cen[3], half[3];
        for (int a = 0; a < 3; ++a) {
            cen[a] = center(int(rng() % 4));
            half[a] = (rng() % 3 == 0) ? std::floor(unit(rng) * 400) * feet / 2 + feet / 2 : 0.01 + unit(rng) * 2600;
        }
        if (rng() % 5 == 0) { // exactly symmetric, so Center() is exactly 0
            const int a = int(rng() % 3);
            cen[a] = 0.0;
        }
        putD(sil, kYZMax, cen[0] + half[0]);
        putD(sil, kYZMin, cen[0] - half[0]);
        putD(sil, kXZMax, cen[1] + half[1]);
        putD(sil, kXZMin, cen[1] - half[1]);
        putD(sil, kXYMax, cen[2] + half[2]);
        putD(sil, kXYMin, cen[2] - half[2]);
        double loc[3];
        for (int a = 0; a < 3; ++a)
            loc[a] = cen[a] + (unit(rng) - 0.5) * half[a];
        s_models.clear();
        s_pixels.clear();
        s_size = 1 << 30;
        s_pattern = false;
        const bool in = isInside(sil, loc);
        if (s_models.size() != 3 || !in) {
            ++differ;
            continue;
        }
        Matrix m[3];
        planeMatrices(sil, c, &m[0], &m[1], &m[2]);
        const QVector<PixelCall> clientPixels = s_pixels;
        for (int p = 0; p < 3; ++p) {
            ++compared;
            if (std::memcmp(m[p].m, s_models[p].constData(), 16 * sizeof(double)) != 0)
                ++differ;
        }
        // The client's IsPointInSilhouette with the hook's matrices lands on the same pixels.
        s_pixels.clear();
        const int images[3] = {kXYImage, kXZImage, kYZImage};
        for (int p = 0; p < 3; ++p)
            pointIn(loc, sil + images[p], &m[p]);
        for (int p = 0; p < 3 && p < s_pixels.size(); ++p)
            if (s_pixels[p].x != clientPixels[p].x || s_pixels[p].y != clientPixels[p].y ||
                s_pixels[p].image != clientPixels[p].image)
                ++pixelDiffer;
        if (s_pixels.size() != 3)
            ++pixelDiffer;
    }
    std::printf("  %d matrices compared with the client's, %d differ; %d pixel differences\n", compared, differ,
                pixelDiffer);
    CHECK(compared == 60000 && differ == 0 && pixelDiffer == 0);

    // Version B's verdict for every grid point, against the client's IsInside, with patterned images.
    GameFns fns;
    fns.pointInSilhouette = pointIn;
    fns.isInside = isInside;
    fns.imageIsNull = fakeIsNull;
    s_pattern = true;
    s_size = 160;
    quint64 points = 0, wrong = 0, inside = 0;
    for (int n = 0; n < 60; ++n) {
        double cen[3], half[3];
        for (int a = 0; a < 3; ++a) {
            cen[a] = n % 3 == 0 ? 0.0 : (unit(rng) - 0.5) * 3000;
            half[a] = 10 + unit(rng) * 50;
        }
        putD(sil, kYZMax, cen[0] + half[0]);
        putD(sil, kYZMin, cen[0] - half[0]);
        putD(sil, kXZMax, cen[1] + half[1]);
        putD(sil, kXZMin, cen[1] - half[1]);
        putD(sil, kXYMax, cen[2] + half[2]);
        putD(sil, kXYMin, cen[2] - half[2]);
        Grid g;
        for (int a = 0; a < 3; ++a) {
            g.min[a] = std::round((cen[a] - half[a]) / feet) * feet;
            g.n[a] = int(std::round(2 * half[a] / feet)) + 1;
        }
        g.size = feet;
        Classifier k;
        CHECK(k.setup(sil, g, c, fns));
        Voxels v;
        collect(sil, g, c, fns, v);
        quint64 here = 0;
        for (int ix = 0; ix < g.n[0]; ++ix)
            for (int iy = 0; iy < g.n[1]; ++iy)
                for (int iz = 0; iz < g.n[2]; ++iz) {
                    const double p[3] = {gridCoord(g, 0, ix), gridCoord(g, 1, iy), gridCoord(g, 2, iz)};
                    const bool want = isInside(sil, p);
                    ++points;
                    here += want;
                    wrong += k.inside(ix, iy, iz) != want;
                    if (want && !v.contains(p[0], p[1], p[2]))
                        ++wrong;
                }
        inside += here;
        wrong += v.count() != here;
    }
    std::printf("  version B against the client's IsInside: %llu points, %llu inside, %llu wrong\n",
                (unsigned long long)points, (unsigned long long)inside, (unsigned long long)wrong);
    CHECK(points > 100000 && inside > 1000 && wrong == 0);
    s_pattern = false;
}

// --- the grid points against the client's own loop ------------------------------------------------------------
// The client's triple loop in HullVolumeVoxels (2.0.9: 0x16b4a18 to 0x16b4b03, and its body at 0x16b4be0), run
// from a mapped copy of the exe with the inputs it has at the loop entry: [rsp+0x28] xvox, r13d yvox, edi zvox,
// xmm11 (min.x, min.y), xmm8 min.z, xmm7 the voxel size, xmm12 (size, size) (unpcklpd at 0x16b480d), xmm9 0.0
// (pxor at 0x16b482f), r12 the map. Its QMap findNode is replaced by a recorder that says "already there", so
// the loop asks nothing else and goes through every point; the end of the loop jumps back here.
asm(R"(
    .text
    .globl hulltest_runClientLoop
hulltest_runClientLoop:
    push %r15
    push %r14
    push %r13
    push %r12
    push %rbp
    push %rdi
    push %rsi
    push %rbx
    sub $0x258, %rsp
    movaps %xmm6, 0x1d0(%rsp)
    movaps %xmm7, 0x1e0(%rsp)
    movaps %xmm8, 0x1f0(%rsp)
    movaps %xmm9, 0x200(%rsp)
    movaps %xmm10, 0x210(%rsp)
    movaps %xmm11, 0x220(%rsp)
    movaps %xmm12, 0x230(%rsp)
    movaps %xmm13, 0x240(%rsp)
    mov %rcx, %rax
    movsd (%rax), %xmm11
    movhpd 8(%rax), %xmm11
    movsd 0x10(%rax), %xmm8
    movsd 0x18(%rax), %xmm7
    movapd %xmm7, %xmm12
    unpcklpd %xmm12, %xmm12
    pxor %xmm9, %xmm9
    mov 0x20(%rax), %ecx
    mov %ecx, 0x28(%rsp)
    mov 0x24(%rax), %r13d
    mov 0x28(%rax), %edi
    mov 0x30(%rax), %r12
    xor %r15d, %r15d
    jmp *0x38(%rax)
    .globl hulltest_clientLoopDone
hulltest_clientLoopDone:
    movaps 0x1d0(%rsp), %xmm6
    movaps 0x1e0(%rsp), %xmm7
    movaps 0x1f0(%rsp), %xmm8
    movaps 0x200(%rsp), %xmm9
    movaps 0x210(%rsp), %xmm10
    movaps 0x220(%rsp), %xmm11
    movaps 0x230(%rsp), %xmm12
    movaps 0x240(%rsp), %xmm13
    add $0x258, %rsp
    pop %rbx
    pop %rsi
    pop %rdi
    pop %rbp
    pop %r12
    pop %r13
    pop %r14
    pop %r15
    ret
)");
extern "C" void hulltest_runClientLoop(const void* ctx);
extern "C" void hulltest_clientLoopDone();

struct LoopCtx
{
    double minX, minY, minZ, size;
    int n[3];
    int pad;
    void* map;
    void* loop;
};
struct Key
{
    double v[3];
};
static QVector<Key> s_keys;
static void* recordKey(void*, const double* key)
{
    s_keys.append(Key{{key[0], key[1], key[2]}});
    return reinterpret_cast<void*>(1);
}
static void jumpTo(quint8* at, const void* to) // movabs rax, to; jmp rax
{
    QByteArray b = QByteArray::fromHex("48b8");
    const quint64 a = quint64(reinterpret_cast<quintptr>(to));
    b.append(reinterpret_cast<const char*>(&a), 8);
    b.append(QByteArray::fromHex("ffe0"));
    std::memcpy(at, b.constData(), size_t(b.size()));
}

static QVector<Key> s_asked;
static double s_firstX = 0;
static const quint8* s_gridSil = nullptr;
static bool fakePlaneYZFirstOnly(const double* loc, const void* image, const Matrix*)
{
    // The YZ outline says "inside" only at the first x, so every point with more than one x is asked.
    return image != s_gridSil + kYZImage || loc[0] == s_firstX;
}
static bool fakePlaneAll(const double*, const void*, const Matrix*) { return true; }
static bool recordAsk(const void*, const double* loc)
{
    s_asked.append(Key{{loc[0], loc[1], loc[2]}});
    return true;
}
static bool fakeNotNull(const void*) { return false; }

// gridCoord, and the keys and test points hullvoxels::collect makes, bit for bit against the points the client's
// own loop makes, over grids of every kind of corner: on the voxel grid as the client rounds it (cvttsd2si, then
// times the size), arbitrary doubles, near 0, far out, and long runs on one axis (indices up to 1,700).
static void testGridAgainstClient()
{
    QByteArray file;
    CoffSymbols syms;
    const KnownBuild* kb = hullClient(&file, &syms);
    if (!kb) {
        std::printf("skipped: hull volume grid points against the client (no client build with hullVolumeFix)\n");
        return;
    }
    const HullVolumeLayout& l = kb->hullVolume;
    const quint32 findNode = syms.rva(QByteArray("_ZNK8QMapDataI7AuPointbE8findNodeERKS0_"));
    CHECK(findNode != 0);
    quint8* mem = clientimage::map(file, [](const char*, const char*) -> void* { return nullptr; });
    CHECK(mem != nullptr);
    if (!mem || !findNode)
        return;
    // The loop as pinned, and the two calls to findNode in it (both paths: size 0 and not).
    CHECK(QByteArray(reinterpret_cast<const char*>(mem + l.loopRva), kHullLoopSiteSize).toHex() == QByteArray(l.loopSite));
    jumpTo(mem + findNode, reinterpret_cast<const void*>(&recordKey));
    jumpTo(mem + l.loopDoneRva, reinterpret_cast<const void*>(&hulltest_clientLoopDone));
    FlushInstructionCache(GetCurrentProcess(), mem, 0);

    std::mt19937_64 rng(20261213);
    std::uniform_real_distribution<double> unit(0.0, 1.0);
    const double feet = 3.28083989501312;
    auto corner = [&](int kind) {
        switch (kind) {
        case 0: { // as HullVolumeVoxels rounds the box corner: int(v / size) * size
            const double v = (unit(rng) - 0.5) * 6000;
            return double(int(v / feet)) * feet;
        }
        case 1: return (unit(rng) - 0.5) * 6000;
        case 2: return (unit(rng) - 0.5) * 1e-6;
        case 3: return 0.0;
        default: return (unit(rng) - 0.5) * 1e7;
        }
    };
    alignas(16) quint8 sil[kSilhouetteSize] = {};
    s_gridSil = sil;
    putD(sil, kYZMax, 1e300);
    putD(sil, kYZMin, -1e300);
    putD(sil, kXZMax, 1e300);
    putD(sil, kXZMin, -1e300);
    putD(sil, kXYMax, 1e300);
    putD(sil, kXYMin, -1e300);
    const MatrixConstants c = constants209();
    void* mapD = nullptr;
    quint64 points = 0, gridDiffer = 0, keyDiffer = 0, askDiffer = 0;
    for (int n = 0; n < 160; ++n) {
        Grid g;
        g.size = feet;
        for (int a = 0; a < 3; ++a) {
            g.min[a] = corner(int(rng() % 5));
            g.n[a] = 1 + int(rng() % 24);
        }
        if (n % 8 == 0)
            g.n[n / 8 % 3] = 1700;
        LoopCtx ctx{g.min[0], g.min[1], g.min[2], g.size, {g.n[0], g.n[1], g.n[2]}, 0, &mapD, mem + l.loopRva};
        s_keys.clear();
        hulltest_runClientLoop(&ctx);
        const int total = g.n[0] * g.n[1] * g.n[2];
        CHECK(s_keys.size() == total);
        if (s_keys.size() != total)
            continue;
        points += quint64(total);
        // gridCoord, in the client's order (x outer, then y, then z).
        int at = 0;
        for (int ix = 0; ix < g.n[0]; ++ix)
            for (int iy = 0; iy < g.n[1]; ++iy)
                for (int iz = 0; iz < g.n[2]; ++iz, ++at) {
                    const double p[3] = {gridCoord(g, 0, ix), gridCoord(g, 1, iy), gridCoord(g, 2, iz)};
                    gridDiffer += std::memcmp(p, s_keys[at].v, sizeof p) != 0;
                }
        // collect, as compiled in hullvoxels.cpp: every point settled inside; the keys are the client's.
        GameFns fns;
        fns.pointInSilhouette = fakePlaneAll;
        fns.isInside = recordAsk;
        fns.imageIsNull = fakeNotNull;
        Voxels v;
        collect(sil, g, c, fns, v);
        keyDiffer += v.count() != quint32(total);
        for (const Key& k : s_keys)
            keyDiffer += !v.contains(k.v[0], k.v[1], k.v[2]);
        // Every point asked of IsInside: the points it is asked at are the client's, in the client's order.
        s_firstX = gridCoord(g, 0, 0);
        fns.pointInSilhouette = fakePlaneYZFirstOnly;
        s_asked.clear();
        Voxels w;
        Stats st;
        collect(sil, g, c, fns, w, &st);
        if (g.n[0] > 1) {
            askDiffer += s_asked.size() != total || st.asked != quint64(total);
            for (int i = 0; i < s_asked.size() && i < total; ++i)
                askDiffer += std::memcmp(s_asked[i].v, s_keys[i].v, sizeof(Key)) != 0;
        }
        keyDiffer += w.count() != quint32(total);
    }
    std::printf("hull volume grid points against the client's loop (%s): %llu points; gridCoord %llu differ, "
                "collect's keys %llu differ, IsInside points %llu differ\n",
                kb->label, (unsigned long long)points, (unsigned long long)gridDiffer,
                (unsigned long long)keyDiffer, (unsigned long long)askDiffer);
    CHECK(points > 1000000 && gridDiffer == 0 && keyDiffer == 0 && askDiffer == 0);
    s_keys = QVector<Key>();
    s_asked = QVector<Key>();
}

// --- the whole fix on a stand-in image: the detours, the loop stub, the registered map, the count --------------
struct Params
{
    int n[3];
    int pad;
    double voxelSize;
};
using VoxFn = int (*)(const void* sil, const double* mymin, void* map, const Params* p);
static VoxFn s_vox = nullptr;
struct TestPoint
{
    double x, y, z;
    bool operator<(const TestPoint& o) const // AuPoint::operator<: z, then y, then x
    {
        if (z != o.z)
            return z < o.z;
        if (y != o.y)
            return y < o.y;
        return x < o.x;
    }
};
struct FakePart
{
    const void* const* vtable;
    const quint8* sil;
    double mymin[3];
    int n[3];
    bool omitted;
    quint32 silVol;
    QVector<TestPoint> direct; // points the "client" puts in the map itself (a one-point hull)
    int lastPath;
    double voxelSize = 0;      // if set, the size this part's HullVolumeVoxels is "called" with instead
};
static int s_calls = 0;
static bool fakeIsOmitted(const void* part) { return static_cast<const FakePart*>(part)->omitted; }
static quint32 fakeVoxels(const void* part, quint16, const void*, void* map, double voxelSize)
{
    auto* p = const_cast<FakePart*>(static_cast<const FakePart*>(part));
    ++s_calls;
    for (const TestPoint& t : p->direct)
        reinterpret_cast<QMap<TestPoint, bool>*>(map)->insert(t, true);
    if (p->n[0] >= 0) {
        Params prm{{p->n[0], p->n[1], p->n[2]}, 0, p->voxelSize ? p->voxelSize : voxelSize};
        p->lastPath = s_vox(p->sil, p->mymin, map, &prm);
    }
    return p->silVol;
}
// When s_walk is set, the first call records the stack as the x64 unwinder walks it, as a debugger or a crash
// dump does: RtlLookupFunctionEntry (the registered unwind data, the loop stub's included) and RtlVirtualUnwind,
// frame by frame, until a frame has no unwind data.
static bool s_walk = false;
static QVector<void*> s_frames;
static bool fakePointIn(const double*, const void*, const Matrix*)
{
    if (s_walk && s_frames.isEmpty()) {
        CONTEXT ctx;
        RtlCaptureContext(&ctx);
        for (int k = 0; k < 64 && ctx.Rip; ++k) {
            s_frames.append(reinterpret_cast<void*>(quintptr(ctx.Rip)));
            DWORD64 imageBase = 0;
            PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(ctx.Rip, &imageBase, nullptr);
            if (!f)
                break;
            void* handlerData = nullptr;
            DWORD64 establisher = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, ctx.Rip, f, &ctx, &handlerData, &establisher, nullptr);
        }
    }
    return true;
}
static bool fakeIsInsideAll(const void*, const double*) { return true; }
static const quint8* s_plan = nullptr;
static const quint8* fakeOldPlan(const void*) { return s_plan; }
static double s_ext = 100;
static void fakeExtents(const void*, double* min, double* max)
{
    for (int a = 0; a < 3; ++a) {
        min[a] = 0;
        max[a] = s_ext;
    }
}
static int s_dtors = 0;
static void fakeMapDtor(void* map)
{
    ++s_dtors;
    reinterpret_cast<QMap<TestPoint, bool>*>(map)->~QMap();
}

static int s_writes = 0, s_failAt = -1, s_failAt2 = -1;
static bool countingWrite(quintptr at, const QByteArray& expect, const QByteArray& bytes, QString* why)
{
    const int n = s_writes++;
    if (n == s_failAt || n == s_failAt2) {
        *why = QStringLiteral("test: this write fails");
        return false;
    }
    return codepatch::writeChecked(at, expect, bytes, why);
}

struct StandIn
{
    quint8* mem = nullptr;
    HullVolumeLayout l{};
    int sizes[kHullHashedFunctions] = {};
    QByteArray hashes[kHullHashedFunctions];
    QByteArray siteHex, constHex;
    QByteArray unwind, unwindHex; // the stand-in HullVolumeVoxels' unwind info, as hullUnwindInfo gives it
};

static void put32(QByteArray& b, qint32 v) { b.append(reinterpret_cast<const char*>(&v), 4); }
static void thunkAt(quint8* mem, quint32 rva, const void* fn)
{
    QByteArray t = QByteArray::fromHex("ff2500000000");
    const quint64 a = quint64(reinterpret_cast<quintptr>(fn));
    t.append(reinterpret_cast<const char*>(&a), 8);
    std::memcpy(mem + rva, t.constData(), size_t(t.size()));
}
static void callsAt(quint8* mem, quint32 rva, int at, quint32 target, int n)
{
    for (int i = 0; i < n; ++i) {
        QByteArray c(1, char(0xe8));
        put32(c, qint32(qint64(target) - qint64(rva + at + i * 5 + 5)));
        std::memcpy(mem + rva + at + i * 5, c.constData(), 5);
    }
}

static StandIn standIn()
{
    StandIn s;
    s.mem = static_cast<quint8*>(VirtualAlloc(nullptr, 0x3000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    quint8* m = s.mem;
    std::memset(m, 0xcc, 0x3000);
    HullVolumeLayout& l = s.l;
    l.hullVolumeProgressRva = 0x100;
    l.hullVolumeRva = 0x180;
    l.voxelsRva = 0x200;
    l.isInsidePartRva = 0x500;
    l.isInsideRva = 0x580;
    l.pointInSilhouetteRva = 0x5a0;
    l.oldPlanRva = 0x5c0;
    l.hullExtentsRva = 0x5e0;
    l.mapDtorRva = 0x600;
    l.constantsRva = 0x700;
    l.feetRva = 0x800;
    l.cubicRva = 0x808;
    for (quint32 rva : {0x100u, 0x180u}) { // ret, then (never run) the calls the installer looks for
        m[rva] = 0xc3;
        callsAt(m, rva, 1, l.oldPlanRva, 1);
        callsAt(m, rva, 6, l.hullExtentsRva, 1);
        callsAt(m, rva, 11, l.mapDtorRva, 1);
    }
    m[0x500] = 0xc3;
    callsAt(m, 0x500, 1, l.pointInSilhouetteRva, 3);
    thunkAt(m, l.isInsideRva, reinterpret_cast<const void*>(&fakeIsInsideAll));
    thunkAt(m, l.pointInSilhouetteRva, reinterpret_cast<const void*>(&fakePointIn));
    thunkAt(m, l.oldPlanRva, reinterpret_cast<const void*>(&fakeOldPlan));
    thunkAt(m, l.hullExtentsRva, reinterpret_cast<const void*>(&fakeExtents));
    thunkAt(m, l.mapDtorRva, reinterpret_cast<const void*>(&fakeMapDtor));
    // HullVolumeVoxels stand-in: sets up the loop's inputs where the client has them, then the pinned loop entry.
    // (rcx sil, rdx mymin, r8 map, r9 Params*) -> 2 if the client's loop would run, 1 if it is skipped or done.
    QByteArray f = QByteArray::fromHex(
        "4157415641554154555756" "53"      // push r15 .. rbx
        "4881ec58020000"                   // sub rsp,0x258
        "0f29bc24e0010000"                 // movaps [rsp+0x1e0],xmm7
        "440f299424f0010000"               // movaps [rsp+0x1f0],xmm10
        "4989cf" "4d89c4"                  // mov r15,rcx; mov r12,r8
        "418b01" "89442428"                // mov eax,[r9]; mov [rsp+0x28],eax
        "458b6904" "418b7908"              // mov r13d,[r9+4]; mov edi,[r9+8]
        "f2410f107910"                     // movsd xmm7,[r9+0x10]
        "f20f1002" "f20f11442470"          // mymin.x -> [rsp+0x70]
        "f20f104208" "f20f11442478"        // mymin.y -> [rsp+0x78]
        "f20f104210" "f20f11842480000000"); // mymin.z -> [rsp+0x80]
    const int siteAt = f.size();
    const QByteArray siteHead = QByteArray::fromHex("8b44242866450fefd24c8d74246f85c00f8e");
    f.append(siteHead);
    const int jleRel = f.size();
    put32(f, 0);
    const int bodyAt = f.size();
    f.append(QByteArray::fromHex("b802000000" "eb05")); // body: mov eax,2; jmp epilogue
    const int doneAt = f.size();
    f.append(QByteArray::fromHex("b801000000"));         // done: mov eax,1
    f.append(QByteArray::fromHex("0f28bc24e0010000" "440f289424f0010000" "4881c458020000"
                                 "5b5e5f5d415c415d415e415f" "c3"));
    const qint32 rel = qint32(doneAt - (jleRel + 4));
    std::memcpy(f.data() + jleRel, &rel, 4);
    std::memcpy(m + l.voxelsRva, f.constData(), size_t(f.size()));
    callsAt(m, l.voxelsRva, f.size(), l.isInsideRva, 3);
    // Its unwind info, registered as the exe's .pdata would have it: prolog 0x24, 14 slots: xmm10 and xmm7
    // saved at +0x1f0 and +0x1e0, sub rsp,0x258, the eight pushes.
    s.unwindHex = "01240e00" "24a81f00" "1b781e00" "13014b00" "0c30" "0b60" "0a70" "0950" "08c0" "06d0" "04e0" "02f0";
    s.unwind = QByteArray::fromHex(s.unwindHex);
    l.voxelsUnwind = s.unwindHex.constData();
    std::memcpy(m + 0x900, s.unwind.constData(), size_t(s.unwind.size()));
    auto* fn = reinterpret_cast<RUNTIME_FUNCTION*>(m + 0x980);
    fn->BeginAddress = l.voxelsRva;
    fn->EndAddress = l.voxelsRva + quint32(f.size());
    fn->UnwindData = 0x900;
    CHECK(RtlAddFunctionTable(fn, 1, DWORD64(reinterpret_cast<quintptr>(m))));
    l.loopRva = l.voxelsRva + quint32(siteAt);
    l.loopBodyRva = l.voxelsRva + quint32(bodyAt);
    l.loopDoneRva = l.voxelsRva + quint32(doneAt);
    CHECK(bodyAt - siteAt == kHullLoopSiteSize);
    s.siteHex = QByteArray(reinterpret_cast<const char*>(m + l.loopRva), kHullLoopSiteSize).toHex();
    l.loopSite = s.siteHex.constData();
    int nb = 0;
    const KnownBuild* kbs = knownBuilds(&nb);
    for (int i = 0; i < nb; ++i)
        if (kbs[i].hullVolume.constants)
            s.constHex = QByteArray(kbs[i].hullVolume.constants);
    l.constants = s.constHex.constData();
    const QByteArray block = QByteArray::fromHex(s.constHex);
    std::memcpy(m + l.constantsRva, block.constData(), size_t(block.size()));
    putD(m, int(l.feetRva), 3.28083989501312);
    putD(m, int(l.cubicRva), 0.0283168466);
    s_vox = reinterpret_cast<VoxFn>(m + l.voxelsRva);
    const quint32 rvas[kHullHashedFunctions] = {l.hullVolumeProgressRva, l.hullVolumeRva, l.voxelsRva,
                                                l.isInsidePartRva, l.isInsideRva, l.pointInSilhouetteRva};
    const int sizes[kHullHashedFunctions] = {0x40, 0x40, 0x200, 0x40, 0x20, 0x20};
    for (int i = 0; i < kHullHashedFunctions; ++i) {
        s.sizes[i] = sizes[i];
        s.hashes[i] = QCryptographicHash::hash(QByteArray(reinterpret_cast<const char*>(m + rvas[i]), sizes[i]),
                                               QCryptographicHash::Sha256).toHex();
        l.hashes[i] = s.hashes[i].constData();
    }
    return s;
}

static void testFixOnStandIn()
{
    StandIn s = standIn();
    const quintptr base = reinterpret_cast<quintptr>(s.mem);
    using Plain = quint32 (*)(const void* parts);
    using WithProgress = quint32 (*)(const void* parts, QProgressDialog* progress);
    const QByteArray before(reinterpret_cast<const char*>(s.mem), 0x1000);

    // Refusals write nothing.
    {
        GuardState g;
        HullVolumeLayout off{};
        CHECK(!installHullVolumeFix(base, off, s.sizes, s.unwind, &g) && g.why.contains("hasn't been checked"));
        StandIn t = s;
        QByteArray wrongHash = s.hashes[3];
        wrongHash[0] = wrongHash[0] == '0' ? '1' : '0';
        t.l.hashes[3] = wrongHash.constData();
        CHECK(!installHullVolumeFix(base, t.l, s.sizes, s.unwind, &g) && g.why.contains("IsInside [clone .part.0]"));
        t = s;
        t.l.loopDoneRva += 1;
        CHECK(!installHullVolumeFix(base, t.l, s.sizes, s.unwind, &g) && g.why.contains("exit"));
        t = s;
        t.l.oldPlanRva = 0x620; // nothing calls it
        CHECK(!installHullVolumeFix(base, t.l, s.sizes, s.unwind, &g) && g.why.contains("pinned functions"));
        double cubic = 0.0283168467;
        std::memcpy(s.mem + s.l.cubicRva, &cubic, 8);
        CHECK(!installHullVolumeFix(base, s.l, s.sizes, s.unwind, &g) && g.why.contains("cubic"));
        putD(s.mem, int(s.l.cubicRva), 0.0283168466);
        // HullVolumeVoxels' unwind info: missing, or not the pinned bytes.
        CHECK(!installHullVolumeFix(base, s.l, s.sizes, QByteArray(), &g) && g.why.contains("unwind"));
        QByteArray otherUnwind = s.unwind;
        otherUnwind[1] = char(0x25);
        CHECK(!installHullVolumeFix(base, s.l, s.sizes, otherUnwind, &g) && g.why.contains("unwind"));
        // A write that fails puts back the ones before it.
        s_writes = 0;
        s_failAt = 2;
        CHECK(!installHullVolumeFix(base, s.l, s.sizes, s.unwind, &g, countingWrite) && g.why.contains("this write fails"));
        CHECK(s_writes == 5); // writes 0 and 1 made, 2 fails, then 1 and 0 put back
        CHECK(std::memcmp(before.constData(), s.mem, 0x1000) == 0);
        s_failAt = -1;
        // A partial install (a write fails and so does putting an earlier one back), on a stand-in of its own:
        // installed, and the counters are reported as for a full install.
        const VoxFn keep = s_vox; // standIn() points s_vox at its own copy
        StandIn u = standIn();
        s_vox = keep;
        GuardState pg;
        s_writes = 0;
        s_failAt = 2;
        s_failAt2 = 3;
        CHECK(installHullVolumeFix(reinterpret_cast<quintptr>(u.mem), u.l, u.sizes, u.unwind, &pg, countingWrite) &&
              pg.installed && pg.why.contains("partially") && pg.fired == hullvolume::runsCounter() && pg.details);
        CHECK(pg.toJson().contains(QStringLiteral("fired")) && pg.toJson().contains(QStringLiteral("hullLoopsFast")));
        s_failAt = s_failAt2 = -1;
    }

    // Before the fix: the stand-in's loop is the client's (2), and no loop at all when xvox is 0 (1).
    void* unregistered = const_cast<QMapDataBase*>(&QMapDataBase::shared_null);
    const double mymin[3] = {0, 0, 0};
    quint8 sil[kSilhouetteSize] = {};
    Params p{{2, 2, 2}, 0, 3.28083989501312};
    CHECK(s_vox(sil, mymin, &unregistered, &p) == 2);

    GuardState g;
    s_writes = 0;
    CHECK(installHullVolumeFix(base, s.l, s.sizes, s.unwind, &g, countingWrite) && g.installed && g.why.isEmpty());
    CHECK(g.fired == hullvolume::runsCounter() && g.toJson().contains(QStringLiteral("hullLoopsHandedBack")));
    CHECK(s_writes == 3 && s.mem[s.l.loopRva] == 0xe9 && s.mem[s.l.hullVolumeRva] == 0xe9 &&
          s.mem[s.l.hullVolumeProgressRva] == 0xe9);

    // An unregistered map: the hook hands the loop back to the client.
    const long passed = *hullvolume::passedCounter();
    CHECK(s_vox(sil, mymin, &unregistered, &p) == 2);
    p.n[0] = 0;
    CHECK(s_vox(sil, mymin, &unregistered, &p) == 1);
    CHECK(*hullvolume::passedCounter() == passed + 2);
    CHECK(hullvolume::statusDetails().value(QStringLiteral("handedBackWhy")).toString() ==
          hullvolume::passReasonText(hullvolume::NotRegistered));
    CHECK(g.toJson().value(QStringLiteral("hullLoopsHandedBack")).toInt() == int(*hullvolume::passedCounter()));

    // The whole HullVolume through the patched entries: three hulls (one omitted), two overlapping grids and a
    // one-point hull the "client" puts in the map itself, one of whose points is also in a grid.
    alignas(16) quint8 realSil[kSilhouetteSize] = {};
    new (realSil + kXYImage) QImage(4, 4, QImage::Format_Mono);
    new (realSil + kXZImage) QImage(4, 4, QImage::Format_Mono);
    new (realSil + kYZImage) QImage(4, 4, QImage::Format_Mono);
    putD(realSil, kYZMax, 1e9);
    putD(realSil, kYZMin, -1e9);
    putD(realSil, kXZMax, 1e9);
    putD(realSil, kXZMin, -1e9);
    putD(realSil, kXYMax, 1e9);
    putD(realSil, kXYMin, -1e9);
    static void* vtable[0x600 / 8] = {};
    vtable[kPartIsOmittedSlot / 8] = reinterpret_cast<void*>(&fakeIsOmitted);
    vtable[kPartHullVolumeVoxelsSlot / 8] = reinterpret_cast<void*>(&fakeVoxels);
    const double feet = 3.28083989501312;
    FakePart a{vtable, realSil, {0, 0, 0}, {3, 3, 3}, false, 1000, {}, 0};
    FakePart b{vtable, realSil, {feet, 0, 0}, {3, 3, 3}, false, 1000, {}, 0};
    FakePart one{vtable, realSil, {0, 0, 0}, {-1, 0, 0}, false, 1000, {{100, 100, 100}, {0, 0, 0}}, 0};
    FakePart omitted{vtable, realSil, {50, 50, 50}, {3, 3, 3}, true, 1000, {}, 0};
    QHash<quint16, void*> parts;
    parts.insert(1, &a);
    parts.insert(2, &b);
    parts.insert(3, &one);
    parts.insert(4, &omitted);
    auto plain = reinterpret_cast<Plain>(s.mem + s.l.hullVolumeRva);
    auto withProgress = reinterpret_cast<WithProgress>(s.mem + s.l.hullVolumeProgressRva);
    s_calls = 0;
    s_dtors = 0;
    s_ext = 100; // box 1,000,000 cubic feet = 28,317 m3: the voxels are the smallest
    const long hulls = *hullvolume::hullsCounter();
    const long done = *hullvolume::doneCounter();
    s_frames.clear();
    s_walk = true;
    CHECK(plain(&parts) == 37); // 4 x 3 x 3 from the two grids, plus (100,100,100)
    s_walk = false;
    CHECK(s_calls == 3 && s_dtors == 1 && a.lastPath == 1 && b.lastPath == 1);
    CHECK(*hullvolume::hullsCounter() == hulls + 2);
    CHECK(*hullvolume::doneCounter() == done + 1);
    {
        const hullvolume::LastRun r = hullvolume::lastRun();
        CHECK(r.result == 37 && r.voxels == 37 && r.hulls == 2 && r.passed == 0 && !r.canceled);
    }
    // The stack as Windows walks it from inside the hook's loop: through the loop stub (its unwind data), then
    // the stand-in HullVolumeVoxels' frame, to the function that called it (fakeVoxels), and on to this test.
    {
        int stubAt = -1;
        for (int i = 0; i < s_frames.size(); ++i) {
            DWORD64 imageBase = 0;
            const RUNTIME_FUNCTION* f = RtlLookupFunctionEntry(DWORD64(reinterpret_cast<quintptr>(s_frames[i])),
                                                               &imageBase, nullptr);
            if (f && f->BeginAddress == 0 && imageBase != reinterpret_cast<quintptr>(s.mem)) { // the stub's
                stubAt = i;
                break;
            }
        }
        CHECK(stubAt > 0 && stubAt + 2 < s_frames.size());
        if (stubAt > 0 && stubAt + 2 < s_frames.size()) {
            DWORD64 imageBase = 0;
            const RUNTIME_FUNCTION* f = RtlLookupFunctionEntry(DWORD64(reinterpret_cast<quintptr>(s_frames[stubAt + 1])),
                                                               &imageBase, nullptr);
            CHECK(f && imageBase + f->BeginAddress == DWORD64(reinterpret_cast<quintptr>(&fakeVoxels)));
        }
    }
    // A part whose loop gets another voxel size: handed back, and the count says so.
    {
        FakePart odd{vtable, realSil, {0, 0, 0}, {2, 2, 2}, false, 1000, {}, 0, 2.0};
        QHash<quint16, void*> oddParts;
        oddParts.insert(1, &odd);
        plain(&oddParts);
        const hullvolume::LastRun r = hullvolume::lastRun();
        CHECK(odd.lastPath == 2 && r.passed == 1 && r.hulls == 0 && r.passReason == hullvolume::OtherVoxelSize);
        CHECK(hullvolume::statusDetails().value(QStringLiteral("handedBackWhy")).toString().contains("voxel size"));
    }
    s_ext = 10; // box 1,000 cubic feet: ceil(28.3) = 29
    CHECK(plain(&parts) == 29);
    s_ext = 1000; // sum of the hulls (3,000) is smallest
    a.silVol = b.silVol = one.silVol = 1;
    CHECK(plain(&parts) == 3);
    a.silVol = b.silVol = one.silVol = 1000;
    s_ext = 100;
    {
        QProgressDialog progress;
        progress.setRange(0, 100);
        progress.setValue(0);
        CHECK(withProgress(&parts, &progress) == 37 && progress.value() == 4);
        progress.cancel();
        progress.setRange(0, 100);
        s_calls = 0;
        s_dtors = 0;
        CHECK(withProgress(&parts, &progress) == 0 && s_dtors == 1 && s_calls <= 1);
        CHECK(hullvolume::lastRun().canceled);
    }
    // A compact old plan: its own figure, nothing else runs.
    quint8 plan[0x200] = {};
    plan[kOldPlanIsCompact] = 1;
    const quint32 planVol = 4321;
    std::memcpy(plan + kOldPlanHullVolume, &planVol, 4);
    s_plan = plan;
    s_calls = 0;
    CHECK(plain(&parts) == 4321 && s_calls == 0);
    s_plan = nullptr;
    // Outside a HullVolume the loop is still the client's.
    p.n[0] = 2;
    CHECK(s_vox(sil, mymin, &unregistered, &p) == 2);
    for (int off : {kXYImage, kXZImage, kYZImage})
        reinterpret_cast<QImage*>(realSil + off)->~QImage();
}

// Every pin against each client file it is given: the 2.0.9 entry passes up to its first write; builds without
// an entry refuse before reading anything.
static void testPinsOnClients()
{
    const QStringList exes = clientExes();
    int checked = 0;
    for (const QString& path : exes) {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly))
            continue;
        const QByteArray file = f.readAll();
        CoffSymbols syms;
        QString err;
        if (!syms.load(file, &err))
            continue;
        const QString md5 = QString::fromLatin1(QCryptographicHash::hash(file, QCryptographicHash::Md5).toHex());
        const KnownBuild* kb = findKnownBuild(md5, syms.timestamp());
        if (!kb) {
            std::printf("hull volume pins: %s isn't a known build\n", qPrintable(QFileInfo(path).fileName()));
            continue;
        }
        quint8* mem = bindtest::mapImage(file);
        CHECK(mem != nullptr);
        if (!mem)
            continue;
        GameBinding gb;
        gb.bindImage(file, reinterpret_cast<quintptr>(mem));
        CHECK(gb.knownBuild() && gb.build() == kb);
        int sizes[kHullHashedFunctions] = {};
        QString why;
        GuardState g;
        if (!kb->hullVolume.hullVolumeRva) {
            CHECK(!gb.hullVolumeTargets(kb->hullVolume, sizes, &why) && why.contains("hasn't been checked"));
            CHECK(!installHullVolumeFix(reinterpret_cast<quintptr>(mem), kb->hullVolume, sizes, QByteArray(), &g,
                                        bindtest::dryWrite) &&
                  g.why.contains("hasn't been checked"));
            std::printf("hull volume pins: %s stays off (%s)\n", kb->label, qPrintable(g.why));
            ++checked;
            continue;
        }
        const bool found = gb.hullVolumeTargets(kb->hullVolume, sizes, &why);
        CHECK(found);
        if (!found) {
            std::fprintf(stderr, "  hullVolumeTargets: %s\n", qPrintable(why));
            continue;
        }
        const QByteArray unwind = hullUnwindInfo(reinterpret_cast<quintptr>(mem), kb->hullVolume.voxelsRva,
                                                 kb->hullVolume.loopRva);
        CHECK(!unwind.isEmpty() && unwind.toHex() == QByteArray(kb->hullVolume.voxelsUnwind));
        installHullVolumeFix(reinterpret_cast<quintptr>(mem), kb->hullVolume, sizes, unwind, &g, bindtest::dryWrite);
        CHECK(!g.installed && g.why == QStringLiteral("dry run: bytes as expected"));
        if (g.why != QStringLiteral("dry run: bytes as expected"))
            std::fprintf(stderr, "  hullVolumeFix: %s\n", qPrintable(g.why));
        std::printf("hull volume pins: %s (%s) %s\n", kb->label, qPrintable(QFileInfo(path).fileName()),
                    qPrintable(g.why));
        ++checked;
    }
    // The entries themselves: only 2.0.9, 2.0.9.1 and 2.0.9.6 have one. Only 2.0.9.1+ repair the palette on load.
    int n = 0;
    const KnownBuild* all = knownBuilds(&n);
    for (int i = 0; i < n; ++i) {
        if (all[i].gnuBuildId && all[i].gnuBuildId[0] != '\0')
            continue;
        CHECK((all[i].hullVolume.hullVolumeRva != 0) == (QByteArray(all[i].label).contains("2.0.9")));
        CHECK(all[i].repairsPaletteOnLoad ==
              (QByteArray(all[i].label).contains("2.0.9.1") || QByteArray(all[i].label).contains("2.0.9.6")));
    }
    if (!checked)
        std::printf("skipped: hull volume pins on client files (none given)\n");
}

} // namespace hulltest

namespace hulltest {
// The loop stub's unwind info from the 2.0.9 client's: its own sub rsp,0x40, then the client's codes from offset 0.
static void testStubUnwind()
{
    const QByteArray client = QByteArray::fromHex(
        "19591a00" "59d82400" "50c82300" "47b82200" "3ea82100" "35982000" "2c881f00" "23781e00" "1b681d00"
        "13014b00" "0c30" "0b60" "0a70" "0950" "08c0" "06d0" "04e0" "02f0");
    QByteArray out;
    CHECK(hullStubUnwind(client, &out));
    CHECK(out.toHex() == QByteArray("01041b00" "0472" "00d82400" "00c82300" "00b82200" "00a82100" "00982000"
                                    "00881f00" "00781e00" "00681d00" "00014b00" "0030" "0060" "0070" "0050"
                                    "00c0" "00d0" "00e0" "00f0" "0000"));
    // What the stub can't extend: chained, a frame register, the wrong length, a machine frame, version 2.
    QByteArray bad = client;
    bad[0] = char(0x21); // UNW_FLAG_CHAININFO
    CHECK(!hullStubUnwind(bad, &out) && out.isEmpty());
    bad = client;
    bad[3] = char(0x05);
    CHECK(!hullStubUnwind(bad, &out));
    CHECK(!hullStubUnwind(client.left(client.size() - 2), &out));
    CHECK(!hullStubUnwind(QByteArray::fromHex("01000100000a"), &out));
    CHECK(!hullStubUnwind(QByteArray::fromHex("02000100" "0050"), &out));
    CHECK(hullStubUnwind(QByteArray::fromHex("01000100" "0050"), &out) && out.toHex() == "0104020004720050");
}
} // namespace hulltest

static void testHullVolume()
{
    hulltest::testStubUnwind();
    hulltest::testVoxelSet();
    hulltest::testMatricesAgainstClient();
    hulltest::testGridAgainstClient();
    hulltest::testFixOnStandIn();
    hulltest::testPinsOnClients();
}

static void testAutosaveNames()
{
    const QDateTime t(QDate(2026, 12, 2), QTime(13, 4, 5));
    CHECK(autosaveFileName("Marram Light", t) == "Marram Light-20261202-130405.SoH");
    CHECK(autosaveFileName("a/b:c*?", t) == "a_b_c__-20261202-130405.SoH");
    CHECK(autosaveFileName("  ", t) == "design-20261202-130405.SoH");
    CHECK(autosaveFileName("dots...", t) == "dots-20261202-130405.SoH");
    CHECK(autosaveFileName(QString(200, 'x'), t).size() == 80 + int(strlen("-20261202-130405.SoH")));
    QTemporaryDir dir;
    for (int i = 0; i < 13; ++i) {
        QFile f(QDir(dir.path()).filePath(QStringLiteral("d%1.SoH").arg(i)));
        CHECK(f.open(QIODevice::WriteOnly));
        f.close();
        f.open(QIODevice::ReadWrite);
        f.setFileTime(QDateTime::currentDateTime().addSecs(i - 100), QFileDevice::FileModificationTime);
        f.close();
    }
    // Review minor 5: only files with the autosave's own name pattern are pruned.
    CHECK(isAutosaveFileName("Marram Light-20261202-130405.SoH") && isAutosaveFileName(autosaveFileName("x", t)));
    CHECK(!isAutosaveFileName("d0.SoH") && !isAutosaveFileName("ship-2026-12-02.SoH") &&
          !isAutosaveFileName("ship-20261202-130405.txt") && !isAutosaveFileName("-20261202-130405.SoH"));
    QStringList mine;
    for (int i = 0; i < 13; ++i) {
        // Rename each d<i>.SoH to the autosave pattern, so the 13 files are the autosave's own.
        const QString from = QDir(dir.path()).filePath(QStringLiteral("d%1.SoH").arg(i));
        const QString to = QDir(dir.path()).filePath(QStringLiteral("d%1-20261202-130405.SoH").arg(i));
        CHECK(QFile::rename(from, to));
        mine.append(to);
    }
    QStringList foreign;
    for (const char* n : {"notes.txt", "My Copy.SoH", "ship-v2.SoH"}) {
        QFile f(QDir(dir.path()).filePath(n));
        CHECK(f.open(QIODevice::WriteOnly));
        f.close();
        f.open(QIODevice::ReadWrite);
        f.setFileTime(QDateTime::currentDateTime().addSecs(-5000), QFileDevice::FileModificationTime); // oldest of all
        f.close();
        foreign.append(f.fileName());
    }
    CHECK(pruneAutosaves(dir.path(), 10) == 3);
    for (const QString& f : foreign)
        CHECK(QFile::exists(f)); // older than every autosave, and still there
    CHECK(!QFile::exists(mine[0]) && !QFile::exists(mine[2]));
    CHECK(QFile::exists(mine[3]) && QFile::exists(mine[12]));
}

// A stand-in for the building window: the row Amount, amount box, Take Items, Trash Items
// (aubldbuilding.cpp:128-132), and the cargo list.
struct FakeBuilding
{
    QWidget win;
    QSpinBox* spin;
    QPushButton* take;
    QPushButton* trash;
    QListWidget* list;
    quint32 count = 250;
    QList<int> pressedWith;
    FakeBuilding()
    {
        auto* v = new QVBoxLayout(&win);
        list = new QListWidget(&win);
        v->addWidget(list);
        auto* row = new QHBoxLayout;
        row->addWidget(new QLabel("Amount", &win));
        spin = new QSpinBox(&win);
        spin->setMinimum(1);
        spin->setMaximum(2000000000);
        spin->setValue(1);
        row->addWidget(spin);
        take = new QPushButton("Take Items", &win);
        trash = new QPushButton("Trash Items", &win);
        row->addWidget(take);
        row->addWidget(trash);
        v->addLayout(row);
        auto* item = new QListWidgetItem("Iron ore x250", list);
        item->setSelected(true);
    }
};

static void testTrashAll()
{
    FakeBuilding b;
    QStringList asked, told, logged;
    bool answer = false;
    std::function<void()> duringQuestion;
    TrashAllAccess a;
    a.fullCount = [&](QWidget*) { return b.count; };
    a.amountBox = [&](QWidget*) { return b.spin; };
    a.trashButton = [&](QWidget* w) { return TrashAll::buttonAfter(w, b.spin, 2); };
    a.itemName = [](QWidget* w) { return TrashAll::selectedListText(w); };
    a.pressTrash = [&](QWidget*) { b.pressedWith.append(b.spin->value()); return true; };
    a.confirm = [&](QWidget*, const QString& q) {
        asked.append(q);
        if (duringQuestion)
            duringQuestion();
        return answer;
    };
    a.inform = [&](QWidget*, const QString& t) { told.append(t); };
    a.log = [&](const QString& l) { logged.append(l); };
    TrashAll t(a);

    CHECK(TrashAll::buttonAfter(&b.win, b.spin, 2) == b.trash && TrashAll::buttonAfter(&b.win, b.spin, 1) == b.take);
    CHECK(TrashAll::selectedListText(&b.win) == "Iron ore x250");
    CHECK(t.attach(&b.win));
    CHECK(!t.attach(&b.win)); // once
    auto* ours = b.win.findChild<QPushButton*>(TrashAll::kButtonName);
    CHECK(ours != nullptr);
    // Right after Trash Items.
    CHECK(TrashAll::buttonAfter(&b.win, b.spin, 3) == ours);

    // Cancel: nothing pressed, the box untouched.
    answer = false;
    CHECK(t.click(&b.win).contains("cancelled"));
    CHECK(b.pressedWith.isEmpty() && b.spin->value() == 1);
    CHECK(asked.value(0).contains("Iron ore x250") && asked.value(0).contains("250") &&
          asked.value(0).contains("can't be undone"));

    // Yes: the window's Trash is pressed once with the full count, and the box goes back to 1.
    answer = true;
    const QString line = t.click(&b.win);
    CHECK(b.pressedWith == QList<int>({250}) && b.spin->value() == 1 && t.requestsSent() == 1);
    CHECK(line.contains("one request"));

    // Through the button itself.
    ours->click();
    CHECK(b.pressedWith.size() == 2 && logged.size() == 1);

    // The selection changes while the question is open: nothing pressed.
    duringQuestion = [&] { b.count = 10; };
    CHECK(t.click(&b.win).contains("changed"));
    CHECK(b.pressedWith.size() == 2 && told.size() == 1);
    duringQuestion = nullptr;

    // Nothing selected.
    b.count = 0;
    CHECK(t.click(&b.win).contains("nothing selected") && b.pressedWith.size() == 2);

    // More than the box can hold.
    b.count = 5000;
    b.spin->setMaximum(4000);
    CHECK(t.click(&b.win).contains("doesn't fit") && b.pressedWith.size() == 2 && told.size() == 2);
    b.spin->setMaximum(2000000000);

    // The window's own Trash disabled (nothing selected in the game): ours follows it and does nothing.
    b.count = 250;
    b.trash->setEnabled(false);
    CHECK(!ours->isEnabled());
    CHECK(t.click(&b.win).contains("isn't available") && b.pressedWith.size() == 2);
    b.trash->setEnabled(true);
    CHECK(ours->isEnabled());
    // Hidden with it (a window outside the chain of command hides Trash, aubldbuilding.cpp:757-764).
    b.trash->hide();
    CHECK(ours->isHidden());
    b.trash->show();
    CHECK(!ours->isHidden());

    // A window laid out differently: no button.
    QWidget bare;
    TrashAllAccess a2 = a;
    a2.trashButton = [](QWidget*) { return static_cast<QPushButton*>(nullptr); };
    TrashAll t2(a2);
    CHECK(!t2.attach(&bare));
}

// Review minors 3 and 6 (round 4): the window goes away during the question, the game throws, and the
// window's Trash can't be called.
static void testTrashAllHardening()
{
    auto* b = new FakeBuilding;
    int pressed = 0;
    bool throwOnPress = false, pressWorks = true;
    QStringList logged;
    std::function<void()> duringQuestion;
    TrashAllAccess a;
    a.fullCount = [&](QWidget*) { return b->count; };
    a.amountBox = [&](QWidget*) { return b->spin; };
    a.trashButton = [&](QWidget* w) { return TrashAll::buttonAfter(w, b->spin, 2); };
    a.itemName = [](QWidget* w) { return TrashAll::selectedListText(w); };
    a.pressTrash = [&](QWidget*) {
        if (throwOnPress)
            throw std::runtime_error("boom");
        if (pressWorks)
            ++pressed;
        return pressWorks;
    };
    a.confirm = [&](QWidget*, const QString&) {
        if (duringQuestion)
            duringQuestion();
        return true;
    };
    a.inform = [](QWidget*, const QString&) {};
    a.log = [&](const QString& l) { logged.append(l); };
    TrashAll t(a);
    CHECK(t.attach(&b->win));
    auto* ours = b->win.findChild<QPushButton*>(TrashAll::kButtonName);

    // The game throws while pressing Trash: said so, not counted, and the box is back at 1 for Take.
    throwOnPress = true;
    QString line = t.click(&b->win);
    CHECK(line.contains("threw an error") && line.contains("may or may not") && b->spin->value() == 1);
    CHECK(t.requestsSent() == 0 && pressed == 0);
    // Through the button: the throw doesn't escape the click handler.
    ours->click();
    CHECK(b->spin->value() == 1 && logged.size() == 1 && logged.last().contains("threw an error"));
    throwOnPress = false;

    // The window's Trash can't be called: no "pressed" line, not counted, the box back at 1.
    pressWorks = false;
    line = t.click(&b->win);
    CHECK(line.contains("couldn't be pressed") && line.contains("nothing sent") && !line.contains("one request"));
    CHECK(t.requestsSent() == 0 && b->spin->value() == 1);
    pressWorks = true;
    line = t.click(&b->win);
    CHECK(line.contains("one request") && t.requestsSent() == 1 && pressed == 1 && b->spin->value() == 1);

    // The window is deleted while the question is open: nothing is touched afterwards, nothing sent.
    duringQuestion = [&] { delete b; };
    QWidget* gone = &b->win;
    line = t.click(gone);
    b = nullptr;
    CHECK(line.contains("window closed") && line.contains("nothing sent") && pressed == 1);

    // The real question box on a window that is deleted while it is up: answered as no, no crash.
    auto* w = new QWidget;
    QTimer::singleShot(0, [w] { delete w; });
    CHECK(!TrashAll::askCancelDefault(w, QStringLiteral("Trash the whole stack?")));
    // And answered by a click on each button.
    for (const bool wantYes : {true, false}) {
        QWidget host;
        QTimer::singleShot(0, [wantYes] {
            for (QWidget* top : QApplication::topLevelWidgets())
                if (auto* box = qobject_cast<QMessageBox*>(top)) {
                    for (QAbstractButton* btn : box->buttons())
                        if ((btn->text() == QLatin1String("Trash All")) == wantYes)
                            btn->click();
                    return;
                }
        });
        CHECK(TrashAll::askCancelDefault(&host, QStringLiteral("q")) == wantYes);
    }
}

static void testEmptyAnswerWording()
{
    // Review minor 1: an empty first answer says the next command asks once more by itself.
    const ListVerdict first = judgeLibraryList(false, true, 0, true);
    CHECK(!first.ok && first.error.contains("asks once more by itself on your next library command"));
    CHECK(!first.error.contains("add --refresh when you run again if you want it to ask"));
    const ListVerdict later = judgeLibraryList(false, true, 0, false);
    CHECK(!later.ok && later.error.contains("used its automatic requests") && later.error.contains("--refresh"));
    CHECK(!later.error.contains("asks once more"));
    // And the nothing-sent text no longer implies the automatic requests were used up after a --refresh.
    CHECK(libraryText::listEmptyNothingSent().contains("or you asked with --refresh first"));
}

// ---- long-frame sampler: symbol mapping, aggregation, report text, and the sampler on a real thread ----

// A minimal PE32+ image: a .text section at RVA 0x1000 and a .data section at 0x4000, with the given symbols.
struct TestSym
{
    QByteArray name;
    quint32 value;
    qint16 section; // 1 = .text, 2 = .data
    quint8 storage;
    quint8 aux = 0;
};

static void put16(QByteArray& b, quint16 v) { b.append(reinterpret_cast<const char*>(&v), 2); }
static void put32(QByteArray& b, quint32 v) { b.append(reinterpret_cast<const char*>(&v), 4); }

static QByteArray makeTestPe(const QVector<TestSym>& syms)
{
    QByteArray f(0x40, '\0');
    f[0] = 'M';
    f[1] = 'Z';
    f[0x3c] = 0x40;
    f.append("PE\0\0", 4);
    const quint32 symPtr = 0x1c0;
    quint32 nsym = 0;
    for (const TestSym& s : syms)
        nsym += 1 + s.aux;
    put16(f, 0x8664);
    put16(f, 2);          // sections
    put32(f, 0x5f000000); // timestamp
    put32(f, symPtr);
    put32(f, nsym);
    put16(f, 0xf0);       // optional header size
    put16(f, 0x22);
    QByteArray opt(0xf0, '\0');
    opt[0] = 0x0b;
    opt[1] = 0x02; // PE32+
    const quint64 base = 0x140000000ull;
    std::memcpy(opt.data() + 24, &base, 8);
    const quint32 sizeOfImage = 0x5000;
    std::memcpy(opt.data() + 56, &sizeOfImage, 4);
    f.append(opt);
    auto section = [&](const char* name, quint32 vsize, quint32 va, quint32 flags) {
        QByteArray h(40, '\0');
        std::memcpy(h.data(), name, std::strlen(name));
        std::memcpy(h.data() + 8, &vsize, 4);
        std::memcpy(h.data() + 12, &va, 4);
        std::memcpy(h.data() + 36, &flags, 4);
        f.append(h);
    };
    section(".text", 0x2000, 0x1000, 0x60000020);
    section(".data", 0x1000, 0x4000, 0xc0000040);
    f.resize(int(symPtr));
    QByteArray strings;
    for (const TestSym& s : syms) {
        QByteArray rec(18, '\0');
        if (s.name.size() <= 8) {
            std::memcpy(rec.data(), s.name.constData(), size_t(s.name.size()));
        } else {
            const quint32 off = quint32(4 + strings.size());
            std::memcpy(rec.data() + 4, &off, 4);
            strings.append(s.name).append('\0');
        }
        std::memcpy(rec.data() + 8, &s.value, 4);
        std::memcpy(rec.data() + 12, &s.section, 2);
        rec[16] = char(s.storage);
        rec[17] = char(s.aux);
        f.append(rec);
        for (int a = 0; a < s.aux; ++a)
            f.append(QByteArray(18, '\0'));
    }
    put32(f, quint32(4 + strings.size()));
    f.append(strings);
    return f;
}

static bool loadTestPe(CoffSymbols* c)
{
    const QVector<TestSym> syms = {
        {".text", 0, 1, 3, 1},          // section symbol with an aux record: must never be reported
        {"_ZN3Foo3barEi", 0x100, 1, 2},
        {"_ZN3Foo3bazEv", 0x180, 1, 2},
        {"plain_fn", 0x200, 1, 2},
        {"plain_alias", 0x200, 1, 2},   // same address: the first name wins
        {"g_data", 0x0, 2, 2},
    };
    QString err;
    const bool ok = c->load(makeTestPe(syms), &err);
    if (!ok)
        std::fprintf(stderr, "test PE: %s\n", qPrintable(err));
    return ok;
}

static void testCoffNearest()
{
    CoffSymbols c;
    CHECK(loadTestPe(&c));
    CHECK(c.imageBase() == 0x140000000ull);
    QByteArray n;
    quint32 off = 99;
    CHECK(c.nearest(0x1100, &n, &off) && n == "_ZN3Foo3barEi" && off == 0);
    CHECK(c.nearest(0x1150, &n, &off) && n == "_ZN3Foo3barEi" && off == 0x50);
    CHECK(c.nearest(0x1185, &n, &off) && n == "_ZN3Foo3bazEv" && off == 5);
    CHECK(c.nearest(0x1200, &n, &off) && n == "plain_fn" && off == 0);
    CHECK(c.nearest(0x2fff, &n, &off) && n == "plain_fn" && off == 0x1dff);
    // Before the first function symbol (the section symbol doesn't count), in the data section, outside any section.
    CHECK(!c.nearest(0x1050, &n, &off));
    CHECK(!c.nearest(0x4010, &n, &off));
    CHECK(!c.nearest(0x9000, &n, &off));
    CHECK(!c.nearest(0x10, &n, &off));
    // The existing lookups still work on the same image.
    CHECK(c.rva("plain_fn") == 0x1200);
    CHECK(c.rva("g_data") == 0x4000);
    CHECK(c.symbolCount() >= 5);

    // The client-style image: this test exe's own table names a function that is in it.
    QFile f(QCoreApplication::applicationFilePath());
    CHECK(f.open(QIODevice::ReadOnly));
    CoffSymbols self;
    QString err;
    CHECK(self.load(f.readAll(), &err));
    const quint32 rva = self.rva("drydock_test_marker_function");
    CHECK(self.nearest(rva + 3, &n, &off) && n == "drydock_test_marker_function" && off == 3);
}

static void testShortNameAndDemangle()
{
    using perf::shortName;
    CHECK(shortName("Foo::bar(int)") == "Foo::bar");
    CHECK(shortName("Foo::bar(int, QString const&) const") == "Foo::bar");
    CHECK(shortName("plain_function") == "plain_function");
    CHECK(shortName("std::vector<int, std::allocator<int> >::push_back(int const&)") ==
          "std::vector<int, std::allocator<int> >::push_back");
    CHECK(shortName("(anonymous namespace)::helper(int)") == "(anonymous namespace)::helper");
    CHECK(shortName("Foo::operator()(int) const") == "Foo::operator()");
    CHECK(shortName("Foo::operator<<(int)") == "Foo::operator<<");
    CHECK(shortName("Foo::operator<(Foo const&) const") == "Foo::operator<");
    CHECK(shortName("") == "");

    CHECK(perf::demangle("_ZN3Foo3barEi") == "Foo::bar(int)");
    CHECK(perf::demangle("plain_fn") == "plain_fn");
    CHECK(perf::demangle("_Znot_a_real_mangling") == "_Znot_a_real_mangling");
    CHECK(shortName(perf::demangle("_ZN3Foo3barEi")) == "Foo::bar");
}

static void testResolver()
{
    CoffSymbols c;
    CHECK(loadTestPe(&c));
    const quint64 exe = 0x140000000ull, qt = 0x7ff800000000ull;
    perf::AddressResolver r;
    r.setExe(exe, &c);
    r.setModules({{qt, 0x100000, "Qt5Gui.dll"}, {exe, 0x5000, "OpenShores.exe"}}); // any order
    const quint32 starts[] = {0x1100, 0x1180, 0x1200};
    r.setFuncStart([&](quint64 addr) -> quint64 {
        const quint64 base = addr >= qt ? qt : exe;
        const quint32 rva = quint32(addr - base);
        if (base == qt)
            return rva >= 0x1200 ? qt + 0x1200 : 0;
        quint64 best = 0;
        for (quint32 s : starts)
            if (s <= rva)
                best = exe + s;
        return best;
    });
    // Any offset in a function is the same name; the exe's own symbols give it.
    CHECK(r.name(exe + 0x1100, false) == "Foo::bar");
    CHECK(r.name(exe + 0x1157, false) == "Foo::bar");
    CHECK(r.name(exe + 0x1181, false) == "Foo::baz");
    CHECK(r.name(exe + 0x1250, false) == "plain_fn");
    // A return address one past the end of a function (a call that never returns) is the caller, not the next function.
    CHECK(r.name(exe + 0x1180, true) == "Foo::bar");
    CHECK(r.name(exe + 0x1180, false) == "Foo::baz");
    // A DLL has no symbols here: module + the function's start.
    CHECK(r.name(qt + 0x1234, false) == "Qt5Gui.dll+0x1200");
    CHECK(r.name(qt + 0x1001, true) == "Qt5Gui.dll+0x1000"); // no start known: the address itself (ip - 1)
    // Nothing holds the address.
    CHECK(r.name(0x1234, false) == "?0x1234");
    CHECK(r.name(exe + 0x5000, false).startsWith("?0x"));
    // Without a function start the exe name carries the offset from the nearest symbol.
    perf::AddressResolver bare;
    bare.setExe(exe, &c);
    bare.setModules({{exe, 0x5000, "OpenShores.exe"}});
    CHECK(bare.name(exe + 0x1150, false) == "Foo::bar+0x50");
    CHECK(bare.name(exe + 0x4010, false) == "OpenShores.exe+0x4010"); // data, no code symbol
}

static void testAggregateSamples()
{
    using perf::Sample;
    auto mk = [](std::initializer_list<quint64> ips, bool truncated = false) {
        Sample s{};
        int i = 0;
        for (quint64 ip : ips)
            s.ip[i++] = ip;
        s.depth = quint8(i);
        s.truncated = truncated;
        return s;
    };
    // Addresses 1..9 name functions A..I.
    int callerLookups = 0;
    auto name = [&](quint64 ip, bool caller) {
        if (caller)
            ++callerLookups;
        return QString(QChar('A' + int(ip) - 1));
    };
    const Sample samples[] = {
        mk({1, 2, 3}),       // A in B in C
        mk({1, 2, 3}),
        mk({1, 2, 3}),
        mk({4, 2, 3}),       // D in B in C
        mk({5, 5, 5, 3}),    // recursion: E counted once for inclusive
        mk({}),              // nothing usable
        mk({1, 2}, true),    // cut short
    };
    const perf::Profile p = perf::aggregate(samples, 7, name);
    CHECK(p.samples == 7 && p.usable == 6 && p.truncatedStacks == 1);
    CHECK(p.exclusive.size() == 3);
    CHECK(p.exclusive[0].name == "A" && p.exclusive[0].count == 4);
    CHECK(p.exclusive[1].name == "D" && p.exclusive[1].count == 1); // ties by name
    CHECK(p.exclusive[2].name == "E" && p.exclusive[2].count == 1);
    auto incl = [&](const char* n) {
        for (const perf::Counted& c : p.inclusive)
            if (c.name == n)
                return c.count;
        return -1;
    };
    CHECK(incl("A") == 4 && incl("B") == 5 && incl("C") == 5 && incl("D") == 1 && incl("E") == 1);
    CHECK(p.inclusive[0].count >= p.inclusive[1].count);
    CHECK(p.stacks.size() == 4);
    CHECK(p.stacks[0].name == "C;B;A" && p.stacks[0].count == 3);
    bool sawCut = false;
    for (const perf::Counted& c : p.stacks)
        if (c.name == "...;B;A" && c.count == 1)
            sawCut = true;
    CHECK(sawCut);
    CHECK(callerLookups > 0);

    // The top-N caps.
    QVector<Sample> many;
    for (int i = 1; i <= 40; ++i)
        many.push_back(mk({quint64(i), 99}));
    const perf::Profile q = perf::aggregate(many.constData(), many.size(),
                                            [](quint64 ip, bool) { return QString("f%1").arg(ip); }, 25, 10);
    CHECK(q.exclusive.size() == 25 && q.inclusive.size() == 25 && q.stacks.size() == 10);
    CHECK(q.inclusive[0].name == "f99" && q.inclusive[0].count == 40);

    // No samples at all is a valid, empty profile.
    const perf::Profile e = perf::aggregate(nullptr, 0, name);
    CHECK(e.samples == 0 && e.usable == 0 && e.exclusive.isEmpty() && e.stacks.isEmpty());
}

static void testLongFrameText()
{
    using namespace perf;
    Sample s{};
    s.ip[0] = 1;
    s.ip[1] = 2;
    s.depth = 2;
    Sample arr[4] = {s, s, s, s};
    const Profile p = aggregate(arr, 4, [](quint64 ip, bool) { return QString(ip == 1 ? "Leaf" : "Root"); });
    FrameInfo info;
    info.number = 3;
    info.start = QDateTime(QDate(2026, 12, 3), QTime(14, 22, 9, 250), Qt::UTC);
    info.end = QDateTime(QDate(2026, 12, 3), QTime(14, 22, 11, 0), Qt::UTC);
    info.frameMs = 1750.25;
    info.thresholdMs = 50;
    info.skipped = 1;
    info.maxSuspendUs = 180;
    info.slowHolds = 2;
    const QString t = formatBlock(info, p);
    // soh.txt style UTC stamp first, then the frame's facts, then the three lists.
    CHECK(t.startsWith("2026-12-03T14:22:11Z long frame #3: 1750."));
    CHECK(t.contains("began 2026-12-03T14:22:09.250Z"));
    CHECK(t.contains("threshold 50 ms"));
    CHECK(t.contains("4 usable of 5 taken, 1 skipped, longest hold of the thread 180 us, 2 slow hold(s) dropped"));
    CHECK(t.contains("exclusive") && t.contains("inclusive") && t.contains("stacks (outermost first)"));
    CHECK(t.contains("100.0%  Leaf"));
    CHECK(t.contains("Root;Leaf"));
    CHECK(t.endsWith("\r\n\r\n"));
    CHECK(utcStamp(QDateTime(QDate(2026, 12, 3), QTime(1, 2, 3), Qt::UTC)) == "2026-12-03T01:02:03Z");
    // A time given in local terms is written in UTC.
    CHECK(utcStamp(QDateTime(QDate(2026, 12, 3), QTime(1, 2, 3), Qt::UTC).toLocalTime()) == "2026-12-03T01:02:03Z");
    FrameInfo capped = info;
    capped.capped = true;
    CHECK(formatBlock(capped, p).contains("still running when sampling stopped"));
}

static void testWorstFrames()
{
    using namespace perf;
    WorstFrames w(3);
    Sample s{};
    s.ip[0] = 1;
    s.depth = 1;
    const Profile p = aggregate(&s, 1, [](quint64, bool) { return QString("Hot"); });
    const double ms[] = {80, 400, 120, 900, 60};
    for (int i = 0; i < 5; ++i) {
        FrameInfo f;
        f.number = i + 1;
        f.frameMs = ms[i];
        f.end = QDateTime(QDate(2026, 12, 3), QTime(10, 0, i), Qt::UTC);
        w.add(f, p);
    }
    CHECK(w.longFrames() == 5 && w.kept() == 3 && w.worstMs() == 900);
    const QString t = w.text(QDateTime(QDate(2026, 12, 3), QTime(9, 59, 0), Qt::UTC));
    CHECK(t.contains("5 long frame(s) so far, 1560 ms in total; the 3 longest"));
    CHECK(t.indexOf("frame #4") < t.indexOf("frame #2") && t.indexOf("frame #2") < t.indexOf("frame #3"));
    CHECK(!t.contains("frame #1") && !t.contains("frame #5"));
    CHECK(t.contains("executing") && t.contains("Hot"));
    CHECK(t.contains("2026-12-03T09:59:00Z"));
}

static void testSamplerOptions()
{
    QString note;
    HookOptions d = parseOptions("{}", &note);
    CHECK(!d.longFrameSampler && d.longFrameMs == 50 && note.isEmpty());
    HookOptions o = parseOptions(R"({"longFrameSampler": true, "longFrameMs": 120})", &note);
    CHECK(o.longFrameSampler && o.longFrameMs == 120 && note.isEmpty());
    o = parseOptions(R"({"longFrameMs": 3})", &note);
    CHECK(o.longFrameMs == 50 && note.contains("longFrameMs"));
    o = parseOptions(R"({"longFrameMs": "fast", "longFrameSampler": 1})", &note);
    CHECK(o.longFrameMs == 50 && !o.longFrameSampler && note.contains("longFrameMs") && note.contains("longFrameSampler"));
    o = parseOptions(R"({"longFrameMs": 99.5})", &note);
    CHECK(o.longFrameMs == 50 && note.contains("whole number"));
    const QJsonObject j = HookOptions().toJson();
    CHECK(j.value("longFrameSampler") == false && j.value("longFrameMs") == 50);
}

// A thread that spins in a known call chain, so the sampler has something to find.
struct SpinState
{
    volatile long stop = 0;
    volatile long ticks = 0;
    volatile DWORD tid = 0;
};
extern "C" __attribute__((noinline, used)) void perf_test_spin_leaf(SpinState* s)
{
    while (!s->stop)
        s->ticks = s->ticks + 1;
}
extern "C" __attribute__((noinline, used)) void perf_test_spin_mid(SpinState* s)
{
    perf_test_spin_leaf(s);
    __asm__ volatile("" ::: "memory"); // not a tail call, so this frame is on the stack
}
static DWORD WINAPI spinThread(LPVOID p)
{
    auto* s = static_cast<SpinState*>(p);
    s->tid = GetCurrentThreadId();
    perf_test_spin_mid(s);
    return 0;
}

static QString readWhole(const QString& path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
}

// Waits for a condition, checking every few milliseconds, for at most `ms`.
static bool waitFor(const std::function<bool()>& cond, int ms)
{
    QElapsedTimer t;
    t.start();
    while (!cond()) {
        if (t.elapsed() > ms)
            return false;
        Sleep(5);
    }
    return true;
}

static void testLongFrameSamplerOnARealThread()
{
    QFile exe(QCoreApplication::applicationFilePath());
    CHECK(exe.open(QIODevice::ReadOnly));
    CoffSymbols syms;
    QString err;
    CHECK(syms.load(exe.readAll(), &err));

    SpinState spin;
    HANDLE th = CreateThread(nullptr, 0, spinThread, &spin, 0, nullptr);
    CHECK(th != nullptr);
    CHECK(waitFor([&] { return spin.tid != 0 && spin.ticks > 0; }, 5000));

    QTemporaryDir dir;
    perf::SamplerConfig cfg;
    cfg.dir = QDir(dir.path()).filePath("perf");
    cfg.header = "test client, pid 1";
    cfg.threadId = spin.tid;
    cfg.exeSymbols = &syms;
    cfg.exeBase = quint64(reinterpret_cast<quintptr>(GetModuleHandleW(nullptr)));
    cfg.thresholdMs = 30;
    QStringList hookLog;
    cfg.log = [&](const QString& l) { hookLog << l; };

    {
        // Refusals: no symbols, no thread, a thread that doesn't exist.
        perf::LongFrameSampler bad;
        QString why;
        perf::SamplerConfig c = cfg;
        c.exeSymbols = nullptr;
        CHECK(!bad.start(c, &why) && !why.isEmpty());
        c = cfg;
        c.threadId = 0;
        why.clear();
        CHECK(!bad.start(c, &why) && !why.isEmpty());
        c = cfg;
        c.threadId = 0xfffffff0;
        why.clear();
        CHECK(!bad.start(c, &why) && !why.isEmpty());
        CHECK(!bad.running());
    }

    perf::LongFrameSampler sampler;
    QString why;
    CHECK(sampler.start(cfg, &why));
    CHECK(why.isEmpty());
    CHECK(QFileInfo(sampler.logPath()).exists());
    CHECK(readWhole(sampler.logPath()).contains("long-frame sampler on: test client, pid 1"));
    sampler.setActive(true);

    // Short frames: nothing is sampled, however many.
    for (int i = 0; i < 40; ++i) {
        sampler.noteFrame();
        Sleep(5);
    }
    CHECK(*sampler.episodeCounter() == 0);

    // A long frame: the swap comes 300 ms after the last one.
    sampler.noteFrame();
    Sleep(300);
    const long ticksBefore = spin.ticks;
    sampler.noteFrame();
    CHECK(waitFor([&] { return *sampler.episodeCounter() >= 1; }, 10000));
    CHECK(sampler.running() && sampler.failure().isEmpty());

    const QString log = readWhole(sampler.logPath());
    CHECK(log.contains("long frame #1:"));
    CHECK(log.contains("threshold 30 ms"));
    CHECK(log.contains("perf_test_spin_leaf"));
    CHECK(log.contains("perf_test_spin_mid"));
    // The innermost function leads the exclusive list, and the stack goes out through the system DLLs.
    const int excl = log.indexOf("exclusive");
    const int incl = log.indexOf("inclusive");
    CHECK(excl > 0 && incl > excl);
    CHECK(log.mid(excl, incl - excl).contains("perf_test_spin_leaf"));
    CHECK(log.contains("ntdll.dll+0x", Qt::CaseInsensitive));
    CHECK(log.contains("perf_test_spin_mid;perf_test_spin_leaf"));
    // 300 ms at a sample every millisecond or two: some, and not past the cap.
    const QRegularExpression usable("samples (\\d+) usable");
    const QRegularExpressionMatch m = usable.match(log);
    CHECK(m.hasMatch() && m.captured(1).toInt() >= 20 && m.captured(1).toInt() <= 400);
    const QString worst = readWhole(sampler.summaryPath());
    CHECK(worst.contains("1 long frame(s) so far") && worst.contains("frame #1"));

    // The sampled thread kept running, and once the frame ended it is not being sampled any more.
    CHECK(waitFor([&] { return spin.ticks > ticksBefore + 1000; }, 5000));
    const long afterEnd = *sampler.episodeCounter();
    for (int i = 0; i < 30; ++i) {
        sampler.noteFrame();
        Sleep(5);
    }
    CHECK(*sampler.episodeCounter() == afterEnd);

    // An inactive client is not sampled, even through a long gap.
    sampler.noteFrame();
    sampler.setActive(false);
    Sleep(150);
    sampler.noteFrame();
    Sleep(50);
    CHECK(*sampler.episodeCounter() == afterEnd);

    sampler.stop();
    CHECK(!sampler.running());
    spin.stop = 1;
    WaitForSingleObject(th, 5000);
    CloseHandle(th);
}

// A slow hold (a suspend that lands in a kernel call) drops that sample and backs off; it never turns the sampler off.
static void testLongFrameSamplerSlowHoldOnlySkips()
{
    QFile exe(QCoreApplication::applicationFilePath());
    CHECK(exe.open(QIODevice::ReadOnly));
    CoffSymbols syms;
    QString err;
    CHECK(syms.load(exe.readAll(), &err));
    SpinState spin;
    HANDLE th = CreateThread(nullptr, 0, spinThread, &spin, 0, nullptr);
    CHECK(waitFor([&] { return spin.tid != 0; }, 5000));

    QTemporaryDir dir;
    perf::SamplerConfig cfg;
    cfg.dir = QDir(dir.path()).filePath("perf");
    cfg.threadId = spin.tid;
    cfg.exeSymbols = &syms;
    cfg.exeBase = quint64(reinterpret_cast<quintptr>(GetModuleHandleW(nullptr)));
    cfg.thresholdMs = 20;
    cfg.slowHoldUs = 1; // every hold is "slow" (the abnormal limit stays at its default)
    cfg.slowBackoffMs = 5;
    perf::LongFrameSampler sampler;
    QString why;
    CHECK(sampler.start(cfg, &why));
    sampler.setActive(true);
    for (int i = 0; i < 10; ++i) { // an animating view first, so the long frame is a frame and not a pause
        sampler.noteFrame();
        Sleep(5);
    }
    Sleep(300);
    sampler.noteFrame();
    CHECK(waitFor([&] { return *sampler.episodeCounter() >= 1; }, 10000));
    CHECK(sampler.running() && sampler.failure().isEmpty());
    const QString log = readWhole(sampler.logPath());
    CHECK(!log.contains("turned itself off"));
    const QRegularExpression slow("(\\d+) slow hold\\(s\\) dropped");
    const QRegularExpressionMatch m = slow.match(log);
    CHECK(m.hasMatch() && m.captured(1).toInt() >= 1);
    const long t0 = spin.ticks;
    CHECK(waitFor([&] { return spin.ticks > t0 + 1000; }, 5000));
    sampler.stop();
    spin.stop = 1;
    WaitForSingleObject(th, 5000);
    CloseHandle(th);
}

static void testLongFrameSamplerTurnsItselfOff()
{
    QFile exe(QCoreApplication::applicationFilePath());
    CHECK(exe.open(QIODevice::ReadOnly));
    CoffSymbols syms;
    QString err;
    CHECK(syms.load(exe.readAll(), &err));
    SpinState spin;
    HANDLE th = CreateThread(nullptr, 0, spinThread, &spin, 0, nullptr);
    CHECK(waitFor([&] { return spin.tid != 0; }, 5000));

    QTemporaryDir dir;
    perf::SamplerConfig cfg;
    cfg.dir = QDir(dir.path()).filePath("perf");
    cfg.threadId = spin.tid;
    cfg.exeSymbols = &syms;
    cfg.exeBase = quint64(reinterpret_cast<quintptr>(GetModuleHandleW(nullptr)));
    cfg.thresholdMs = 20;
    cfg.slowHoldUs = 1; // every hold is "slow" ...
    cfg.abnormalHoldUs = 1; // ... and abnormal: a pathological hold turns the sampler off
    QStringList hookLog;
    cfg.log = [&](const QString& l) { hookLog << l; };
    perf::LongFrameSampler sampler;
    QString why;
    CHECK(sampler.start(cfg, &why));
    sampler.setActive(true);
    for (int i = 0; i < 5; ++i) { // an animating view; the first swap alone opens no frame
        sampler.noteFrame();
        Sleep(5);
    }
    CHECK(waitFor([&] { return !sampler.failure().isEmpty(); }, 5000));
    CHECK(!sampler.running());
    CHECK(sampler.failure().contains("more than the 1 us limit"));
    CHECK(readWhole(sampler.logPath()).contains("turned itself off"));
    CHECK(hookLog.size() == 1 && hookLog[0].contains("longFrameSampler: turned itself off"));
    // The thread was let go every time.
    const long t0 = spin.ticks;
    CHECK(waitFor([&] { return spin.ticks > t0 + 1000; }, 5000));
    sampler.stop();
    spin.stop = 1;
    WaitForSingleObject(th, 5000);
    CloseHandle(th);
}

// ---- The stack walk (stacksampler.h: unwindStack) ----

static perf::Regs regsOf(const CONTEXT& c)
{
    perf::Regs r;
    r.rip = c.Rip;
    const DWORD64 v[16] = {c.Rax, c.Rcx, c.Rdx, c.Rbx, c.Rsp, c.Rbp, c.Rsi, c.Rdi,
                           c.R8, c.R9, c.R10, c.R11, c.R12, c.R13, c.R14, c.R15};
    for (int i = 0; i < 16; ++i)
        r.r[i] = v[i];
    return r;
}

static std::vector<quint64> g_refIps;

// Walks the calling thread's own stack: a real context and a real copy of the stack.
extern "C" __attribute__((noinline, used)) void perf_test_walk_target(perf::Sample* out, perf::ModuleHolds* holds)
{
    CONTEXT ctx;
    RtlCaptureContext(&ctx);
    // The TEB's stack bounds: GetCurrentThreadStackLimits needs Windows 8 headers, which the client's GCC 11 lacks.
    const NT_TIB* tib = reinterpret_cast<const NT_TIB*>(NtCurrentTeb());
    const ULONG_PTR high = reinterpret_cast<ULONG_PTR>(tib->StackBase);
    const size_t n = size_t(qMin<quint64>(quint64(high) - ctx.Rsp, 64 * 1024));
    std::vector<unsigned char> copy(n);
    std::memcpy(copy.data(), reinterpret_cast<const void*>(ctx.Rsp), n);
    perf::StackCopy sc;
    sc.base = ctx.Rsp;
    sc.data = copy.data();
    sc.size = n;
    perf::unwindStack(regsOf(ctx), sc, out, holds);
    // What Windows' own unwinder says for the same stack, for comparison.
    g_refIps.clear();
    CONTEXT c = ctx;
    for (int i = 0; i < perf::kMaxDepth && c.Rip; ++i) {
        g_refIps.push_back(c.Rip);
        DWORD64 imageBase = 0;
        PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(i == 0 ? c.Rip : c.Rip - 1, &imageBase, nullptr);
        if (!fn)
            break;
        PVOID handlerData = nullptr;
        DWORD64 frame = 0;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, i == 0 ? c.Rip : c.Rip - 1, fn, &c, &handlerData, &frame, nullptr);
    }
}
extern "C" __attribute__((noinline, used)) void perf_test_walk_caller(perf::Sample* out, perf::ModuleHolds* holds)
{
    perf_test_walk_target(out, holds);
    __asm__ volatile("" ::: "memory");
}

extern "C" __attribute__((noinline, used)) void perf_test_noop(volatile int* p)
{
    *p = *p + 1;
}
// A function that keeps a frame pointer, so its unwind data names a frame register.
extern "C" __attribute__((noinline, used, optimize("no-omit-frame-pointer"))) void perf_test_fp_func(volatile int* p)
{
    perf_test_noop(p);
    perf_test_noop(p);
}
static unsigned char g_notCode[64];

static quint64 addrOf(void (*f)(volatile int*)) { return reinterpret_cast<quint64>(reinterpret_cast<void*>(f)); }

// The address in perf_test_fp_func just after its prologue, if its unwind data names a frame register.
static bool fpFuncAfterPrologue(quint64* pc)
{
    DWORD64 base = 0;
    const quint64 start = addrOf(perf_test_fp_func);
    PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(start, &base, nullptr);
    if (!fn)
        return false;
    const auto* info = reinterpret_cast<const unsigned char*>(base + fn->UnwindData);
    *pc = base + fn->BeginAddress + info[1];
    return (info[0] & 7) == 1 && (info[3] & 15) == 5 && info[1] > 0;
}

static void testWalkOwnStack()
{
    perf::Sample s{};
    perf::ModuleHolds holds;
    perf_test_walk_caller(&s, &holds);
    CHECK(s.depth >= 3);
    CHECK(s.start[0] == reinterpret_cast<quint64>(reinterpret_cast<void*>(&perf_test_walk_target)));
    CHECK(s.start[1] == reinterpret_cast<quint64>(reinterpret_cast<void*>(&perf_test_walk_caller)));
    // The modules the walk went through are held (the exe, ntdll, kernel32 at least), once each however often.
    const size_t held = holds.size();
    CHECK(held >= 2);
    // The same frames as Windows' unwinder finds, as far as ours goes (it may stop earlier, never differ).
    CHECK(s.depth >= 4 && size_t(s.depth) <= g_refIps.size());
    bool same = true;
    for (int i = 0; i < s.depth; ++i)
        same = same && s.ip[i] == g_refIps[size_t(i)];
    CHECK(same);
    perf::Sample again{};
    perf_test_walk_caller(&again, &holds);
    CHECK(holds.size() == held);
    holds.release();
    CHECK(holds.size() == 0);
}

static void testWalkBadFrameRegister()
{
    quint64 pc = 0;
    CHECK(fpFuncAfterPrologue(&pc)); // the test function really has a frame register
    // The frame register holds a small integer; the unwinder must stop, not read address 1.
    std::vector<unsigned char> buf(4096, 0);
    perf::StackCopy sc;
    sc.base = 0x7ff700000000ull;
    sc.data = buf.data();
    sc.size = buf.size();
    perf::Regs r;
    r.rip = pc;
    r.r[4] = sc.base + 256;
    r.r[5] = 1;
    perf::Sample s{};
    perf::ModuleHolds holds;
    perf::unwindStack(r, sc, &s, &holds);
    CHECK(s.depth == 1 && s.ip[0] == pc && s.truncated == 1);
    // A frame register that points into the real stack but past what was copied.
    r.r[5] = sc.base + sc.size + 4096;
    perf::Sample s2{};
    perf::unwindStack(r, sc, &s2, &holds);
    CHECK(s2.depth == 1);
}

static void testWalkLeafFallbackStaysInCode()
{
    quint64 pc = 0;
    CHECK(fpFuncAfterPrologue(&pc));
    std::vector<unsigned char> buf(4096, 0);
    perf::StackCopy sc;
    sc.base = 0x7ff700000000ull;
    sc.data = buf.data();
    sc.size = buf.size();
    perf::Regs r;
    r.rip = reinterpret_cast<quint64>(&g_notCode[8]); // executing where there is no unwind data
    r.r[4] = sc.base + 64;
    r.r[5] = 1;
    perf::ModuleHolds holds;
    // On top of the stack: an address in the client's code. It is taken as the return address, and the walk goes on
    // in that function without trusting the bogus frame register.
    std::memcpy(buf.data() + 64, &pc, 8);
    perf::Sample a{};
    perf::unwindStack(r, sc, &a, &holds);
    CHECK(a.depth == 2 && a.ip[1] == pc);
    // On top of the stack: a heap pointer. Not code, so the walk ends with the first frame.
    const quint64 heap = reinterpret_cast<quint64>(buf.data());
    std::memcpy(buf.data() + 64, &heap, 8);
    perf::Sample b{};
    perf::unwindStack(r, sc, &b, &holds);
    CHECK(b.depth == 1 && b.truncated == 1);
    // On top of the stack: a small number.
    const quint64 small = 7;
    std::memcpy(buf.data() + 64, &small, 8);
    perf::Sample c{};
    perf::unwindStack(r, sc, &c, &holds);
    CHECK(c.depth == 1);
}

// A thread that sits in a wait, using no CPU.
static DWORD WINAPI idleThread(LPVOID p)
{
    WaitForSingleObject(static_cast<HANDLE>(p), INFINITE);
    return 0;
}

static void testLongFrameSamplerBounds()
{
    QFile exe(QCoreApplication::applicationFilePath());
    CHECK(exe.open(QIODevice::ReadOnly));
    CoffSymbols syms;
    QString err;
    CHECK(syms.load(exe.readAll(), &err));
    const quint64 base = quint64(reinterpret_cast<quintptr>(GetModuleHandleW(nullptr)));

    auto primed = [](perf::LongFrameSampler& s) {
        for (int i = 0; i < 20; ++i) { // an animating view
            s.noteFrame();
            Sleep(5);
        }
    };

    // 1. A view that sat idle: the pause after a swap that came out of a long gap isn't sampled, and nor is
    //    the first swap's pause (nothing is known about it).
    {
        SpinState spin;
        HANDLE th = CreateThread(nullptr, 0, spinThread, &spin, 0, nullptr);
        CHECK(waitFor([&] { return spin.tid != 0 && spin.ticks > 0; }, 5000));
        QTemporaryDir dir;
        perf::SamplerConfig cfg;
        cfg.dir = QDir(dir.path()).filePath("perf");
        cfg.threadId = spin.tid;
        cfg.exeSymbols = &syms;
        cfg.exeBase = base;
        cfg.thresholdMs = 30;
        perf::LongFrameSampler sampler;
        QString why;
        CHECK(sampler.start(cfg, &why));
        sampler.setActive(true);
        sampler.noteFrame();   // the first swap
        Sleep(2300);           // a pause that is not a frame
        sampler.noteFrame();   // a swap after 2.3 s of nothing
        Sleep(300);            // and the pause after it
        sampler.noteFrame();
        Sleep(1000);
        CHECK(*sampler.episodeCounter() == 0);
        // The view animates again: the next long frame is sampled.
        primed(sampler);
        sampler.noteFrame();
        Sleep(300);
        sampler.noteFrame();
        CHECK(waitFor([&] { return *sampler.episodeCounter() >= 1; }, 10000));

        // 2. Two long frames in a row: the worst-frames file is not rewritten for each, only now and then and at the end.
        const long first = *sampler.episodeCounter();
        sampler.noteFrame();
        Sleep(250);
        sampler.noteFrame();
        CHECK(waitFor([&] { return *sampler.episodeCounter() >= first + 1; }, 10000));
        const QString mid = readWhole(sampler.summaryPath());
        CHECK(mid.contains(QString("%1 long frame(s) so far").arg(first)));
        CHECK(!mid.contains(QString("%1 long frame(s) so far").arg(first + 1)));
        // 3. The episode counter belongs to the sampler, not to the thread's state: it stays valid past stop().
        volatile long* counter = sampler.episodeCounter();
        sampler.stop();
        CHECK(counter == sampler.episodeCounter());
        CHECK(*counter == first + 1);
        spin.stop = 1;
        WaitForSingleObject(th, 5000);
        CloseHandle(th);
    }

    // 3b. A freeze that arrives in parts: each busy long frame is recorded, though the gap before the second is
    //     longer than viewIdleMs. A gap in which the thread only waited is still a pause and records nothing.
    {
        SpinState spin;
        HANDLE th = CreateThread(nullptr, 0, spinThread, &spin, 0, nullptr);
        CHECK(waitFor([&] { return spin.tid != 0 && spin.ticks > 0; }, 5000));
        QTemporaryDir dir;
        perf::SamplerConfig cfg;
        cfg.dir = QDir(dir.path()).filePath("perf");
        cfg.threadId = spin.tid;
        cfg.exeSymbols = &syms;
        cfg.exeBase = base;
        cfg.thresholdMs = 30;
        cfg.viewIdleMs = 300;
        perf::LongFrameSampler sampler;
        QString why;
        CHECK(sampler.start(cfg, &why));
        sampler.setActive(true);
        primed(sampler);
        sampler.noteFrame();   // part one starts
        Sleep(500);            // busy, longer than viewIdleMs
        sampler.noteFrame();   // part two starts: the gap before it was a busy frame
        Sleep(500);
        sampler.noteFrame();
        CHECK(waitFor([&] { return *sampler.episodeCounter() >= 2; }, 10000));
        Sleep(300);
        CHECK(*sampler.episodeCounter() == 2);
        sampler.stop();
        spin.stop = 1;
        WaitForSingleObject(th, 5000);
        CloseHandle(th);
    }
    {
        HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        HANDLE th = CreateThread(nullptr, 0, idleThread, ev, 0, nullptr);
        DWORD tid = GetThreadId(th);
        QTemporaryDir dir;
        perf::SamplerConfig cfg;
        cfg.dir = QDir(dir.path()).filePath("perf");
        cfg.threadId = tid;
        cfg.exeSymbols = &syms;
        cfg.exeBase = base;
        cfg.thresholdMs = 30;
        cfg.viewIdleMs = 300;
        perf::LongFrameSampler sampler;
        QString why;
        CHECK(sampler.start(cfg, &why));
        sampler.setActive(true);
        primed(sampler);
        sampler.noteFrame();
        Sleep(500);            // the thread only waited
        sampler.noteFrame();   // so this swap opens a pause
        Sleep(500);
        sampler.noteFrame();
        Sleep(400);
        CHECK(*sampler.episodeCounter() == 0);
        sampler.stop();
        SetEvent(ev);
        WaitForSingleObject(th, 5000);
        CloseHandle(th);
        CloseHandle(ev);
    }

    // 4. A thread that waits is not profiled; the log says so in one line.
    {
        HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        HANDLE th = CreateThread(nullptr, 0, idleThread, ev, 0, nullptr);
        DWORD tid = GetThreadId(th);
        QTemporaryDir dir;
        perf::SamplerConfig cfg;
        cfg.dir = QDir(dir.path()).filePath("perf");
        cfg.threadId = tid;
        cfg.exeSymbols = &syms;
        cfg.exeBase = base;
        cfg.thresholdMs = 30;
        perf::LongFrameSampler sampler;
        QString why;
        CHECK(sampler.start(cfg, &why));
        sampler.setActive(true);
        primed(sampler);
        sampler.noteFrame();
        Sleep(500);
        sampler.noteFrame();
        Sleep(600);
        CHECK(*sampler.episodeCounter() == 0);
        const QString log = readWhole(sampler.logPath());
        CHECK(log.contains("mostly waiting"));
        CHECK(!log.contains("long frame #"));
        sampler.stop();
        SetEvent(ev);
        WaitForSingleObject(th, 5000);
        CloseHandle(th);
        CloseHandle(ev);
    }

    // 5. The log has a size cap: after it, one line says so and no more blocks are written, but frames are still counted.
    {
        SpinState spin;
        HANDLE th = CreateThread(nullptr, 0, spinThread, &spin, 0, nullptr);
        CHECK(waitFor([&] { return spin.tid != 0 && spin.ticks > 0; }, 5000));
        QTemporaryDir dir;
        perf::SamplerConfig cfg;
        cfg.dir = QDir(dir.path()).filePath("perf");
        cfg.threadId = spin.tid;
        cfg.exeSymbols = &syms;
        cfg.exeBase = base;
        cfg.thresholdMs = 30;
        cfg.maxLogBytes = 2500;
        QStringList hookLog;
        cfg.log = [&](const QString& l) { hookLog << l; };
        perf::LongFrameSampler sampler;
        QString why;
        CHECK(sampler.start(cfg, &why));
        sampler.setActive(true);
        for (int i = 1; i <= 6; ++i) {
            primed(sampler);
            sampler.noteFrame();
            Sleep(120);
            sampler.noteFrame();
            CHECK(waitFor([&] { return *sampler.episodeCounter() >= i; }, 10000));
        }
        const QString log = readWhole(sampler.logPath());
        const int blocks = log.count("long frame #");
        CHECK(blocks >= 1 && blocks < 6);
        CHECK(log.count("log size cap reached") == 1);
        CHECK(QFileInfo(sampler.logPath()).size() < 2500 + 400);
        CHECK(QFileInfo(sampler.logPath()).size() > 1000);
        int capLines = 0;
        for (const QString& l : hookLog)
            capLines += l.contains("size cap");
        CHECK(capLines == 1);
        CHECK(*sampler.episodeCounter() == 6);
        const QString summaryPath = sampler.summaryPath();
        sampler.stop();
        CHECK(readWhole(summaryPath).contains("6 long frame(s) so far"));
        spin.stop = 1;
        WaitForSingleObject(th, 5000);
        CloseHandle(th);
    }

    // 6. stop() when the thread is still busy writing: it lets go, and the thread then touches neither the
    //    log callback nor the symbols (here destroyed right after stop()).
    {
        SpinState spin;
        HANDLE th = CreateThread(nullptr, 0, spinThread, &spin, 0, nullptr);
        CHECK(waitFor([&] { return spin.tid != 0 && spin.ticks > 0; }, 5000));
        auto ownSyms = std::make_unique<CoffSymbols>();
        QFile exeFile(QCoreApplication::applicationFilePath());
        CHECK(exeFile.open(QIODevice::ReadOnly));
        CHECK(ownSyms->load(exeFile.readAll(), &err));
        QTemporaryDir dir;
        perf::SamplerConfig cfg;
        cfg.dir = QDir(dir.path()).filePath("perf");
        cfg.threadId = spin.tid;
        cfg.exeSymbols = ownSyms.get();
        cfg.exeBase = base;
        cfg.thresholdMs = 30;
        cfg.stopWaitMs = 0;
        cfg.testDelayAfterFrameMs = 500;
        std::atomic<int> logCalls{0};
        cfg.log = [&](const QString&) { ++logCalls; };
        perf::LongFrameSampler sampler;
        QString why;
        CHECK(sampler.start(cfg, &why));
        sampler.setActive(true);
        primed(sampler);
        sampler.noteFrame();
        Sleep(150);
        sampler.noteFrame();
        Sleep(200); // the thread has the frame and is in its pause before writing
        sampler.stop();
        CHECK(!sampler.running());
        ownSyms.reset(); // what the owner does at exit
        volatile long* counter = sampler.episodeCounter();
        Sleep(900);      // the thread finishes; it must not use the symbols or the callback
        CHECK(logCalls == 0);
        CHECK(*counter == 0);
        spin.stop = 1;
        WaitForSingleObject(th, 5000);
        CloseHandle(th);
    }
}

#ifdef DRYDOCK_AS_MOD
static void testModPatchBridge()
{
    quint8 buf[4] = {0x90, 0x90, 0x90, 0x90};
    const QByteArray orig(reinterpret_cast<const char*>(buf), sizeof buf);
    const QByteArray next("\xCC\xCC\xCC\xCC", 4);
    QString why;

    osm_native = nullptr;
    CHECK(!codepatch::writeChecked(reinterpret_cast<quintptr>(buf), orig, next, &why));
    CHECK(buf[0] == 0x90);

    osm_native = &kTestOsmNative;
    g_modPatchCalls = 0;
    g_modPatchRefuse = true;
    CHECK(!codepatch::writeChecked(reinterpret_cast<quintptr>(buf), orig, next, &why));
    CHECK(g_modPatchCalls == 1 && buf[0] == 0x90);

    g_modPatchRefuse = false;
    CHECK(codepatch::writeChecked(reinterpret_cast<quintptr>(buf), orig, next, &why));
    CHECK(g_modPatchCalls == 2 && buf[0] == 0xCC);
}
#endif

int main(int argc, char** argv)
{
#ifdef DRYDOCK_AS_MOD
    osm_native = &kTestOsmNative;
#endif
    const char* only = argc > 1 ? argv[1] : nullptr; // optional: run just one of the newer tests by name
    auto want = [&](const char* n) { return !only || std::strcmp(only, n) == 0; };
    QApplication app(argc, argv); // QImage scaling, PNG I/O and the save window
    if (only) { // one of the newer tests by name
        if (want("walk-own")) testWalkOwnStack();
        if (want("walk-fp")) testWalkBadFrameRegister();
        if (want("walk-leaf")) testWalkLeafFallbackStaysInCode();
        if (want("sampler-bounds")) testLongFrameSamplerBounds();
        if (want("hull")) testHullVolume();
        if (want("palette-live")) testPaletteLiveSwitch();
        std::printf("%d passed, %d failed\n", g_passed, g_failed);
        return g_failed == 0 ? 0 : 1;
    }
    testCoffReadsOwnSymbols();
    testCoffRejectsGarbage();
    testPatterns();
    testThumbnailFromGrab();
    testThumbnailFromFile();
    testThumbnailLimit();
    testPngText();
    testThumbnailOrigin();
    testSaveDialogLayout();
    testSaveDialogKeys();
    testSaveWindowParentDeleted();
    testReportView();
    testGameLocksReleasedOnThrow();
    testFinalizeDialogOwner();
    testSaveContext();
    testOriginAfterLoad();
    testHookDirAndPaths();
    testHookDirClaim();
    testRequestParsing();
    testRequestIds();
    testResultFileIsAtomic();
    testSignalLatch();
    testRefreshPolicy();
    testLibraryRefresher();
    testLibrarySession();
    testLoadingWording();
    testStaleRequestsExpire();
    testLibraryListRead();
    testMediaSaveDialog();
    testDialogWatch();
    testLibraryRequests();
    testLibraryVerdict();
    testListSettler();
    testExportTarget();
    testBranchWhenTrue();
    testMediaKinds();
    testMediaSaveReply();
    testOutsideStudioRequest();
    testRefreshRequest();
    testStudioWording();
    testOptions();
    testMaskedPatterns();
    testNullVaoGuard();
    testNullVaoGuardUndo();
    testBuildingScanFix();
    testBuildingScanFixOnInstalledClient();
    testMemoryLogFix();
    testMemoryLogFixOnInstalledClient();
    testShaftSmoothing();
    testStreaks();
    testSteadyHalo();
    testLateNebula();
    testWispFix();
    testShaftSourceOnInstalledClient();
    testCloudNoiseSkip();
    testCloudNoiseSkipOnInstalledClient();
    testKeepOnlineDecision();
    testKeepOnlineCheckOnBuiltCode();
    testKeepOnlineCheckOnInstalledClient();
    testDesignerExitGate();
    testCloakPanelFix();
    testPaletteGate();
    testPaletteLiveSwitch();
    testBindingOnInstalledClient();
    testHullVolume();
    testAutosaveNames();
    testTrashAll();
    testTrashAllHardening();
    testEmptyAnswerWording();
    testCoffNearest();
    testShortNameAndDemangle();
    testResolver();
    testAggregateSamples();
    testLongFrameText();
    testWorstFrames();
    testSamplerOptions();
    testLongFrameSamplerOnARealThread();
    testLongFrameSamplerSlowHoldOnlySkips();
    testLongFrameSamplerTurnsItselfOff();
#ifdef DRYDOCK_AS_MOD
    testModPatchBridge();
#endif
    if (want("walk-own")) testWalkOwnStack();
    if (want("walk-fp")) testWalkBadFrameRegister();
    if (want("walk-leaf")) testWalkLeafFallbackStaysInCode();
    if (want("sampler-bounds")) testLongFrameSamplerBounds();
    std::printf("%d passed, %d failed\n", g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
