#!/usr/bin/env node
// SPDX-License-Identifier: MIT
// Clean-room deterministic generator for the 39 flat assets in kit/immersive-npcs/assets/.
// Pure Node.js with zero external dependencies (PNG via built-in zlib + CRC32).
//
// Usage: node tools/gen-npc-assets.mjs [outDir]
import { mkdirSync, writeFileSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { deflateSync } from 'node:zlib';
import { encodeOsma } from './osma.mjs';
import { encodeOsmmV2, normalizeWeights4 } from './osmm.mjs';
import { encodeMonoWav, SAMPLE_RATE } from './synth-audio.mjs';

const HERE = dirname(fileURLToPath(import.meta.url));
const REPO_ROOT = dirname(HERE);
const DEFAULT_OUT_DIR = join(REPO_ROOT, 'kit', 'immersive-npcs', 'assets');
const TWO_PI = Math.PI * 2;
const DEG2RAD = Math.PI / 180;

// ------------------------------------------------------------------ PRNG & Math

function makeRng(seed) {
  let s = seed >>> 0;
  return () => {
    s = (s + 0x6d2b79f5) >>> 0;
    let t = Math.imul(s ^ (s >>> 15), 1 | s);
    t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t;
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}

function clamp(v, lo, hi) {
  return v < lo ? lo : v > hi ? hi : v;
}

function clampByte(v) {
  const n = Math.round(v);
  return n < 0 ? 0 : n > 255 ? 255 : n;
}

function hash2(x, y, seed) {
  let h = (Math.imul(x | 0, 374761393) + Math.imul(y | 0, 668265263) + Math.imul(seed | 0, 1442695041)) | 0;
  h = Math.imul(h ^ (h >>> 13), 1274126177);
  return ((h ^ (h >>> 16)) >>> 0) / 4294967296;
}

function valueNoise(x, y, scale, seed) {
  const sx = x / scale;
  const sy = y / scale;
  const ix = Math.floor(sx);
  const iy = Math.floor(sy);
  const fx = sx - ix;
  const fy = sy - iy;
  const ux = fx * fx * (3 - 2 * fx);
  const uy = fy * fy * (3 - 2 * fy);
  const a = hash2(ix, iy, seed);
  const b = hash2(ix + 1, iy, seed);
  const c = hash2(ix, iy + 1, seed);
  const d = hash2(ix + 1, iy + 1, seed);
  return a + (b - a) * ux + (c - a) * uy + (a - b - c + d) * ux * uy;
}

function mixRgb(a, b, t) {
  const k = clamp(t, 0, 1);
  return [
    a[0] + (b[0] - a[0]) * k,
    a[1] + (b[1] - a[1]) * k,
    a[2] + (b[2] - a[2]) * k,
  ];
}

function scaleRgb(c, s) {
  return [c[0] * s, c[1] * s, c[2] * s];
}

// ------------------------------------------------------------------ PNG Codec

const CRC_TABLE = (() => {
  const t = new Uint32Array(256);
  for (let n = 0; n < 256; n++) {
    let c = n;
    for (let k = 0; k < 8; k++) c = (c & 1) ? (0xedb88320 ^ (c >>> 1)) : (c >>> 1);
    t[n] = c >>> 0;
  }
  return t;
})();

function crc32(buf) {
  let c = 0xffffffff;
  for (let i = 0; i < buf.length; i++) {
    c = CRC_TABLE[(c ^ buf[i]) & 0xff] ^ (c >>> 8);
  }
  return (c ^ 0xffffffff) >>> 0;
}

function pngChunk(type, data) {
  const out = Buffer.alloc(12 + data.length);
  out.writeUInt32BE(data.length, 0);
  out.write(type, 4, 4, 'ascii');
  data.copy(out, 8);
  out.writeUInt32BE(crc32(out.subarray(4, 8 + data.length)), 8 + data.length);
  return out;
}

function encodeRgbaPng(width, height, rgba) {
  const sig = Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]);
  const ihdr = Buffer.alloc(13);
  ihdr.writeUInt32BE(width, 0);
  ihdr.writeUInt32BE(height, 4);
  ihdr[8] = 8; // bit depth
  ihdr[9] = 6; // RGBA
  ihdr[10] = 0;
  ihdr[11] = 0;
  ihdr[12] = 0;

  const stride = width * 4;
  const filtered = Buffer.alloc(height * (stride + 1));
  for (let y = 0; y < height; y++) {
    const rowIn = y * stride;
    const rowOut = y * (stride + 1);
    filtered[rowOut] = 1; // Sub filter compresses horizontal gradients and fabric well.
    for (let x = 0; x < stride; x++) {
      const left = x >= 4 ? rgba[rowIn + x - 4] : 0;
      filtered[rowOut + 1 + x] = (rgba[rowIn + x] - left) & 0xff;
    }
  }
  const idat = deflateSync(filtered, { level: 9 });
  return Buffer.concat([
    sig,
    pngChunk('IHDR', ihdr),
    pngChunk('IDAT', idat),
    pngChunk('IEND', Buffer.alloc(0)),
  ]);
}

class Canvas {
  constructor(width, height) {
    this.w = width;
    this.h = height;
    this.rgba = new Uint8Array(width * height * 4);
  }

  set(x, y, r, g, b, a = 255) {
    if (x < 0 || y < 0 || x >= this.w || y >= this.h) return;
    const i = (y * this.w + x) * 4;
    this.rgba[i] = clampByte(r);
    this.rgba[i + 1] = clampByte(g);
    this.rgba[i + 2] = clampByte(b);
    this.rgba[i + 3] = clampByte(a);
  }

  fill(r, g, b, a = 255) {
    for (let i = 0; i < this.rgba.length; i += 4) {
      this.rgba[i] = clampByte(r);
      this.rgba[i + 1] = clampByte(g);
      this.rgba[i + 2] = clampByte(b);
      this.rgba[i + 3] = clampByte(a);
    }
  }

  fillRect(x0, y0, w, h, fn) {
    const ix0 = Math.max(0, Math.floor(x0));
    const iy0 = Math.max(0, Math.floor(y0));
    const ix1 = Math.min(this.w, Math.ceil(x0 + w));
    const iy1 = Math.min(this.h, Math.ceil(y0 + h));
    for (let y = iy0; y < iy1; y++) {
      for (let x = ix0; x < ix1; x++) {
        const res = fn(x, y, (x - x0) / Math.max(1, w), (y - y0) / Math.max(1, h));
        if (!res) continue;
        this.set(x, y, res[0], res[1], res[2], res[3] ?? 255);
      }
    }
  }

  toPng() {
    return encodeRgbaPng(this.w, this.h, this.rgba);
  }
}

// ------------------------------------------------------------------ 3 Outfits + 3 Masks

// Fractional UV band rectangles inside each 0.25-wide skin-family column (matching DpBody clothing islands).
const ORGANIC_FAMILY_BANDS = [
  // 0: Skin
  [
    { u0: 0.0, v0: 0.0, u1: 0.996, v1: 0.094, kind: 'sleeves' },
    { u0: 0.0, v0: 0.143, u1: 0.54, v1: 0.252, kind: 'torso' },
    { u0: 0.0, v0: 0.498, u1: 0.685, v1: 0.550, kind: 'cuffs' },
    { u0: 0.0, v0: 0.652, u1: 0.59, v1: 0.750, kind: 'lower' },
  ],
  // 1: Exo
  [
    { u0: 0.0, v0: 0.0, u1: 0.672, v1: 0.050, kind: 'sleeves' },
    { u0: 0.0, v0: 0.152, u1: 0.552, v1: 0.252, kind: 'torso' },
    { u0: 0.0, v0: 0.498, u1: 0.704, v1: 0.550, kind: 'cuffs' },
    { u0: 0.0, v0: 0.652, u1: 0.688, v1: 0.752, kind: 'lower' },
  ],
  // 2: Scales
  [
    { u0: 0.0, v0: 0.0, u1: 0.60, v1: 0.050, kind: 'sleeves' },
    { u0: 0.0, v0: 0.152, u1: 0.648, v1: 0.232, kind: 'torso' },
    { u0: 0.0, v0: 0.498, u1: 0.664, v1: 0.550, kind: 'cuffs' },
    { u0: 0.0, v0: 0.650, u1: 0.648, v1: 0.745, kind: 'lower' },
  ],
  // 3: FurFeathers
  [
    { u0: 0.0, v0: 0.0, u1: 0.656, v1: 0.052, kind: 'sleeves' },
    { u0: 0.0, v0: 0.140, u1: 0.616, v1: 0.250, kind: 'torso' },
    { u0: 0.0, v0: 0.498, u1: 0.996, v1: 0.590, kind: 'cuffs' },
    { u0: 0.0, v0: 0.646, u1: 0.60, v1: 0.750, kind: 'lower' },
  ],
];

const ORGANIC_STYLES = {
  civilian: {
    seed: 101,
    primary: [86, 114, 128],
    secondary: [134, 116, 98],
    trim: [198, 162, 112],
    dark: [46, 52, 60],
    accent: [212, 178, 118],
    mode: 'civilian',
  },
  uniform: {
    seed: 202,
    primary: [46, 66, 98],
    secondary: [30, 40, 58],
    trim: [204, 176, 96],
    dark: [22, 28, 38],
    accent: [110, 176, 224],
    mode: 'uniform',
  },
  workwear: {
    seed: 303,
    primary: [158, 114, 58],
    secondary: [68, 74, 80],
    trim: [232, 198, 66],
    dark: [36, 38, 42],
    accent: [240, 210, 74],
    mode: 'workwear',
  },
};

