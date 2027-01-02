// SPDX-License-Identifier: MIT
// The standard body of joint_mode 0 clips: its bone names, the bones the players read, and a .glb of it to pose in Blender.
// The places of the joints are those of buildDefaultHumanStandRig in hook/src/draw/actors.cpp; the figure round them is our own.

export const METERS_PER_FOOT = 0.3048;

/** Hip height of the body clips are written for. The players multiply the travel of slot 0 by hip height / HIP_FT. */
export const HIP_FT = 2.86;

/** Slot numbers 0..60 by position. */
export const CANONICAL_BONE_NAMES = [
  'torso_waist', 'torso_1', 'torso_2', 'torso_3', 'torso_4', 'torso_5', 'torso_6',
  'head_0', 'neck_0_0', 'neck_0_1', 'neck_0_2', 'neck_0_3',
  'head_1', 'neck_1_0', 'neck_1_1', 'neck_1_2', 'neck_1_3',
  'tail_0', 'tail_1', 'tail_2', 'tail_3', 'tail_4', 'tail_5',
  'arm_p0_left_hand', 'arm_p0_left_fore', 'arm_p0_left_upper',
  'arm_p0_right_hand', 'arm_p0_right_fore', 'arm_p0_right_upper',
  'arm_p1_left_hand', 'arm_p1_left_fore', 'arm_p1_left_upper',
  'arm_p1_right_hand', 'arm_p1_right_fore', 'arm_p1_right_upper',
  'arm_p2_left_hand', 'arm_p2_left_fore', 'arm_p2_left_upper',
  'arm_p2_right_hand', 'arm_p2_right_fore', 'arm_p2_right_upper',
  'leg_p0_left_foot', 'leg_p0_left_calf', 'leg_p0_left_thigh',
  'leg_p0_right_foot', 'leg_p0_right_calf', 'leg_p0_right_thigh',
  'leg_p1_left_foot', 'leg_p1_left_calf', 'leg_p1_left_thigh',
  'leg_p1_right_foot', 'leg_p1_right_calf', 'leg_p1_right_thigh',
  'leg_p2_left_foot', 'leg_p2_left_calf', 'leg_p2_left_thigh',
  'leg_p2_right_foot', 'leg_p2_right_calf', 'leg_p2_right_thigh',
  'jaw_0', 'jaw_1',
];

/**
 * The slots both players read, each with the slot it follows (composeCanonicalFkPose, composeCanonicalFkDeltas). Everything
 * else on a figure is worked out from these: tails, second heads, further arm and leg pairs, jaws.
 */
export const PLAYED_PARENT = new Map([
  [0, -1], [1, 0], [2, 1],
  [9, 2], [8, 9], [7, 8],
  [25, 2], [24, 25], [23, 24],
  [28, 2], [27, 28], [26, 27],
  [43, 0], [42, 43], [41, 42],
  [46, 0], [45, 46], [44, 45],
]);

const SLOT_BY_NAME = new Map(CANONICAL_BONE_NAMES.map((n, i) => [n, i]));

/** The slot of a bone name or number, or -1. The ".001" Blender adds to a second copy of a name is passed over. */
export function resolveCanonicalSlot(nameOrSlot) {
  if (Number.isInteger(nameOrSlot)) return nameOrSlot >= 0 && nameOrSlot < CANONICAL_BONE_NAMES.length ? nameOrSlot : -1;
  if (typeof nameOrSlot !== 'string') return -1;
  return SLOT_BY_NAME.get(nameOrSlot.trim().toLowerCase().replace(/\.\d{3}$/, '')) ?? -1;
}

