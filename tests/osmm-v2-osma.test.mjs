// SPDX-License-Identifier: MIT
// Tests for .osmm v2 skeletal rig codec, .osma animation codec, convert-glb, compile-anim, and hostile inputs.
import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import test from 'node:test';
import { fileURLToPath } from 'node:url';
import {
  decodeOsmm,
  encodeOsmmV2,
  normalizeWeights4,
  validateOsmm,
} from '../tools/osmm.mjs';
import {
  decodeOsma,
  encodeOsma,
  validateOsma,
} from '../tools/osma.mjs';
import { isFlatFilename } from '../tools/manifest.mjs';
import { convertGlb, validateMod } from '../tools/osm-sdk.mjs';

const HERE = path.dirname(fileURLToPath(import.meta.url));
const REPO_ROOT = path.resolve(HERE, '..');
const SDK_CLI = path.join(REPO_ROOT, 'tools', 'osm-sdk.mjs');
const PART_OSMM_V1 = path.join(REPO_ROOT, 'templates', 'model-pack', 'part.osmm');

const sha256 = (bytes) => createHash('sha256').update(bytes).digest('hex');

function withTempDir(fn) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'osm-osmm-test-'));
  try {
    return fn(dir);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
}

function approxEqual(a, b, eps = 1e-5, label = '') {
  assert.ok(
    Math.abs(a - b) <= eps,
    `${label ? `${label}: ` : ''}expected ${a} ≈ ${b} (diff ${Math.abs(a - b)} > ${eps})`,
  );
}

function makeIdentity3x4(tx = 0, ty = 0, tz = 0) {
  return [1, 0, 0, tx, 0, 1, 0, ty, 0, 0, 1, tz];
}

function makeQuadRig() {
  return {
    positions: new Float32Array([
      -1, 0, 0,
      1, 0, 0,
      1, 2, 0,
      -1, 2, 0,
    ]),
    normals: new Float32Array([
      0, 0, 1,
      0, 0, 1,
      0, 0, 1,
      0, 0, 1,
    ]),
    uvs: new Float32Array([
      0, 0,
      1, 0,
      1, 1,
      0, 1,
    ]),
    indices: new Uint32Array([0, 1, 2, 0, 2, 3]),
    boneIdx: new Uint8Array([
      0, 1, 2, 3,
      0, 1, 2, 3,
      1, 2, 3, 0,
      2, 3, 0, 1,
    ]),
    boneWt: new Uint8Array([
      255, 0, 0, 0,
      128, 127, 0, 0,
      100, 100, 50, 5,
      64, 64, 64, 63,
    ]),
    joints: [
      {
        name: 'root',
        parentIndex: -1,
        invBind: makeIdentity3x4(0, 0, 0),
        restPos: [0, 0, 0],
        restRot: [0, 0, 0, 1],
        restScale: [1, 1, 1],
      },
      {
        name: 'spine',
        parentIndex: 0,
        invBind: makeIdentity3x4(0, -1, 0),
        restPos: [0, 1, 0],
        restRot: [0, 0, 0, 1],
        restScale: [1, 1, 1],
      },
      {
        name: 'head',
        parentIndex: 1,
        invBind: makeIdentity3x4(0, -2, 0),
        restPos: [0, 1, 0],
        restRot: [0, 0, 0.38268343, 0.92387953],
        restScale: [1, 1, 1],
      },
      {
        name: 'antenna',
        parentIndex: 2,
        invBind: makeIdentity3x4(0, -2.5, 0.25),
        restPos: [0, 0.5, -0.25],
        restRot: [0, 0, 0, 1],
        restScale: [1, 1.25, 1],
      },
    ],
    clips: ['idle', 'walk'],
  };
}

