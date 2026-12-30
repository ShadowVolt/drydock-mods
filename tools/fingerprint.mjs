// SPDX-License-Identifier: MIT
// The fingerprint of a function in a version of the game, for `mixins` in mod.json. The same as the hook works out in the running game (hook/src/core/fingerprint.h).
//
//   node tools/fingerprint.mjs <OpenShores.exe|OpenShores> <function>    the function by its exact name in the binary's symbol table. The file is only read.
import { createHash } from 'node:crypto';
import { readFileSync } from 'node:fs';
import { pathToFileURL } from 'node:url';
import { F, disasm } from './hde64.mjs';

const MOST = 0x10000; // hook/src/core/binding.cpp, Binding::code

function codeOfElf64(bytes, name, view, wrong) {
  const u16 = (at) => view.getUint16(at, true);
  const u32 = (at) => view.getUint32(at, true);
  const u64 = (at) => view.getBigUint64(at, true);
  const total = BigInt(bytes.length);

  if (bytes.length < 64) throw wrong('truncated ELF64 header');
  if (bytes[4] !== 2) throw wrong('not ELF64');
  if (bytes[5] !== 1) throw wrong('not little-endian ELF64');
  if (u16(18) !== 62) throw wrong('not x86-64');

  const shoff = u64(40);
  const shentsize = u16(58);
  const shnum = u16(60);
  if (shentsize < 64 || shnum === 0) throw wrong('no section headers');
  if (shoff + BigInt(shnum) * BigInt(shentsize) > total) throw wrong('section headers out of bounds');

  const sections = [];
  for (let i = 0; i < shnum; i++) {
    const at = Number(shoff + BigInt(i) * BigInt(shentsize));
    sections.push({
      type: u32(at + 4),
      addr: u64(at + 16),
      offset: u64(at + 24),
      size: u64(at + 32),
      link: u32(at + 40),
      entsize: u64(at + 56),
    });
  }

  const wanted = Buffer.from(name, 'latin1');
  const SHT_SYMTAB = 2;
  const SHT_DYNSYM = 11;
  const SHN_UNDEF = 0;
  let sawSymtab = false;

  const COLD = Buffer.from('.cold', 'latin1');
  const isColdClone = (buf) => {
    if (buf.length < COLD.length) return false;
    for (let i = 0; i <= buf.length - COLD.length; i++) {
      let ok = true;
      for (let k = 0; k < COLD.length; k++) {
        if (buf[i + k] !== COLD[k]) {
          ok = false;
          break;
        }
      }
      if (ok) return true;
    }
    return false;
  };

  for (const targetType of [SHT_SYMTAB, SHT_DYNSYM]) {
    for (const symSh of sections) {
      if (symSh.type !== targetType) continue;
      sawSymtab = true;
      if (symSh.entsize < 24n || symSh.link >= sections.length) continue;
      if (symSh.offset > total || symSh.size > total - symSh.offset) continue;

      const strSh = sections[symSh.link];
      if (strSh.offset > total || strSh.size > total - strSh.offset) continue;

      const strOff = Number(strSh.offset);
      const strSize = Number(strSh.size);
      const symOff = symSh.offset;
      const symCount = symSh.size / symSh.entsize;

      for (let i = 0n; i < symCount; i++) {
        const at = Number(symOff + i * symSh.entsize);
        const stName = u32(at);
        const stShndx = u16(at + 6);
        const stValue = u64(at + 8);
        const stSize = u64(at + 16);

        if (stValue === 0n || stShndx === SHN_UNDEF || stShndx >= sections.length || stName >= strSize) continue;

        const nameStart = strOff + stName;
        const maxEnd = strOff + strSize;
        let nameEnd = nameStart;
        while (nameEnd < maxEnd && bytes[nameEnd] !== 0) nameEnd++;
        const symName = bytes.subarray(nameStart, nameEnd);
        if (isColdClone(symName)) continue;
        if (symName.length !== wanted.length) continue;
        let matched = true;
        for (let k = 0; k < wanted.length; k++) {
          if (symName[k] !== wanted[k]) {
            matched = false;
            break;
          }
        }
        if (!matched) continue;
        if (stSize === 0n || stSize > BigInt(MOST)) return null;

        let sec = sections[stShndx];
        if (!(stValue >= sec.addr && stValue < sec.addr + sec.size)) {
          sec = sections.find((s) => stValue >= s.addr && stValue < s.addr + s.size);
        }
        if (!sec) return null;
        const from = sec.offset + (stValue - sec.addr);
        if (from + stSize > total) return null;
        return bytes.subarray(Number(from), Number(from + stSize));
      }
    }
  }

  if (!sawSymtab) throw wrong('it has none');
  return null;
}

