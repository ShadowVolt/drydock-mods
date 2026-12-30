// SPDX-License-Identifier: MIT
// Clean-room procedural mono 16-bit PCM WAV generator for default alerts and bridge SFX.
// Zero third-party audio or downloads. All clips stay well under the 2 MB per-clip budget.
//
// Usage: node tools/synth-audio.mjs [outDir]
import { mkdirSync, writeFileSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { pathToFileURL } from 'node:url';

export const SAMPLE_RATE = 22050;
export const MAX_CLIP_BYTES = 2 * 1024 * 1024;
const TWO_PI = Math.PI * 2;

// Deterministic PRNG so synthesized WAV output is byte-reproducible.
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

function softLimit(v) {
  return Math.tanh(v);
}

function normalize(samples, peak = 0.9) {
  let max = 0;
  for (let i = 0; i < samples.length; i++) {
    const a = Math.abs(samples[i]);
    if (a > max) max = a;
  }
  if (max > 1e-6) {
    const gain = peak / max;
    for (let i = 0; i < samples.length; i++) samples[i] *= gain;
  }
  return samples;
}

function fadeEdges(samples, sampleRate, inSec = 0.008, outSec = 0.025) {
  const inLen = Math.min(samples.length, Math.floor(sampleRate * inSec));
  const outLen = Math.min(samples.length, Math.floor(sampleRate * outSec));
  for (let i = 0; i < inLen; i++) {
    samples[i] *= i / Math.max(1, inLen);
  }
  for (let i = 0; i < outLen; i++) {
    samples[samples.length - 1 - i] *= i / Math.max(1, outLen);
  }
  return samples;
}

function makeLoopSeamless(samples, fadeSamples) {
  const n = samples.length;
  const f = Math.min(fadeSamples, Math.floor(n / 4));
  for (let i = 0; i < f; i++) {
    const t = i / f;
    const endIdx = n - f + i;
    const a = samples[endIdx];
    const b = samples[i];
    samples[i] = a * (1 - t) + b * t;
  }
  return samples.subarray(0, n - f);
}

/** Encodes a Float32Array in [-1, 1] as a canonical 44-byte header mono 16-bit PCM WAV Buffer. */
export function encodeMonoWav(samples, sampleRate = SAMPLE_RATE) {
  const count = samples.length;
  const dataBytes = count * 2;
  const buf = Buffer.alloc(44 + dataBytes);

  buf.write('RIFF', 0, 4, 'ascii');
  buf.writeUInt32LE(36 + dataBytes, 4);
  buf.write('WAVE', 8, 4, 'ascii');
  buf.write('fmt ', 12, 4, 'ascii');
  buf.writeUInt32LE(16, 16); // PCM fmt chunk size
  buf.writeUInt16LE(1, 20); // PCM format
  buf.writeUInt16LE(1, 22); // mono
  buf.writeUInt32LE(sampleRate, 24);
  buf.writeUInt32LE(sampleRate * 2, 28); // byte rate
  buf.writeUInt16LE(2, 32); // block align
  buf.writeUInt16LE(16, 34); // bits per sample
  buf.write('data', 36, 4, 'ascii');
  buf.writeUInt32LE(dataBytes, 40);

  for (let i = 0; i < count; i++) {
    const s = clamp(samples[i], -1, 1);
    buf.writeInt16LE(Math.round(s < 0 ? s * 32768 : s * 32767), 44 + i * 2);
  }
  return buf;
}

// Red alert klaxon: dual-oscillator rising sci-fi horn, clean loopable cycle (~1.2 s).
function genKlaxonRed(sampleRate) {
  const dur = 1.2;
  const n = Math.floor(sampleRate * dur);
  const out = new Float32Array(n);
  let p1 = 0;
  let p2 = 0;
  for (let i = 0; i < n; i++) {
    const t = i / sampleRate;
    const cycle = t / dur;
    // Active sweep for first 0.72 of cycle, brief resonant gap for classic bridge cadence.
    let env = 0;
    if (cycle < 0.72) {
      const u = cycle / 0.72;
      env = Math.min(1, u / 0.06) * Math.min(1, (1 - u) / 0.14);
      const freq = 420 + 260 * Math.pow(u, 0.72);
      p1 += TWO_PI * freq / sampleRate;
      p2 += TWO_PI * (freq * 1.498) / sampleRate;
    } else {
      const u = (cycle - 0.72) / 0.28;
      env = Math.exp(-u * 12) * 0.25;
      p1 += TWO_PI * 660 / sampleRate;
      p2 += TWO_PI * 990 / sampleRate;
    }
    const core =
      0.55 * Math.sin(p1) +
      0.26 * Math.sin(p1 * 2) +
      0.14 * Math.sin(p1 * 3) +
      0.32 * Math.sin(p2) +
      0.08 * Math.sin(p2 * 2);
    out[i] = softLimit(core * 1.35) * env;
  }
  return normalize(out, 0.88);
}

// Yellow alert pulse: taut amber two-tone bridge pulse (~1.0 s).
function genKlaxonYellow(sampleRate) {
  const dur = 1.0;
  const n = Math.floor(sampleRate * dur);
  const out = new Float32Array(n);
  let phase = 0;
  for (let i = 0; i < n; i++) {
    const t = i / sampleRate;
    let env = 0;
    let freq = 520;
    if (t < 0.28) {
      const u = t / 0.28;
      freq = 540;
      env = Math.sin(Math.min(1, u / 0.08) * (Math.PI * 0.5)) * Math.pow(1 - u, 0.55);
    } else if (t >= 0.34 && t < 0.66) {
      const u = (t - 0.34) / 0.32;
      freq = 440;
      env = Math.sin(Math.min(1, u / 0.08) * (Math.PI * 0.5)) * Math.pow(1 - u, 0.65);
    }
    phase += TWO_PI * freq / sampleRate;
    const tone = 0.72 * Math.sin(phase) + 0.2 * Math.sin(phase * 2) + 0.08 * Math.sin(phase * 3);
    out[i] = softLimit(tone * 1.1) * env;
  }
  return normalize(fadeEdges(out, sampleRate, 0.006, 0.02), 0.82);
}

// Yellow alert chime: restrained resonant double chime (~0.9 s).
function genKlaxonChime(sampleRate) {
  const dur = 0.9;
  const n = Math.floor(sampleRate * dur);
  const out = new Float32Array(n);
  for (let i = 0; i < n; i++) {
    const t = i / sampleRate;
    let s = 0;
    if (t < 0.9) {
      const env1 = Math.exp(-t * 5.2) * Math.min(1, t / 0.008);
      s += env1 * (0.72 * Math.sin(TWO_PI * 587.33 * t) + 0.22 * Math.sin(TWO_PI * 1174.66 * t) + 0.06 * Math.sin(TWO_PI * 1762 * t));
    }
    if (t >= 0.2) {
      const t2 = t - 0.2;
      const env2 = Math.exp(-t2 * 4.6) * Math.min(1, t2 / 0.008);
      s += env2 * (0.68 * Math.sin(TWO_PI * 440 * t2) + 0.2 * Math.sin(TWO_PI * 880 * t2) + 0.06 * Math.sin(TWO_PI * 1320 * t2));
    }
    out[i] = softLimit(s * 0.95);
  }
  return normalize(fadeEdges(out, sampleRate, 0.005, 0.04), 0.8);
}

// Alert green chime: calm ascending triad chime (~0.75 s).
function genAlertGreen(sampleRate) {
  const dur = 0.75;
  const n = Math.floor(sampleRate * dur);
  const out = new Float32Array(n);
  const notes = [
    { start: 0.0, freq: 523.25, decay: 6.5 },
    { start: 0.11, freq: 659.25, decay: 6.0 },
    { start: 0.22, freq: 783.99, decay: 5.0 },
  ];
  for (let i = 0; i < n; i++) {
    const t = i / sampleRate;
    let s = 0;
    for (const note of notes) {
      if (t >= note.start) {
        const u = t - note.start;
        const env = Math.min(1, u / 0.007) * Math.exp(-u * note.decay);
        s += env * (0.78 * Math.sin(TWO_PI * note.freq * u) + 0.18 * Math.sin(TWO_PI * note.freq * 2 * u));
      }
    }
    out[i] = s;
  }
  return normalize(fadeEdges(out, sampleRate, 0.005, 0.04), 0.76);
}

// Incoming missile warning: sharp triple chirp (~0.62 s).
function genMissileIncoming(sampleRate) {
  const dur = 0.62;
  const n = Math.floor(sampleRate * dur);
  const out = new Float32Array(n);
  let phase = 0;
  for (let i = 0; i < n; i++) {
    const t = i / sampleRate;
    const slot = Math.floor(t / 0.18);
    const local = t - slot * 0.18;
    let env = 0;
    let freq = 1120;
    if (slot < 3 && local < 0.11) {
      const u = local / 0.11;
      freq = 1040 + 480 * u;
      env = Math.min(1, u / 0.08) * Math.min(1, (1 - u) / 0.12);
    }
    phase += TWO_PI * freq / sampleRate;
    out[i] = softLimit((0.75 * Math.sin(phase) + 0.28 * Math.sin(phase * 2)) * 1.2) * env;
  }
  return normalize(fadeEdges(out, sampleRate, 0.004, 0.02), 0.88);
}

// Console explosion bang: low punch + bandpass/lowpass noise burst + spark crackle (~1.1 s).
function genExplosion(sampleRate) {
  const dur = 1.1;
  const n = Math.floor(sampleRate * dur);
  const out = new Float32Array(n);
  const rng = makeRng(0x4f534d31);
  let lp = 0;
  let lp2 = 0;
  let subPhase = 0;
  for (let i = 0; i < n; i++) {
    const t = i / sampleRate;
    const white = rng() * 2 - 1;
    // Two-stage lowpass sweeping downward for realistic concussive thump.
    const cutoff = 0.04 + 0.55 * Math.exp(-t * 6.5);
    lp += (white - lp) * cutoff;
    lp2 += (lp - lp2) * (0.08 + 0.35 * Math.exp(-t * 4.0));

    const subFreq = 42 + 95 * Math.exp(-t * 14);
    subPhase += TWO_PI * subFreq / sampleRate;
    const sub = Math.sin(subPhase) * Math.exp(-t * 5.2);

    const crackEnv = Math.exp(-t * 28) * 0.9 + Math.exp(-t * 4.2) * 0.45;
    const spark = t > 0.02 && t < 0.65 && rng() > 0.986 ? (rng() * 2 - 1) * Math.exp(-t * 3.8) * 1.15 : 0;

    out[i] = softLimit(sub * 0.95 + lp2 * crackEnv * 2.1 + white * Math.exp(-t * 36) * 0.55 + spark);
  }
  return normalize(fadeEdges(out, sampleRate, 0.002, 0.06), 0.92);
}

// Plasma crackle loop: electric hum + irregular arc pops, seamlessly crossfaded (~2.0 s).
function genPlasmaCrackle(sampleRate) {
  const fadeSamples = Math.floor(sampleRate * 0.08);
  const dur = 2.0;
  const n = Math.floor(sampleRate * dur) + fadeSamples;
  const raw = new Float32Array(n);
  const rng = makeRng(0x504c4153);
  let hp = 0;
  let prev = 0;
  let zapEnv = 0;
  for (let i = 0; i < n; i++) {
    const t = i / sampleRate;
    const white = rng() * 2 - 1;
    hp = 0.84 * (hp + white - prev);
    prev = white;

    // Subtle 60/120 Hz conduit hum modulated by slow drift.
    const humMod = 0.72 + 0.28 * Math.sin(TWO_PI * 1.5 * t);
    const hum = humMod * (0.11 * Math.sin(TWO_PI * 60 * t) + 0.07 * Math.sin(TWO_PI * 120 * t) + 0.04 * Math.sin(TWO_PI * 180 * t));

    if (rng() > 0.9945) zapEnv = 0.45 + 0.55 * rng();
    zapEnv *= 0.978;
    const hiss = hp * (0.16 + 0.65 * zapEnv);
    const pop = zapEnv > 0.35 && rng() > 0.9 ? (rng() * 2 - 1) * zapEnv * 0.9 : 0;

    raw[i] = softLimit(hum + hiss + pop);
  }
  const looped = makeLoopSeamless(raw, fadeSamples);
  return normalize(looped, 0.78);
}

const GENERATORS = [
  ['klaxon_red.wav', genKlaxonRed],
  ['klaxon_yellow.wav', genKlaxonYellow],
  ['klaxon_chime.wav', genKlaxonChime],
  ['alert_green.wav', genAlertGreen],
  ['missile_incoming.wav', genMissileIncoming],
  ['explosion.wav', genExplosion],
  ['plasma_crackle.wav', genPlasmaCrackle],
];

export function synthesizeClip(filename, sampleRate = SAMPLE_RATE) {
  const entry = GENERATORS.find(([name]) => name === filename);
  if (!entry) throw new Error(`synth-audio: unknown clip "${filename}"`);
  const samples = entry[1](sampleRate);
  const wav = encodeMonoWav(samples, sampleRate);
  if (wav.byteLength > MAX_CLIP_BYTES) {
    throw new Error(`synth-audio: "${filename}" exceeds ${MAX_CLIP_BYTES} byte limit (${wav.byteLength})`);
  }
  return wav;
}

export function synthesizeDefaults(outDir = null, sampleRate = SAMPLE_RATE) {
  const clips = {};
  for (const [name, fn] of GENERATORS) {
    const wav = encodeMonoWav(fn(sampleRate), sampleRate);
    if (wav.byteLength > MAX_CLIP_BYTES) {
      throw new Error(`synth-audio: "${name}" exceeds ${MAX_CLIP_BYTES} byte limit (${wav.byteLength})`);
    }
    clips[name] = wav;
  }
  if (outDir) {
    const abs = resolve(outDir);
    mkdirSync(abs, { recursive: true });
    for (const [name, buf] of Object.entries(clips)) {
      writeFileSync(join(abs, name), buf);
    }
  }
  return clips;
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
  const outDir = process.argv[2] ?? 'build/audio';
  const clips = synthesizeDefaults(outDir);
  let total = 0;
  for (const [name, buf] of Object.entries(clips)) {
    total += buf.byteLength;
    console.log(`${name}: ${buf.byteLength} bytes`);
  }
  console.log(`wrote ${Object.keys(clips).length} clips (${total} bytes total) to ${resolve(outDir)}`);
}
