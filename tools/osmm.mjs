// SPDX-License-Identifier: MIT
// Binary codec and strict validator for OpenShores .osmm v1 (static) and v2 (skeletal) meshes (API 1.3).

const MAGIC_BYTES = Buffer.from([0x4f, 0x53, 0x4d, 0x4d]); // "OSMM"
const HEADER_V1_BYTES = 16;
const HEADER_V2_BYTES = 24;
const JOINT_NAME_BYTES = 32;
const JOINT_RECORD_BYTES = 124;
const UTF8_DECODER = new TextDecoder('utf-8', { fatal: true });
const UTF8_ENCODER = new TextEncoder();

export const OSMM_LIMITS = {
  maxJoints: 64,
  maxRigTris: 50_000,
  maxPackTris: 200_000,
  maxFileBytes: 4 * 1024 * 1024,
  maxPackBytes: 32 * 1024 * 1024,
  maxClips: 64,
  jointRecordBytes: JOINT_RECORD_BYTES,
  maxJointNameBytes: JOINT_NAME_BYTES - 1,
  maxClipNameBytes: 127,
};

function toBuffer(input) {
  if (Buffer.isBuffer(input)) return input;
  if (input instanceof Uint8Array) {
    return Buffer.from(input.buffer, input.byteOffset, input.byteLength);
  }
  throw new TypeError('expected Buffer or Uint8Array');
}

function fail(errors) {
  return { ok: false, error: errors[0], errors };
}

function readFixedCString(buf, offset, width, label) {
  const slice = buf.subarray(offset, offset + width);
  const nul = slice.indexOf(0);
  if (nul < 0) return { ok: false, error: `${label}: string is not NUL-terminated within ${width} bytes` };
  if (nul === 0) return { ok: false, error: `${label}: string must not be empty` };
  for (let i = nul + 1; i < width; i++) {
    if (slice[i] !== 0) return { ok: false, error: `${label}: non-NUL trailing byte after string terminator` };
  }
  try {
    return { ok: true, value: UTF8_DECODER.decode(slice.subarray(0, nul)) };
  } catch {
    return { ok: false, error: `${label}: invalid UTF-8 bytes` };
  }
}

function writeFixedCString(buf, offset, width, text, label) {
  if (typeof text !== 'string' || text.length === 0) {
    throw new Error(`${label}: name must be a non-empty string`);
  }
  const encoded = UTF8_ENCODER.encode(text);
  if (encoded.length === 0 || encoded.length >= width) {
    throw new Error(`${label}: UTF-8 length ${encoded.length} must be in 1..${width - 1} bytes`);
  }
  if (encoded.includes(0)) {
    throw new Error(`${label}: name must not contain NUL bytes`);
  }
  buf.fill(0, offset, offset + width);
  buf.set(encoded, offset);
}

/** Normalizes 4 non-negative finite float weights to uint8[4] summing strictly to 255. */
export function normalizeWeights4(w0, w1, w2, w3) {
  const raw = [w0, w1, w2, w3];
  let sum = 0;
  let maxIdx = 0;
  for (let i = 0; i < 4; i++) {
    const v = raw[i];
    if (!Number.isFinite(v) || v < 0) {
      throw new Error(`bone weight[${i}] must be a non-negative finite number (got ${v})`);
    }
    sum += v;
    if (v > raw[maxIdx]) maxIdx = i;
  }
  if (sum <= 0) {
    throw new Error('bone weights must have positive sum');
  }
  const q = raw.map((v) => Math.round((v / sum) * 255));
  const qSum = q[0] + q[1] + q[2] + q[3];
  q[maxIdx] += 255 - qSum;
  return q;
}

function detectJointParentErrors(parents, jointCount) {
  const errors = [];
  for (let i = 0; i < jointCount; i++) {
    const p = parents[i];
    if (p === -1) continue;
    if (p < -1 || p >= jointCount) {
      errors.push(`joint[${i}]: parent_index ${p} out of range (-1..${jointCount - 1})`);
      continue;
    }
    if (p === i) {
      errors.push(`joint[${i}]: parent_index self-cycle (${i} -> ${i})`);
      continue;
    }
    // Check explicit cycle first so diagnostics name cycles clearly (e.g. 0 -> 1 -> 0).
    const visited = new Set([i]);
    let cur = p;
    let isCycle = false;
    while (cur !== -1 && cur >= 0 && cur < jointCount) {
      if (visited.has(cur)) {
        isCycle = true;
        break;
      }
      visited.add(cur);
      cur = parents[cur];
    }
    if (isCycle) {
      errors.push(`joint[${i}]: joint parent cycle detected starting at ${i} -> ${p}`);
    } else if (p > i) {
      errors.push(`joint[${i}]: parent_index ${p} >= joint index ${i} (must be topologically ordered)`);
    }
  }
  return errors;
}