function paintOrganicOutfit(style) {
  const albedo = new Canvas(1024, 1024);
  const mask = new Canvas(512, 512);

  function sampleBand(colIdx, kind, u, v, px, py) {
    // Subtle cross-hatch weave + directional fabric fold shading.
    const weave = (((px + py) & 1) ? 0.025 : -0.025) + ((px % 4 === 0) ? -0.015 : 0);
    const folds = (valueNoise(px, py, 22, style.seed + colIdx * 17) - 0.5) * 0.20;
    const fine = (valueNoise(px, py, 6, style.seed + 91 + colIdx * 13) - 0.5) * 0.08;
    const shadeBase = 0.94 + folds + fine + weave;
    const edgeDist = Math.min(u, 1 - u, v, 1 - v);
    const seamBorder = edgeDist < 0.04 ? -0.14 : 0;

    let col = style.primary;
    let mr = 255;
    let mg = 0;
    let mb = 0;

    if (style.mode === 'civilian') {
      if (kind === 'torso') {
        // Tailored casual tunic with center placket, collar notch, pockets, and leather belt.
        if (v < 0.14 && Math.abs(u - 0.5) < 0.12 - v * 0.7) return null; // Open neckline shows skin.
        const seam = Math.abs(u - 0.5) < 0.025;
        const belt = v > 0.72 && v < 0.85;
        const pocketL = u > 0.14 && u < 0.34 && v > 0.42 && v < 0.62;
        const pocketR = u > 0.66 && u < 0.86 && v > 0.42 && v < 0.62;
        const yoke = v < 0.22;
        if (belt) {
          col = Math.abs(u - 0.5) < 0.07 ? style.trim : style.dark;
          mr = 0; mg = 0; mb = 255;
        } else if (seam) {
          col = scaleRgb(style.trim, (Math.floor(v * 14) % 2 === 0) ? 1.05 : 0.72);
          mr = 40; mg = 0; mb = 215;
        } else if (yoke || pocketL || pocketR) {
          const isFlap = (pocketL || pocketR) && v < 0.46;
          col = isFlap ? scaleRgb(style.trim, 0.9) : style.secondary;
          mr = 0; mg = isFlap ? 115 : 255; mb = isFlap ? 140 : 0;
        }
      } else if (kind === 'sleeves' || kind === 'cuffs') {
        const stripe = v > 0.38 && v < 0.54;
        const cuff = v > 0.76;
        if (cuff) {
          col = style.secondary;
          mr = 0; mg = 255; mb = 0;
        } else if (stripe) {
          col = style.trim;
          mr = 0; mg = 0; mb = 255;
        } else if (u % 0.25 < 0.02) {
          col = scaleRgb(style.primary, 0.78);
        }
      } else {
        // Trousers / lower wrap with side seam stitching and waist band.
        const waist = v < 0.16;
        const sideSeam = Math.abs((u * 4) % 1 - 0.5) < 0.03;
        if (waist) {
          col = style.dark;
          mr = 0; mg = 0; mb = 255;
        } else {
          col = style.secondary;
          mr = 0; mg = 255; mb = 0;
          if (sideSeam) {
            col = mixRgb(style.secondary, style.trim, 0.55);
            mr = 0; mg = 120; mb = 135;
          }
        }
      }
    } else if (style.mode === 'uniform') {
      if (kind === 'torso') {
        if (v < 0.09 && Math.abs(u - 0.5) < 0.08 - v * 0.6) return null;
        const shoulderYoke = v < 0.20;
        const chestPipe = v > 0.20 && v < 0.25;
        const placket = Math.abs(u - 0.5) < 0.028;
        const rankPips = u > 0.58 && u < 0.74 && v > 0.30 && v < 0.38 && (Math.floor(u * 45) % 2 === 0);
        const belt = v > 0.76 && v < 0.89;
        if (shoulderYoke) {
          col = style.secondary;
          mr = 0; mg = 255; mb = 0;
        } else if (chestPipe || rankPips) {
          col = style.trim;
          mr = 0; mg = 0; mb = 255;
        } else if (belt) {
          col = Math.abs(u - 0.5) < 0.08 ? style.trim : style.dark;
          mr = 0; mg = 0; mb = 255;
        } else if (placket) {
          col = mixRgb(style.secondary, style.trim, 0.35);
          mr = 0; mg = 160; mb = 95;
        } else if (u > 0.16 && u < 0.32 && v > 0.29 && v < 0.41) {
          col = style.accent;
          mr = 0; mg = 100; mb = 155;
        }
      } else if (kind === 'sleeves' || kind === 'cuffs') {
        const band1 = v > 0.32 && v < 0.42;
        const band2 = v > 0.50 && v < 0.58;
        const cuff = v > 0.78;
        if (band1 || band2) {
          col = band1 ? style.trim : style.accent;
          mr = 0; mg = 0; mb = 255;
        } else if (cuff) {
          col = style.secondary;
          mr = 0; mg = 255; mb = 0;
        }
      } else {
        const stripe = Math.abs((u * 3) % 1 - 0.5) < 0.06;
        const belt = v < 0.14;
        if (belt) {
          col = style.dark;
          mr = 0; mg = 0; mb = 255;
        } else if (stripe) {
          col = style.trim;
          mr = 0; mg = 100; mb = 155;
        } else {
          col = style.secondary;
          mr = 0; mg = 255; mb = 0;
        }
      }
    } else {
      // workwear: rugged canvas coveralls, reinforced patches, high-vis chevron stripes, tool pockets
      if (kind === 'torso') {
        if (v < 0.10 && Math.abs(u - 0.5) < 0.09 - v * 0.6) return null;
        const hiVis = (v > 0.26 && v < 0.33) || (v > 0.62 && v < 0.69);
        const chev = ((Math.floor(u * 20) + Math.floor(v * 20)) & 1) === 0;
        const bib = u > 0.20 && u < 0.80 && v > 0.33 && v < 0.62;
        const toolPocket = u > 0.24 && u < 0.46 && v > 0.38 && v < 0.56;
        const belt = v > 0.74 && v < 0.88;
        if (hiVis) {
          col = chev ? style.trim : style.dark;
          mr = 0; mg = 0; mb = 255;
        } else if (belt) {
          col = style.dark;
          mr = 0; mg = 180; mb = 75;
        } else if (toolPocket) {
          col = scaleRgb(style.secondary, 1.05);
          mr = 0; mg = 255; mb = 0;
        } else if (bib) {
          col = mixRgb(style.primary, style.secondary, 0.28);
          mr = 185; mg = 70; mb = 0;
        }
      } else if (kind === 'sleeves' || kind === 'cuffs') {
        const hiVis = v > 0.42 && v < 0.58;
        const patch = v > 0.72;
        if (hiVis) {
          col = ((Math.floor(u * 24) & 1) === 0) ? style.accent : style.dark;
          mr = 0; mg = 0; mb = 255;
        } else if (patch) {
          col = style.secondary;
          mr = 0; mg = 255; mb = 0;
        }
      } else {
        const kneePad = v > 0.30 && v < 0.62 && ((u * 2) % 1 > 0.12 && (u * 2) % 1 < 0.88);
        const hiVis = v > 0.74 && v < 0.83;
        if (hiVis) {
          col = style.accent;
          mr = 0; mg = 0; mb = 255;
        } else if (kneePad) {
          col = style.secondary;
          mr = 0; mg = 255; mb = 0;
        }
      }
    }

    // Subtle vertical shading across each column panel + soft stitched seam.
    const grad = 0.88 + 0.16 * (1 - v);
    const shade = clamp(shadeBase * grad + seamBorder, 0.45, 1.25);
    return {
      rgba: [col[0] * shade, col[1] * shade, col[2] * shade, 255],
      mask: [mr, mg, mb, 255],
    };
  }

  for (let col = 0; col < 4; col++) {
    const xBase = col * 256;
    const mxBase = col * 128;
    const bands = ORGANIC_FAMILY_BANDS[col];
    for (const band of bands) {
      const bx = xBase + Math.floor(band.u0 * 256);
      const by = Math.floor(band.v0 * 1024);
      const bw = Math.floor((band.u1 - band.u0) * 256);
      const bh = Math.floor((band.v1 - band.v0) * 1024);
      albedo.fillRect(bx, by, bw, bh, (x, y, u, v) => {
        const res = sampleBand(col, band.kind, u, v, x, y);
        return res ? res.rgba : null;
      });
      const mbx = mxBase + Math.floor(band.u0 * 128);
      const mby = Math.floor(band.v0 * 512);
      const mbw = Math.floor((band.u1 - band.u0) * 128);
      const mbh = Math.floor((band.v1 - band.v0) * 512);
      mask.fillRect(mbx, mby, mbw, mbh, (x, y, u, v) => {
        const res = sampleBand(col, band.kind, u, v, x * 2, y * 2);
        return res ? res.mask : null;
      });
    }
  }

  return { albedo: albedo.toPng(), mask: mask.toPng() };
}

// ------------------------------------------------------------------ 14 Canonical .osma Clips

// Canonical humanoid DpBody bone slots (all strictly inside 0..60).
const HUMANOID_JOINTS = [0, 1, 2, 7, 8, 9, 23, 24, 25, 26, 27, 28, 41, 42, 43, 44, 45, 46];

function quatFromEuler(rxDeg, ryDeg, rzDeg) {
  // Negate X pitch so positive authored rx bends forward/down in right-handed (+X right, +Y ahead, +Z up)
  // matching DpBody's standing frame where hanging limbs extend along -Z.
  const hx = -rxDeg * DEG2RAD * 0.5;
  const hy = ryDeg * DEG2RAD * 0.5;
  const hz = rzDeg * DEG2RAD * 0.5;
  const cx = Math.cos(hx), sx = Math.sin(hx);
  const cy = Math.cos(hy), sy = Math.sin(hy);
  const cz = Math.cos(hz), sz = Math.sin(hz);
  const q = [
    sx * cy * cz - cx * sy * sz,
    cx * sy * cz + sx * cy * sz,
    cx * cy * sz - sx * sy * cz,
    cx * cy * cz + sx * sy * sz,
  ];
  const len = Math.hypot(q[0], q[1], q[2], q[3]) || 1;
  return [q[0] / len, q[1] / len, q[2] / len, q[3] / len];
}

function quatSlerp(a, b, t) {
  let dot = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
  let bx = b[0], by = b[1], bz = b[2], bw = b[3];
  if (dot < 0) {
    dot = -dot;
    bx = -bx; by = -by; bz = -bz; bw = -bw;
  }
  if (dot > 0.9995) {
    const rx = a[0] + (bx - a[0]) * t;
    const ry = a[1] + (by - a[1]) * t;
    const rz = a[2] + (bz - a[2]) * t;
    const rw = a[3] + (bw - a[3]) * t;
    const l = Math.hypot(rx, ry, rz, rw) || 1;
    return [rx / l, ry / l, rz / l, rw / l];
  }
  const theta = Math.acos(clamp(dot, -1, 1));
  const sinTheta = Math.sin(theta);
  const wa = Math.sin((1 - t) * theta) / sinTheta;
  const wb = Math.sin(t * theta) / sinTheta;
  return [
    a[0] * wa + bx * wb,
    a[1] * wa + by * wb,
    a[2] * wa + bz * wb,
    a[3] * wa + bw * wb,
  ];
}

function mat3x4FromQT(q, tr) {
  const [x, y, z, w] = q;
  const xx = x * x, yy = y * y, zz = z * z;
  const xy = x * y, xz = x * z, yz = y * z;
  const wx = w * x, wy = w * y, wz = w * z;
  return [
    1 - 2 * (yy + zz), 2 * (xy - wz), 2 * (xz + wy), tr[0],
    2 * (xy + wz), 1 - 2 * (xx + zz), 2 * (yz - wx), tr[1],
    2 * (xz - wy), 2 * (yz + wx), 1 - 2 * (xx + yy), tr[2],
  ];
}

function sampleKeyframes(keys, u, loop) {
  const t = loop ? ((u % 1) + 1) % 1 : clamp(u, 0, 1);
  let k0 = keys[0];
  let k1 = keys[keys.length - 1];
  let segT = 0;
  for (let i = 0; i < keys.length - 1; i++) {
    if (t >= keys[i].u && t <= keys[i + 1].u) {
      k0 = keys[i];
      k1 = keys[i + 1];
      const span = k1.u - k0.u;
      segT = span > 1e-6 ? 0.5 - 0.5 * Math.cos(Math.PI * ((t - k0.u) / span)) : 0;
      break;
    }
  }
  const poses = [];
  for (const slot of HUMANOID_JOINTS) {
    const a = k0.p[slot] ?? {};
    const b = k1.p[slot] ?? {};
    const qa = quatFromEuler(...(a.r ?? [0, 0, 0]));
    const qb = quatFromEuler(...(b.r ?? [0, 0, 0]));
    const q = quatSlerp(qa, qb, segT);
    const ta = a.t ?? [0, 0, 0];
    const tb = b.t ?? [0, 0, 0];
    const tr = [
      ta[0] + (tb[0] - ta[0]) * segT,
      ta[1] + (tb[1] - ta[1]) * segT,
      ta[2] + (tb[2] - ta[2]) * segT,
    ];
    poses.push(mat3x4FromQT(q, tr));
  }
  return poses;
}

function buildClip(spec) {
  const frames = [];
  for (let f = 0; f < spec.frames; f++) {
    const u = spec.loop ? f / spec.frames : f / Math.max(1, spec.frames - 1);
    frames.push(sampleKeyframes(spec.keys, u, spec.loop));
  }
  return encodeOsma({
    fps: spec.fps,
    loop: spec.loop,
    jointMode: 0,
    strideFt: spec.strideFt ?? 0,
    joints: HUMANOID_JOINTS,
    poses: frames,
  });
}

// Helper for readable pose specs (rotations in degrees [pitchX, rollY, yawZ], translations in ft).
const R = (rx, ry = 0, rz = 0, t = undefined) => (t ? { r: [rx, ry, rz], t } : { r: [rx, ry, rz] });

