// SPDX-License-Identifier: MIT
// Binary codec and strict validator for OpenShores .osma keyframed skeletal animations (API 1.3).

const MAGIC_BYTES = Buffer.from([0x4f, 0x53, 0x4d, 0x41]); // "OSMA"
const HEADER_BYTES = 24;
const JOINT_NAME_BYTES = 32;
const POSE_FLOATS = 12;
const POSE_BYTES = POSE_FLOATS * 4;
const UTF8_DECODER = new TextDecoder('utf-8', { fatal: true });
const UTF8_ENCODER = new TextEncoder();

export const OSMA_LIMITS = {
  headerBytes: HEADER_BYTES,
  maxJoints: 64,
  maxFrames: 65535,
  maxFileBytes: 4 * 1024 * 1024,
  maxPackBytes: 32 * 1024 * 1024,
  maxJointNameBytes: JOINT_NAME_BYTES - 1,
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

/** Validates an .osma v1 binary buffer matching api/osma.md byte-for-byte. */
export function validateOsma(input) {
  let buf;
  try {
    buf = toBuffer(input);
  } catch (err) {
    return fail([err.message]);
  }
  if (buf.length > OSMA_LIMITS.maxFileBytes) {
    return fail([`OSMA file size ${buf.length} bytes exceeds 4 MB limit (${OSMA_LIMITS.maxFileBytes})`]);
  }
  if (buf.length < HEADER_BYTES) {
    return fail([`OSMA file too short (${buf.length} bytes, need ${HEADER_BYTES})`]);
  }
  if (!buf.subarray(0, 4).equals(MAGIC_BYTES)) {
    return fail(['missing OSMA magic']);
  }

  const version = buf.readUInt16LE(4);
  const flags = buf.readUInt16LE(6);
  const fps = buf.readFloatLE(8);
  const frames = buf.readUInt16LE(12);
  const loop = buf[14];
  const jointMode = buf[15];
  const strideFt = buf.readFloatLE(16);
  const jointCount = buf.readUInt16LE(20);
  const reserved = buf.readUInt16LE(22);

  const errors = [];
  if (version !== 1) errors.push(`unsupported OSMA version ${version} (expected 1)`);
  if (flags !== 0) errors.push(`OSMA flags must be 0 for version 1 (got ${flags})`);
  if (!Number.isFinite(fps) || fps <= 0) errors.push(`OSMA fps must be finite and > 0 (got ${fps})`);
  if (frames < 1) errors.push(`OSMA frames must be >= 1 (got ${frames})`);
  if (loop !== 0 && loop !== 1) errors.push(`OSMA loop must be 0 or 1 (got ${loop})`);
  if (jointMode !== 0 && jointMode !== 1) errors.push(`OSMA joint_mode must be 0 or 1 (got ${jointMode})`);
  if (!Number.isFinite(strideFt) || strideFt < 0) errors.push(`OSMA stride_ft must be finite and >= 0 (got ${strideFt})`);
  if (jointCount < 1 || jointCount > OSMA_LIMITS.maxJoints) {
    errors.push(`OSMA joint_count ${jointCount} out of range (1..${OSMA_LIMITS.maxJoints})`);
  }
  if (reserved !== 0) errors.push(`OSMA reserved field must be 0 (got ${reserved})`);
  if (errors.length) return fail(errors);

  const jointTableBytes = jointMode === 0 ? jointCount : jointCount * JOINT_NAME_BYTES;
  const poseBytes = frames * jointCount * POSE_BYTES;
  const expectedBytes = HEADER_BYTES + jointTableBytes + poseBytes;
  if (buf.length < expectedBytes) {
    return fail([`OSMA file truncated (${buf.length} bytes, need ${expectedBytes})`]);
  }
  if (buf.length !== expectedBytes) {
    return fail([`OSMA file size mismatch (${buf.length} bytes, expected ${expectedBytes})`]);
  }

  if (jointMode === 1) {
    for (let j = 0; j < jointCount; j++) {
      const res = readFixedCString(buf, HEADER_BYTES + j * JOINT_NAME_BYTES, JOINT_NAME_BYTES, `joint[${j}].name`);
      if (!res.ok) errors.push(res.error);
    }
  }

  const poseOffset = HEADER_BYTES + jointTableBytes;
  const totalFloats = frames * jointCount * POSE_FLOATS;
  for (let i = 0; i < totalFloats; i++) {
    const val = buf.readFloatLE(poseOffset + i * 4);
    if (!Number.isFinite(val)) {
      const frame = Math.floor(i / (jointCount * POSE_FLOATS));
      errors.push(`OSMA frame ${frame} contains non-finite matrix value (${val})`);
      break;
    }
  }

  return errors.length
    ? fail(errors)
    : { ok: true, version: 1, fps, frames, loop, jointMode, strideFt, jointCount };
}

/** Decodes a valid .osma v1 binary buffer into structured header metadata, joint list, and Float32Array poses. */
export function decodeOsma(input) {
  const buf = toBuffer(input);
  const check = validateOsma(buf);
  if (!check.ok) throw new Error(check.error);

  const { fps, frames, loop, jointMode, strideFt, jointCount } = check;
  const joints = [];
  if (jointMode === 0) {
    for (let j = 0; j < jointCount; j++) joints.push(buf[HEADER_BYTES + j]);
  } else {
    for (let j = 0; j < jointCount; j++) {
      joints.push(
        readFixedCString(buf, HEADER_BYTES + j * JOINT_NAME_BYTES, JOINT_NAME_BYTES, `joint[${j}].name`).value,
      );
    }
  }

  const jointTableBytes = jointMode === 0 ? jointCount : jointCount * JOINT_NAME_BYTES;
  const poseOffset = HEADER_BYTES + jointTableBytes;
  const totalFloats = frames * jointCount * POSE_FLOATS;
  const poses = new Float32Array(totalFloats);
  for (let i = 0; i < totalFloats; i++) {
    poses[i] = buf.readFloatLE(poseOffset + i * 4);
  }

  return {
    version: 1,
    flags: 0,
    fps,
    frames,
    loop: Boolean(loop),
    jointMode,
    strideFt,
    jointCount,
    joints,
    poses,
  };
}

function flattenPoses(poses, jointCount) {
  if (poses instanceof Float32Array || (Array.isArray(poses) && typeof poses[0] === 'number')) {
    const stride = jointCount * POSE_FLOATS;
    if (poses.length === 0 || poses.length % stride !== 0) {
      throw new Error(`flat poses length ${poses.length} must be a positive multiple of ${stride}`);
    }
    const frames = poses.length / stride;
    const flat = new Float32Array(poses.length);
    for (let i = 0; i < poses.length; i++) {
      const v = poses[i];
      if (!Number.isFinite(v) || !Number.isFinite(Math.fround(v))) {
        throw new Error(`pose value[${i}] is non-finite or overflows float32 (${v})`);
      }
      flat[i] = v;
    }
    return { frames, flat };
  }
  if (!Array.isArray(poses) || poses.length < 1) {
    throw new Error('poses must be a non-empty frame array or flat Float32Array');
  }
  const frames = poses.length;
  const flat = new Float32Array(frames * jointCount * POSE_FLOATS);
  let out = 0;
  for (let f = 0; f < frames; f++) {
    const framePoses = poses[f];
    if (!Array.isArray(framePoses) || framePoses.length !== jointCount) {
      throw new Error(`poses[${f}] must contain ${jointCount} joint matrices`);
    }
    for (let j = 0; j < jointCount; j++) {
      const m = framePoses[j];
      if (!m || m.length !== POSE_FLOATS) {
        throw new Error(`poses[${f}][${j}] must contain 12 floats (row-major 3x4)`);
      }
      for (let k = 0; k < POSE_FLOATS; k++) {
        const v = m[k];
        if (!Number.isFinite(v) || !Number.isFinite(Math.fround(v))) {
          throw new Error(`poses[${f}][${j}][${k}] is non-finite or overflows float32 (${v})`);
        }
        flat[out++] = v;
      }
    }
  }
  return { frames, flat };
}

/** Encodes a keyframed animation clip into an .osma v1 binary Buffer matching api/osma.md byte-for-byte. */
export function encodeOsma(clip) {
  if (!clip || typeof clip !== 'object') throw new Error('clip must be an object');
  const fps = clip.fps;
  const flags = clip.flags ?? 0;
  const loop = clip.loop === undefined ? 1 : clip.loop ? 1 : 0;
  const jointMode = clip.jointMode ?? clip.joint_mode ?? 0;
  const strideFt = clip.strideFt ?? clip.stride_ft ?? 0;
  const joints = clip.joints;

  if (flags !== 0) throw new Error(`OSMA flags must be 0 (got ${flags})`);
  if (!Number.isFinite(fps) || !Number.isFinite(Math.fround(fps)) || Math.fround(fps) <= 0) {
    throw new Error(`OSMA fps must be finite float32 > 0 (got ${fps})`);
  }
  if (jointMode !== 0 && jointMode !== 1) throw new Error(`OSMA joint_mode must be 0 or 1 (got ${jointMode})`);
  if (!Number.isFinite(strideFt) || !Number.isFinite(Math.fround(strideFt)) || Math.fround(strideFt) < 0) {
    throw new Error(`OSMA stride_ft must be finite float32 >= 0 (got ${strideFt})`);
  }
  if (!Array.isArray(joints) || joints.length < 1 || joints.length > OSMA_LIMITS.maxJoints) {
    throw new Error(`OSMA joints must be an array of 1..${OSMA_LIMITS.maxJoints} entries`);
  }
  const jointCount = joints.length;
  const { frames, flat } = flattenPoses(clip.poses, jointCount);
  if (frames > OSMA_LIMITS.maxFrames) {
    throw new Error(`OSMA frames ${frames} exceeds uint16 max (${OSMA_LIMITS.maxFrames})`);
  }

  const jointTableBytes = jointMode === 0 ? jointCount : jointCount * JOINT_NAME_BYTES;
  const totalBytes = HEADER_BYTES + jointTableBytes + flat.length * 4;
  if (totalBytes > OSMA_LIMITS.maxFileBytes) {
    throw new Error(`encoded OSMA size ${totalBytes} bytes exceeds 4 MB limit (${OSMA_LIMITS.maxFileBytes})`);
  }

  const buf = Buffer.alloc(totalBytes);
  MAGIC_BYTES.copy(buf, 0);
  buf.writeUInt16LE(1, 4);
  buf.writeUInt16LE(0, 6);
  buf.writeFloatLE(fps, 8);
  buf.writeUInt16LE(frames, 12);
  buf[14] = loop;
  buf[15] = jointMode;
  buf.writeFloatLE(strideFt, 16);
  buf.writeUInt16LE(jointCount, 20);
  buf.writeUInt16LE(0, 22);

  if (jointMode === 0) {
    for (let j = 0; j < jointCount; j++) {
      const id = joints[j];
      if (!Number.isInteger(id) || id < 0 || id > 255) {
        throw new Error(`canonical joint[${j}] = ${id} must be uint8 (0..255)`);
      }
      buf[HEADER_BYTES + j] = id;
    }
  } else {
    for (let j = 0; j < jointCount; j++) {
      writeFixedCString(buf, HEADER_BYTES + j * JOINT_NAME_BYTES, JOINT_NAME_BYTES, joints[j], `joint[${j}].name`);
    }
  }

  const poseOffset = HEADER_BYTES + jointTableBytes;
  for (let i = 0; i < flat.length; i++) {
    buf.writeFloatLE(flat[i], poseOffset + i * 4);
  }
  return buf;
}
