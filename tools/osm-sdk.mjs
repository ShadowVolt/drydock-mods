#!/usr/bin/env node
// SPDX-License-Identifier: MIT
// Unified zero-dependency CLI for authoring, building, validating, and packaging OpenShores / Drydock mods (API 1.3).
//
//   node tools/osm-sdk.mjs init <template> <target-dir> [--id <id>] [--name <name>]
//   node tools/osm-sdk.mjs build <mod-dir>
//   node tools/osm-sdk.mjs validate <mod-dir> [--public <hex>] [--strict]
//   node tools/osm-sdk.mjs pack <mod-dir> [--out <file.zip>]
//   node tools/osm-sdk.mjs convert-glb <in.glb|.gltf> --out <out.osmm> [--anims <dir>]
//   node tools/osm-sdk.mjs compile-anim <in.json> --out <out.osma>
import { execFileSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import {
  cpSync,
  existsSync,
  mkdirSync,
  readdirSync,
  readFileSync,
  rmSync,
  statSync,
  writeFileSync,
} from 'node:fs';
import { tmpdir } from 'node:os';
import { basename, dirname, isAbsolute, join, relative, resolve } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { deflateRawSync } from 'node:zlib';
import { isFlatFilename, oneForm } from './manifest.mjs';
import { encodeOsma, OSMA_LIMITS, validateOsma } from './osma.mjs';
import { encodeOsmmV2, normalizeWeights4, OSMM_LIMITS, validateOsmm } from './osmm.mjs';
import { checkMod } from './sign.mjs';

const HERE = dirname(fileURLToPath(import.meta.url));
const REPO_ROOT = dirname(HERE);
const API_DIR = join(REPO_ROOT, 'api');
const TEMPLATES_DIR = join(REPO_ROOT, 'templates');

export const RESERVED_DISPLAY_PACK_IDS = new Set(['anim', 'light', 'model', 'x', 'sys']);
export const MOD_ID_RE = /^[a-z][a-z0-9-]{1,39}$/;
export const PACK_ID_NO_HYPHEN_RE = /^[a-z][a-z0-9]{1,39}$/;
export const TAG_ID_RE = /^[a-z][a-z0-9]{1,15}$/;
export const RIG_ID_RE = /^[a-z][a-z0-9_]{0,31}$/;
export const DISPLAY_KIND_RE = /^[a-z][a-z0-9_]{0,31}$/;

export const LIMITS = {
  manifestBytes: 256 * 1024,
  displays: 32,
  options: 32,
  objects: 64,
  behaviors: 64,
  files: 512,
  audioClipBytes: 4 * 1024 * 1024,
  audioPackBytes: 32 * 1024 * 1024,
  modelPackBytes: 32 * 1024 * 1024,
  modelPackTris: 200_000,
  modelRigs: 64,
  modelNodesPerRig: 64,
  imageMaxSide: 2048,
  imageMaxRgbaBytes: 16 * 1024 * 1024,
};

export const TEMPLATE_DEFAULTS = {
  'display-panel': { id: 'mypanel', name: 'My Display Panel', kind: 'mod', packType: null },
  hologram: { id: 'myholo', name: 'My Hologram', kind: 'mod', packType: null },
  'ship-fx-audio': { id: 'myshipfx', name: 'My Ship FX & Audio', kind: 'mod', packType: null },
  'custom-object': { id: 'myfx', name: 'My Custom Object', kind: 'mod', packType: null },
  'voice-pack': { id: 'myvoice', name: 'My Voice Pack', kind: 'assets', packType: 'voice' },
  'klaxon-pack': { id: 'myklaxon', name: 'My Klaxon Pack', kind: 'assets', packType: 'klaxon' },
  'model-pack': { id: 'mymodels', name: 'My Model Pack', kind: 'assets', packType: 'models' },
  'display-pack': { id: 'mydisplays', name: 'My Display Pack', kind: 'assets', packType: 'displays' },
  mixin: { id: 'mymixin', name: 'My Mixin Mod', kind: 'mod', packType: null },
};

const BASE_WASM_EXPORTS = [
  'osm_mod_start',
  'osm_mod_stop',
  'osm_display_open',
  'osm_display_close',
  'osm_display_draw',
  'osm_event',
];

const IGNORED_DIRS = new Set(['.git', '.github', 'build', 'dist', 'node_modules']);
const SOURCE_EXT_RE = /\.(c|cc|cpp|cxx|h|hh|hpp|hxx|md|txt|zip)$/i;
const PNG_SIGNATURE = Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]);

const loadSchema = (name) => JSON.parse(readFileSync(join(API_DIR, name), 'utf8'));
const SCHEMAS = {
  manifest: loadSchema('manifest.schema.json'),
  voice: loadSchema('voice.schema.json'),
  klaxon: loadSchema('klaxon.schema.json'),
  models: loadSchema('models.schema.json'),
  displays: loadSchema('displays.schema.json'),
  npc: loadSchema('npc.schema.json'),
};

const sha256 = (bytes) => createHash('sha256').update(bytes).digest('hex');

function isPlainObject(v) {
  return typeof v === 'object' && v !== null && !Array.isArray(v);
}

function deepEqual(a, b) {
  if (Object.is(a, b)) return true;
  if (typeof a !== typeof b || a === null || b === null) return false;
  if (Array.isArray(a) !== Array.isArray(b)) return false;
  if (Array.isArray(a)) return a.length === b.length && a.every((v, i) => deepEqual(v, b[i]));
  if (typeof a === 'object') {
    const ka = Object.keys(a);
    const kb = Object.keys(b);
    return ka.length === kb.length && ka.every((k) => Object.hasOwn(b, k) && deepEqual(a[k], b[k]));
  }
  return false;
}

function jsonTypeMatches(value, type) {
  switch (type) {
    case 'null': return value === null;
    case 'boolean': return typeof value === 'boolean';
    case 'string': return typeof value === 'string';
    case 'number': return typeof value === 'number' && Number.isFinite(value);
    case 'integer': return typeof value === 'number' && Number.isInteger(value);
    case 'array': return Array.isArray(value);
    case 'object': return isPlainObject(value);
    default: return false;
  }
}

function resolveRef(rootSchema, ref) {
  let cur = rootSchema;
  for (const part of ref.slice(2).split('/')) {
    const key = part.replace(/~1/g, '/').replace(/~0/g, '~');
    if (!cur || !Object.hasOwn(cur, key)) throw new Error(`Missing schema $ref target: ${ref}`);
    cur = cur[key];
  }
  return cur;
}

const codePointLength = (s) => [...s].length;

/** Full Draft 2020-12 subset validator covering every keyword used by api/*.schema.json. */
export function validateSchema(schema, value, rootSchema = schema, loc = '$') {
  const errors = [];
  if (schema === false) return [`${loc}: disallowed value`];
  if (schema.$ref) {
    errors.push(...validateSchema(resolveRef(rootSchema, schema.$ref), value, rootSchema, loc));
  }
  if (schema.type !== undefined) {
    const types = Array.isArray(schema.type) ? schema.type : [schema.type];
    if (!types.some((t) => jsonTypeMatches(value, t))) {
      const got = Array.isArray(value) ? 'array' : value === null ? 'null' : typeof value;
      errors.push(`${loc}: expected ${types.join('|')}, got ${got}`);
      return errors;
    }
  }
  if (schema.const !== undefined && !deepEqual(value, schema.const)) {
    errors.push(`${loc}: expected ${JSON.stringify(schema.const)}, got ${JSON.stringify(value)}`);
  }
  if (schema.enum !== undefined && !schema.enum.some((e) => deepEqual(value, e))) {
    errors.push(`${loc}: value ${JSON.stringify(value)} is not one of ${schema.enum.join(', ')}`);
  }
  if (typeof value === 'string') {
    const len = codePointLength(value);
    if (schema.minLength !== undefined && len < schema.minLength) {
      errors.push(`${loc}: length ${len} < minLength ${schema.minLength}`);
    }
    if (schema.maxLength !== undefined && len > schema.maxLength) {
      errors.push(`${loc}: length ${len} > maxLength ${schema.maxLength}`);
    }
    if (schema.pattern !== undefined && !new RegExp(schema.pattern, 'u').test(value)) {
      errors.push(`${loc}: "${value}" does not match /${schema.pattern}/`);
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
            errors.push(`${loc}: duplicate items at [${i}] and [${j}]`);
          }
        }
      }
    }
    let prefixLen = 0;
    if (Array.isArray(schema.prefixItems)) {
      prefixLen = schema.prefixItems.length;
      for (let i = 0; i < Math.min(prefixLen, value.length); i++) {
        errors.push(...validateSchema(schema.prefixItems[i], value[i], rootSchema, `${loc}[${i}]`));
      }
    }
    if (schema.items === false && value.length > prefixLen) {
      errors.push(`${loc}: unexpected items beyond index ${prefixLen - 1}`);
    } else if (schema.items && typeof schema.items === 'object') {
      for (let i = prefixLen; i < value.length; i++) {
        errors.push(...validateSchema(schema.items, value[i], rootSchema, `${loc}[${i}]`));
      }
    }
  }
  if (isPlainObject(value)) {
    const keys = Object.keys(value);
    if (schema.maxProperties !== undefined && keys.length > schema.maxProperties) {
      errors.push(`${loc}: property count ${keys.length} > maxProperties ${schema.maxProperties}`);
    }
    for (const req of schema.required ?? []) {
      if (!Object.hasOwn(value, req)) errors.push(`${loc}: missing required property '${req}'`);
    }
    if (schema.propertyNames) {
      for (const k of keys) {
        errors.push(...validateSchema(schema.propertyNames, k, rootSchema, `${loc}.<key:${k}>`));
      }
    }
    if (schema.properties) {
      for (const [k, propSchema] of Object.entries(schema.properties)) {
        if (Object.hasOwn(value, k)) {
          errors.push(...validateSchema(propSchema, value[k], rootSchema, `${loc}.${k}`));
        }
      }
    }
    if (schema.additionalProperties === false && schema.properties) {
      for (const k of keys) {
        if (!Object.hasOwn(schema.properties, k)) errors.push(`${loc}: unexpected property '${k}'`);
      }
    } else if (schema.additionalProperties && typeof schema.additionalProperties === 'object') {
      for (const k of keys) {
        if (!schema.properties || !Object.hasOwn(schema.properties, k)) {
          errors.push(...validateSchema(schema.additionalProperties, value[k], rootSchema, `${loc}.${k}`));
        }
      }
    }
  }
  if (schema.not && validateSchema(schema.not, value, rootSchema, loc).length === 0) {
    errors.push(`${loc}: matched disallowed value`);
  }
  if (Array.isArray(schema.anyOf)) {
    if (!schema.anyOf.some((sub) => validateSchema(sub, value, rootSchema, loc).length === 0)) {
      errors.push(`${loc}: did not match any allowed schema variant`);
    }
  }
  if (Array.isArray(schema.oneOf)) {
    const matches = schema.oneOf.filter((sub) => validateSchema(sub, value, rootSchema, loc).length === 0).length;
    if (matches !== 1) {
      errors.push(`${loc}: expected exactly 1 matching schema variant, got ${matches}`);
    }
  }
  if (schema.if) {
    const ok = validateSchema(schema.if, value, rootSchema, loc).length === 0;
    if (ok && schema.then) errors.push(...validateSchema(schema.then, value, rootSchema, loc));
    else if (!ok && schema.else) errors.push(...validateSchema(schema.else, value, rootSchema, loc));
  }
  return errors;
}