const CANONICAL_CLIP_SPECS = {
  anim_idle: {
    fps: 12,
    frames: 24,
    loop: true,
    strideFt: 0,
    keys: [
      { u: 0.0, p: { 0: R(0, 0, 0, [0, 0, 0]), 1: R(1.5, 0, 0), 2: R(2, 0, 0), 7: R(-1, 0, -4), 8: R(0, 0, -2), 25: R(-6, 2, 0), 24: R(-4, 0, 0), 28: R(-5, -2, 0), 27: R(-4, 0, 0), 43: R(2, 0, 3), 46: R(-2, 0, -3) } },
      { u: 0.5, p: { 0: R(0, 1.2, 0, [0.02, 0, 0.04]), 1: R(-1.2, -0.8, 0), 2: R(-2.2, 0, 1.5), 7: R(1.5, 0, 5), 8: R(0.8, 0, 2.5), 25: R(-9, 3, 0), 24: R(-6, 0, 0), 28: R(-8, -3, 0), 27: R(-6, 0, 0), 43: R(-1.5, 0, 3), 46: R(1.5, 0, -3) } },
      { u: 1.0, p: { 0: R(0, 0, 0, [0, 0, 0]), 1: R(1.5, 0, 0), 2: R(2, 0, 0), 7: R(-1, 0, -4), 8: R(0, 0, -2), 25: R(-6, 2, 0), 24: R(-4, 0, 0), 28: R(-5, -2, 0), 27: R(-4, 0, 0), 43: R(2, 0, 3), 46: R(-2, 0, -3) } },
    ],
  },
  anim_walk: {
    fps: 24,
    frames: 24,
    loop: true,
    strideFt: 4.2,
    keys: [
      { u: 0.0, p: { 0: R(3, 0, 4, [0, 0, 0.06]), 1: R(2, 0, -4), 2: R(1, 0, -5), 7: R(-2, 0, 3), 25: R(24, 2, 0), 24: R(-8, 0, 0), 28: R(-26, -2, 0), 27: R(-16, 0, 0), 43: R(-28, 0, 2), 42: R(16, 0, 0), 41: R(-8, 0, 0), 46: R(22, 0, -2), 45: R(36, 0, 0), 44: R(12, 0, 0) } },
      { u: 0.25, p: { 0: R(2, 2, 0, [0, 0, -0.05]), 1: R(1, 0, 0), 2: R(1, 0, 0), 7: R(-1, 0, 0), 25: R(0, 2, 0), 24: R(-10, 0, 0), 28: R(0, -2, 0), 27: R(-10, 0, 0), 43: R(-8, 0, 2), 42: R(6, 0, 0), 41: R(0, 0, 0), 46: R(-18, 0, -2), 45: R(44, 0, 0), 44: R(-6, 0, 0) } },
      { u: 0.5, p: { 0: R(3, 0, -4, [0, 0, 0.06]), 1: R(2, 0, 4), 2: R(1, 0, 5), 7: R(-2, 0, -3), 25: R(-26, 2, 0), 24: R(-16, 0, 0), 28: R(24, -2, 0), 27: R(-8, 0, 0), 43: R(22, 0, 2), 42: R(36, 0, 0), 41: R(12, 0, 0), 46: R(-28, 0, -2), 45: R(16, 0, 0), 44: R(-8, 0, 0) } },
      { u: 0.75, p: { 0: R(2, -2, 0, [0, 0, -0.05]), 1: R(1, 0, 0), 2: R(1, 0, 0), 7: R(-1, 0, 0), 25: R(0, 2, 0), 24: R(-10, 0, 0), 28: R(0, -2, 0), 27: R(-10, 0, 0), 43: R(-18, 0, 2), 42: R(44, 0, 0), 41: R(-6, 0, 0), 46: R(-8, 0, -2), 45: R(6, 0, 0), 44: R(0, 0, 0) } },
      { u: 1.0, p: { 0: R(3, 0, 4, [0, 0, 0.06]), 1: R(2, 0, -4), 2: R(1, 0, -5), 7: R(-2, 0, 3), 25: R(24, 2, 0), 24: R(-8, 0, 0), 28: R(-26, -2, 0), 27: R(-16, 0, 0), 43: R(-28, 0, 2), 42: R(16, 0, 0), 41: R(-8, 0, 0), 46: R(22, 0, -2), 45: R(36, 0, 0), 44: R(12, 0, 0) } },
    ],
  },
  anim_run: {
    fps: 30,
    frames: 24,
    loop: true,
    strideFt: 8.5,
    keys: [
      { u: 0.0, p: { 0: R(14, 0, 9, [0, 0, 0.18]), 1: R(8, 0, -7), 2: R(6, 0, -10), 7: R(-14, 0, 4), 25: R(42, 2, 0), 24: R(-50, 0, 0), 28: R(-52, -2, 0), 27: R(-62, 0, 0), 43: R(-58, 0, 1), 42: R(48, 0, 0), 41: R(-14, 0, 0), 46: R(42, 0, -1), 45: R(74, 0, 0), 44: R(22, 0, 0) } },
      { u: 0.25, p: { 0: R(11, 3, 0, [0, 0, -0.09]), 1: R(6, 0, 0), 2: R(5, 0, 0), 7: R(-12, 0, 0), 25: R(-4, 2, 0), 24: R(-56, 0, 0), 28: R(4, -2, 0), 27: R(-56, 0, 0), 43: R(-12, 0, 1), 42: R(20, 0, 0), 41: R(4, 0, 0), 46: R(-36, 0, -1), 45: R(92, 0, 0), 44: R(-8, 0, 0) } },
      { u: 0.5, p: { 0: R(14, 0, -9, [0, 0, 0.18]), 1: R(8, 0, 7), 2: R(6, 0, 10), 7: R(-14, 0, -4), 25: R(-52, 2, 0), 24: R(-62, 0, 0), 28: R(42, -2, 0), 27: R(-50, 0, 0), 43: R(42, 0, 1), 42: R(74, 0, 0), 41: R(22, 0, 0), 46: R(-58, 0, -1), 45: R(48, 0, 0), 44: R(-14, 0, 0) } },
      { u: 0.75, p: { 0: R(11, -3, 0, [0, 0, -0.09]), 1: R(6, 0, 0), 2: R(5, 0, 0), 7: R(-12, 0, 0), 25: R(4, 2, 0), 24: R(-56, 0, 0), 28: R(-4, -2, 0), 27: R(-56, 0, 0), 43: R(-36, 0, 1), 42: R(92, 0, 0), 41: R(-8, 0, 0), 46: R(-12, 0, -1), 45: R(20, 0, 0), 44: R(4, 0, 0) } },
      { u: 1.0, p: { 0: R(14, 0, 9, [0, 0, 0.18]), 1: R(8, 0, -7), 2: R(6, 0, -10), 7: R(-14, 0, 4), 25: R(42, 2, 0), 24: R(-50, 0, 0), 28: R(-52, -2, 0), 27: R(-62, 0, 0), 43: R(-58, 0, 1), 42: R(48, 0, 0), 41: R(-14, 0, 0), 46: R(42, 0, -1), 45: R(74, 0, 0), 44: R(22, 0, 0) } },
    ],
  },
  anim_sit: {
    fps: 12,
    frames: 24,
    loop: true,
    strideFt: 0,
    keys: [
      { u: 0.0, p: { 0: R(-4, 0, 0, [0, 0, -1.05]), 1: R(4, 0, 0), 2: R(2, 0, 0), 7: R(2, 0, -5), 25: R(-22, 3, 0), 24: R(-32, 0, -8), 28: R(-22, -3, 0), 27: R(-32, 0, 8), 43: R(-86, 0, 8), 42: R(86, 0, 0), 46: R(-86, 0, -8), 45: R(86, 0, 0) } },
      { u: 0.5, p: { 0: R(-2, 0, 0, [0, 0, -1.02]), 1: R(2, 0, 1.5), 2: R(-1, 0, 1), 7: R(-1, 0, 6), 25: R(-24, 3, 0), 24: R(-32, 0, -8), 28: R(-24, -3, 0), 27: R(-32, 0, 8), 43: R(-86, 0, 8), 42: R(88, 0, 0), 46: R(-86, 0, -8), 45: R(88, 0, 0) } },
      { u: 1.0, p: { 0: R(-4, 0, 0, [0, 0, -1.05]), 1: R(4, 0, 0), 2: R(2, 0, 0), 7: R(2, 0, -5), 25: R(-22, 3, 0), 24: R(-32, 0, -8), 28: R(-22, -3, 0), 27: R(-32, 0, 8), 43: R(-86, 0, 8), 42: R(86, 0, 0), 46: R(-86, 0, -8), 45: R(86, 0, 0) } },
    ],
  },
  anim_sit_eat: {
    fps: 16,
    frames: 32,
    loop: true,
    strideFt: 0,
    keys: [
      { u: 0.0, p: { 0: R(-2, 0, 0, [0, 0, -1.05]), 1: R(8, 0, 0), 7: R(8, 0, 0), 25: R(-38, 3, 0), 24: R(-32, 0, -12), 28: R(-42, -3, 0), 27: R(-30, 0, 12), 26: R(-10, 0, 0), 43: R(-86, 0, 8), 42: R(86, 0, 0), 46: R(-86, 0, -8), 45: R(86, 0, 0) } },
      { u: 0.35, p: { 0: R(-2, 0, 0, [0, 0, -1.05]), 1: R(10, 0, -2), 7: R(16, 0, -4), 25: R(-38, 3, 0), 24: R(-32, 0, -12), 28: R(-62, -2, 10), 27: R(-72, 0, 14), 26: R(-24, 0, 0), 43: R(-86, 0, 8), 42: R(86, 0, 0), 46: R(-86, 0, -8), 45: R(86, 0, 0) } },
      { u: 0.55, p: { 0: R(-2, 0, 0, [0, 0, -1.05]), 1: R(9, 0, -1), 7: R(12, 0, -2), 25: R(-38, 3, 0), 24: R(-32, 0, -12), 28: R(-58, -2, 8), 27: R(-68, 0, 14), 26: R(-20, 0, 0), 43: R(-86, 0, 8), 42: R(86, 0, 0), 46: R(-86, 0, -8), 45: R(86, 0, 0) } },
      { u: 1.0, p: { 0: R(-2, 0, 0, [0, 0, -1.05]), 1: R(8, 0, 0), 7: R(8, 0, 0), 25: R(-38, 3, 0), 24: R(-32, 0, -12), 28: R(-42, -3, 0), 27: R(-30, 0, 12), 26: R(-10, 0, 0), 43: R(-86, 0, 8), 42: R(86, 0, 0), 46: R(-86, 0, -8), 45: R(86, 0, 0) } },
    ],
  },
  anim_work_console: {
    fps: 18,
    frames: 28,
    loop: true,
    strideFt: 0,
    keys: [
      { u: 0.0, p: { 0: R(4, 0, 0), 1: R(6, 0, -2), 7: R(12, 0, -8), 8: R(4, 0, -4), 25: R(-36, 2, -6), 24: R(-46, 0, -8), 23: R(10, 0, 0), 28: R(-32, -2, 6), 27: R(-52, 0, 8), 26: R(-8, 0, 0), 43: R(-6, 0, 4), 46: R(-4, 0, -4) } },
      { u: 0.33, p: { 0: R(4, 0, 1), 1: R(7, 0, 2), 7: R(10, 0, 6), 8: R(3, 0, 3), 25: R(-42, 2, -4), 24: R(-44, 0, -6), 23: R(-8, 0, 0), 28: R(-38, -2, 8), 27: R(-44, 0, 8), 26: R(8, 0, 0), 43: R(-6, 0, 4), 46: R(-4, 0, -4) } },
      { u: 0.67, p: { 0: R(5, 0, -1), 1: R(5, 0, -1), 7: R(14, 0, 0), 8: R(5, 0, 0), 25: R(-32, 2, -8), 24: R(-50, 0, -8), 23: R(6, 0, 0), 28: R(-44, -2, 4), 27: R(-42, 0, 6), 26: R(-10, 0, 0), 43: R(-6, 0, 4), 46: R(-4, 0, -4) } },
      { u: 1.0, p: { 0: R(4, 0, 0), 1: R(6, 0, -2), 7: R(12, 0, -8), 8: R(4, 0, -4), 25: R(-36, 2, -6), 24: R(-46, 0, -8), 23: R(10, 0, 0), 28: R(-32, -2, 6), 27: R(-52, 0, 8), 26: R(-8, 0, 0), 43: R(-6, 0, 4), 46: R(-4, 0, -4) } },
    ],
  },
  anim_work_kneel: {
    fps: 16,
    frames: 28,
    loop: true,
    strideFt: 0,
    keys: [
      { u: 0.0, p: { 0: R(16, 0, 0, [0, 0, -1.28]), 1: R(12, 0, -4), 7: R(10, 0, 0), 25: R(-36, 3, 0), 24: R(-26, 0, -8), 28: R(-46, -3, 8), 27: R(-32, 0, 8), 26: R(0, 0, -18), 43: R(-20, 0, 6), 42: R(102, 0, 0), 46: R(-92, 0, -8), 45: R(92, 0, 0) } },
      { u: 0.5, p: { 0: R(18, 0, 0, [0, 0, -1.32]), 1: R(14, 0, 5), 7: R(14, 0, -3), 25: R(-38, 3, 0), 24: R(-28, 0, -8), 28: R(-54, -2, 12), 27: R(-24, 0, 10), 26: R(0, 0, 32), 43: R(-20, 0, 6), 42: R(102, 0, 0), 46: R(-92, 0, -8), 45: R(92, 0, 0) } },
      { u: 1.0, p: { 0: R(16, 0, 0, [0, 0, -1.28]), 1: R(12, 0, -4), 7: R(10, 0, 0), 25: R(-36, 3, 0), 24: R(-26, 0, -8), 28: R(-46, -3, 8), 27: R(-32, 0, 8), 26: R(0, 0, -18), 43: R(-20, 0, 6), 42: R(102, 0, 0), 46: R(-92, 0, -8), 45: R(92, 0, 0) } },
    ],
  },
  anim_talk_gesture: {
    fps: 20,
    frames: 32,
    loop: true,
    strideFt: 0,
    keys: [
      { u: 0.0, p: { 0: R(0, 0, 2, [0, 0, 0]), 1: R(2, 0, 4), 2: R(2, 0, 4), 7: R(2, 3, -6), 25: R(-18, 4, 0), 24: R(-34, 0, -8), 28: R(-30, -6, 8), 27: R(-48, 0, 8) } },
      { u: 0.33, p: { 0: R(0, 1.5, -3, [0.03, 0, 0.02]), 1: R(3, 0, -5), 2: R(1, 0, -6), 7: R(-4, -3, 8), 25: R(-36, 8, -8), 24: R(-52, 0, -12), 28: R(-18, -4, 0), 27: R(-32, 0, 8) } },
      { u: 0.67, p: { 0: R(0, -1.5, 1, [-0.02, 0, 0.03]), 1: R(1, 0, 2), 2: R(3, 0, 3), 7: R(5, 2, 2), 25: R(-28, 6, -10), 24: R(-44, 0, -12), 28: R(-38, -8, 10), 27: R(-44, 0, 12) } },
      { u: 1.0, p: { 0: R(0, 0, 2, [0, 0, 0]), 1: R(2, 0, 4), 2: R(2, 0, 4), 7: R(2, 3, -6), 25: R(-18, 4, 0), 24: R(-34, 0, -8), 28: R(-30, -6, 8), 27: R(-48, 0, 8) } },
    ],
  },
  anim_talk_nod: {
    fps: 16,
    frames: 32,
    loop: true,
    strideFt: 0,
    keys: [
      { u: 0.0, p: { 1: R(0.5, 0, 0), 2: R(0.5, 0, 0), 7: R(0, 0, 0), 8: R(0, 0, 0), 25: R(-6, 2, 0), 24: R(-5, 0, 0), 28: R(-6, -2, 0), 27: R(-5, 0, 0), 43: R(1.5, 0, 3), 46: R(-1.5, 0, -3) } },
      { u: 0.22, p: { 1: R(0.8, 0, 0), 2: R(0.3, 0, 0), 7: R(0, 0, 0), 8: R(0, 0, 0), 25: R(-6, 2, 0), 24: R(-5, 0, 0), 28: R(-6, -2, 0), 27: R(-5, 0, 0), 43: R(1.5, 0, 3), 46: R(-1.5, 0, -3) } },
      { u: 0.36, p: { 1: R(1.2, 0, 0), 2: R(0.5, 0, 0), 7: R(9, 0, 0), 8: R(3, 0, 0), 25: R(-6, 2, 0), 24: R(-5, 0, 0), 28: R(-6, -2, 0), 27: R(-5, 0, 0), 43: R(1.5, 0, 3), 46: R(-1.5, 0, -3) } },
      { u: 0.5, p: { 1: R(0.5, 0, 0), 2: R(0, 0, 0), 7: R(0, 0, 0), 8: R(0, 0, 0), 25: R(-6, 2, 0), 24: R(-5, 0, 0), 28: R(-6, -2, 0), 27: R(-5, 0, 0), 43: R(1.5, 0, 3), 46: R(-1.5, 0, -3) } },
      { u: 0.62, p: { 1: R(0.8, 0, 0), 2: R(0.2, 0, 0), 7: R(5.5, 0, 0), 8: R(2, 0, 0), 25: R(-6, 2, 0), 24: R(-5, 0, 0), 28: R(-6, -2, 0), 27: R(-5, 0, 0), 43: R(1.5, 0, 3), 46: R(-1.5, 0, -3) } },
      { u: 0.74, p: { 1: R(0.4, 0, 0), 2: R(0, 0, 0), 7: R(0, 0, 0), 8: R(0, 0, 0), 25: R(-6, 2, 0), 24: R(-5, 0, 0), 28: R(-6, -2, 0), 27: R(-5, 0, 0), 43: R(1.5, 0, 3), 46: R(-1.5, 0, -3) } },
      { u: 1.0, p: { 1: R(0.5, 0, 0), 2: R(0.5, 0, 0), 7: R(0, 0, 0), 8: R(0, 0, 0), 25: R(-6, 2, 0), 24: R(-5, 0, 0), 28: R(-6, -2, 0), 27: R(-5, 0, 0), 43: R(1.5, 0, 3), 46: R(-1.5, 0, -3) } },
    ],
  },
  anim_salute: {
    fps: 24,
    frames: 24,
    loop: false,
    strideFt: 0,
    keys: [
      { u: 0.0, p: { 0: R(0, 0, 0), 1: R(-1, 0, 0), 7: R(0, 0, 0), 25: R(-4, 2, 0), 24: R(-4, 0, 0), 28: R(-4, -2, 0), 27: R(-4, 0, 0) } },
      { u: 0.25, p: { 0: R(0, 0, 0), 1: R(-2, 0, 0), 7: R(-3, 0, 0), 25: R(-2, 2, 0), 24: R(-4, 0, 0), 28: R(-78, -14, 8), 27: R(-92, 0, 26), 26: R(0, 8, 0) } },
      { u: 0.72, p: { 0: R(0, 0, 0), 1: R(-2, 0, 0), 7: R(-3, 0, 0), 25: R(-2, 2, 0), 24: R(-4, 0, 0), 28: R(-78, -14, 8), 27: R(-92, 0, 26), 26: R(0, 8, 0) } },
      { u: 1.0, p: { 0: R(0, 0, 0), 1: R(-1, 0, 0), 7: R(0, 0, 0), 25: R(-4, 2, 0), 24: R(-4, 0, 0), 28: R(-4, -2, 0), 27: R(-4, 0, 0) } },
    ],
  },
  anim_brace: {
    fps: 20,
    frames: 24,
    loop: true,
    strideFt: 0,
    keys: [
      { u: 0.0, p: { 0: R(16, 0, 0, [0, 0, -0.55]), 1: R(14, 0, 0), 2: R(10, 0, 0), 7: R(-14, 0, -4), 25: R(-76, 8, 0), 24: R(-26, 0, -14), 28: R(-76, -8, 0), 27: R(-26, 0, 14), 43: R(-42, 0, 16), 42: R(64, 0, 0), 46: R(-38, 0, -16), 45: R(58, 0, 0) } },
      { u: 0.5, p: { 0: R(18, 2.5, 0, [0.05, -0.04, -0.60]), 1: R(16, -2, 0), 2: R(12, 0, 0), 7: R(-16, 0, 5), 25: R(-82, 8, 0), 24: R(-30, 0, -14), 28: R(-80, -8, 0), 27: R(-28, 0, 14), 43: R(-46, 0, 16), 42: R(68, 0, 0), 46: R(-42, 0, -16), 45: R(62, 0, 0) } },
      { u: 1.0, p: { 0: R(16, 0, 0, [0, 0, -0.55]), 1: R(14, 0, 0), 2: R(10, 0, 0), 7: R(-14, 0, -4), 25: R(-76, 8, 0), 24: R(-26, 0, -14), 28: R(-76, -8, 0), 27: R(-26, 0, 14), 43: R(-42, 0, 16), 42: R(64, 0, 0), 46: R(-38, 0, -16), 45: R(58, 0, 0) } },
    ],
  },
  anim_sleep: {
    fps: 8,
    frames: 24,
    loop: true,
    strideFt: 0,
    keys: [
      { u: 0.0, p: { 0: R(-88, 0, 0, [0, 0, -1.85]), 1: R(0, 0, 0), 2: R(0, 0, 0), 7: R(4, 0, 16), 25: R(8, 22, 0), 24: R(-18, 0, -8), 28: R(4, -18, 0), 27: R(-28, 0, 10), 43: R(2, 0, 8), 42: R(6, 0, 0), 46: R(0, 0, -6), 45: R(10, 0, 0) } },
      { u: 0.5, p: { 0: R(-88, 0, 0, [0, 0, -1.82]), 1: R(-3.5, 0, 0), 2: R(-4.5, 0, 0), 7: R(2, 0, 18), 25: R(6, 24, 0), 24: R(-20, 0, -8), 28: R(2, -20, 0), 27: R(-30, 0, 10), 43: R(2, 0, 8), 42: R(6, 0, 0), 46: R(0, 0, -6), 45: R(10, 0, 0) } },
      { u: 1.0, p: { 0: R(-88, 0, 0, [0, 0, -1.85]), 1: R(0, 0, 0), 2: R(0, 0, 0), 7: R(4, 0, 16), 25: R(8, 22, 0), 24: R(-18, 0, -8), 28: R(4, -18, 0), 27: R(-28, 0, 10), 43: R(2, 0, 8), 42: R(6, 0, 0), 46: R(0, 0, -6), 45: R(10, 0, 0) } },
    ],
  },
  anim_carry: {
    fps: 20,
    frames: 24,
    loop: true,
    strideFt: 3.2,
    keys: [
      { u: 0.0, p: { 0: R(-4, 0, 2, [0, 0, 0.03]), 1: R(-6, 0, -2), 2: R(-4, 0, -2), 7: R(6, 0, 0), 25: R(-38, 3, -8), 24: R(-44, 0, -10), 28: R(-38, -3, 8), 27: R(-44, 0, 10), 43: R(-18, 0, 3), 42: R(16, 0, 0), 46: R(16, 0, -3), 45: R(26, 0, 0) } },
      { u: 0.25, p: { 0: R(-4, 1.5, 0, [0, 0, -0.04]), 1: R(-7, 0, 0), 2: R(-4, 0, 0), 7: R(7, 0, 0), 25: R(-42, 3, -8), 24: R(-48, 0, -10), 28: R(-42, -3, 8), 27: R(-48, 0, 10), 43: R(-4, 0, 3), 42: R(8, 0, 0), 46: R(-10, 0, -3), 45: R(30, 0, 0) } },
      { u: 0.5, p: { 0: R(-4, 0, -2, [0, 0, 0.03]), 1: R(-6, 0, 2), 2: R(-4, 0, 2), 7: R(6, 0, 0), 25: R(-38, 3, -8), 24: R(-44, 0, -10), 28: R(-38, -3, 8), 27: R(-44, 0, 10), 43: R(16, 0, 3), 42: R(26, 0, 0), 46: R(-18, 0, -3), 45: R(16, 0, 0) } },
      { u: 0.75, p: { 0: R(-4, -1.5, 0, [0, 0, -0.04]), 1: R(-7, 0, 0), 2: R(-4, 0, 0), 7: R(7, 0, 0), 25: R(-42, 3, -8), 24: R(-48, 0, -10), 28: R(-42, -3, 8), 27: R(-48, 0, 10), 43: R(-10, 0, 3), 42: R(30, 0, 0), 46: R(-4, 0, -3), 45: R(8, 0, 0) } },
      { u: 1.0, p: { 0: R(-4, 0, 2, [0, 0, 0.03]), 1: R(-6, 0, -2), 2: R(-4, 0, -2), 7: R(6, 0, 0), 25: R(-38, 3, -8), 24: R(-44, 0, -10), 28: R(-38, -3, 8), 27: R(-44, 0, 10), 43: R(-18, 0, 3), 42: R(16, 0, 0), 46: R(16, 0, -3), 45: R(26, 0, 0) } },
    ],
  },
  anim_cower: {
    fps: 18,
    frames: 24,
    loop: true,
    strideFt: 0,
    keys: [
      { u: 0.0, p: { 0: R(26, 0, 0, [0, 0, -1.10]), 1: R(22, 0, -2), 2: R(18, 0, 0), 7: R(26, 0, -8), 25: R(-98, 10, -10), 24: R(-84, 0, -24), 28: R(-96, -10, 10), 27: R(-84, 0, 24), 43: R(-94, 0, 12), 42: R(106, 0, 0), 46: R(-90, 0, -12), 45: R(102, 0, 0) } },
      { u: 0.25, p: { 0: R(28, 1.8, 0, [0.02, 0, -1.12]), 1: R(24, 0, 2), 2: R(20, 0, 0), 7: R(28, 0, 6), 25: R(-102, 10, -12), 24: R(-88, 0, -26), 28: R(-98, -10, 12), 27: R(-88, 0, 26), 43: R(-96, 0, 12), 42: R(108, 0, 0), 46: R(-92, 0, -12), 45: R(104, 0, 0) } },
      { u: 0.5, p: { 0: R(26, -1.5, 0, [-0.02, 0, -1.10]), 1: R(21, 0, -1), 2: R(17, 0, 0), 7: R(25, 0, -4), 25: R(-96, 10, -10), 24: R(-82, 0, -24), 28: R(-96, -10, 10), 27: R(-82, 0, 24), 43: R(-94, 0, 12), 42: R(106, 0, 0), 46: R(-90, 0, -12), 45: R(102, 0, 0) } },
      { u: 1.0, p: { 0: R(26, 0, 0, [0, 0, -1.10]), 1: R(22, 0, -2), 2: R(18, 0, 0), 7: R(26, 0, -8), 25: R(-98, 10, -10), 24: R(-84, 0, -24), 28: R(-96, -10, 10), 27: R(-84, 0, 24), 43: R(-94, 0, 12), 42: R(106, 0, 0), 46: R(-90, 0, -12), 45: R(102, 0, 0) } },
    ],
  },
};