/** Validates an .osmm v1 (static) or v2 (skeletal) binary buffer without throwing on hostile inputs. */
export function validateOsmm(input) {
  let buf;
  try {
    buf = toBuffer(input);
  } catch (err) {
    return fail([err.message]);
  }
  if (buf.length > OSMM_LIMITS.maxFileBytes) {
    return fail([`OSMM file size ${buf.length} bytes exceeds 4 MB limit (${OSMM_LIMITS.maxFileBytes})`]);
  }
  if (buf.length < HEADER_V1_BYTES) {
    return fail([`OSMM file too short (${buf.length} bytes, need at least ${HEADER_V1_BYTES})`]);
  }
  if (!buf.subarray(0, 4).equals(MAGIC_BYTES)) {
    return fail(['missing OSMM magic']);
  }
  const version = buf.readUInt32LE(4);
  const vertexCount = buf.readUInt32LE(8);
  const indexCount = buf.readUInt32LE(12);
  if (vertexCount === 0 || indexCount < 3 || indexCount % 3 !== 0) {
    return fail([`invalid OSMM counts (vertices=${vertexCount}, indices=${indexCount})`]);
  }
  const tris = indexCount / 3;

  if (version === 1) {
    if (tris > OSMM_LIMITS.maxPackTris) {
      return fail([`OSMM v1 triangle count ${tris} exceeds pack limit of ${OSMM_LIMITS.maxPackTris}`]);
    }
    const need = HEADER_V1_BYTES + vertexCount * 32 + indexCount * 4;
    if (buf.length < need) {
      return fail([`OSMM v1 file truncated (${buf.length} bytes, need ${need})`]);
    }
    if (buf.length > need) {
      return fail([`OSMM v1 file has unexpected trailing bytes (${buf.length} bytes, expected ${need})`]);
    }
    const errors = [];
    let ptr = HEADER_V1_BYTES;
    const floatCount = vertexCount * 8;
    for (let i = 0; i < floatCount; i++) {
      if (!Number.isFinite(buf.readFloatLE(ptr))) {
        errors.push(`OSMM v1 non-finite vertex attribute float at index ${i}`);
        break;
      }
      ptr += 4;
    }
    for (let i = 0; i < indexCount; i++) {
      const idx = buf.readUInt32LE(ptr);
      if (idx >= vertexCount) {
        errors.push(`OSMM v1 triangle index[${i}] = ${idx} out of range (vertex_count=${vertexCount})`);
        break;
      }
      ptr += 4;
    }
    return errors.length
      ? fail(errors)
      : { ok: true, version: 1, vertexCount, indexCount, tris, jointCount: 0, clipCount: 0 };
  }

  if (version !== 2) {
    return fail([`unsupported OSMM version ${version} (expected 1 or 2)`]);
  }
  if (buf.length < HEADER_V2_BYTES) {
    return fail([`OSMM v2 file too short for header (${buf.length} bytes, need ${HEADER_V2_BYTES})`]);
  }
  const jointCount = buf.readUInt32LE(16);
  const clipCount = buf.readUInt32LE(20);
  if (jointCount < 1 || jointCount > OSMM_LIMITS.maxJoints) {
    return fail([`OSMM v2 joint_count ${jointCount} out of range (1..${OSMM_LIMITS.maxJoints})`]);
  }
  if (clipCount > OSMM_LIMITS.maxClips) {
    return fail([`OSMM v2 clip_count ${clipCount} exceeds limit of ${OSMM_LIMITS.maxClips}`]);
  }
  if (tris > OSMM_LIMITS.maxRigTris) {
    return fail([`OSMM v2 triangle count ${tris} exceeds skeletal rig limit of ${OSMM_LIMITS.maxRigTris}`]);
  }

  const fixedNeed = HEADER_V2_BYTES
    + vertexCount * 32
    + indexCount * 4
    + vertexCount * 8
    + jointCount * JOINT_RECORD_BYTES;
  if (buf.length < fixedNeed) {
    return fail([`OSMM v2 file truncated (${buf.length} bytes, need at least ${fixedNeed})`]);
  }

  const errors = [];
  let ptr = HEADER_V2_BYTES;
  const floatCount = vertexCount * 8;
  for (let i = 0; i < floatCount; i++) {
    if (!Number.isFinite(buf.readFloatLE(ptr))) {
      errors.push(`OSMM v2 non-finite vertex attribute float at index ${i}`);
      break;
    }
    ptr += 4;
  }
  ptr = HEADER_V2_BYTES + vertexCount * 32;
  for (let i = 0; i < indexCount; i++) {
    const idx = buf.readUInt32LE(ptr);
    if (idx >= vertexCount) {
      errors.push(`OSMM v2 triangle index[${i}] = ${idx} out of range (vertex_count=${vertexCount})`);
      break;
    }
    ptr += 4;
  }

  const boneIdxOffset = HEADER_V2_BYTES + vertexCount * 32 + indexCount * 4;
  const boneWtOffset = boneIdxOffset + vertexCount * 4;
  for (let v = 0; v < vertexCount; v++) {
    for (let k = 0; k < 4; k++) {
      const bi = buf[boneIdxOffset + v * 4 + k];
      if (bi >= jointCount) {
        errors.push(`OSMM v2 vertex ${v} bone_idx[${k}] = ${bi} out of range (joint_count=${jointCount})`);
        v = vertexCount;
        break;
      }
    }
  }
  for (let v = 0; v < vertexCount; v++) {
    const base = boneWtOffset + v * 4;
    const sum = buf[base] + buf[base + 1] + buf[base + 2] + buf[base + 3];
    if (sum !== 255) {
      errors.push(`OSMM v2 vertex ${v} bone weights sum to ${sum} (expected 255)`);
      break;
    }
  }

  const jointsOffset = boneWtOffset + vertexCount * 4;
  const parents = new Int16Array(jointCount);
  for (let j = 0; j < jointCount; j++) {
    const jOff = jointsOffset + j * JOINT_RECORD_BYTES;
    const nameRes = readFixedCString(buf, jOff, JOINT_NAME_BYTES, `joint[${j}].name`);
    if (!nameRes.ok) errors.push(nameRes.error);
    parents[j] = buf.readInt16LE(jOff + 32);
    const reserved = buf.readInt16LE(jOff + 34);
    if (reserved !== 0) {
      errors.push(`joint[${j}]: reserved field must be 0 (got ${reserved})`);
    }
    for (let k = 0; k < 12; k++) {
      const val = buf.readFloatLE(jOff + 36 + k * 4);
      if (!Number.isFinite(val)) {
        errors.push(`joint[${j}]: inv_bind[${k}] is non-finite (${val})`);
        break;
      }
    }
    for (let k = 0; k < 3; k++) {
      if (!Number.isFinite(buf.readFloatLE(jOff + 84 + k * 4))) {
        errors.push(`joint[${j}]: rest_pos[${k}] is non-finite`);
        break;
      }
    }
    for (let k = 0; k < 4; k++) {
      if (!Number.isFinite(buf.readFloatLE(jOff + 96 + k * 4))) {
        errors.push(`joint[${j}]: rest_rot[${k}] is non-finite`);
        break;
      }
    }
    for (let k = 0; k < 3; k++) {
      if (!Number.isFinite(buf.readFloatLE(jOff + 112 + k * 4))) {
        errors.push(`joint[${j}]: rest_scale[${k}] is non-finite`);
        break;
      }
    }
  }
  errors.push(...detectJointParentErrors(parents, jointCount));

  // Parse clip_count NUL-terminated UTF-8 clip names.
  let cPtr = jointsOffset + jointCount * JOINT_RECORD_BYTES;
  for (let c = 0; c < clipCount; c++) {
    const nul = buf.indexOf(0, cPtr);
    if (nul < 0) {
      errors.push(`OSMM v2 clip_names[${c}] truncated (missing NUL terminator)`);
      cPtr = -1;
      break;
    }
    const len = nul - cPtr;
    if (len === 0 || len > OSMM_LIMITS.maxClipNameBytes) {
      errors.push(`OSMM v2 clip_names[${c}] length ${len} must be in 1..${OSMM_LIMITS.maxClipNameBytes} bytes`);
    } else {
      try {
        UTF8_DECODER.decode(buf.subarray(cPtr, nul));
      } catch {
        errors.push(`OSMM v2 clip_names[${c}] contains invalid UTF-8`);
      }
    }
    cPtr = nul + 1;
  }
  if (cPtr !== -1 && cPtr !== buf.length) {
    errors.push(`OSMM v2 file has unexpected trailing bytes (${buf.length - cPtr} extra bytes)`);
  }

  return errors.length
    ? fail(errors)
    : { ok: true, version: 2, vertexCount, indexCount, tris, jointCount, clipCount };
}

