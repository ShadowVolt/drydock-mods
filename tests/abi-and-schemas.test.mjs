// SPDX-License-Identifier: MIT
// ABI layout and JSON Schema checks for API 1.1 (OsmTaggedPart.group[128], osm_image_decode,
// manifest.schema.json objects/behaviors, models.schema.json rig IDs, displays.schema.json).
import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import test from 'node:test';
import { fileURLToPath } from 'node:url';
import { wrongIn } from '../tools/manifest.mjs';
import { buildMod, validateSchema } from '../tools/osm-sdk.mjs';
import { checkMod, makeKey, signMod } from '../tools/sign.mjs';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const readText = (rel) => fs.readFileSync(path.join(root, rel), 'utf8');
const readJson = (rel) => JSON.parse(readText(rel));

// Minimal JSON Schema Draft 2020-12 validator covering all keywords used in api/*.schema.json.
function resolveRef(rootSchema, ref) {
  assert.ok(ref.startsWith('#/'), `Unsupported $ref: ${ref}`);
  let cur = rootSchema;
  for (const part of ref.slice(2).split('/')) {
    const key = part.replace(/~1/g, '/').replace(/~0/g, '~');
    assert.ok(cur && Object.prototype.hasOwnProperty.call(cur, key), `Missing $ref target: ${ref}`);
    cur = cur[key];
  }
  return cur;
}

function deepEqual(a, b) {
  if (Object.is(a, b)) return true;
  if (typeof a !== typeof b || a === null || b === null) return false;
  if (Array.isArray(a) !== Array.isArray(b)) return false;
  if (Array.isArray(a)) {
    return a.length === b.length && a.every((v, i) => deepEqual(v, b[i]));
  }
  if (typeof a === 'object') {
    const ka = Object.keys(a);
    const kb = Object.keys(b);
    return ka.length === kb.length && ka.every((k) => Object.prototype.hasOwnProperty.call(b, k) && deepEqual(a[k], b[k]));
  }
  return false;
}

function jsonTypeMatches(value, type) {
  if (type === 'null') return value === null;
  if (type === 'boolean') return typeof value === 'boolean';
  if (type === 'string') return typeof value === 'string';
  if (type === 'number') return typeof value === 'number' && Number.isFinite(value);
  if (type === 'integer') return typeof value === 'number' && Number.isInteger(value);
  if (type === 'array') return Array.isArray(value);
  if (type === 'object') return typeof value === 'object' && value !== null && !Array.isArray(value);
  return false;
}

