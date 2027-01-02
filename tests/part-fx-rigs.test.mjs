// SPDX-License-Identifier: MIT
// From a .glb of Blender through osm-sdk.mjs model-pack to what Part Effects asks of the game: the poses against what Blender
// says of them, clips that play once, triggers and fades, several models in one pack, and files that are broken.
// Needs a g++ (MINGW_BIN, or g++ in the path); without one the tests that play are skipped.
import assert from 'node:assert/strict';
import { execFileSync, spawnSync } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import test from 'node:test';
import { fileURLToPath } from 'node:url';
import { decodeOsma } from '../tools/osma.mjs';
import { decodeOsmm, encodeOsmmV1 } from '../tools/osmm.mjs';

const ROOT = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');
const SDK_CLI = path.join(ROOT, 'tools', 'osm-sdk.mjs');
const BLENDER = path.join(ROOT, 'tests', 'fixtures', 'blender');
const expected = JSON.parse(fs.readFileSync(path.join(BLENDER, 'expected.json'), 'utf8'));
const FEET = 1 / 0.3048;

const temp = fs.mkdtempSync(path.join(os.tmpdir(), 'part-fx-rigs-'));
test.after(() => fs.rmSync(temp, { recursive: true, force: true }));

const exe = path.join(temp, 'part_fx.exe');
const compiler = [process.env.MINGW_BIN && path.join(process.env.MINGW_BIN, 'g++'), 'g++', 'C:/Tools/msys2/mingw64/bin/g++']
  .filter(Boolean).find((c) => spawnSync(c, ['--version']).status === 0);
const env = { ...process.env, PATH: `${compiler ? path.dirname(compiler) : ''}${path.delimiter}${process.env.PATH}` };
if (compiler) {
  execFileSync(compiler, ['-std=c++17', '-O1', '-Wall', '-Wextra', '-Werror', '-ffp-contract=off', '-DPART_FX_TEST', `-I${path.join(ROOT, 'api')}`,
    path.join(ROOT, 'kit/part-fx/part_fx.cpp'), path.join(ROOT, 'kit/part-fx/test_part_fx.cpp'), '-o', exe], { env, stdio: 'pipe' });
}
const needsCompiler = { skip: compiler ? false : 'no g++' };

const cli = (...args) => execFileSync(process.execPath, [SDK_CLI, ...args], { encoding: 'utf8', stdio: 'pipe' });
const cliError = (...args) => {
  const r = spawnSync(process.execPath, [SDK_CLI, ...args], { encoding: 'utf8' });
  assert.notEqual(r.status, 0, `should have failed: ${args.join(' ')}`);
  return r.stderr;
};
let packs = 0;
function newPack(...args) {
  const folder = path.join(temp, `packs${packs++}`);
  const dir = path.join(folder, 'crane');
  const add = (...more) => cli('model-pack', path.join(BLENDER, 'rig.glb'), '--out', dir, '--fps', '24', ...more);
  add('--id', 'crane', ...args);
  return { folder, dir, add };
}
const setRig = (dir, change) => {
  const file = path.join(dir, 'models.json');
  const models = JSON.parse(fs.readFileSync(file, 'utf8'));
  change(models.rigs[0], models);
  fs.writeFileSync(file, JSON.stringify(models));
};
const play = (folder, tag, ...words) => execFileSync(exe, [folder, tag, ...words], { encoding: 'utf8', env })
  .trim().split(/\r?\n/).filter(Boolean).map((line) => JSON.parse(line));

