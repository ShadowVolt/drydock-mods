// SPDX-License-Identifier: BSD-2-Clause
// How long an x86-64 instruction is, and which parts it has: hook/third_party/minhook/src/hde/hde64.c, line for line, so that the tool and the hook come to the same.
// Hacker Disassembler Engine 64 C, Copyright (c) 2008-2009, Vyacheslav Patkov. All rights reserved. The license is in hook/third_party/minhook/LICENSE.txt.
import { readFileSync } from 'node:fs';

export const F = {
  MODRM: 0x1,
  SIB: 0x2,
  IMM8: 0x4,
  IMM16: 0x8,
  IMM32: 0x10,
  IMM64: 0x20,
  DISP8: 0x40,
  DISP16: 0x80,
  DISP32: 0x100,
  RELATIVE: 0x200,
  ERROR: 0x1000,
};
const C = { MODRM: 0x01, IMM8: 0x02, IMM16: 0x04, IMM_P66: 0x10, REL8: 0x20, REL32: 0x40, GROUP: 0x80, ERROR: 0xff };
const PRE = { NONE: 0x01, F2: 0x02, F3: 0x04, P66: 0x08, P67: 0x10, LOCK: 0x20, SEG: 0x40 };
const DELTA = { OPCODES: 0x4a, FPU_REG: 0xfd, FPU_MODRM: 0x104, PREFIXES: 0x13c, OP_LOCK_OK: 0x1ae, OP2_LOCK_OK: 0x1c6, OP_ONLY_MEM: 0x1d8, OP2_ONLY_MEM: 0x1e7 };

// The table is the C file's own.
const source = readFileSync(new URL('../hook/third_party/minhook/src/hde/table64.h', import.meta.url), 'latin1');
const T = Uint8Array.from(source.slice(source.indexOf('hde64_table[]')).match(/0x[0-9a-f]{2}/g), Number);

