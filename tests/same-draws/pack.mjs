// SPDX-License-Identifier: MIT
// cases/ships.json (or tests/same-draws/ships_v11.json for API 1.1 displays) and cases/hull.json as the bytes of the API's
// structs, by cases/layout.json, so that native.cpp reads no JSON.
//
//   node tests/same-draws/pack.mjs <mod.json> <out file> [ships json]
//
// The file, 4-byte numbers with the lowest byte first: how many seconds, displays, options and ships; the seconds as f32; each display as OsmDisplayInfo and
// its `eye` as three f32; each option as id[64] and value[64]; each ship as name[64], aboard, source, how many systems, stations and contacts, OsmShipState, the
// systems, the stations, the contacts. At the end how many triangles the hull has, and their f32.
import { readFileSync, writeFileSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const here = dirname(fileURLToPath(import.meta.url));
const cases = join(here, '..', '..', 'cases');
const read = (name) => JSON.parse(readFileSync(join(cases, name), 'utf8'));

// `text` cut between two letters where it is too long, with its 0.
export function text(value, room) {
  const out = Buffer.alloc(room);
  let bytes = Buffer.from(value, 'utf8');
  if (bytes.length > room - 1) {
    let end = room - 1;
    while ((bytes[end] & 0xc0) === 0x80) end--;
    bytes = bytes.subarray(0, end);
  }
  bytes.copy(out);
  return out;
}

export function load(modJson, shipsPath) {
  const mod = JSON.parse(readFileSync(modJson, 'utf8'));
  const layout = read('layout.json');
  const kinds = new Set(mod.displays.map((d) => d.kind));
  let ships = shipsPath ? JSON.parse(readFileSync(shipsPath, 'utf8')) : read('ships.json');
  if (!shipsPath && !ships.displays.some((d) => kinds.has(d.kind))) {
    ships = JSON.parse(readFileSync(join(here, 'ships_v11.json'), 'utf8'));
  }

  const struct = (name, from) => {
    const { bytes, ...fields } = layout[name];
    const out = Buffer.alloc(bytes);
    for (const [field, [at, type, count]] of Object.entries(fields)) {
      const value = field === 'size' && from.size === undefined ? bytes : from[field];
      if (value === undefined) continue;
      if (type === 'text') text(value, count).copy(out, at);
      else
        for (let i = 0; i < count; i++) {
          const n = count > 1 ? value[i] : value;
          if (type === 'u32') out.writeUInt32LE(n >>> 0, at + 4 * i);
          else out.writeFloatLE(n, at + 4 * i);
        }
    }
    return out;
  };

  return {
    seconds: ships.seconds,
    displays: ships.displays.filter((d) => kinds.has(d.kind)).map((d) => ({ kind: d.kind, info: struct('OsmDisplayInfo', d), eye: d.eye })),
    options: (mod.options || []).map((o) => ({ id: o.id, value: o.default })),
    ships: ships.ships.map((s) => ({
      name: s.name,
      aboard: s.aboard ? 1 : 0,
      source: s.source,
      state: struct('OsmShipState', s.state),
      systems: s.systems.map((x) => struct('OsmSystem', x)),
      stations: s.stations.map((x) => struct('OsmStation', x)),
      contacts: s.contacts.map((x) => struct('OsmContact', x)),
    })),
    hull: read('hull.json').xyz,
  };
}

const words = (...n) => {
  const out = Buffer.alloc(4 * n.length);
  n.forEach((v, i) => out.writeUInt32LE(v >>> 0, 4 * i));
  return out;
};
const floats = (values) => {
  const out = Buffer.alloc(4 * values.length);
  values.forEach((v, i) => out.writeFloatLE(v, 4 * i));
  return out;
};

if (process.argv[1] && resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  const [modJson, to, shipsPath] = process.argv.slice(2);
  const all = load(modJson, shipsPath);
  const parts = [words(all.seconds.length, all.displays.length, all.options.length, all.ships.length), floats(all.seconds)];
  for (const d of all.displays) parts.push(d.info, floats(d.eye));
  for (const o of all.options) parts.push(text(o.id, 64), text(o.value, 64));
  for (const s of all.ships)
    parts.push(text(s.name, 64), words(s.aboard, s.source, s.systems.length, s.stations.length, s.contacts.length), s.state, ...s.systems, ...s.stations, ...s.contacts);
  parts.push(words(all.hull.length / 9), floats(all.hull));
  writeFileSync(to, Buffer.concat(parts));
}