/** Builds a minimal valid glTF 2.0 scene (skinned triangle + 1 translation/rotation animation) plus its BIN buffer. */
function buildMinimalSkinnedGltf({ useEmbeddedUri = false, binFileName = 'mesh.bin' } = {}) {
  const chunks = [];
  let offset = 0;
  const pushData = (typedArray, target) => {
    const pad = (4 - (offset % 4)) % 4;
    if (pad > 0) {
      chunks.push(Buffer.alloc(pad));
      offset += pad;
    }
    const byteOffset = offset;
    const raw = Buffer.from(typedArray.buffer, typedArray.byteOffset, typedArray.byteLength);
    chunks.push(raw);
    offset += raw.length;
    const view = { buffer: 0, byteOffset, byteLength: raw.length };
    if (target !== undefined) view.target = target;
    return view;
  };

  // 1 triangle (3 vertices)
  const positions = new Float32Array([0, 0, 0, 1, 0, 0, 0, 1, 0]);
  const normals = new Float32Array([0, 0, 1, 0, 0, 1, 0, 0, 1]);
  const uvs = new Float32Array([0, 0, 1, 0, 0, 1]);
  const indices = new Uint16Array([0, 1, 2]);
  const joints0 = new Uint8Array([
    0, 1, 0, 0,
    0, 1, 0, 0,
    1, 0, 0, 0,
  ]);
  // Intentionally non-normalized floats to verify normalization to uint8 sum == 255
  const weights0 = new Float32Array([
    0.6, 0.4, 0, 0,
    0.333333, 0.333333, 0.333333, 0,
    2.0, 1.0, 0, 0,
  ]);
  // Column-major 4x4 inverse bind matrices for 2 joints
  const invBind = new Float32Array([
    // joint 0: identity
    1, 0, 0, 0,
    0, 1, 0, 0,
    0, 0, 1, 0,
    0, 0, 0, 1,
    // joint 1: translate (0, -0.5, 0) in col 3
    1, 0, 0, 0,
    0, 1, 0, 0,
    0, 0, 1, 0,
    0, -0.5, 0, 1,
  ]);
  const animTimes = new Float32Array([0, 0.5]);
  const animTrans = new Float32Array([
    0, 0.5, 0,
    0.25, 0.75, 0,
  ]);
  const halfAngle = Math.PI / 4;
  const animRot = new Float32Array([
    0, 0, 0, 1,
    0, 0, Math.sin(halfAngle), Math.cos(halfAngle),
  ]);

  const bufferViews = [
    pushData(positions, 34962),
    pushData(normals, 34962),
    pushData(uvs, 34962),
    pushData(indices, 34963),
    pushData(joints0, 34962),
    pushData(weights0, 34962),
    pushData(invBind),
    pushData(animTimes),
    pushData(animTrans),
    pushData(animRot),
  ];

  const padEnd = (4 - (offset % 4)) % 4;
  if (padEnd > 0) chunks.push(Buffer.alloc(padEnd));
  const binBuf = Buffer.concat(chunks);

  const bufferDef = { byteLength: binBuf.length };
  if (useEmbeddedUri) {
    bufferDef.uri = `data:application/octet-stream;base64,${binBuf.toString('base64')}`;
  } else if (binFileName) {
    bufferDef.uri = binFileName;
  }

  const gltf = {
    asset: { version: '2.0' },
    buffers: [bufferDef],
    bufferViews,
    accessors: [
      { bufferView: 0, componentType: 5126, count: 3, type: 'VEC3', min: [0, 0, 0], max: [1, 1, 0] },
      { bufferView: 1, componentType: 5126, count: 3, type: 'VEC3' },
      { bufferView: 2, componentType: 5126, count: 3, type: 'VEC2' },
      { bufferView: 3, componentType: 5123, count: 3, type: 'SCALAR' },
      { bufferView: 4, componentType: 5121, count: 3, type: 'VEC4' },
      { bufferView: 5, componentType: 5126, count: 3, type: 'VEC4' },
      { bufferView: 6, componentType: 5126, count: 2, type: 'MAT4' },
      { bufferView: 7, componentType: 5126, count: 2, type: 'SCALAR', min: [0], max: [0.5] },
      { bufferView: 8, componentType: 5126, count: 2, type: 'VEC3' },
      { bufferView: 9, componentType: 5126, count: 2, type: 'VEC4' },
    ],
    meshes: [
      {
        name: 'TriMesh',
        primitives: [
          {
            attributes: {
              POSITION: 0,
              NORMAL: 1,
              TEXCOORD_0: 2,
              JOINTS_0: 4,
              WEIGHTS_0: 5,
            },
            indices: 3,
            mode: 4,
          },
        ],
      },
    ],
    skins: [
      {
        name: 'TestSkin',
        joints: [0, 1],
        inverseBindMatrices: 6,
      },
    ],
    nodes: [
      { name: 'root', children: [1], translation: [0, 0, 0], rotation: [0, 0, 0, 1], scale: [1, 1, 1] },
      { name: 'tip', translation: [0, 0.5, 0], rotation: [0, 0, 0, 1], scale: [1, 1, 1] },
      { name: 'SkinnedMesh', mesh: 0, skin: 0 },
    ],
    scenes: [{ nodes: [0, 2] }],
    scene: 0,
    animations: [
      {
        name: 'wave',
        samplers: [
          { input: 7, interpolation: 'LINEAR', output: 8 },
          { input: 7, interpolation: 'LINEAR', output: 9 },
        ],
        channels: [
          { sampler: 0, target: { node: 1, path: 'translation' } },
          { sampler: 1, target: { node: 1, path: 'rotation' } },
        ],
      },
    ],
  };

  return { gltf, binBuf };
}

function buildGlbBuffer() {
  const { gltf, binBuf } = buildMinimalSkinnedGltf({ useEmbeddedUri: false, binFileName: null });
  const jsonRaw = Buffer.from(JSON.stringify(gltf), 'utf8');
  const jsonPad = (4 - (jsonRaw.length % 4)) % 4;
  const jsonChunk = jsonPad > 0 ? Buffer.concat([jsonRaw, Buffer.alloc(jsonPad, 0x20)]) : jsonRaw;

  const totalLen = 12 + 8 + jsonChunk.length + 8 + binBuf.length;
  const out = Buffer.alloc(totalLen);
  out.writeUInt32LE(0x46546c67, 0); // "glTF"
  out.writeUInt32LE(2, 4);
  out.writeUInt32LE(totalLen, 8);

  let ptr = 12;
  out.writeUInt32LE(jsonChunk.length, ptr);
  out.writeUInt32LE(0x4e4f534a, ptr + 4); // "JSON"
  jsonChunk.copy(out, ptr + 8);
  ptr += 8 + jsonChunk.length;

  out.writeUInt32LE(binBuf.length, ptr);
  out.writeUInt32LE(0x004e4942, ptr + 4); // "BIN\0"
  binBuf.copy(out, ptr + 8);
  return out;
}

function buildOsmmV1(tris) {
  const vc = 3;
  const ic = tris * 3;
  const buf = Buffer.alloc(16 + vc * 32 + ic * 4);
  buf.write('OSMM', 0, 'ascii');
  buf.writeUInt32LE(1, 4);
  buf.writeUInt32LE(vc, 8);
  buf.writeUInt32LE(ic, 12);
  let ptr = 16;
  const verts = [0, 0, 0, 1, 0, 0, 0, 1, 0];
  for (const f of verts) { buf.writeFloatLE(f, ptr); ptr += 4; }
  const norms = [0, 0, 1, 0, 0, 1, 0, 0, 1];
  for (const f of norms) { buf.writeFloatLE(f, ptr); ptr += 4; }
  const uvs = [0, 0, 1, 0, 0, 1];
  for (const f of uvs) { buf.writeFloatLE(f, ptr); ptr += 4; }
  for (let t = 0; t < tris; t++) {
    buf.writeUInt32LE(0, ptr); ptr += 4;
    buf.writeUInt32LE(1, ptr); ptr += 4;
    buf.writeUInt32LE(2, ptr); ptr += 4;
  }
  return buf;
}

