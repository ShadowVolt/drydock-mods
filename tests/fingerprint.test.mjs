// SPDX-License-Identifier: MIT
// Tests for tools/fingerprint.mjs ELF64 codeOf() and fingerprint() support.
import assert from 'node:assert/strict';
import test from 'node:test';
import { codeOf, fingerprint } from '../tools/fingerprint.mjs';

function buildSyntheticElf64({
  textVaddr = 0x1000n,
  codeBytes,
  symName = '_Z4testv',
  useDynsym = false,
  includeColdClone = false,
}) {
  // Layout:
  //   0x000: Elf64_Ehdr (64 bytes)
  //   0x040: Elf64_Shdr[4] (4 * 64 = 256 bytes): NULL, .text, .symtab/.dynsym, .strtab
  //   0x140: .text bytes (padded to 16)
  //   symOff: Elf64_Sym entries (24 bytes each)
  //   strOff: string table
  const ehdrSize = 64;
  const shdrSize = 64;
  const shnum = 4;
  const textOff = ehdrSize + shdrSize * shnum;
  const textPadded = Math.ceil(codeBytes.length / 16) * 16;
  const symOff = textOff + textPadded;

  const strParts = [Buffer.from([0])];
  let strCursor = 1;
  const addStr = (s) => {
    const off = strCursor;
    const b = Buffer.from(s + '\0', 'latin1');
    strParts.push(b);
    strCursor += b.length;
    return off;
  };

  const syms = [];
  // Null symbol (index 0)
  syms.push({ name: 0, info: 0, other: 0, shndx: 0, value: 0n, size: 0n });
  if (includeColdClone) {
    syms.push({
      name: addStr(`${symName}.cold`),
      info: 0x12,
      other: 0,
      shndx: 1,
      value: textVaddr,
      size: BigInt(codeBytes.length),
    });
  }
  syms.push({
    name: addStr(symName),
    info: 0x12,
    other: 0,
    shndx: 1,
    value: textVaddr,
    size: BigInt(codeBytes.length),
  });

  const symSize = syms.length * 24;
  const strOff = symOff + symSize;
  const strBuf = Buffer.concat(strParts);
  const totalSize = strOff + strBuf.length;

  const buf = Buffer.alloc(totalSize);

  // ELF header
  buf[0] = 0x7f;
  buf[1] = 0x45; // 'E'
  buf[2] = 0x4c; // 'L'
  buf[3] = 0x46; // 'F'
  buf[4] = 2; // ELFCLASS64
  buf[5] = 1; // ELFDATA2LSB
  buf[6] = 1; // EV_CURRENT
  buf.writeUInt16LE(3, 16); // ET_DYN
  buf.writeUInt16LE(62, 18); // EM_X86_64
  buf.writeUInt32LE(1, 20); // EV_CURRENT
  buf.writeBigUInt64LE(BigInt(ehdrSize), 40); // e_shoff
  buf.writeUInt16LE(ehdrSize, 52); // e_ehsize
  buf.writeUInt16LE(shdrSize, 58); // e_shentsize
  buf.writeUInt16LE(shnum, 60); // e_shnum

  const writeShdr = (idx, { type, flags, addr, offset, size, link, entsize }) => {
    const at = ehdrSize + idx * shdrSize;
    buf.writeUInt32LE(type, at + 4);
    buf.writeBigUInt64LE(flags, at + 8);
    buf.writeBigUInt64LE(addr, at + 16);
    buf.writeBigUInt64LE(offset, at + 24);
    buf.writeBigUInt64LE(size, at + 32);
    buf.writeUInt32LE(link, at + 40);
    buf.writeBigUInt64LE(entsize, at + 56);
  };

  // Section 0: SHT_NULL
  writeShdr(0, { type: 0, flags: 0n, addr: 0n, offset: 0n, size: 0n, link: 0, entsize: 0n });
  // Section 1: .text (SHT_PROGBITS)
  writeShdr(1, {
    type: 1,
    flags: 6n,
    addr: textVaddr,
    offset: BigInt(textOff),
    size: BigInt(codeBytes.length),
    link: 0,
    entsize: 0n,
  });
  // Section 2: .symtab (2) or .dynsym (11)
  writeShdr(2, {
    type: useDynsym ? 11 : 2,
    flags: 0n,
    addr: 0n,
    offset: BigInt(symOff),
    size: BigInt(symSize),
    link: 3,
    entsize: 24n,
  });
  // Section 3: .strtab (SHT_STRTAB = 3)
  writeShdr(3, {
    type: 3,
    flags: 0n,
    addr: 0n,
    offset: BigInt(strOff),
    size: BigInt(strBuf.length),
    link: 0,
    entsize: 0n,
  });

  codeBytes.copy(buf, textOff);
  for (let i = 0; i < syms.length; i++) {
    const at = symOff + i * 24;
    buf.writeUInt32LE(syms[i].name, at);
    buf[at + 4] = syms[i].info;
    buf[at + 5] = syms[i].other;
    buf.writeUInt16LE(syms[i].shndx, at + 6);
    buf.writeBigUInt64LE(syms[i].value, at + 8);
    buf.writeBigUInt64LE(syms[i].size, at + 16);
  }
  strBuf.copy(buf, strOff);
  return buf;
}