// ---- The host's side, after the formulas of docs/osmm-and-osma.md.
const mul = (a, b) => Array.from({ length: 12 }, (_, i) => {
  const r = i - (i % 4);
  const c = i % 4;
  return a[r] * b[c] + a[r + 1] * b[4 + c] + a[r + 2] * b[8 + c] + (c === 3 ? a[r + 3] : 0);
});
const place = (m, p) => [0, 4, 8].map((r) => m[r] * p[0] + m[r + 1] * p[1] + m[r + 2] * p[2] + m[r + 3]);
const mix = (a, b, t) => a.map((v, i) => v + (b[i] - v) * t);
function restOf({ restPos: t, restRot: [x, y, z, w], restScale: s }) {
  return [
    (1 - 2 * (y * y + z * z)) * s[0], 2 * (x * y - w * z) * s[1], 2 * (x * z + w * y) * s[2], t[0],
    2 * (x * y + w * z) * s[0], (1 - 2 * (x * x + z * z)) * s[1], 2 * (y * z - w * x) * s[2], t[1],
    2 * (x * z - w * y) * s[0], 2 * (y * z + w * x) * s[1], (1 - 2 * (x * x + y * y)) * s[2], t[2],
  ];
}
function jointPose(joint, clip, phase) {
  const j = clip ? clip.joints.indexOf(joint.name) : -1;
  if (j < 0) return restOf(joint);
  const at = (f) => [...clip.poses.subarray((f * clip.jointCount + j) * 12, (f * clip.jointCount + j + 1) * 12)];
  const pos = clip.loop ? (phase % 1) * clip.frames : Math.min(1, phase) * (clip.frames - 1);
  const f = Math.floor(pos + 1e-6);
  return mix(at(f % clip.frames), at(clip.loop ? (f + 1) % clip.frames : Math.min(f + 1, clip.frames - 1)), Math.max(0, pos - f));
}
function pointsOf(shown, n, folder) {
  const actor = shown.actors[n];
  const file = (name) => fs.readFileSync(path.join(folder, name));
  const mesh = decodeOsmm(file(shown.archetypes[actor.archetype - 1].split(' ')[0]));
  const clipOf = (handle) => (handle ? decodeOsma(file(shown.clips[handle - 1])) : null);
  const [a, b] = [clipOf(actor.a), clipOf(actor.b)];
  const world = [];
  const skin = mesh.joints.map((joint, j) => {
    const local = mix(jointPose(joint, a, actor.phaseA), jointPose(joint, b, actor.phaseB), actor.blend);
    world[j] = joint.parentIndex < 0 ? local : mul(world[joint.parentIndex], local);
    return mul(world[j], joint.invBind);
  });
  return Array.from({ length: mesh.positions.length / 3 }, (_, v) => {
    const p = [0, 0, 0];
    for (let k = 0; k < 4; k++) {
      const w = mesh.boneWt[v * 4 + k] / 255;
      place(skin[mesh.boneIdx[v * 4 + k]], [...mesh.positions.subarray(v * 3, v * 3 + 3)]).forEach((x, i) => { p[i] += w * x; });
    }
    return place(actor.xform, p);
  });
}
/** Every vertex Blender shows is one of the model's, and the other way round. */
function assertSamePoints(got, meters, label) {
  const want = meters.map((p) => p.map((v) => v * FEET));
  const far = (from, to) => Math.max(...from.map((p) => Math.min(...to.map((q) => Math.hypot(p[0] - q[0], p[1] - q[1], p[2] - q[2])))));
  const off = Math.max(far(want, got), far(got, want));
  assert.ok(off < 0.02, `${label}: ${off.toFixed(4)} ft off`);
}
const farthestStep = (a, b) => Math.max(...a.map((p, i) => Math.hypot(...p.map((v, k) => v - b[i][k]))));
const LENGTH = 24 / 24; // of "swing" from its first pose to its last, in seconds

test('a rig from Blender moves in Part Effects as in Blender, at several times', needsCompiler, () => {
  const { folder } = newPack();
  const tag = '#osm1-model-crane-rig';
  const clip = decodeOsma(fs.readFileSync(path.join(folder, 'crane', 'swing.osma')));
  const [first] = play(folder, tag, 'to=0.5', 'show');
  const begun = 0.5 - (first.actors[0].phaseA * clip.frames) / 24;
  assert.ok(begun < 0.1, `begins after ${begun} s`);
  const round = (clip.loop ? clip.frames : clip.frames - 1) / clip.fps;
  const frames = [1, 7, 13, 25];
  const shown = play(folder, tag, ...frames.flatMap((f) => [`to=${begun + round + (f - 1) / clip.fps}`, 'show']));
  frames.forEach((f, i) => assertSamePoints(pointsOf(shown[i], 0, folder), expected.rig.frames[f], `frame ${f}`));
  assert.ok(shown.every((s) => s.hidden && s.pace === 60 && s.log.length === 1), 'the part gives way, and nothing is complained about');
});

test('a clip that plays once holds its end, and runs back when its trigger goes off', needsCompiler, () => {
  const { folder } = newPack('--once', 'swing@gear');
  const shown = play(folder, '#osm1-model-crane-rig', 'to=1', 'show', 'gear=1', 'to=1.5', 'show', 'to=2.5', 'show', 'to=9', 'show',
    'gear=0', 'to=9.5', 'show', 'to=11', 'show');
  const points = shown.map((s) => pointsOf(s, 0, folder));
  assertSamePoints(points[0], expected.rig.frames[1], 'before');
  assertSamePoints(points[2], expected.rig.frames[25], 'at its end');
  assertSamePoints(points[3], expected.rig.frames[25], 'long after');
  assertSamePoints(points[5], expected.rig.frames[1], 'back at its start');
  assert.ok(farthestStep(points[1], points[0]) > 0.1 && farthestStep(points[4], points[3]) > 0.1, 'on its way');
  assert.deepEqual(shown.map((s) => s.pace), [10, 60, 10, 10, 60, 10], 'asks for pictures only while it moves');

  const [seen] = play(folder, '#osm1-model-crane-rig', 'gear=1', 'to=0.1', 'show');
  assertSamePoints(pointsOf(seen, 0, folder), expected.rig.frames[25], 'out from the first when the gear is out already');
});