test('round-trips a 4-joint skinned quad rig through encodeOsmmV2 -> decodeOsmm -> validateOsmm', () => {
  const rig = makeQuadRig();
  const encoded = encodeOsmmV2(rig);
  assert.ok(Buffer.isBuffer(encoded));
  assert.equal(encoded.subarray(0, 4).toString('ascii'), 'OSMM');
  assert.equal(encoded.readUInt32LE(4), 2);
  assert.equal(encoded.readUInt32LE(8), 4);
  assert.equal(encoded.readUInt32LE(12), 6);
  assert.equal(encoded.readUInt32LE(16), 4);
  assert.equal(encoded.readUInt32LE(20), 2);

  // Verify exact byte size: 24 + 4*32 + 6*4 + 4*4 + 4*4 + 4*124 + ("idle\0" + "walk\0")
  const expectedSize = 24 + 4 * 32 + 6 * 4 + 4 * 4 + 4 * 4 + 4 * 124 + 10;
  assert.equal(encoded.length, expectedSize);

  const valid = validateOsmm(encoded);
  assert.equal(valid.ok, true, valid.error);
  assert.equal(valid.version, 2);
  assert.equal(valid.jointCount, 4);
  assert.equal(valid.tris, 2);
  assert.equal(valid.clipCount, 2);

  const decoded = decodeOsmm(encoded);
  assert.equal(decoded.version, 2);
  assert.deepEqual([...decoded.boneIdx], [...rig.boneIdx]);
  assert.deepEqual([...decoded.boneWt], [...rig.boneWt]);
  assert.deepEqual([...decoded.indices], [...rig.indices]);
  assert.deepEqual(decoded.clips, ['idle', 'walk']);
  assert.equal(decoded.joints.length, 4);

  for (let i = 0; i < 4; i++) {
    assert.equal(decoded.joints[i].name, rig.joints[i].name);
    assert.equal(decoded.joints[i].parentIndex, rig.joints[i].parentIndex);
    for (let k = 0; k < 12; k++) {
      approxEqual(decoded.joints[i].invBind[k], rig.joints[i].invBind[k], 1e-5, `joint[${i}].invBind[${k}]`);
    }
    for (let k = 0; k < 3; k++) {
      approxEqual(decoded.joints[i].restPos[k], rig.joints[i].restPos[k], 1e-5, `joint[${i}].restPos[${k}]`);
      approxEqual(decoded.joints[i].restScale[k], rig.joints[i].restScale[k], 1e-5, `joint[${i}].restScale[${k}]`);
    }
    for (let k = 0; k < 4; k++) {
      approxEqual(decoded.joints[i].restRot[k], rig.joints[i].restRot[k], 1e-5, `joint[${i}].restRot[${k}]`);
    }
  }
});

test('normalizeWeights4 rounds floats to uint8[4] summing strictly to 255', () => {
  const cases = [
    [0.6, 0.4, 0, 0],
    [1, 1, 1, 0],
    [1, 1, 1, 1],
    [2.0, 1.0, 0, 0],
    [0.1, 0.2, 0.3, 0.4],
  ];
  for (const w of cases) {
    const q = normalizeWeights4(w[0], w[1], w[2], w[3]);
    assert.equal(q.length, 4);
    assert.equal(q.reduce((a, b) => a + b, 0), 255, `sum for ${w} must be 255`);
    for (const v of q) {
      assert.ok(Number.isInteger(v) && v >= 0 && v <= 255);
    }
  }
});

test('validateOsmm continues to accept .osmm v1 static meshes', () => {
  const v1 = fs.readFileSync(PART_OSMM_V1);
  const res = validateOsmm(v1);
  assert.equal(res.ok, true, res.error);
  assert.equal(res.version, 1);
  assert.equal(res.vertexCount, 4);
  assert.equal(res.indexCount, 12);
  assert.equal(res.tris, 4);
  const decoded = decodeOsmm(v1);
  assert.equal(decoded.version, 1);
  assert.equal(decoded.positions.length, 12);
  assert.equal(decoded.normals.length, 12);
  assert.equal(decoded.uvs.length, 8);
  assert.equal(decoded.indices.length, 12);
});

test('validateOsmm rejects hostile inputs (cycle, NaN invBind, bad weights, 65 joints, 50001 tris, truncated)', () => {
  const rig = makeQuadRig();
  const base = encodeOsmmV2(rig);
  const vc = 4;
  const ic = 6;
  const boneWtOffset = 24 + vc * 32 + ic * 4 + vc * 4;
  const jointsOffset = boneWtOffset + vc * 4;

  // (a) 2-joint cycle: 0 -> 1, 1 -> 0
  const cycleBuf = Buffer.from(base);
  cycleBuf.writeInt16LE(1, jointsOffset + 32); // joint 0 parent = 1
  cycleBuf.writeInt16LE(0, jointsOffset + 124 + 32); // joint 1 parent = 0
  const cycleRes = validateOsmm(cycleBuf);
  assert.equal(cycleRes.ok, false);
  assert.match(cycleRes.error, /cycle|parent/i);

  // Also forward parent_index >= i (joint 1 -> joint 2)
  const fwdBuf = Buffer.from(base);
  fwdBuf.writeInt16LE(2, jointsOffset + 124 + 32);
  assert.equal(validateOsmm(fwdBuf).ok, false);

  // (b) NaN and Infinity in inverse-bind matrix
  const nanBuf = Buffer.from(base);
  nanBuf.writeFloatLE(Number.NaN, jointsOffset + 36);
  const nanRes = validateOsmm(nanBuf);
  assert.equal(nanRes.ok, false);
  assert.match(nanRes.error, /inv_bind|finite|nan/i);

  const infBuf = Buffer.from(base);
  infBuf.writeFloatLE(Number.POSITIVE_INFINITY, jointsOffset + 36 + 16);
  assert.equal(validateOsmm(infBuf).ok, false);

  // (c) Unnormalized weights [200, 200, 0, 0]
  const badWtBuf = Buffer.from(base);
  badWtBuf[boneWtOffset] = 200;
  badWtBuf[boneWtOffset + 1] = 200;
  badWtBuf[boneWtOffset + 2] = 0;
  badWtBuf[boneWtOffset + 3] = 0;
  const badWtRes = validateOsmm(badWtBuf);
  assert.equal(badWtRes.ok, false);
  assert.match(badWtRes.error, /weight/i);

  // (d) 65 joints (> 64 cap)
  const j65 = Buffer.alloc(24 + 3 * 32 + 3 * 4 + 3 * 4 + 3 * 4 + 65 * 124);
  j65.write('OSMM', 0, 'ascii');
  j65.writeUInt32LE(2, 4);
  j65.writeUInt32LE(3, 8);
  j65.writeUInt32LE(3, 12);
  j65.writeUInt32LE(65, 16);
  j65.writeUInt32LE(0, 20);
  const j65Res = validateOsmm(j65);
  assert.equal(j65Res.ok, false);
  assert.match(j65Res.error, /joint/i);

  // (e) 50001 triangles (> 50000 skeletal rig cap)
  const t50001Vc = 3;
  const t50001Ic = 50001 * 3;
  const t50001 = Buffer.alloc(24 + t50001Vc * 32 + t50001Ic * 4 + t50001Vc * 8 + 124);
  t50001.write('OSMM', 0, 'ascii');
  t50001.writeUInt32LE(2, 4);
  t50001.writeUInt32LE(t50001Vc, 8);
  t50001.writeUInt32LE(t50001Ic, 12);
  t50001.writeUInt32LE(1, 16);
  t50001.writeUInt32LE(0, 20);
  const t50001Res = validateOsmm(t50001);
  assert.equal(t50001Res.ok, false);
  assert.match(t50001Res.error, /tri/i);

  // Truncated payload
  assert.equal(validateOsmm(base.subarray(0, base.length - 5)).ok, false);
});