// ------------------------------------------------------------------ Mesh Builder (.osmm v1 & v2)

class MeshBuilder {
  constructor() {
    this.pos = [];
    this.norm = [];
    this.uv = [];
    this.idx = [];
    this.boneIdx = [];
    this.boneWt = [];
  }

  vert(p, n, uv, bi = [0, 0, 0, 0], bw = [255, 0, 0, 0]) {
    const nl = Math.hypot(n[0], n[1], n[2]) || 1;
    this.pos.push(p[0], p[1], p[2]);
    this.norm.push(n[0] / nl, n[1] / nl, n[2] / nl);
    this.uv.push(uv[0], uv[1]);
    this.boneIdx.push(bi[0], bi[1], bi[2], bi[3]);
    this.boneWt.push(bw[0], bw[1], bw[2], bw[3]);
    return (this.pos.length / 3) - 1;
  }

  tri(a, b, c) {
    this.idx.push(a, b, c);
  }

  addBox(cx, cy, cz, sx, sy, sz, uvRect = [0, 0, 1, 1], skin = null) {
    const hx = sx * 0.5, hy = sy * 0.5, hz = sz * 0.5;
    const [u0, v0, u1, v1] = uvRect;
    const faces = [
      { n: [1, 0, 0], c: [[hx, -hy, -hz], [hx, hy, -hz], [hx, hy, hz], [hx, -hy, hz]] },
      { n: [-1, 0, 0], c: [[-hx, hy, -hz], [-hx, -hy, -hz], [-hx, -hy, hz], [-hx, hy, hz]] },
      { n: [0, 1, 0], c: [[hx, hy, -hz], [-hx, hy, -hz], [-hx, hy, hz], [hx, hy, hz]] },
      { n: [0, -1, 0], c: [[-hx, -hy, -hz], [hx, -hy, -hz], [hx, -hy, hz], [-hx, -hy, hz]] },
      { n: [0, 0, 1], c: [[-hx, -hy, hz], [hx, -hy, hz], [hx, hy, hz], [-hx, hy, hz]] },
      { n: [0, 0, -1], c: [[-hx, hy, -hz], [hx, hy, -hz], [hx, -hy, -hz], [-hx, -hy, -hz]] },
    ];
    for (const f of faces) {
      const uvs = [[u0, v0], [u1, v0], [u1, v1], [u0, v1]];
      const ids = f.c.map((pt, k) => {
        const wp = [cx + pt[0], cy + pt[1], cz + pt[2]];
        const s = skin ? skin(wp) : { bi: [0, 0, 0, 0], bw: [255, 0, 0, 0] };
        return this.vert(wp, f.n, uvs[k], s.bi, s.bw);
      });
      this.tri(ids[0], ids[1], ids[2]);
      this.tri(ids[0], ids[2], ids[3]);
    }
  }

