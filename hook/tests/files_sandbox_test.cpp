// SPDX-License-Identifier: MIT
// Standalone unit test for FolderSandbox security and listing rules.
#include "mods/files.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include <cstdio>
#include <cstdlib>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace {

int g_failures = 0;

void expect(bool cond, const char* what)
{
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++g_failures;
    }
}

bool writeBytes(const QString& path, const QByteArray& data)
{
    const QFileInfo fi(path);
    QDir().mkpath(fi.path());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    return f.write(data) == data.size();
}

void testRejectPath(const QString& root, const QString& badPath, const char* label)
{
    QByteArray out;
    QString err;
    const bool ok = FolderSandbox::readFile(root, badPath, 0, &out, 1024, &err);
    expect(!ok, label);
    expect(out.isEmpty(), "rejected read leaves output empty");
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    QTemporaryDir temp;
    expect(temp.isValid(), "temp dir created");
    const QString root = temp.filePath(QStringLiteral("sandbox"));
    const QString outside = temp.filePath(QStringLiteral("outside"));
    expect(QDir().mkpath(root), "sandbox root created");
    expect(QDir().mkpath(outside), "outside dir created");

    // Valid assets with matching magic bytes.
    const QByteArray oggBytes = QByteArray("OggS\x00\x02\x00\x00\x00\x00\x00\x00\x00\x00payload-ogg", 25);
    const QByteArray pngBytes = QByteArray("\x89PNG\r\n\x1A\n\x00\x00\x00\rIHDR", 16);
    const QByteArray wavBytes = QByteArray("RIFF\x24\x00\x00\x00WAVEfmt ", 16);
    const QByteArray mp3Id3Bytes = QByteArray("ID3\x03\x00\x00\x00\x00\x00\x00frame", 15);
    const QByteArray mp3SyncBytes = QByteArray("\xFF\xFB\x90\x64\x00\x00\x00\x00", 8);
    const QByteArray flacBytes = QByteArray("fLaC\x00\x00\x00\x22payload", 15);
    const QByteArray jpgBytes = QByteArray("\xFF\xD8\xFF\xE0\x00\x10JFIF", 10);
    const QByteArray webpBytes = QByteArray("RIFF\x10\x00\x00\x00WEBPVP8 ", 16);

    expect(writeBytes(root + QStringLiteral("/combat/theme.ogg"), oggBytes), "write combat/theme.ogg");
    expect(writeBytes(root + QStringLiteral("/bg.png"), pngBytes), "write bg.png");
    expect(writeBytes(root + QStringLiteral("/a/b/c.ogg"), oggBytes), "write depth-3 a/b/c.ogg");
    expect(writeBytes(root + QStringLiteral("/sfx/ping.wav"), wavBytes), "write sfx/ping.wav");
    expect(writeBytes(root + QStringLiteral("/music/song.mp3"), mp3Id3Bytes), "write music/song.mp3");
    expect(writeBytes(root + QStringLiteral("/music/raw.mp3"), mp3SyncBytes), "write music/raw.mp3");
    expect(writeBytes(root + QStringLiteral("/music/lossless.flac"), flacBytes), "write music/lossless.flac");
    expect(writeBytes(root + QStringLiteral("/art/pic.jpg"), jpgBytes), "write art/pic.jpg");
    expect(writeBytes(root + QStringLiteral("/art/pic.webp"), webpBytes), "write art/pic.webp");

    // Files that must be skipped by listFiles and/or rejected by readFile.
    expect(writeBytes(outside + QStringLiteral("/secret.txt"), QByteArray("top-secret")), "write outside secret.txt");
    expect(writeBytes(outside + QStringLiteral("/escape.ogg"), oggBytes), "write outside escape.ogg");
    expect(writeBytes(root + QStringLiteral("/.hidden.ogg"), oggBytes), "write .hidden.ogg");
    expect(writeBytes(root + QStringLiteral("/.hidden_dir/track.ogg"), oggBytes), "write .hidden_dir/track.ogg");
    expect(writeBytes(root + QStringLiteral("/a/b/c/d.ogg"), oggBytes), "write depth-4 a/b/c/d.ogg");
    expect(writeBytes(root + QStringLiteral("/notes.txt"), QByteArray("hello")), "write disallowed notes.txt");
    expect(writeBytes(root + QStringLiteral("/spoof_text.png"), QByteArray("not a png")), "write spoof_text.png");
    expect(writeBytes(root + QStringLiteral("/spoof_mz.png"), QByteArray("MZ\x90\x00\x03\x00\x00\x00", 8)), "write spoof_mz.png");
    expect(writeBytes(root + QStringLiteral("/spoof.ogg"), QByteArray("not an ogg")), "write spoof.ogg");
    expect(writeBytes(root + QStringLiteral("/spoof.wav"), QByteArray("RIFF\x00\x00\x00\x00AVI ", 12)), "write spoof.wav");
    expect(writeBytes(root + QStringLiteral("/spoof.mp3"), QByteArray("not an mp3")), "write spoof.mp3");
    expect(writeBytes(root + QStringLiteral("/spoof.flac"), QByteArray("not a flac")), "write spoof.flac");
    expect(writeBytes(root + QStringLiteral("/spoof.jpg"), QByteArray("not a jpeg")), "write spoof.jpg");
    expect(writeBytes(root + QStringLiteral("/spoof.webp"), QByteArray("RIFF\x00\x00\x00\x00WAVE", 12)), "write spoof.webp");

    // Attempt symlink escaping root (may require privilege on Windows).
    const QString symlinkPath = root + QStringLiteral("/escape_link.ogg");
    const QString outsideTarget = outside + QStringLiteral("/escape.ogg");
#ifdef _WIN32
    const bool symlinkCreated = CreateSymbolicLinkW(
        reinterpret_cast<const wchar_t*>(symlinkPath.utf16()),
        reinterpret_cast<const wchar_t*>(outsideTarget.utf16()),
        0) != 0;
#else
    const bool symlinkCreated = QFile::link(outsideTarget, symlinkPath);
#endif
    if (symlinkCreated) {
        testRejectPath(root, QStringLiteral("escape_link.ogg"), "reject symlink escaping root");
    } else {
        std::printf("SKIP: symlink creation denied by OS without privilege\n");
    }

    // Traversal, absolute, backslash, drive letter, NUL byte, reserved names, hidden, depth > 3, bad extensions.
    testRejectPath(root, QString::fromLatin1("a\0b.ogg", 7), "reject embedded NUL byte");
    testRejectPath(root, QStringLiteral("../secret.txt"), "reject ../secret.txt");
    testRejectPath(root, QStringLiteral("a/../../b.ogg"), "reject a/../../b.ogg");
    testRejectPath(root, QStringLiteral("/etc/passwd"), "reject /etc/passwd");
    testRejectPath(root, QStringLiteral("C:\\Windows\\win.ini"), "reject C:\\Windows\\win.ini");
    testRejectPath(root, QStringLiteral("a\\b.ogg"), "reject a\\b.ogg");
    testRejectPath(root, QStringLiteral("CON.wav"), "reject CON.wav");
    testRejectPath(root, QStringLiteral("NUL"), "reject NUL");
    testRejectPath(root, QStringLiteral("lpt1.ogg"), "reject lpt1.ogg");
    testRejectPath(root, QStringLiteral("COM9.mp3"), "reject COM9.mp3");
    testRejectPath(root, QStringLiteral(".hidden.ogg"), "reject .hidden.ogg");
    testRejectPath(root, QStringLiteral(".hidden_dir/track.ogg"), "reject .hidden_dir/track.ogg");
    testRejectPath(root, QStringLiteral("a/b/c/d.ogg"), "reject depth > 3 (a/b/c/d.ogg)");
    testRejectPath(root, QStringLiteral("notes.txt"), "reject disallowed extension notes.txt");
    testRejectPath(root, QStringLiteral(""), "reject empty relative path");

    // Spoofed magic bytes.
    testRejectPath(root, QStringLiteral("spoof_text.png"), "reject spoofed .png containing 'not a png'");
    testRejectPath(root, QStringLiteral("spoof_mz.png"), "reject spoofed .png containing MZ header");
    testRejectPath(root, QStringLiteral("spoof.ogg"), "reject spoofed .ogg");
    testRejectPath(root, QStringLiteral("spoof.wav"), "reject spoofed .wav (AVI)");
    testRejectPath(root, QStringLiteral("spoof.mp3"), "reject spoofed .mp3");
    testRejectPath(root, QStringLiteral("spoof.flac"), "reject spoofed .flac");
    testRejectPath(root, QStringLiteral("spoof.jpg"), "reject spoofed .jpg");
    testRejectPath(root, QStringLiteral("spoof.webp"), "reject spoofed .webp (WAVE)");

    // Valid reads and offset slicing.
    QByteArray readOut;
    QString err;
    expect(FolderSandbox::readFile(root, QStringLiteral("combat/theme.ogg"), 0, &readOut, 1024, &err), "read combat/theme.ogg");
    expect(readOut == oggBytes, "combat/theme.ogg contents match");

    expect(FolderSandbox::readFile(root, QStringLiteral("bg.png"), 0, &readOut, 1024, &err), "read bg.png");
    expect(readOut == pngBytes, "bg.png contents match");

    expect(FolderSandbox::readFile(root, QStringLiteral("bg.png"), 4, &readOut, 4, &err), "read bg.png offset 4 len 4");
    expect(readOut == pngBytes.mid(4, 4), "bg.png offset slice matches");

    expect(FolderSandbox::readFile(root, QStringLiteral("bg.png"), uint32_t(pngBytes.size() + 10), &readOut, 16, &err), "read bg.png past EOF");
    expect(readOut.isEmpty(), "past-EOF read returns empty bytes");

    expect(FolderSandbox::readFile(root, QStringLiteral("a/b/c.ogg"), 0, &readOut, 1024, &err), "read depth-3 a/b/c.ogg");
    expect(FolderSandbox::readFile(root, QStringLiteral("sfx/ping.wav"), 0, &readOut, 1024, &err), "read sfx/ping.wav");
    expect(FolderSandbox::readFile(root, QStringLiteral("music/song.mp3"), 0, &readOut, 1024, &err), "read music/song.mp3");
    expect(FolderSandbox::readFile(root, QStringLiteral("music/raw.mp3"), 0, &readOut, 1024, &err), "read music/raw.mp3");
    expect(FolderSandbox::readFile(root, QStringLiteral("music/lossless.flac"), 0, &readOut, 1024, &err), "read music/lossless.flac");
    expect(FolderSandbox::readFile(root, QStringLiteral("art/pic.jpg"), 0, &readOut, 1024, &err), "read art/pic.jpg");
    expect(FolderSandbox::readFile(root, QStringLiteral("art/pic.webp"), 0, &readOut, 1024, &err), "read art/pic.webp");

    // Directory listing: sorted lexicographically, excludes hidden/disallowed/depth>3/symlink.
    QStringList listed;
    expect(FolderSandbox::listFiles(root, &listed, &err), "listFiles succeeds");
    expect(listed.contains(QStringLiteral("combat/theme.ogg")), "listed contains combat/theme.ogg");
    expect(listed.contains(QStringLiteral("bg.png")), "listed contains bg.png");
    expect(listed.contains(QStringLiteral("a/b/c.ogg")), "listed contains a/b/c.ogg");
    expect(!listed.contains(QStringLiteral(".hidden.ogg")), "listed excludes .hidden.ogg");
    expect(!listed.contains(QStringLiteral(".hidden_dir/track.ogg")), "listed excludes .hidden_dir/track.ogg");
    expect(!listed.contains(QStringLiteral("a/b/c/d.ogg")), "listed excludes depth-4 a/b/c/d.ogg");
    expect(!listed.contains(QStringLiteral("notes.txt")), "listed excludes notes.txt");
    if (symlinkCreated)
        expect(!listed.contains(QStringLiteral("escape_link.ogg")), "listed excludes escape_link.ogg");

    QStringList sortedCopy = listed;
    sortedCopy.sort();
    expect(listed == sortedCopy, "listFiles output is sorted lexicographically");

    if (g_failures > 0) {
        std::fprintf(stderr, "files_sandbox_test: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("files_sandbox_test: all checks passed (%d listed)\n", listed.size());
    return 0;
}