test('encodeOsma/decodeOsma round-trip and validateOsma hostile rejections', () => {
  const clip = {
    fps: 30,
    loop: true,
    jointMode: 0,
    strideFt: 4.5,
    joints: [1, 4],
    poses: [
      [makeIdentity3x4(0, 0, 0), makeIdentity3x4(0, 1, 0)],
      [makeIdentity3x4(0, 0.25, 0), makeIdentity3x4(0, 1.25, 0)],
    ],
  };
  const buf = encodeOsma(clip);
  assert.equal(buf.subarray(0, 4).toString('ascii'), 'OSMA');
  assert.equal(buf.length, 24 + 2 + 2 * 2 * 48);

  const valid = validateOsma(buf);
  assert.equal(valid.ok, true, valid.error);
  const decoded = decodeOsma(buf);
  assert.equal(decoded.fps, 30);
  assert.equal(decoded.frames, 2);
  assert.equal(decoded.loop, true);
  assert.equal(decoded.jointMode, 0);
  approxEqual(decoded.strideFt, 4.5, 1e-5);
  assert.deepEqual(decoded.joints, [1, 4]);
  approxEqual(decoded.poses[12 + 7], 1.0, 1e-5);
  approxEqual(decoded.poses[24 + 12 + 7], 1.25, 1e-5);

  // Bad magic
  const badMagic = Buffer.from(buf);
  badMagic.write('OSMX', 0, 'ascii');
  assert.equal(validateOsma(badMagic).ok, false);

  // fps: 0
  const zeroFps = Buffer.from(buf);
  zeroFps.writeFloatLE(0, 8);
  assert.equal(validateOsma(zeroFps).ok, false);

  // NaN in pose matrix
  const nanPose = Buffer.from(buf);
  nanPose.writeFloatLE(Number.NaN, 26);
  assert.equal(validateOsma(nanPose).ok, false);

  // Truncated frame payload
  assert.equal(validateOsma(buf.subarray(0, buf.length - 4)).ok, false);

  // Named joints mode 1
  const named = encodeOsma({
    fps: 24,
    loop: false,
    jointMode: 1,
    strideFt: 0,
    joints: ['root', 'tip'],
    poses: [[makeIdentity3x4(), makeIdentity3x4(0, 0.5, 0)]],
  });
  assert.equal(named.length, 24 + 2 * 32 + 1 * 2 * 48);
  const decNamed = decodeOsma(named);
  assert.deepEqual(decNamed.joints, ['root', 'tip']);
  assert.equal(decNamed.loop, false);
});

test('CLI convert-glb converts in-memory GLB to valid .osmm v2 + .osma with normalized weights', () => {
  withTempDir((tmp) => {
    const glbPath = path.join(tmp, 'rig.glb');
    const osmmPath = path.join(tmp, 'rig.osmm');
    const animsDir = path.join(tmp, 'anims');
    fs.writeFileSync(glbPath, buildGlbBuffer());

    execFileSync(
      process.execPath,
      [SDK_CLI, 'convert-glb', glbPath, '--out', osmmPath, '--anims', animsDir, '--up', 'z', '--scale', '1'],
      { encoding: 'utf8' },
    );

    const osmmBuf = fs.readFileSync(osmmPath);
    const vOsmm = validateOsmm(osmmBuf);
    assert.equal(vOsmm.ok, true, vOsmm.error);
    const rig = decodeOsmm(osmmBuf);
    assert.equal(rig.version, 2);
    assert.equal(rig.jointCount, 2);
    assert.equal(rig.joints[0].name, 'root');
    assert.equal(rig.joints[0].parentIndex, -1);
    assert.equal(rig.joints[1].name, 'tip');
    assert.equal(rig.joints[1].parentIndex, 0);
    approxEqual(rig.joints[1].invBind[7], -0.5, 1e-5, 'tip invBind ty');

    // Every vertex's uint8 weights must sum strictly to 255
    for (let v = 0; v < rig.vertexCount; v++) {
      const s = rig.boneWt[v * 4] + rig.boneWt[v * 4 + 1] + rig.boneWt[v * 4 + 2] + rig.boneWt[v * 4 + 3];
      assert.equal(s, 255, `vertex ${v} weight sum must be 255`);
    }

    assert.deepEqual(rig.clips, ['wave']);
    const osmaPath = path.join(animsDir, 'wave.osma');
    assert.ok(fs.existsSync(osmaPath), 'expected wave.osma output');
    const osmaBuf = fs.readFileSync(osmaPath);
    const vOsma = validateOsma(osmaBuf);
    assert.equal(vOsma.ok, true, vOsma.error);
    const clip = decodeOsma(osmaBuf);
    assert.equal(clip.jointMode, 1);
    assert.deepEqual(clip.joints, ['tip']);
    assert.ok(clip.frames >= 2);
    // Final frame should reflect translation (0.25, 0.75, 0) and 90° Z rotation
    const last = (clip.frames - 1) * 12;
    approxEqual(clip.poses[last + 3], 0.25, 1e-4, 'final tx');
    approxEqual(clip.poses[last + 7], 0.75, 1e-4, 'final ty');
    approxEqual(clip.poses[last + 0], 0.0, 1e-4, 'final m00 (cos 90)');
    approxEqual(clip.poses[last + 1], -1.0, 1e-4, 'final m01 (-sin 90)');
    approxEqual(clip.poses[last + 4], 1.0, 1e-4, 'final m10 (sin 90)');
  });
});