  addCylinder(cx, cy, cz, rBot, rTop, height, segs, uvRect = [0, 0, 1, 1], skin = null, capBot = true, capTop = true) {
    const [u0, v0, u1, v1] = uvRect;
    const z0 = cz - height * 0.5;
    const z1 = cz + height * 0.5;
    const slope = (rBot - rTop) / Math.max(1e-5, height);
    const botRing = [];
    const topRing = [];
    for (let i = 0; i <= segs; i++) {
      const t = i / segs;
      const a = t * TWO_PI;
      const ca = Math.cos(a), sa = Math.sin(a);
      const u = u0 + (u1 - u0) * t;
      const p0 = [cx + ca * rBot, cy + sa * rBot, z0];
      const p1 = [cx + ca * rTop, cy + sa * rTop, z1];
      const n = [ca, sa, slope];
      const s0 = skin ? skin(p0) : { bi: [0, 0, 0, 0], bw: [255, 0, 0, 0] };
      const s1 = skin ? skin(p1) : { bi: [0, 0, 0, 0], bw: [255, 0, 0, 0] };
      botRing.push(this.vert(p0, n, [u, v0], s0.bi, s0.bw));
      topRing.push(this.vert(p1, n, [u, v1], s1.bi, s1.bw));
    }
    for (let i = 0; i < segs; i++) {
      this.tri(botRing[i], botRing[i + 1], topRing[i + 1]);
      this.tri(botRing[i], topRing[i + 1], topRing[i]);
    }
    if (capBot && rBot > 1e-5) {
      const cp = [cx, cy, z0];
      const cs = skin ? skin(cp) : { bi: [0, 0, 0, 0], bw: [255, 0, 0, 0] };
      const center = this.vert(cp, [0, 0, -1], [(u0 + u1) * 0.5, (v0 + v1) * 0.5], cs.bi, cs.bw);
      const ring = [];
      for (let i = 0; i <= segs; i++) {
        const a = (i / segs) * TWO_PI;
        const p = [cx + Math.cos(a) * rBot, cy + Math.sin(a) * rBot, z0];
        const s = skin ? skin(p) : { bi: [0, 0, 0, 0], bw: [255, 0, 0, 0] };
        ring.push(this.vert(p, [0, 0, -1], [u0 + (u1 - u0) * (0.5 + 0.5 * Math.cos(a)), v0 + (v1 - v0) * (0.5 + 0.5 * Math.sin(a))], s.bi, s.bw));
      }
      for (let i = 0; i < segs; i++) this.tri(center, ring[i + 1], ring[i]);
    }
    if (capTop && rTop > 1e-5) {
      const cp = [cx, cy, z1];
      const cs = skin ? skin(cp) : { bi: [0, 0, 0, 0], bw: [255, 0, 0, 0] };
      const center = this.vert(cp, [0, 0, 1], [(u0 + u1) * 0.5, (v0 + v1) * 0.5], cs.bi, cs.bw);
      const ring = [];
      for (let i = 0; i <= segs; i++) {
        const a = (i / segs) * TWO_PI;
        const p = [cx + Math.cos(a) * rTop, cy + Math.sin(a) * rTop, z1];
        const s = skin ? skin(p) : { bi: [0, 0, 0, 0], bw: [255, 0, 0, 0] };
        ring.push(this.vert(p, [0, 0, 1], [u0 + (u1 - u0) * (0.5 + 0.5 * Math.cos(a)), v0 + (v1 - v0) * (0.5 + 0.5 * Math.sin(a))], s.bi, s.bw));
      }
      for (let i = 0; i < segs; i++) this.tri(center, ring[i], ring[i + 1]);
    }
  }

  addLathe(profile, segs, uvRect = [0, 0, 1, 1], skin = null) {
    const [u0, v0, u1, v1] = uvRect;
    const rings = [];
    for (let j = 0; j < profile.length; j++) {
      const [r, z] = profile[j];
      const prev = profile[Math.max(0, j - 1)];
      const next = profile[Math.min(profile.length - 1, j + 1)];
      const dr = next[0] - prev[0];
      const dz = next[1] - prev[1];
      const nr = dz;
      const nz = -dr;
      const tv = j / Math.max(1, profile.length - 1);
      const ring = [];
      for (let i = 0; i <= segs; i++) {
        const tu = i / segs;
        const a = tu * TWO_PI;
        const ca = Math.cos(a), sa = Math.sin(a);
        const p = [ca * r, sa * r, z];
        const n = [ca * nr, sa * nr, nz];
        const s = skin ? skin(p) : { bi: [0, 0, 0, 0], bw: [255, 0, 0, 0] };
        ring.push(this.vert(p, n, [u0 + (u1 - u0) * tu, v0 + (v1 - v0) * tv], s.bi, s.bw));
      }
      rings.push(ring);
    }
    for (let j = 0; j < rings.length - 1; j++) {
      for (let i = 0; i < segs; i++) {
        const a = rings[j][i], b = rings[j][i + 1], c = rings[j + 1][i + 1], d = rings[j + 1][i];
        this.tri(a, b, c);
        this.tri(a, c, d);
      }
    }
  }

