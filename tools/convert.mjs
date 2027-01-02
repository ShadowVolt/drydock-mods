// SPDX-License-Identifier: MIT
// glTF 2.0 and hand-written JSON into .osmm and .osma: what osm-sdk.mjs runs for convert-glb and compile-anim.
import { existsSync, mkdirSync, readdirSync, readFileSync, writeFileSync } from 'node:fs';
import { basename, dirname, isAbsolute, join, relative, resolve, sep } from 'node:path';
import { encodeOsma, OSMA_LIMITS, validateOsma } from './osma.mjs';
import { decodeOsmm, encodeOsmmV1, encodeOsmmV2, normalizeWeights4, OSMM_LIMITS, validateOsmm } from './osmm.mjs';
import {
  CANONICAL_BONE_NAMES,
  HIP_FT,
  METERS_PER_FOOT,
  PLAYED_PARENT,
  resolveCanonicalSlot,
} from './standard-body.mjs';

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
  if (rel === '..' || rel.startsWith('..' + sep) || isAbsolute(rel)) {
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
    .replace(/^[_-]+|_+$/g, '')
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

// ---------------------------------------------------------------- Places. Every matrix here is a row-major 3x4, as the formats store them.

const IDENTITY_3X4 = [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0];

function mul3x4(a, b) {
  const out = new Array(12);
  for (let r = 0; r < 12; r += 4) {
    for (let c = 0; c < 4; c++) {
      out[r + c] = a[r] * b[c] + a[r + 1] * b[4 + c] + a[r + 2] * b[8 + c] + (c === 3 ? a[r + 3] : 0);
    }
  }
  return out;
}

/** The cofactors of the 3x3 part: what turns normals, up to length and, for a mirrored matrix, sign. */
function cofactors(m) {
  return [
    m[5] * m[10] - m[6] * m[9], m[6] * m[8] - m[4] * m[10], m[4] * m[9] - m[5] * m[8],
    m[2] * m[9] - m[1] * m[10], m[0] * m[10] - m[2] * m[8], m[1] * m[8] - m[0] * m[9],
    m[1] * m[6] - m[2] * m[5], m[2] * m[4] - m[0] * m[6], m[0] * m[5] - m[1] * m[4],
  ];
}

const determinant = (m, k = cofactors(m)) => m[0] * k[0] + m[1] * k[1] + m[2] * k[2];

function invert3x4(m, label) {
  const k = cofactors(m);
  const det = determinant(m, k);
  if (!Number.isFinite(det) || Math.abs(det) < 1e-18) throw new Error(`${label} has a scale of 0`);
  const r = [k[0], k[3], k[6], k[1], k[4], k[7], k[2], k[5], k[8]].map((v) => v / det);
  const t = (i) => -(r[i] * m[3] + r[i + 1] * m[7] + r[i + 2] * m[11]);
  return [r[0], r[1], r[2], t(0), r[3], r[4], r[5], t(3), r[6], r[7], r[8], t(6)];
}

const apply3x4 = (m, p) => [
  m[0] * p[0] + m[1] * p[1] + m[2] * p[2] + m[3],
  m[4] * p[0] + m[5] * p[1] + m[6] * p[2] + m[7],
  m[8] * p[0] + m[9] * p[1] + m[10] * p[2] + m[11],
];

const fromMat4Col = (m, o = 0) => [
  m[o], m[o + 4], m[o + 8], m[o + 12],
  m[o + 1], m[o + 5], m[o + 9], m[o + 13],
  m[o + 2], m[o + 6], m[o + 10], m[o + 14],
];

/** The rotation of a matrix alone, its scale and shear taken out. */
function rotationOf(m) {
  const col = (c) => [m[c], m[4 + c], m[8 + c]];
  const unit = (v) => {
    const l = Math.hypot(...v) || 1;
    return v.map((x) => x / l);
  };
  const x = unit(col(0));
  const y0 = col(1);
  const along = x[0] * y0[0] + x[1] * y0[1] + x[2] * y0[2];
  const y = unit(y0.map((v, i) => v - along * x[i]));
  const z = [x[1] * y[2] - x[2] * y[1], x[2] * y[0] - x[0] * y[2], x[0] * y[1] - x[1] * y[0]];
  return [x[0], y[0], z[0], 0, x[1], y[1], z[1], 0, x[2], y[2], z[2], 0];
}

/** What turns places and matrices of a glTF file into the game's: feet, X right, Y forward, Z up. */
function gameAxes(up, feetPerUnit) {
  const axis = String(up).toLowerCase();
  if (axis !== 'y' && axis !== 'z') throw new Error(`--up must be "y" or "z" (got "${up}")`);
  if (!Number.isFinite(feetPerUnit) || feetPerUnit <= 0) {
    throw new Error(`--scale must be a positive number of feet per unit (got ${feetPerUnit})`);
  }
  const s = feetPerUnit;
  if (axis === 'z') {
    return {
      point: (p) => [p[0] * s, p[1] * s, p[2] * s],
      direction: (n) => n,
      matrix: (m) => [m[0], m[1], m[2], m[3] * s, m[4], m[5], m[6], m[7] * s, m[8], m[9], m[10], m[11] * s],
    };
  }
  return {
    point: (p) => [p[0] * s, -p[2] * s, p[1] * s],
    direction: (n) => [n[0], -n[2], n[1]],
    matrix: (m) => [
      m[0], -m[2], m[1], m[3] * s,
      -m[8], m[10], -m[9], -m[11] * s,
      m[4], -m[6], m[5], m[7] * s,
    ],
  };
}

// ---------------------------------------------------------------- The scene

function readScene(gltf, buffers, axes) {
  for (const ext of gltf.extensionsRequired ?? []) {
    if (/draco|meshopt/i.test(ext)) throw new Error(`the file is compressed (${ext}); export it again with Compression off`);
  }
  const nodes = gltf.nodes ?? [];
  const parentOf = new Map();
  nodes.forEach((node, n) => {
    for (const child of node.children ?? []) {
      if (!nodes[child]) throw new Error(`glTF node[${n}] has a missing child ${child}`);
      if (parentOf.has(child)) throw new Error(`glTF node[${child}] has two parents`);
      parentOf.set(child, n);
    }
  });
  nodes.forEach((_, n) => {
    let steps = 0;
    for (let p = parentOf.get(n); p !== undefined; p = parentOf.get(p)) {
      if (++steps > nodes.length) throw new Error(`glTF node hierarchy contains a cycle at node ${n}`);
    }
  });
  const drawn = [];
  const visit = (n) => {
    drawn.push(n);
    for (const child of nodes[n].children ?? []) visit(child);
  };
  const listed = (gltf.scenes ?? [])[gltf.scene ?? 0]?.nodes;
  for (const n of listed ?? nodes.flatMap((_, i) => (parentOf.has(i) ? [] : [i]))) visit(n);
  const scene = { gltf, buffers, axes, nodes, parentOf, drawn, notes: [], pictures: new Set() };
  scene.rest = worldsOf(scene, null);
  return scene;
}

/** Where every node stands in the file's own axes: at rest, or `t` seconds into `motion`. */
function worldsOf(scene, motion, t = 0) {
  const known = new Map();
  const localOf = (n) => {
    const node = scene.nodes[n];
    const ch = motion?.channels.get(n);
    const matrix = Array.isArray(node.matrix) && node.matrix.length === 16 ? node.matrix : null;
    if (matrix && !ch) return fromMat4Col(matrix);
    const own = matrix
      ? decomposeMat4(matrix)
      : { pos: node.translation ?? [0, 0, 0], rot: node.rotation ?? [0, 0, 0, 1], scale: node.scale ?? [1, 1, 1] };
    return trsToMat3x4(
      ch?.translation ? sampleChannel(ch.translation, t) : own.pos,
      ch?.rotation ? sampleChannel(ch.rotation, t) : own.rot,
      ch?.scale ? sampleChannel(ch.scale, t) : own.scale,
    );
  };
  const worldOf = (n) => {
    let w = known.get(n);
    if (!w) {
      const p = scene.parentOf.get(n);
      w = p === undefined ? localOf(n) : mul3x4(worldOf(p), localOf(n));
      known.set(n, w);
    }
    return w;
  };
  return worldOf;
}

// ---------------------------------------------------------------- Triangles

/** A primitive's numbers as the file has them; null for loose points and edges. */
function readPrimitive(scene, prim) {
  const { gltf, buffers } = scene;
  const mode = prim.mode ?? 4;
  if (mode < 4) return null;
  if (mode !== 4) throw new Error(`unsupported primitive mode ${mode} (only TRIANGLES = 4 supported)`);
  const attrs = prim.attributes ?? {};
  if (attrs.POSITION === undefined) throw new Error('primitive is missing POSITION attribute');
  const pos = readAccessor(gltf, buffers, attrs.POSITION, 'VEC3');
  if (pos.count === 0) throw new Error('primitive POSITION accessor is empty');
  const material = gltf.materials?.[prim.material];
  const picture = material?.pbrMetallicRoughness?.baseColorTexture;
  if (picture) {
    scene.pictures.add(gltf.textures?.[picture.index]?.source);
    if (picture.extensions?.KHR_texture_transform) {
      scene.notes.push(`Material "${material.name ?? prim.material}" moves its picture with a Mapping node. Only the UV map is converted.`);
    }
  }
  const read = (name, type) => {
    if (attrs[name] === undefined) return null;
    const acc = readAccessor(gltf, buffers, attrs[name], type);
    if (acc.count !== pos.count) throw new Error(`${name} count ${acc.count} != POSITION count ${pos.count}`);
    return acc.data;
  };
  let indices;
  if (prim.indices !== undefined) {
    const acc = readAccessor(gltf, buffers, prim.indices, 'SCALAR');
    if (acc.count === 0 || acc.count % 3 !== 0) throw new Error('triangle index count must be positive and divisible by 3');
    indices = acc.data;
    for (let i = 0; i < acc.count; i++) {
      if (indices[i] >= pos.count) throw new Error(`primitive index[${i}] = ${indices[i]} out of range (0..${pos.count - 1})`);
    }
  } else {
    if (pos.count % 3 !== 0) throw new Error('non-indexed vertex count must be divisible by 3');
    indices = Array.from({ length: pos.count }, (_, i) => i);
  }
  return {
    count: pos.count,
    positions: pos.data,
    normals: read('NORMAL', 'VEC3'),
    uvs: read(`TEXCOORD_${picture?.texCoord ?? 0}`, 'VEC2'),
    joints: read('JOINTS_0', 'VEC4'),
    weights: read('WEIGHTS_0', 'VEC4'),
    indices,
  };
}

const newMesh = () => ({ positions: [], normals: [], uvs: [], indices: [], boneIdx: [], boneWt: [] });

/**
 * Adds a primitive in the game's axes, feet and V up. `placeOf(v)`: the matrix that puts vertex v in its place in the file;
 * `skinOf(v)`: its four joints and weights, for a rig.
 */
function addPrimitive(mesh, axes, prim, placeOf, skinOf = null) {
  const { positions, normals, uvs, indices } = prim;
  const at = (v) => axes.point(apply3x4(placeOf(v), [positions[v * 3], positions[v * 3 + 1], positions[v * 3 + 2]]));
  const put = (v, p, n) => {
    mesh.positions.push(...p);
    mesh.normals.push(...n);
    // glTF counts V from the top of the picture, the game from its bottom.
    mesh.uvs.push(...(uvs ? [uvs[v * 2], 1 - uvs[v * 2 + 1]] : [0, 0]));
    if (skinOf) {
      const s = skinOf(v);
      mesh.boneIdx.push(...s.joints);
      mesh.boneWt.push(...s.weights);
    }
  };
  const base = mesh.positions.length / 3;
  // A mirrored object's corners go round the other way.
  const order = determinant(placeOf(indices[0])) < 0 ? [0, 2, 1] : [0, 1, 2];
  if (!normals) {
    for (let i = 0; i < indices.length; i += 3) {
      const vs = order.map((k) => indices[i + k]);
      const ps = vs.map(at);
      const u = ps[1].map((x, k) => x - ps[0][k]);
      const w = ps[2].map((x, k) => x - ps[0][k]);
      const n = [u[1] * w[2] - u[2] * w[1], u[2] * w[0] - u[0] * w[2], u[0] * w[1] - u[1] * w[0]];
      const l = Math.hypot(...n);
      vs.forEach((v, k) => put(v, ps[k], l > 1e-12 ? n.map((x) => x / l) : [0, 0, 1]));
      mesh.indices.push(base + i, base + i + 1, base + i + 2);
    }
    return;
  }
  for (let v = 0; v < prim.count; v++) {
    const m = placeOf(v);
    const k = cofactors(m);
    const sign = determinant(m, k) < 0 ? -1 : 1;
    const [x, y, z] = [normals[v * 3], normals[v * 3 + 1], normals[v * 3 + 2]];
    const n = [0, 3, 6].map((r) => sign * (k[r] * x + k[r + 1] * y + k[r + 2] * z));
    const l = Math.hypot(...n);
    put(v, at(v), l > 1e-20 ? axes.direction(n.map((q) => q / l)) : [0, 0, 1]);
  }
  for (let i = 0; i < indices.length; i += 3) for (const k of order) mesh.indices.push(base + indices[i + k]);
}

function meshArrays(mesh) {
  return {
    positions: new Float32Array(mesh.positions),
    normals: new Float32Array(mesh.normals),
    uvs: new Float32Array(mesh.uvs),
    indices: new Uint32Array(mesh.indices),
  };
}

function writeMesh(path, buf) {
  const check = validateOsmm(buf);
  if (!check.ok) throw new Error(`generated OSMM failed validation: ${check.error}`);
  mkdirSync(dirname(path), { recursive: true });
  writeFileSync(path, buf);
}

/** The bytes of the one picture the materials show; null without one, or with several. */
function onlyPicture(scene) {
  const image = scene.pictures.size === 1 ? scene.gltf.images?.[[...scene.pictures][0]] : undefined;
  if (image?.uri) return resolveGltfBufferUri(image.uri, scene.folder);
  const view = scene.gltf.bufferViews?.[image?.bufferView];
  if (!view) return null;
  const from = view.byteOffset ?? 0;
  return scene.buffers[view.buffer].subarray(from, from + view.byteLength);
}

function meshResult(scene, version, osmmPath, mesh, jointCount, clips = [], animPaths = []) {
  if (scene.pictures.size > 1) {
    scene.notes.push(`The materials use ${scene.pictures.size} pictures, and an .osmm has one texture. Bake them into one picture, or export the objects apart.`);
  }
  const low = [Infinity, Infinity, Infinity];
  const high = [-Infinity, -Infinity, -Infinity];
  mesh.positions.forEach((v, i) => {
    low[i % 3] = Math.min(low[i % 3], v);
    high[i % 3] = Math.max(high[i % 3], v);
  });
  return {
    version,
    osmmPath,
    animPaths,
    clipNames: clips.map((c) => c.stem),
    vertexCount: mesh.positions.length / 3,
    tris: mesh.indices.length / 3,
    jointCount,
    sizeFt: high.map((v, k) => v - low[k]),
    picture: onlyPicture(scene),
    notes: scene.notes,
  };
}

// ---------------------------------------------------------------- Skins

function readSkin(scene, skinIndex) {
  const { gltf, buffers, nodes } = scene;
  const skin = gltf.skins?.[skinIndex];
  if (!skin?.joints?.length) throw new Error(`glTF skin[${skinIndex}] has no joints`);
  const known = new Set();
  skin.joints.forEach((n, pos) => {
    if (!nodes[n]) throw new Error(`glTF skin[${skinIndex}].joints[${pos}] = ${n} out of range`);
    if (known.has(n)) throw new Error(`glTF skin[${skinIndex}].joints contains duplicate node index ${n}`);
    known.add(n);
  });
  let inverse = skin.joints.map(() => IDENTITY_3X4);
  if (skin.inverseBindMatrices !== undefined) {
    const acc = readAccessor(gltf, buffers, skin.inverseBindMatrices, 'MAT4');
    if (acc.count < skin.joints.length) {
      throw new Error(`inverseBindMatrices count ${acc.count} < joint count ${skin.joints.length}`);
    }
    inverse = skin.joints.map((_, i) => fromMat4Col(acc.data, i * 16));
  }
  return { joints: skin.joints, inverse };
}

/** The joints (as places in skin.joints) of a vertex and its weights, which add up to 255. */
function vertexSkin(prim, v, jointCount) {
  const w = [0, 1, 2, 3].map((k) => {
    const x = prim.weights[v * 4 + k];
    return x < 0 && x >= -1e-5 ? 0 : x;
  });
  if (w[0] + w[1] + w[2] + w[3] === 0) return { joints: [0, 0, 0, 0], weights: [255, 0, 0, 0] };
  const weights = normalizeWeights4(...w);
  const joints = [0, 1, 2, 3].map((k) => {
    const j = Math.round(prim.joints[v * 4 + k]);
    const good = j >= 0 && j < jointCount;
    if (!good && weights[k] > 0) throw new Error(`vertex ${v} JOINTS_0[${k}] = ${j} out of range`);
    return good ? j : 0;
  });
  return { joints, weights };
}

// ---------------------------------------------------------------- Static .osmm

function convertStatic(scene, dstOsmm) {
  const { gltf, nodes, drawn, rest } = scene;
  const mesh = newMesh();
  for (const n of drawn) {
    const node = nodes[n];
    if (node.mesh === undefined) continue;
    const skin = node.skin === undefined ? null : readSkin(scene, node.skin);
    const posed = skin?.joints.map((j, i) => mul3x4(rest(j), skin.inverse[i]));
    for (const raw of gltf.meshes?.[node.mesh]?.primitives ?? []) {
      const prim = readPrimitive(scene, raw);
      if (!prim) continue;
      let placeOf = () => rest(n);
      if (skin && prim.joints && prim.weights) {
        // A model on an armature: as it stands at rest.
        placeOf = (v) => {
          const s = vertexSkin(prim, v, skin.joints.length);
          return IDENTITY_3X4.map((_, c) => s.joints.reduce((sum, j, k) => sum + (s.weights[k] / 255) * posed[j][c], 0));
        };
      }
      addPrimitive(mesh, scene.axes, prim, placeOf);
    }
  }
  if (!mesh.indices.length) throw new Error('glTF contains no triangles');
  writeMesh(dstOsmm, encodeOsmmV1(meshArrays(mesh)));
  return meshResult(scene, 1, dstOsmm, mesh, 0);
}

// ---------------------------------------------------------------- Animations

function readMotion(scene, a) {
  const { gltf, buffers, nodes } = scene;
  const anim = gltf.animations[a];
  const channels = new Map();
  let start = Infinity;
  let end = 0;
  for (const ch of anim.channels ?? []) {
    const { node, path } = ch?.target ?? {};
    if (!nodes[node] || (path !== 'translation' && path !== 'rotation' && path !== 'scale')) continue;
    const sampler = anim.samplers?.[ch.sampler];
    if (!sampler) continue;
    const interpolation = sampler.interpolation ?? 'LINEAR';
    if (interpolation !== 'LINEAR' && interpolation !== 'STEP' && interpolation !== 'CUBICSPLINE') {
      throw new Error(`animation[${a}]: unsupported interpolation "${interpolation}"`);
    }
    const times = readAccessor(gltf, buffers, sampler.input, 'SCALAR');
    const values = readAccessor(gltf, buffers, sampler.output, path === 'rotation' ? 'VEC4' : 'VEC3');
    if (times.count === 0) continue;
    const need = interpolation === 'CUBICSPLINE' ? times.count * 3 : times.count;
    if (values.count < need) throw new Error(`animation[${a}]: sampler output count ${values.count} < expected ${need}`);
    times.data.forEach((t, k) => {
      if (!Number.isFinite(t) || t < 0) throw new Error(`animation[${a}]: invalid keyframe timestamp ${t}`);
      if (k > 0 && t < times.data[k - 1]) {
        throw new Error(`animation[${a}]: non-monotonic keyframe timestamp ${t} < ${times.data[k - 1]}`);
      }
    });
    start = Math.min(start, times.data[0]);
    end = Math.max(end, times.data[times.count - 1]);
    if (!channels.has(node)) channels.set(node, {});
    channels.get(node)[path] = { path, times: times.data, values: values.data, numComp: values.numComp, interpolation };
  }
  return { name: anim.name, channels, start: Math.min(start, end), end };
}

/** The times to take poses at, from the first key to the last. */
function frameTimes(motion, fps, label) {
  const steps = motion.end > motion.start ? Math.max(1, Math.round((motion.end - motion.start) * fps)) : 0;
  if (steps + 1 > OSMA_LIMITS.maxFrames) {
    throw new Error(`${label}: frame count ${steps + 1} exceeds OSMA limit (${OSMA_LIMITS.maxFrames})`);
  }
  return Array.from({ length: steps + 1 }, (_, f) => (f === steps ? motion.end : motion.start + f / fps));
}

/** A looping clip that ends on its first pose would show that pose twice in a row, so the last one goes. */
function withoutSeam(frames, loop) {
  if (!loop || frames.length < 3) return frames;
  const last = frames[frames.length - 1];
  const same = frames[0].every((m, j) => m.every((v, i) => Math.abs(v - last[j][i]) < 1e-3));
  return same ? frames.slice(0, -1) : frames;
}

/** The clips that the other models in a model's folder name. A pack is one folder, so two models can't both have a "swing". */
function clipsOfNeighbors(dstOsmm) {
  const dir = dirname(dstOsmm);
  const names = new Set();
  for (const file of existsSync(dir) ? readdirSync(dir) : []) {
    if (!/\.osmm$/i.test(file) || file.toLowerCase() === basename(dstOsmm).toLowerCase()) continue;
    const bytes = readFileSync(join(dir, file));
    if (validateOsmm(bytes).ok) for (const name of decodeOsmm(bytes).clips ?? []) names.add(name);
  }
  return names;
}

function encodeClips(clips, { fps, loop, strideFt, jointMode }, model = '', taken = new Set()) {
  const used = new Set();
  return clips.map(({ name, label, joints, frames }, i) => {
    let stem = sanitizeClipFileStem(name, `clip_${i}`);
    if (taken.has(stem)) stem = sanitizeClipFileStem(`${model}_${stem}`, `clip_${i}`);
    if (used.has(stem)) stem = `${stem}_${i}`;
    used.add(stem);
    const buf = encodeOsma({ fps, loop, jointMode, strideFt, joints, poses: withoutSeam(frames, loop) });
    const check = validateOsma(buf);
    if (!check.ok) throw new Error(`${label}: generated "${stem}.osma" failed validation: ${check.error}`);
    return { stem, buf };
  });
}

function writeClips(dir, clips) {
  if (clips.length) mkdirSync(dir, { recursive: true });
  return clips.map(({ stem, buf }) => {
    const target = join(dir, `${stem}.osma`);
    writeFileSync(target, buf);
    return target;
  });
}

// ---------------------------------------------------------------- .osmm with bones, and its clips

function convertRig(scene, dstOsmm, animsDir, opts) {
  const { gltf, axes, nodes, parentOf, drawn, rest } = scene;
  const skinIndex = nodes.find((n) => n.mesh !== undefined && n.skin !== undefined)?.skin ?? 0;
  const skin = readSkin(scene, skinIndex);
  const jointCount = skin.joints.length;
  if (jointCount > OSMM_LIMITS.maxJoints) {
    throw new Error(`glTF skin has ${jointCount} joints (max ${OSMM_LIMITS.maxJoints})`);
  }

  // Parents first, as the format wants them.
  const placeInSkin = new Map(skin.joints.map((n, i) => [n, i]));
  const jointAbove = (n) => {
    let p = parentOf.get(n);
    while (p !== undefined && !placeInSkin.has(p)) p = parentOf.get(p);
    return p;
  };
  const sorted = [];
  const jointOf = new Map();
  const visit = (n) => {
    if (jointOf.has(n)) return;
    const p = jointAbove(n);
    if (p !== undefined) visit(p);
    jointOf.set(n, sorted.length);
    sorted.push(n);
  };
  skin.joints.forEach(visit);

  const boneLabel = (n) => `bone "${nodes[n].name ?? n}"`;
  /** A joint in its parent joint, with whatever stands between the two, or above them, in the file. */
  const localOf = (worldOf, n) => {
    const p = jointAbove(n);
    return axes.matrix(p === undefined ? worldOf(n) : mul3x4(invert3x4(worldOf(p), boneLabel(p)), worldOf(n)));
  };

  const names = new Set();
  const joints = sorted.map((n, j) => {
    let name = sanitizeIdentifier(nodes[n].name, `joint_${j}`, OSMM_LIMITS.maxJointNameBytes);
    if (names.has(name)) name = `${truncateUtf8(name, OSMM_LIMITS.maxJointNameBytes - `_${j}`.length)}_${j}`;
    names.add(name);
    const p = jointAbove(n);
    const m = localOf(rest, n);
    const trs = decomposeMat4([m[0], m[4], m[8], 0, m[1], m[5], m[9], 0, m[2], m[6], m[10], 0, m[3], m[7], m[11], 1]);
    return {
      name,
      parentIndex: p === undefined ? -1 : jointOf.get(p),
      invBind: axes.matrix(skin.inverse[placeInSkin.get(n)]),
      restPos: trs.pos,
      restRot: trs.rot,
      restScale: trs.scale,
    };
  });

  const mesh = newMesh();
  for (const n of drawn) {
    const node = nodes[n];
    if (node.mesh === undefined) continue;
    const holder = node.skin === undefined ? jointAbove(n) : undefined;
    if (node.skin !== skinIndex && holder === undefined) {
      scene.notes.push(`"${node.name ?? `node ${n}`}" isn't on the armature and was left out.`);
      continue;
    }
    for (const raw of gltf.meshes?.[node.mesh]?.primitives ?? []) {
      const prim = readPrimitive(scene, raw);
      if (!prim) continue;
      if (holder !== undefined) {
        // An object parented to a bone moves with that bone alone.
        const atBind = mul3x4(rest(holder), skin.inverse[placeInSkin.get(holder)]);
        const place = mul3x4(invert3x4(atBind, boneLabel(holder)), rest(n));
        const s = { joints: [jointOf.get(holder), 0, 0, 0], weights: [255, 0, 0, 0] };
        addPrimitive(mesh, axes, prim, () => place, () => s);
        continue;
      }
      if (!prim.joints || !prim.weights) throw new Error('primitive is missing JOINTS_0 or WEIGHTS_0 skinning attributes');
      addPrimitive(mesh, axes, prim, () => IDENTITY_3X4, (v) => {
        const s = vertexSkin(prim, v, jointCount);
        return { joints: s.joints.map((j) => jointOf.get(skin.joints[j])), weights: s.weights };
      });
    }
  }
  if (!mesh.indices.length) throw new Error('glTF contains no triangles on its armature');

  const found = [];
  (gltf.animations ?? []).forEach((_, a) => {
    const motion = readMotion(scene, a);
    const moves = (n) => {
      const above = jointAbove(n);
      for (let at = n; at !== undefined && at !== above; at = parentOf.get(at)) if (motion.channels.has(at)) return true;
      return false;
    };
    const moving = sorted.filter(moves);
    if (!moving.length) return;
    const label = `animation[${a}]`;
    const frames = frameTimes(motion, opts.fps, label).map((t) => {
      const worldOf = worldsOf(scene, motion, t);
      return moving.map((n) => localOf(worldOf, n));
    });
    found.push({ name: motion.name, label, joints: moving.map((n) => joints[jointOf.get(n)].name), frames });
  });
  const clips = encodeClips(found, { ...opts, jointMode: 1 }, basename(dstOsmm).replace(/\.osmm$/i, ''), clipsOfNeighbors(dstOsmm));

  writeMesh(dstOsmm, encodeOsmmV2({
    ...meshArrays(mesh),
    boneIdx: new Uint8Array(mesh.boneIdx),
    boneWt: new Uint8Array(mesh.boneWt),
    joints,
    clips: clips.map((c) => c.stem),
  }));
  return meshResult(scene, 2, dstOsmm, mesh, jointCount, clips, writeClips(animsDir, clips));
}

// ---------------------------------------------------------------- Clips for the standard body

/**
 * A motion as the players of joint_mode 0 want it: for each slot the change from the standing pose, in the axes of the body,
 * turning about the slot's own joint, on top of what the slot it follows does. How the file's bones lie at rest doesn't matter.
 */
function bodyFrames(scene, motion, fps, label) {
  const { axes, nodes, parentOf, rest } = scene;
  const slotOf = (n) => resolveCanonicalSlot(nodes[n]?.name);
  const top = (n) => (parentOf.has(n) ? top(parentOf.get(n)) : n);
  const first = [...motion.channels.keys()].find((n) => slotOf(n) >= 0);
  if (first === undefined) return null;
  const bones = new Map();
  nodes.forEach((_, n) => {
    if (slotOf(n) >= 0 && !bones.has(slotOf(n)) && top(n) === top(first)) bones.set(slotOf(n), n);
  });
  const slots = [...bones.keys()].filter((s) => PLAYED_PARENT.has(s)).sort((x, y) => x - y);
  const follows = new Map(slots.map((slot) => {
    let p = PLAYED_PARENT.get(slot);
    while (p >= 0 && !bones.has(p)) p = PLAYED_PARENT.get(p);
    return [slot, p];
  }));
  const standing = new Map([...bones].map(([slot, n]) => [slot, {
    joint: axes.point([rest(n)[3], rest(n)[7], rest(n)[11]]),
    undo: invert3x4(rest(n), `bone "${nodes[n].name}"`),
  }]));
  // Travel is stored for hips at HIP_FT; the players fit it to each figure's own.
  const hipZ = standing.get(0)?.joint[2] ?? 0;
  const toBody = hipZ > 0.1 ? HIP_FT / hipZ : 1;

  const unplayed = new Set();
  const frames = frameTimes(motion, fps, label).map((t) => {
    const worldOf = worldsOf(scene, motion, t);
    const moved = new Map([...bones].map(([slot, n]) => {
      const { joint, undo } = standing.get(slot);
      const change = axes.matrix(mul3x4(worldOf(n), undo));
      return [slot, { turn: rotationOf(change), joint: apply3x4(change, joint) }];
    }));
    for (const [slot, n] of bones) {
      if (PLAYED_PARENT.has(slot) || !motion.channels.has(n)) continue;
      const above = moved.get(slotOf(parentOf.get(n)))?.turn ?? IDENTITY_3X4;
      if (moved.get(slot).turn.some((v, i) => Math.abs(v - above[i]) > 1e-3)) unplayed.add(CANONICAL_BONE_NAMES[slot]);
    }
    return slots.map((slot) => {
      const own = moved.get(slot);
      const p = follows.get(slot);
      const above = p < 0 ? { turn: IDENTITY_3X4, joint: [0, 0, 0] } : moved.get(p);
      const from = p < 0 ? [0, 0, 0] : standing.get(p).joint;
      const back = invert3x4(above.turn, 'rotation');
      const reached = apply3x4(back, own.joint.map((v, k) => v - above.joint[k]));
      const pose = mul3x4(back, own.turn);
      [3, 7, 11].forEach((c, k) => {
        // The players leave out the travel of the two back slots.
        const travel = slot === 1 || slot === 2 ? 0 : (reached[k] + from[k] - standing.get(slot).joint[k]) * toBody;
        pose[c] = Math.abs(travel) < 1e-4 ? 0 : travel;
      });
      return pose;
    });
  });
  if (unplayed.size) scene.notes.push(`${label}: nothing plays ${[...unplayed].join(', ')}. Figures work those bones out themselves.`);
  // A slot a clip leaves out stands, so one that never moves needn't be in it.
  const used = slots.map((_, j) => frames.some((f) => f[j].some((v, i) => Math.abs(v - IDENTITY_3X4[i]) > 1e-4)));
  if (!slots.length) return null;
  if (!used.includes(true)) used[0] = true;
  return { joints: slots.filter((_, j) => used[j]), frames: frames.map((f) => f.filter((_, j) => used[j])) };
}

function convertBodyClips(scene, animsDir, opts) {
  const anims = scene.gltf.animations ?? [];
  if (!anims.length) throw new Error('glTF contains no animations');
  const found = anims.flatMap((_, a) => {
    const motion = readMotion(scene, a);
    const label = `animation "${motion.name ?? a}"`;
    const clip = bodyFrames(scene, motion, opts.fps, label);
    if (!clip) scene.notes.push(`${label} moves no bone of the standard body and was left out.`);
    return clip ? [{ name: motion.name, label, ...clip }] : [];
  });
  if (!found.length) {
    throw new Error('no animation moves a bone of the standard body (torso_waist, head_0, arm_p0_right_upper, ...)');
  }
  const clips = encodeClips(found, { ...opts, jointMode: 0 });
  return {
    version: 0,
    osmmPath: null,
    animPaths: writeClips(animsDir, clips),
    clipNames: clips.map((c) => c.stem),
    vertexCount: 0,
    tris: 0,
    jointCount: 0,
    sizeFt: null,
    notes: scene.notes,
  };
}

/**
 * Converts a glTF 2.0 .glb or .gltf: a model without bones into .osmm v1, one on an armature into .osmm v2 and its
 * animations into .osma, or with `canonical` the animations of the standard body alone. glTF's meters and Y up become
 * feet, X right, Y forward and Z up, and V is counted from the bottom of the picture.
 * `up`, `scale`: for files that break glTF's rule, the axis that points up and how many feet a unit is.
 * Drydock's own .glb import (packages/app/src/renderer/mods/osmm-mesh.ts) follows the same rules.
 */
export function convertGlb(
  inPath,
  outPath,
  { animsDir = null, fps = 30, staticMesh = false, canonical = false, up = 'y', scale = 1 / METERS_PER_FOOT, strideFt = 0, loop = true } = {},
) {
  if (!Number.isFinite(fps) || fps <= 0) throw new Error(`--fps must be > 0 (got ${fps})`);
  if (!Number.isFinite(strideFt) || strideFt < 0) throw new Error(`--stride-ft must be >= 0 (got ${strideFt})`);
  if (canonical && (outPath || staticMesh)) throw new Error('--canonical makes clips only; leave out --out and --static');
  if (!canonical && !outPath) throw new Error('--out <out.osmm> is missing');
  const srcPath = resolve(inPath);
  const axes = gameAxes(up, scale);
  const { gltf, buffers } = readGltfContainer(srcPath);
  const scene = readScene(gltf, buffers, axes);
  scene.folder = dirname(srcPath);
  const dstOsmm = outPath ? resolve(outPath) : null;
  const clipDir = animsDir ? resolve(animsDir) : dirname(dstOsmm ?? srcPath);
  if (canonical) return convertBodyClips(scene, clipDir, { fps, loop, strideFt });
  if (!gltf.meshes?.length) throw new Error('glTF contains no meshes');
  if (staticMesh || !gltf.skins?.length) return convertStatic(scene, dstOsmm);
  return convertRig(scene, dstOsmm, clipDir, { fps, loop, strideFt });
}

// ---------------------------------------------------------------- Clips written by hand

/** Degrees about X, then Y, then Z, each a right-handed turn about a fixed axis. */
function eulerDegToQuat([x, y, z]) {
  const half = Math.PI / 360;
  const [cx, sx] = [Math.cos(x * half), Math.sin(x * half)];
  const [cy, sy] = [Math.cos(y * half), Math.sin(y * half)];
  const [cz, sz] = [Math.cos(z * half), Math.sin(z * half)];
  return [
    sx * cy * cz - cx * sy * sz,
    cx * sy * cz + sx * cy * sz,
    cx * cy * sz - sx * sy * cz,
    cx * cy * cz + sx * sy * sz,
  ];
}

const POSE_FIELDS = ['rotDeg', 'rotQuat', 'pos', 'scale'];

/** A pose entry as position, rotation and scale: [x, y, z] in degrees, or an object of rotDeg or rotQuat, pos and scale. */
function readPose(entry, jointMode, label) {
  const e = Array.isArray(entry) ? { rotDeg: entry } : entry;
  if (!e || typeof e !== 'object') throw new Error(`${label} must be [x, y, z] in degrees or an object`);
  for (const key of Object.keys(e)) {
    if (!POSE_FIELDS.includes(key)) throw new Error(`${label}: unknown field "${key}" (one of ${POSE_FIELDS.join(', ')})`);
  }
  const numbers = (key, n) => {
    if (e[key] === undefined) return null;
    if (!Array.isArray(e[key]) || e[key].length !== n || !e[key].every(Number.isFinite)) {
      throw new Error(`${label}: ${key} must be ${n} numbers`);
    }
    return e[key];
  };
  const deg = numbers('rotDeg', 3);
  const quat = numbers('rotQuat', 4);
  const pos = numbers('pos', 3);
  const scale = numbers('scale', 3);
  if (deg && quat) throw new Error(`${label}: give rotDeg or rotQuat, not both`);
  if (jointMode === 1 && !pos) throw new Error(`${label}: a joint of your own rig needs pos, its place in its parent in feet`);
  return { pos: pos ?? [0, 0, 0], rot: deg ? eulerDegToQuat(deg) : normalizeQuat(quat ?? [0, 0, 0, 1]), scale: scale ?? [1, 1, 1] };
}

const poseMatrix = (p) => trsToMat3x4(p.pos, p.rot, p.scale);

/** Joints and poses from `keys`, easing from one key to the next. A bone a key doesn't name stands in it. */
function fillKeys({ keys, fps, loop }, jointMode) {
  if (!Array.isArray(keys) || !keys.length) throw new Error('keys must be a list of { "at": seconds, "pose": { "bone": [x, y, z] } }');
  if (!Number.isFinite(fps) || fps <= 0) throw new Error(`fps must be > 0 (got ${fps})`);
  keys.forEach((k, i) => {
    if (!Number.isFinite(k?.at) || (i === 0 ? k.at !== 0 : k.at <= keys[i - 1].at)) {
      throw new Error(`keys[${i}].at must be ${i === 0 ? '0' : `later than ${keys[i - 1].at}`}`);
    }
    if (!k.pose || typeof k.pose !== 'object' || Array.isArray(k.pose)) throw new Error(`keys[${i}].pose must name bones`);
  });
  const joints = [...new Set(keys.flatMap((k) => Object.keys(k.pose)))];
  if (!joints.length) throw new Error('keys name no bone');
  const posed = keys.map((k, i) => joints.map((j) => {
    if (k.pose[j] === undefined && jointMode === 1) throw new Error(`keys[${i}].pose leaves out "${j}"; name every joint in every key`);
    return readPose(k.pose[j] ?? {}, jointMode, `keys[${i}].pose.${j}`);
  }));
  if (keys.length === 1) return { joints, poses: [posed[0].map(poseMatrix)] };
  const end = keys[keys.length - 1].at;
  const steps = Math.max(1, Math.round(end * fps));
  if (steps + 1 > OSMA_LIMITS.maxFrames) throw new Error(`frame count ${steps + 1} exceeds OSMA limit (${OSMA_LIMITS.maxFrames})`);
  const poses = Array.from({ length: steps + 1 }, (_, f) => {
    const t = f === steps ? end : Math.min(end, f / fps);
    const next = Math.max(1, keys.findIndex((k) => k.at >= t));
    const w = 0.5 - 0.5 * Math.cos((Math.PI * (t - keys[next - 1].at)) / (keys[next].at - keys[next - 1].at));
    const mix = (x, y) => x.map((v, i) => v + (y[i] - v) * w);
    return joints.map((_, j) => {
      const a = posed[next - 1][j];
      const b = posed[next][j];
      return poseMatrix({ pos: mix(a.pos, b.pos), rot: slerpQuat(a.rot, b.rot, w), scale: mix(a.scale, b.scale) });
    });
  });
  return { joints, poses: withoutSeam(poses, loop !== false) };
}

/** Compiles a clip written as JSON, in degrees and bone names or in raw 3x4 matrices, into a validated .osma file. */
export function compileAnim(inPath, outPath) {
  const clip = JSON.parse(readFileSync(resolve(inPath), 'utf8'));
  const dstPath = resolve(outPath);
  const jointMode = clip.jointMode ?? clip.joint_mode ?? 0;
  if (clip.keys !== undefined) {
    if (clip.poses !== undefined || clip.joints !== undefined) throw new Error('give keys, or joints and poses, not both');
    Object.assign(clip, fillKeys(clip, jointMode));
  } else if (Array.isArray(clip.poses) && Array.isArray(clip.poses[0])) {
    clip.poses = clip.poses.map((frame, f) => frame.map((entry, j) =>
      (Array.isArray(entry) && entry.length !== 3 ? entry : poseMatrix(readPose(entry, jointMode, `poses[${f}][${j}]`)))));
  }
  if (jointMode === 0 && Array.isArray(clip.joints)) {
    clip.joints = clip.joints.map((j, i) => {
      const slot = resolveCanonicalSlot(j);
      if (slot < 0) throw new Error(`joints[${i}]: the standard body has no bone "${j}"`);
      return slot;
    });
    if (new Set(clip.joints).size !== clip.joints.length) throw new Error('a bone is named twice');
  }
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