function readFloat32Slice(buf, offset, count) {
  const out = new Float32Array(count);
  for (let i = 0; i < count; i++) out[i] = buf.readFloatLE(offset + i * 4);
  return out;
}

/** Decodes an .osmm v1 or v2 buffer into unaliased typed arrays and structured joint metadata. */
export function decodeOsmm(input) {
  const buf = toBuffer(input);
  const check = validateOsmm(buf);
  if (!check.ok) throw new Error(check.error);

  const { version, vertexCount, indexCount, tris, jointCount, clipCount } = check;
  const headerBytes = version === 1 ? HEADER_V1_BYTES : HEADER_V2_BYTES;
  let ptr = headerBytes;
  const positions = readFloat32Slice(buf, ptr, vertexCount * 3);
  ptr += vertexCount * 12;
  const normals = readFloat32Slice(buf, ptr, vertexCount * 3);
  ptr += vertexCount * 12;
  const uvs = readFloat32Slice(buf, ptr, vertexCount * 2);
  ptr += vertexCount * 8;
  const indices = new Uint32Array(indexCount);
  for (let i = 0; i < indexCount; i++) {
    indices[i] = buf.readUInt32LE(ptr);
    ptr += 4;
  }

  if (version === 1) {
    return { version: 1, vertexCount, indexCount, tris, positions, normals, uvs, indices };
  }

  const boneIdx = new Uint8Array(buf.subarray(ptr, ptr + vertexCount * 4));
  ptr += vertexCount * 4;
  const boneWt = new Uint8Array(buf.subarray(ptr, ptr + vertexCount * 4));
  ptr += vertexCount * 4;

  const joints = [];
  for (let j = 0; j < jointCount; j++) {
    const jOff = ptr + j * JOINT_RECORD_BYTES;
    const name = readFixedCString(buf, jOff, JOINT_NAME_BYTES, `joint[${j}].name`).value;
    const parentIndex = buf.readInt16LE(jOff + 32);
    const invBind = readFloat32Slice(buf, jOff + 36, 12);
    const restPos = readFloat32Slice(buf, jOff + 84, 3);
    const restRot = readFloat32Slice(buf, jOff + 96, 4);
    const restScale = readFloat32Slice(buf, jOff + 112, 3);
    joints.push({ name, parentIndex, invBind, restPos, restRot, restScale });
  }
  ptr += jointCount * JOINT_RECORD_BYTES;

  const clips = [];
  for (let c = 0; c < clipCount; c++) {
    const nul = buf.indexOf(0, ptr);
    clips.push(UTF8_DECODER.decode(buf.subarray(ptr, nul)));
    ptr = nul + 1;
  }

  return {
    version: 2,
    vertexCount,
    indexCount,
    tris,
    jointCount,
    clipCount,
    positions,
    normals,
    uvs,
    indices,
    boneIdx,
    boneWt,
    joints,
    clips,
  };
}

