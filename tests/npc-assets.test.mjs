// SPDX-License-Identifier: MIT
// Validation tests for the 39 flat procedural assets in kit/immersive-npcs/assets/.
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import test from 'node:test';
import { fileURLToPath } from 'node:url';
import { inflateSync } from 'node:zlib';
import { decodeOsma, validateOsma } from '../tools/osma.mjs';
import { decodeOsmm, validateOsmm } from '../tools/osmm.mjs';
import { isFlatFilename } from '../tools/manifest.mjs';

const HERE = path.dirname(fileURLToPath(import.meta.url));
const REPO_ROOT = path.resolve(HERE, '..');
const ASSETS_DIR = path.join(REPO_ROOT, 'kit', 'immersive-npcs', 'assets');

const MAX_FILE_BYTES = 4 * 1024 * 1024;
const MAX_TOTAL_BYTES = 32 * 1024 * 1024;
const PNG_SIG = Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]);

const EXPECTED_FILES = [
  // 3 outfit albedos (2048x2048)
  'outfit_civilian.png',
  'outfit_uniform.png',
  'outfit_workwear.png',
  // 3 tint masks (1024x1024)
  'outfit_civilian_mask.png',
  'outfit_uniform_mask.png',
  'outfit_workwear_mask.png',
  // 14 canonical .osma clips
  'anim_idle.osma',
  'anim_walk.osma',
  'anim_run.osma',
  'anim_sit.osma',
  'anim_sit_eat.osma',
  'anim_work_console.osma',
  'anim_work_kneel.osma',
  'anim_talk_gesture.osma',
  'anim_talk_nod.osma',
  'anim_salute.osma',
  'anim_brace.osma',
  'anim_sleep.osma',
  'anim_carry.osma',
  'anim_cower.osma',
  // 4 handheld props (.osmm v1 + .png)
  'prop_datapad.osmm',
  'prop_datapad.png',
  'prop_mug.osmm',
  'prop_mug.png',
  'prop_wrench.osmm',
  'prop_wrench.png',
  'prop_crate.osmm',
  'prop_crate.png',
  // 1 skeletal rig showcase (.osmm v2 + .png)
  'rig_service_droid.osmm',
  'rig_service_droid.png',
  // 8 mono 16-bit PCM 22050 Hz WAVs
  'audio_murmur_ship.wav',
  'audio_murmur_cantina.wav',
  'audio_murmur_plaza.wav',
  'audio_chatter_a.wav',
  'audio_chatter_b.wav',
  'audio_chatter_c.wav',
  'audio_step_metal.wav',
  'audio_step_stone.wav',
  // Retarget map
  'retarget.json',
];

const ORGANIC_OUTFITS = ['outfit_civilian.png', 'outfit_uniform.png', 'outfit_workwear.png'];
const MASK_FILES = [
  'outfit_civilian_mask.png',
  'outfit_uniform_mask.png',
  'outfit_workwear_mask.png',
];
const CLIP_FILES = EXPECTED_FILES.filter((f) => f.endsWith('.osma'));
const PROP_OSMM_FILES = [
  'prop_datapad.osmm',
  'prop_mug.osmm',
  'prop_wrench.osmm',
  'prop_crate.osmm',
];
const AUDIO_FILES = EXPECTED_FILES.filter((f) => f.endsWith('.wav'));
const REQUIRED_ARCHETYPES = [
  'humanoid',
  'quadruped',
  'hexapod',
  'winged',
  'tailed',
  'seraph',
  'vektar_drone',
];

function paethPredictor(a, b, c) {
  const p = a + b - c;
  const pa = Math.abs(p - a);
  const pb = Math.abs(p - b);
  const pc = Math.abs(p - c);
  if (pa <= pb && pa <= pc) return a;
  if (pb <= pc) return b;
  return c;
}

