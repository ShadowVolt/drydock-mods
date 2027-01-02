// SPDX-License-Identifier: MIT
// convert-glb, compile-anim and standard-body against files Blender exported and what Blender itself says of them
// (fixtures/blender/make.py), and the options one by one.
import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import test from 'node:test';
import { fileURLToPath } from 'node:url';
import { inflateSync } from 'node:zlib';
import { decodeOsma } from '../tools/osma.mjs';
import { decodeOsmm } from '../tools/osmm.mjs';
import { buildStandardBodyGlb } from '../tools/standard-body.mjs';

const HERE = path.dirname(fileURLToPath(import.meta.url));
const SDK_CLI = path.join(HERE, '..', 'tools', 'osm-sdk.mjs');
const FIXTURES = path.join(HERE, 'fixtures', 'blender');
const FEET = 1 / 0.3048;
const expected = JSON.parse(fs.readFileSync(path.join(FIXTURES, 'expected.json'), 'utf8'));
const fixture = (name) => path.join(FIXTURES, `${name}.glb`);

function withTempDir(fn) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'osm-convert-test-'));
  try {
    return fn(dir);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
}

const cli = (...args) => execFileSync(process.execPath, [SDK_CLI, ...args], { encoding: 'utf8', stdio: 'pipe' });
function cliError(...args) {
  try {
    cli(...args);
  } catch (e) {
    return e.stderr;
  }
  return assert.fail(`should have failed: ${args.join(' ')}`);
}

const feet = (p) => p.map((v) => v * FEET);
const sub = (a, b) => a.map((v, i) => v - b[i]);
const dot = (a, b) => a.reduce((s, v, i) => s + v * b[i], 0);
const cross = (a, b) => [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]];
const unit = (a) => a.map((v) => v / Math.hypot(...a));
const distance = (a, b) => Math.hypot(...sub(a, b));
const at3 = (array, i) => [array[i * 3], array[i * 3 + 1], array[i * 3 + 2]];
function assertNear(got, want, eps, label) {
  assert.equal(got.length, want.length, label);
  got.forEach((v, i) => assert.ok(Math.abs(v - want[i]) <= eps, `${label}: got ${got.map((x) => x.toFixed(4))}, want ${want.map((x) => x.toFixed(4))}`));
}

const trianglesOf = (mesh) => Array.from({ length: mesh.indices.length / 3 }, (_, t) => [0, 1, 2].map((k) => mesh.indices[t * 3 + k]));
const mul = (a, b) => Array.from({ length: 12 }, (_, i) => {
  const r = i - (i % 4);
  const c = i % 4;
  return a[r] * b[c] + a[r + 1] * b[4 + c] + a[r + 2] * b[8 + c] + (c === 3 ? a[r + 3] : 0);
});
const place = (m, p) => [0, 4, 8].map((r) => m[r] * p[0] + m[r + 1] * p[1] + m[r + 2] * p[2] + m[r + 3]);
const poseOf = (clip, frame, name) => {
  const j = clip.joints.indexOf(name);
  return j < 0 ? null : [...clip.poses.subarray((frame * clip.jointCount + j) * 12, (frame * clip.jointCount + j + 1) * 12)];
};
const turnX = (deg) => {
  const [c, s] = [Math.cos(deg * Math.PI / 180), Math.sin(deg * Math.PI / 180)];
  return [1, 0, 0, 0, 0, c, -s, 0, 0, s, c, 0];
};