function assertFiniteArray(arr, expectedLen, label) {
  if (!arr || arr.length !== expectedLen) {
    throw new Error(`${label}: expected length ${expectedLen}, got ${arr?.length}`);
  }
  for (let i = 0; i < expectedLen; i++) {
    const v = arr[i];
    if (!Number.isFinite(v) || !Number.isFinite(Math.fround(v))) {
      throw new Error(`${label}[${i}] is non-finite or overflows float32 (${v})`);
    }
  }
}

/** Encodes a static mesh into an .osmm v1 binary Buffer. */
export function encodeOsmmV1(mesh) {
  if (!mesh || typeof mesh !== 'object') throw new Error('mesh must be an object');
  const { positions, normals, uvs, indices } = mesh;
  if (!positions || positions.length === 0 || positions.length % 3 !== 0) {
    throw new Error('positions must be a non-empty array with length divisible by 3');
  }
  const vertexCount = positions.length / 3;
  assertFiniteArray(positions, vertexCount * 3, 'positions');
  assertFiniteArray(normals, vertexCount * 3, 'normals');
  assertFiniteArray(uvs, vertexCount * 2, 'uvs');

  if (!indices || indices.length < 3 || indices.length % 3 !== 0) {
    throw new Error('indices must have length >= 3 and divisible by 3');
  }
  const indexCount = indices.length;
  const tris = indexCount / 3;
  if (tris > OSMM_LIMITS.maxPackTris) {
    throw new Error(`triangle count ${tris} exceeds pack limit of ${OSMM_LIMITS.maxPackTris}`);
  }
  for (let i = 0; i < indexCount; i++) {
    const idx = indices[i];
    if (!Number.isInteger(idx) || idx < 0 || idx >= vertexCount) {
      throw new Error(`indices[${i}] = ${idx} out of range (0..${vertexCount - 1})`);
    }
  }

  const totalBytes = HEADER_V1_BYTES + vertexCount * 32 + indexCount * 4;
  if (totalBytes > OSMM_LIMITS.maxFileBytes) {
    throw new Error(`encoded OSMM v1 size ${totalBytes} bytes exceeds 4 MB limit (${OSMM_LIMITS.maxFileBytes})`);
  }

  const buf = Buffer.alloc(totalBytes);
  MAGIC_BYTES.copy(buf, 0);
  buf.writeUInt32LE(1, 4);
  buf.writeUInt32LE(vertexCount, 8);
  buf.writeUInt32LE(indexCount, 12);

  let ptr = HEADER_V1_BYTES;
  for (let i = 0; i < positions.length; i++) { buf.writeFloatLE(positions[i], ptr); ptr += 4; }
  for (let i = 0; i < normals.length; i++) { buf.writeFloatLE(normals[i], ptr); ptr += 4; }
  for (let i = 0; i < uvs.length; i++) { buf.writeFloatLE(uvs[i], ptr); ptr += 4; }
  for (let i = 0; i < indexCount; i++) { buf.writeUInt32LE(indices[i], ptr); ptr += 4; }
  return buf;
}