test('a trigger fades from clip to clip without a jump, and back', needsCompiler, () => {
  const { folder, dir } = newPack();
  const clip = decodeOsma(fs.readFileSync(path.join(dir, 'swing.osma')));
  const pose = path.join(temp, 'pose.json');
  // A second clip for the same bones: the pose of frame 13, held.
  fs.writeFileSync(pose, JSON.stringify({ fps: 24, jointMode: 1, joints: clip.joints,
    poses: [clip.joints.map((_, j) => [...clip.poses.subarray((12 * clip.jointCount + j) * 12, (12 * clip.jointCount + j + 1) * 12)])] }));
  cli('compile-anim', pose, '--out', path.join(dir, 'held.osma'));
  setRig(dir, (rig) => { rig.clips = ['swing', { name: 'held', trigger: 'alert', speed: 2 }]; });
  assert.match(cli('build', dir) + cli('validate', dir), /OK/);
  const steps = (from, n) => Array.from({ length: n }, (_, i) => [`to=${from + i / 120}`, 'show']).flat();
  const shown = play(folder, '#osm1-model-crane-rig', 'to=0.5', 'alert=2', ...steps(0.5, 50), 'alert=0', ...steps(0.5 + 50 / 120, 50));
  const points = shown.map((s) => pointsOf(s, 0, folder));
  const ordinary = farthestStep(points[98], points[99]);
  for (let i = 1; i < points.length; i++) {
    assert.ok(farthestStep(points[i - 1], points[i]) < 0.12 + 2 * ordinary, `no jump at draw ${i}: ${farthestStep(points[i - 1], points[i])}`);
  }
  assert.ok(shown[10].actors[0].blend > 0 && shown[10].actors[0].blend < 1, 'fading');
  assertSamePoints(points[49], expected.rig.frames[13], 'after the fade');
  const swing = shown[99].clips.indexOf('crane/swing.osma') + 1;
  assert.equal(shown[99].actors[0].b, swing, 'back to the first clip');
});

test('the switch of a whole model and the motion of a node go with its clips', needsCompiler, () => {
  const { folder, dir } = newPack();
  setRig(dir, (rig) => Object.assign(rig.nodes[0], { emissive: 0.5, double_sided: true, offset: [1, 2, 3], motion: { kind: 'bob', axis: 'z', range: 2, speed: 0.5 } }));
  const [off, on] = play(folder, '#osm1-model-crane-rig-tpwr', 'on=0', 'to=1', 'show', 'on=1', 'to=1.4', 'show');
  assert.deepEqual([off.actors[0].phaseA, off.actors[0].phaseB, off.actors[0].xform[11]], [0, 0, 3], 'stands at the clip\'s start');
  assert.ok(on.actors[0].phaseB > 0.2 && on.actors[0].xform[11] > 3.2, 'moves and plays');
  assert.deepEqual([on.actors[0].xform[3], on.actors[0].xform[7]], [1, 2]);
  assert.equal(on.actors[0].flags, 128 | 256);
  assert.equal(on.actors[0].light, 0.5);
});

test('several models of one pack keep their own clips', needsCompiler, () => {
  const { folder, dir, add } = newPack();
  assert.match(add('--model', 'second', '--clip', 'swing@pwr'), /Clips: second_swing\nPlays: second_swing \(pwr\)/);
  add('--model', 'second');
  assert.deepEqual(JSON.parse(fs.readFileSync(path.join(dir, 'models.json'), 'utf8')).rigs[1].clips, [{ name: 'second_swing', trigger: 'pwr' }], 'a second run keeps the choice');
  cli('model-pack', path.join(BLENDER, 'uv.glb'), '--out', dir);
  setRig(dir, (rig, models) => { rig.nodes.push(...models.rigs[1].nodes, ...models.rigs[2].nodes); rig.clips = ['swing', 'second_swing']; });
  const [all] = play(folder, '#osm1-model-crane-rig', 'to=0.5', 'show');
  assert.deepEqual(all.archetypes, ['crane/rig.osmm /', 'crane/second.osmm /']);
  assert.deepEqual(all.clips, ['crane/swing.osma', 'crane/second_swing.osma']);
  assert.deepEqual([all.actors.length, all.meshes], [2, 1]);
  assert.deepEqual(all.actors.map((a) => a.b), [0, 2], 'the last clip plays, on the model it belongs to');
});