test('CLI convert-glb supports .gltf with embedded data-URI .bin', () => {
  withTempDir((tmp) => {
    const { gltf } = buildMinimalSkinnedGltf({ useEmbeddedUri: true });
    const gltfPath = path.join(tmp, 'embedded.gltf');
    const osmmPath = path.join(tmp, 'embedded.osmm');
    fs.writeFileSync(gltfPath, JSON.stringify(gltf));

    execFileSync(process.execPath, [SDK_CLI, 'convert-glb', gltfPath, '--out', osmmPath], { encoding: 'utf8' });

    const rig = decodeOsmm(fs.readFileSync(osmmPath));
    assert.equal(rig.version, 2);
    assert.equal(rig.jointCount, 2);
    assert.equal(rig.vertexCount, 3);
    assert.ok(fs.existsSync(path.join(tmp, 'wave.osma')));
    assert.equal(validateOsma(fs.readFileSync(path.join(tmp, 'wave.osma'))).ok, true);
  });
});

test('CLI compile-anim compiles JSON clip into valid .osma', () => {
  withTempDir((tmp) => {
    const inJson = path.join(tmp, 'idle.json');
    const outOsma = path.join(tmp, 'idle.osma');
    fs.writeFileSync(
      inJson,
      JSON.stringify({
        fps: 12,
        loop: true,
        jointMode: 0,
        strideFt: 0,
        joints: [0],
        poses: [[makeIdentity3x4(0, 0, 0)], [makeIdentity3x4(0, 0.1, 0)]],
      }),
    );

    execFileSync(process.execPath, [SDK_CLI, 'compile-anim', inJson, '--out', outOsma], { encoding: 'utf8' });
    const osmaBuf = fs.readFileSync(outOsma);
    const v = validateOsma(osmaBuf);
    assert.equal(v.ok, true, v.error);
    const dec = decodeOsma(osmaBuf);
    assert.equal(dec.fps, 12);
    assert.equal(dec.frames, 2);
    approxEqual(dec.poses[12 + 7], 0.1, 1e-5);
  });
});

test('osm-sdk validate enforces 200,000 tris/pack cap, validates .osma, and rejects nested subdirs in asset packs', () => {
  withTempDir((tmp) => {
    // 5 static meshes of 40,001 tris each = 200,005 tris (> 200,000 pack cap)
    const dir = path.join(tmp, 'toobig');
    fs.mkdirSync(dir);
    const files = {};
    const nodes = [];
    for (let i = 0; i < 5; i++) {
      const name = `m${i}.osmm`;
      const buf = buildOsmmV1(40001);
      fs.writeFileSync(path.join(dir, name), buf);
      files[name] = sha256(buf);
      nodes.push({ name: `n${i}`, mesh: name });
    }
    const modelsJson = Buffer.from(JSON.stringify({ rigs: [{ id: 'big_rig', nodes }] }, null, 2));
    fs.writeFileSync(path.join(dir, 'models.json'), modelsJson);
    files['models.json'] = sha256(modelsJson);
    fs.writeFileSync(
      path.join(dir, 'mod.json'),
      JSON.stringify({
        id: 'toobig',
        name: 'Too Big',
        description: 'Exceeds pack triangle cap.',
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
        files,
      }, null, 2),
    );
    const res = validateMod(dir);
    assert.equal(res.ok, false);
    assert.ok(res.errors.some((e) => /200000|200005|triangle/i.test(e)), `unexpected errors: ${res.errors.join('; ')}`);

    // Bad .osma in an npc pack is rejected
    const npcDir = path.join(tmp, 'badnpc');
    fs.mkdirSync(npcDir);
    const badClip = Buffer.from('NOTOSMA!');
    fs.writeFileSync(path.join(npcDir, 'anim_idle.osma'), badClip);
    const npcPack = Buffer.from(JSON.stringify({
      id: 'badnpc',
      name: 'Bad NPC',
      version: '1.0.0',
      clips: { idle: 'anim_idle.osma' },
    }));
    fs.writeFileSync(path.join(npcDir, 'npc-pack.json'), npcPack);
    fs.writeFileSync(
      path.join(npcDir, 'mod.json'),
      JSON.stringify({
        id: 'badnpc',
        name: 'Bad NPC',
        description: 'Contains invalid clip.',
        version: '1.0.0',
        api: [1, 3],
        kind: 'assets',
        pack_type: 'npc',
        displays: [],
        uses: [],
        native: null,
        preview: null,
        options: [],
        mixins: [],
        files: {
          'anim_idle.osma': sha256(badClip),
          'npc-pack.json': sha256(npcPack),
        },
      }, null, 2),
    );
    const npcRes = validateMod(npcDir);
    assert.equal(npcRes.ok, false);
    assert.ok(npcRes.errors.some((e) => /osma|magic/i.test(e)), `unexpected errors: ${npcRes.errors.join('; ')}`);

    // Nested subdirectory in an asset pack is rejected
    fs.mkdirSync(path.join(npcDir, 'nested'));
    const nestedRes = validateMod(npcDir);
    assert.equal(nestedRes.ok, false);
    assert.ok(nestedRes.errors.some((e) => /subdirector|flat|nested/i.test(e)), `unexpected errors: ${nestedRes.errors.join('; ')}`);
  });
});