function decodePngRgba(buf, label) {
  assert.ok(buf.length >= 33, `${label}: PNG too short`);
  assert.ok(buf.subarray(0, 8).equals(PNG_SIG), `${label}: invalid PNG signature`);
  let width = 0;
  let height = 0;
  let bitDepth = 0;
  let colorType = 0;
  let sawIhdr = false;
  let sawIend = false;
  const idatChunks = [];
  let offset = 8;
  while (offset < buf.length) {
    assert.ok(offset + 12 <= buf.length, `${label}: truncated PNG chunk`);
    const len = buf.readUInt32BE(offset);
    const type = buf.subarray(offset + 4, offset + 8).toString('ascii');
    const dataStart = offset + 8;
    const dataEnd = dataStart + len;
    assert.ok(dataEnd + 4 <= buf.length, `${label}: truncated PNG chunk ${type}`);
    const chunkData = buf.subarray(dataStart, dataEnd);
    if (type === 'IHDR') {
      assert.equal(len, 13, `${label}: IHDR must be 13 bytes`);
      width = chunkData.readUInt32BE(0);
      height = chunkData.readUInt32BE(4);
      bitDepth = chunkData[8];
      colorType = chunkData[9];
      assert.equal(chunkData[10], 0, `${label}: unsupported compression method`);
      assert.equal(chunkData[11], 0, `${label}: unsupported filter method`);
      assert.equal(chunkData[12], 0, `${label}: interlaced PNGs are not expected`);
      sawIhdr = true;
    } else if (type === 'IDAT') {
      idatChunks.push(chunkData);
    } else if (type === 'IEND') {
      sawIend = true;
      offset = dataEnd + 4;
      break;
    }
    offset = dataEnd + 4;
  }
  assert.ok(sawIhdr, `${label}: missing IHDR`);
  assert.ok(sawIend, `${label}: missing IEND`);
  assert.equal(offset, buf.length, `${label}: trailing bytes after IEND`);
  assert.equal(bitDepth, 8, `${label}: expected 8-bit PNG`);
  assert.equal(colorType, 6, `${label}: expected RGBA (colorType=6) PNG`);
  assert.ok(idatChunks.length > 0, `${label}: missing IDAT`);

  const raw = inflateSync(Buffer.concat(idatChunks));
  const bpp = 4;
  const stride = width * bpp;
  assert.equal(raw.length, height * (stride + 1), `${label}: unexpected inflated scanline size`);
  const rgba = Buffer.alloc(height * stride);
  for (let y = 0; y < height; y++) {
    const filter = raw[y * (stride + 1)];
    const src = raw.subarray(y * (stride + 1) + 1, (y + 1) * (stride + 1));
    const dst = rgba.subarray(y * stride, (y + 1) * stride);
    for (let x = 0; x < stride; x++) {
      const a = x >= bpp ? dst[x - bpp] : 0;
      const b = y > 0 ? rgba[(y - 1) * stride + x] : 0;
      const c = y > 0 && x >= bpp ? rgba[(y - 1) * stride + x - bpp] : 0;
      let recon = src[x];
      if (filter === 1) recon += a;
      else if (filter === 2) recon += b;
      else if (filter === 3) recon += (a + b) >> 1;
      else if (filter === 4) recon += paethPredictor(a, b, c);
      else assert.equal(filter, 0, `${label}: invalid PNG filter ${filter}`);
      dst[x] = recon & 0xff;
    }
  }
  return { width, height, rgba };
}

function regionStats(rgba, imgW, x0, y0, x1, y1) {
  let opaque = 0;
  let total = 0;
  let sumLum = 0;
  let sumLumSq = 0;
  let rSum = 0;
  let gSum = 0;
  let bSum = 0;
  for (let y = y0; y < y1; y++) {
    for (let x = x0; x < x1; x++) {
      const i = (y * imgW + x) * 4;
      const r = rgba[i];
      const g = rgba[i + 1];
      const b = rgba[i + 2];
      const a = rgba[i + 3];
      total++;
      if (a > 20) {
        opaque++;
        const lum = 0.2126 * r + 0.7152 * g + 0.0722 * b;
        sumLum += lum;
        sumLumSq += lum * lum;
        rSum += r;
        gSum += g;
        bSum += b;
      }
    }
  }
  const meanLum = opaque ? sumLum / opaque : 0;
  const variance = opaque ? Math.max(0, sumLumSq / opaque - meanLum * meanLum) : 0;
  return {
    total,
    opaque,
    coverage: opaque / Math.max(1, total),
    stdLum: Math.sqrt(variance),
    rSum,
    gSum,
    bSum,
  };
}

function isAllIdentityClip(decoded) {
  const identity = [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0];
  for (let i = 0; i < decoded.poses.length; i++) {
    if (Math.abs(decoded.poses[i] - identity[i % 12]) > 1e-4) return false;
  }
  return true;
}

function clipMotionEnergy(decoded) {
  let maxDeltaFromFrame0 = 0;
  const stride = decoded.jointCount * 12;
  for (let f = 1; f < decoded.frames; f++) {
    for (let k = 0; k < stride; k++) {
      const d = Math.abs(decoded.poses[f * stride + k] - decoded.poses[k]);
      if (d > maxDeltaFromFrame0) maxDeltaFromFrame0 = d;
    }
  }
  return maxDeltaFromFrame0;
}

