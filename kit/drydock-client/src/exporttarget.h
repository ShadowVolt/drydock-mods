// SPDX-License-Identifier: MIT
// Writing a library design to a new .SoH without ever replacing a file.
//
// The game's writer (AuDesign::SaveToFile, reached through DaDesigner::SaveToFile) opens its path with
// QFile::WriteOnly, which truncates whatever is there. So the hook checks the folder before the studio's
// design is replaced (newFileProblem), and has the game write a temporary file beside the target, which is
// then moved into place with a rename that fails rather than replace a file that appeared meanwhile.
#pragma once

#include <QString>

#include <functional>

// Why `file` can't be written as a new file, or empty if it can. The folder must exist and take a new
// file (checked by making and removing a small probe file there, since Windows folder attributes don't say
// whether a file can be made), and `file` must not exist yet.
QString newFileProblem(const QString& file);

// Writes the new `file`: `write(tempPath)` writes a temporary file in the same folder, which is then
// renamed to `file`. The rename never replaces an existing file. The temporary file is removed on every
// failure; `*error` says why on false.
bool writeNewFile(const QString& file, const std::function<bool(const QString& tempPath)>& write, QString* error);
