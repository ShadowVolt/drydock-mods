// SPDX-License-Identifier: MIT
#include "fingerprint.h"

#include "../../third_party/minhook/src/hde/hde64.h"

#include <QCryptographicHash>

#include <cstring>
#include <vector>

namespace core {

namespace {

// How many bytes of the instruction its immediate value has; they are its last ones.
uint32_t immediateBytes(const hde64s& in)
{
    return (in.flags & F_IMM8 ? 1u : 0u) + (in.flags & F_IMM16 ? 2u : 0u) + (in.flags & F_IMM32 ? 4u : 0u) + (in.flags & F_IMM64 ? 8u : 0u);
}

int64_t relativeTarget(const hde64s& in)
{
    if (in.flags & F_IMM8)
        return int8_t(in.imm.imm8);
    if (in.flags & F_IMM16)
        return int16_t(in.imm.imm16);
    return int32_t(in.imm.imm32);
}

bool isPadding(const hde64s& in)
{
    if (in.opcode == 0x0f)
        return in.opcode2 == 0x1f;
    return in.opcode == 0xcc || (in.opcode == 0x90 && !in.p_rep && !in.rex_b); // f3 90 is a pause, 41 90 an exchange
}

} // namespace

QByteArray fingerprint(const uint8_t* code, size_t size)
{
    if (!code || !size)
        return QByteArray();
    // hde64 can look a few bytes past an instruction.
    std::vector<uint8_t> bytes(code, code + size);
    bytes.resize(size + 32);
    std::vector<uint8_t> kept(code, code + size);
    size_t end = 0; // behind the last instruction that isn't padding
    for (size_t at = 0; at < size;) {
        hde64s in;
        const uint32_t length = hde64_disasm(&bytes[at], &in);
        if (in.flags & F_ERROR || !length || at + length > size)
            return QByteArray();
        const uint32_t immediate = immediateBytes(in);
        if (in.flags & F_RELATIVE) {
            const int64_t target = int64_t(at + length) + relativeTarget(in);
            if (target < 0 || target >= int64_t(size))
                std::memset(&kept[at + length - immediate], 0, immediate);
        }
        if (in.flags & F_MODRM && in.flags & F_DISP32 && in.modrm_mod == 0 && in.modrm_rm == 5)
            std::memset(&kept[at + length - immediate - 4], 0, 4);
        at += length;
        if (!isPadding(in))
            end = at;
    }
    if (!end)
        return QByteArray();
    return QCryptographicHash::hash(QByteArray::fromRawData(reinterpret_cast<const char*>(kept.data()), int(end)), QCryptographicHash::Sha256).toHex();
}

} // namespace core