/** The RGBA rows of a PNG, top first, as an image program shows them. */
function decodePng(png) {
  let at = 8;
  let head = null;
  const packed = [];
  while (at < png.length) {
    const size = png.readUInt32BE(at);
    const kind = png.toString('latin1', at + 4, at + 8);
    const data = png.subarray(at + 8, at + 8 + size);
    if (kind === 'IHDR') head = { w: data.readUInt32BE(0), h: data.readUInt32BE(4), depth: data[8], color: data[9] };
    if (kind === 'IDAT') packed.push(data);
    at += 12 + size;
  }
  const n = { 2: 3, 6: 4 }[head.color];
  assert.ok(head.depth === 8 && n, 'an 8-bit RGB or RGBA picture');
  const raw = inflateSync(Buffer.concat(packed));
  const stride = head.w * n;
  const rows = [];
  for (let y = 0; y < head.h; y++) {
    const filter = raw[y * (stride + 1)];
    const row = new Uint8Array(stride);
    for (let x = 0; x < stride; x++) {
      const a = x >= n ? row[x - n] : 0;
      const b = y > 0 ? rows[y - 1][x] : 0;
      const c = x >= n && y > 0 ? rows[y - 1][x - n] : 0;
      const p = a + b - c;
      const [pa, pb, pc] = [a, b, c].map((v) => Math.abs(p - v));
      const paeth = pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
      row[x] = raw[y * (stride + 1) + 1 + x] + [0, a, b, (a + b) >> 1, paeth][filter];
    }
    rows.push(row);
  }
  return { ...head, pixel: (x, y) => [...rows[y].subarray(x * n, x * n + 3), n === 4 ? rows[y][x * n + 3] : 255] };
}

test('a plain Blender export of several objects comes out as it stands in Blender, in feet', () => {
  withTempDir((tmp) => {
    const out = path.join(tmp, 'static.osmm');
    const said = cli('convert-glb', fixture('static'), '--out', out);
    assert.match(said, /Size: \d/);
    const mesh = decodeOsmm(fs.readFileSync(out));
    assert.equal(mesh.version, 1);
    const left = expected.static.triangles.map((t) => ({ at: t.at.map(feet), front: t.front }));
    assert.equal(mesh.indices.length / 3, left.length);
    for (const corners of trianglesOf(mesh)) {
      const at = corners.map((v) => at3(mesh.positions, v));
      const front = unit(cross(sub(at[1], at[0]), sub(at[2], at[0])));
      const i = left.findIndex((t) => dot(t.front, front) > 0.999 && at.every((p) => t.at.some((q) => distance(p, q) < 1e-3)));
      assert.ok(i >= 0, `no triangle of Blender's at ${JSON.stringify(at)} facing ${front}`);
      corners.forEach((v) => assertNear(at3(mesh.normals, v), left[i].front, 2e-3, 'normal'));
      left.splice(i, 1);
    }
  });
});

test('a picture lies on the model as in Blender, with v = 0 at its bottom', () => {
  withTempDir((tmp) => {
    const out = path.join(tmp, 'uv.osmm');
    cli('convert-glb', fixture('uv'), '--out', out);
    const mesh = decodeOsmm(fs.readFileSync(out));
    const glb = fs.readFileSync(fixture('uv'));
    const jsonSize = glb.readUInt32LE(12);
    const gltf = JSON.parse(glb.toString('utf8', 20, 20 + jsonSize));
    const view = gltf.bufferViews[gltf.images[0].bufferView];
    const from = 28 + jsonSize + (view.byteOffset ?? 0);
    const picture = decodePng(glb.subarray(from, from + view.byteLength));
    for (const { at, color } of expected.uv.shown) {
      const p = feet(at);
      const found = trianglesOf(mesh).flatMap((t) => {
        const [a, b, c] = t.map((v) => at3(mesh.positions, v));
        const n = cross(sub(b, a), sub(c, a));
        const w = [cross(sub(b, p), sub(c, p)), cross(sub(c, p), sub(a, p)), cross(sub(a, p), sub(b, p))].map((x) => dot(x, n) / dot(n, n));
        if (w.some((x) => x < -1e-6)) return [];
        return [[0, 1].map((k) => t.reduce((s, v, i) => s + w[i] * mesh.uvs[v * 2 + k], 0))];
      });
      assert.ok(found.length > 0, 'the place is on the board');
      const [u, v] = found[0];
      assert.deepEqual(picture.pixel(Math.floor(u * picture.w), Math.floor((1 - v) * picture.h)), color, `at ${at}`);
    }
  });
});

