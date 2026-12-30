// SPDX-License-Identifier: MIT
// The fingerprint of a function: the same wherever the linker puts it, another one when an instruction changes.
#pragma once

#include <QByteArray>

#include <cstddef>
#include <cstdint>

namespace core {

// The sha256, as 64 lower-case hex digits, of the function's code with these set to 0: the target of every call and jump that leaves
// the function, and of every address relative to the instruction (mod 0, r/m 5). Jumps inside it stay as they are. Padding behind the last
// instruction (cc, 90, 66 90 and the longer nops) isn't part of it. Empty when an instruction can't be read: such a function has no fingerprint, and no mixin.
// Lengths come from MinHook's hde64. `node tools/fingerprint.mjs` does the same and must come to the same.
QByteArray fingerprint(const uint8_t* code, size_t size);

} // namespace core
