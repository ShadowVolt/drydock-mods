// SPDX-License-Identifier: MIT
// Runs a mod's WebAssembly over cases/ships.json and prints the text that run.sh describes.
//
//   node tests/same-draws/preview.mjs <built mod folder> [ships json]
import { createHash } from 'node:crypto';
import { readFileSync } from 'node:fs';
import { join } from 'node:path';

import { load } from './pack.mjs';

const [folder, shipsPath] = process.argv.slice(2);
const mod = JSON.parse(readFileSync(join(folder, 'mod.json'), 'utf8'));
const cases = load(join(folder, 'mod.json'), shipsPath);

let ship, display, memory, wasm;
const lines = [];
const bytes = () => new Uint8Array(memory.buffer);
const floats = (at, count) => Array.from(new Float32Array(memory.buffer, at, count));
const textAt = (at) => {
  const all = bytes();
  let end = at;
  while (all[end]) end++;
  return Buffer.from(all.subarray(at, end)).toString('utf8');
};

// Three decimals, half away from zero, the same arithmetic as native.cpp; never -0.000.
function number(v) {
  if (Number.isNaN(v)) return 'nan';
  if (!Number.isFinite(v)) return v > 0 ? 'inf' : '-inf';
  const r = Math.floor(Math.abs(v) * 1000 + 0.5);
  return `${v < 0 && r !== 0 ? '-' : ''}${Math.floor(r / 1000)}.${String(r % 1000).padStart(3, '0')}`;
}
const numbers = (...v) => v.map(number).join(' ');
const list = (at, count) => `[${floats(at, count).map(number).join(' ')}]`;
const color = (v) => (v >>> 0).toString(16).padStart(8, '0');
const quoted = (s) => `"${s.replace(/\\/g, '\\\\').replace(/"/g, '\\"')}"`;
const say = (...parts) => lines.push(parts.join(' '));

const give = (from, out, stride, most) => {
  for (let i = 0; i < Math.min(from.length, most >>> 0); i++) bytes().set(from[i].subarray(0, Math.min(stride, from[i].length)), out + i * stride);
  return from.length;
};

const osm = {
  osm_log: (s) => say('log', quoted(textAt(s))),
  osm_aboard: () => ship.aboard,
  osm_viewer: (d, out) => {
    new Float32Array(memory.buffer, out, 3).set(display.eye);
    return 1;
  },
  osm_ship_state: (s, out) => {
    bytes().set(ship.state, out);
    return 1;
  },
  osm_systems: (s, out, stride, most) => give(ship.systems, out, stride, most),
  osm_stations: (s, out, stride, most) => give(ship.stations, out, stride, most),
  osm_contacts: (s, out, stride, most) => give(ship.contacts, out, stride, most),
  osm_contacts_source: () => ship.source,
  osm_ship_triangles: (s, first, out, most) => {
    const all = cases.hull.length / 9;
    const n = Math.max(0, Math.min(most >>> 0, all - (first >>> 0)));
    new Float32Array(memory.buffer, out, n * 9).set(cases.hull.slice((first >>> 0) * 9, ((first >>> 0) + n) * 9));
    return all;
  },
  osm_option: (id, out, most) => {
    const option = cases.options.find((o) => o.id === textAt(id));
    const value = Buffer.from(option ? option.value : '', 'utf8').subarray(0, Math.max(0, (most >>> 0) - 1));
    if (most >>> 0) bytes().set([...value, 0], out);
    return option ? 1 : 0;
  },
  osm_pace: (d, times) => say('pace', d >>> 0, times >>> 0),
  osm_panel_begin: (d, c) => say('panel_begin', d >>> 0, color(c)),
  osm_panel_rect: (x, y, w, h, r, c) => say('panel_rect', numbers(x, y, w, h, r), color(c)),
  osm_panel_line: (x1, y1, x2, y2, w, c) => say('panel_line', numbers(x1, y1, x2, y2, w), color(c)),
  osm_panel_shape: (xy, points, c) => say('panel_shape', list(xy, 2 * points), color(c)),
  osm_panel_text: (x, y, size, align, c, s) => say('panel_text', numbers(x, y, size), align >>> 0, color(c), quoted(textAt(s))),
  osm_panel_pixels: (w, h, at) => say('panel_pixels', w >>> 0, h >>> 0, createHash('sha256').update(bytes().subarray(at, at + 4 * w * h)).digest('hex')),
  osm_panel_end: () => say('panel_end'),
  osm_scene_begin: (d) => say('scene_begin', d >>> 0),
  osm_scene_lines: (xyz, points, w, c) => say('scene_lines', list(xyz, 3 * points), number(w), color(c)),
  osm_scene_points: (xyz, points, s, c) => say('scene_points', list(xyz, 3 * points), number(s), color(c)),
  osm_scene_mesh: (xyz, points, t, count, c) => say('scene_mesh', list(xyz, 3 * points), `[${Array.from(new Uint32Array(memory.buffer, t, count)).join(' ')}]`, color(c)),
  osm_scene_text: (x, y, z, size, align, c, s) => say('scene_text', numbers(x, y, z, size), align >>> 0, color(c), quoted(textAt(s))),
  osm_scene_panel: (corner, right, up) => say('scene_panel', list(corner, 3), list(right, 3), list(up, 3)),
  osm_scene_end: () => say('scene_end'),
};

wasm = new WebAssembly.Instance(new WebAssembly.Module(readFileSync(join(folder, mod.preview))), { osm }).exports;
memory = wasm.memory;
wasm._initialize();

ship = cases.ships[0];
if (!wasm.osm_mod_start()) throw new Error(`${mod.id} didn't start`);
let handle = 0;
cases.ships.forEach((s, i) => {
  ship = s;
  say('ship', s.name);
  for (display of cases.displays) {
    const d = ++handle;
    say('open', d, display.kind);
    const at = wasm.osm_mod_scratch(display.info.length);
    const info = Buffer.from(display.info);
    info.writeUInt32LE(i + 1, 4); // its ship
    bytes().set(info, at);
    wasm.osm_display_open(d, at);
    for (const seconds of cases.seconds) {
      say('draw', d, number(Math.fround(seconds)));
      wasm.osm_display_draw(d, Math.fround(seconds));
    }
    say('close', d);
    wasm.osm_display_close(d);
  }
});
wasm.osm_mod_stop();
process.stdout.write(lines.join('\n') + '\n');