function readPngHeader(bytes) {
  if (bytes.length < 24) return { ok: false, error: 'file too short for PNG header' };
  if (!bytes.subarray(0, 8).equals(PNG_SIGNATURE)) return { ok: false, error: 'missing PNG signature' };
  const ihdrLen = bytes.readUInt32BE(8);
  const ihdrType = bytes.subarray(12, 16).toString('ascii');
  if (ihdrLen !== 13 || ihdrType !== 'IHDR') return { ok: false, error: 'invalid PNG IHDR chunk' };
  const width = bytes.readUInt32BE(16);
  const height = bytes.readUInt32BE(20);
  if (width === 0 || height === 0) return { ok: false, error: 'PNG dimensions must be > 0' };
  if (width > LIMITS.imageMaxSide || height > LIMITS.imageMaxSide) {
    return { ok: false, error: `PNG dimensions ${width}x${height} exceed ${LIMITS.imageMaxSide}x${LIMITS.imageMaxSide}` };
  }
  if (width * height * 4 > LIMITS.imageMaxRgbaBytes) {
    return { ok: false, error: `PNG RGBA size exceeds ${LIMITS.imageMaxRgbaBytes} bytes` };
  }
  return { ok: true, width, height };
}

function hasOptionalCallbackDefine(modDir, macro) {
  const re = new RegExp(`^\\s*#\\s*define\\s+${macro}(?:\\s|$)`, 'm');
  const dirs = [modDir, join(modDir, 'src')];
  for (const d of dirs) {
    if (!existsSync(d)) continue;
    for (const entry of readdirSync(d, { withFileTypes: true })) {
      if (!entry.isFile() || !/\.(c|cpp)$/i.test(entry.name)) continue;
      const text = readFileSync(join(d, entry.name), 'utf8');
      if (re.test(text)) return true;
    }
  }
  return false;
}

function checkWasmBinary(modDir, previewFile, errors) {
  const fullPath = join(modDir, previewFile);
  if (!existsSync(fullPath)) return;
  let mod;
  try {
    mod = new WebAssembly.Module(readFileSync(fullPath));
  } catch (err) {
    errors.push(`${previewFile}: invalid WebAssembly module (${err.message})`);
    return;
  }
  for (const imp of WebAssembly.Module.imports(mod)) {
    if (imp.module !== 'osm' || imp.kind !== 'function') {
      errors.push(`${previewFile}: disallowed import ${imp.module}.${imp.name} (${imp.kind}); only function imports from module "osm" are allowed`);
    }
  }
  const exportsList = WebAssembly.Module.exports(mod);
  const required = [...BASE_WASM_EXPORTS];
  if (hasOptionalCallbackDefine(modDir, 'OSM_HAS_SHIP_DRAW')) required.push('osm_ship_draw');
  if (hasOptionalCallbackDefine(modDir, 'OSM_HAS_WORLD_TICK')) required.push('osm_world_tick');
  if (hasOptionalCallbackDefine(modDir, 'OSM_HAS_BUILDING_DRAW')) required.push('osm_building_draw');
  for (const name of required) {
    if (!exportsList.some((e) => e.name === name && e.kind === 'function')) {
      errors.push(`${previewFile}: missing required function export "${name}"`);
    }
  }
  if (!exportsList.some((e) => e.name === 'memory' && e.kind === 'memory')) {
    errors.push(`${previewFile}: missing required memory export "memory"`);
  }
}

function isRuntimeAssetFile(name) {
  if (name === 'mod.json' || name === 'mod.sig') return false;
  if (SOURCE_EXT_RE.test(name)) return false;
  return true;
}

function collectRuntimeFiles(modDir) {
  const files = [];
  for (const entry of readdirSync(modDir, { withFileTypes: true })) {
    if (!entry.isFile()) continue;
    if (!isRuntimeAssetFile(entry.name)) continue;
    files.push(entry.name);
  }
  return files.sort((a, b) => (a < b ? -1 : a > b ? 1 : 0));
}

function validateJsonFile(modDir, fileName, schema, errors) {
  const fullPath = join(modDir, fileName);
  if (!existsSync(fullPath)) {
    errors.push(`${fileName}: required file is missing`);
    return null;
  }
  let data;
  try {
    data = JSON.parse(readFileSync(fullPath, 'utf8'));
  } catch (err) {
    errors.push(`${fileName}: invalid JSON (${err.message})`);
    return null;
  }
  for (const e of validateSchema(schema, data, schema, fileName)) errors.push(e);
  return data;
}

function validateAudioPack(modDir, jsonName, schema, errors) {
  const data = validateJsonFile(modDir, jsonName, schema, errors);
  if (!data || !isPlainObject(data)) return;
  const seenFiles = new Map();
  let totalBytes = 0;
  for (const [eventId, clips] of Object.entries(data)) {
    if (!Array.isArray(clips)) continue;
    for (const clip of clips) {
      if (typeof clip !== 'string') continue;
      const fullPath = join(modDir, clip);
      if (!existsSync(fullPath)) {
        errors.push(`${jsonName}.${eventId}: missing clip "${clip}"`);
        continue;
      }
      if (!seenFiles.has(clip)) {
        const size = statSync(fullPath).size;
        seenFiles.set(clip, size);
        totalBytes += size;
        if (size > LIMITS.audioClipBytes) {
          errors.push(`${clip}: ${size} bytes exceeds 4 MB per-clip limit (${LIMITS.audioClipBytes})`);
        }
      }
    }
  }
  if (totalBytes > LIMITS.audioPackBytes) {
    errors.push(`${jsonName}: total audio size ${totalBytes} bytes exceeds 32 MB per-pack limit (${LIMITS.audioPackBytes})`);
  }
}

function validateOsmmFile(fullPath, name, seenOsmm, errors) {
  const key = name.toLowerCase();
  if (seenOsmm.has(key)) return;
  const size = statSync(fullPath).size;
  if (size > OSMM_LIMITS.maxFileBytes) {
    errors.push(`${name}: ${size} bytes exceeds 4 MB limit (${OSMM_LIMITS.maxFileBytes})`);
    seenOsmm.set(key, 0);
    return;
  }
  const parsed = validateOsmm(readFileSync(fullPath));
  if (!parsed.ok) {
    errors.push(`${name}: ${parsed.error}`);
    seenOsmm.set(key, 0);
  } else {
    seenOsmm.set(key, parsed.tris);
  }
}

function validateOsmaFile(fullPath, name, seenOsma, errors) {
  const key = name.toLowerCase();
  if (seenOsma.has(key)) return;
  const size = statSync(fullPath).size;
  if (size > OSMA_LIMITS.maxFileBytes) {
    errors.push(`${name}: ${size} bytes exceeds 4 MB limit (${OSMA_LIMITS.maxFileBytes})`);
    seenOsma.set(key, true);
    return;
  }
  const parsed = validateOsma(readFileSync(fullPath));
  if (!parsed.ok) {
    errors.push(`${name}: ${parsed.error}`);
  }
  seenOsma.set(key, true);
}

function validateModelsPack(modDir, seenOsmm, seenTextures, errors) {
  const data = validateJsonFile(modDir, 'models.json', SCHEMAS.models, errors);
  if (!data || !isPlainObject(data) || !Array.isArray(data.rigs)) return;
  if (data.rigs.length > LIMITS.modelRigs) {
    errors.push(`models.json: ${data.rigs.length} rigs exceeds limit of ${LIMITS.modelRigs}`);
  }
  const rigIds = new Set();

  for (const rig of data.rigs) {
    if (!isPlainObject(rig)) continue;
    if (typeof rig.id === 'string') {
      if (!RIG_ID_RE.test(rig.id)) {
        errors.push(`models.json: rig id "${rig.id}" must match ${RIG_ID_RE} (no hyphens allowed)`);
      }
      if (rigIds.has(rig.id)) errors.push(`models.json: duplicate rig id "${rig.id}"`);
      rigIds.add(rig.id);
    }
    if (!Array.isArray(rig.nodes)) continue;
    if (rig.nodes.length > LIMITS.modelNodesPerRig) {
      errors.push(`models.json: rig "${rig.id}" has ${rig.nodes.length} nodes (max ${LIMITS.modelNodesPerRig})`);
    }
    const nodeNames = new Set();
    for (const node of rig.nodes) {
      if (!isPlainObject(node)) continue;
      if (nodeNames.has(node.name)) errors.push(`models.json: rig "${rig.id}" has duplicate node "${node.name}"`);
      nodeNames.add(node.name);
      if (node.parent && !nodeNames.has(node.parent)) {
        errors.push(`models.json: rig "${rig.id}" node "${node.name}" references parent "${node.parent}" not declared earlier`);
      }
      if (node.mesh) {
        if (!isFlatFilename(node.mesh)) {
          errors.push(`models.json: rig "${rig.id}" node "${node.name}" mesh "${node.mesh}" must be a flat filename`);
          continue;
        }
        const meshPath = join(modDir, node.mesh);
        if (!existsSync(meshPath)) {
          errors.push(`models.json: rig "${rig.id}" node "${node.name}" missing mesh "${node.mesh}"`);
        } else {
          validateOsmmFile(meshPath, node.mesh, seenOsmm, errors);
        }
      }
      if (node.texture) {
        if (!isFlatFilename(node.texture)) {
          errors.push(`models.json: rig "${rig.id}" node "${node.name}" texture "${node.texture}" must be a flat filename`);
          continue;
        }
        const texPath = join(modDir, node.texture);
        if (!existsSync(texPath)) {
          errors.push(`models.json: rig "${rig.id}" node "${node.name}" missing texture "${node.texture}"`);
        } else if (!seenTextures.has(node.texture)) {
          const parsed = readPngHeader(readFileSync(texPath));
          if (!parsed.ok) errors.push(`${node.texture}: ${parsed.error}`);
          seenTextures.set(node.texture, true);
        }
      }
    }
  }
}

function validateNpcPack(modDir, seenOsmm, seenOsma, seenTextures, errors) {
  const data = validateJsonFile(modDir, 'npc-pack.json', SCHEMAS.npc, errors);
  if (!data || !isPlainObject(data)) return;

  const checkFile = (field, fileName) => {
    if (typeof fileName !== 'string') return;
    if (!isFlatFilename(fileName)) {
      errors.push(`npc-pack.json.${field}: "${fileName}" must be a flat filename (no path separators)`);
      return;
    }
    const fullPath = join(modDir, fileName);
    if (!existsSync(fullPath)) {
      errors.push(`npc-pack.json.${field}: missing file "${fileName}"`);
      return;
    }
    const lower = fileName.toLowerCase();
    if (lower.endsWith('.osmm')) {
      validateOsmmFile(fullPath, fileName, seenOsmm, errors);
    } else if (lower.endsWith('.osma')) {
      validateOsmaFile(fullPath, fileName, seenOsma, errors);
    } else if (lower.endsWith('.png') && !seenTextures.has(fileName)) {
      const parsed = readPngHeader(readFileSync(fullPath));
      if (!parsed.ok) errors.push(`${fileName}: ${parsed.error}`);
      seenTextures.set(fileName, true);
    } else if (lower.endsWith('.wav') || lower.endsWith('.ogg')) {
      const size = statSync(fullPath).size;
      if (size > LIMITS.audioClipBytes) {
        errors.push(`${fileName}: ${size} bytes exceeds 4 MB per-clip limit (${LIMITS.audioClipBytes})`);
      }
    }
  };

  for (const field of ['dialogue_files', 'name_pools', 'rigs', 'props', 'audio']) {
    if (Array.isArray(data[field])) {
      for (const f of data[field]) checkFile(field, f);
    }
  }
  for (const field of ['outfits', 'clips']) {
    if (isPlainObject(data[field])) {
      for (const [k, f] of Object.entries(data[field])) checkFile(`${field}.${k}`, f);
    }
  }
}