/** The function's bytes, by the symbol table of the PE64 or ELF64 bytes; null when it has no such name. */
export function codeOf(exe, name) {
  const wrong = (what) => new Error(`this isn't a program with a symbol table: ${what}`);
  const view = new DataView(exe.buffer, exe.byteOffset, exe.byteLength);
  if (exe.length >= 4 && exe[0] === 0x7f && exe[1] === 0x45 && exe[2] === 0x4c && exe[3] === 0x46) {
    return codeOfElf64(exe, name, view, wrong);
  }
  const u16 = (at) => view.getUint16(at, true);
  const u32 = (at) => view.getUint32(at, true);
  if (exe.length < 0x40 || u16(0) !== 0x5a4d) throw wrong('no MZ at its start');
  const pe = u32(0x3c);
  if (pe + 24 > exe.length || u32(pe) !== 0x4550) throw wrong('no PE header');
  if (u16(pe + 4) !== 0x8664) throw wrong('not x86-64');
  const count = u16(pe + 6);
  const symbols = u32(pe + 12);
  const many = u32(pe + 16);
  if (!symbols || !many) throw wrong('it has none');
  const texts = symbols + many * 18;
  const sections = [];
  for (let i = 0; i < count; i++) {
    const at = pe + 24 + u16(pe + 20) + i * 40;
    sections.push({ size: u32(at + 8), va: u32(at + 12), rawSize: u32(at + 16), raw: u32(at + 20) });
  }

  const wanted = Buffer.from(name, 'latin1');
  const isWanted = (at) => {
    if (u32(at) !== 0) {
      if (wanted.length > 8) return false;
      for (let k = 0; k < 8; k++) if (exe[at + k] !== (wanted[k] ?? 0)) return false;
      return true;
    }
    const text = texts + u32(at + 4);
    if (text + wanted.length >= exe.length || exe[text + wanted.length] !== 0) return false;
    for (let k = 0; k < wanted.length; k++) if (exe[text + k] !== wanted[k]) return false;
    return true;
  };
  const places = [];
  let start = 0;
  for (let i = 0; i < many; i++) {
    const at = symbols + i * 18;
    const section = view.getInt16(at + 12, true);
    const storage = exe[at + 16];
    if (section >= 1 && section <= sections.length && (storage === 2 || storage === 3)) {
      const place = sections[section - 1].va + u32(at + 8);
      places.push(place);
      if (!start && isWanted(at)) start = place;
    }
    i += exe[at + 17];
  }
  if (!start) return null;
  const home = sections.find((s) => start >= s.va && start < s.va + s.size);
  if (!home) return null;
  let end = home.va + home.size;
  for (const place of places) if (place > start && place < end) end = place;
  if (end - start > MOST) return null;
  const from = home.raw + (start - home.va);
  return exe.subarray(from, from + (end - start));
}

const isPadding = (one) => (one.opcode === 0x0f ? one.opcode2 === 0x1f : one.opcode === 0xcc || (one.opcode === 0x90 && !one.rep && !one.rexB));

/** 64 hex digits, or null where an instruction can't be read. */
export function fingerprint(code) {
  const size = code.length;
  const bytes = new Uint8Array(size + 32);
  bytes.set(code);
  const kept = Uint8Array.from(code);
  let end = 0;
  for (let at = 0; at < size; ) {
    const one = disasm(bytes, at);
    if (one.flags & F.ERROR || !one.len || at + one.len > size) return null;
    const next = at + one.len;
    const immediate = (one.flags & F.IMM8 ? 1 : 0) + (one.flags & F.IMM16 ? 2 : 0) + (one.flags & F.IMM32 ? 4 : 0) + (one.flags & F.IMM64 ? 8 : 0);
    if (one.flags & F.RELATIVE && (next + one.imm < 0 || next + one.imm >= size)) kept.fill(0, next - immediate, next);
    if (one.flags & F.MODRM && one.flags & F.DISP32 && one.mod === 0 && one.rm === 5) kept.fill(0, next - immediate - 4, next - immediate);
    at = next;
    if (!isPadding(one)) end = at;
  }
  return end ? createHash('sha256').update(kept.subarray(0, end)).digest('hex') : null;
}

function main(args) {
  if (args.length !== 2) {
    console.error('node tools/fingerprint.mjs <OpenShores.exe> <function>');
    return 2;
  }
  const code = codeOf(readFileSync(args[0]), args[1]);
  if (!code) {
    console.error(`${args[0]} has no function ${args[1]}`);
    return 1;
  }
  const print = fingerprint(code);
  if (!print) {
    console.error(`the code of ${args[1]} can't be read, so it can't have a mixin`);
    return 1;
  }
  console.log(print);
  return 0;
}
if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) process.exitCode = main(process.argv.slice(2));
