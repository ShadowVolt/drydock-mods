// SPDX-License-Identifier: MIT
// Checks a mod.json against api/manifest.schema.json (API 1.3), and puts it into its canonical signing form.
import { readFileSync } from 'node:fs';

const schema = JSON.parse(readFileSync(new URL('../api/manifest.schema.json', import.meta.url), 'utf8'));

export const RESERVED_DISPLAY_PACK_IDS = new Set(['anim', 'light', 'model', 'x', 'sys']);
export const MODEL_PACK_ID_RE = /^[a-z][a-z0-9]{1,39}$/;
export const TAG_ID_RE = /^[a-z][a-z0-9]{1,15}$/;

/** Enforces the strict flat folder rule (no path separators, traversal segments, or NUL bytes). */
export function isFlatFilename(name) {
  return (
    typeof name === 'string' &&
    name.length > 0 &&
    !name.includes('/') &&
    !name.includes('\\') &&
    !name.includes('..') &&
    !name.includes('\0') &&
    !/^[a-zA-Z]:/.test(name) &&
    name !== '.'
  );
}

const isObject = (v) => typeof v === 'object' && v !== null && !Array.isArray(v);
const kinds = {
  object: isObject,
  array: Array.isArray,
  string: (v) => typeof v === 'string',
  boolean: (v) => typeof v === 'boolean',
  number: (v) => typeof v === 'number' && Number.isFinite(v),
  integer: Number.isInteger,
  null: (v) => v === null,
};
const letters = (text) => [...text].length;

function look(rule, value, where, wrong) {
  if (rule === false) return void wrong.push(`${where} isn't known`);
  if (rule.$ref) look(rule.$ref.split('/').slice(1).reduce((at, key) => at[key], schema), value, where, wrong);
  if (rule.anyOf) {
    const tries = rule.anyOf.map((r) => {
      const found = [];
      look(r, value, where, found);
      return found;
    });
    if (!tries.some((t) => !t.length)) wrong.push(...tries[0]);
    return;
  }
  if (rule.oneOf) {
    const tries = rule.oneOf.map((r) => {
      const found = [];
      look(r, value, where, found);
      return found;
    });
    const passing = tries.filter((t) => !t.length).length;
    if (passing === 0) wrong.push(...tries[0]);
    else if (passing > 1) wrong.push(`${where} matches more than one rule`);
    return;
  }
  if (rule.const !== undefined && JSON.stringify(value) !== JSON.stringify(rule.const)) {
    wrong.push(`${where} must be ${JSON.stringify(rule.const)}`);
  }
  if (rule.not !== undefined) {
    const probe = [];
    look(rule.not, value, where, probe);
    if (!probe.length) wrong.push(`${where} isn't allowed`);
  }
  if (rule.type) {
    const types = Array.isArray(rule.type) ? rule.type : [rule.type];
    if (!types.some((t) => kinds[t]?.(value))) {
      return void wrong.push(`${where} isn't ${types.length === 1 && types[0] === 'null' ? 'null' : `of the type ${types.join('|')}`}`);
    }
  }
  if (rule.enum && !rule.enum.includes(value)) wrong.push(`${where} isn't one of ${rule.enum.join(', ')}`);
  if (typeof value === 'string') {
    if (letters(value) < (rule.minLength ?? 0)) wrong.push(`${where} is empty`);
    if (letters(value) > (rule.maxLength ?? Infinity)) wrong.push(`${where} is longer than ${rule.maxLength}`);
    if (rule.pattern && !new RegExp(rule.pattern, 'u').test(value)) wrong.push(`${where} isn't of the right form`);
  } else if (typeof value === 'number') {
    if (value < (rule.minimum ?? -Infinity) || value > (rule.maximum ?? Infinity)) wrong.push(`${where} isn't from ${rule.minimum} to ${rule.maximum}`);
    if (rule.exclusiveMinimum !== undefined && value <= rule.exclusiveMinimum) wrong.push(`${where} must be greater than ${rule.exclusiveMinimum}`);
  } else if (Array.isArray(value)) {
    if (value.length < (rule.minItems ?? 0)) wrong.push(`${where} has fewer than ${rule.minItems}`);
    if (value.length > (rule.maxItems ?? Infinity)) wrong.push(`${where} has more than ${rule.maxItems}`);
    if (rule.uniqueItems && new Set(value.map((v) => JSON.stringify(v))).size !== value.length) wrong.push(`${where} has something twice`);
    if (rule.contains && Array.isArray(value) && !value.some((v) => { const probe = []; look(rule.contains, v, where, probe); return !probe.length; })) {
      wrong.push(`${where} doesn't contain a matching item`);
    }
    value.forEach((v, i) => {
      const own = rule.prefixItems?.[i] ?? rule.items;
      if (own !== undefined) look(own, v, `${where}[${i}]`, wrong);
    });
  } else if (isObject(value)) {
    const name = (key) => (where ? `${where}.${key}` : key);
    for (const key of rule.required ?? []) if (!Object.hasOwn(value, key)) wrong.push(`${name(key)} is missing`);
    if (Object.keys(value).length > (rule.maxProperties ?? Infinity)) wrong.push(`${where} has more than ${rule.maxProperties}`);
    for (const [key, v] of Object.entries(value)) {
      if (rule.propertyNames) look(rule.propertyNames, key, `the name ${name(key)}`, wrong);
      const own = rule.properties && Object.hasOwn(rule.properties, key) ? rule.properties[key] : rule.additionalProperties;
      if (own !== undefined) look(own, v, name(key), wrong);
    }
  }
  if (rule.if) {
    const probe = [];
    look(rule.if, value, where, probe);
    if (!probe.length && rule.then) look(rule.then, value, where, wrong);
    else if (probe.length && rule.else) look(rule.else, value, where, wrong);
  }
  if (rule.allOf) {
    for (const sub of rule.allOf) look(sub, value, where, wrong);
  }
}