function validateDisplaysPack(modDir, errors) {
  const data = validateJsonFile(modDir, 'displays.json', SCHEMAS.displays, errors);
  if (!data || !isPlainObject(data) || !Array.isArray(data.displays)) return;
  if (data.displays.length > LIMITS.displays) {
    errors.push(`displays.json: ${data.displays.length} displays exceeds limit of ${LIMITS.displays}`);
  }
  const kinds = new Set();
  for (const d of data.displays) {
    if (!isPlainObject(d)) continue;
    if (typeof d.kind === 'string') {
      if (!DISPLAY_KIND_RE.test(d.kind)) {
        errors.push(`displays.json: display kind "${d.kind}" must match ${DISPLAY_KIND_RE} (no hyphens allowed)`);
      }
      if (kinds.has(d.kind)) errors.push(`displays.json: duplicate display kind "${d.kind}"`);
      kinds.add(d.kind);
    }
    if (Array.isArray(d.looks)) {
      const lookIds = new Set();
      for (const look of d.looks) {
        if (!isPlainObject(look)) continue;
        if (lookIds.has(look.id)) errors.push(`displays.json: display "${d.kind}" has duplicate look id ${look.id}`);
        lookIds.add(look.id);
      }
    }
    if (Array.isArray(d.widgets)) {
      for (const w of d.widgets) {
        if (!isPlainObject(w) || w.type !== 'image' || typeof w.file !== 'string') continue;
        const imgPath = join(modDir, w.file);
        if (!existsSync(imgPath)) {
          errors.push(`displays.json: display "${d.kind}" missing image "${w.file}"`);
        } else {
          const parsed = readPngHeader(readFileSync(imgPath));
          if (!parsed.ok) errors.push(`${w.file}: ${parsed.error}`);
        }
      }
    }
  }
}

function validateItems(items, label, manifestId, seenIds, errors) {
  if (!Array.isArray(items)) return;
  if (items.length > 64) errors.push(`${label}: count ${items.length} exceeds limit of 64`);
  const expectedPrefix = `#osm1-x-${manifestId}-`;
  for (let i = 0; i < items.length; i++) {
    const item = items[i];
    if (!isPlainObject(item)) continue;
    if (seenIds.has(item.id)) errors.push(`${label}[${i}]: duplicate id "${item.id}" across objects/behaviors`);
    seenIds.add(item.id);
    if (item.tag?.family === 'custom') {
      if (typeof item.tag.prefix !== 'string' || !item.tag.prefix.startsWith(expectedPrefix)) {
        errors.push(`${label}[${i}] ("${item.id}"): custom tag.prefix "${item.tag.prefix}" must start with "${expectedPrefix}"`);
      }
      if (typeof item.tag.format !== 'string' || !item.tag.format.startsWith(expectedPrefix)) {
        errors.push(`${label}[${i}] ("${item.id}"): custom tag.format "${item.tag.format}" must start with "${expectedPrefix}"`);
      }
    }
    const paramIds = new Set();
    for (const p of item.params ?? []) {
      if (!isPlainObject(p)) continue;
      if (paramIds.has(p.id)) errors.push(`${label}[${i}].params: duplicate param id "${p.id}"`);
      paramIds.add(p.id);
      if (p.type === 'choice' && Array.isArray(p.choices)) {
        if (!p.choices.some((c) => c.value === p.default)) {
          errors.push(`${label}[${i}].params.${p.id}: default "${p.default}" is not one of its choices`);
        }
      }
      if ((p.type === 'number' || p.type === 'range') && typeof p.min === 'number' && typeof p.max === 'number') {
        if (p.min > p.max) errors.push(`${label}[${i}].params.${p.id}: min (${p.min}) > max (${p.max})`);
        if (p.default < p.min || p.default > p.max) {
          errors.push(`${label}[${i}].params.${p.id}: default (${p.default}) outside [${p.min}, ${p.max}]`);
        }
      }
    }
    if (item.gizmo?.range_param && !paramIds.has(item.gizmo.range_param)) {
      errors.push(`${label}[${i}] ("${item.id}"): gizmo.range_param "${item.gizmo.range_param}" not found in params`);
    }
    if (item.gizmo?.size_param && !paramIds.has(item.gizmo.size_param)) {
      errors.push(`${label}[${i}] ("${item.id}"): gizmo.size_param "${item.gizmo.size_param}" not found in params`);
    }
  }
}

/** Validates a mod or asset-pack directory. Returns { ok, errors, warnings, manifest }. */
export function validateMod(modDir, { publicHex = null, strict = false } = {}) {
  const dir = resolve(modDir);
  const errors = [];
  const warnings = [];
  const manifestPath = join(dir, 'mod.json');
  if (!existsSync(manifestPath)) {
    return { ok: false, errors: [`${dir}: missing mod.json`], warnings, manifest: null };
  }
  const rawBytes = readFileSync(manifestPath);
  if (rawBytes.length > LIMITS.manifestBytes) {
    return { ok: false, errors: [`mod.json: ${rawBytes.length} bytes exceeds 256 KB limit`], warnings, manifest: null };
  }
  let manifest;
  try {
    manifest = JSON.parse(rawBytes.toString('utf8'));
  } catch (err) {
    return { ok: false, errors: [`mod.json: invalid JSON (${err.message})`], warnings, manifest: null };
  }

  for (const e of validateSchema(SCHEMAS.manifest, manifest, SCHEMAS.manifest, 'mod.json')) {
    errors.push(e);
  }
  if (!isPlainObject(manifest)) {
    return { ok: false, errors, warnings, manifest: null };
  }

  // Cross-field manifest rules.
  const kind = manifest.kind ?? 'mod';
  if (Array.isArray(manifest.displays)) {
    const seen = new Set();
    for (const d of manifest.displays) {
      if (seen.has(d?.kind)) errors.push(`mod.json.displays: duplicate display kind "${d.kind}"`);
      seen.add(d?.kind);
    }
  }
  if (Array.isArray(manifest.options)) {
    const seenOpts = new Set();
    for (const opt of manifest.options) {
      if (seenOpts.has(opt?.id)) errors.push(`mod.json.options: duplicate option id "${opt.id}"`);
      seenOpts.add(opt?.id);
      if (Array.isArray(opt?.choices)) {
        const vals = new Set();
        for (const c of opt.choices) {
          if (vals.has(c?.value)) errors.push(`mod.json.options.${opt.id}: duplicate choice "${c.value}"`);
          vals.add(c?.value);
        }
        if (!vals.has(opt.default)) {
          errors.push(`mod.json.options.${opt.id}: default "${opt.default}" is not one of its choices`);
        }
      }
    }
  }
  if (Array.isArray(manifest.mixins)) {
    const seenMixins = new Set();
    for (const m of manifest.mixins) {
      if (seenMixins.has(m?.function)) errors.push(`mod.json.mixins: duplicate mixin function "${m.function}"`);
      seenMixins.add(m?.function);
    }
    if (manifest.mixins.length > 0 && (!Array.isArray(manifest.uses) || !manifest.uses.includes('mixins'))) {
      errors.push('mod.json: mixins declared but "mixins" is missing from uses');
    }
  }

  if (kind === 'assets') {
    if (manifest.native !== null) errors.push('mod.json: assets pack must set native to null');
    if (manifest.native_linux !== undefined && manifest.native_linux !== null) {
      errors.push('mod.json: assets pack must omit native_linux or set it to null');
    }
    if (manifest.preview !== null) errors.push('mod.json: assets pack must set preview to null');
    if (Array.isArray(manifest.uses) && manifest.uses.length > 0) {
      errors.push('mod.json: assets pack must have empty uses');
    }
    if (Array.isArray(manifest.objects) && manifest.objects.length > 0) {
      errors.push('mod.json: assets pack cannot declare objects[]');
    }
    if (Array.isArray(manifest.behaviors) && manifest.behaviors.length > 0) {
      errors.push('mod.json: assets pack cannot declare behaviors[]');
    }
  } else if (manifest.native === null && !manifest.native_linux) {
    errors.push('mod.json: code mod must specify native or native_linux');
  }

  if (typeof manifest.id === 'string') {
    if (RESERVED_DISPLAY_PACK_IDS.has(manifest.id)) {
      errors.push(`mod.json.id: "${manifest.id}" is reserved (anim, light, model, x, sys cannot be used as mod or pack IDs)`);
    }
    if ((manifest.pack_type === 'models' || manifest.pack_type === 'displays') && !PACK_ID_NO_HYPHEN_RE.test(manifest.id)) {
      errors.push(`mod.json.id: ${manifest.pack_type} pack id "${manifest.id}" must match ${PACK_ID_NO_HYPHEN_RE} (no hyphens)`);
    }
    if (manifest.tag_id !== undefined && (RESERVED_DISPLAY_PACK_IDS.has(manifest.tag_id) || !TAG_ID_RE.test(manifest.tag_id))) {
      errors.push(`mod.json.tag_id: "${manifest.tag_id}" must match ${TAG_ID_RE} and must not be reserved`);
    }
    if (kind !== 'assets' && Array.isArray(manifest.displays) && manifest.displays.length > 0 && manifest.id.includes('-') && !manifest.tag_id) {
      warnings?.push?.(`mod.json: hyphenated display mod id "${manifest.id}" is omitted from #osm1- routing; add a short non-hyphenated "tag_id"`);
    }
  }

  const seenItemIds = new Set();
  validateItems(manifest.objects, 'mod.json.objects', manifest.id, seenItemIds, errors);
  validateItems(manifest.behaviors, 'mod.json.behaviors', manifest.id, seenItemIds, errors);

  // Strict flat folder rule for asset packs (zero subdirectories).
  if (kind === 'assets') {
    for (const entry of readdirSync(dir, { withFileTypes: true })) {
      if (entry.isDirectory()) {
        errors.push(`${entry.name}: nested subdirectories are forbidden in flat asset packs`);
      }
    }
  }

  // Asset pack sub-schemas & budgets.
  const seenOsmm = new Map();
  const seenOsma = new Map();
  const seenTextures = new Map();
  if (manifest.pack_type === 'voice' || existsSync(join(dir, 'voice.json'))) {
    validateAudioPack(dir, 'voice.json', SCHEMAS.voice, errors);
  }
  if (manifest.pack_type === 'klaxon' || existsSync(join(dir, 'klaxon.json'))) {
    validateAudioPack(dir, 'klaxon.json', SCHEMAS.klaxon, errors);
  }
  if (manifest.pack_type === 'models' || existsSync(join(dir, 'models.json'))) {
    validateModelsPack(dir, seenOsmm, seenTextures, errors);
  }
  if (manifest.pack_type === 'displays' || existsSync(join(dir, 'displays.json'))) {
    validateDisplaysPack(dir, errors);
  }
  if (manifest.pack_type === 'npc' || existsSync(join(dir, 'npc-pack.json'))) {
    validateNpcPack(dir, seenOsmm, seenOsma, seenTextures, errors);
  }

  // Validate any standalone .osmm / .osma files in the mod/pack root and enforce pack-wide caps.
  for (const name of collectRuntimeFiles(dir)) {
    const lower = name.toLowerCase();
    const fullPath = join(dir, name);
    if (lower.endsWith('.osmm')) validateOsmmFile(fullPath, name, seenOsmm, errors);
    else if (lower.endsWith('.osma')) validateOsmaFile(fullPath, name, seenOsma, errors);
  }
  let totalTris = 0;
  for (const tris of seenOsmm.values()) totalTris += tris;
  if (totalTris > LIMITS.modelPackTris) {
    errors.push(`${manifest.id}: total triangles ${totalTris} exceeds pack limit of ${LIMITS.modelPackTris}`);
  }
  if (manifest.pack_type === 'models' || manifest.pack_type === 'npc' || seenOsmm.size > 0 || seenOsma.size > 0) {
    let unpackedBytes = rawBytes.length;
    for (const name of collectRuntimeFiles(dir)) {
      unpackedBytes += statSync(join(dir, name)).size;
    }
    if (unpackedBytes > LIMITS.modelPackBytes) {
      errors.push(`${manifest.id}: unpacked pack size ${unpackedBytes} bytes exceeds 32 MB limit (${LIMITS.modelPackBytes})`);
    }
  }

  // SHA-256 verification of declared files.
  const declaredFiles = isPlainObject(manifest.files) ? manifest.files : {};
  const fileEntries = Object.entries(declaredFiles);
  if (fileEntries.length > LIMITS.files) {
    errors.push(`mod.json.files: ${fileEntries.length} entries exceeds limit of ${LIMITS.files}`);
  }
  for (const [name, expectedHash] of fileEntries) {
    if (!isFlatFilename(name)) {
      errors.push(`mod.json.files.${name}: must be a flat filename with no path separators`);
      continue;
    }
    const fullPath = join(dir, name);
    if (!existsSync(fullPath)) {
      errors.push(`mod.json.files.${name}: declared file is missing`);
      continue;
    }
    const actual = sha256(readFileSync(fullPath));
    if (actual !== expectedHash) {
      errors.push(`mod.json.files.${name}: SHA-256 mismatch (expected ${expectedHash}, got ${actual})`);
    }
  }

  if (strict) {
    for (const bin of [manifest.native, manifest.native_linux ?? null, manifest.preview]) {
      if (bin !== null && !existsSync(join(dir, bin))) {
        errors.push(`${bin}: declared binary is missing (strict mode)`);
      }
    }
    for (const name of collectRuntimeFiles(dir)) {
      if (!Object.hasOwn(declaredFiles, name)) {
        errors.push(`mod.json.files: runtime file "${name}" is missing from files map`);
      }
    }
  }

  // Optional mod.sig check.
  const sigPath = join(dir, 'mod.sig');
  if (existsSync(sigPath)) {
    const sigText = readFileSync(sigPath, 'latin1').replace(/\r?\n$/, '');
    const sigBytes = Buffer.from(sigText, 'base64');
    if (sigBytes.length !== 64 || sigBytes.toString('base64') !== sigText) {
      errors.push('mod.sig: invalid signature format (expected single-line base64 of 64 bytes)');
    } else if (publicHex) {
      const res = checkMod(dir, publicHex);
      if (res.is !== 'signed') errors.push(`mod.sig: ${res.why || 'signature check failed'}`);
    } else {
      warnings.push('mod.sig present (format valid; pass --public <hex> to verify cryptographically)');
    }
  }

  // Preview WebAssembly checks if binary is present.
  if (typeof manifest.preview === 'string') {
    checkWasmBinary(dir, manifest.preview, errors);
  }

  return { ok: errors.length === 0, errors, warnings, manifest };
}