  addTube(points, radius, segs, uvRect = [0, 0, 1, 1], skin = null) {
    const [u0, v0, u1, v1] = uvRect;
    const rings = [];
    for (let j = 0; j < points.length; j++) {
      const p = points[j];
      const pPrev = points[Math.max(0, j - 1)];
      const pNext = points[Math.min(points.length - 1, j + 1)];
      let tx = pNext[0] - pPrev[0], ty = pNext[1] - pPrev[1], tz = pNext[2] - pPrev[2];
      const tl = Math.hypot(tx, ty, tz) || 1;
      tx /= tl; ty /= tl; tz /= tl;
      // Pick non-collinear up vector to form stable frame.
      let ux = 0, uy = 1, uz = 0;
      if (Math.abs(ty) > 0.9) { ux = 1; uy = 0; uz = 0; }
      let nx = ty * uz - tz * uy, ny = tz * ux - tx * uz, nz = tx * uy - ty * ux;
      const nl = Math.hypot(nx, ny, nz) || 1;
      nx /= nl; ny /= nl; nz /= nl;
      const bx = ty * nz - tz * ny, by = tz * nx - tx * nz, bz = tx * ny - ty * nx;
      const tv = j / Math.max(1, points.length - 1);
      const ring = [];
      for (let i = 0; i <= segs; i++) {
        const tu = i / segs;
        const a = tu * TWO_PI;
        const ca = Math.cos(a), sa = Math.sin(a);
        const rx = nx * ca + bx * sa, ry = ny * ca + by * sa, rz = nz * ca + bz * sa;
        const vp = [p[0] + rx * radius, p[1] + ry * radius, p[2] + rz * radius];
        const s = skin ? skin(vp) : { bi: [0, 0, 0, 0], bw: [255, 0, 0, 0] };
        ring.push(this.vert(vp, [rx, ry, rz], [u0 + (u1 - u0) * tu, v0 + (v1 - v0) * tv], s.bi, s.bw));
      }
      rings.push(ring);
    }
    for (let j = 0; j < rings.length - 1; j++) {
      for (let i = 0; i < segs; i++) {
        this.tri(rings[j][i], rings[j][i + 1], rings[j + 1][i + 1]);
        this.tri(rings[j][i], rings[j + 1][i + 1], rings[j + 1][i]);
      }
    }
  }

  toOsmmV1() {
    const vc = this.pos.length / 3;
    const ic = this.idx.length;
    const buf = Buffer.alloc(16 + vc * 32 + ic * 4);
    buf.write('OSMM', 0, 4, 'ascii');
    buf.writeUInt32LE(1, 4);
    buf.writeUInt32LE(vc, 8);
    buf.writeUInt32LE(ic, 12);
    let ptr = 16;
    for (const f of this.pos) { buf.writeFloatLE(f, ptr); ptr += 4; }
    for (const f of this.norm) { buf.writeFloatLE(f, ptr); ptr += 4; }
    for (const f of this.uv) { buf.writeFloatLE(f, ptr); ptr += 4; }
    for (const i of this.idx) { buf.writeUInt32LE(i, ptr); ptr += 4; }
    return buf;
  }

  toOsmmV2(joints, clips) {
    return encodeOsmmV2({
      positions: new Float32Array(this.pos),
      normals: new Float32Array(this.norm),
      uvs: new Float32Array(this.uv),
      indices: new Uint32Array(this.idx),
      boneIdx: new Uint8Array(this.boneIdx),
      boneWt: new Uint8Array(this.boneWt),
      joints,
      clips,
    });
  }
}

// ------------------------------------------------------------------ 4 Handheld Props

function genPropDatapad() {
  const m = new MeshBuilder();
  // Chassis body (lower UV half), screen inset plate (upper-left), grip side rails (upper-right).
  m.addBox(0, 0, 0, 0.72, 0.96, 0.06, [0.05, 0.52, 0.95, 0.95]);
  m.addBox(0, 0.02, 0.036, 0.58, 0.74, 0.015, [0.04, 0.04, 0.48, 0.48]);
  m.addBox(-0.37, 0, 0, 0.04, 0.62, 0.075, [0.55, 0.05, 0.95, 0.45]);
  m.addBox(0.37, 0, 0, 0.04, 0.62, 0.075, [0.55, 0.05, 0.95, 0.45]);

  const c = new Canvas(256, 256);
  c.fillRect(0, 0, 256, 256, (x, y) => {
    const n = (valueNoise(x, y, 10, 601) - 0.5) * 14;
    if (x < 128 && y < 128) {
      // Glowing cyan/slate telemetry UI screen
      const bar = (y > 22 && y < 34 && x > 14 && x < 106)
        || (y > 50 && y < 58 && x > 14 && x < 84)
        || (y > 68 && y < 76 && x > 14 && x < 98)
        || (y > 90 && y < 104 && x > 14 && x < 64);
      const grid = (x % 16 === 0) || (y % 16 === 0);
      if (bar) return [126, 232, 248, 255];
      if (grid) return [28, 72, 92, 255];
      return [18, 44, 62, 255];
    }
    if (x >= 128 && y < 128) {
      const rib = (y % 12 < 6) ? 14 : -10;
      return [48 + rib + n, 52 + rib + n, 58 + rib + n, 255];
    }
    return [68 + n, 76 + n, 86 + n, 255];
  });
  return { osmm: m.toOsmmV1(), png: c.toPng() };
}

function genPropMug() {
  const m = new MeshBuilder();
  // Outer mug body (-0.18..+0.16), rim (outer-to-inner so +Z upward), single top-down inner wall + floor, liquid disc, D-handle.
  m.addCylinder(0, 0, -0.01, 0.16, 0.17, 0.34, 16, [0.02, 0.04, 0.98, 0.48], null, true, false);
  m.addLathe([[0.17, 0.16], [0.158, 0.18], [0.145, 0.16]], 16, [0.52, 0.52, 0.98, 0.72]);
  m.addLathe([[0.145, 0.16], [0.135, -0.14], [0, -0.14]], 16, [0.02, 0.54, 0.48, 0.96]);
  m.addCylinder(0, 0, 0.11, 0.138, 0.138, 0.01, 14, [0.54, 0.74, 0.96, 0.96], null, false, true);
  m.addTube([
    [0.16, 0, 0.10],
    [0.26, 0, 0.11],
    [0.29, 0, 0.0],
    [0.25, 0, -0.10],
    [0.155, 0, -0.10],
  ], 0.026, 8, [0.52, 0.52, 0.98, 0.72]);

  const c = new Canvas(256, 256);
  c.fillRect(0, 0, 256, 256, (x, y) => {
    const n = (valueNoise(x, y, 8, 602) - 0.5) * 10;
    if (y < 128) {
      const band = y > 46 && y < 74;
      if (band) return [192 + n, 120 + n, 48 + n, 255];
      return [214 + n, 212 + n, 206 + n, 255];
    }
    if (x < 128) return [176 + n, 178 + n, 180 + n, 255];
    if (y < 188) return [200 + n, 198 + n, 192 + n, 255];
    return [76 + n, 44 + n, 28 + n, 255]; // Dark roast inside.
  });
  return { osmm: m.toOsmmV1(), png: c.toPng() };
}

function genPropWrench() {
  const m = new MeshBuilder();
  // Shaft, rubber grip sleeve, twin open-jaw head, rear box collar.
  m.addBox(0, 0, 0, 0.10, 0.88, 0.045, [0.04, 0.04, 0.96, 0.46]);
  m.addBox(0, -0.06, 0, 0.125, 0.42, 0.065, [0.04, 0.54, 0.48, 0.96]);
  m.addBox(0, 0.48, 0, 0.24, 0.12, 0.055, [0.04, 0.04, 0.96, 0.46]);
  m.addBox(-0.085, 0.59, 0, 0.07, 0.14, 0.055, [0.04, 0.04, 0.96, 0.46]);
  m.addBox(0.085, 0.59, 0, 0.07, 0.14, 0.055, [0.04, 0.04, 0.96, 0.46]);
  m.addCylinder(0, -0.49, 0, 0.105, 0.105, 0.06, 12, [0.54, 0.54, 0.96, 0.96]);

  const c = new Canvas(256, 256);
  c.fillRect(0, 0, 256, 256, (x, y) => {
    const brush = (valueNoise(x * 0.2, y * 1.8, 6, 603) - 0.5) * 24;
    if (y < 128) return [170 + brush, 176 + brush, 184 + brush, 255];
    if (x < 128) {
      const knurl = ((x + y) % 10 < 5) ? -14 : 12;
      return [204 + knurl, 126 + knurl * 0.6, 36, 255];
    }
    return [136 + brush, 142 + brush, 150 + brush, 255];
  });
  return { osmm: m.toOsmmV1(), png: c.toPng() };
}

function genPropCrate() {
  const m = new MeshBuilder();
  // Core cargo box + reinforced corner posts + lid overhang + side grip bars.
  m.addBox(0, 0, 0, 1.18, 0.92, 0.86, [0.02, 0.02, 0.98, 0.68]);
  for (const sx of [-0.56, 0.56]) {
    for (const sy of [-0.43, 0.43]) {
      m.addBox(sx, sy, 0, 0.12, 0.12, 0.94, [0.04, 0.72, 0.48, 0.98]);
    }
  }
  m.addBox(0, 0, 0.46, 1.26, 1.00, 0.08, [0.52, 0.72, 0.98, 0.98]);
  m.addBox(-0.62, 0, 0.12, 0.06, 0.36, 0.08, [0.04, 0.72, 0.48, 0.98]);
  m.addBox(0.62, 0, 0.12, 0.06, 0.36, 0.08, [0.04, 0.72, 0.48, 0.98]);

  const c = new Canvas(256, 256);
  c.fillRect(0, 0, 256, 256, (x, y) => {
    const n = (valueNoise(x, y, 14, 604) - 0.5) * 18;
    if (y < 176) {
      const border = x < 18 || x > 238 || y < 18 || y > 158;
      const hazard = y > 132 && y < 156 && x > 24 && x < 232;
      const stencil = y > 46 && y < 68 && x > 44 && x < 146 && (x % 14 < 9);
      if (hazard) return (((x + y) % 24) < 12) ? [220, 178, 44, 255] : [36, 38, 42, 255];
      if (stencil) return [214, 218, 220, 255];
      if (border) return [84 + n, 92 + n, 98 + n, 255];
      return [112 + n, 122 + n, 128 + n, 255];
    }
    if (x < 128) return [60 + n, 64 + n, 70 + n, 255];
    return [94 + n, 100 + n, 108 + n, 255];
  });
  return { osmm: m.toOsmmV1(), png: c.toPng() };
}

// ------------------------------------------------------------------ Skeletal Showcase Rig (.osmm v2)