test('kit/immersive-npcs/assets has exact 39 flat files within size caps and zero subdirs', () => {
  assert.ok(fs.existsSync(ASSETS_DIR), `missing assets directory: ${ASSETS_DIR}`);
  const entries = fs.readdirSync(ASSETS_DIR, { withFileTypes: true });
  const subdirs = entries.filter((e) => !e.isFile()).map((e) => e.name);
  assert.deepEqual(subdirs, [], `nested entries forbidden: ${subdirs.join(', ')}`);

  const names = entries.map((e) => e.name).sort();
  const expected = [...EXPECTED_FILES].sort();
  assert.equal(names.length, 39, `expected exactly 39 files, found ${names.length}`);
  assert.deepEqual(names, expected);

  let totalBytes = 0;
  for (const name of names) {
    assert.equal(isFlatFilename(name), true, `non-flat filename: ${name}`);
    const size = fs.statSync(path.join(ASSETS_DIR, name)).size;
    assert.ok(size > 0, `${name} must be non-empty`);
    assert.ok(size <= MAX_FILE_BYTES, `${name} size ${size} exceeds 4 MiB (${MAX_FILE_BYTES})`);
    totalBytes += size;
  }
  assert.ok(totalBytes <= MAX_TOTAL_BYTES, `total size ${totalBytes} exceeds 32 MiB (${MAX_TOTAL_BYTES})`);
});

test('all 3 outfit albedos (2048x2048) and 3 tint masks (1024x1024) are valid RGBA PNGs with expected UV coverage', () => {
  for (const name of ORGANIC_OUTFITS) {
    const img = decodePngRgba(fs.readFileSync(path.join(ASSETS_DIR, name)), name);
    assert.equal(img.width, 2048, `${name}: width`);
    assert.equal(img.height, 2048, `${name}: height`);
    assert.ok(img.rgba.length <= 16 * 1024 * 1024, `${name}: decoded RGBA exceeds 16 MiB`);
    // All 4 skin-family columns ([0,512], [512,1024], [1024,1536], [1536,2048]) must have both
    // opaque clothed islands AND strictly transparent a==0 regions so bare hands/head/skin show through.
    for (let col = 0; col < 4; col++) {
      const s = regionStats(img.rgba, img.width, col * 512, 0, (col + 1) * 512, 2048);
      assert.ok(s.coverage >= 0.08, `${name} col ${col}: expected garment coverage >= 8%, got ${(s.coverage * 100).toFixed(2)}%`);
      assert.ok(s.stdLum >= 8, `${name} col ${col}: expected shaded luminance variation >= 8, got ${s.stdLum.toFixed(2)}`);
      let zeroAlpha = 0;
      for (let y = 0; y < 2048; y++) {
        for (let x = col * 512; x < (col + 1) * 512; x++) {
          if (img.rgba[(y * img.width + x) * 4 + 3] === 0) zeroAlpha++;
        }
      }
      const transpFrac = zeroAlpha / (512 * 2048);
      assert.ok(transpFrac >= 0.5, `${name} col ${col}: expected >= 50% strictly transparent (a==0) bare-skin space, got ${(transpFrac * 100).toFixed(2)}%`);
    }
  }

  for (const name of MASK_FILES) {
    const img = decodePngRgba(fs.readFileSync(path.join(ASSETS_DIR, name)), name);
    assert.equal(img.width, 1024, `${name}: width`);
    assert.equal(img.height, 1024, `${name}: height`);
    assert.ok(img.rgba.length <= 4 * 1024 * 1024, `${name}: decoded RGBA exceeds 4 MiB`);
    const s = regionStats(img.rgba, img.width, 0, 0, 1024, 1024);
    assert.ok(s.rSum > 0, `${name}: R (primary) tint channel must be non-empty`);
    assert.ok(s.gSum > 0, `${name}: G (secondary) tint channel must be non-empty`);
    assert.ok(s.bSum > 0, `${name}: B (trim) tint channel must be non-empty`);
    for (let col = 0; col < 4; col++) {
      const cs = regionStats(img.rgba, img.width, col * 256, 0, (col + 1) * 256, 1024);
      assert.ok(cs.rSum > 0 && cs.gSum > 0 && cs.bSum > 0, `${name} col ${col}: expected RGB tint mask channels`);
    }
    for (let i = 0; i < img.rgba.length; i += 4) {
      const sum = img.rgba[i] + img.rgba[i + 1] + img.rgba[i + 2];
      assert.ok(sum <= 255, `${name}: pixel ${i / 4} R+G+B=${sum} exceeds 255`);
    }
  }
});