test('Fix Round 1: high-bit magic spoofing, strict weight sum 255, non-zero reserved, and float32 narrowing', () => {
  const rig = makeQuadRig();
  const baseOsmm = encodeOsmmV2(rig);
  const vc = 4;
  const ic = 6;
  const boneWtOffset = 24 + vc * 32 + ic * 4 + vc * 4;
  const jointsOffset = boneWtOffset + vc * 4;

  // High-bit spoofed OSMM magic [0xCF, 0xD3, 0xCD, 0xCD] (ASCII MSB set on "OSMM")
  const spoofOsmm = Buffer.from(baseOsmm);
  spoofOsmm[0] = 0xcf;
  spoofOsmm[1] = 0xd3;
  spoofOsmm[2] = 0xcd;
  spoofOsmm[3] = 0xcd;
  assert.equal(validateOsmm(spoofOsmm).ok, false);

  // Strict weight sum: 254 and 256 must both be rejected
  const sum254 = Buffer.from(baseOsmm);
  sum254[boneWtOffset] = 254;
  sum254[boneWtOffset + 1] = 0;
  sum254[boneWtOffset + 2] = 0;
  sum254[boneWtOffset + 3] = 0;
  assert.equal(validateOsmm(sum254).ok, false);
  assert.match(validateOsmm(sum254).error, /254/);

  const sum256 = Buffer.from(baseOsmm);
  sum256[boneWtOffset] = 255;
  sum256[boneWtOffset + 1] = 1;
  sum256[boneWtOffset + 2] = 0;
  sum256[boneWtOffset + 3] = 0;
  assert.equal(validateOsmm(sum256).ok, false);
  assert.match(validateOsmm(sum256).error, /256/);

  // Non-zero joint reserved field
  const badResOsmm = Buffer.from(baseOsmm);
  badResOsmm.writeInt16LE(1, jointsOffset + 34);
  assert.equal(validateOsmm(badResOsmm).ok, false);
  assert.match(validateOsmm(badResOsmm).error, /reserved/i);

  // Float64 -> Float32 overflow in encodeOsmmV2
  const overflowRig = makeQuadRig();
  overflowRig.positions[0] = 1e40;
  assert.throws(() => encodeOsmmV2(overflowRig), /float32|overflow/i);

  // OSMA high-bit spoofed magic [0xCF, 0x53, 0x4D, 0x41]
  const baseOsma = encodeOsma({
    fps: 30,
    loop: true,
    jointMode: 0,
    strideFt: 0,
    joints: [0],
    poses: [[makeIdentity3x4()]],
  });
  const spoofOsma = Buffer.from(baseOsma);
  spoofOsma[0] = 0xcf;
  spoofOsma[1] = 0x53;
  spoofOsma[2] = 0x4d;
  spoofOsma[3] = 0x41;
  assert.equal(validateOsma(spoofOsma).ok, false);

  // OSMA non-zero header reserved field
  const badResOsma = Buffer.from(baseOsma);
  badResOsma.writeUInt16LE(1, 22);
  assert.equal(validateOsma(badResOsma).ok, false);
  assert.match(validateOsma(badResOsma).error, /reserved/i);

  // OSMA float64 -> float32 narrowing guards (fps underflow to 0, fps overflow to Inf, pose overflow to Inf)
  assert.throws(() => encodeOsma({ fps: 1e-46, joints: [0], poses: [[makeIdentity3x4()]] }), /float32|fps/i);
  assert.throws(() => encodeOsma({ fps: 1e40, joints: [0], poses: [[makeIdentity3x4()]] }), /float32|fps/i);
  assert.throws(() => encodeOsma({ fps: 30, joints: [0], poses: [[makeIdentity3x4(1e40, 0, 0)]] }), /float32|overflow/i);

  // isFlatFilename rejects Windows drive-relative prefixes
  assert.equal(isFlatFilename('C:foo.png'), false);
  assert.equal(isFlatFilename('d:bar.osmm'), false);
  assert.equal(isFlatFilename('sub/foo.png'), false);
  assert.equal(isFlatFilename('sub\\foo.png'), false);
  assert.equal(isFlatFilename('..'), false);
  assert.equal(isFlatFilename('rig_service_droid.osmm'), true);
});

test('Fix Round 1: sibling .bin .gltf, ../ traversal rejection, and glTF validator guards', () => {
  withTempDir((tmp) => {
    // Valid sibling .bin .gltf
    const { gltf, binBuf } = buildMinimalSkinnedGltf({ useEmbeddedUri: false, binFileName: 'mesh.bin' });
    const gltfPath = path.join(tmp, 'sibling.gltf');
    const osmmPath = path.join(tmp, 'sibling.osmm');
    fs.writeFileSync(path.join(tmp, 'mesh.bin'), binBuf);
    fs.writeFileSync(gltfPath, JSON.stringify(gltf));
    const res = convertGlb(gltfPath, osmmPath);
    assert.equal(res.jointCount, 2);
    assert.equal(validateOsmm(fs.readFileSync(osmmPath)).ok, true);

    // ../ buffer URI traversal rejected
    const escGltf = structuredClone(gltf);
    escGltf.buffers[0].uri = '../escape.bin';
    const escPath = path.join(tmp, 'escape.gltf');
    fs.writeFileSync(escPath, JSON.stringify(escGltf));
    assert.throws(() => convertGlb(escPath, path.join(tmp, 'esc.osmm')), /escapes/i);

    // Duplicate node index in skin.joints rejected
    const dupJointGltf = structuredClone(gltf);
    dupJointGltf.skins[0].joints = [0, 0];
    const dupPath = path.join(tmp, 'dup.gltf');
    fs.writeFileSync(dupPath, JSON.stringify(dupJointGltf));
    assert.throws(() => convertGlb(dupPath, path.join(tmp, 'dup.osmm')), /duplicate/i);

    // Invalid byteStride: 0 rejected
    const badStrideGltf = structuredClone(gltf);
    badStrideGltf.bufferViews[0].byteStride = 0;
    const badStridePath = path.join(tmp, 'stride.gltf');
    fs.writeFileSync(badStridePath, JSON.stringify(badStrideGltf));
    assert.throws(() => convertGlb(badStridePath, path.join(tmp, 'stride.osmm')), /byteStride/i);

    // Out-of-range local triangle index rejected
    const badIdxBin = Buffer.from(binBuf);
    badIdxBin.writeUInt16LE(99, gltf.bufferViews[3].byteOffset);
    fs.writeFileSync(path.join(tmp, 'badidx.bin'), badIdxBin);
    const badIdxGltf = structuredClone(gltf);
    badIdxGltf.buffers[0].uri = 'badidx.bin';
    const badIdxPath = path.join(tmp, 'badidx.gltf');
    fs.writeFileSync(badIdxPath, JSON.stringify(badIdxGltf));
    assert.throws(() => convertGlb(badIdxPath, path.join(tmp, 'badidx.osmm')), /out of range/i);
  });
});