/** What is wrong with a mod.json, a line each; none when it is right. */
export function wrongIn(manifest) {
  const wrong = [];
  look(schema, manifest, '', wrong);
  if (wrong.length) return wrong;
  const twice = (all, what) => {
    const seen = new Set();
    for (const one of all) seen.has(one) ? wrong.push(`${what} ${one} is there twice`) : seen.add(one);
  };
  twice(manifest.displays.map((d) => d.kind), 'the display');
  twice(manifest.options.map((o) => o.id), 'the option');
  twice(manifest.mixins.map((m) => m.function), 'the mixin in');
  for (const o of manifest.options) {
    if (Array.isArray(o.choices)) {
      twice(o.choices.map((c) => c.value), `${o.id}: the choice`);
      if (!o.choices.some((c) => c.value === o.default)) wrong.push(`options: the default of ${o.id} isn't one of its choices`);
    }
  }
  if (manifest.mixins.length && !manifest.uses.includes('mixins')) wrong.push('mixins: "mixins" isn\'t in uses');

  // API 1.1-1.3: kind, pack_type (voice/klaxon/models/displays/npc), default_enabled, runtime_hidden, native_linux, reserved IDs.
  const kind = manifest.kind ?? 'mod';
  if (kind === 'assets') {
    if (manifest.native !== null) wrong.push('assets pack must set native to null');
    if (manifest.native_linux !== undefined && manifest.native_linux !== null) wrong.push('assets pack must omit native_linux or set it to null');
    if (manifest.preview !== null) wrong.push('assets pack must set preview to null');
    if (manifest.wasm !== undefined && manifest.wasm !== null) wrong.push('assets pack must omit wasm or set it to null');
    if (manifest.uses.length > 0) wrong.push('assets pack must have empty uses');
  } else if (manifest.uses.includes('mixins')) {
    if (manifest.native === null && !manifest.native_linux) wrong.push('mixin mod must specify native or native_linux');
  } else {
    if (manifest.native === null && !manifest.native_linux && !manifest.wasm && manifest.preview === null) {
      wrong.push('mod must specify native, native_linux, wasm, or preview');
    }
  }
  if ((manifest.pack_type === 'models' || manifest.pack_type === 'displays') && !MODEL_PACK_ID_RE.test(manifest.id)) {
    wrong.push(`${manifest.pack_type} pack id "${manifest.id}" must not contain hyphens`);
  }
  for (const field of ['native', 'native_linux', 'preview', 'wasm']) {
    if (typeof manifest[field] === 'string' && !isFlatFilename(manifest[field])) {
      wrong.push(`${field} "${manifest[field]}" must be a flat filename with no path separators`);
    }
  }
  for (const name of Object.keys(manifest.files ?? {})) {
    if (!isFlatFilename(name)) {
      wrong.push(`files.${name}: must be a flat filename with no path separators`);
    }
  }
  if (RESERVED_DISPLAY_PACK_IDS.has(manifest.id)) {
    wrong.push(`id "${manifest.id}" is reserved and cannot be used as a mod or pack id`);
  }
  if (manifest.tag_id !== undefined) {
    if (!TAG_ID_RE.test(manifest.tag_id)) wrong.push(`tag_id "${manifest.tag_id}" must match ${TAG_ID_RE}`);
    if (RESERVED_DISPLAY_PACK_IDS.has(manifest.tag_id)) wrong.push(`tag_id "${manifest.tag_id}" is reserved`);
  }
  return wrong;
}

const byName = (a, b) => (a < b ? -1 : a > b ? 1 : 0);
const inOrder = (value, rule) => {
  if (rule?.$ref) return inOrder(value, rule.$ref.split('/').slice(1).reduce((at, key) => at[key], schema));
  if (Array.isArray(value)) return value.map((v) => inOrder(v, rule?.items));
  if (!isObject(value)) return value;
  const known = Object.keys(rule?.properties ?? {}).filter((key) => Object.hasOwn(value, key));
  const others = Object.keys(value).filter((key) => !known.includes(key)).sort(byName);
  return Object.fromEntries([...known, ...others].map((key) => [key, inOrder(value[key], rule?.properties?.[key])]));
};

/** mod.json as it is signed: the fields in the order of manifest.schema.json, `files` by name, two spaces, LF, a line end at the end. */
export function oneForm(manifest) {
  return `${JSON.stringify(inOrder(manifest, schema), null, 2)}\n`;
}