// Feet, in the axes of the body: X right, Y forward, Z up. Each bone runs from its joint to `tail`.
function bodyBones() {
  const bones = [
    { slot: 0, parent: -1, head: [0, 0, HIP_FT], tail: [0, 0, 2.4] },
    { slot: 1, parent: 0, head: [0, 0, HIP_FT], tail: [0, 0, 4.08] },
    { slot: 2, parent: 1, head: [0, 0, 4.08], tail: [0, 0, 4.7] },
    { slot: 8, parent: 2, head: [0, 0, 4.7], tail: [0, 0, 5.3] },
    { slot: 7, parent: 8, head: [0, 0, 5.3], tail: [0, 0, 6] },
  ];
  for (const [side, arm, leg] of [[-1, 23, 41], [1, 26, 44]]) {
    const a = 0.82 * side;
    const l = 0.38 * side;
    bones.push(
      { slot: arm + 2, parent: 2, head: [a, 0, 4.55], tail: [a, 0, 3.6] },
      { slot: arm + 1, parent: arm + 2, head: [a, 0, 3.6], tail: [a, 0, 2.65] },
      { slot: arm, parent: arm + 1, head: [a, 0, 2.65], tail: [a, 0, 2.2] },
      { slot: leg + 2, parent: 0, head: [l, 0, 2.95], tail: [l, 0, 1.63] },
      { slot: leg + 1, parent: leg + 2, head: [l, 0, 1.63], tail: [l, 0, 0.3] },
      { slot: leg, parent: leg + 1, head: [l, 0, 0.3], tail: [l, 0.6, 0.3] },
    );
  }
  return bones;
}

const sub = (a, b) => [a[0] - b[0], a[1] - b[1], a[2] - b[2]];
const cross = (a, b) => [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]];
const unit = (a) => {
  const l = Math.hypot(...a) || 1;
  return [a[0] / l, a[1] / l, a[2] / l];
};
/** Feet and Z up to glTF's meters and Y up. */
const toGltf = (p) => [p[0] * METERS_PER_FOOT, p[2] * METERS_PER_FOOT, -p[1] * METERS_PER_FOOT];

/** The quaternion [x, y, z, w] of a rotation given by its columns. */
function quatOfAxes(x, y, z) {
  const t = x[0] + y[1] + z[2];
  if (t > 0) {
    const s = Math.sqrt(t + 1) * 2;
    return [(y[2] - z[1]) / s, (z[0] - x[2]) / s, (x[1] - y[0]) / s, s / 4];
  }
  if (x[0] > y[1] && x[0] > z[2]) {
    const s = Math.sqrt(1 + x[0] - y[1] - z[2]) * 2;
    return [s / 4, (y[0] + x[1]) / s, (z[0] + x[2]) / s, (y[2] - z[1]) / s];
  }
  if (y[1] > z[2]) {
    const s = Math.sqrt(1 + y[1] - x[0] - z[2]) * 2;
    return [(y[0] + x[1]) / s, s / 4, (z[1] + y[2]) / s, (z[0] - x[2]) / s];
  }
  const s = Math.sqrt(1 + z[2] - x[0] - y[1]) * 2;
  return [(z[0] + x[2]) / s, (z[1] + y[2]) / s, s / 4, (x[1] - y[0]) / s];
}

/** A closed tube of flat faces from `a` to `b`: `ra`, `rb` are its half widths [across, along the other way] at the ends. */
function tube(mesh, joint, a, b, ra, rb, sides = 10) {
  const dir = unit(sub(b, a));
  const u = Math.abs(dir[0]) > 0.9 ? [0, 1, 0] : [1, 0, 0];
  const w = cross(dir, u);
  const ring = (c, r) => Array.from({ length: sides }, (_, i) => {
    const t = ((i + 0.5) / sides) * Math.PI * 2;
    return c.map((v, k) => v + u[k] * Math.cos(t) * r[0] + w[k] * Math.sin(t) * r[1]);
  });
  const low = ring(a, ra);
  const high = ring(b, rb);
  const face = (pts) => {
    const n = unit(cross(sub(pts[1], pts[0]), sub(pts[2], pts[0])));
    const base = mesh.pos.length / 3;
    for (const p of pts) {
      mesh.pos.push(...toGltf(p));
      mesh.nrm.push(n[0], n[2], -n[1]);
      mesh.joint.push(joint, 0, 0, 0);
      mesh.weight.push(1, 0, 0, 0);
    }
    for (let i = 1; i + 1 < pts.length; i++) mesh.idx.push(base, base + i, base + i + 1);
  };
  for (let i = 0; i < sides; i++) {
    const j = (i + 1) % sides;
    face([low[i], low[j], high[j], high[i]]);
  }
  face([...low].reverse());
  face(high);
}