/** The player the format describes: world = parent * local, skin = world * inv_bind. */
function playRig(rig, clip, frame) {
  const world = [];
  const skins = rig.joints.map((j, i) => {
    const [x, y, z, w] = j.restRot;
    const [a, b, c] = j.restScale;
    const local = (clip && poseOf(clip, frame, j.name)) ?? [
      (1 - 2 * (y * y + z * z)) * a, 2 * (x * y - w * z) * b, 2 * (x * z + w * y) * c, j.restPos[0],
      2 * (x * y + w * z) * a, (1 - 2 * (x * x + z * z)) * b, 2 * (y * z - w * x) * c, j.restPos[1],
      2 * (x * z - w * y) * a, 2 * (y * z + w * x) * b, (1 - 2 * (x * x + y * y)) * c, j.restPos[2],
    ];
    world[i] = j.parentIndex < 0 ? local : mul(world[j.parentIndex], local);
    return mul(world[i], j.invBind);
  });
  return Array.from({ length: rig.vertexCount }, (_, v) => {
    const p = at3(rig.positions, v);
    return [0, 1, 2, 3].reduce((sum, k) => {
      const q = place(skins[rig.boneIdx[v * 4 + k]], p);
      return sum.map((s, i) => s + (rig.boneWt[v * 4 + k] / 255) * q[i]);
    }, [0, 0, 0]);
  });
}

/** Every point Blender tells of is where some vertex resting at its place goes. */
function assertMoves(rest, moved, blenderRest, blenderMoved, eps, label) {
  blenderRest.forEach((r, i) => {
    const want = feet(blenderMoved[i]);
    const near = rest.flatMap((p, v) => (distance(p, feet(r)) < 2e-3 ? [distance(moved[v], want)] : []));
    assert.ok(near.length > 0, `${label}: no vertex rests at ${feet(r)}`);
    assert.ok(Math.min(...near) < eps, `${label}: point ${i} is off by ${Math.min(...near)} ft`);
  });
}

test('a rig of one\'s own rests and moves as in Blender, with its armature moved, turned and scaled', () => {
  withTempDir((tmp) => {
    const out = path.join(tmp, 'rig.osmm');
    cli('convert-glb', fixture('rig'), '--out', out, '--fps', '24');
    const rig = decodeOsmm(fs.readFileSync(out));
    assert.deepEqual(rig.joints.map((j) => j.name), ['mast', 'boom', 'hook']);
    assert.deepEqual(rig.clips, ['swing']);
    const clip = decodeOsma(fs.readFileSync(path.join(tmp, 'swing.osma')));
    assert.equal(clip.jointMode, 1);
    assert.equal(clip.frames, 25);
    const rest = playRig(rig, null, 0);
    const { rest: was, frames } = expected.rig;
    assertMoves(rest, rest, was, was, 2e-3, 'rest');
    for (const [frame, now] of Object.entries(frames)) {
      assertMoves(rest, playRig(rig, clip, frame - 1), was, now, 0.02, `frame ${frame}`);
    }

    // The same file without its bones: as it rests.
    cli('convert-glb', fixture('rig'), '--out', out, '--static');
    const mesh = decodeOsmm(fs.readFileSync(out));
    assert.equal(mesh.version, 1);
    const points = Array.from({ length: mesh.vertexCount }, (_, v) => at3(mesh.positions, v));
    assertMoves(points, points, was, was, 2e-3, 'static');
  });
});