function genServiceDroid() {
  const joints = [
    { name: 'root', parentIndex: -1, worldPos: [0, 0, 0] },
    { name: 'chassis', parentIndex: 0, worldPos: [0, 0, 1.35] },
    { name: 'gimbal_head', parentIndex: 1, worldPos: [0, 0, 2.50] },
    { name: 'arm_left', parentIndex: 1, worldPos: [-0.85, 0.15, 1.60] },
    { name: 'arm_right', parentIndex: 1, worldPos: [0.85, 0.15, 1.60] },
    { name: 'beacon_top', parentIndex: 2, worldPos: [0, -0.05, 3.12] },
  ].map((j, idx, all) => {
    const p = j.parentIndex >= 0 ? all[j.parentIndex].worldPos : [0, 0, 0];
    return {
      name: j.name,
      parentIndex: j.parentIndex,
      invBind: [1, 0, 0, -j.worldPos[0], 0, 1, 0, -j.worldPos[1], 0, 0, 1, -j.worldPos[2]],
      restPos: [j.worldPos[0] - p[0], j.worldPos[1] - p[1], j.worldPos[2] - p[2]],
      restRot: [0, 0, 0, 1],
      restScale: [1, 1, 1],
    };
  });

  const rigid = (j) => () => ({ bi: [j, 0, 0, 0], bw: [255, 0, 0, 0] });
  const blendZ = (j0, j1, z0, z1) => (p) => {
    const t = clamp((p[2] - z0) / (z1 - z0), 0, 1);
    const w = normalizeWeights4(1 - t, t, 0, 0);
    return { bi: [j0, j1, 0, 0], bw: w };
  };

  const m = new MeshBuilder();
  // Hover skirt & thruster ring (root, blending into chassis at top collar)
  m.addLathe([
    [0.02, 0.18],
    [0.44, 0.18],
    [0.62, 0.34],
    [0.66, 0.62],
    [0.50, 0.84],
    [0.40, 0.98],
  ], 16, [0.02, 0.52, 0.48, 0.98], blendZ(0, 1, 0.72, 1.00));

  // Rounded chassis housing (chassis) + front telemetry core box
  m.addLathe([
    [0.40, 0.96],
    [0.72, 1.12],
    [0.78, 1.56],
    [0.68, 2.02],
    [0.48, 2.24],
    [0.36, 2.34],
  ], 16, [0.02, 0.02, 0.66, 0.48], blendZ(1, 2, 2.18, 2.38));
  m.addBox(0, 0.72, 1.58, 0.54, 0.18, 0.44, [0.68, 0.04, 0.98, 0.30], rigid(1));

  // Gimbal sensor head (gimbal_head) + visor pod
  m.addLathe([
    [0.34, 2.34],
    [0.52, 2.48],
    [0.54, 2.74],
    [0.44, 2.98],
    [0.22, 3.12],
    [0.02, 3.14],
  ], 16, [0.52, 0.52, 0.98, 0.96], rigid(2));
  m.addBox(0, 0.48, 2.68, 0.58, 0.16, 0.18, [0.68, 0.32, 0.87, 0.50], rigid(2));

  // Left scanner arm (arm_left, blended gently at shoulder collar into chassis)
  const leftSkin = (p) => {
    const t = clamp((-p[0] - 0.68) / 0.22, 0, 1);
    return { bi: [1, 3, 0, 0], bw: normalizeWeights4(1 - t, t, 0, 0) };
  };
  m.addBox(-0.84, 0.15, 1.60, 0.28, 0.24, 0.28, [0.04, 0.52, 0.46, 0.96], leftSkin);
  m.addBox(-1.02, 0.48, 1.54, 0.16, 0.64, 0.16, [0.04, 0.04, 0.64, 0.46], rigid(3));
  m.addCylinder(-1.02, 0.86, 1.54, 0.10, 0.07, 0.18, 10, [0.89, 0.32, 0.99, 0.50], rigid(3));

  // Right manipulator arm (arm_right)
  const rightSkin = (p) => {
    const t = clamp((p[0] - 0.68) / 0.22, 0, 1);
    return { bi: [1, 4, 0, 0], bw: normalizeWeights4(1 - t, t, 0, 0) };
  };
  m.addBox(0.84, 0.15, 1.60, 0.28, 0.24, 0.28, [0.04, 0.52, 0.46, 0.96], rightSkin);
  m.addBox(1.02, 0.46, 1.54, 0.16, 0.60, 0.16, [0.04, 0.04, 0.64, 0.46], rigid(4));
  m.addBox(0.95, 0.84, 1.54, 0.05, 0.22, 0.12, [0.04, 0.52, 0.46, 0.96], rigid(4));
  m.addBox(1.09, 0.84, 1.54, 0.05, 0.22, 0.12, [0.04, 0.52, 0.46, 0.96], rigid(4));

  // Top rotating beacon mast (beacon_top)
  m.addCylinder(0, -0.05, 3.24, 0.05, 0.04, 0.28, 8, [0.04, 0.52, 0.46, 0.96], rigid(5));
  m.addCylinder(0, -0.05, 3.42, 0.09, 0.09, 0.10, 12, [0.89, 0.32, 0.99, 0.50], rigid(5));

  const c = new Canvas(512, 512);
  c.fillRect(0, 0, 512, 512, (x, y) => {
    const n = (valueNoise(x, y, 16, 701) - 0.5) * 14;
    // Lower-left: dark titanium base skirt / joints
    if (x < 256 && y >= 256) {
      const vent = y > 340 && y < 440 && (y % 16 < 6);
      return vent ? [24, 28, 34, 255] : [64 + n, 70 + n, 78 + n, 255];
    }
    // Right mid: glowing cyan optic visor & emitter lens
    if (x >= 340 && y >= 156 && y < 260) {
      const center = Math.abs(y - 208) < 18;
      return center ? [116, 236, 252, 255] : [26, 72, 92, 255];
    }
    // Right top: chest status panel
    if (x >= 340 && y < 156) {
      const led = y > 52 && y < 86 && x > 380 && x < 460;
      return led ? [238, 152, 46, 255] : [40 + n, 46 + n, 54 + n, 255];
    }
    // Ceramic off-white chassis & head with industrial orange stripe & panel seams.
    const seam = (x % 128 < 4) || (y % 128 < 4);
    const stripe = (y > 108 && y < 136 && x < 340) || (y > 356 && y < 382 && x >= 256);
    if (seam) return [52, 58, 66, 255];
    if (stripe) return [224, 128, 42, 255];
    return [216 + n, 218 + n, 214 + n, 255];
  });

  return {
    osmm: m.toOsmmV2(joints, ['idle', 'walk', 'work_console', 'talk_nod']),
    png: c.toPng(),
  };
}

// ------------------------------------------------------------------ 8 Spatial Audio WAVs

function normalizePeak(samples, peak = 0.85) {
  let max = 0;
  for (let i = 0; i < samples.length; i++) {
    const a = Math.abs(samples[i]);
    if (a > max) max = a;
  }
  if (max > 1e-6) {
    const g = peak / max;
    for (let i = 0; i < samples.length; i++) samples[i] *= g;
  }
  return samples;
}

function makeLoopSeamless(samples, fadeSamples) {
  const n = samples.length;
  const f = Math.min(fadeSamples, Math.floor(n / 4));
  for (let i = 0; i < f; i++) {
    const t = i / f;
    samples[i] = samples[n - f + i] * (1 - t) + samples[i] * t;
  }
  return samples.subarray(0, n - f);
}

function fadeEdges(samples, sr, inSec = 0.008, outSec = 0.025) {
  const inLen = Math.min(samples.length, Math.floor(sr * inSec));
  const outLen = Math.min(samples.length, Math.floor(sr * outSec));
  for (let i = 0; i < inLen; i++) samples[i] *= i / Math.max(1, inLen);
  for (let i = 0; i < outLen; i++) samples[samples.length - 1 - i] *= i / Math.max(1, outLen);
  return samples;
}

function makeBandpass(freq, q, sr) {
  const w0 = (TWO_PI * freq) / sr;
  const alpha = Math.sin(w0) / (2 * q);
  const cosw = Math.cos(w0);
  const a0 = 1 + alpha;
  const b0 = alpha / a0;
  const b2 = -alpha / a0;
  const a1 = (-2 * cosw) / a0;
  const a2 = (1 - alpha) / a0;
  let x1 = 0, x2 = 0, y1 = 0, y2 = 0;
  return (x) => {
    const y = b0 * x + b2 * x2 - a1 * y1 - a2 * y2;
    x2 = x1; x1 = x; y2 = y1; y1 = y;
    return y;
  };
}

function genMurmurShip(sr) {
  const fade = Math.floor(sr * 0.15);
  const n = Math.floor(sr * 4.0) + fade;
  const out = new Float32Array(n);
  const rng = makeRng(0x1101);
  const bpLow = makeBandpass(180, 1.4, sr);
  const bpMid = makeBandpass(460, 2.2, sr);
  let lp = 0;
  for (let i = 0; i < n; i++) {
    const t = i / sr;
    const white = rng() * 2 - 1;
    lp += (white - lp) * 0.04;
    const hum = 0.24 * Math.sin(TWO_PI * 58 * t) + 0.11 * Math.sin(TWO_PI * 116 * t);
    const mod = 0.72 + 0.28 * Math.sin(TWO_PI * 0.5 * t);
    const telemetry = 0.04 * Math.sin(TWO_PI * 620 * t) * Math.max(0, Math.sin(TWO_PI * 0.75 * t - 0.8));
    out[i] = Math.tanh(hum + lp * 1.4 + (bpLow(white) * 0.7 + bpMid(white) * 0.28) * mod + telemetry);
  }
  return normalizePeak(makeLoopSeamless(out, fade), 0.72);
}

function genMurmurCantina(sr) {
  const fade = Math.floor(sr * 0.15);
  const n = Math.floor(sr * 4.0) + fade;
  const out = new Float32Array(n);
  const rng = makeRng(0x1102);
  const f1 = makeBandpass(380, 3.2, sr);
  const f2 = makeBandpass(760, 3.6, sr);
  const f3 = makeBandpass(1220, 4.0, sr);
  let clinkEnv = 0;
  let clinkPhase = 0;
  for (let i = 0; i < n; i++) {
    const t = i / sr;
    const white = rng() * 2 - 1;
    const m1 = 0.55 + 0.45 * Math.sin(TWO_PI * 3.1 * t + 0.4);
    const m2 = 0.55 + 0.45 * Math.sin(TWO_PI * 4.7 * t + 1.9);
    const m3 = 0.55 + 0.45 * Math.sin(TWO_PI * 2.3 * t + 3.2);
    const crowd = f1(white) * m1 * 1.5 + f2(white) * m2 * 1.1 + f3(white) * m3 * 0.7;
    if (rng() > 0.99993) clinkEnv = 0.45;
    clinkEnv *= 0.9988;
    clinkPhase += TWO_PI * 2460 / sr;
    const clink = Math.sin(clinkPhase) * clinkEnv * 0.22;
    const room = 0.08 * Math.sin(TWO_PI * 84 * t);
    out[i] = Math.tanh(crowd + clink + room);
  }
  return normalizePeak(makeLoopSeamless(out, fade), 0.74);
}

function genMurmurPlaza(sr) {
  const fade = Math.floor(sr * 0.15);
  const n = Math.floor(sr * 4.0) + fade;
  const out = new Float32Array(n);
  const rng = makeRng(0x1103);
  const breeze = makeBandpass(320, 1.0, sr);
  const wash = makeBandpass(980, 2.2, sr);
  const chatter = makeBandpass(580, 3.0, sr);
  let lp = 0;
  for (let i = 0; i < n; i++) {
    const t = i / sr;
    const white = rng() * 2 - 1;
    lp += (white - lp) * 0.06;
    const gust = 0.6 + 0.4 * Math.sin(TWO_PI * 0.25 * t);
    const mur = 0.5 + 0.5 * Math.sin(TWO_PI * 1.7 * t + 0.7);
    const chime = 0.05 * Math.sin(TWO_PI * 784 * t) * Math.exp(-((t % 2.0) * 6.5));
    out[i] = Math.tanh((breeze(white) * 1.2 + lp * 0.9) * gust + chatter(white) * mur * 0.8 + wash(white) * 0.35 + chime);
  }
  return normalizePeak(makeLoopSeamless(out, fade), 0.72);
}

function genChatter(sr, seed, baseFreq, syllables, dur) {
  const n = Math.floor(sr * dur);
  const out = new Float32Array(n);
  const rng = makeRng(seed);
  const bp1 = makeBandpass(baseFreq * 3.1, 4.5, sr);
  const bp2 = makeBandpass(baseFreq * 6.2, 5.0, sr);
  let phase = 0;
  for (let i = 0; i < n; i++) {
    const t = i / sr;
    const u = t / dur;
    const syl = u * syllables;
    const local = syl - Math.floor(syl);
    const env = Math.sin(clamp(local, 0, 1) * Math.PI) * Math.sin(clamp(u, 0, 1) * Math.PI);
    const pitch = baseFreq * (1 + 0.14 * Math.sin(TWO_PI * 0.8 * u) + 0.05 * Math.sin(TWO_PI * syl));
    phase += (TWO_PI * pitch) / sr;
    // Soft glottal pulse approximation filtered through twin vocal formants.
    const buzz = 0.6 * Math.sin(phase) + 0.28 * Math.sin(phase * 2) + 0.12 * Math.sin(phase * 3) + (rng() * 2 - 1) * 0.15;
    out[i] = Math.tanh((bp1(buzz) * 2.2 + bp2(buzz) * 1.2) * env * 2.4);
  }
  return normalizePeak(fadeEdges(out, sr, 0.01, 0.03), 0.76);
}

function genStepMetal(sr) {
  const n = Math.floor(sr * 0.28);
  const out = new Float32Array(n);
  const rng = makeRng(0x1201);
  const ring1 = makeBandpass(410, 10.0, sr);
  const ring2 = makeBandpass(920, 12.0, sr);
  for (let i = 0; i < n; i++) {
    const t = i / sr;
    const white = rng() * 2 - 1;
    const thud = Math.sin(TWO_PI * (95 + 60 * Math.exp(-t * 40)) * t) * Math.exp(-t * 28);
    const clack = (ring1(white) * 1.6 + ring2(white) * 1.1) * Math.exp(-t * 18);
    out[i] = Math.tanh(thud * 0.9 + clack * 1.4);
  }
  return normalizePeak(fadeEdges(out, sr, 0.002, 0.025), 0.82);
}