test('all 14 anim_*.osma clips are valid joint_mode=0 canonical clips with distinct non-identity motion', () => {
  assert.equal(CLIP_FILES.length, 14);
  const hashes = new Set();
  for (const name of CLIP_FILES) {
    const buf = fs.readFileSync(path.join(ASSETS_DIR, name));
    const v = validateOsma(buf);
    assert.equal(v.ok, true, `${name}: ${v.error}`);
    const dec = decodeOsma(buf);
    assert.equal(dec.jointMode, 0, `${name}: expected joint_mode=0`);
    assert.ok(dec.frames >= 24 && dec.frames <= 32, `${name}: expected 24..32 frames, got ${dec.frames}`);
    for (const slot of dec.joints) {
      assert.ok(Number.isInteger(slot) && slot >= 0 && slot <= 60, `${name}: slot ${slot} outside 0..60`);
    }
    assert.equal(isAllIdentityClip(dec), false, `${name}: must not be all-identity`);
    assert.ok(clipMotionEnergy(dec) > 0.01, `${name}: must animate over time (frame delta > 0.01)`);
    const sig = Buffer.from(dec.poses.buffer, dec.poses.byteOffset, dec.poses.byteLength).toString('base64');
    assert.equal(hashes.has(sig), false, `${name}: duplicate pose stream`);
    hashes.add(sig);
  }
});

test('anim_talk_nod.osma has calm vertical conversational nod kinematics', () => {
  const buf = fs.readFileSync(path.join(ASSETS_DIR, 'anim_talk_nod.osma'));
  const dec = decodeOsma(buf);
  assert.equal(dec.loop, true);
  assert.equal(dec.frames, 32);

  const slotIndex = (slot) => {
    const idx = dec.joints.indexOf(slot);
    assert.ok(idx >= 0, `anim_talk_nod.osma missing joint slot ${slot}`);
    return idx;
  };
  const iSpine = slotIndex(1);
  const iHead = slotIndex(7);
  const iNeck = slotIndex(8);

  const RAD2DEG = 180 / Math.PI;
  // Decode negated X pitch convention matching tools/gen-npc-assets.mjs quatFromEuler(-rxDeg, ryDeg, rzDeg).
  const eulerDeg = (f, ji) => {
    const o = (f * dec.jointCount + ji) * 12;
    const m00 = dec.poses[o];
    const m10 = dec.poses[o + 4];
    const m20 = dec.poses[o + 8];
    const m21 = dec.poses[o + 9];
    const m22 = dec.poses[o + 10];
    const pitch = -Math.atan2(m21, m22) * RAD2DEG;
    const roll = Math.asin(Math.max(-1, Math.min(1, -m20))) * RAD2DEG;
    const yaw = Math.atan2(m10, m00) * RAD2DEG;
    return { pitch, roll, yaw };
  };

  let maxHeadPitch = -Infinity;
  let minHeadPitch = Infinity;
  let calmFrames = 0;
  for (let f = 0; f < dec.frames; f++) {
    const h = eulerDeg(f, iHead);
    const n = eulerDeg(f, iNeck);
    const s = eulerDeg(f, iSpine);
    maxHeadPitch = Math.max(maxHeadPitch, h.pitch);
    minHeadPitch = Math.min(minHeadPitch, h.pitch);
    if (Math.abs(h.pitch) < 1.0) calmFrames++;

    assert.ok(h.pitch >= -2.0, `frame ${f}: head chin-throw upward ${h.pitch.toFixed(2)} deg < -2`);
    assert.ok(Math.abs(h.yaw) <= 1.0, `frame ${f}: head yaw wobble ${h.yaw.toFixed(2)} deg > 1`);
    assert.ok(Math.abs(h.roll) <= 1.0, `frame ${f}: head roll wobble ${h.roll.toFixed(2)} deg > 1`);
    assert.ok(n.pitch >= -1.0 && n.pitch <= 5.0, `frame ${f}: neck pitch ${n.pitch.toFixed(2)} deg outside [-1, 5]`);
    assert.ok(s.pitch >= -1.0 && s.pitch <= 3.0, `frame ${f}: spine pitch ${s.pitch.toFixed(2)} deg outside [-1, 3]`);
  }
  assert.ok(maxHeadPitch >= 6.0 && maxHeadPitch <= 15.0, `peak head pitch ${maxHeadPitch.toFixed(2)} deg outside [6, 15]`);
  assert.ok(calmFrames >= Math.ceil(dec.frames * 0.25), `expected >=25% calm listening frames, got ${calmFrames}/${dec.frames}`);
});