test('Fix Round 1: parent-after-child reordering, node.matrix TRS, STEP and CUBICSPLINE sampling', () => {
  withTempDir((tmp) => {
    const chunks = [];
    let offset = 0;
    const push = (arr) => {
      const pad = (4 - (offset % 4)) % 4;
      if (pad > 0) { chunks.push(Buffer.alloc(pad)); offset += pad; }
      const byteOffset = offset;
      const raw = Buffer.from(arr.buffer, arr.byteOffset, arr.byteLength);
      chunks.push(raw);
      offset += raw.length;
      return { buffer: 0, byteOffset, byteLength: raw.length };
    };

    const positions = new Float32Array([0, 0, 0, 1, 0, 0, 0, 1, 0]);
    const indices = new Uint16Array([0, 1, 2]);
    // joint slot 0 in skin.joints is "child" (node 1), slot 1 is "parent" (node 0)
    const joints0 = new Uint8Array([0, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0]);
    const weights0 = new Float32Array([1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0]);
    // invBind order matches skin.joints: [child, parent]
    const invBind = new Float32Array([
      1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 2, 0, 0, 1, // child tx=2
      1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 5, 0, 0, 1, // parent tx=5
    ]);
    const times = new Float32Array([0, 1]);
    // STEP translation for child
    const stepPos = new Float32Array([1, 0, 0, 9, 0, 0]);
    // CUBICSPLINE translation for child: [inTan0, val0, outTan0, inTan1, val1, outTan1]
    const cubicPos = new Float32Array([
      0, 0, 0, 0, 0, 0, 0, 0, 0,
      0, 0, 0, 10, 0, 0, 0, 0, 0,
    ]);

    const bufferViews = [
      push(positions),
      push(indices),
      push(joints0),
      push(weights0),
      push(invBind),
      push(times),
      push(stepPos),
      push(cubicPos),
    ];
    const binBuf = Buffer.concat(chunks);
    // Column-major 4x4 node.matrix for parent: scale (2,3,4), translate (7,8,9), identity rotation
    const parentMatrix = [
      2, 0, 0, 0,
      0, 3, 0, 0,
      0, 0, 4, 0,
      7, 8, 9, 1,
    ];
    const gltf = {
      asset: { version: '2.0' },
      buffers: [{ byteLength: binBuf.length, uri: `data:application/octet-stream;base64,${binBuf.toString('base64')}` }],
      bufferViews,
      accessors: [
        { bufferView: 0, componentType: 5126, count: 3, type: 'VEC3' },
        { bufferView: 1, componentType: 5123, count: 3, type: 'SCALAR' },
        { bufferView: 2, componentType: 5121, count: 3, type: 'VEC4' },
        { bufferView: 3, componentType: 5126, count: 3, type: 'VEC4' },
        { bufferView: 4, componentType: 5126, count: 2, type: 'MAT4' },
        { bufferView: 5, componentType: 5126, count: 2, type: 'SCALAR' },
        { bufferView: 6, componentType: 5126, count: 2, type: 'VEC3' },
        { bufferView: 7, componentType: 5126, count: 6, type: 'VEC3' },
      ],
      meshes: [{
        primitives: [{ attributes: { POSITION: 0, JOINTS_0: 2, WEIGHTS_0: 3 }, indices: 1, mode: 4 }],
      }],
      skins: [{ joints: [1, 0], inverseBindMatrices: 4 }], // child (1) before parent (0)!
      nodes: [
        { name: 'parent', children: [1], matrix: parentMatrix },
        { name: 'child', translation: [0, 1, 0] },
        { name: 'mesh', mesh: 0, skin: 0 },
      ],
      animations: [
        {
          name: 'step_clip',
          samplers: [{ input: 5, interpolation: 'STEP', output: 6 }],
          channels: [{ sampler: 0, target: { node: 1, path: 'translation' } }],
        },
        {
          name: 'cubic_clip',
          samplers: [{ input: 5, interpolation: 'CUBICSPLINE', output: 7 }],
          channels: [{ sampler: 0, target: { node: 1, path: 'translation' } }],
        },
      ],
    };

    const gltfPath = path.join(tmp, 'reorder.gltf');
    const osmmPath = path.join(tmp, 'reorder.osmm');
    fs.writeFileSync(gltfPath, JSON.stringify(gltf));
    convertGlb(gltfPath, osmmPath, { up: 'z', scale: 1 });

    const rig = decodeOsmm(fs.readFileSync(osmmPath));
    assert.equal(rig.joints[0].name, 'parent');
    assert.equal(rig.joints[0].parentIndex, -1);
    assert.equal(rig.joints[1].name, 'child');
    assert.equal(rig.joints[1].parentIndex, 0);
    // invBind stayed aligned after reorder
    approxEqual(rig.joints[0].invBind[3], 5, 1e-5, 'parent invBind tx');
    approxEqual(rig.joints[1].invBind[3], 2, 1e-5, 'child invBind tx');
    // JOINTS_0 remapped (v0 was old 0 = child -> now 1; v1 was old 1 = parent -> now 0)
    assert.equal(rig.boneIdx[0], 1);
    assert.equal(rig.boneIdx[4], 0);
    // node.matrix decomposed cleanly into TRS
    approxEqual(rig.joints[0].restPos[0], 7, 1e-5, 'parent pos x');
    approxEqual(rig.joints[0].restPos[1], 8, 1e-5, 'parent pos y');
    approxEqual(rig.joints[0].restPos[2], 9, 1e-5, 'parent pos z');
    approxEqual(rig.joints[0].restScale[0], 2, 1e-5, 'parent scale x');
    approxEqual(rig.joints[0].restScale[1], 3, 1e-5, 'parent scale y');
    approxEqual(rig.joints[0].restScale[2], 4, 1e-5, 'parent scale z');
    approxEqual(rig.joints[0].restRot[3], 1, 1e-5, 'parent rot w');

    // STEP mid-frame holds frame 0 value (tx = 1), end frame holds 9
    const stepClip = decodeOsma(fs.readFileSync(path.join(tmp, 'step_clip.osma')));
    const midStep = Math.floor(stepClip.frames / 2) * 12;
    approxEqual(stepClip.poses[midStep + 3], 1, 1e-5, 'STEP mid tx');
    approxEqual(stepClip.poses[(stepClip.frames - 1) * 12 + 3], 9, 1e-5, 'STEP end tx');

    // CUBICSPLINE with zero tangents at t=0.5 gives smoothstep(0.5) * 10 = 5.0
    const cubicClip = decodeOsma(fs.readFileSync(path.join(tmp, 'cubic_clip.osma')));
    const midFrame = 15; // 15/30 = 0.5s
    approxEqual(cubicClip.poses[midFrame * 12 + 3], 5.0, 1e-4, 'CUBICSPLINE mid tx');
    approxEqual(cubicClip.poses[(cubicClip.frames - 1) * 12 + 3], 10.0, 1e-4, 'CUBICSPLINE end tx');
  });
});