test('a file that is broken, missing or too large is named, and the part stays', needsCompiler, () => {
  const logOf = (change, words = ['to=0.5', 'show']) => {
    const { folder, dir } = newPack();
    change(dir);
    const [shown] = play(folder, '#osm1-model-crane-rig', ...words);
    return { ...shown, text: shown.log.join('\n') };
  };
  const rig = (dir) => path.join(dir, 'rig.osmm');
  const cut = logOf((dir) => fs.writeFileSync(rig(dir), fs.readFileSync(rig(dir)).subarray(0, -9)));
  assert.match(cut.text, /crane: rig\.osmm is damaged/);
  assert.deepEqual([cut.hidden, cut.actors.length], [false, 0]);
  assert.match(logOf((dir) => fs.writeFileSync(rig(dir), Buffer.concat([fs.readFileSync(rig(dir)), Buffer.alloc(4 << 20)]))).text, /rig\.osmm is missing or larger than 4 MB/);
  assert.match(logOf((dir) => fs.rmSync(path.join(dir, 'swing.osma'))).text, /crane: swing\.osma is missing/);
  assert.match(logOf((dir) => fs.writeFileSync(path.join(dir, 'swing.osma'), 'OSMA')).text, /crane: swing\.osma is damaged/);
  const many = new Uint32Array(50_001 * 3).map((_, i) => i % 3);
  const big = logOf((dir) => {
    const plain = Buffer.from(encodeOsmmV1({ positions: new Float32Array(9), normals: new Float32Array(9), uvs: new Float32Array(6), indices: many }));
    plain.writeUInt32LE(2, 4);
    fs.writeFileSync(rig(dir), plain);
  });
  assert.match(big.text, /rig\.osmm (has more than 50,000 triangles|is damaged)/);
});

test('model-pack makes a pack that validates, and validate names what a rig can\'t play', () => {
  const { dir } = newPack('--once', 'swing@gear', '--name', 'Dock Crane');
  const manifest = JSON.parse(fs.readFileSync(path.join(dir, 'mod.json'), 'utf8'));
  assert.deepEqual([manifest.id, manifest.name, manifest.pack_type], ['crane', 'Dock Crane', 'models']);
  assert.deepEqual(Object.keys(manifest.files), ['models.json', 'rig.osmm', 'swing.osma']);
  assert.match(cli('validate', dir), /OK: crane/);

  fs.rmSync(path.join(dir, 'swing.osma'));
  cli('build', dir);
  assert.match(cliError('validate', dir), /rig "rig" plays "swing", but there is no swing\.osma/);
  cli('standard-body', '--out', path.join(temp, 'body.glb'));
  fs.writeFileSync(path.join(temp, 'body.json'), JSON.stringify({ fps: 24, keys: [{ at: 0, pose: { head_0: [0, 0, 9] } }] }));
  cli('compile-anim', path.join(temp, 'body.json'), '--out', path.join(dir, 'swing.osma'));
  cli('build', dir);
  assert.match(cliError('validate', dir), /swing\.osma, a clip for the standard body/);

  const glb = path.join(BLENDER, 'rig.glb');
  assert.match(cliError('model-pack', glb, '--out', path.join(temp, 'x'), '--clip', 'swnig'), /no clip "swnig" in rig\.glb; it has swing/);
  assert.match(cliError('model-pack', glb, '--out', path.join(temp, 'y'), '--clip', 'swing@gears'), /always, pwr, ftl, alert, gear, seat, dmg/);
  assert.match(cliError('model-pack', glb, '--out', BLENDER), /isn't empty and holds no pack/);
});

test('model-pack takes the picture out of the .glb', () => {
  const out = path.join(temp, 'board');
  cli('model-pack', path.join(BLENDER, 'uv.glb'), '--out', out);
  assert.equal(JSON.parse(fs.readFileSync(path.join(out, 'models.json'), 'utf8')).rigs[0].nodes[0].texture, 'uv.png');
  assert.equal(fs.readFileSync(path.join(out, 'uv.png')).readUInt32BE(16), 8);
});

test('examples/samplerig validates and plays scan on power and stow on gear', needsCompiler, () => {
  const sampleDir = path.join(ROOT, 'examples', 'samplerig');
  assert.match(cli('validate', sampleDir), /OK: samplerig/);
  const [scan, stowed] = play(path.join(ROOT, 'examples'), '#osm1-model-samplerig-scanner_arm',
    'on=1', 'to=0.5', 'show', 'gear=1', 'to=2.0', 'show');
  assert.equal(scan.actors.length, 1);
  assert.equal(scan.clips[scan.actors[0].b - 1], 'samplerig/scan.osma');
  assert.equal(stowed.clips[stowed.actors[0].b - 1], 'samplerig/stow.osma');
  assert.ok(stowed.actors[0].phaseB > 0.99, 'stow reaches its end and holds');
  assert.equal(stowed.pace, 10, 'drops back to resting pace once stowed');
});
assert.equal(LENGTH, (25 - 1) / expected.rig.fps);