/** The players of joint_mode 0 on the standard body (composeCanonicalFkPose, composeCanonicalFkDeltas): bone slot to matrix. */
function playBody(clip, frame) {
  const about = (slot, [x, y, z], travel = true) => {
    const m = poseOf(clip, frame, slot) ?? [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0];
    const turned = place([...m.slice(0, 3), 0, ...m.slice(4, 7), 0, ...m.slice(8, 11), 0], [x, y, z]);
    const t = travel ? [m[3], m[7], m[11]] : [0, 0, 0];
    return [...m.slice(0, 3), x + t[0] - turned[0], ...m.slice(4, 7), y + t[1] - turned[1], ...m.slice(8, 11), z + t[2] - turned[2]];
  };
  const root = about(0, [0, 0, 2.86]);
  const spine = mul(root, about(1, [0, 0, 2.86], false));
  const chest = mul(spine, about(2, [0, 0, 4.08], false));
  const neck = mul(chest, mul(about(9, [0, 0, 4.7]), about(8, [0, 0, 4.7])));
  const world = { torso_waist: root, torso_1: spine, torso_2: chest, neck_0_0: neck, head_0: mul(neck, about(7, [0, 0, 5.3])) };
  for (const [side, x, arm, leg] of [['left', -1, 23, 41], ['right', 1, 26, 44]]) {
    const upper = mul(chest, about(arm + 2, [0.82 * x, 0, 4.55]));
    const fore = mul(upper, about(arm + 1, [0.82 * x, 0, 3.6]));
    const thigh = mul(root, about(leg + 2, [0.38 * x, 0, 2.95]));
    const calf = mul(thigh, about(leg + 1, [0.38 * x, 0, 1.63]));
    Object.assign(world, {
      [`arm_p0_${side}_upper`]: upper,
      [`arm_p0_${side}_fore`]: fore,
      [`arm_p0_${side}_hand`]: mul(fore, about(arm, [0.82 * x, 0, 2.65])),
      [`leg_p0_${side}_thigh`]: thigh,
      [`leg_p0_${side}_calf`]: calf,
      [`leg_p0_${side}_foot`]: mul(calf, about(leg, [0.38 * x, 0, 0.3])),
    });
  }
  return world;
}

for (const name of ['body', 'body-rolled']) {
  test(`clips for the standard body play as posed in Blender (${name})`, () => {
    withTempDir((tmp) => {
      const said = cli('convert-glb', fixture(name), '--canonical', '--anims', tmp, '--fps', '24', '--no-loop');
      assert.doesNotMatch(said, /NOTE/);

      const up = decodeOsma(fs.readFileSync(path.join(tmp, 'arm_up.osma')));
      assert.equal(up.jointMode, 0);
      assert.equal(up.loop, false);
      assert.equal(up.frames, 25);
      // One bone moved, so one slot is stored: standing at first, a quarter turn about X at the end, no travel.
      assert.deepEqual(up.joints, [28]);
      assertNear(poseOf(up, 0, 28), turnX(0), 1e-3, 'first pose');
      assertNear(poseOf(up, 24, 28), turnX(90), 1e-3, 'last pose');

      const bodyGlb = path.join(tmp, 'standard-body.glb');
      const bodyOsmm = path.join(tmp, 'standard-body.osmm');
      cli('standard-body', '--out', bodyGlb);
      cli('convert-glb', bodyGlb, '--out', bodyOsmm);
      const figure = decodeOsmm(fs.readFileSync(bodyOsmm));
      const rest = Array.from({ length: figure.vertexCount }, (_, v) => at3(figure.positions, v));
      for (const [action, { rest: was, frames, turned }] of Object.entries(expected[name].actions)) {
        const clip = decodeOsma(fs.readFileSync(path.join(tmp, `${action}.osma`)));
        for (const [frame, now] of Object.entries(frames)) {
          const world = playBody(clip, frame - 1);
          const moved = rest.map((p, v) => place(world[figure.joints[figure.boneIdx[v * 4]].name], p));
          assertMoves(rest, moved, was, now, 5e-3, `${action}, frame ${frame}`);
        }
        const last = playBody(clip, 24);
        for (const [bone, rows] of Object.entries(turned)) {
          const m = last[bone];
          assertNear([m[0], m[1], m[2], m[4], m[5], m[6], m[8], m[9], m[10]], rows.flat(), 2e-3, `${action}, ${bone}`);
        }
      }
    });
  });
}

