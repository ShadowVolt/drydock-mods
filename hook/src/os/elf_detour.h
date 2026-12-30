// SPDX-License-Identifier: MIT
// Clean-room permissive x86_64 ELF inline detour interface.
#pragma once

#include <cstddef>

namespace elf {

bool installDetour(void* target, void* replacement, void** trampoline);
bool removeDetour(void* target);
size_t measurePrologue(const void* code, size_t minBytes);

} // namespace elf