function buildFigure(indexOfSlot) {
  const body = { pos: [], nrm: [], joint: [], weight: [], idx: [] };
  const marks = { pos: [], nrm: [], joint: [], weight: [], idx: [] };
  const on = (slot) => indexOfSlot.get(slot);
  tube(body, on(0), [0, 0, 2.35], [0, 0, 3], [0.5, 0.32], [0.48, 0.32]);
  tube(body, on(1), [0, 0, 3], [0, 0, 4.02], [0.44, 0.28], [0.58, 0.34]);
  tube(body, on(2), [0, 0, 4.02], [0, 0, 4.72], [0.6, 0.35], [0.42, 0.24]);
  tube(body, on(8), [0, 0, 4.72], [0, 0, 5.2], [0.17, 0.17], [0.16, 0.16]);
  tube(body, on(7), [0, 0, 5.15], [0, 0, 5.55], [0.2, 0.24], [0.34, 0.38]);
  tube(body, on(7), [0, 0, 5.55], [0, 0, 6], [0.34, 0.38], [0.2, 0.24]);
  tube(marks, on(7), [-0.24, 0.35, 5.55], [0.24, 0.35, 5.55], [0.07, 0.07], [0.07, 0.07]);
  for (const [side, arm, leg] of [[-1, 23, 41], [1, 26, 44]]) {
    const a = 0.82 * side;
    const l = 0.38 * side;
    tube(body, on(arm + 2), [a, 0, 4.72], [a, 0, 3.64], [0.18, 0.2], [0.14, 0.15]);
    tube(body, on(arm + 1), [a, 0, 3.56], [a, 0, 2.68], [0.14, 0.15], [0.1, 0.11]);
    tube(side > 0 ? marks : body, on(arm), [a, 0, 2.62], [a, 0, 2.12], [0.07, 0.13], [0.05, 0.1]);
    tube(body, on(leg + 2), [l, 0, 2.75], [l, 0, 1.68], [0.26, 0.28], [0.18, 0.19]);
    tube(body, on(leg + 1), [l, 0, 1.58], [l, 0, 0.34], [0.18, 0.19], [0.12, 0.13]);
    tube(body, on(leg), [l, -0.22, 0.15], [l, 0.72, 0.12], [0.16, 0.15], [0.14, 0.1]);
  }
  return [body, marks];
}

/**
 * The standard body as a .glb for Blender: an armature with the 17 bones a clip can move, named and placed as the players
 * have them, standing with its arms down, and a plain figure on it. The right hand and the face are colored.
 */