function parseInitArgs(rest) {
  let template = null;
  let targetDir = null;
  let id = null;
  let name = null;
  for (let i = 0; i < rest.length; i++) {
    const arg = rest[i];
    if (arg === '--id') {
      if (i + 1 >= rest.length) throw new Error('--id requires a value');
      id = rest[++i];
    } else if (arg === '--name') {
      if (i + 1 >= rest.length) throw new Error('--name requires a value');
      name = rest[++i];
    } else if (arg.startsWith('--')) {
      throw new Error(`Unknown flag: ${arg}`);
    } else if (!template) {
      template = arg;
    } else if (!targetDir) {
      targetDir = arg;
    } else {
      throw new Error(`Unexpected argument: ${arg}`);
    }
  }
  return { template, targetDir, id, name };
}

function replacePlaceholders(content, vars) {
  return content
    .replaceAll('{{MOD_ID}}', vars.id)
    .replaceAll('{{MOD_NAME}}', vars.name)
    .replaceAll('{{MOD_SLUG}}', vars.slug)
    .replaceAll('{{MOD_FILE}}', vars.id);
}

function copyTemplateDir(srcDir, dstDir, vars) {
  mkdirSync(dstDir, { recursive: true });
  for (const entry of readdirSync(srcDir, { withFileTypes: true })) {
    const srcPath = join(srcDir, entry.name);
    const outName = replacePlaceholders(entry.name, vars);
    const dstPath = join(dstDir, outName);
    if (entry.isDirectory()) {
      copyTemplateDir(srcPath, dstPath, vars);
    } else if (entry.isFile()) {
      const isText = /\.(json|c|cc|cpp|h|hpp|md|txt|yml|yaml|mjs|sh)$/i.test(entry.name);
      if (isText) {
        const text = readFileSync(srcPath, 'utf8');
        writeFileSync(dstPath, replacePlaceholders(text, vars), 'utf8');
      } else {
        cpSync(srcPath, dstPath);
      }
    }
  }
}

function updateManifestFiles(modDir) {
  const manifestPath = join(modDir, 'mod.json');
  const manifest = JSON.parse(readFileSync(manifestPath, 'utf8'));
  const files = {};
  for (const name of collectRuntimeFiles(modDir)) {
    files[name] = sha256(readFileSync(join(modDir, name)));
  }
  manifest.files = files;
  writeFileSync(manifestPath, oneForm(manifest), 'utf8');
  return manifest;
}

export function initTemplate(template, targetDir, { id = null, name = null } = {}) {
  if (!template || !Object.hasOwn(TEMPLATE_DEFAULTS, template)) {
    throw new Error(`Unknown template "${template}". Available: ${Object.keys(TEMPLATE_DEFAULTS).join(', ')}`);
  }
  if (!targetDir) throw new Error('Target directory is required');
  const meta = TEMPLATE_DEFAULTS[template];
  const resolvedId = id ?? meta.id;
  const resolvedName = name ?? meta.name;

  if (RESERVED_DISPLAY_PACK_IDS.has(resolvedId) && (meta.packType === 'displays' || meta.packType === 'models')) {
    throw new Error(`Pack id "${resolvedId}" is reserved`);
  }
  if (meta.packType === 'models' || meta.packType === 'displays') {
    if (!PACK_ID_NO_HYPHEN_RE.test(resolvedId)) {
      throw new Error(`${meta.packType} pack id "${resolvedId}" must match ${PACK_ID_NO_HYPHEN_RE} (no hyphens)`);
    }
  } else if (!MOD_ID_RE.test(resolvedId)) {
    throw new Error(`Mod id "${resolvedId}" must match ${MOD_ID_RE}`);
  }

  const srcDir = join(TEMPLATES_DIR, template);
  const dstDir = resolve(targetDir);
  if (existsSync(dstDir) && readdirSync(dstDir).length > 0) {
    throw new Error(`Target directory "${dstDir}" already exists and is not empty`);
  }

  const vars = {
    id: resolvedId,
    name: resolvedName,
    slug: resolvedId.replace(/-/g, '_'),
  };
  copyTemplateDir(srcDir, dstDir, vars);

  if (meta.kind === 'mod') {
    const ciSrc = join(TEMPLATES_DIR, '.github', 'workflows', 'build-mod.yml');
    if (existsSync(ciSrc)) {
      const ciDir = join(dstDir, '.github', 'workflows');
      mkdirSync(ciDir, { recursive: true });
      cpSync(ciSrc, join(ciDir, 'build-mod.yml'));
    }
  } else {
    updateManifestFiles(dstDir);
  }

  return { dir: dstDir, id: resolvedId, name: resolvedName, kind: meta.kind };
}

function findCommand(candidates) {
  for (const cmd of candidates) {
    try {
      execFileSync(cmd, ['--version'], { stdio: 'ignore' });
      return cmd;
    } catch {
      // Try next candidate.
    }
  }
  return null;
}

function detectToolchains() {
  const mingwBin = process.env.MINGW_BIN || '';
  const winCxx = mingwBin && existsSync(join(mingwBin, process.platform === 'win32' ? 'g++.exe' : 'g++'))
    ? join(mingwBin, process.platform === 'win32' ? 'g++.exe' : 'g++')
    : findCommand(['x86_64-w64-mingw32-g++']);
  const winCc = mingwBin && existsSync(join(mingwBin, process.platform === 'win32' ? 'gcc.exe' : 'gcc'))
    ? join(mingwBin, process.platform === 'win32' ? 'gcc.exe' : 'gcc')
    : findCommand(['x86_64-w64-mingw32-gcc']);

  let linuxCxx = process.env.LINUX_CXX || null;
  let linuxCc = process.env.LINUX_CC || null;
  if (!linuxCxx) {
    if (process.platform === 'linux') {
      linuxCxx = findCommand(['g++']);
      linuxCc = linuxCc || findCommand(['gcc']);
    } else {
      linuxCxx = findCommand(['x86_64-linux-gnu-g++']);
      linuxCc = linuxCc || findCommand(['x86_64-linux-gnu-gcc']);
    }
  }

  const wasiSdk = process.env.WASI_SDK || '';
  const wasiClangName = process.platform === 'win32' ? 'clang++.exe' : 'clang++';
  const wasiCxx = wasiSdk && existsSync(join(wasiSdk, 'bin', wasiClangName))
    ? join(wasiSdk, 'bin', wasiClangName)
    : null;

  return { winCxx, winCc, linuxCxx, linuxCc, wasiCxx };
}

export function buildMod(modDir) {
  const dir = resolve(modDir);
  const manifestPath = join(dir, 'mod.json');
  if (!existsSync(manifestPath)) throw new Error(`${dir}: missing mod.json`);
  const manifest = JSON.parse(readFileSync(manifestPath, 'utf8'));
  const kind = manifest.kind ?? 'mod';

  if (kind === 'assets') {
    updateManifestFiles(dir);
    return { built: [], skipped: ['native (.dll)', 'native_linux (.so)', 'preview (.wasm) — assets pack'], errors: [] };
  }

  const cppFiles = [];
  const cFiles = [];
  for (const scanDir of [dir, join(dir, 'src')]) {
    if (!existsSync(scanDir)) continue;
    for (const entry of readdirSync(scanDir, { withFileTypes: true })) {
      if (!entry.isFile()) continue;
      if (/\.cpp$/i.test(entry.name)) cppFiles.push(join(scanDir, entry.name));
      else if (/\.c$/i.test(entry.name)) cFiles.push(join(scanDir, entry.name));
    }
  }
  if (!cppFiles.length && !cFiles.length) {
    throw new Error(`${dir}: no .c or .cpp source files found`);
  }

  const tc = detectToolchains();
  const both = ['-O2', '-Wall', '-Wextra', '-ffp-contract=off', '-fno-fast-math', `-I${API_DIR}`];
  const cxxFlags = ['-std=c++17', '-fno-exceptions', '-fno-rtti'];
  const built = [];
  const skipped = [];
  const errors = [];
  const tmp = join(tmpdir(), `osm-build-${process.pid}-${Date.now()}`);
  mkdirSync(tmp, { recursive: true });

  try {
    // Windows DLL
    if (manifest.native) {
      if (tc.winCxx) {
        const objs = [];
        let n = 0;
        for (const f of cFiles) {
          const obj = join(tmp, `w${++n}.o`);
          execFileSync(tc.winCc || tc.winCxx, ['-std=c11', ...both, '-c', f, '-o', obj], { stdio: 'inherit' });
          objs.push(obj);
        }
        for (const f of cppFiles) {
          const obj = join(tmp, `w${++n}.o`);
          execFileSync(tc.winCxx, [...cxxFlags, ...both, '-c', f, '-o', obj], { stdio: 'inherit' });
          objs.push(obj);
        }
        execFileSync(
          tc.winCxx,
          ['-shared', '-s', '-static', '-static-libgcc', '-static-libstdc++', '-Wl,--no-insert-timestamp', '-o', join(dir, manifest.native), ...objs],
          { stdio: 'inherit' },
        );
        built.push(manifest.native);
      } else {
        skipped.push(`${manifest.native} (MinGW not found; set MINGW_BIN or install x86_64-w64-mingw32-g++)`);
      }
    }

    // Linux .so
    const soName = manifest.native_linux || `${manifest.id}.so`;
    if (manifest.native_linux !== null) {
      if (tc.linuxCxx) {
        const objs = [];
        let n = 0;
        for (const f of cFiles) {
          const obj = join(tmp, `l${++n}.o`);
          execFileSync(tc.linuxCc || tc.linuxCxx, ['-std=c11', '-fPIC', '-fvisibility=hidden', ...both, '-c', f, '-o', obj], { stdio: 'inherit' });
          objs.push(obj);
        }
        for (const f of cppFiles) {
          const obj = join(tmp, `l${++n}.o`);
          execFileSync(tc.linuxCxx, [...cxxFlags, '-fPIC', '-fvisibility=hidden', ...both, '-c', f, '-o', obj], { stdio: 'inherit' });
          objs.push(obj);
        }
        execFileSync(
          tc.linuxCxx,
          ['-shared', '-fPIC', '-s', '-Wl,--no-undefined', '-o', join(dir, soName), ...objs, '-lm'],
          { stdio: 'inherit' },
        );
        built.push(soName);
      } else {
        skipped.push(`${soName} (Linux GCC not found; set LINUX_CXX or install x86_64-linux-gnu-g++)`);
      }
    }

    // WASI Preview .wasm
    if (manifest.preview) {
      if (tc.wasiCxx) {
        const wasmFlags = ['--target=wasm32-wasip1', ...both];
        const objs = [];
        let n = 0;
        for (const f of [join(API_DIR, 'osm_preview.c'), ...cFiles]) {
          const obj = join(tmp, `p${++n}.wo`);
          execFileSync(tc.wasiCxx, ['-x', 'c', '-std=c11', ...wasmFlags, '-c', f, '-o', obj], { stdio: 'inherit' });
          objs.push(obj);
        }
        for (const f of cppFiles) {
          const obj = join(tmp, `p${++n}.wo`);
          execFileSync(tc.wasiCxx, [...cxxFlags, ...wasmFlags, '-c', f, '-o', obj], { stdio: 'inherit' });
          objs.push(obj);
        }
        execFileSync(
          tc.wasiCxx,
          [
            '--target=wasm32-wasip1',
            '-nostartfiles',
            '-Wl,--no-entry',
            '-Wl,--strip-all',
            '-Wl,-z,stack-size=262144',
            '-Wl,--max-memory=268435456',
            '-o',
            join(dir, manifest.preview),
            ...objs,
          ],
          { stdio: 'inherit' },
        );
        checkWasmBinary(dir, manifest.preview, errors);
        if (!errors.length) built.push(manifest.preview);
      } else {
        skipped.push(`${manifest.preview} (WASI-SDK not found; set WASI_SDK)`);
      }
    }
  } finally {
    rmSync(tmp, { recursive: true, force: true });
  }

  updateManifestFiles(dir);
  return { built, skipped, errors };
}