/** Encodes a skeletal rig into an .osmm v2 binary Buffer matching api/manifest.md byte-for-byte. */
export function encodeOsmmV2(rig) {
  if (!rig || typeof rig !== 'object') throw new Error('rig must be an object');
  const { positions, normals, uvs, indices, boneIdx, boneWt, joints } = rig;
  const clips = rig.clips ?? [];

  if (!positions || positions.length === 0 || positions.length % 3 !== 0) {
    throw new Error('positions must be a non-empty array with length divisible by 3');
  }
  const vertexCount = positions.length / 3;
  assertFiniteArray(positions, vertexCount * 3, 'positions');
  assertFiniteArray(normals, vertexCount * 3, 'normals');
  assertFiniteArray(uvs, vertexCount * 2, 'uvs');

  if (!indices || indices.length < 3 || indices.length % 3 !== 0) {
    throw new Error('indices must have length >= 3 and divisible by 3');
  }
  const indexCount = indices.length;
  const tris = indexCount / 3;
  if (tris > OSMM_LIMITS.maxRigTris) {
    throw new Error(`triangle count ${tris} exceeds skeletal rig limit of ${OSMM_LIMITS.maxRigTris}`);
  }
  for (let i = 0; i < indexCount; i++) {
    const idx = indices[i];
    if (!Number.isInteger(idx) || idx < 0 || idx >= vertexCount) {
      throw new Error(`indices[${i}] = ${idx} out of range (0..${vertexCount - 1})`);
    }
  }

  if (!Array.isArray(joints) || joints.length < 1 || joints.length > OSMM_LIMITS.maxJoints) {
    throw new Error(`joints must be an array of 1..${OSMM_LIMITS.maxJoints} entries`);
  }
  const jointCount = joints.length;

  if (!boneIdx || boneIdx.length !== vertexCount * 4) {
    throw new Error(`boneIdx must have length ${vertexCount * 4}`);
  }
  if (!boneWt || boneWt.length !== vertexCount * 4) {
    throw new Error(`boneWt must have length ${vertexCount * 4}`);
  }
  for (let v = 0; v < vertexCount; v++) {
    let wSum = 0;
    for (let k = 0; k < 4; k++) {
      const bi = boneIdx[v * 4 + k];
      if (!Number.isInteger(bi) || bi < 0 || bi >= jointCount) {
        throw new Error(`vertex ${v} boneIdx[${k}] = ${bi} out of range (0..${jointCount - 1})`);
      }
      const wt = boneWt[v * 4 + k];
      if (!Number.isInteger(wt) || wt < 0 || wt > 255) {
        throw new Error(`vertex ${v} boneWt[${k}] = ${wt} must be uint8 (0..255)`);
      }
      wSum += wt;
    }
    if (wSum !== 255) {
      throw new Error(`vertex ${v} bone weights sum to ${wSum} (expected 255)`);
    }
  }

  const parents = new Int16Array(jointCount);
  for (let j = 0; j < jointCount; j++) {
    const joint = joints[j];
    const p = joint?.parentIndex;
    if (!Number.isInteger(p)) throw new Error(`joint[${j}].parentIndex must be an integer`);
    parents[j] = p;
  }
  const parentErrors = detectJointParentErrors(parents, jointCount);
  if (parentErrors.length) throw new Error(parentErrors[0]);

  if (!Array.isArray(clips) || clips.length > OSMM_LIMITS.maxClips) {
    throw new Error(`clips must be an array of at most ${OSMM_LIMITS.maxClips} strings`);
  }
  const clipBuffers = [];
  let clipBytes = 0;
  for (let c = 0; c < clips.length; c++) {
    const name = clips[c];
    if (typeof name !== 'string' || name.length === 0) {
      throw new Error(`clips[${c}] must be a non-empty string`);
    }
    const raw = UTF8_ENCODER.encode(name);
    if (raw.length > OSMM_LIMITS.maxClipNameBytes || raw.includes(0)) {
      throw new Error(`clips[${c}] invalid UTF-8 length (${raw.length}) or contains NUL`);
    }
    clipBuffers.push(raw);
    clipBytes += raw.length + 1;
  }

  const totalBytes = HEADER_V2_BYTES
    + vertexCount * 32
    + indexCount * 4
    + vertexCount * 8
    + jointCount * JOINT_RECORD_BYTES
    + clipBytes;
  if (totalBytes > OSMM_LIMITS.maxFileBytes) {
    throw new Error(`encoded OSMM v2 size ${totalBytes} bytes exceeds 4 MB limit (${OSMM_LIMITS.maxFileBytes})`);
  }

  const buf = Buffer.alloc(totalBytes);
  MAGIC_BYTES.copy(buf, 0);
  buf.writeUInt32LE(2, 4);
  buf.writeUInt32LE(vertexCount, 8);
  buf.writeUInt32LE(indexCount, 12);
  buf.writeUInt32LE(jointCount, 16);
  buf.writeUInt32LE(clips.length, 20);

  let ptr = HEADER_V2_BYTES;
  for (let i = 0; i < positions.length; i++) { buf.writeFloatLE(positions[i], ptr); ptr += 4; }
  for (let i = 0; i < normals.length; i++) { buf.writeFloatLE(normals[i], ptr); ptr += 4; }
  for (let i = 0; i < uvs.length; i++) { buf.writeFloatLE(uvs[i], ptr); ptr += 4; }
  for (let i = 0; i < indexCount; i++) { buf.writeUInt32LE(indices[i], ptr); ptr += 4; }
  for (let i = 0; i < vertexCount * 4; i++) buf[ptr++] = boneIdx[i];
  for (let i = 0; i < vertexCount * 4; i++) buf[ptr++] = boneWt[i];

  for (let j = 0; j < jointCount; j++) {
    const joint = joints[j];
    const jOff = ptr + j * JOINT_RECORD_BYTES;
    writeFixedCString(buf, jOff, JOINT_NAME_BYTES, joint.name, `joint[${j}].name`);
    buf.writeInt16LE(joint.parentIndex, jOff + 32);
    buf.writeInt16LE(0, jOff + 34);
    assertFiniteArray(joint.invBind, 12, `joint[${j}].invBind`);
    const restPos = joint.restPos ?? [0, 0, 0];
    const restRot = joint.restRot ?? [0, 0, 0, 1];
    const restScale = joint.restScale ?? [1, 1, 1];
    assertFiniteArray(restPos, 3, `joint[${j}].restPos`);
    assertFiniteArray(restRot, 4, `joint[${j}].restRot`);
    assertFiniteArray(restScale, 3, `joint[${j}].restScale`);
    for (let k = 0; k < 12; k++) buf.writeFloatLE(joint.invBind[k], jOff + 36 + k * 4);
    for (let k = 0; k < 3; k++) buf.writeFloatLE(restPos[k], jOff + 84 + k * 4);
    for (let k = 0; k < 4; k++) buf.writeFloatLE(restRot[k], jOff + 96 + k * 4);
    for (let k = 0; k < 3; k++) buf.writeFloatLE(restScale[k], jOff + 112 + k * 4);
  }
  ptr += jointCount * JOINT_RECORD_BYTES;

  for (const raw of clipBuffers) {
    buf.set(raw, ptr);
    ptr += raw.length;
    buf[ptr++] = 0;
  }

  return buf;
}