test('retarget.json covers all 7 required archetypes with zero dangling slot indices', () => {
  const data = JSON.parse(fs.readFileSync(path.join(ASSETS_DIR, 'retarget.json'), 'utf8'));
  assert.equal(data.canonicalBoneCount, 61);
  assert.ok(data.archetypes && typeof data.archetypes === 'object');
  const validSlot = (n) => Number.isInteger(n) && n >= 0 && n <= 60;

  const canonicalClipNames = new Set(CLIP_FILES.map((f) => f.replace(/^anim_|\.osma$/g, '')));
  for (const name of REQUIRED_ARCHETYPES) {
    const arch = data.archetypes[name];
    assert.ok(arch, `retarget.json missing archetype "${name}"`);
    assert.ok(Array.isArray(arch.activeSlots) && arch.activeSlots.length > 0, `${name}: activeSlots must be non-empty`);
    for (const slot of arch.activeSlots) {
      assert.ok(validSlot(slot), `${name}: dangling activeSlot ${slot}`);
    }
    assert.ok(arch.boneMap && typeof arch.boneMap === 'object', `${name}: missing boneMap`);
    const seenTargets = new Set();
    for (const [k, v] of Object.entries(arch.boneMap)) {
      const srcIdx = Number(k);
      assert.ok(validSlot(srcIdx), `${name}: invalid source slot key "${k}"`);
      assert.ok(v === null || validSlot(v), `${name}: dangling target slot ${v} for key ${k}`);
      if (v !== null) {
        assert.equal(seenTargets.has(v), false, `${name}: duplicate boneMap target slot ${v}`);
        seenTargets.add(v);
      }
    }
    assert.ok(arch.fallbackClips && typeof arch.fallbackClips === 'object', `${name}: missing fallbackClips`);
    for (const [srcClip, dstClip] of Object.entries(arch.fallbackClips)) {
      assert.ok(canonicalClipNames.has(srcClip), `${name}: fallbackClips source "${srcClip}" not in canonical 14 clips`);
      assert.ok(canonicalClipNames.has(dstClip), `${name}: fallbackClips target "${dstClip}" not in canonical 14 clips`);
    }
  }
  assert.ok(data.canonicalSlots && typeof data.canonicalSlots === 'object');
  for (let i = 0; i <= 60; i++) {
    assert.equal(typeof data.canonicalSlots[String(i)], 'string', `missing canonicalSlots["${i}"]`);
  }
});