// ---------------------------------------------------------------- Deterministic ZIP builder

const CRC_TABLE = (() => {
  const table = new Uint32Array(256);
  for (let i = 0; i < 256; i++) {
    let c = i;
    for (let k = 0; k < 8; k++) c = (c & 1) ? (0xedb88320 ^ (c >>> 1)) : (c >>> 1);
    table[i] = c >>> 0;
  }
  return table;
})();

function crc32(buf) {
  let c = 0xffffffff;
  for (let i = 0; i < buf.length; i++) c = CRC_TABLE[(c ^ buf[i]) & 0xff] ^ (c >>> 8);
  return (c ^ 0xffffffff) >>> 0;
}

/** Creates a deterministic ZIP buffer (fixed DOS timestamp 1980-01-01, sorted POSIX paths, deflate when smaller). */
export function buildDeterministicZip(entries) {
  const sorted = [...entries]
    .map((e) => ({ name: e.name.replace(/\\/g, '/').replace(/^\/+/, ''), data: Buffer.from(e.data) }))
    .sort((a, b) => (a.name < b.name ? -1 : a.name > b.name ? 1 : 0));

  const locals = [];
  const centrals = [];
  let offset = 0;
  const dosTime = 0x0000;
  const dosDate = 0x0021; // 1980-01-01

  for (const entry of sorted) {
    const nameBuf = Buffer.from(entry.name, 'utf8');
    const crc = crc32(entry.data);
    const deflated = deflateRawSync(entry.data, { level: 9 });
    const useDeflate = deflated.length < entry.data.length;
    const method = useDeflate ? 8 : 0;
    const payload = useDeflate ? deflated : entry.data;

    const local = Buffer.alloc(30);
    local.writeUInt32LE(0x04034b50, 0);
    local.writeUInt16LE(20, 4); // version needed
    local.writeUInt16LE(0x0800, 6); // UTF-8 flag
    local.writeUInt16LE(method, 8);
    local.writeUInt16LE(dosTime, 10);
    local.writeUInt16LE(dosDate, 12);
    local.writeUInt32LE(crc, 14);
    local.writeUInt32LE(payload.length, 18);
    local.writeUInt32LE(entry.data.length, 22);
    local.writeUInt16LE(nameBuf.length, 26);
    local.writeUInt16LE(0, 28);
    locals.push(local, nameBuf, payload);

    const central = Buffer.alloc(46);
    central.writeUInt32LE(0x02014b50, 0);
    central.writeUInt16LE(20, 4); // version made by
    central.writeUInt16LE(20, 6); // version needed
    central.writeUInt16LE(0x0800, 8); // UTF-8 flag
    central.writeUInt16LE(method, 10);
    central.writeUInt16LE(dosTime, 12);
    central.writeUInt16LE(dosDate, 14);
    central.writeUInt32LE(crc, 16);
    central.writeUInt32LE(payload.length, 20);
    central.writeUInt32LE(entry.data.length, 24);
    central.writeUInt16LE(nameBuf.length, 28);
    central.writeUInt16LE(0, 30); // extra length
    central.writeUInt16LE(0, 32); // comment length
    central.writeUInt16LE(0, 34); // disk number
    central.writeUInt16LE(0, 36); // internal attrs
    central.writeUInt32LE(0, 38); // external attrs
    central.writeUInt32LE(offset, 42);
    centrals.push(central, nameBuf);

    offset += local.length + nameBuf.length + payload.length;
  }

  const centralBuf = Buffer.concat(centrals);
  const eocd = Buffer.alloc(22);
  eocd.writeUInt32LE(0x06054b50, 0);
  eocd.writeUInt16LE(0, 4);
  eocd.writeUInt16LE(0, 6);
  eocd.writeUInt16LE(sorted.length, 8);
  eocd.writeUInt16LE(sorted.length, 10);
  eocd.writeUInt32LE(centralBuf.length, 12);
  eocd.writeUInt32LE(offset, 16);
  eocd.writeUInt16LE(0, 20);

  return Buffer.concat([...locals, centralBuf, eocd]);
}

export function packMod(modDir, { outPath = null } = {}) {
  const dir = resolve(modDir);
  const check = validateMod(dir);
  if (!check.ok) {
    return { ok: false, errors: check.errors, zipPath: null, sha256: null, catalog: null };
  }
  const { manifest } = check;
  const entries = [];
  const prefix = manifest.id;

  const packNames = ['mod.json', ...collectRuntimeFiles(dir)];
  if (existsSync(join(dir, 'mod.sig'))) packNames.push('mod.sig');
  for (const name of packNames) {
    if (IGNORED_DIRS.has(name)) continue;
    const fullPath = join(dir, name);
    if (!existsSync(fullPath)) continue;
    entries.push({ name: `${prefix}/${name}`, data: readFileSync(fullPath) });
  }

  const zipBytes = buildDeterministicZip(entries);
  const dest = outPath
    ? resolve(outPath)
    : join(dirname(dir), `${manifest.id}-${manifest.version}.zip`);
  mkdirSync(dirname(dest), { recursive: true });
  writeFileSync(dest, zipBytes);

  const zipHash = sha256(zipBytes);
  const catalog = {
    id: manifest.id,
    name: manifest.name,
    description: manifest.description,
    version: manifest.version,
    api: manifest.api,
    kind: manifest.kind ?? 'mod',
    ...(manifest.pack_type ? { pack_type: manifest.pack_type } : {}),
    sha256: zipHash,
    size: zipBytes.length,
    url: `https://example.invalid/releases/download/v${manifest.version}/${basename(dest)}`,
  };
  return { ok: true, errors: [], zipPath: dest, sha256: zipHash, size: zipBytes.length, catalog };
}

// ---------------------------------------------------------------- Pure Node glTF 2.0 / GLB converter

const GLTF_TYPE_COUNTS = { SCALAR: 1, VEC2: 2, VEC3: 3, VEC4: 4, MAT4: 16 };
const GLTF_COMPONENT_SIZES = { 5120: 1, 5121: 1, 5122: 2, 5123: 2, 5125: 4, 5126: 4 };
const UTF8_ENCODER = new TextEncoder();

function readGltfContainer(inPath) {
  const raw = readFileSync(inPath);
  const isGlb = raw.length >= 12 && raw.readUInt32LE(0) === 0x46546c67;
  if (isGlb) {
    const version = raw.readUInt32LE(4);
    const totalLen = raw.readUInt32LE(8);
    if (version !== 2) throw new Error(`unsupported GLB version ${version} (expected 2)`);
    if (totalLen > raw.length || totalLen < 12) throw new Error(`truncated GLB file (${raw.length} < ${totalLen})`);
    let ptr = 12;
    let gltf = null;
    let binChunk = null;
    while (ptr < totalLen) {
      if (ptr + 8 > totalLen) throw new Error('truncated GLB chunk header');
      const chunkLen = raw.readUInt32LE(ptr);
      const chunkType = raw.readUInt32LE(ptr + 4);
      ptr += 8;
      if (ptr + chunkLen > totalLen) throw new Error('truncated GLB chunk payload');
      const chunkData = raw.subarray(ptr, ptr + chunkLen);
      ptr += chunkLen;
      if (chunkType === 0x4e4f534a) {
        const jsonText = chunkData.toString('utf8').replace(/[\s\0]+$/, '');
        gltf = JSON.parse(jsonText);
      } else if (chunkType === 0x004e4942) {
        binChunk = Buffer.from(chunkData);
      }
    }
    if (!gltf) throw new Error('GLB is missing JSON chunk');
    const buffers = (gltf.buffers ?? []).map((b, i) => {
      if (b.uri) return resolveGltfBufferUri(b.uri, dirname(inPath));
      if (i === 0 && binChunk) return binChunk;
      throw new Error(`GLB buffer[${i}] has no BIN chunk or uri`);
    });
    return { gltf, buffers };
  }

  const gltf = JSON.parse(raw.toString('utf8'));
  if (!String(gltf?.asset?.version ?? '').startsWith('2.')) {
    throw new Error(`unsupported glTF asset.version "${gltf?.asset?.version}" (expected 2.x)`);
  }
  const baseDir = dirname(inPath);
  const buffers = (gltf.buffers ?? []).map((b, i) => {
    if (!b.uri) throw new Error(`glTF buffer[${i}] is missing uri`);
    return resolveGltfBufferUri(b.uri, baseDir);
  });
  return { gltf, buffers };
}

function resolveGltfBufferUri(uri, baseDir) {
  if (uri.startsWith('data:')) {
    const comma = uri.indexOf(',');
    if (comma < 0) throw new Error('invalid data URI in glTF buffer');
    const meta = uri.slice(5, comma);
    const payload = uri.slice(comma + 1);
    if (!meta.includes(';base64')) {
      throw new Error('non-base64 data URI in glTF buffer is unsupported');
    }
    return Buffer.from(payload, 'base64');
  }
  const resolved = resolve(baseDir, decodeURIComponent(uri));
  const rel = relative(baseDir, resolved);
  if (rel.startsWith('..') || isAbsolute(rel)) {
    throw new Error(`glTF buffer uri "${uri}" escapes source directory`);
  }
  return readFileSync(resolved);
}

