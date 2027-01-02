// SPDX-License-Identifier: MIT
// ELF64 .symtab/.dynsym symbol lookup with PIE load base and GNU Build-ID reader.
#pragma once

#include <QString>

#include <cstddef>
#include <cstdint>

namespace elf {

struct SymbolInfo
{
    uintptr_t addr = 0;
    size_t size = 0;
};

bool findSymbolInfo(const QString& exePath, const char* mangledName, SymbolInfo* out);
uintptr_t findSymbol(const QString& exePath, const char* mangledName);
uintptr_t mainExeBase();
bool readBuildId(const QString& exePath, QString* buildIdHex);
void clearCache();
uint64_t cacheLoadCountForTest();

} // namespace elf