export function buildStandardBodyGlb() {
  const bones = bodyBones();
  const indexOfSlot = new Map(bones.map((b, i) => [b.slot, i]));
  const axes = bones.map((b) => {
    const y = unit(sub(b.tail, b.head));
    const x = [1, 0, 0];
    return [x, y, cross(x, y)].map((v) => [v[0], v[2], -v[1]]);
  });
  const dot = (a, b) => a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
  const nodes = bones.map((b, i) => {
    const p = b.parent < 0 ? null : indexOfSlot.get(b.parent);
    const at = toGltf(b.head);
    const own = axes[i];
    const inParent = (v) => (p === null ? v : axes[p].map((a) => dot(a, v)));
    const node = {
      name: CANONICAL_BONE_NAMES[b.slot],
      translation: inParent(p === null ? at : sub(at, toGltf(bones[p].head))),
      rotation: quatOfAxes(...own.map(inParent)),
    };
    const children = bones.flatMap((c, k) => (c.parent === b.slot ? [k] : []));
    if (children.length) node.children = children;
    return node;
  });
  const armature = nodes.push({ name: 'standard_body', children: [indexOfSlot.get(0)] }) - 1;
  const figure = nodes.push({ name: 'figure', mesh: 0, skin: 0 }) - 1;
  nodes[armature].children.push(figure);

  const chunks = [];
  const bufferViews = [];
  const accessors = [];
  let offset = 0;
  const add = (array, type, count, target, extra = {}) => {
    const raw = Buffer.from(array.buffer, array.byteOffset, array.byteLength);
    const pad = (4 - (raw.length % 4)) % 4;
    bufferViews.push({ buffer: 0, byteOffset: offset, byteLength: raw.length, ...(target ? { target } : {}) });
    chunks.push(raw, Buffer.alloc(pad));
    offset += raw.length + pad;
    const componentType = array instanceof Float32Array ? 5126 : array instanceof Uint16Array ? 5123 : 5121;
    return accessors.push({ bufferView: bufferViews.length - 1, componentType, count, type, ...extra }) - 1;
  };

  const inverse = new Float32Array(bones.length * 16);
  bones.forEach((b, i) => {
    const at = toGltf(b.head);
    axes[i].forEach((a, r) => {
      for (let c = 0; c < 3; c++) inverse[i * 16 + c * 4 + r] = a[c];
      inverse[i * 16 + 12 + r] = -dot(a, at);
    });
    inverse[i * 16 + 15] = 1;
  });

  const primitives = buildFigure(indexOfSlot).map((m, material) => {
    const n = m.pos.length / 3;
    const pos = new Float32Array(m.pos);
    const bound = (pick) => [0, 1, 2].map((k) => pick(...Array.from({ length: n }, (_, v) => pos[v * 3 + k])));
    return {
      attributes: {
        POSITION: add(pos, 'VEC3', n, 34962, { min: bound(Math.min), max: bound(Math.max) }),
        NORMAL: add(new Float32Array(m.nrm), 'VEC3', n, 34962),
        JOINTS_0: add(new Uint8Array(m.joint), 'VEC4', n, 34962),
        WEIGHTS_0: add(new Float32Array(m.weight), 'VEC4', n, 34962),
      },
      indices: add(new Uint16Array(m.idx), 'SCALAR', m.idx.length, 34963),
      material,
    };
  });
  const inverseBindMatrices = add(inverse, 'MAT4', bones.length);
  const material = (name, color) => ({ name, pbrMetallicRoughness: { baseColorFactor: [...color, 1], metallicFactor: 0, roughnessFactor: 0.8 } });
  const bin = Buffer.concat(chunks);
  const gltf = {
    asset: { version: '2.0', generator: 'osm-sdk standard-body' },
    scene: 0,
    scenes: [{ nodes: [armature] }],
    nodes,
    meshes: [{ name: 'figure', primitives }],
    materials: [material('body', [0.55, 0.57, 0.6]), material('front_and_right_hand', [0.9, 0.35, 0.08])],
    skins: [{ name: 'standard_body', joints: bones.map((_, i) => i), skeleton: indexOfSlot.get(0), inverseBindMatrices }],
    buffers: [{ byteLength: bin.length }],
    bufferViews,
    accessors,
  };
  const text = Buffer.from(JSON.stringify(gltf));
  const json = Buffer.concat([text, Buffer.alloc((4 - (text.length % 4)) % 4, 0x20)]);
  const head = Buffer.alloc(20);
  head.write('glTF', 0, 'ascii');
  head.writeUInt32LE(2, 4);
  head.writeUInt32LE(28 + json.length + bin.length, 8);
  head.writeUInt32LE(json.length, 12);
  head.write('JSON', 16, 'ascii');
  const binHead = Buffer.alloc(8);
  binHead.writeUInt32LE(bin.length, 0);
  binHead.write('BIN\0', 4, 'ascii');
  return Buffer.concat([head, json, binHead, bin]);
}