function readGltfComponent(buf, off, componentType, normalized) {
  switch (componentType) {
    case 5120: {
      const v = buf.readInt8(off);
      return normalized ? Math.max(v / 127, -1) : v;
    }
    case 5121: {
      const v = buf.readUInt8(off);
      return normalized ? v / 255 : v;
    }
    case 5122: {
      const v = buf.readInt16LE(off);
      return normalized ? Math.max(v / 32767, -1) : v;
    }
    case 5123: {
      const v = buf.readUInt16LE(off);
      return normalized ? v / 65535 : v;
    }
    case 5125:
      return buf.readUInt32LE(off);
    case 5126:
      return buf.readFloatLE(off);
    default:
      throw new Error(`unsupported glTF componentType ${componentType}`);
  }
}

function readAccessor(gltf, buffers, accessorIndex, expectedType = null) {
  const acc = gltf.accessors?.[accessorIndex];
  if (!acc) throw new Error(`missing glTF accessor ${accessorIndex}`);
  if (acc.sparse) throw new Error(`accessor ${accessorIndex}: sparse accessors are not supported`);
  if (acc.bufferView === undefined) throw new Error(`accessor ${accessorIndex}: missing bufferView`);
  if (!Number.isInteger(acc.count) || acc.count < 0) {
    throw new Error(`accessor ${accessorIndex}: invalid count ${acc.count}`);
  }
  if (expectedType !== null && acc.type !== expectedType) {
    throw new Error(`accessor ${accessorIndex}: expected type ${expectedType}, got ${acc.type}`);
  }
  const view = gltf.bufferViews?.[acc.bufferView];
  if (!view) throw new Error(`accessor ${accessorIndex}: missing bufferView ${acc.bufferView}`);
  const buf = buffers[view.buffer];
  if (!buf) throw new Error(`bufferView ${acc.bufferView}: missing buffer ${view.buffer}`);
  const numComp = GLTF_TYPE_COUNTS[acc.type];
  const compSize = GLTF_COMPONENT_SIZES[acc.componentType];
  if (!numComp || !compSize) {
    throw new Error(`accessor ${accessorIndex}: unsupported type=${acc.type} componentType=${acc.componentType}`);
  }
  const elemBytes = numComp * compSize;
  const stride = view.byteStride ?? elemBytes;
  if (!Number.isInteger(stride) || stride < elemBytes || stride > 255) {
    throw new Error(`bufferView ${acc.bufferView}: invalid byteStride ${stride} (element size ${elemBytes})`);
  }
  const viewOffset = view.byteOffset ?? 0;
  const viewLength = view.byteLength;
  const accOffset = acc.byteOffset ?? 0;
  if (!Number.isInteger(viewOffset) || viewOffset < 0 || !Number.isInteger(viewLength) || viewLength < 0) {
    throw new Error(`bufferView ${acc.bufferView}: invalid offset/length`);
  }
  if (!Number.isInteger(accOffset) || accOffset < 0) {
    throw new Error(`accessor ${accessorIndex}: invalid byteOffset ${accOffset}`);
  }
  const start = viewOffset + accOffset;
  const viewEnd = viewOffset + viewLength;
  if (viewEnd > buf.length) throw new Error(`bufferView ${acc.bufferView} exceeds buffer length`);
  if (start > viewEnd) throw new Error(`accessor ${accessorIndex} exceeds bufferView bounds`);
  if (acc.count > 0 && start + (acc.count - 1) * stride + elemBytes > viewEnd) {
    throw new Error(`accessor ${accessorIndex} exceeds bufferView bounds`);
  }
  const out = new Float32Array(acc.count * numComp);
  const normalized = Boolean(acc.normalized);
  for (let i = 0; i < acc.count; i++) {
    const base = start + i * stride;
    for (let c = 0; c < numComp; c++) {
      out[i * numComp + c] = readGltfComponent(buf, base + c * compSize, acc.componentType, normalized);
    }
  }
  return { data: out, count: acc.count, numComp, type: acc.type };
}

function truncateUtf8(str, maxBytes) {
  let out = '';
  let used = 0;
  for (const ch of str) {
    const n = UTF8_ENCODER.encode(ch).length;
    if (used + n > maxBytes) break;
    out += ch;
    used += n;
  }
  return out;
}

function sanitizeIdentifier(raw, fallback, maxBytes) {
  const base = String(raw || '').trim() || fallback;
  const trimmed = truncateUtf8(base, maxBytes);
  return trimmed || truncateUtf8(fallback, maxBytes);
}

function sanitizeClipFileStem(raw, fallback) {
  const stem = String(raw || '')
    .toLowerCase()
    .replace(/[^a-z0-9_-]+/g, '_')
    .replace(/^_+|_+$/g, '')
    .slice(0, 60);
  return stem || fallback;
}

function normalizeQuat(q) {
  const len = Math.hypot(q[0], q[1], q[2], q[3]);
  if (len <= 1e-12) return [0, 0, 0, 1];
  return [q[0] / len, q[1] / len, q[2] / len, q[3] / len];
}

function slerpQuat(a, b, t) {
  let [ax, ay, az, aw] = normalizeQuat(a);
  let [bx, by, bz, bw] = normalizeQuat(b);
  let dot = ax * bx + ay * by + az * bz + aw * bw;
  if (dot < 0) {
    bx = -bx; by = -by; bz = -bz; bw = -bw;
    dot = -dot;
  }
  if (dot > 0.9995) {
    return normalizeQuat([
      ax + t * (bx - ax),
      ay + t * (by - ay),
      az + t * (bz - az),
      aw + t * (bw - aw),
    ]);
  }
  const theta0 = Math.acos(Math.min(1, Math.max(-1, dot)));
  const theta = theta0 * t;
  const sinTheta = Math.sin(theta);
  const sinTheta0 = Math.sin(theta0);
  const s0 = Math.cos(theta) - (dot * sinTheta) / sinTheta0;
  const s1 = sinTheta / sinTheta0;
  return normalizeQuat([
    s0 * ax + s1 * bx,
    s0 * ay + s1 * by,
    s0 * az + s1 * bz,
    s0 * aw + s1 * bw,
  ]);
}

function trsToMat3x4(t, r, s) {
  const [x, y, z, w] = normalizeQuat(r);
  const [sx, sy, sz] = s;
  const r00 = 1 - 2 * (y * y + z * z);
  const r01 = 2 * (x * y - z * w);
  const r02 = 2 * (x * z + y * w);
  const r10 = 2 * (x * y + z * w);
  const r11 = 1 - 2 * (x * x + z * z);
  const r12 = 2 * (y * z - x * w);
  const r20 = 2 * (x * z - y * w);
  const r21 = 2 * (y * z + x * w);
  const r22 = 1 - 2 * (x * x + y * y);
  return [
    r00 * sx, r01 * sy, r02 * sz, t[0],
    r10 * sx, r11 * sy, r12 * sz, t[1],
    r20 * sx, r21 * sy, r22 * sz, t[2],
  ];
}

function decomposeMat4(m) {
  const pos = [m[12], m[13], m[14]];
  let sx = Math.hypot(m[0], m[1], m[2]);
  const sy = Math.hypot(m[4], m[5], m[6]);
  const sz = Math.hypot(m[8], m[9], m[10]);
  const det = m[0] * (m[5] * m[10] - m[9] * m[6])
    - m[4] * (m[1] * m[10] - m[9] * m[2])
    + m[8] * (m[1] * m[6] - m[5] * m[2]);
  if (det < 0) sx = -sx;
  const isx = Math.abs(sx) > 1e-8 ? 1 / sx : 0;
  const isy = Math.abs(sy) > 1e-8 ? 1 / sy : 0;
  const isz = Math.abs(sz) > 1e-8 ? 1 / sz : 0;
  const r00 = m[0] * isx, r10 = m[1] * isx, r20 = m[2] * isx;
  const r01 = m[4] * isy, r11 = m[5] * isy, r21 = m[6] * isy;
  const r02 = m[8] * isz, r12 = m[9] * isz, r22 = m[10] * isz;
  const trace = r00 + r11 + r22;
  let q;
  if (trace > 0) {
    const s = Math.sqrt(trace + 1.0) * 2;
    q = [(r21 - r12) / s, (r02 - r20) / s, (r10 - r01) / s, 0.25 * s];
  } else if (r00 > r11 && r00 > r22) {
    const s = Math.sqrt(1.0 + r00 - r11 - r22) * 2;
    q = [0.25 * s, (r01 + r10) / s, (r02 + r20) / s, (r21 - r12) / s];
  } else if (r11 > r22) {
    const s = Math.sqrt(1.0 + r11 - r00 - r22) * 2;
    q = [(r01 + r10) / s, 0.25 * s, (r12 + r21) / s, (r02 - r20) / s];
  } else {
    const s = Math.sqrt(1.0 + r22 - r00 - r11) * 2;
    q = [(r02 + r20) / s, (r12 + r21) / s, 0.25 * s, (r10 - r01) / s];
  }
  return { pos, rot: normalizeQuat(q), scale: [sx, sy, sz] };
}

function sampleChannel(channel, t) {
  const { times, values, numComp, interpolation } = channel;
  const n = times.length;
  if (n === 0) return null;
  if (n === 1 || t <= times[0]) {
    const base = interpolation === 'CUBICSPLINE' ? numComp : 0;
    return Array.from(values.subarray(base, base + numComp));
  }
  if (t >= times[n - 1]) {
    const base = interpolation === 'CUBICSPLINE' ? ((n - 1) * 3 + 1) * numComp : (n - 1) * numComp;
    return Array.from(values.subarray(base, base + numComp));
  }
  let lo = 0;
  let hi = n - 1;
  while (hi - lo > 1) {
    const mid = (lo + hi) >> 1;
    if (times[mid] <= t) lo = mid;
    else hi = mid;
  }
  const dt = times[hi] - times[lo];
  const u = dt > 1e-8 ? (t - times[lo]) / dt : 0;
  if (interpolation === 'STEP') {
    return Array.from(values.subarray(lo * numComp, (lo + 1) * numComp));
  }
  if (interpolation === 'CUBICSPLINE') {
    const p0Base = (lo * 3 + 1) * numComp;
    const m0Base = (lo * 3 + 2) * numComp;
    const m1Base = (hi * 3 + 0) * numComp;
    const p1Base = (hi * 3 + 1) * numComp;
    const u2 = u * u;
    const u3 = u2 * u;
    const h00 = 2 * u3 - 3 * u2 + 1;
    const h10 = u3 - 2 * u2 + u;
    const h01 = -2 * u3 + 3 * u2;
    const h11 = u3 - u2;
    const res = new Array(numComp);
    for (let c = 0; c < numComp; c++) {
      res[c] = h00 * values[p0Base + c]
        + h10 * dt * values[m0Base + c]
        + h01 * values[p1Base + c]
        + h11 * dt * values[m1Base + c];
    }
    return channel.path === 'rotation' ? normalizeQuat(res) : res;
  }
  // LINEAR
  const a = values.subarray(lo * numComp, (lo + 1) * numComp);
  const b = values.subarray(hi * numComp, (hi + 1) * numComp);
  if (channel.path === 'rotation') return slerpQuat(a, b, u);
  const res = new Array(numComp);
  for (let c = 0; c < numComp; c++) res[c] = a[c] + u * (b[c] - a[c]);
  return res;
}

