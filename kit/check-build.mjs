// SPDX-License-Identifier: MIT
// What a built mod may reach. Preview's file: nothing but the module osm, with all the exports that Preview calls. The game's: for a
// mod without mixins, only the C library and kernel32 of Windows, and the exports of the API.
// node kit/check-build.mjs <folder of the built mod> <the exports for Preview, with commas>
import { execFileSync } from 'node:child_process';
import { readFileSync, statSync } from 'node:fs';
import { join } from 'node:path';

const [folder, wanted] = process.argv.slice(2);
const mod = JSON.parse(readFileSync(join(folder, 'mod.json'), 'utf8'));
const wrong = [];
const kb = (file) => `${(statSync(join(folder, file)).size / 1024).toFixed(1)} KB`;
const said = [];

if (mod.native) {
  const dump = execFileSync('objdump', ['-p', join(folder, mod.native)], { encoding: 'utf8', maxBuffer: 1 << 26 });
  const dlls = [...dump.matchAll(/DLL Name: (\S+)/g)].map((m) => m[1].toLowerCase());
  const mixes = mod.uses.includes('mixins');
  if (!mixes) for (const d of dlls) if (d !== 'kernel32.dll' && d !== 'msvcrt.dll') wrong.push(`${mod.native} needs ${d}`);
  const names = dump.slice(dump.indexOf('[Ordinal/Name Pointer] Table')).split('\n').slice(1).map((l) => /^\s*\[\s*\d+\](?:\s+\+base\[\s*\d+\])?(?:\s+[0-9a-f]{4})?\s+(\S+)/.exec(l)?.[1]).filter(Boolean);
  const own = ['osm_mod_entry', ...(mixes ? ['osm_mod_native'] : [])];
  if (names.length !== own.length || !own.every((n) => names.includes(n))) wrong.push(`${mod.native} exports ${names.join(', ') || 'nothing'}, not ${own.join(', ')}`);
  said.push(`${mod.native} ${kb(mod.native)}`);
}

for (const wasmFile of new Set([mod.wasm, mod.preview].filter(Boolean))) {
  const m = new WebAssembly.Module(readFileSync(join(folder, wasmFile)));
  for (const i of WebAssembly.Module.imports(m)) if (i.module !== 'osm' || i.kind !== 'function') wrong.push(`${wasmFile} imports ${i.module}.${i.name}`);
  const has = WebAssembly.Module.exports(m);
  const wantedExports = (wanted || '').split(',').map((s) => s.trim()).filter(Boolean);
  for (const n of wantedExports) if (!has.some((e) => e.name === n && e.kind === 'function')) wrong.push(`${wasmFile} doesn't export ${n}`);
  if (!has.some((e) => e.name === 'memory' && e.kind === 'memory')) wrong.push(`${wasmFile} doesn't export its memory`);
  said.push(`${wasmFile} ${kb(wasmFile)}, imports ${WebAssembly.Module.imports(m).map((i) => i.name).join(' ') || 'nothing'}`);
}

if (wrong.length) {
  for (const w of wrong) console.error(`${mod.id}: ${w}`);
  process.exit(1);
}
console.log(`${mod.id}: ${said.join('; ')}`);