test('ELF64 codeOf reads .symtab symbol and fingerprint stays stable across load addresses', () => {
  // push rbp; mov rbp, rsp; call rel32(+0x1234); pop rbp; ret
  const codeA = Buffer.from([0x55, 0x48, 0x89, 0xe5, 0xe8, 0x34, 0x12, 0x00, 0x00, 0x5d, 0xc3]);
  const codeB = Buffer.from([0x55, 0x48, 0x89, 0xe5, 0xe8, 0x78, 0x56, 0x00, 0x00, 0x5d, 0xc3]);

  const elfA = buildSyntheticElf64({ textVaddr: 0x401000n, codeBytes: codeA, symName: '_ZN4DaSc10RenderLastEv' });
  const elfB = buildSyntheticElf64({ textVaddr: 0x502000n, codeBytes: codeB, symName: '_ZN4DaSc10RenderLastEv' });

  const extractedA = codeOf(elfA, '_ZN4DaSc10RenderLastEv');
  const extractedB = codeOf(elfB, '_ZN4DaSc10RenderLastEv');
  assert.ok(extractedA);
  assert.ok(extractedB);
  assert.deepEqual(Buffer.from(extractedA), codeA);
  assert.deepEqual(Buffer.from(extractedB), codeB);

  const fpA = fingerprint(extractedA);
  const fpB = fingerprint(extractedB);
  assert.match(fpA, /^[0-9a-f]{64}$/);
  assert.equal(fpA, fpB);
});

test('ELF64 codeOf falls back to .dynsym and skips .cold clones', () => {
  const code = Buffer.from([0x31, 0xc0, 0xc3]); // xor eax, eax; ret
  const elf = buildSyntheticElf64({
    textVaddr: 0x2000n,
    codeBytes: code,
    symName: '_Z3foov',
    useDynsym: true,
    includeColdClone: true,
  });

  const extracted = codeOf(elf, '_Z3foov');
  assert.ok(extracted);
  assert.deepEqual(Buffer.from(extracted), code);
  assert.match(fingerprint(extracted), /^[0-9a-f]{64}$/);

  const extractedUint8 = codeOf(new Uint8Array(elf), '_Z3foov');
  assert.ok(extractedUint8);
  assert.deepEqual(Buffer.from(extractedUint8), code);
});

test('ELF64 codeOf returns null for missing symbol', () => {
  const code = Buffer.from([0xc3]);
  const elf = buildSyntheticElf64({ codeBytes: code, symName: '_Z6existsv' });
  assert.equal(codeOf(elf, '_Z7missingv'), null);
});
