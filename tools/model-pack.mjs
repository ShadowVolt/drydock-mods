// SPDX-License-Identifier: MIT
// One .glb into a model pack that shows it and plays its animations: what osm-sdk.mjs runs for model-pack.
import { copyFileSync, existsSync, mkdirSync, readdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { basename, dirname, join, resolve } from 'node:path';
import { convertGlb } from './convert.mjs';
import { oneForm } from './manifest.mjs';
import { buildMod, PACK_ID_NO_HYPHEN_RE, RESERVED_DISPLAY_PACK_IDS, RIG_ID_RE, validateMod } from './osm-sdk.mjs';
import { decodeOsmm, validateOsmm } from './osmm.mjs';

export const TRIGGERS = ['always', 'pwr', 'ftl', 'alert', 'gear', 'seat', 'dmg'];
const PNG = Buffer.from([0x89, 0x50, 0x4e, 0x47]);

const readJson = (path) => JSON.parse(readFileSync(path, 'utf8'));

/** "open@gear" into an entry of a rig's `clips`. */
export function readClipChoice(text, once = false) {
  const [name, trigger = 'always', ...rest] = text.split('@');
  if (!name || rest.length || !TRIGGERS.includes(trigger)) {
    throw new Error(`"${text}" must be a clip, or a clip and a trigger such as "${name || 'open'}@gear" (${TRIGGERS.join(', ')})`);
  }
  if (trigger === 'always' && !once) return name;
  return { name, ...(trigger === 'always' ? {} : { trigger }), ...(once ? { loop: false } : {}) };
}

const clipNamesOf = (path) => {
  if (!existsSync(path)) return [];
  const bytes = readFileSync(path);
  return validateOsmm(bytes).ok ? decodeOsmm(bytes).clips ?? [] : [];
};

/**
 * Makes the pack, or brings the model into the one that is there: a model of the same name is replaced, and what was written
 * for it in models.json by hand stays. `clips`: entries as in models.json; none leaves what is there, or else the first
 * animation playing all the time.
 */
export function makeModelPack(glb, { out = null, id = null, name = null, rig = null, texture = null, clips = [], convert = {} } = {}) {
  const src = resolve(glb);
  const stem = basename(src).replace(/\.[^.]*$/, '');
  const plain = stem.toLowerCase().replace(/[^a-z0-9]+/g, '_').replace(/^[^a-z]+|_+$/g, '');
  const rigId = rig ?? (plain.slice(0, 32).replace(/_+$/, '') || 'model');
  if (!RIG_ID_RE.test(rigId)) throw new Error(`model name "${rigId}" must be small letters, digits and _, a letter first, up to 32`);

  const wanted = id ?? plain.replace(/_/g, '').slice(0, 40);
  const dir = resolve(out ?? join(dirname(src), wanted || 'mymodel'));
  const manifestPath = join(dir, 'mod.json');
  const modelsPath = join(dir, 'models.json');
  const isThere = existsSync(manifestPath);
  if (!isThere && existsSync(dir) && readdirSync(dir).length) throw new Error(`${dir} isn't empty and holds no pack`);
  const manifest = isThere ? readJson(manifestPath) : {
    id: wanted.length > 1 ? wanted : 'mymodel',
    name: name ?? stem,
    description: 'Models made with Blender.',
    version: '1.0.0',
    api: [1, 3],
    kind: 'assets',
    pack_type: 'models',
    displays: [],
    uses: [],
    native: null,
    preview: null,
    options: [],
    mixins: [],
    files: {},
  };
  if (manifest.pack_type !== 'models') throw new Error(`${dir} holds another kind of mod`);
  if (id) manifest.id = id;
  if (!PACK_ID_NO_HYPHEN_RE.test(manifest.id) || RESERVED_DISPLAY_PACK_IDS.has(manifest.id)) {
    throw new Error(`pack id "${manifest.id}" must be 2 to 40 small letters and digits, a letter first`);
  }
  const models = existsSync(modelsPath) ? readJson(modelsPath) : { rigs: [] };

  const mesh = `${rigId}.osmm`;
  const before = clipNamesOf(join(dir, mesh));
  const res = convertGlb(src, join(dir, mesh), convert);
  for (const old of before) if (!res.clipNames.includes(old)) rmSync(join(dir, `${old}.osma`), { force: true });

  const notes = [...res.notes];
  const pictureName = `${rigId}.png`;
  const picture = texture ? readFileSync(resolve(texture)) : res.picture;
  if (picture?.subarray(0, 4).equals(PNG)) writeFileSync(join(dir, pictureName), picture);
  else if (picture) notes.push('The picture is no .png. Save it as one in Blender (Image > Save As) and export again, or give it with --texture.');

  let own = models.rigs.find((r) => r.id === rigId);
  if (!own) {
    own = { id: rigId, name: name ?? stem, nodes: [] };
    models.rigs.push(own);
  } else if (name) {
    own.name = name;
  }
  let node = own.nodes.find((n) => n.mesh === mesh);
  if (!node) {
    node = { name: rigId, mesh };
    own.nodes.push(node);
  }
  if (!node.texture && existsSync(join(dir, pictureName))) node.texture = pictureName;
  if (clips.length) {
    if (res.version !== 2) throw new Error(`${basename(src)} has no bones, so it has no clips to play`);
    for (const c of clips) {
      const clip = typeof c === 'string' ? c : c.name;
      // A clip that had to make way for another model's is found by the name it has in Blender.
      const file = [clip, `${rigId}_${clip}`].find((n) => res.clipNames.includes(n));
      if (!file) throw new Error(`there is no clip "${clip}" in ${basename(src)}; it has ${res.clipNames.join(', ') || 'none'}`);
      if (typeof c !== 'string') c.name = file;
    }
    own.clips = clips.map((c) => (typeof c === 'string' ? [c, `${rigId}_${c}`].find((n) => res.clipNames.includes(n)) : c));
  }
  if (own.clips) {
    const gone = own.clips.filter((c) => !existsSync(join(dir, `${typeof c === 'string' ? c : c.name}.osma`)));
    if (gone.length) throw new Error(`models.json plays "${gone[0].name ?? gone[0]}", which ${basename(src)} no longer has; choose again with --clip`);
  }

  writeFileSync(modelsPath, `${JSON.stringify(models, null, 2)}\n`);
  writeFileSync(manifestPath, oneForm(manifest));
  buildMod(dir);
  const check = validateMod(dir);
  return {
    dir,
    id: manifest.id,
    rigId,
    tag: `#osm1-model-${manifest.id}-${rigId}`,
    plays: res.version === 2 ? own.clips ?? res.clipNames.slice(0, 1) : [],
    clipNames: res.clipNames,
    sizeFt: res.sizeFt,
    tris: res.tris,
    jointCount: res.jointCount,
    notes,
    errors: check.errors,
  };
}

const clipText = (c) => (typeof c === 'string' ? c : `${c.name}${c.loop === false ? ' once' : ''}${c.trigger ? ` (${c.trigger})` : ''}`);

export function describeModelPack(res) {
  return [
    `Pack: ${res.dir}`,
    `Model: ${res.rigId}, ${res.sizeFt.map((v) => v.toFixed(2)).join(' x ')} ft (X right, Y forward, Z up), ${res.tris} triangles${res.jointCount ? `, ${res.jointCount} bones` : ''}`,
    ...(res.jointCount ? [`Clips: ${res.clipNames.join(', ') || 'none'}`, `Plays: ${res.plays.map(clipText).join(', ') || 'nothing'}`] : []),
    `Tag: ${res.tag}`,
    ...res.notes.map((n) => `NOTE: ${n}`),
  ];
}