/** The instruction at `at`: { len, flags, rep, rexB, opcode, opcode2, mod, rm, imm }. `code` needs 32 bytes more than its instructions. */
export function disasm(code, at) {
  let p = at;
  let pref = 0;
  let c = 0;
  let flags = 0;
  let rep = 0;
  for (let x = 16; x; x--) {
    c = code[p++];
    if (c === 0xf3) (rep = c), (pref |= PRE.F3);
    else if (c === 0xf2) (rep = c), (pref |= PRE.F2);
    else if (c === 0xf0) pref |= PRE.LOCK;
    else if (c === 0x26 || c === 0x2e || c === 0x36 || c === 0x3e || c === 0x64 || c === 0x65) pref |= PRE.SEG;
    else if (c === 0x66) pref |= PRE.P66;
    else if (c === 0x67) pref |= PRE.P67;
    else break;
  }
  if (!pref) pref |= PRE.NONE;

  let op64 = 0;
  let rexB = 0;
  let wrongOpcode = false;
  let opcode = 0;
  let first = 0;
  let opcode2 = 0;
  let ht = 0;
  if ((c & 0xf0) === 0x40) {
    if ((c & 0xf) >> 3 && (code[p] & 0xf8) === 0xb8) op64++;
    rexB = c & 1;
    c = code[p++];
    if ((c & 0xf0) === 0x40) {
      opcode = c;
      wrongOpcode = true;
    }
  }
  let cflags = 0;
  if (!wrongOpcode) {
    first = c;
    if (c === 0x0f) {
      opcode2 = c = code[p++];
      ht += DELTA.OPCODES;
    } else if (c >= 0xa0 && c <= 0xa3) {
      op64++;
      if (pref & PRE.P67) pref |= PRE.P66;
      else pref &= ~PRE.P66;
    }
    opcode = c;
    cflags = T[ht + T[ht + (opcode >> 2)] + (opcode & 3)];
    if (cflags === C.ERROR) wrongOpcode = true;
  }
  if (wrongOpcode) {
    flags |= F.ERROR;
    cflags = 0;
    if ((opcode & -3) === 0x24) cflags++;
  }

  let x = 0;
  if (cflags & C.GROUP) {
    const t = ht + (cflags & 0x7f);
    cflags = T[t];
    x = T[t + 1];
  }
  if (opcode2) {
    ht = DELTA.PREFIXES;
    if (T[ht + T[ht + (opcode >> 2)] + (opcode & 3)] & pref) flags |= F.ERROR;
  }

  let mod = 0;
  let rm = 0;
  if (cflags & C.MODRM) {
    flags |= F.MODRM;
    c = code[p++];
    let mMod = c >> 6;
    const mRm = c & 7;
    const reg = (c & 0x3f) >> 3;
    mod = mMod;
    rm = mRm;
    if (x && (x << reg) & 0x80) flags |= F.ERROR;

    if (!opcode2 && opcode >= 0xd9 && opcode <= 0xdf) {
      const t = opcode - 0xd9;
      const bits = mMod === 3 ? T[DELTA.FPU_MODRM + t * 8 + reg] << mRm : T[DELTA.FPU_REG + t] << reg;
      if (bits & 0x80) flags |= F.ERROR;
    }

    if (pref & PRE.LOCK) {
      if (mMod === 3) flags |= F.ERROR;
      else {
        const op = opcode2 ? opcode : opcode & -2;
        const end = opcode2 ? DELTA.OP_ONLY_MEM : DELTA.OP2_LOCK_OK;
        let isRight = false;
        for (let t = opcode2 ? DELTA.OP2_LOCK_OK : DELTA.OP_LOCK_OK; t !== end; t += 2)
          if (T[t] === op) {
            isRight = !((T[t + 1] << reg) & 0x80);
            break;
          }
        if (!isRight) flags |= F.ERROR;
      }
    }

    let wrongOperand = false;
    let isSettled = true;
    if (opcode2 && (opcode === 0x20 || opcode === 0x22)) {
      mMod = 3;
      wrongOperand = reg > 4 || reg === 1;
    } else if (opcode2 && (opcode === 0x21 || opcode === 0x23)) {
      mMod = 3;
      wrongOperand = reg === 4 || reg === 5;
    } else if (!opcode2 && opcode === 0x8c) wrongOperand = reg > 5;
    else if (!opcode2 && opcode === 0x8e) wrongOperand = reg === 1 || reg > 5;
    else isSettled = false;

    if (!isSettled) {
      if (mMod === 3) {
        let t = opcode2 ? DELTA.OP2_ONLY_MEM : DELTA.OP_ONLY_MEM;
        const end = opcode2 ? T.length : DELTA.OP2_ONLY_MEM;
        for (; t !== end; t += 3)
          if (T[t] === opcode) {
            wrongOperand = !!(T[t + 1] & pref) && !((T[t + 2] << reg) & 0x80);
            break;
          }
      } else if (opcode2) {
        if (opcode === 0x50 || opcode === 0xd7 || opcode === 0xf7) wrongOperand = !!(pref & (PRE.NONE | PRE.P66));
        else if (opcode === 0xd6) wrongOperand = !!(pref & (PRE.F2 | PRE.F3));
        else if (opcode === 0xc5) wrongOperand = true;
      }
    }
    if (wrongOperand) flags |= F.ERROR;

    c = code[p++];
    if (reg <= 1) {
      if (opcode === 0xf6) cflags |= C.IMM8;
      else if (opcode === 0xf7) cflags |= C.IMM_P66;
    }

    let disp = 0;
    if (mMod === 0) {
      if (pref & PRE.P67) {
        if (mRm === 6) disp = 2;
      } else if (mRm === 5) disp = 4;
    } else if (mMod === 1) disp = 1;
    else if (mMod === 2) disp = pref & PRE.P67 ? 2 : 4;

    if (mMod !== 3 && mRm === 4) {
      flags |= F.SIB;
      p++;
      if ((c & 7) === 5 && !(mMod & 1)) disp = 4;
    }
    p--;
    if (disp === 1) flags |= F.DISP8;
    else if (disp === 2) flags |= F.DISP16;
    else if (disp === 4) flags |= F.DISP32;
    p += disp;
  } else if (pref & PRE.LOCK) flags |= F.ERROR;

  // The immediate value, as a signed number where it is relative.
  let imm = 0;
  const view = new DataView(code.buffer, code.byteOffset, code.byteLength);
  const relative = (bytes) => {
    flags |= F.RELATIVE | (bytes === 1 ? F.IMM8 : bytes === 2 ? F.IMM16 : F.IMM32);
    imm = bytes === 1 ? view.getInt8(p) : bytes === 2 ? view.getInt16(p, true) : view.getInt32(p, true);
    p += bytes;
  };
  const plain = (bytes) => {
    flags |= bytes === 1 ? F.IMM8 : bytes === 2 ? F.IMM16 : bytes === 4 ? F.IMM32 : F.IMM64;
    p += bytes;
  };
  let isDone = false;
  let is16 = false;
  if (cflags & C.IMM_P66) {
    if (cflags & C.REL32) {
      relative(pref & PRE.P66 ? 2 : 4);
      isDone = true;
    } else if (op64) plain(8);
    else if (!(pref & PRE.P66)) plain(4);
    else is16 = true;
  }
  if (!isDone) {
    if (is16 || cflags & C.IMM16) plain(2);
    if (cflags & C.IMM8) plain(1);
    if (cflags & C.REL32) relative(4);
    else if (cflags & C.REL8) relative(1);
  }

  let len = p - at;
  if (len > 15) {
    flags |= F.ERROR;
    len = 15;
  }
  return { len, flags, rep, rexB, opcode: first, opcode2, mod, rm, imm };
}