test('Fix Round 1: case-insensitive triangle dedup and pre-read oversized file rejection', () => {
  withTempDir((tmp) => {
    // One 120,000-tri v1 mesh referenced twice with different case must NOT double-count to 240,000
    const dir = path.join(tmp, 'casepack');
    fs.mkdirSync(dir);
    const meshBuf = buildOsmmV1(120000);
    fs.writeFileSync(path.join(dir, 'mesh.osmm'), meshBuf);
    const modelsJson = Buffer.from(JSON.stringify({
      rigs: [{ id: 'r1', nodes: [{ name: 'a', mesh: 'mesh.osmm' }, { name: 'b', mesh: 'MESH.OSMM' }] }],
    }));
    fs.writeFileSync(path.join(dir, 'models.json'), modelsJson);
    fs.writeFileSync(
      path.join(dir, 'mod.json'),
      JSON.stringify({
        id: 'casepack',
        name: 'Case Pack',
        description: 'Checks case-insensitive mesh dedup.',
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
        files: {
          'mesh.osmm': sha256(meshBuf),
          'models.json': sha256(modelsJson),
        },
      }),
    );
    const res = validateMod(dir);
    assert.ok(
      !res.errors.some((e) => /200000|240000|triangle/i.test(e)),
      `must not double-count triangles across case variants: ${res.errors.join('; ')}`,
    );

    // Oversized > 4 MB .osmm / .osma rejected cleanly via stat pre-check
    const bigDir = path.join(tmp, 'bigpack');
    fs.mkdirSync(bigDir);
    const bigBuf = Buffer.alloc(4 * 1024 * 1024 + 1);
    fs.writeFileSync(path.join(bigDir, 'huge.osmm'), bigBuf);
    fs.writeFileSync(path.join(bigDir, 'huge.osma'), bigBuf);
    fs.writeFileSync(
      path.join(bigDir, 'mod.json'),
      JSON.stringify({
        id: 'bigpack',
        name: 'Big Pack',
        description: 'Exceeds 4 MB file cap.',
        version: '1.0.0',
        api: [1, 3],
        kind: 'assets',
        pack_type: 'npc',
        displays: [],
        uses: [],
        native: null,
        preview: null,
        options: [],
        mixins: [],
        files: {},
      }),
    );
    const bigRes = validateMod(bigDir);
    assert.equal(bigRes.ok, false);
    assert.ok(bigRes.errors.some((e) => e.includes('huge.osmm') && /4 MB/i.test(e)));
    assert.ok(bigRes.errors.some((e) => e.includes('huge.osma') && /4 MB/i.test(e)));
  });
});

test('readAccessor rejects out-of-bounds zero-count accessor and convertGlb rejects bad intermediate timestamps', () => {
  withTempDir((tmp) => {
    const { gltf, binBuf } = buildMinimalSkinnedGltf({ useEmbeddedUri: false, binFileName: 'mesh.bin' });
    fs.writeFileSync(path.join(tmp, 'mesh.bin'), binBuf);

    // Zero-count accessor whose byteOffset exceeds bufferView byteLength must be rejected.
    const oobGltf = structuredClone(gltf);
    oobGltf.accessors.push({
      bufferView: 7,
      byteOffset: oobGltf.bufferViews[7].byteLength + 4,
      componentType: 5126,
      count: 0,
      type: 'SCALAR',
    });
    oobGltf.animations[0].samplers[0].input = oobGltf.accessors.length - 1;
    const oobPath = path.join(tmp, 'oob_zero.gltf');
    fs.writeFileSync(oobPath, JSON.stringify(oobGltf));
    assert.throws(() => convertGlb(oobPath, path.join(tmp, 'oob_zero.osmm')), /exceeds bufferView bounds/i);

    // Helper to build a glTF with custom 3-keyframe timestamps in sampler 0.
    const makeWithTimes = (timesArr, tag) => {
      const tBuf = Buffer.from(new Float32Array(timesArr).buffer);
      const vBuf = Buffer.from(new Float32Array([0, 0, 0, 0, 0.5, 0, 0, 1, 0]).buffer);
      const merged = Buffer.concat([binBuf, tBuf, vBuf]);
      const binName = `${tag}.bin`;
      fs.writeFileSync(path.join(tmp, binName), merged);
      const g = structuredClone(gltf);
      g.buffers[0] = { byteLength: merged.length, uri: binName };
      const tViewIdx = g.bufferViews.length;
      g.bufferViews.push({ buffer: 0, byteOffset: binBuf.length, byteLength: tBuf.length });
      const vViewIdx = g.bufferViews.length;
      g.bufferViews.push({ buffer: 0, byteOffset: binBuf.length + tBuf.length, byteLength: vBuf.length });
      const tAccIdx = g.accessors.length;
      g.accessors.push({ bufferView: tViewIdx, componentType: 5126, count: 3, type: 'SCALAR' });
      const vAccIdx = g.accessors.length;
      g.accessors.push({ bufferView: vViewIdx, componentType: 5126, count: 3, type: 'VEC3' });
      g.animations[0].samplers[0] = { input: tAccIdx, interpolation: 'LINEAR', output: vAccIdx };
      const gPath = path.join(tmp, `${tag}.gltf`);
      fs.writeFileSync(gPath, JSON.stringify(g));
      return gPath;
    };

    assert.throws(
      () => convertGlb(makeWithTimes([0, Number.NaN, 1.0], 'nan_time'), path.join(tmp, 'nan_time.osmm')),
      /invalid keyframe timestamp/i,
    );
    assert.throws(
      () => convertGlb(makeWithTimes([0, 0.8, 0.4], 'non_mono'), path.join(tmp, 'non_mono.osmm')),
      /non-monotonic keyframe timestamp/i,
    );
    assert.throws(
      () => convertGlb(makeWithTimes([-0.1, 0.2, 0.5], 'neg_time'), path.join(tmp, 'neg_time.osmm')),
      /invalid keyframe timestamp/i,
    );
  });
});