function computeFlatNormals(positions, indices) {
  const normals = new Float32Array(positions.length);
  for (let i = 0; i < indices.length; i += 3) {
    const a = indices[i] * 3;
    const b = indices[i + 1] * 3;
    const c = indices[i + 2] * 3;
    const ex1 = positions[b] - positions[a], ey1 = positions[b + 1] - positions[a + 1], ez1 = positions[b + 2] - positions[a + 2];
    const ex2 = positions[c] - positions[a], ey2 = positions[c + 1] - positions[a + 1], ez2 = positions[c + 2] - positions[a + 2];
    const nx = ey1 * ez2 - ez1 * ey2;
    const ny = ez1 * ex2 - ex1 * ez2;
    const nz = ex1 * ey2 - ey1 * ex2;
    for (const v of [a, b, c]) {
      normals[v] += nx;
      normals[v + 1] += ny;
      normals[v + 2] += nz;
    }
  }
  for (let i = 0; i < normals.length; i += 3) {
    const len = Math.hypot(normals[i], normals[i + 1], normals[i + 2]);
    if (len > 1e-8) {
      normals[i] /= len;
      normals[i + 1] /= len;
      normals[i + 2] /= len;
    } else {
      normals[i + 2] = 1;
    }
  }
  return normals;
}

/** Converts a glTF 2.0 .glb or .gltf skeletal asset into an .osmm v2 rig plus .osma animations. */
export function convertGlb(inPath, outPath, { animsDir = null, fps = 30 } = {}) {
  const srcPath = resolve(inPath);
  const dstOsmm = resolve(outPath);
  const dstAnimsDir = animsDir ? resolve(animsDir) : dirname(dstOsmm);
  const { gltf, buffers } = readGltfContainer(srcPath);

  const nodes = gltf.nodes ?? [];
  const skins = gltf.skins ?? [];
  const meshes = gltf.meshes ?? [];
  if (!meshes.length) throw new Error('glTF contains no meshes');
  if (!skins.length) throw new Error('glTF contains no skin (skeletal .osmm v2 requires a skin)');

  // Prefer a node referencing both a mesh and a skin.
  const skinnedNode = nodes.find((n) => n.mesh !== undefined && n.skin !== undefined);
  const meshIndex = skinnedNode ? skinnedNode.mesh : 0;
  const skinIndex = skinnedNode ? skinnedNode.skin : 0;
  const mesh = meshes[meshIndex];
  const skin = skins[skinIndex];
  if (!mesh?.primitives?.length) throw new Error(`glTF mesh[${meshIndex}] has no primitives`);
  if (!skin?.joints?.length) throw new Error(`glTF skin[${skinIndex}] has no joints`);
  if (skin.joints.length > OSMM_LIMITS.maxJoints) {
    throw new Error(`glTF skin has ${skin.joints.length} joints (max ${OSMM_LIMITS.maxJoints})`);
  }

  // Build parent map from node.children and topologically sort joints so parentIndex < i.
  const nodeParent = new Map();
  for (let n = 0; n < nodes.length; n++) {
    for (const child of nodes[n].children ?? []) {
      nodeParent.set(child, n);
    }
  }
  const skinJointSet = new Set();
  const skinPosByNode = new Map();
  for (let pos = 0; pos < skin.joints.length; pos++) {
    const nodeIdx = skin.joints[pos];
    if (!Number.isInteger(nodeIdx) || nodeIdx < 0 || nodeIdx >= nodes.length) {
      throw new Error(`glTF skin[${skinIndex}].joints[${pos}] = ${nodeIdx} out of range`);
    }
    if (skinJointSet.has(nodeIdx)) {
      throw new Error(`glTF skin[${skinIndex}].joints contains duplicate node index ${nodeIdx}`);
    }
    skinJointSet.add(nodeIdx);
    skinPosByNode.set(nodeIdx, pos);
  }

  const sortedNodes = [];
  const state = new Map(); // 1 = visiting, 2 = done
  const visit = (nodeIdx) => {
    const s = state.get(nodeIdx) ?? 0;
    if (s === 2) return;
    if (s === 1) throw new Error(`glTF skin joint hierarchy contains a cycle at node ${nodeIdx}`);
    state.set(nodeIdx, 1);
    const parentNode = nodeParent.get(nodeIdx);
    if (parentNode !== undefined && skinJointSet.has(parentNode)) visit(parentNode);
    state.set(nodeIdx, 2);
    sortedNodes.push(nodeIdx);
  };
  for (const nodeIdx of skin.joints) visit(nodeIdx);

  const jointCount = sortedNodes.length;
  const nodeToJoint = new Map();
  const oldToNewJoint = new Array(jointCount);
  sortedNodes.forEach((nodeIdx, newIdx) => {
    nodeToJoint.set(nodeIdx, newIdx);
    oldToNewJoint[skinPosByNode.get(nodeIdx)] = newIdx;
  });

  // Inverse bind matrices (glTF column-major MAT4 -> row-major 3x4).
  const ibmAcc = skin.inverseBindMatrices !== undefined
    ? readAccessor(gltf, buffers, skin.inverseBindMatrices, 'MAT4')
    : null;
  if (ibmAcc && ibmAcc.count < skin.joints.length) {
    throw new Error(`inverseBindMatrices count ${ibmAcc.count} < joint count ${skin.joints.length}`);
  }

  const usedJointNames = new Set();
  const joints = sortedNodes.map((nodeIdx, newIdx) => {
    const node = nodes[nodeIdx] ?? {};
    const parentNode = nodeParent.get(nodeIdx);
    const parentIndex = parentNode !== undefined && nodeToJoint.has(parentNode)
      ? nodeToJoint.get(parentNode)
      : -1;
    let name = sanitizeIdentifier(node.name, `joint_${newIdx}`, OSMM_LIMITS.maxJointNameBytes);
    if (usedJointNames.has(name)) {
      const suffix = `_${newIdx}`;
      name = `${truncateUtf8(name, OSMM_LIMITS.maxJointNameBytes - suffix.length)}${suffix}`;
    }
    usedJointNames.add(name);

    const oldIdx = skinPosByNode.get(nodeIdx);
    let invBind = [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0];
    if (ibmAcc) {
      const m = ibmAcc.data.subarray(oldIdx * 16, oldIdx * 16 + 16);
      invBind = [
        m[0], m[4], m[8], m[12],
        m[1], m[5], m[9], m[13],
        m[2], m[6], m[10], m[14],
      ];
    }

    let restPos = [0, 0, 0];
    let restRot = [0, 0, 0, 1];
    let restScale = [1, 1, 1];
    if (Array.isArray(node.matrix) && node.matrix.length === 16) {
      const dec = decomposeMat4(node.matrix);
      restPos = dec.pos;
      restRot = dec.rot;
      restScale = dec.scale;
    } else {
      if (Array.isArray(node.translation) && node.translation.length === 3) restPos = [...node.translation];
      if (Array.isArray(node.rotation) && node.rotation.length === 4) restRot = normalizeQuat(node.rotation);
      if (Array.isArray(node.scale) && node.scale.length === 3) restScale = [...node.scale];
    }
    return { name, parentIndex, invBind, restPos, restRot, restScale };
  });

  // Merge triangle primitives from the selected mesh.
  const posList = [];
  const normList = [];
  const uvList = [];
  const idxList = [];
  const biList = [];
  const bwList = [];
  let hasAllNormals = true;

  for (const prim of mesh.primitives) {
    if (prim.mode !== undefined && prim.mode !== 4) {
      throw new Error(`unsupported primitive mode ${prim.mode} (only TRIANGLES = 4 supported)`);
    }
    const attrs = prim.attributes ?? {};
    if (attrs.POSITION === undefined) throw new Error('primitive is missing POSITION attribute');
    if (attrs.JOINTS_0 === undefined || attrs.WEIGHTS_0 === undefined) {
      throw new Error('primitive is missing JOINTS_0 or WEIGHTS_0 skinning attributes');
    }
    const posAcc = readAccessor(gltf, buffers, attrs.POSITION, 'VEC3');
    if (posAcc.count === 0) throw new Error('primitive POSITION accessor is empty');
    const normAcc = attrs.NORMAL !== undefined ? readAccessor(gltf, buffers, attrs.NORMAL, 'VEC3') : null;
    const uvAcc = attrs.TEXCOORD_0 !== undefined ? readAccessor(gltf, buffers, attrs.TEXCOORD_0, 'VEC2') : null;
    const jAcc = readAccessor(gltf, buffers, attrs.JOINTS_0, 'VEC4');
    const wAcc = readAccessor(gltf, buffers, attrs.WEIGHTS_0, 'VEC4');
    if (normAcc && normAcc.count !== posAcc.count) {
      throw new Error(`NORMAL count ${normAcc.count} != POSITION count ${posAcc.count}`);
    }
    if (uvAcc && uvAcc.count !== posAcc.count) {
      throw new Error(`TEXCOORD_0 count ${uvAcc.count} != POSITION count ${posAcc.count}`);
    }
    if (jAcc.count !== posAcc.count) {
      throw new Error(`JOINTS_0 count ${jAcc.count} != POSITION count ${posAcc.count}`);
    }
    if (wAcc.count !== posAcc.count) {
      throw new Error(`WEIGHTS_0 count ${wAcc.count} != POSITION count ${posAcc.count}`);
    }
    if (!normAcc) hasAllNormals = false;

    const baseVertex = posList.length / 3;
    for (let v = 0; v < posAcc.count; v++) {
      posList.push(posAcc.data[v * 3], posAcc.data[v * 3 + 1], posAcc.data[v * 3 + 2]);
      if (normAcc) {
        normList.push(normAcc.data[v * 3], normAcc.data[v * 3 + 1], normAcc.data[v * 3 + 2]);
      } else {
        normList.push(0, 0, 1);
      }
      if (uvAcc) {
        uvList.push(uvAcc.data[v * 2], uvAcc.data[v * 2 + 1]);
      } else {
        uvList.push(0, 0);
      }

      const rawW = [
        wAcc.data[v * 4],
        wAcc.data[v * 4 + 1],
        wAcc.data[v * 4 + 2],
        wAcc.data[v * 4 + 3],
      ].map((x) => (x < 0 && x >= -1e-5 ? 0 : x));
      const rawJ = [
        Math.round(jAcc.data[v * 4]),
        Math.round(jAcc.data[v * 4 + 1]),
        Math.round(jAcc.data[v * 4 + 2]),
        Math.round(jAcc.data[v * 4 + 3]),
      ];

      const rawSum = rawW[0] + rawW[1] + rawW[2] + rawW[3];
      let normW;
      if (rawSum === 0) {
        normW = [255, 0, 0, 0];
        rawJ[0] = 0;
      } else {
        normW = normalizeWeights4(rawW[0], rawW[1], rawW[2], rawW[3]);
      }
      for (let k = 0; k < 4; k++) {
        const oldJ = rawJ[k];
        if (normW[k] > 0 && (oldJ < 0 || oldJ >= jointCount)) {
          throw new Error(`vertex ${baseVertex + v} JOINTS_0[${k}] = ${oldJ} out of range`);
        }
        const mappedJ = oldJ >= 0 && oldJ < jointCount ? oldToNewJoint[oldJ] : 0;
        biList.push(mappedJ);
        bwList.push(normW[k]);
      }
    }

    if (prim.indices !== undefined) {
      const iAcc = readAccessor(gltf, buffers, prim.indices, 'SCALAR');
      if (iAcc.count === 0 || iAcc.count % 3 !== 0) {
        throw new Error('triangle index count must be positive and divisible by 3');
      }
      for (let i = 0; i < iAcc.count; i++) {
        const localIdx = iAcc.data[i];
        if (!Number.isInteger(localIdx) || localIdx < 0 || localIdx >= posAcc.count) {
          throw new Error(`primitive index[${i}] = ${localIdx} out of range (0..${posAcc.count - 1})`);
        }
        idxList.push(baseVertex + localIdx);
      }
    } else {
      if (posAcc.count % 3 !== 0) throw new Error('non-indexed vertex count must be divisible by 3');
      for (let i = 0; i < posAcc.count; i++) idxList.push(baseVertex + i);
    }
  }

  const positions = new Float32Array(posList);
  const indices = new Uint32Array(idxList);
  const normals = hasAllNormals ? new Float32Array(normList) : computeFlatNormals(positions, indices);
  const uvs = new Float32Array(uvList);

  // Extract animations targeting skin joints -> .osma v1 (joint_mode = 1).
  const clipNames = [];
  const animOutputs = [];
  const usedClipStems = new Set();
  const gltfAnims = gltf.animations ?? [];
  for (let a = 0; a < gltfAnims.length; a++) {
    const anim = gltfAnims[a];
    const channelsByJoint = new Map();
    let maxTime = 0;
    for (const ch of anim.channels ?? []) {
      const targetNode = ch?.target?.node;
      const path = ch?.target?.path;
      if (!nodeToJoint.has(targetNode)) continue;
      if (path !== 'translation' && path !== 'rotation' && path !== 'scale') continue;
      const sampler = anim.samplers?.[ch.sampler];
      if (!sampler) continue;
      const interpolation = sampler.interpolation ?? 'LINEAR';
      if (interpolation !== 'LINEAR' && interpolation !== 'STEP' && interpolation !== 'CUBICSPLINE') {
        throw new Error(`animation[${a}]: unsupported interpolation "${interpolation}"`);
      }
      const inAcc = readAccessor(gltf, buffers, sampler.input, 'SCALAR');
      const expectedOutType = path === 'rotation' ? 'VEC4' : 'VEC3';
      const outAcc = readAccessor(gltf, buffers, sampler.output, expectedOutType);
      if (inAcc.count === 0) continue;
      const expectedOutCount = interpolation === 'CUBICSPLINE' ? inAcc.count * 3 : inAcc.count;
      if (outAcc.count < expectedOutCount) {
        throw new Error(`animation[${a}]: sampler output count ${outAcc.count} < expected ${expectedOutCount}`);
      }
      let prevT = -1;
      for (let k = 0; k < inAcc.count; k++) {
        const tk = inAcc.data[k];
        if (!Number.isFinite(tk) || tk < 0) {
          throw new Error(`animation[${a}]: invalid keyframe timestamp ${tk}`);
        }
        if (k > 0 && tk < prevT) {
          throw new Error(`animation[${a}]: non-monotonic keyframe timestamp ${tk} < ${prevT}`);
        }
        prevT = tk;
      }
      const tEnd = prevT;
      if (tEnd > maxTime) maxTime = tEnd;
      const jIdx = nodeToJoint.get(targetNode);
      if (!channelsByJoint.has(jIdx)) channelsByJoint.set(jIdx, {});
      channelsByJoint.get(jIdx)[path] = {
        path,
        times: inAcc.data,
        values: outAcc.data,
        numComp: outAcc.numComp,
        interpolation,
      };
    }
    if (channelsByJoint.size === 0) continue;

    const jointIndices = [...channelsByJoint.keys()].sort((x, y) => x - y);
    const animJointNames = jointIndices.map((jIdx) => joints[jIdx].name);
    const frames = maxTime > 0 ? Math.max(1, Math.round(maxTime * fps) + 1) : 1;
    if (!Number.isFinite(frames) || frames > OSMA_LIMITS.maxFrames) {
      throw new Error(`animation[${a}]: frame count ${frames} exceeds OSMA limit (${OSMA_LIMITS.maxFrames})`);
    }
    const estBytes = OSMA_LIMITS.headerBytes + jointIndices.length * 32 + frames * jointIndices.length * 48;
    if (estBytes > OSMA_LIMITS.maxFileBytes) {
      throw new Error(`animation[${a}]: estimated size ${estBytes} bytes exceeds 4 MB OSMA limit`);
    }
    const poses = new Float32Array(frames * jointIndices.length * 12);

    let pOut = 0;
    for (let f = 0; f < frames; f++) {
      const t = frames === 1 ? 0 : (f === frames - 1 ? maxTime : Math.min(maxTime, f / fps));
      for (const jIdx of jointIndices) {
        const j = joints[jIdx];
        const chs = channelsByJoint.get(jIdx);
        const pos = chs.translation ? sampleChannel(chs.translation, t) : j.restPos;
        const rot = chs.rotation ? sampleChannel(chs.rotation, t) : j.restRot;
        const scale = chs.scale ? sampleChannel(chs.scale, t) : j.restScale;
        const m = trsToMat3x4(pos, rot, scale);
        for (let k = 0; k < 12; k++) poses[pOut++] = m[k];
      }
    }

    let stem = sanitizeClipFileStem(anim.name, `clip_${a}`);
    if (usedClipStems.has(stem)) stem = `${stem}_${a}`;
    usedClipStems.add(stem);

    const osmaBuf = encodeOsma({ fps, loop: true, jointMode: 1, strideFt: 0, joints: animJointNames, poses });
    const osmaCheck = validateOsma(osmaBuf);
    if (!osmaCheck.ok) throw new Error(`generated animation "${stem}.osma" failed validation: ${osmaCheck.error}`);
    clipNames.push(stem);
    animOutputs.push({ name: `${stem}.osma`, buf: osmaBuf, frames, jointCount: animJointNames.length });
  }

  const osmmBuf = encodeOsmmV2({
    positions,
    normals,
    uvs,
    indices,
    boneIdx: new Uint8Array(biList),
    boneWt: new Uint8Array(bwList),
    joints,
    clips: clipNames,
  });
  const osmmCheck = validateOsmm(osmmBuf);
  if (!osmmCheck.ok) throw new Error(`generated OSMM v2 failed validation: ${osmmCheck.error}`);

  mkdirSync(dirname(dstOsmm), { recursive: true });
  writeFileSync(dstOsmm, osmmBuf);

  const animPaths = [];
  if (animOutputs.length > 0) {
    mkdirSync(dstAnimsDir, { recursive: true });
    for (const anim of animOutputs) {
      const target = join(dstAnimsDir, anim.name);
      writeFileSync(target, anim.buf);
      animPaths.push(target);
    }
  }

  return {
    osmmPath: dstOsmm,
    animPaths,
    clipNames,
    vertexCount: positions.length / 3,
    tris: indices.length / 3,
    jointCount,
  };
}