test('the travel of the hips is stored for hips 2.86 ft up, whatever the size of the armature', () => {
  withTempDir((tmp) => {
    const travel = (...options) => {
      cli('convert-glb', fixture('body'), '--canonical', '--anims', tmp, '--fps', '24', ...options);
      const clip = decodeOsma(fs.readFileSync(path.join(tmp, 'crouch.osma')));
      const m = poseOf(clip, 24, 0);
      return [m[3], m[7], m[11]];
    };
    const want = feet([0, 0.05, -0.2]);
    assertNear(travel(), want, 2e-3, 'meters');
    assertNear(travel('--scale', '1'), want, 2e-3, 'another unit');
  });
});

test('--up and --scale are for files that break glTF\'s rule, --fps and --no-loop for clips', () => {
  withTempDir((tmp) => {
    const out = path.join(tmp, 'm.osmm');
    const convert = (...options) => {
      cli('convert-glb', fixture('static'), '--out', out, ...options);
      const mesh = decodeOsmm(fs.readFileSync(out));
      return Array.from({ length: mesh.vertexCount }, (_, v) => at3(mesh.positions, v));
    };
    const plain = convert();
    const raw = convert('--up', 'z', '--scale', '1');
    plain.forEach((p, v) => assertNear(p, feet([raw[v][0], -raw[v][2], raw[v][1]]), 1e-3, 'Y up, meters'));
    convert('--scale', '1').forEach((p, v) => assertNear(feet(p), plain[v], 1e-3, 'scale 1'));

    const rig = (...options) => {
      cli('convert-glb', fixture('rig'), '--out', out, ...options);
      return decodeOsma(fs.readFileSync(path.join(tmp, 'swing.osma')));
    };
    const usual = rig();
    assert.deepEqual([usual.fps, usual.frames, usual.loop, usual.strideFt], [30, 31, true, 0]);
    const asked = rig('--fps', '12', '--no-loop', '--stride-ft', '4.5');
    assert.deepEqual([asked.fps, asked.frames, asked.loop, asked.strideFt], [12, 13, false, 4.5]);

    assert.match(cliError('convert-glb', fixture('static'), '--out', out, '--up', 'x'), /--up must be/);
    assert.match(cliError('convert-glb', fixture('static'), '--out', out, '--scale', '0'), /--scale must be/);
    assert.match(cliError('convert-glb', fixture('rig'), '--out', out, '--fps', 'fast'), /--fps must be/);
    assert.match(cliError('convert-glb', fixture('body'), '--canonical', '--out', out), /leave out --out/);
    assert.match(cliError('convert-glb', fixture('rig'), '--canonical'), /standard body/);
    assert.match(cliError('convert-glb', fixture('static')), /--out/);
  });
});

test('a looping clip doesn\'t show its first pose twice at the seam', () => {
  withTempDir((tmp) => {
    const json = path.join(tmp, 'nod.json');
    const out = path.join(tmp, 'nod.osma');
    const keys = [{ at: 0, pose: {} }, { at: 0.5, pose: { head_0: [-20, 0, 0] } }, { at: 1, pose: {} }];
    const compile = (clip) => {
      fs.writeFileSync(json, JSON.stringify(clip));
      cli('compile-anim', json, '--out', out);
      return decodeOsma(fs.readFileSync(out));
    };
    assert.equal(compile({ fps: 20, loop: true, keys }).frames, 20);
    assert.equal(compile({ fps: 20, loop: false, keys }).frames, 21);
  });
});

