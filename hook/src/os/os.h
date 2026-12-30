// SPDX-License-Identifier: MIT
// Thin platform OS boundary shared by the hook core on Windows (.dll) and Linux x86_64 (.so).
#pragma once

#include <QByteArray>
#include <QString>

#include <cstddef>
#include <cstdint>

namespace os {

using Module = void*;
using GuardedFn = void (*)(void* ctx);

Module loadModule(const QString& path, bool onlyAlreadyLoaded);
void* symbol(Module mod, const char* name);
void closeModule(Module mod);

bool runGuarded(GuardedFn fn, void* ctx, QString* faultText);
bool isInGuardedCall();

bool detourInstall(void* target, void* replacement, void** trampoline);
bool detourRemove(void* target);

bool readBuildId(const QString& exePath, QString* md5Hex, QString* stampOrBuildId);
const char* managedPluginExt();

uint32_t currentThreadId();
bool verifyP256(const QByteArray& publicKey64, const QByteArray& data, const QByteArray& sig64);
bool writeCodeBytes(void* target, const void* bytes, size_t size, QString* why);
bool swapTablePointer(void* volatile* entry, void* expect, void* to, QString* why);
void* allocNearMemory(uintptr_t target, size_t size);
bool makeExecutable(void* addr, size_t size);
void freeMemory(void* addr, size_t size);

} // namespace os