function genStepStone(sr) {
  const n = Math.floor(sr * 0.28);
  const out = new Float32Array(n);
  const rng = makeRng(0x1202);
  const grit = makeBandpass(1180, 1.8, sr);
  let lp = 0;
  for (let i = 0; i < n; i++) {
    const t = i / sr;
    const white = rng() * 2 - 1;
    lp += (white - lp) * 0.16;
    const heel = Math.sin(TWO_PI * 76 * t) * Math.exp(-t * 36);
    const toe = t > 0.055 ? grit(white) * Math.exp(-(t - 0.055) * 26) * 0.75 : 0;
    const crunch = lp * Math.exp(-t * 22) * 1.3;
    out[i] = Math.tanh(heel * 0.85 + crunch + toe);
  }
  return normalizePeak(fadeEdges(out, sr, 0.002, 0.025), 0.80);
}

// ------------------------------------------------------------------ retarget.json

function buildRetargetJson() {
  const canonicalSlots = {
    0: 'torso_waist',
    1: 'torso_1',
    2: 'torso_2',
    3: 'torso_3',
    4: 'torso_4',
    5: 'torso_5',
    6: 'torso_6',
    7: 'head_0',
    8: 'neck_0_0',
    9: 'neck_0_1',
    10: 'neck_0_2',
    11: 'neck_0_3',
    12: 'head_1',
    13: 'neck_1_0',
    14: 'neck_1_1',
    15: 'neck_1_2',
    16: 'neck_1_3',
    17: 'tail_0',
    18: 'tail_1',
    19: 'tail_2',
    20: 'tail_3',
    21: 'tail_4',
    22: 'tail_5',
    23: 'arm_p0_left_hand',
    24: 'arm_p0_left_fore',
    25: 'arm_p0_left_upper',
    26: 'arm_p0_right_hand',
    27: 'arm_p0_right_fore',
    28: 'arm_p0_right_upper',
    29: 'arm_p1_left_hand',
    30: 'arm_p1_left_fore',
    31: 'arm_p1_left_upper',
    32: 'arm_p1_right_hand',
    33: 'arm_p1_right_fore',
    34: 'arm_p1_right_upper',
    35: 'arm_p2_left_hand',
    36: 'arm_p2_left_fore',
    37: 'arm_p2_left_upper',
    38: 'arm_p2_right_hand',
    39: 'arm_p2_right_fore',
    40: 'arm_p2_right_upper',
    41: 'leg_p0_left_foot',
    42: 'leg_p0_left_calf',
    43: 'leg_p0_left_thigh',
    44: 'leg_p0_right_foot',
    45: 'leg_p0_right_calf',
    46: 'leg_p0_right_thigh',
    47: 'leg_p1_left_foot',
    48: 'leg_p1_left_calf',
    49: 'leg_p1_left_thigh',
    50: 'leg_p1_right_foot',
    51: 'leg_p1_right_calf',
    52: 'leg_p1_right_thigh',
    53: 'leg_p2_left_foot',
    54: 'leg_p2_left_calf',
    55: 'leg_p2_left_thigh',
    56: 'leg_p2_right_foot',
    57: 'leg_p2_right_calf',
    58: 'leg_p2_right_thigh',
    59: 'jaw_0',
    60: 'jaw_1',
  };

  const identityMap = (slots) => {
    const m = {};
    for (const s of slots) m[String(s)] = s;
    return m;
  };

  const humanoidSlots = [0, 1, 2, 7, 8, 9, 23, 24, 25, 26, 27, 28, 41, 42, 43, 44, 45, 46];
  const quadSlots = [0, 1, 2, 7, 8, 9, 41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, 52];
  const hexSlots = [0, 1, 2, 7, 8, 9, 41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, 52, 53, 54, 55, 56, 57, 58];
  const wingedSlots = [0, 1, 2, 7, 8, 9, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 41, 42, 43, 44, 45, 46];
  const tailedSlots = [0, 1, 2, 7, 8, 9, 17, 18, 19, 20, 23, 24, 25, 26, 27, 28, 41, 42, 43, 44, 45, 46];
  const seraphSlots = [0, 1, 2, 7, 8, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 41, 42, 43, 44, 45, 46];
  const droneSlots = [0, 1, 2, 7, 23, 24, 25, 26, 27, 28];

  return {
    version: 1,
    canonicalBoneCount: 61,
    canonicalSlots,
    archetypes: {
      humanoid: {
        description: 'Standard bipedal DNA3 body (also used as fallback for DNA4 species).',
        fallbackMode: 'none',
        activeSlots: humanoidSlots,
        boneMap: identityMap(humanoidSlots),
        fallbackClips: {},
      },
      quadruped: {
        description: 'Four-legged DNA3 species: front legs use leg_p0 (41..46) and rear legs use leg_p1 (47..52); absent arm slots (23..28) are suppressed.',
        fallbackMode: 'retarget_paired_limbs',
        activeSlots: quadSlots,
        boneMap: {
          ...identityMap(quadSlots),
          23: null, 24: null, 25: null,
          26: null, 27: null, 28: null,
        },
        fallbackClips: {
          sit_eat: 'sit',
          work_console: 'idle',
          work_kneel: 'sit',
          talk_gesture: 'talk_nod',
          salute: 'talk_nod',
          carry: 'walk',
        },
      },
      hexapod: {
        description: 'Six-legged DNA3 species: front legs use leg_p0 (41..46), rear legs use leg_p1 (47..52), and mid legs use leg_p2 (53..58); absent arm slots (23..28) are suppressed.',
        fallbackMode: 'retarget_paired_limbs',
        activeSlots: hexSlots,
        boneMap: {
          ...identityMap(hexSlots),
          23: null, 24: null, 25: null,
          26: null, 27: null, 28: null,
        },
        fallbackClips: {
          sit: 'idle',
          sit_eat: 'idle',
          work_console: 'idle',
          work_kneel: 'brace',
          talk_gesture: 'talk_nod',
          salute: 'talk_nod',
          carry: 'walk',
        },
      },
      winged: {
        description: 'Winged DNA3 body: wings stay folded on arm pair 1 and damp sway during locomotion.',
        fallbackMode: 'procedural_secondary',
        activeSlots: wingedSlots,
        boneMap: identityMap(wingedSlots),
        fallbackClips: {
          sleep: 'sit',
        },
      },
      tailed: {
        description: 'Tailed DNA3 body: tail slots 17..20 receive damped counterbalance derived from torso yaw.',
        fallbackMode: 'procedural_secondary',
        activeSlots: tailedSlots,
        boneMap: identityMap(tailedSlots),
        fallbackClips: {},
      },
      seraph: {
        description: 'VTRigData Seraph rig fallback mapped onto canonical torso/head/arm/wing/leg slots.',
        fallbackMode: 'vtrig_fallback',
        activeSlots: seraphSlots,
        boneMap: identityMap(seraphSlots),
        fallbackClips: {
          sit_eat: 'sit',
          work_kneel: 'work_console',
          cower: 'brace',
        },
      },
      vektar_drone: {
        description: 'VTRigData VekTar Drone hover rig fallback: torso/head/arms active, leg slots suppressed.',
        fallbackMode: 'vtrig_fallback',
        activeSlots: droneSlots,
        boneMap: {
          ...identityMap(droneSlots),
          41: null, 42: null, 43: null,
          44: null, 45: null, 46: null,
        },
        fallbackClips: {
          walk: 'idle',
          run: 'idle',
          sit: 'idle',
          sit_eat: 'idle',
          work_kneel: 'work_console',
          salute: 'talk_nod',
          sleep: 'idle',
          cower: 'brace',
        },
      },
    },
  };
}

// ------------------------------------------------------------------ Driver

export function generateAllAssets(outDir = DEFAULT_OUT_DIR, options = {}) {
  const { includePngs = false } = options;
  const abs = resolve(outDir);
  mkdirSync(abs, { recursive: true });
  const files = {};

  // 1-2. 3 Outfit albedos (1024x1024) + 3 tint masks (512x512) — skipped by default so
  // Blender-baked textures from tools/bake-npc-textures.py are not overwritten.
  if (includePngs) {
    for (const [name, style] of Object.entries(ORGANIC_STYLES)) {
      const { albedo, mask } = paintOrganicOutfit(style);
      files[`outfit_${name}.png`] = albedo;
      files[`outfit_${name}_mask.png`] = mask;
    }
  }

  // 3. 14 Canonical .osma clips
  for (const [name, spec] of Object.entries(CANONICAL_CLIP_SPECS)) {
    files[`${name}.osma`] = buildClip(spec);
  }

  // 4. 4 Handheld props (.osmm v1; .png baked in Blender unless --include-pngs is passed)
  const props = {
    prop_datapad: genPropDatapad(),
    prop_mug: genPropMug(),
    prop_wrench: genPropWrench(),
    prop_crate: genPropCrate(),
  };
  for (const [name, pair] of Object.entries(props)) {
    files[`${name}.osmm`] = pair.osmm;
    if (includePngs) files[`${name}.png`] = pair.png;
  }

  // 5. Skeletal rig showcase (.osmm v2; .png baked in Blender unless --include-pngs is passed)
  const droid = genServiceDroid();
  files['rig_service_droid.osmm'] = droid.osmm;
  if (includePngs) files['rig_service_droid.png'] = droid.png;

  // 6. 8 Spatial audio WAVs (mono 16-bit PCM 22050 Hz)
  files['audio_murmur_ship.wav'] = encodeMonoWav(genMurmurShip(SAMPLE_RATE), SAMPLE_RATE);
  files['audio_murmur_cantina.wav'] = encodeMonoWav(genMurmurCantina(SAMPLE_RATE), SAMPLE_RATE);
  files['audio_murmur_plaza.wav'] = encodeMonoWav(genMurmurPlaza(SAMPLE_RATE), SAMPLE_RATE);
  files['audio_chatter_a.wav'] = encodeMonoWav(genChatter(SAMPLE_RATE, 0x1301, 152, 3, 0.88), SAMPLE_RATE);
  files['audio_chatter_b.wav'] = encodeMonoWav(genChatter(SAMPLE_RATE, 0x1302, 206, 2, 0.82), SAMPLE_RATE);
  files['audio_chatter_c.wav'] = encodeMonoWav(genChatter(SAMPLE_RATE, 0x1303, 258, 4, 0.96), SAMPLE_RATE);
  files['audio_step_metal.wav'] = encodeMonoWav(genStepMetal(SAMPLE_RATE), SAMPLE_RATE);
  files['audio_step_stone.wav'] = encodeMonoWav(genStepStone(SAMPLE_RATE), SAMPLE_RATE);

  // 7. retarget.json
  files['retarget.json'] = Buffer.from(`${JSON.stringify(buildRetargetJson(), null, 2)}\n`, 'utf8');

  for (const [name, buf] of Object.entries(files)) {
    writeFileSync(join(abs, name), buf);
  }
  return files;
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
  const args = process.argv.slice(2);
  const includePngs = args.includes('--include-pngs');
  const positional = args.filter((a) => !a.startsWith('--'));
  const outDir = positional[0] ?? DEFAULT_OUT_DIR;
  const files = generateAllAssets(outDir, { includePngs });
  let total = 0;
  for (const [name, buf] of Object.entries(files).sort(([a], [b]) => a.localeCompare(b))) {
    total += buf.byteLength;
    console.log(`${name.padEnd(28)} ${String(buf.byteLength).padStart(8)} B`);
  }
  const pngNote = includePngs ? 'including procedural PNGs' : 'PNGs preserved for Blender bakes';
  console.log(`generated ${Object.keys(files).length} files (${total} B = ${(total / (1024 * 1024)).toFixed(2)} MiB, ${pngNote}) -> ${resolve(outDir)}`);
}