test('compile-anim reads degrees and bone names, as keys or pose by pose', () => {
  withTempDir((tmp) => {
    const json = path.join(tmp, 'clip.json');
    const out = path.join(tmp, 'clip.osma');
    const write = (clip) => fs.writeFileSync(json, JSON.stringify(clip));
    const compile = (clip) => {
      write(clip);
      cli('compile-anim', json, '--out', out);
      return decodeOsma(fs.readFileSync(out));
    };
    const refuse = (clip) => {
      write(clip);
      return cliError('compile-anim', json, '--out', out);
    };

    const keyed = compile({
      fps: 10,
      loop: false,
      keys: [
        { at: 0, pose: { arm_p0_right_upper: [0, 0, 0] } },
        { at: 1, pose: { arm_p0_right_upper: [90, 0, 0], torso_waist: { rotDeg: [0, 0, 90], pos: [0, 0, -0.5] } } },
      ],
    });
    assert.deepEqual([keyed.fps, keyed.frames, keyed.loop, keyed.jointMode], [10, 11, false, 0]);
    assert.deepEqual(keyed.joints, [28, 0]);
    assertNear(poseOf(keyed, 0, 28), turnX(0), 1e-6, 'first key');
    assertNear(poseOf(keyed, 5, 28), turnX(45), 1e-6, 'half way');
    assertNear(poseOf(keyed, 10, 28), turnX(90), 1e-6, 'last key');
    // A quarter turn about Z takes the body's right (X) to its front (Y).
    assertNear(poseOf(keyed, 10, 0), [0, -1, 0, 0, 1, 0, 0, 0, 0, 0, 1, -0.5], 1e-6, 'hips');

    const posed = compile({
      fps: 4,
      joints: ['arm_p0_right_upper', 23],
      poses: [
        [{ rotDeg: [90, 0, 0] }, [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0]],
        [[0, 90, 0], { rotQuat: [0, 0, Math.SQRT1_2, Math.SQRT1_2] }],
      ],
    });
    assert.deepEqual(posed.joints, [28, 23]);
    assertNear(poseOf(posed, 0, 28), turnX(90), 1e-6, 'rotDeg');
    // X first, then Y, then Z, about axes that stay put.
    assertNear(poseOf(posed, 1, 28), [0, 0, 1, 0, 0, 1, 0, 0, -1, 0, 0, 0], 1e-6, 'about Y');
    assertNear(poseOf(posed, 1, 23), [0, -1, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0], 1e-6, 'rotQuat');
    const order = compile({ fps: 1, joints: [0], poses: [[[90, 0, 90]]] });
    assertNear(poseOf(order, 0, 0), mul([0, -1, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0], turnX(90)), 1e-6, 'X, then Z');

    assert.match(refuse({ fps: 1, joints: ['elbow'], poses: [[[0, 0, 0]]] }), /no bone "elbow"/);
    assert.match(refuse({ fps: 1, joints: [0], poses: [[{ rot: [0, 0, 0] }]] }), /unknown field "rot"/);
    assert.match(refuse({ fps: 1, jointMode: 1, joints: ['mast'], poses: [[[0, 0, 0]]] }), /needs pos/);
    assert.match(refuse({ fps: 1, keys: [{ at: 1, pose: { head_0: [0, 0, 0] } }] }), /at must be 0/);
  });
});

test('standard-body is the same file every time, with the joints where the players turn them', () => {
  const glb = buildStandardBodyGlb();
  assert.ok(glb.equals(buildStandardBodyGlb()));
  withTempDir((tmp) => {
    const out = path.join(tmp, 'b.glb');
    cli('standard-body', '--out', out);
    const osmm = path.join(tmp, 'b.osmm');
    cli('convert-glb', out, '--out', osmm);
    const body = decodeOsmm(fs.readFileSync(osmm));
    const joint = (name) => {
      const m = body.joints.find((j) => j.name === name).invBind;
      // inv_bind takes the joint to 0.
      return [0, 1, 2].map((c) => -(m[c] * m[3] + m[4 + c] * m[7] + m[8 + c] * m[11]));
    };
    assert.equal(body.jointCount, 17);
    assertNear(joint('torso_waist'), [0, 0, 2.86], 1e-4, 'hips');
    assertNear(joint('head_0'), [0, 0, 5.3], 1e-4, 'head');
    assertNear(joint('arm_p0_right_upper'), [0.82, 0, 4.55], 1e-4, 'right shoulder');
    assertNear(joint('leg_p0_left_foot'), [-0.38, 0, 0.3], 1e-4, 'left ankle');
  });
});