function validate(schema, value, rootSchema = schema, loc = '$') {
  const errors = [];
  if (schema.$ref) {
    errors.push(...validate(resolveRef(rootSchema, schema.$ref), value, rootSchema, loc));
  }
  if (schema.type !== undefined) {
    const types = Array.isArray(schema.type) ? schema.type : [schema.type];
    if (!types.some((t) => jsonTypeMatches(value, t))) {
      errors.push(`${loc}: expected type ${types.join('|')}, got ${Array.isArray(value) ? 'array' : value === null ? 'null' : typeof value}`);
      return errors;
    }
  }
  if (schema.const !== undefined && !deepEqual(value, schema.const)) {
    errors.push(`${loc}: expected const ${JSON.stringify(schema.const)}, got ${JSON.stringify(value)}`);
  }
  if (schema.enum !== undefined && !schema.enum.some((e) => deepEqual(value, e))) {
    errors.push(`${loc}: value ${JSON.stringify(value)} not in enum ${JSON.stringify(schema.enum)}`);
  }
  if (typeof value === 'string') {
    if (schema.minLength !== undefined && value.length < schema.minLength) {
      errors.push(`${loc}: string length ${value.length} < minLength ${schema.minLength}`);
    }
    if (schema.maxLength !== undefined && value.length > schema.maxLength) {
      errors.push(`${loc}: string length ${value.length} > maxLength ${schema.maxLength}`);
    }
    if (schema.pattern !== undefined && !new RegExp(schema.pattern).test(value)) {
      errors.push(`${loc}: string ${JSON.stringify(value)} does not match /${schema.pattern}/`);
    }
  }
  if (typeof value === 'number') {
    if (schema.minimum !== undefined && value < schema.minimum) {
      errors.push(`${loc}: ${value} < minimum ${schema.minimum}`);
    }
    if (schema.maximum !== undefined && value > schema.maximum) {
      errors.push(`${loc}: ${value} > maximum ${schema.maximum}`);
    }
    if (schema.exclusiveMinimum !== undefined && value <= schema.exclusiveMinimum) {
      errors.push(`${loc}: ${value} <= exclusiveMinimum ${schema.exclusiveMinimum}`);
    }
  }
  if (Array.isArray(value)) {
    if (schema.minItems !== undefined && value.length < schema.minItems) {
      errors.push(`${loc}: array length ${value.length} < minItems ${schema.minItems}`);
    }
    if (schema.maxItems !== undefined && value.length > schema.maxItems) {
      errors.push(`${loc}: array length ${value.length} > maxItems ${schema.maxItems}`);
    }
    if (schema.uniqueItems) {
      for (let i = 0; i < value.length; i++) {
        for (let j = i + 1; j < value.length; j++) {
          if (deepEqual(value[i], value[j])) {
            errors.push(`${loc}: duplicate items at ${i} and ${j}`);
          }
        }
      }
    }
    if (schema.contains && !value.some((v) => validate(schema.contains, v, rootSchema, loc).length === 0)) {
      errors.push(`${loc}: array did not contain matching item`);
    }
    let prefixLen = 0;
    if (Array.isArray(schema.prefixItems)) {
      prefixLen = schema.prefixItems.length;
      for (let i = 0; i < Math.min(prefixLen, value.length); i++) {
        errors.push(...validate(schema.prefixItems[i], value[i], rootSchema, `${loc}[${i}]`));
      }
    }
    if (schema.items === false && value.length > prefixLen) {
      errors.push(`${loc}: unexpected extra array items beyond ${prefixLen}`);
    } else if (schema.items && typeof schema.items === 'object') {
      for (let i = prefixLen; i < value.length; i++) {
        errors.push(...validate(schema.items, value[i], rootSchema, `${loc}[${i}]`));
      }
    }
  }
  if (typeof value === 'object' && value !== null && !Array.isArray(value)) {
    const keys = Object.keys(value);
    if (schema.maxProperties !== undefined && keys.length > schema.maxProperties) {
      errors.push(`${loc}: property count ${keys.length} > maxProperties ${schema.maxProperties}`);
    }
    if (Array.isArray(schema.required)) {
      for (const req of schema.required) {
        if (!Object.prototype.hasOwnProperty.call(value, req)) {
          errors.push(`${loc}: missing required property '${req}'`);
        }
      }
    }
    if (schema.propertyNames) {
      for (const k of keys) {
        errors.push(...validate(schema.propertyNames, k, rootSchema, `${loc}.<key:${k}>`));
      }
    }
    if (schema.properties) {
      for (const [k, propSchema] of Object.entries(schema.properties)) {
        if (Object.prototype.hasOwnProperty.call(value, k)) {
          errors.push(...validate(propSchema, value[k], rootSchema, `${loc}.${k}`));
        }
      }
    }
    if (schema.additionalProperties === false && schema.properties) {
      for (const k of keys) {
        if (!Object.prototype.hasOwnProperty.call(schema.properties, k)) {
          errors.push(`${loc}: unexpected property '${k}'`);
        }
      }
    } else if (schema.additionalProperties && typeof schema.additionalProperties === 'object') {
      for (const k of keys) {
        if (!schema.properties || !Object.prototype.hasOwnProperty.call(schema.properties, k)) {
          errors.push(...validate(schema.additionalProperties, value[k], rootSchema, `${loc}.${k}`));
        }
      }
    }
  }
  if (schema.not) {
    if (validate(schema.not, value, rootSchema, loc).length === 0) {
      errors.push(`${loc}: matched disallowed 'not' schema`);
    }
  }
  if (Array.isArray(schema.anyOf)) {
    if (!schema.anyOf.some((sub) => validate(sub, value, rootSchema, loc).length === 0)) {
      errors.push(`${loc}: matched none of anyOf branches`);
    }
  }
  if (Array.isArray(schema.oneOf)) {
    const matches = schema.oneOf.filter((sub) => validate(sub, value, rootSchema, loc).length === 0).length;
    if (matches !== 1) {
      errors.push(`${loc}: expected exactly 1 oneOf match, got ${matches}`);
    }
  }
  if (schema.if) {
    const condOk = validate(schema.if, value, rootSchema, loc).length === 0;
    if (condOk && schema.then) {
      errors.push(...validate(schema.then, value, rootSchema, loc));
    } else if (!condOk && schema.else) {
      errors.push(...validate(schema.else, value, rootSchema, loc));
    }
  }
  if (Array.isArray(schema.allOf)) {
    for (const sub of schema.allOf) errors.push(...validate(sub, value, rootSchema, loc));
  }
  return errors;
}

const manifestSchema = readJson('api/manifest.schema.json');
const modelsSchema = readJson('api/models.schema.json');
const displaysSchema = readJson('api/displays.schema.json');
const layoutJson = readJson('cases/layout.json');
const osmH = readText('api/osm.h');
const osmPreviewC = readText('api/osm_preview.c');

function baseManifest(overrides = {}) {
  return {
    id: 'myfx',
    name: 'My Effects',
    description: 'Custom ship effects.',
    version: '1.0.0',
    api: [1, 1],
    kind: 'mod',
    displays: [],
    uses: ['effects', 'parts'],
    native: 'myfx.dll',
    preview: 'myfx.wasm',
    options: [],
    mixins: [],
    files: {},
    ...overrides,
  };
}