test('rig_service_droid.osmm is valid v2 with strict sum=255 weights and 4 props are valid v1', () => {
  const droidBuf = fs.readFileSync(path.join(ASSETS_DIR, 'rig_service_droid.osmm'));
  const vDroid = validateOsmm(droidBuf);
  assert.equal(vDroid.ok, true, `rig_service_droid.osmm: ${vDroid.error}`);
  assert.equal(vDroid.version, 2);
  assert.ok(vDroid.jointCount >= 3 && vDroid.jointCount <= 64, `jointCount=${vDroid.jointCount}`);
  assert.ok(vDroid.tris <= 50000, `tris=${vDroid.tris}`);

  const droid = decodeOsmm(droidBuf);
  for (let v = 0; v < droid.vertexCount; v++) {
    const base = v * 4;
    const sum = droid.boneWt[base] + droid.boneWt[base + 1] + droid.boneWt[base + 2] + droid.boneWt[base + 3];
    assert.equal(sum, 255, `rig_service_droid vertex ${v} weights sum to ${sum} !== 255`);
  }
  const droidTex = decodePngRgba(fs.readFileSync(path.join(ASSETS_DIR, 'rig_service_droid.png')), 'rig_service_droid.png');
  assert.equal(droidTex.width, 1024, 'rig_service_droid.png: width');
  assert.equal(droidTex.height, 1024, 'rig_service_droid.png: height');

  for (const name of PROP_OSMM_FILES) {
    const buf = fs.readFileSync(path.join(ASSETS_DIR, name));
    const v = validateOsmm(buf);
    assert.equal(v.ok, true, `${name}: ${v.error}`);
    assert.equal(v.version, 1, `${name}: expected v1 static mesh`);
    assert.ok(v.tris >= 12, `${name}: expected nontrivial geometry`);
    const texName = name.replace(/\.osmm$/, '.png');
    const tex = decodePngRgba(fs.readFileSync(path.join(ASSETS_DIR, texName)), texName);
    assert.equal(tex.width, 1024, `${texName}: width`);
    assert.equal(tex.height, 1024, `${texName}: height`);
  }

  // Verify prop_mug.osmm top-rim and inner-bottom normals point upward (+Z).
  const mug = decodeOsmm(fs.readFileSync(path.join(ASSETS_DIR, 'prop_mug.osmm')));
  let rimCount = 0;
  let rimNzSum = 0;
  let innerBotCount = 0;
  let innerBotNzSum = 0;
  for (let v = 0; v < mug.vertexCount; v++) {
    const x = mug.positions[v * 3];
    const y = mug.positions[v * 3 + 1];
    const z = mug.positions[v * 3 + 2];
    const nz = mug.normals[v * 3 + 2];
    const r = Math.hypot(x, y);
    if (z > 0.17) {
      rimCount++;
      rimNzSum += nz;
    }
    if (z > -0.15 && z < -0.13 && r < 0.14) {
      innerBotCount++;
      innerBotNzSum += nz;
    }
  }
  assert.ok(rimCount > 0, 'prop_mug.osmm: expected top-rim vertices with z > 0.17');
  assert.ok(rimNzSum / rimCount > 0.5, `prop_mug.osmm: top-rim avg nz=${(rimNzSum / rimCount).toFixed(3)} expected > 0.5`);
  assert.ok(innerBotCount > 0, 'prop_mug.osmm: expected inner-bottom vertices near z=-0.14');
  assert.ok(
    innerBotNzSum / innerBotCount > 0.5,
    `prop_mug.osmm: inner-bottom avg nz=${(innerBotNzSum / innerBotCount).toFixed(3)} expected > 0.5`,
  );
});

test('all 8 audio_*.wav files are valid mono 16-bit PCM 22050 Hz WAVs', () => {
  assert.equal(AUDIO_FILES.length, 8);
  for (const name of AUDIO_FILES) {
    const buf = fs.readFileSync(path.join(ASSETS_DIR, name));
    assert.ok(buf.length > 44, `${name}: WAV too short`);
    assert.ok(buf.length <= MAX_FILE_BYTES, `${name}: exceeds 4 MiB`);
    assert.equal(buf.subarray(0, 4).toString('ascii'), 'RIFF', `${name}: missing RIFF`);
    assert.equal(buf.readUInt32LE(4), buf.length - 8, `${name}: bad RIFF chunk size`);
    assert.equal(buf.subarray(8, 12).toString('ascii'), 'WAVE', `${name}: missing WAVE`);
    assert.equal(buf.subarray(12, 16).toString('ascii'), 'fmt ', `${name}: missing fmt `);
    assert.equal(buf.readUInt32LE(16), 16, `${name}: PCM fmt size must be 16`);
    assert.equal(buf.readUInt16LE(20), 1, `${name}: audio format must be PCM (1)`);
    assert.equal(buf.readUInt16LE(22), 1, `${name}: expected mono (1 channel)`);
    assert.equal(buf.readUInt32LE(24), 22050, `${name}: expected 22050 Hz sample rate`);
    assert.equal(buf.readUInt32LE(28), 44100, `${name}: expected 44100 byte rate`);
    assert.equal(buf.readUInt16LE(32), 2, `${name}: expected block align 2`);
    assert.equal(buf.readUInt16LE(34), 16, `${name}: expected 16 bits/sample`);
    assert.equal(buf.subarray(36, 40).toString('ascii'), 'data', `${name}: missing data chunk`);
    const dataBytes = buf.readUInt32LE(40);
    assert.equal(dataBytes, buf.length - 44, `${name}: data size mismatch`);
    assert.ok(dataBytes >= 4410, `${name}: audio unexpectedly short (${dataBytes} bytes)`);
    // Ensure waveform is not silent.
    let peak = 0;
    for (let i = 44; i + 2 <= buf.length; i += 2) {
      const s = Math.abs(buf.readInt16LE(i));
      if (s > peak) peak = s;
    }
    assert.ok(peak > 1000, `${name}: audio appears nearly silent (peak=${peak})`);
  }
});