/** Compiles a JSON animation definition into a validated .osma binary file. */
export function compileAnim(inPath, outPath) {
  const srcPath = resolve(inPath);
  const dstPath = resolve(outPath);
  const clip = JSON.parse(readFileSync(srcPath, 'utf8'));
  const buf = encodeOsma(clip);
  const check = validateOsma(buf);
  if (!check.ok) throw new Error(`compiled OSMA failed validation: ${check.error}`);
  mkdirSync(dirname(dstPath), { recursive: true });
  writeFileSync(dstPath, buf);
  return {
    outPath: dstPath,
    bytes: buf.length,
    frames: check.frames,
    jointCount: check.jointCount,
    jointMode: check.jointMode,
    fps: check.fps,
  };
}

const USAGE = `Usage:
  node tools/osm-sdk.mjs init <template> <target-dir> [--id <id>] [--name <name>]
  node tools/osm-sdk.mjs build <mod-dir>
  node tools/osm-sdk.mjs validate <mod-dir> [--public <hex>] [--strict]
  node tools/osm-sdk.mjs pack <mod-dir> [--out <file.zip>]
  node tools/osm-sdk.mjs convert-glb <in.glb|.gltf> --out <out.osmm> [--anims <dir>]
  node tools/osm-sdk.mjs compile-anim <in.json> --out <out.osma>

Templates: ${Object.keys(TEMPLATE_DEFAULTS).join(', ')}`;

async function main(args) {
  const [cmd, ...rest] = args;
  if (!cmd || cmd === '--help' || cmd === '-h') {
    console.log(USAGE);
    return cmd ? 0 : 1;
  }

  if (cmd === 'init') {
    const opts = parseInitArgs(rest);
    const res = initTemplate(opts.template, opts.targetDir, { id: opts.id, name: opts.name });
    console.log(`Initialized ${opts.template} (${res.id}) in ${res.dir}`);
    return 0;
  }

  if (cmd === 'build') {
    if (rest.length !== 1) throw new Error('build requires <mod-dir>');
    const res = buildMod(rest[0]);
    for (const b of res.built) console.log(`built: ${b}`);
    for (const s of res.skipped) console.log(`skipped: ${s}`);
    if (res.errors.length) {
      for (const e of res.errors) console.error(`ERROR: ${e}`);
      return 1;
    }
    return 0;
  }

  if (cmd === 'validate') {
    let modDir = null;
    let publicHex = null;
    let strict = false;
    for (let i = 0; i < rest.length; i++) {
      if (rest[i] === '--public' && i + 1 < rest.length) publicHex = rest[++i];
      else if (rest[i] === '--strict') strict = true;
      else if (!rest[i].startsWith('--') && !modDir) modDir = rest[i];
      else throw new Error(`Unexpected argument: ${rest[i]}`);
    }
    if (!modDir) throw new Error('validate requires <mod-dir>');
    const res = validateMod(modDir, { publicHex, strict });
    for (const w of res.warnings) console.warn(`WARN: ${w}`);
    if (!res.ok) {
      for (const e of res.errors) console.error(`ERROR: ${e}`);
      return 1;
    }
    console.log(`OK: ${res.manifest.id} v${res.manifest.version}`);
    return 0;
  }

  if (cmd === 'pack') {
    let modDir = null;
    let outPath = null;
    for (let i = 0; i < rest.length; i++) {
      if (rest[i] === '--out' && i + 1 < rest.length) outPath = rest[++i];
      else if (!rest[i].startsWith('--') && !modDir) modDir = rest[i];
      else throw new Error(`Unexpected argument: ${rest[i]}`);
    }
    if (!modDir) throw new Error('pack requires <mod-dir>');
    const res = packMod(modDir, { outPath });
    if (!res.ok) {
      for (const e of res.errors) console.error(`ERROR: ${e}`);
      return 1;
    }
    console.log(`Packed: ${res.zipPath} (${res.size} bytes)`);
    console.log(`SHA-256: ${res.sha256}`);
    console.log('Catalog snippet:');
    console.log(JSON.stringify(res.catalog, null, 2));
    return 0;
  }

  if (cmd === 'convert-glb') {
    let inPath = null;
    let outPath = null;
    let animsDir = null;
    for (let i = 0; i < rest.length; i++) {
      if (rest[i] === '--out' && i + 1 < rest.length) outPath = rest[++i];
      else if (rest[i] === '--anims' && i + 1 < rest.length) animsDir = rest[++i];
      else if (!rest[i].startsWith('--') && !inPath) inPath = rest[i];
      else throw new Error(`Unexpected argument: ${rest[i]}`);
    }
    if (!inPath || !outPath) throw new Error('convert-glb requires <in.glb|.gltf> --out <out.osmm>');
    const res = convertGlb(inPath, outPath, { animsDir });
    console.log(`Converted: ${res.osmmPath} (${res.vertexCount} verts, ${res.tris} tris, ${res.jointCount} joints, ${res.animPaths.length} anims)`);
    return 0;
  }

  if (cmd === 'compile-anim') {
    let inPath = null;
    let outPath = null;
    for (let i = 0; i < rest.length; i++) {
      if (rest[i] === '--out' && i + 1 < rest.length) outPath = rest[++i];
      else if (!rest[i].startsWith('--') && !inPath) inPath = rest[i];
      else throw new Error(`Unexpected argument: ${rest[i]}`);
    }
    if (!inPath || !outPath) throw new Error('compile-anim requires <in.json> --out <out.osma>');
    const res = compileAnim(inPath, outPath);
    console.log(`Compiled: ${res.outPath} (${res.bytes} bytes, ${res.frames} frames, ${res.jointCount} joints, ${res.fps} fps)`);
    return 0;
  }

  console.error(`Unknown command: ${cmd}\n${USAGE}`);
  return 1;
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
  try {
    process.exitCode = await main(process.argv.slice(2));
  } catch (err) {
    console.error(`ERROR: ${err.message}`);
    process.exitCode = 1;
  }
}