test('OsmTaggedPart.group is 128 bytes and matches cases/layout.json', () => {
  assert.match(osmH, /typedef struct OsmTaggedPart \{[\s\S]*?char group\[128\];[\s\S]*?\} OsmTaggedPart;/);
  const tp = layoutJson.OsmTaggedPart;
  assert.equal(tp.bytes, 164);
  assert.deepEqual(tp.part, [0, 'u32', 1]);
  assert.deepEqual(tp.part_type, [4, 'u32', 1]);
  assert.deepEqual(tp.is_room, [8, 'u32', 1]);
  assert.deepEqual(tp.min, [12, 'f32', 3]);
  assert.deepEqual(tp.max, [24, 'f32', 3]);
  assert.deepEqual(tp.group, [36, 'text', 128]);
  assert.equal(tp.group[0] + tp.group[2], tp.bytes);
});

test('osm_image_decode is declared in api/osm.h (WASM import, OsmHost, wrapper) and api/osm_preview.c', () => {
  assert.match(
    osmH,
    /OSM_CALL\(osm_image_decode\)\s+uint32_t osm_image_decode\(const uint8_t\* data,\s*uint32_t len,\s*uint32_t\* out_w,\s*uint32_t\* out_h,\s*uint8_t\* out_rgba,\s*uint32_t max_bytes\);/,
  );
  assert.match(
    osmH,
    /uint32_t \(\*image_decode\)\(void\* self,\s*const uint8_t\* data,\s*uint32_t len,\s*uint32_t\* out_w,\s*uint32_t\* out_h,\s*uint8_t\* out_rgba,\s*uint32_t max_bytes\);/,
  );
  assert.match(osmH, /static inline uint32_t osm_image_decode\(/);
  // Count fields in OsmHost struct (size, version, self + 51 host function pointers = 54 fields; sizeof = 8 + 52 * sizeof(void*)).
  const hostBody = osmH.match(/typedef struct OsmHost \{([\s\S]*?)\} OsmHost;/);
  assert.ok(hostBody, 'OsmHost struct found');
  const fields = hostBody[1]
    .replace(/\/\*[\s\S]*?\*\//g, '')
    .split('\n')
    .map((l) => l.trim())
    .filter((l) => l.endsWith(';'));
  assert.equal(fields.length, 106);
  assert.ok(fields[28].includes('(*ship_pace)'));
  assert.ok(fields[53].includes('(*image_decode)'));
  assert.ok(fields[72].includes('(*archetype_from_species)'));
  assert.ok(fields[104].includes('(*sound_play_in)'));
  assert.ok(fields[105].includes('(*empire_person_name)'));

  assert.match(
    osmPreviewC,
    /import_module\("osm"\),\s*import_name\("osm_image_decode"\)[\s\S]*?uint32_t osm_image_decode\(const uint8_t\* data,\s*uint32_t len,\s*uint32_t\* out_w,\s*uint32_t\* out_h,\s*uint8_t\* out_rgba,\s*uint32_t max_bytes\);/,
  );
});

test('manifest.schema.json reserves x in reservedDisplayPackIds and displayPackId', () => {
  assert.deepEqual(manifestSchema.$defs.reservedDisplayPackIds.enum, ['anim', 'light', 'model', 'x', 'sys']);
  const idSchema = { $ref: '#/$defs/displayPackId' };
  for (const reserved of ['anim', 'light', 'model', 'x']) {
    assert.ok(validate(idSchema, reserved, manifestSchema).length > 0, `expected '${reserved}' rejected`);
  }
  // Single-letter 'x' is rejected by both pattern and `not`, valid pack IDs pass.
  assert.deepEqual(validate(idSchema, 'scifi', manifestSchema), []);
  assert.ok(validate(idSchema, 'sci-fi', manifestSchema).length > 0);
});

test('manifest.schema.json accepts Steam Vent object with flame, cone, range, trigger, text, pack-ref, and box gizmo', () => {
  const manifest = baseManifest({
    objects: [
      {
        id: 'steam-vent',
        name: 'Steam Vent',
        description: 'Emits periodic steam jets in engineering rooms.',
        category: 'effects',
        icon: 'flame',
        placement: 'surface',
        default_size_ft: [1.0, 1.0, 0.25],
        fallback: 'box',
        gizmo: { kind: 'cone', color: 'aaccee', range_param: 'reach', angle_deg: 25 },
        tag: {
          family: 'custom',
          prefix: '#osm1-x-myfx-steam',
          format: '#osm1-x-myfx-steam-r{reach}-t{trigger}',
        },
        params: [
          { id: 'reach', name: 'Jet Reach', type: 'range', min: 1, max: 30, step: 1, default: 8, unit: 'ft', scale: 1 },
          { id: 'trigger', name: 'Trigger', type: 'trigger', default: 'pwr' },
          { id: 'label', name: 'Tag Code', type: 'text', default: 'main_1' },
          { id: 'rig', name: 'Model Pack', type: 'pack-ref', pack_type: 'models', default: 'scifi' },
        ],
      },
      {
        id: 'aura-zone',
        name: 'Aura Zone',
        description: 'Volume trigger zone.',
        category: 'utility',
        icon: 'zone',
        placement: 'point',
        gizmo: { kind: 'box', color: '33ccff', size_param: 'extent' },
        tag: {
          family: 'custom',
          prefix: '#osm1-x-myfx-zone',
          format: '#osm1-x-myfx-zone[-s{extent}]',
        },
        params: [
          { id: 'extent', name: 'Extent', type: 'number', min: 1, max: 100, step: 1, default: 10, unit: 'ft' },
          { id: 'axis', name: 'Axis', type: 'axis', default: 'z' },
          { id: 'tint', name: 'Tint', type: 'color', default: 'ff8800' },
          { id: 'active', name: 'Active', type: 'toggle', default: true, on_token: '-on' },
          {
            id: 'mode',
            name: 'Mode',
            type: 'choice',
            default: 'calm',
            choices: [
              { value: 'calm', name: 'Calm' },
              { value: 'warn', name: 'Warn' },
            ],
          },
        ],
      },
    ],
    behaviors: [
      {
        id: 'anim-motion',
        name: 'Animated Motion',
        description: 'Moves a mesh part.',
        category: 'motion',
        icon: 'motion',
        attach_filter: 'any',
        gizmo: { kind: 'motion' },
        tag: {
          family: 'anim',
          prefix: '#osm1-anim-',
          format: '#osm1-anim-{motion}[-{axis}]',
        },
        params: [{ id: 'axis', name: 'Axis', type: 'axis', default: 'z' }],
      },
    ],
  });
  assert.deepEqual(validate(manifestSchema, manifest), []);
});

test('manifest.schema.json rejects custom prefix missing -x-, text with whitespace, >64 objects, >16 params, and assets with objects', () => {
  const badPrefix = baseManifest({
    objects: [
      {
        id: 'bad',
        name: 'Bad',
        description: 'Missing -x- namespace.',
        category: 'effects',
        icon: 'flame',
        placement: 'surface',
        gizmo: { kind: 'pin' },
        tag: { family: 'custom', prefix: '#osm1-myfx-steam', format: '#osm1-myfx-steam' },
      },
    ],
  });
  assert.ok(validate(manifestSchema, badPrefix).length > 0);

  const badText = baseManifest({
    objects: [
      {
        id: 'bad-text',
        name: 'Bad Text',
        description: 'Whitespace in text default.',
        category: 'utility',
        icon: 'wrench',
        placement: 'point',
        gizmo: { kind: 'pin' },
        tag: { family: 'custom', prefix: '#osm1-x-myfx-t', format: '#osm1-x-myfx-t-{code}' },
        params: [{ id: 'code', name: 'Code', type: 'text', default: 'has space' }],
      },
    ],
  });
  assert.ok(validate(manifestSchema, badText).length > 0);

  const obj = {
    id: 'o',
    name: 'O',
    description: 'D',
    category: 'utility',
    icon: 'wrench',
    placement: 'point',
    gizmo: { kind: 'pin' },
    tag: { family: 'custom', prefix: '#osm1-x-myfx-o', format: '#osm1-x-myfx-o' },
  };
  assert.ok(validate(manifestSchema, baseManifest({ objects: Array(65).fill(obj) })).length > 0);
  assert.ok(
    validate(
      manifestSchema,
      baseManifest({
        objects: [
          {
            ...obj,
            params: Array.from({ length: 17 }, (_, i) => ({
              id: `p${i}`,
              name: `P${i}`,
              type: 'toggle',
              default: false,
            })),
          },
        ],
      }),
    ).length > 0,
  );
  assert.ok(
    validate(
      manifestSchema,
      baseManifest({ kind: 'assets', pack_type: 'displays', native: null, preview: null, uses: [], objects: [obj] }),
    ).length > 0,
  );
});

test('models.schema.json rejects hyphenated rig IDs and accepts underscore IDs', () => {
  const mk = (id) => ({ rigs: [{ id, nodes: [{ name: 'root' }] }] });
  assert.deepEqual(validate(modelsSchema, mk('warp_core')), []);
  assert.ok(validate(modelsSchema, mk('warp-core')).length > 0);
});

test('API 1.2 ABI, OsmHost table, reserved sys, tag_id, and folder/pack-ref options', () => {
  const osmH = readText('api/osm.h');
  assert.match(osmH, /#define\s+OSM_API_MAJOR\s+1/);
  assert.match(osmH, /#define\s+OSM_API_MINOR\s+3/);
  for (const sym of [
    'osm_rooms', 'osm_repair_needs', 'osm_shots', 'osm_weapons', 'osm_where',
    'osm_map_version', 'osm_map_stars', 'osm_map_lanes', 'osm_map_route', 'osm_map_here', 'osm_map_galaxy',
    'osm_files', 'osm_file_read', 'osm_music_play', 'osm_music_stop',
    'osm_panel_view', 'osm_ship_aboard', 'osm_sound_playing',
  ]) {
    assert.match(osmH, new RegExp(`OSM_CALL\\(${sym}\\)`), `Missing OSM_CALL(${sym})`);
  }

  const layout = readJson('cases/layout.json');
  assert.equal(layout.OsmDisplayInfo.bytes, 172);
  assert.equal(layout.OsmDisplayInfo.raise_ft[0], 148);
  assert.equal(layout.OsmDisplayInfo.building[0], 152);
  assert.equal(layout.OsmDisplayInfo.place[0], 156);
  assert.equal(layout.OsmDisplayInfo.holo[0], 168);
  assert.equal(layout.OsmShipState.bytes, 600);
  assert.equal(layout.OsmContact.bytes, 172);
  assert.equal(layout.OsmSystem.bytes, 96);
  assert.equal(layout.OsmRoom.bytes, 68);
  assert.equal(layout.OsmNeed.bytes, 68);
  assert.equal(layout.OsmShot.bytes, 36);
  assert.equal(layout.OsmWeapon.bytes, 28);
  assert.equal(layout.OsmWhere.bytes, 20);
  assert.equal(layout.OsmMapStar.bytes, 84);
  assert.equal(layout.OsmMapLane.bytes, 12);

  assert.deepEqual(validate(manifestSchema, baseManifest({ tag_id: 'dd' })), []);
  assert.deepEqual(validate(manifestSchema, baseManifest({ tag_id: 'a'.repeat(16) })), []);
  assert.deepEqual(wrongIn(baseManifest({ tag_id: 'a'.repeat(16) })), []);
  assert.deepEqual(validateSchema(manifestSchema, baseManifest({ tag_id: 'a'.repeat(16) })), []);
  assert.ok(validate(manifestSchema, baseManifest({ tag_id: 'a'.repeat(17) })).length > 0);
  assert.ok(wrongIn(baseManifest({ tag_id: 'a'.repeat(17) })).length > 0);
  assert.ok(validateSchema(manifestSchema, baseManifest({ tag_id: 'a'.repeat(17) })).length > 0);
  assert.ok(validate(manifestSchema, baseManifest({ id: 'sys' })).length > 0);
  assert.ok(wrongIn(baseManifest({ id: 'sys' })).length > 0);
  assert.ok(validateSchema(manifestSchema, baseManifest({ id: 'sys' })).length > 0);
  assert.ok(validate(manifestSchema, baseManifest({ tag_id: 'my-id' })).length > 0);
  assert.ok(validate(manifestSchema, baseManifest({ tag_id: 'sys' })).length > 0);
  assert.deepEqual(
    validate(manifestSchema, baseManifest({
      objects: [
        {
          id: 'osd2-panel',
          name: 'OSD2 Panel',
          description: 'Panel using #osd2- tag.',
          category: 'displays',
          icon: 'display',
          placement: 'wall',
          gizmo: { kind: 'panel' },
          tag: { family: 'display', prefix: '#osd2-status', format: '#osd2-status[-f{height}][-holo]' },
        },
        {
          id: 'osm1-panel',
          name: 'OSM1 Panel',
          description: 'Panel using #osm1- tag.',
          category: 'displays',
          icon: 'display',
          placement: 'wall',
          gizmo: { kind: 'panel' },
          tag: { family: 'display', prefix: '#osm1-dd-status', format: '#osm1-dd-status[-f{height}][-holo]' },
        },
      ],
      behaviors: [
        {
          id: 'osd2-surface',
          name: 'OSD2 Surface',
          description: 'Surface using #osd2- tag.',
          category: 'displays',
          icon: 'display',
          gizmo: { kind: 'panel' },
          tag: { family: 'display', prefix: '#osd2-status-f45-holo', format: '#osd2-status-f45-holo' },
        },
        {
          id: 'osm1-surface',
          name: 'OSM1 Surface',
          description: 'Surface using #osm1- tag.',
          category: 'displays',
          icon: 'display',
          gizmo: { kind: 'panel' },
          tag: { family: 'display', prefix: '#osm1-dd-status-f120-holo', format: '#osm1-dd-status-f120-holo' },
        },
      ],
    })),
    [],
  );
  assert.deepEqual(
    validate(manifestSchema, baseManifest({
      uses: ['view', 'starmap', 'combat', 'music', 'files'],
      options: [
        { id: 'music-dir', name: 'Music Folder', type: 'folder' },
        { id: 'voice-pack', name: 'Voice Pack', type: 'pack-ref', pack_type: 'voice' },
        { id: 'mode', name: 'Mode', default: 'on', choices: [{ value: 'on', name: 'On' }, { value: 'off', name: 'Off' }] },
      ],
    })),
    [],
  );
});

test('displays.schema.json accepts all 7 widgets, looks with h, hologram projection, and rejects hyphenated kind', () => {
  const palette = {
    bg: '0a1220',
    primary: '44ccff',
    accent: '66ffaa',
    warn: 'ffcc33',
    crit: 'ff4433',
    text: 'eef7ff',
  };
  const valid = {
    displays: [
      {
        kind: 'ops_holo',
        name: 'Ops Hologram',
        hologram: true,
        background: '081018',
        looks: [
          {
            id: 0,
            name: 'Standard',
            ...palette,
            h: { ...palette, bg: '000000', text: 'ffffff' },
          },
        ],
        widgets: [
          { type: 'rect', x: 0, y: 0, w: 1, h: 1, fill: 'bg', border: 'primary', radius: 0.02 },
          { type: 'label', x: 0.05, y: 0.05, w: 0.9, h: 0.1, text: 'HULL {hull_pct}% {alert}', color: 'text', size: 0.05, align: 'center', bold: true },
          { type: 'bar', x: 0.05, y: 0.2, w: 0.4, h: 0.06, metric: 'hull', label: 'HULL', orientation: 'horizontal', color: 'primary' },
          { type: 'alert_banner', x: 0.05, y: 0.3, w: 0.9, h: 0.08, text_green: 'ALL CLEAR', text_yellow: 'CAUTION', text_red: 'RED ALERT' },
          { type: 'system_list', x: 0.05, y: 0.42, w: 0.45, h: 0.5, max_rows: 8, compact: false },
          { type: 'shield_ring', x: 0.55, y: 0.42, w: 0.4, h: 0.4, show_labels: true, color: 'accent' },
          { type: 'image', x: 0.8, y: 0.05, w: 0.15, h: 0.15, file: 'emblem.png', opacity: 0.9, fit: 'contain' },
        ],
        projection: { height_ft: 4.5, spin_dps: 12, opacity: 0.85, tilt_deg: 0 },
      },
    ],
  };
  assert.deepEqual(validate(displaysSchema, valid), []);

  const badKind = structuredClone(valid);
  badKind.displays[0].kind = 'ops-holo';
  assert.ok(validate(displaysSchema, badKind).length > 0);
});

test('wrongIn accepts all 6 kit manifests and signMod/checkMod round-trip displays', () => {
  const kitMods = ['announcer', 'displays', 'drydock-client', 'immersion', 'part-fx', 'voice-default'];
  for (const id of kitMods) {
    const manifest = readJson(`kit/${id}/mod.json`);
    const files = {};
    for (const name of [manifest.native, manifest.native_linux ?? null, manifest.preview]) {
      if (name !== null) files[name] = '0'.repeat(64);
    }
    manifest.files = files;
    assert.deepEqual(wrongIn(manifest), [], `${id}/mod.json failed wrongIn`);
  }

  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'osm-sign-test-'));
  try {
    const folder = path.join(tmp, 'displays');
    fs.mkdirSync(folder);
    const manifest = readJson('kit/displays/mod.json');
    fs.writeFileSync(path.join(folder, 'mod.json'), JSON.stringify(manifest, null, 2));
    for (const name of [manifest.native, manifest.native_linux ?? null, manifest.preview]) {
      if (name !== null) fs.writeFileSync(path.join(folder, name), `stub-${name}`);
    }
    const { privateKey, publicHex } = makeKey();
    signMod(folder, privateKey);
    assert.deepEqual(checkMod(folder, publicHex), { is: 'signed', why: '' });
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});

test('API 1.3 ABI, 34 host calls, 17 new structs, osma spec, npc schema, default_enabled, runtime_hidden, and osmm v2', () => {
  const osmH13 = readText('api/osm.h');
  assert.match(osmH13, /#define\s+OSM_API_MAJOR\s+1/);
  assert.match(osmH13, /#define\s+OSM_API_MINOR\s+3/);
  const hostBody = osmH13.match(/typedef struct OsmHost \{([\s\S]*?)\} OsmHost;/);
  assert.ok(hostBody, 'OsmHost struct found');
  const fields = hostBody[1]
    .replace(/\/\*[\s\S]*?\*\//g, '')
    .split('\n')
    .map((l) => l.trim())
    .filter((l) => l.endsWith(';'));
  assert.equal(fields.length, 106);
  assert.ok(fields[72].includes('(*archetype_from_species)'));
  assert.ok(fields[104].includes('(*sound_play_in)'));
  assert.ok(fields[105].includes('(*empire_person_name)'));

  for (const sym of [
    'osm_archetype_from_species', 'osm_archetype_ready', 'osm_archetype_free', 'osm_clip_load', 'osm_actors_submit',
    'osm_ship_walk_rooms', 'osm_ship_walk_edges', 'osm_ship_walk_spots', 'osm_ship_floor_sample', 'osm_ship_roster',
    'osm_empire_person_name',
    'osm_city_info', 'osm_city_buildings', 'osm_world_roads', 'osm_city_fences',
    'osm_building_walk_rooms', 'osm_building_walk_edges', 'osm_building_walk_spots', 'osm_building_parts_tagged',
    'osm_world_surface_sample', 'osm_world_frame',
    'osm_server_actors', 'osm_server_actor_cue', 'osm_server_walker_mode',
    'osm_player_view', 'osm_speech_bubble', 'osm_ui_prompt', 'osm_ui_card_open', 'osm_ui_card_close',
    'osm_store_get', 'osm_store_set', 'osm_store_del', 'osm_store_list',
    'osm_sound_play_in',
  ]) {
    assert.ok(osmH13.includes(`(${sym})`) || osmH13.includes(`import_name("${sym}")`), `Missing ${sym}`);
  }

  // Scratch stays compact at 4096 bytes.
  assert.match(readText('api/osm_preview.c'), /scratch\[4096\]/);

  // New structs in cases/layout.json.
  const layout13 = readJson('cases/layout.json');
  assert.equal(layout13.OsmShipState.bytes, 600);
  for (const name of [
    'OsmArchetypeDesc', 'OsmActorInstance', 'OsmFloorSample', 'OsmWalkRoom', 'OsmWalkEdge', 'OsmWalkSpot',
    'OsmRosterEntry', 'OsmCityInfo', 'OsmBuildingInfo', 'OsmRoadSegment', 'OsmFenceSegment', 'OsmSurfaceSample',
    'OsmWorldFrame', 'OsmServerActor', 'OsmActorCue', 'OsmPlayerView', 'OsmDialogueCard',
  ]) {
    assert.ok(layout13[name], `Missing ${name} in cases/layout.json`);
    for (const [k, v] of Object.entries(layout13[name])) {
      if (k === 'bytes') continue;
      assert.ok(['u32', 'f32', 'text'].includes(v[1]), `${name}.${k} uses disallowed type ${v[1]}`);
      assert.equal(v[0] % 4, 0, `${name}.${k} is not 4-byte aligned`);
    }
  }

  // manifest.schema.json: default_enabled, npc in all 3 pack_type enums, 4 new uses, runtime_hidden.
  const indexSchema = readJson('api/index.schema.json');
  assert.deepEqual(manifestSchema.properties.pack_type.enum, ['voice', 'klaxon', 'models', 'displays', 'npc']);
  assert.deepEqual(manifestSchema.properties.options.items.anyOf[2].properties.pack_type.enum, ['voice', 'klaxon', 'models', 'displays', 'npc']);
  assert.deepEqual(manifestSchema.$defs.modParam.oneOf[7].properties.pack_type.enum, ['voice', 'klaxon', 'models', 'displays', 'npc']);
  assert.deepEqual(indexSchema.properties.entries.items.properties.pack_type.enum, ['voice', 'klaxon', 'models', 'displays', 'npc']);
  for (const u of ['actors', 'world', 'ui', 'storage']) {
    assert.ok(manifestSchema.properties.uses.items.enum.includes(u), `Missing use '${u}' in manifest.schema.json`);
    assert.ok(indexSchema.properties.entries.items.properties.uses.items.enum.includes(u), `Missing use '${u}' in index.schema.json`);
  }
  const optInManifest = baseManifest({
    id: 'immersive-npcs',
    api: [1, 3],
    default_enabled: false,
    uses: ['ship', 'events', 'combat', 'contacts', 'actors', 'world', 'ui', 'storage', 'audio'],
    options: [
      { id: 'npc-pack', name: 'NPC Pack', type: 'pack-ref', pack_type: 'npc' },
    ],
    objects: [
      {
        id: 'seat-marker',
        name: 'Seat Marker',
        description: 'Marks a seat.',
        category: 'utility',
        icon: 'marker',
        placement: 'floor',
        runtime_hidden: true,
        gizmo: { kind: 'pin' },
        tag: { family: 'custom', prefix: '#osm1-x-immersive-npcs-seat', format: '#osm1-x-immersive-npcs-seat-f{facing}' },
        params: [{ id: 'facing', name: 'Facing', type: 'number', min: 0, max: 345, step: 15, default: 0, unit: 'deg' }],
      },
    ],
  });
  assert.deepEqual(validate(manifestSchema, optInManifest), []);
  assert.deepEqual(wrongIn(optInManifest), []);
  assert.deepEqual(validateSchema(manifestSchema, optInManifest), []);

  // models.schema.json .osmm v2 rig fields.
  const v2Model = {
    rig_version: 2,
    joints_max: 64,
    rigs: [{ id: 'service_droid', rig_version: 2, clips: ['idle', 'walk'], nodes: [{ name: 'root' }] }],
  };
  assert.deepEqual(validate(modelsSchema, v2Model), []);

  // api/npc.schema.json and api/osma.md exist and validate.
  const npcSchema = readJson('api/npc.schema.json');
  assert.deepEqual(validate(npcSchema, { id: 'starter_pack', name: 'Starter NPC Pack', version: '1.0.0', priority: 10, merge_mode: 'append' }), []);
  const osmaMd = readText('api/osma.md');
  assert.match(osmaMd, /OSMA/);
  assert.match(osmaMd, /joint_mode/);
});

test('manifest.schema.json, wrongIn, validateSchema, and signMod support wasm and WASM-only non-mixin mods while rejecting WASM-only mixins', () => {
  const wasmOnly = baseManifest({
    id: 'wasm-only',
    api: [1, 3],
    native: null,
    native_linux: null,
    preview: null,
    wasm: 'wasm-only.wasm',
    uses: ['ship', 'panels'],
  });
  assert.deepEqual(validate(manifestSchema, wasmOnly), []);
  assert.deepEqual(wrongIn(wasmOnly), []);
  assert.deepEqual(validateSchema(manifestSchema, wasmOnly), []);

  const previewOnly = baseManifest({
    id: 'preview-only',
    api: [1, 3],
    native: null,
    native_linux: null,
    preview: 'preview-only.wasm',
    uses: ['ship', 'panels'],
  });
  assert.deepEqual(validate(manifestSchema, previewOnly), []);
  assert.deepEqual(wrongIn(previewOnly), []);
  assert.deepEqual(validateSchema(manifestSchema, previewOnly), []);

  const wasmOnlyMixin = baseManifest({
    id: 'bad-mixin',
    api: [1, 3],
    native: null,
    native_linux: null,
    preview: null,
    wasm: 'bad-mixin.wasm',
    uses: ['mixins'],
  });
  assert.ok(validate(manifestSchema, wasmOnlyMixin).length > 0, 'schema must reject WASM-only mixin');
  assert.ok(wrongIn(wasmOnlyMixin).length > 0, 'wrongIn must reject WASM-only mixin');
  assert.ok(validateSchema(manifestSchema, wasmOnlyMixin).length > 0, 'validateSchema must reject WASM-only mixin');

  const noBinaries = baseManifest({
    id: 'empty-mod',
    api: [1, 3],
    native: null,
    native_linux: null,
    preview: null,
    wasm: null,
  });
  assert.ok(validate(manifestSchema, noBinaries).length > 0);
  assert.ok(wrongIn(noBinaries).length > 0);
  assert.ok(validateSchema(manifestSchema, noBinaries).length > 0);

  const assetWithWasm = baseManifest({
    id: 'badasset',
    api: [1, 3],
    kind: 'assets',
    pack_type: 'voice',
    native: null,
    native_linux: null,
    preview: null,
    wasm: 'bad.wasm',
    uses: [],
  });
  assert.ok(validate(manifestSchema, assetWithWasm).length > 0);
  assert.ok(wrongIn(assetWithWasm).length > 0);
  assert.ok(validateSchema(manifestSchema, assetWithWasm).length > 0);

  const badWasmPath = baseManifest({ wasm: '../evil.wasm' });
  assert.ok(validate(manifestSchema, badWasmPath).length > 0);
  assert.ok(wrongIn(badWasmPath).length > 0);
  assert.ok(validateSchema(manifestSchema, badWasmPath).length > 0);

  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'osm-wasm-sign-'));
  try {
    const folder = path.join(tmp, 'wasm-only');
    fs.mkdirSync(folder);
    fs.writeFileSync(path.join(folder, 'mod.json'), JSON.stringify(wasmOnly, null, 2));
    fs.writeFileSync(path.join(folder, 'wasm-only.wasm'), Buffer.from([0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00]));
    const { privateKey, publicHex } = makeKey();
    signMod(folder, privateKey);
    assert.deepEqual(checkMod(folder, publicHex), { is: 'signed', why: '' });
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});

test('buildMod skips Linux .so for WASM-only non-mixin mods whether native_linux is null or omitted', () => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'osm-wasm-only-build-'));
  try {
    for (const omitNativeLinux of [false, true]) {
      const folder = path.join(tmp, omitNativeLinux ? 'omit-nl' : 'null-nl');
      fs.mkdirSync(folder);
      const manifest = baseManifest({
        id: omitNativeLinux ? 'omit-nl' : 'null-nl',
        api: [1, 3],
        native: null,
        preview: null,
        wasm: 'mod.wasm',
        uses: ['ship', 'panels'],
      });
      if (!omitNativeLinux) manifest.native_linux = null;
      fs.writeFileSync(path.join(folder, 'mod.json'), JSON.stringify(manifest, null, 2));
      fs.writeFileSync(
        path.join(folder, 'mod.c'),
        'int osm_mod_start(void) { return 1; }\nvoid osm_mod_stop(void) {}\n',
      );
      const prevWasi = process.env.WASI_SDK;
      delete process.env.WASI_SDK;
      let res;
      try {
        res = buildMod(folder);
      } finally {
        if (prevWasi !== undefined) process.env.WASI_SDK = prevWasi;
      }
      assert.equal(res.built.some((f) => f.endsWith('.so')), false, 'must not build .so');
      assert.equal(res.skipped.some((f) => f.includes('.so')), false, 'must not attempt/skip .so');
      assert.equal(res.skipped.some((f) => f.includes('mod.wasm')), true, 'should target mod.wasm');
      assert.equal(fs.existsSync(path.join(folder, `${manifest.id}.so`)), false);
    }
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});