test('the files the guide gives to copy work as they stand', () => {
  const guide = fs.readFileSync(path.join(HERE, '..', 'docs', 'osmm-and-osma.md'), 'utf8').replace(/\r\n/g, '\n');
  const blocks = [...guide.matchAll(/```json\n([\s\S]*?)```/g)].map((m) => m[1]);
  const block = (part) => blocks.find((b) => b.includes(part)) ?? assert.fail(`no block with ${part}`);
  withTempDir((tmp) => {
    const lamp = path.join(tmp, 'mylamp');
    cli('init', 'model-pack', lamp, '--id', 'mylamp', '--name', 'My Lamp');
    cli('convert-glb', fixture('static'), '--out', path.join(lamp, 'part.osmm'));
    fs.writeFileSync(path.join(lamp, 'models.json'), block('"id": "lamp"'));
    cli('build', lamp);
    assert.match(cli('validate', lamp), /^OK/m);

    const clips = path.join(tmp, 'myclips');
    fs.mkdirSync(clips);
    fs.writeFileSync(path.join(tmp, 'wave.json'), block('"keys"'));
    cli('compile-anim', path.join(tmp, 'wave.json'), '--out', path.join(clips, 'idle.osma'));
    fs.writeFileSync(path.join(clips, 'npc-pack.json'), block('"clips": { "idle"'));
    fs.writeFileSync(path.join(clips, 'mod.json'), block('"pack_type": "npc"'));
    cli('build', clips);
    assert.match(cli('validate', clips), /^OK/m);
  });
});

test('convert-glb allows ..-prefixed buffer filenames inside the source dir while rejecting parent traversal', () => {
  withTempDir((tmp) => {
    const src = path.join(tmp, 'src');
    fs.mkdirSync(src);
    const bin = Buffer.alloc(12 * 3, 0);
    // Single triangle (3 vec3 floats): (0,0,0), (1,0,0), (0,1,0)
    bin.writeFloatLE(1, 12);
    bin.writeFloatLE(1, 28);
    fs.writeFileSync(path.join(src, '..mesh.bin'), bin);
    fs.writeFileSync(path.join(tmp, 'escape.bin'), bin);
    const makeGltf = (uri) => ({
      asset: { version: '2.0' },
      buffers: [{ uri, byteLength: bin.length }],
      bufferViews: [{ buffer: 0, byteOffset: 0, byteLength: bin.length }],
      accessors: [{ bufferView: 0, componentType: 5126, count: 3, type: 'VEC3', min: [0, 0, 0], max: [1, 1, 0] }],
      meshes: [{ primitives: [{ attributes: { POSITION: 0 } }] }],
      nodes: [{ mesh: 0 }],
      scenes: [{ nodes: [0] }],
    });
    const okGltf = path.join(src, 'ok.gltf');
    const badGltf = path.join(src, 'bad.gltf');
    fs.writeFileSync(okGltf, JSON.stringify(makeGltf('..mesh.bin')));
    fs.writeFileSync(badGltf, JSON.stringify(makeGltf('../escape.bin')));
    const out = path.join(tmp, 'ok.osmm');
    cli('convert-glb', okGltf, '--out', out);
    assert.equal(decodeOsmm(fs.readFileSync(out)).vertexCount, 3);
    assert.match(cliError('convert-glb', badGltf, '--out', path.join(tmp, 'bad.osmm')), /escapes source directory/);
  });
});
