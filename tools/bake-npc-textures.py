#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Clean-room Blender 5.3 Cycles geometry baker + high-fidelity procedural PBR look-dev synthesizer
# for kit/immersive-npcs/assets/ (3 outfits, 3 tint masks, 4 props, 1 service droid).
#
# Pipeline:
#   Stage 1 (Blender 5.3 Cycles): bake exact real-mesh 3D BodyCoord/ObjPos, WorldNormal,
#            and raytraced Cycles Ambient Occlusion onto the real .3dsN / .osmm UVs.
#   Stage 2 (numpy look-dev): build high-detail heightfields (fabric drape folds, twill/canvas
#            weaves, stitches, zippers, buttons, lapels, telemetry UI graphs, bitmap stencils,
#            ceramic speckles, corrugated ribs, louvers), convert to tangent normals + cavity maps,
#            shade with studio lighting + Cycles AO + edge wear + crevice grime.
#   Stage 3 (Blender 5.3): pack finished textures into editable .blend Texture Paint workspaces
#            and render studio turnaround + close-up preview PNGs.

import argparse
import glob
import math
import os
import struct
import sys

import bpy
import bmesh
import numpy as np
from mathutils import Euler, Matrix, Vector

# ------------------------------------------------------------------ Constants

SKIN_FAMILY_OF = {
    2: 0, 7: 0,  # col 0: Skin [0.00..0.25]
    0: 1, 5: 1,  # col 1: Exo [0.25..0.50]
    1: 2, 6: 2,  # col 2: Scales [0.50..0.75]
    3: 3, 4: 3,  # col 3: FurFeathers [0.75..1.00]
}
FAMILY_NAMES = ["Skin", "Exo", "Scales", "FurFeathers"]

BARE_KEYWORDS = (
    "Eye", "Ear", "Nose", "Mouth", "Horn", "Crest",
    "Skull", "Neck", "Tail", "Tip", "Hand", "Foot", "Wing",
)

ORGANIC_CLOTHED_HERO = [
    ("TopLimbToNoLimb", "torso_upper"),
    ("NoLimbToButt", "torso_lower"),
    ("ArmLeft0", "arm_left"),
    ("ArmRight0", "arm_right"),
    ("LegLeft1", "leg_left"),
    ("LegRight1", "leg_right"),
]
ORGANIC_BARE_HERO = [
    ("HandLeft3", "hand_left"),
    ("HandRight3", "hand_right"),
    ("FootLeft2", "foot_left"),
    ("FootRight2", "foot_right"),
    ("Neck11", "neck"),
    ("Skull", "head"),
]
# Optional facial parts attached to preview heads only (never baked into clothes).
FACE_PREVIEW_PARTS = {
    2: ["Eye22", "Ear11", "Nose22", "Mouth62"],
    0: ["Eye02", "Ear01", "Nose02", "Mouth02"],
    1: ["Eye12", "Ear11", "Nose12", "Mouth12"],
    3: ["Eye32", "Ear31", "Nose32", "Mouth32"],
    4: ["Eye42", "Ear41", "Nose42", "Mouth42"],
    5: ["Eye52", "Mouth52"],
    6: ["Eye62", "Nose62", "Mouth62"],
    7: ["Eye72", "Nose72", "Mouth72"],
}

DEFAULT_HUMAN_SCALE = 0.8177

ROLE_ID = {
    "none": 0.0,
    "torso_upper": 1.0,
    "torso_lower": 2.0,
    "arm_left": 3.0,
    "arm_right": 4.0,
    "leg_left": 5.0,
    "leg_right": 6.0,
    "hand_left": 7.0,
    "hand_right": 7.0,
    "foot_left": 8.0,
    "foot_right": 8.0,
    "neck": 9.0,
    "torso_variant": 10.0,
    "arm_variant": 11.0,
    "leg_variant": 12.0,
    "variant": 10.0,
}

# Clean-room 5x7 bitmap font (uppercase + digits + symbols) for crisp stencils & UI telemetry.
FONT_5X7 = {
    "A": ["01110", "10001", "10001", "11111", "10001", "10001", "10001"],
    "B": ["11110", "10001", "10001", "11110", "10001", "10001", "11110"],
    "C": ["01111", "10000", "10000", "10000", "10000", "10000", "01111"],
    "D": ["11110", "10001", "10001", "10001", "10001", "10001", "11110"],
    "E": ["11111", "10000", "10000", "11110", "10000", "10000", "11111"],
    "F": ["11111", "10000", "10000", "11110", "10000", "10000", "10000"],
    "G": ["01111", "10000", "10000", "10111", "10001", "10001", "01110"],
    "H": ["10001", "10001", "10001", "11111", "10001", "10001", "10001"],
    "I": ["11111", "00100", "00100", "00100", "00100", "00100", "11111"],
    "K": ["10001", "10010", "10100", "11000", "10100", "10010", "10001"],
    "L": ["10000", "10000", "10000", "10000", "10000", "10000", "11111"],
    "M": ["10001", "11011", "10101", "10101", "10001", "10001", "10001"],
    "N": ["10001", "11001", "10101", "10011", "10001", "10001", "10001"],
    "O": ["01110", "10001", "10001", "10001", "10001", "10001", "01110"],
    "P": ["11110", "10001", "10001", "11110", "10000", "10000", "10000"],
    "R": ["11110", "10001", "10001", "11110", "10100", "10010", "10001"],
    "S": ["01111", "10000", "10000", "01110", "00001", "00001", "11110"],
    "T": ["11111", "00100", "00100", "00100", "00100", "00100", "00100"],
    "U": ["10001", "10001", "10001", "10001", "10001", "10001", "01110"],
    "V": ["10001", "10001", "10001", "10001", "01010", "01010", "00100"],
    "W": ["10001", "10001", "10001", "10101", "10101", "11011", "10001"],
    "X": ["10001", "01010", "00100", "00100", "00100", "01010", "10001"],
    "Y": ["10001", "01010", "00100", "00100", "00100", "00100", "00100"],
    "0": ["01110", "10011", "10101", "10101", "11001", "10001", "01110"],
    "1": ["00100", "01100", "00100", "00100", "00100", "00100", "01110"],
    "2": ["01110", "10001", "00001", "00110", "01000", "10000", "11111"],
    "3": ["11110", "00001", "00001", "01110", "00001", "00001", "11110"],
    "4": ["00010", "00110", "01010", "10010", "11111", "00010", "00010"],
    "5": ["11111", "10000", "11110", "00001", "00001", "10001", "01110"],
    "6": ["01110", "10000", "11110", "10001", "10001", "10001", "01110"],
    "7": ["11111", "00001", "00010", "00100", "01000", "01000", "01000"],
    "8": ["01110", "10001", "10001", "01110", "10001", "10001", "01110"],
    "9": ["01110", "10001", "10001", "01111", "00001", "00010", "01100"],
    "-": ["00000", "00000", "00000", "11111", "00000", "00000", "00000"],
    ":": ["00000", "00100", "00100", "00000", "00100", "00100", "00000"],
    ".": ["00000", "00000", "00000", "00000", "00000", "01100", "01100"],
    "%": ["11001", "11010", "00100", "00100", "01011", "10011", "00000"],
    "/": ["00001", "00010", "00100", "00100", "01000", "10000", "00000"],
    " ": ["00000", "00000", "00000", "00000", "00000", "00000", "00000"],
    "^": ["00100", "01110", "10101", "00100", "00100", "00100", "00100"],
}

# ------------------------------------------------------------------ CLI Parsing

def parse_args():
    argv = sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else []
    here = os.path.dirname(os.path.abspath(__file__))
    repo_root = os.path.dirname(here)
    p = argparse.ArgumentParser(description="High-fidelity Blender 5.3 Cycles + PBR texture baker.")
    p.add_argument("--bodies-dir", required=True)
    p.add_argument("--out-dir", default=os.path.join(repo_root, "kit", "immersive-npcs", "assets"))
    p.add_argument("--blend-dir", default="")
    p.add_argument("--preview-dir", default="")
    p.add_argument("--ref-tex-dir", default="")
    p.add_argument("--only", choices=["all", "organic", "props"], default="all")
    p.add_argument("--samples", type=int, default=16)
    p.add_argument("--preview-samples", type=int, default=24)
    return p.parse_args(argv)

# ------------------------------------------------------------------ Color & Noise Math (numpy)

def hex_lin(h):
    h = h.lstrip("#")
    r, g, b = int(h[0:2], 16), int(h[2:4], 16), int(h[4:6], 16)
    out = []
    for c in (r, g, b):
        x = c / 255.0
        out.append(x / 12.92 if x <= 0.04045 else ((x + 0.055) / 1.055) ** 2.4)
    return np.array(out, dtype=np.float32)


def lin_to_srgb(arr):
    a = np.clip(arr, 0.0, 1.0)
    return np.where(a <= 0.0031308, a * 12.92, 1.055 * np.power(np.maximum(a, 0.0), 1.0 / 2.4) - 0.055)


def clamp01(x):
    return np.clip(x, 0.0, 1.0)


def smoothstep(e0, e1, x):
    if np.isscalar(e0) and np.isscalar(e1) and e0 > e1:
        t = clamp01((x - e1) / max(1e-6, e0 - e1))
        return 1.0 - t * t * (3.0 - 2.0 * t)
    d = np.where(np.abs(e1 - e0) < 1e-6, 1e-6, e1 - e0)
    t = clamp01((x - e0) / d)
    return t * t * (3.0 - 2.0 * t)


def box_mask(x, y, x0, x1, y0, y1, f=0.008):
    return (
        smoothstep(x0 - f, x0 + f, x) * smoothstep(x1 + f, x1 - f, x) *
        smoothstep(y0 - f, y0 + f, y) * smoothstep(y1 + f, y1 - f, y)
    )


def band(x, lo, hi, f=0.008):
    return smoothstep(lo - f, lo + f, x) * smoothstep(hi + f, hi - f, x)


def blend_layer(col, m_rgb, mask, new_col, new_mask=None):
    w = clamp01(mask)[:, :, None] if mask.ndim == 2 else clamp01(mask)
    nc = new_col[None, None, :] if isinstance(new_col, np.ndarray) and new_col.ndim == 1 else new_col
    col = col * (1.0 - w) + nc * w
    if m_rgb is not None and new_mask is not None:
        nm = np.array(new_mask, dtype=np.float32)[None, None, :] if not isinstance(new_mask, np.ndarray) else new_mask
        m_rgb = m_rgb * (1.0 - w) + nm * w
    return col, m_rgb


def _hash2(ix, iy, seed):
    n = (ix * 374761393 + iy * 668265263 + seed * 1442695041) & 0xFFFFFFFF
    n = ((n ^ (n >> 13)) * 1274126177) & 0xFFFFFFFF
    return ((n ^ (n >> 16)) & 0xFFFFFFFF).astype(np.float32) / 4294967296.0


def value_noise2d(x, y, freq=8.0, seed=1):
    sx = x * freq
    sy = y * freq
    ix = np.floor(sx).astype(np.int64)
    iy = np.floor(sy).astype(np.int64)
    fx = sx - ix
    fy = sy - iy
    ux = fx * fx * (3.0 - 2.0 * fx)
    uy = fy * fy * (3.0 - 2.0 * fy)
    a = _hash2(ix, iy, seed)
    b = _hash2(ix + 1, iy, seed)
    c = _hash2(ix, iy + 1, seed)
    d = _hash2(ix + 1, iy + 1, seed)
    return a + (b - a) * ux + (c - a) * uy + (a - b - c + d) * ux * uy


def fbm2d(x, y, base_freq=6.0, octaves=4, seed=1):
    acc = np.zeros_like(x, dtype=np.float32)
    amp = 0.5
    norm = 0.0
    freq = base_freq
    for i in range(octaves):
        acc += amp * value_noise2d(x, y, freq=freq, seed=seed + i * 31)
        norm += amp
        freq *= 2.03
        amp *= 0.5
    return acc / max(1e-6, norm)


def twill_weave(px, py, pitch=4.0):
    diag = np.sin(((px + py) / pitch) * math.tau)
    cross = np.sin(((px - py) / (pitch * 2.0)) * math.tau) * 0.35
    return (diag * 0.5 + cross * 0.5).astype(np.float32)


def canvas_weave(px, py, pitch=3.5):
    wx = np.sin((px / pitch) * math.tau)
    wy = np.sin((py / pitch) * math.tau)
    return (wx * wy * 0.65 + (wx + wy) * 0.175).astype(np.float32)


def brushed_metal(px, py, axis="y", seed=7):
    if axis == "y":
        return fbm2d(px * 0.08, py * 0.004, base_freq=3.0, octaves=3, seed=seed) * 2.0 - 1.0
    return fbm2d(px * 0.004, py * 0.08, base_freq=3.0, octaves=3, seed=seed) * 2.0 - 1.0


def height_to_normal_cavity(height, valid_mask=None, strength=2.6):
    """Compute Sobel tangent-space normal (H,W,3) and analytical cavity/edge mask (H,W)."""
    pad = np.pad(height.astype(np.float32), 1, mode="edge")
    gx = (
        (pad[:-2, 2:] + 2.0 * pad[1:-1, 2:] + pad[2:, 2:]) -
        (pad[:-2, :-2] + 2.0 * pad[1:-1, :-2] + pad[2:, :-2])
    ) * (strength * 0.25)
    gy = (
        (pad[2:, :-2] + 2.0 * pad[2:, 1:-1] + pad[2:, 2:]) -
        (pad[:-2, :-2] + 2.0 * pad[:-2, 1:-1] + pad[:-2, 2:])
    ) * (strength * 0.25)
    nz = np.ones_like(gx)
    inv_len = 1.0 / np.sqrt(gx * gx + gy * gy + nz * nz + 1e-8)
    nrm = np.stack((-gx * inv_len, -gy * inv_len, nz * inv_len), axis=2)
    # Cavity/curvature: difference from 3x3 smoothed mean (positive = raised edge, negative = recessed groove).
    lap = (
        pad[:-2, 1:-1] + pad[2:, 1:-1] + pad[1:-1, :-2] + pad[1:-1, 2:] - 4.0 * height
    )
    edge_hi = clamp01(-lap * 3.5)   # convex ridge / bevel highlight
    crevice = clamp01(lap * 3.8)    # concave seam / groove darkening
    if valid_mask is not None:
        nrm[~valid_mask] = [0.0, 0.0, 1.0]
        edge_hi[~valid_mask] = 0.0
        crevice[~valid_mask] = 0.0
    return nrm, edge_hi, crevice


def shade_surface(base_rgb, height, ao, world_n=None, metallic=0.0, roughness=0.65,
                  bump_strength=2.4, edge_wear=0.0, grime_rgb=None, grime_mask=None,
                  valid=None):
    """Shade albedo using height-derived tangent normals, subtle studio lighting, Cycles AO, and wear."""
    tnrm, edge_hi, crevice = height_to_normal_cavity(height, valid_mask=valid, strength=bump_strength)
    # Soft studio key (top-left-front) + cool fill (right) + subtle rim bounce.
    key_dir = np.array([-0.38, 0.56, 0.74], dtype=np.float32)
    key_dir /= np.linalg.norm(key_dir)
    fill_dir = np.array([0.62, 0.22, 0.75], dtype=np.float32)
    fill_dir /= np.linalg.norm(fill_dir)
    half_v = key_dir + np.array([0.0, 0.0, 1.0], dtype=np.float32)
    half_v /= np.linalg.norm(half_v)

    ndotl = clamp01(np.sum(tnrm * key_dir[None, None, :], axis=2))
    ndotf = clamp01(np.sum(tnrm * fill_dir[None, None, :], axis=2))
    spec_pow = float(np.clip((1.0 - roughness) * 44.0 + 4.0, 4.0, 48.0))
    spec = np.power(clamp01(np.sum(tnrm * half_v[None, None, :], axis=2)), spec_pow)

    # Blend subtle macro orientation from baked world normal (Z up!).
    hemi = 0.88 + 0.16 * (world_n[:, :, 2] if world_n is not None else 0.3)
    ao_clean = clamp01(ao)
    ao_shade = 0.56 + 0.44 * ao_clean
    diffuse_gain = (0.58 + 0.38 * ndotl + 0.14 * ndotf) * ao_shade * hemi
    diffuse_gain *= (1.0 - 0.34 * crevice)

    out = base_rgb * diffuse_gain[:, :, None]
    # Specular sheen (brighter & tinted on metals, soft neutral on cloth/ceramic).
    spec_strength = (0.04 + (1.0 - roughness) * 0.28) * (0.5 + 0.5 * ao_clean)
    spec_tint = base_rgb * (0.45 + 0.55 * metallic) + np.array([0.55, 0.57, 0.60], dtype=np.float32) * (1.0 - metallic)
    out = out + spec_tint * (spec * spec_strength)[:, :, None]

    # Subtle bevel/edge highlight wear on metal & hard surfaces.
    if edge_wear > 0.0:
        wear = clamp01(edge_hi * edge_wear * (0.55 + 0.45 * (1.0 - roughness)))
        wear_tint = np.clip(base_rgb * 1.45 + 0.12, 0.0, 1.0)
        out = out * (1.0 - wear[:, :, None]) + wear_tint * wear[:, :, None]

    # Crevice/grime tint (subtle realistic weathering).
    if grime_rgb is not None:
        g_auto = clamp01(crevice * 0.55 + (1.0 - ao_clean) * 0.45)
        gm = g_auto if grime_mask is None else clamp01(g_auto * 0.55 + grime_mask * 0.65)
        out = out * (1.0 - gm[:, :, None] * 0.55) + grime_rgb[None, None, :] * (gm[:, :, None] * 0.55)

    return clamp01(out)


def stitch_line_mask(x, y, x0, y0, x1, y1, width=0.008, dash=0.045, gap=0.025):
    dx, dy = x1 - x0, y1 - y0
    seg2 = max(1e-8, dx * dx + dy * dy)
    t = clamp01(((x - x0) * dx + (y - y0) * dy) / seg2)
    px = x0 + t * dx
    py = y0 + t * dy
    dist = np.hypot(x - px, y - py)
    arc = t * math.sqrt(seg2)
    in_dash = ((arc % (dash + gap)) < dash).astype(np.float32)
    return smoothstep(width, width * 0.35, dist) * in_dash


def rivet_height_and_mask(x, y, cx, cy, r=0.022):
    d = np.hypot(x - cx, y - cy) / max(1e-6, r)
    inside = smoothstep(1.15, 0.80, d)
    dome = np.sqrt(clamp01(1.0 - d * d)) * inside
    ring_groove = band(d, 0.86, 1.18, 0.14) * 0.35
    return dome - ring_groove, inside


def draw_text_mask(canvas_h, canvas_w, text, x0_px, y0_px, scale=2, flip_v=True):
    """Rasterize clean-room 5x7 bitmap text into a float mask (Blender bottom-up if flip_v=True)."""
    mask = np.zeros((canvas_h, canvas_w), dtype=np.float32)
    cur_x = int(x0_px)
    for ch in text.upper():
        glyph = FONT_5X7.get(ch, FONT_5X7[" "])
        for ry, row in enumerate(glyph):
            for rx, bit in enumerate(row):
                if bit == "1":
                    px0 = cur_x + rx * scale
                    px1 = px0 + scale
                    if flip_v:
                        py1 = int(y0_px) - ry * scale
                        py0 = py1 - scale
                    else:
                        py0 = int(y0_px) + ry * scale
                        py1 = py0 + scale
                    if 0 <= px0 < canvas_w and 0 <= py0 < canvas_h:
                        mask[max(0, py0):min(canvas_h, py1), max(0, px0):min(canvas_w, px1)] = 1.0
        cur_x += 6 * scale
    return mask


def downsample_box_rgba(arr, factor):
    h, w, c = arr.shape
    nh, nw = h // factor, w // factor
    return arr[:nh * factor, :nw * factor].reshape(nh, factor, nw, factor, c).mean(axis=(1, 3))


def downsample_premult_rgba(arr, factor):
    """Alpha-weighted box downsample so transparent background never bleeds dark fringes into edges."""
    h, w, _ = arr.shape
    nh, nw = h // factor, w // factor
    blk = arr[:nh * factor, :nw * factor].reshape(nh, factor, nw, factor, 4)
    a = blk[:, :, :, :, 3]
    a_sum = a.sum(axis=(1, 3))
    rgb_sum = (blk[:, :, :, :, :3] * a[:, :, :, :, None]).sum(axis=(1, 3))
    out = np.zeros((nh, nw, 4), dtype=np.float32)
    ok = a_sum > 1e-5
    out[ok, :3] = rgb_sum[ok] / a_sum[ok][:, None]
    out[:, :, 3] = a.mean(axis=(1, 3))
    return out


def dilate_rgb_bleed(rgb, valid, iters=3):
    """Extend valid island edge colors into transparent neighbors to avoid mipmap dark seams."""
    out = rgb.copy()
    mask = valid.copy()
    for _ in range(iters):
        p_rgb = np.pad(out, ((1, 1), (1, 1), (0, 0)), mode="edge")
        p_msk = np.pad(mask.astype(np.float32), ((1, 1), (1, 1)), mode="constant", constant_values=0.0)
        acc = np.zeros_like(out)
        cnt = np.zeros(mask.shape, dtype=np.float32)
        for dy, dx in ((-1, 0), (1, 0), (0, -1), (0, 1)):
            m = p_msk[1 + dy:1 + dy + mask.shape[0], 1 + dx:1 + dx + mask.shape[1]]
            acc += p_rgb[1 + dy:1 + dy + mask.shape[0], 1 + dx:1 + dx + mask.shape[1]] * m[:, :, None]
            cnt += m
        fill = (~mask) & (cnt > 0.5)
        out[fill] = acc[fill] / cnt[fill][:, None]
        mask |= fill
    return out

# ------------------------------------------------------------------ Clean-room .3dsN & .osmm Readers

class _BinReader:
    __slots__ = ("data", "pos", "length")

    def __init__(self, data):
        self.data = data
        self.pos = 0
        self.length = len(data)

    def u16(self):
        if self.pos + 2 > self.length:
            self.pos = self.length
            return 0
        v = struct.unpack_from("<H", self.data, self.pos)[0]
        self.pos += 2
        return v

    def u32(self):
        if self.pos + 4 > self.length:
            self.pos = self.length
            return 0
        v = struct.unpack_from("<I", self.data, self.pos)[0]
        self.pos += 4
        return v

    def f32(self):
        if self.pos + 4 > self.length:
            self.pos = self.length
            return 0.0
        v = struct.unpack_from("<f", self.data, self.pos)[0]
        self.pos += 4
        return v

    def cstr(self):
        end = self.data.find(b"\x00", self.pos)
        if end < 0:
            s = self.data[self.pos:].decode("latin1", errors="replace")
            self.pos = self.length
            return s
        s = self.data[self.pos:end].decode("latin1", errors="replace")
        self.pos = end + 1
        return s


def read_3dsn(path):
    with open(path, "rb") as f:
        data = f.read()
    r = _BinReader(data)
    if r.u16() != 0x4D4D:
        raise ValueError(f"Not a 3DS file: {path}")
    main_size = r.u32()
    main_end = min(len(data), main_size) if main_size >= 6 else len(data)
    objects = []

    def walk(end_pos, fn):
        while r.pos < end_pos and r.pos + 6 <= r.length:
            cid = r.u16()
            csz = r.u32()
            if csz == 0:
                break
            cend = min(end_pos, r.pos - 6 + csz)
            fn(cid, cend)
            r.pos = cend

    def read_group(end_pos):
        g_name = ""
        pts = []
        def on_g(cid, cend):
            nonlocal g_name
            if cid == 0x4113:
                g_name = r.cstr()
            elif cid == 0x4114:
                cnt = r.u16()
                for _ in range(cnt):
                    pts.append(((r.f32(), r.f32(), r.f32()), r.f32()))
        walk(end_pos, on_g)
        return g_name, pts

    def read_mesh(end_pos, obj):
        def on_m(cid, cend):
            if cid == 0x4110:
                n = r.u16()
                obj["verts"] = [(r.f32(), r.f32(), r.f32()) for _ in range(n)]
            elif cid == 0x4112:
                gn, pts = read_group(cend)
                if gn:
                    obj["groups"][gn] = pts
            elif cid == 0x4120:
                n = r.u16()
                faces, normals = [], []
                for _ in range(n):
                    a, b, c, _fl = r.u16(), r.u16(), r.u16(), r.u16()
                    n0 = (r.f32(), r.f32(), r.f32())
                    n1 = (r.f32(), r.f32(), r.f32())
                    n2 = (r.f32(), r.f32(), r.f32())
                    faces.append((a, b, c))
                    normals.append((n0, n1, n2))
                obj["faces"], obj["normals"] = faces, normals
            elif cid == 0x4140:
                n = r.u16()
                obj["uvs"] = [(r.f32(), r.f32()) for _ in range(n)]
        walk(end_pos, on_m)

    def read_obj(end_pos):
        name = r.cstr()
        obj = {"name": name, "verts": [], "faces": [], "normals": [], "uvs": [], "groups": {}}
        walk(end_pos, lambda cid, cend: read_mesh(cend, obj) if cid == 0x4100 else None)
        if obj["verts"] and obj["faces"]:
            objects.append(obj)

    walk(main_end, lambda cid, cend: walk(cend, lambda c2, e2: read_obj(e2) if c2 == 0x4000 else None) if cid == 0x3D3D else None)
    return objects


def _group_anchor(groups, name, default=(0.0, 0.0, 0.0)):
    pts = groups.get(name)
    return Vector(pts[-1][0]) if pts else Vector(default)


def build_3dsn_object(name, path, collection, u_shift=0.0, xform=Matrix.Identity(4), local_mode="none"):
    parts = read_3dsn(path)
    if not parts:
        return None
    verts, faces, face_norms, uvs, groups_merged = [], [], [], [], {}
    for p in parts:
        voff = len(verts)
        verts.extend(p["verts"])
        uvs.extend(p["uvs"] if len(p["uvs"]) == len(p["verts"]) else [(0.0, 0.0)] * len(p["verts"]))
        for f, fn in zip(p["faces"], p["normals"]):
            if max(f) < len(p["verts"]):
                # .3dsN faces are already CCW with outward vertex normals.
                faces.append((voff + f[0], voff + f[1], voff + f[2]))
                face_norms.append((fn[0], fn[1], fn[2]))
        for gn, pts in p["groups"].items():
            groups_merged[gn] = pts
    if not verts or not faces:
        return None

    varr = np.array(verts, dtype=np.float32)
    vmin = varr.min(axis=0)
    vmax = varr.max(axis=0)
    vspan = np.maximum(vmax - vmin, 1e-4)
    # Normalized body coordinates [0..1]:
    #   R = x (left->right)
    #   G = y (along bone: bottom->top on torso, shoulder->wrist on arm, hip->ankle on leg)
    #   B = z (0=front belly/chest -Z, 1=back spine +Z)
    bc_r = np.clip((varr[:, 0] - vmin[0]) / vspan[0], 0.0, 1.0)
    bc_g = np.clip((varr[:, 1] - vmin[1]) / vspan[1], 0.0, 1.0)
    bc_b = np.clip((varr[:, 2] - vmin[2]) / vspan[2], 0.0, 1.0)

    wverts = [xform @ Vector(v) for v in verts]
    mesh = bpy.data.meshes.new(name)
    mesh.from_pydata([tuple(v) for v in wverts], [], faces)
    mesh.update()
    mesh.polygons.foreach_set("use_smooth", [True] * len(mesh.polygons))

    rot3 = xform.to_3x3()
    loop_normals = []
    for fn in face_norms:
        for n in fn:
            wn = rot3 @ Vector(n)
            wn.normalize() if wn.length > 1e-6 else None
            loop_normals.append(tuple(wn) if wn.length > 1e-6 else (0.0, 0.0, 1.0))
    if len(loop_normals) == len(mesh.loops):
        try:
            mesh.normals_split_custom_set(loop_normals)
        except Exception:
            pass

    uv_orig = mesh.uv_layers.new(name="UVMap")
    uv_bake = mesh.uv_layers.new(name="UVBake")
    for poly in mesh.polygons:
        for li in poly.loop_indices:
            vi = mesh.loops[li].vertex_index
            u, v = uvs[vi]
            uv_orig.data[li].uv = (u, v)
            uv_bake.data[li].uv = (u + u_shift, v)
    mesh.uv_layers.active = uv_bake
    uv_bake.active_render = True

    attr = mesh.color_attributes.new(name="BodyCoord", type="FLOAT_COLOR", domain="POINT")
    for vi in range(len(verts)):
        attr.data[vi].color = (float(bc_r[vi]), float(bc_g[vi]), float(bc_b[vi]), 1.0)

    rid = ROLE_ID.get(local_mode, 0.0) / 16.0
    rattr = mesh.color_attributes.new(name="RoleTag", type="FLOAT_COLOR", domain="POINT")
    for vi in range(len(verts)):
        rattr.data[vi].color = (rid, 0.0, 0.0, 1.0)

    obj = bpy.data.objects.new(name, mesh)
    collection.objects.link(obj)
    obj["connect_pt"] = tuple(_group_anchor(groups_merged, "ConnectPt"))
    obj["piece_role"] = local_mode
    obj["u_shift"] = float(u_shift)
    return obj, groups_merged


def read_osmm(path):
    with open(path, "rb") as f:
        buf = f.read()
    if len(buf) < 16 or buf[:4] != b"OSMM":
        raise ValueError(f"Invalid OSMM magic in {path}")
    version, vc, ic = struct.unpack_from("<III", buf, 4)
    off = 16 if version == 1 else 24
    pos = np.frombuffer(buf, dtype="<f4", count=vc * 3, offset=off).reshape((vc, 3)); off += vc * 12
    nrm = np.frombuffer(buf, dtype="<f4", count=vc * 3, offset=off).reshape((vc, 3)); off += vc * 12
    uv = np.frombuffer(buf, dtype="<f4", count=vc * 2, offset=off).reshape((vc, 2)); off += vc * 8
    idx = np.frombuffer(buf, dtype="<u4", count=ic, offset=off).reshape((ic // 3, 3))
    return version, pos, nrm, uv, idx


def import_osmm_object(name, path, collection):
    _ver, pos, nrm, uv, idx = read_osmm(path)
    mesh = bpy.data.meshes.new(name)
    mesh.from_pydata([tuple(map(float, p)) for p in pos], [], [(int(a), int(b), int(c)) for a, b, c in idx])
    mesh.update()
    mesh.polygons.foreach_set("use_smooth", [True] * len(mesh.polygons))
    loop_normals = []
    for a, b, c in idx:
        for vi in (a, b, c):
            v = Vector((float(nrm[vi, 0]), float(nrm[vi, 1]), float(nrm[vi, 2])))
            v.normalize() if v.length > 1e-6 else None
            loop_normals.append(tuple(v) if v.length > 1e-6 else (0.0, 0.0, 1.0))
    if len(loop_normals) == len(mesh.loops):
        try:
            mesh.normals_split_custom_set(loop_normals)
        except Exception:
            pass
    uv_layer = mesh.uv_layers.new(name="UVMap")
    for poly in mesh.polygons:
        for li in poly.loop_indices:
            vi = mesh.loops[li].vertex_index
            uv_layer.data[li].uv = (float(uv[vi, 0]), float(uv[vi, 1]))
    mesh.uv_layers.active = uv_layer
    uv_layer.active_render = True
    obj = bpy.data.objects.new(name, mesh)
    collection.objects.link(obj)
    return obj

# ------------------------------------------------------------------ Blender Cycles Helpers

def clear_scene():
    bpy.ops.wm.read_factory_settings(use_empty=True)


def setup_cycles(scene, samples=16):
    scene.render.engine = "CYCLES"
    scene.cycles.device = "CPU"
    scene.cycles.samples = samples
    scene.cycles.use_adaptive_sampling = True
    scene.cycles.adaptive_threshold = 0.02
    scene.cycles.use_denoising = False
    scene.cycles.max_bounces = 4
    scene.render.resolution_percentage = 100
    scene.display_settings.display_device = "sRGB"
    scene.view_settings.view_transform = "Standard"
    scene.view_settings.look = "None"
    scene.render.image_settings.file_format = "PNG"
    scene.render.image_settings.color_mode = "RGBA"
    scene.render.image_settings.color_depth = "8"
    scene.render.image_settings.compression = 95


def _set_use_nodes(datablock):
    if bpy.app.version < (5, 0, 0):
        datablock.use_nodes = True


def make_bake_image(name, size):
    img = bpy.data.images.new(name, width=size, height=size, alpha=True, float_buffer=True)
    img.colorspace_settings.name = "Non-Color"
    img.pixels.foreach_set(np.zeros(size * size * 4, dtype=np.float32))
    return img


def get_pixels(img):
    w, h = img.size
    buf = np.empty(w * h * 4, dtype=np.float32)
    img.pixels.foreach_get(buf)
    return buf.reshape((h, w, 4))


def _paeth(a, b, c):
    p = a + b - c
    pa = np.abs(p - a)
    pb = np.abs(p - b)
    pc = np.abs(p - c)
    return np.where((pa <= pb) & (pa <= pc), a, np.where(pb <= pc, b, c))


def save_png(path, rgba_float, srgb_rgb=True):
    """Save a (H, W, 4) linear float32 Blender-bottom-up RGBA array with lossless adaptive PNG filtering + zlib-9."""
    import zlib
    h, w, _ = rgba_float.shape
    out = np.empty_like(rgba_float, dtype=np.float32)
    out[:, :, :3] = lin_to_srgb(rgba_float[:, :, :3]) if srgb_rgb else np.clip(rgba_float[:, :, :3], 0.0, 1.0)
    out[:, :, 3] = np.clip(rgba_float[:, :, 3], 0.0, 1.0)
    u8 = np.clip(np.round(out * 255.0), 0, 255).astype(np.uint8)[::-1]  # flip bottom-up to PNG top-down
    flat = u8.reshape(h, w * 4)
    rows = bytearray()
    prev = np.zeros(w * 4, dtype=np.int16)
    for y in range(h):
        cur = flat[y].astype(np.int16)
        left = np.concatenate((np.zeros(4, dtype=np.int16), cur[:-4]))
        up_left = np.concatenate((np.zeros(4, dtype=np.int16), prev[:-4]))
        c0 = cur
        c1 = (cur - left) & 0xFF
        c2 = (cur - prev) & 0xFF
        c4 = (cur - _paeth(left, prev, up_left)) & 0xFF
        # Minimum-entropy heuristic: sum of signed residual magnitudes.
        best_f, best_b, best_s = 0, c0, np.abs(((c0 + 128) & 0xFF) - 128).sum()
        for fid, cand in ((1, c1), (2, c2), (4, c4)):
            score = np.abs(((cand + 128) & 0xFF) - 128).sum()
            if score < best_s:
                best_f, best_b, best_s = fid, cand, score
        rows.append(best_f)
        rows.extend(best_b.astype(np.uint8).tobytes())
        prev = cur

    def _chunk(ctype, payload):
        return struct.pack(">I", len(payload)) + ctype + payload + struct.pack(">I", zlib.crc32(ctype + payload) & 0xFFFFFFFF)

    ihdr = struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)
    png = b"\x89PNG\r\n\x1a\n" + _chunk(b"IHDR", ihdr) + _chunk(b"IDAT", zlib.compress(bytes(rows), 9)) + _chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(png)


def bake_joined_emit(objs, mat, size, margin=3, samples=1):
    """Join temp copies of objs onto one mesh with a single bake material for fast Cycles baking."""
    if not objs:
        return np.zeros((size, size, 4), dtype=np.float32)
    scene = bpy.context.scene
    scene.cycles.samples = samples
    scene.render.bake.margin = margin
    scene.render.bake.margin_type = "EXTEND"
    scene.render.bake.use_clear = True
    scene.render.bake.use_selected_to_active = False

    img = make_bake_image("_tmp_bake", size)
    nt = mat.node_tree
    t_node = nt.nodes.get("_BakeTarget")
    if t_node is None:
        t_node = nt.nodes.new("ShaderNodeTexImage")
        t_node.name = "_BakeTarget"
    t_node.image = img
    for n in nt.nodes:
        n.select = False
    t_node.select = True
    nt.nodes.active = t_node

    temp_col = bpy.data.collections.new("_TmpBake")
    scene.collection.children.link(temp_col)
    temps = []
    for o in objs:
        dup = o.copy()
        dup.data = o.data.copy()
        dup.data.materials.clear()
        dup.data.materials.append(mat)
        dup.hide_viewport = False
        dup.hide_render = False
        temp_col.objects.link(dup)
        temps.append(dup)
    bpy.ops.object.select_all(action="DESELECT")
    for d in temps:
        d.hide_set(False)
        d.select_set(True)
    bpy.context.view_layer.objects.active = temps[0]
    if len(temps) > 1:
        bpy.ops.object.join()
    joined = bpy.context.view_layer.objects.active
    jmesh = joined.data
    bpy.ops.object.bake(type="EMIT")
    px = get_pixels(img)

    bpy.data.objects.remove(joined, do_unlink=True)
    bpy.data.meshes.remove(jmesh, do_unlink=True)
    bpy.data.collections.remove(temp_col)
    bpy.data.images.remove(img)
    return px


def make_emit_attr_mat(name, attr_name):
    mat = bpy.data.materials.new(name)
    _set_use_nodes(mat)
    nt = mat.node_tree
    nt.nodes.clear()
    out = nt.nodes.new("ShaderNodeOutputMaterial")
    emit = nt.nodes.new("ShaderNodeEmission")
    attr = nt.nodes.new("ShaderNodeAttribute")
    attr.attribute_name = attr_name
    nt.links.new(attr.outputs["Color"], emit.inputs["Color"])
    nt.links.new(emit.outputs["Emission"], out.inputs["Surface"])
    return mat


def make_emit_normal_mat(name):
    mat = bpy.data.materials.new(name)
    _set_use_nodes(mat)
    nt = mat.node_tree
    nt.nodes.clear()
    out = nt.nodes.new("ShaderNodeOutputMaterial")
    emit = nt.nodes.new("ShaderNodeEmission")
    geo = nt.nodes.new("ShaderNodeNewGeometry")
    add = nt.nodes.new("ShaderNodeVectorMath")
    add.operation = "ADD"
    add.inputs[1].default_value = (1.0, 1.0, 1.0)
    mul = nt.nodes.new("ShaderNodeVectorMath")
    mul.operation = "SCALE"
    mul.inputs["Scale"].default_value = 0.5
    nt.links.new(geo.outputs["Normal"], add.inputs[0])
    nt.links.new(add.outputs["Vector"], mul.inputs[0])
    nt.links.new(mul.outputs["Vector"], emit.inputs["Color"])
    nt.links.new(emit.outputs["Emission"], out.inputs["Surface"])
    return mat


def make_emit_ao_mat(name, distance=0.45):
    mat = bpy.data.materials.new(name)
    _set_use_nodes(mat)
    nt = mat.node_tree
    nt.nodes.clear()
    out = nt.nodes.new("ShaderNodeOutputMaterial")
    emit = nt.nodes.new("ShaderNodeEmission")
    ao = nt.nodes.new("ShaderNodeAmbientOcclusion")
    ao.samples = 4
    ao.inputs["Distance"].default_value = distance
    nt.links.new(ao.outputs["AO"], emit.inputs["Color"])
    nt.links.new(emit.outputs["Emission"], out.inputs["Surface"])
    return mat


def make_emit_objpos_mat(name, pmin, pmax):
    """Map Object position [pmin..pmax] into linear [0..1] RGB for crisp prop baking."""
    mat = bpy.data.materials.new(name)
    _set_use_nodes(mat)
    nt = mat.node_tree
    nt.nodes.clear()
    out = nt.nodes.new("ShaderNodeOutputMaterial")
    emit = nt.nodes.new("ShaderNodeEmission")
    tc = nt.nodes.new("ShaderNodeTexCoord")
    sep = nt.nodes.new("ShaderNodeSeparateXYZ")
    comb = nt.nodes.new("ShaderNodeCombineColor")
    nt.links.new(tc.outputs["Object"], sep.inputs["Vector"])
    for idx, ch in enumerate(("Red", "Green", "Blue")):
        mr = nt.nodes.new("ShaderNodeMapRange")
        mr.clamp = False
        mr.inputs["From Min"].default_value = float(pmin[idx])
        mr.inputs["From Max"].default_value = float(pmax[idx])
        mr.inputs["To Min"].default_value = 0.0
        mr.inputs["To Max"].default_value = 1.0
        nt.links.new(sep.outputs[idx], mr.inputs["Value"])
        nt.links.new(mr.outputs["Result"], comb.inputs[ch])
    nt.links.new(comb.outputs["Color"], emit.inputs["Color"])
    nt.links.new(emit.outputs["Emission"], out.inputs["Surface"])
    return mat


def bake_geometry_maps(objs, size, margin=3, ao_dist=0.45, ao_samples=16, is_prop=False, pmin=None, pmax=None):
    """Bake (coord, world_n, ao, role_id, alpha) arrays directly from real 3D meshes in Cycles."""
    if is_prop:
        m_pos = make_emit_objpos_mat("_m_pos", pmin, pmax)
        pos_px = bake_joined_emit(objs, m_pos, size, margin=margin, samples=1)
        bpy.data.materials.remove(m_pos)
        valid = pos_px[:, :, 3] > 0.1
        span = (pmax - pmin)[None, None, :]
        coord = pos_px[:, :, :3] * span + pmin[None, None, :]
        role = np.zeros((size, size), dtype=np.int32)
    else:
        m_bc = make_emit_attr_mat("_m_bc", "BodyCoord")
        bc_px = bake_joined_emit(objs, m_bc, size, margin=margin, samples=1)
        bpy.data.materials.remove(m_bc)
        m_rl = make_emit_attr_mat("_m_rl", "RoleTag")
        rl_px = bake_joined_emit(objs, m_rl, size, margin=margin, samples=1)
        bpy.data.materials.remove(m_rl)
        valid = bc_px[:, :, 3] > 0.1
        coord = np.clip(bc_px[:, :, :3], 0.0, 1.0)
        role = np.round(rl_px[:, :, 0] * 16.0).astype(np.int32)

    m_n = make_emit_normal_mat("_m_n")
    n_px = bake_joined_emit(objs, m_n, size, margin=margin, samples=1)
    bpy.data.materials.remove(m_n)
    wn = n_px[:, :, :3] * 2.0 - 1.0
    wn_len = np.sqrt(np.sum(wn * wn, axis=2, keepdims=True) + 1e-8)
    wn = wn / wn_len

    m_ao = make_emit_ao_mat("_m_ao", distance=ao_dist)
    ao_px = bake_joined_emit(objs, m_ao, size, margin=margin, samples=min(ao_samples, 8))
    bpy.data.materials.remove(m_ao)
    ao = np.clip(ao_px[:, :, 0], 0.0, 1.0)
    # Gentle masked 3x3 smoothing suppresses Monte Carlo bake grain (cleaner surface + smaller lossless PNGs).
    for _ in range(2):
        p_ao = np.pad(ao, 1, mode="edge")
        p_v = np.pad(valid.astype(np.float32), 1, mode="constant", constant_values=0.0)
        num = (
            p_ao[:-2, :-2] * p_v[:-2, :-2] + p_ao[:-2, 1:-1] * p_v[:-2, 1:-1] + p_ao[:-2, 2:] * p_v[:-2, 2:] +
            p_ao[1:-1, :-2] * p_v[1:-1, :-2] + p_ao[1:-1, 1:-1] * p_v[1:-1, 1:-1] * 2.0 + p_ao[1:-1, 2:] * p_v[1:-1, 2:] +
            p_ao[2:, :-2] * p_v[2:, :-2] + p_ao[2:, 1:-1] * p_v[2:, 1:-1] + p_ao[2:, 2:] * p_v[2:, 2:]
        )
        den = (
            p_v[:-2, :-2] + p_v[:-2, 1:-1] + p_v[:-2, 2:] +
            p_v[1:-1, :-2] + p_v[1:-1, 1:-1] * 2.0 + p_v[1:-1, 2:] +
            p_v[2:, :-2] + p_v[2:, 1:-1] + p_v[2:, 2:]
        )
        ao = np.where(valid & (den > 0), num / np.maximum(den, 1e-6), 1.0)
    ao[~valid] = 1.0
    return {"coord": coord, "wn": wn, "ao": ao, "role": role, "valid": valid}

# ------------------------------------------------------------------ Raster Bare-Skin Exclusion

def rasterize_uv_exclusion_mask(objs, size):
    mask = np.zeros((size, size), dtype=bool)
    for obj in objs:
        mesh = obj.data
        uv_layer = mesh.uv_layers.get("UVBake")
        if uv_layer is None:
            continue
        for poly in mesh.polygons:
            if len(poly.loop_indices) < 3:
                continue
            pts = [((uv_layer.data[li].uv[0]) * (size - 1), (uv_layer.data[li].uv[1]) * (size - 1)) for li in poly.loop_indices]
            for t in range(1, len(pts) - 1):
                p0, p1, p2 = pts[0], pts[t], pts[t + 1]
                x0 = max(0, int(math.floor(min(p0[0], p1[0], p2[0]))))
                x1 = min(size - 1, int(math.ceil(max(p0[0], p1[0], p2[0]))))
                y0 = max(0, int(math.floor(min(p0[1], p1[1], p2[1]))))
                y1 = min(size - 1, int(math.ceil(max(p0[1], p1[1], p2[1]))))
                if x1 < x0 or y1 < y0:
                    continue
                denom = (p1[1] - p2[1]) * (p0[0] - p2[0]) + (p2[0] - p1[0]) * (p0[1] - p2[1])
                if abs(denom) < 1e-8:
                    continue
                xs = np.arange(x0, x1 + 1, dtype=np.float32)[None, :]
                ys = np.arange(y0, y1 + 1, dtype=np.float32)[:, None]
                w0 = ((p1[1] - p2[1]) * (xs - p2[0]) + (p2[0] - p1[0]) * (ys - p2[1])) / denom
                w1 = ((p2[1] - p0[1]) * (xs - p2[0]) + (p0[0] - p2[0]) * (ys - p2[1])) / denom
                w2 = 1.0 - w0 - w1
                mask[y0:y1 + 1, x0:x1 + 1] |= (w0 >= -0.002) & (w1 >= -0.002) & (w2 >= -0.002)
    return mask


def quantize_mask_strict(arr_rgba):
    out = np.clip(arr_rgba, 0.0, 1.0).copy()
    a = np.where(out[:, :, 3] > 0.08, 1.0, 0.0).astype(np.float32)
    q = np.round(out[:, :, :3] * 255.0).astype(np.int32)
    q[a < 0.5] = 0
    sums = q.sum(axis=2)
    over = sums > 255
    if np.any(over):
        scale = 255.0 / sums[over][:, None]
        q[over] = np.floor(q[over] * scale).astype(np.int32)
    out[:, :, :3] = q.astype(np.float32) / 255.0
    out[:, :, 3] = a
    return out

# ------------------------------------------------------------------ High-Fidelity Organic Synthesizer

def synthesize_organic(style, gmaps, seed_off=0):
    """Synthesize crisp, tailored, heightfield-shaded clothing + linear tint mask from Cycles geometry maps.
    Works at 2048x2048 supersampled resolution, then alpha-weighted downsamples to 1024x1024.
    """
    h, w, _ = gmaps["coord"].shape
    coord = gmaps["coord"]
    wn = gmaps["wn"]
    ao = gmaps["ao"]
    role = gmaps["role"]
    valid = gmaps["valid"]

    # Local coordinates: lx in [-1,1] left..right, ly in [0,1] bottom..top, lz in [-1,1] front(-1)..back(+1)
    lx = coord[:, :, 0] * 2.0 - 1.0
    ly = coord[:, :, 1]
    lz = coord[:, :, 2] * 2.0 - 1.0
    ax = np.abs(lx)
    # FRONT chest is local -Z (verified via BottomSkin on all species!).
    front = smoothstep(0.18, -0.25, lz)
    back = smoothstep(-0.18, 0.25, lz)
    # Image pixel coordinates for crisp fine weaves.
    yy, xx = np.mgrid[0:h, 0:w].astype(np.float32)

    is_tu = (role == 1) | (role == 10)  # upper torso & variant torso
    is_tl = (role == 2)                 # lower torso / hips
    is_arm = (role == 3) | (role == 4) | (role == 11)
    is_leg = (role == 5) | (role == 6) | (role == 12)

    # Rich realistic fabric & leather palettes.
    if style == "civilian":
        c_prim = hex_lin("#4F6C7F")       # weathered slate-blue brushed wool jacket
        c_prim_hi = hex_lin("#607F93")    # shoulder panel tone
        c_sec = hex_lin("#C8B59B")        # warm oatmeal ribbed henley shirt / cuffs
        c_lapel = hex_lin("#3C5262")      # deeper jacket lapel & collar facing
        c_trouser = hex_lin("#4C4742")    # charcoal-taupe cargo trousers
        c_tr_pad = hex_lin("#5B544E")     # knee/pocket tonal patch
        c_leather = hex_lin("#473023")    # rich saddle leather belt & boot trim
        c_brass = hex_lin("#D3AB60")      # antiqued brass buttons, zip, buckle
        c_stitch = hex_lin("#8A7A68")     # warm linen top-stitching
        c_dark = hex_lin("#2A2624")
        c_grime = hex_lin("#3A3229")
        weave = twill_weave(xx, yy, pitch=3.8)
    elif style == "uniform":
        c_prim = hex_lin("#263956")       # deep fleet officer worsted navy
        c_prim_hi = hex_lin("#1D2A40")    # structured dark shoulder yoke
        c_sec = hex_lin("#1E283A")        # dress charcoal trousers & cuffs
        c_lapel = hex_lin("#161E2C")      # mandarin collar & concealed placket
        c_trouser = hex_lin("#1D283A")
        c_tr_pad = hex_lin("#25324A")
        c_leather = hex_lin("#1B1D22")    # polished black service leather
        c_brass = hex_lin("#DCB756")      # brushed gold braid, buttons, buckle, epaulettes
        c_accent = hex_lin("#56B8DE")     # fleet ops cyan insignia
        c_stitch = hex_lin("#41526E")
        c_dark = hex_lin("#131822")
        c_grime = hex_lin("#161C28")
        weave = twill_weave(xx, yy, pitch=3.2)
    else:  # workwear
        c_prim = hex_lin("#AF6E34")       # sun-faded rust-amber duck canvas
        c_prim_hi = hex_lin("#935A2A")    # seam shadow / yoke border
        c_sec = hex_lin("#353B42")        # oiled charcoal Cordura reinforced bib/pads
        c_trouser = hex_lin("#8F5A2B")    # worn canvas trousers
        c_tr_pad = hex_lin("#30363D")     # Cordura knee pads
        c_leather = hex_lin("#2B2F34")    # heavy nylon webbing belt
        c_brass = hex_lin("#E0BA3E")      # hi-vis yellow safety tape
        c_refl = hex_lin("#E3E9EE")       # silver retro-reflective center strip
        c_stitch = hex_lin("#D9A56B")     # contrast heavy canvas stitching
        c_dark = hex_lin("#1F2327")
        c_grime = hex_lin("#2B241D")
        weave = canvas_weave(xx, yy, pitch=3.4)

    # Organic cloth drape heightfield (diagonal tension folds + waist cinch + micro noise).
    drape_a = fbm2d(lx * 1.4, ly * 2.6, base_freq=3.8, octaves=4, seed=11 + seed_off)
    drape_b = np.sin((ly * 14.0 + ax * 4.5 + drape_a * 2.2)) * 0.5 + 0.5
    waist_cinch = np.sin((ly * 26.0 + drape_a * 3.0)) * band(ly, 0.0, 0.28, 0.05) * 0.14
    folds = (drape_a - 0.5) * 0.42 + (drape_b - 0.5) * 0.18 + waist_cinch
    height = 0.5 + folds * 0.35 + weave * 0.06
    rough = np.full((h, w), 0.78 if style != "uniform" else 0.68, dtype=np.float32)
    metal = np.zeros((h, w), dtype=np.float32)

    col = np.broadcast_to(c_prim, (h, w, 3)).copy()
    mask = np.zeros((h, w, 3), dtype=np.float32)
    mask[:, :, 0] = 1.0  # R = primary

    def paint(m, c, mr, h_delta=0.0, r_val=None, mt_val=None):
        nonlocal col, mask, height, rough, metal
        wgt = clamp01(m)
        col, mask = blend_layer(col, mask, wgt, c, mr)
        if h_delta != 0.0:
            height = height + wgt * h_delta
        if r_val is not None:
            rough = rough * (1.0 - wgt) + r_val * wgt
        if mt_val is not None:
            metal = metal * (1.0 - wgt) + mt_val * wgt

    if style == "civilian":
        # --- Upper torso: tailored jacket over oatmeal henley with lapels, zip, chest pockets ---
        tu = is_tu.astype(np.float32)
        yoke = tu * smoothstep(0.70, 0.75, ly)
        paint(yoke, c_prim_hi, [0.85, 0.15, 0.0], h_delta=0.06)
        paint(tu * band(ly, 0.69, 0.72, 0.008), c_dark, [0.0, 0.6, 0.4], h_delta=-0.10)
        # V-neck opening with ribbed oatmeal henley shirt
        vw = 0.10 + smoothstep(0.15, 0.96, ly) * 0.24
        v_open = tu * front * smoothstep(vw + 0.02, vw - 0.02, ax) * smoothstep(0.08, 0.16, ly)
        rib = (np.sin(lx * 62.0) * 0.5 + 0.5)
        henley_col = c_sec * (0.90 + 0.18 * rib)[:, :, None]
        paint(v_open, henley_col, [0.0, 1.0, 0.0], h_delta=-0.12, r_val=0.88)
        # Folded lapels framing the V-neck
        lapel = tu * front * smoothstep(vw - 0.01, vw + 0.02, ax) * smoothstep(vw + 0.18, vw + 0.13, ax) * smoothstep(0.12, 0.20, ly)
        paint(lapel, c_lapel, [0.75, 0.25, 0.0], h_delta=0.14)
        # Center zipper + storm placket down lower chest
        zip_band = tu * front * smoothstep(0.055, 0.028, ax) * smoothstep(0.28, 0.22, ly)
        paint(zip_band, c_dark, [0.0, 0.3, 0.7], h_delta=-0.05)
        zip_teeth = zip_band * ((np.sin(ly * 140.0) > 0.0).astype(np.float32)) * smoothstep(0.028, 0.012, ax)
        paint(zip_teeth, c_brass, [0.0, 0.0, 1.0], h_delta=0.08, r_val=0.30, mt_val=0.85)
        # Twin pleated chest pockets with flaps & brass snaps
        pk = tu * front * (box_mask(lx, ly, -0.60, -0.22, 0.24, 0.54, 0.018) + box_mask(lx, ly, 0.22, 0.60, 0.24, 0.54, 0.018))
        paint(pk, c_prim_hi, [0.0, 1.0, 0.0], h_delta=0.10)
        flap = pk * band(ly, 0.44, 0.55, 0.012)
        paint(flap, c_lapel, [0.0, 0.75, 0.25], h_delta=0.14)
        snap = tu * front * (smoothstep(0.048, 0.022, np.hypot(lx + 0.41, ly - 0.48)) + smoothstep(0.048, 0.022, np.hypot(lx - 0.41, ly - 0.48)))
        paint(snap, c_brass, [0.0, 0.0, 1.0], h_delta=0.16, r_val=0.25, mt_val=0.90)
        # Collar fold & back yoke seam
        paint(tu * smoothstep(0.89, 0.93, ly), c_lapel, [0.0, 0.3, 0.7], h_delta=0.16)
        paint(tu * back * band(ly, 0.68, 0.72, 0.01), c_dark, [0.0, 0.6, 0.4], h_delta=-0.08)
        # Subtle jacket hem stitch
        paint(tu * stitch_line_mask(ax, ly, 0.05, 0.08, 0.95, 0.08, 0.018, 0.06, 0.03), c_stitch, [0.0, 0.0, 1.0], h_delta=0.05)

        # --- Lower torso: trousers, saddle leather belt, loops & brass buckle ---
        tl = is_tl.astype(np.float32)
        paint(tl, c_trouser, [0.0, 1.0, 0.0], h_delta=0.0, r_val=0.82)
        belt = tl * band(ly, 0.64, 0.80, 0.014)
        paint(belt, c_leather, [0.0, 0.2, 0.8], h_delta=0.12, r_val=0.46)
        loops = belt * ((np.abs(((lx + 1.0) * 2.5) % 1.0 - 0.5) < 0.08).astype(np.float32))
        paint(loops, c_dark, [0.0, 0.5, 0.5], h_delta=0.15)
        b_outer = belt * front * smoothstep(0.22, 0.17, ax)
        b_inner = belt * front * smoothstep(0.13, 0.09, ax) * band(ly, 0.68, 0.76, 0.01)
        paint(b_outer - b_inner, c_brass, [0.0, 0.0, 1.0], h_delta=0.22, r_val=0.24, mt_val=0.92)
        paint(tl * smoothstep(0.81, 0.84, ly), c_prim, [1.0, 0.0, 0.0], h_delta=0.08)
        paint(tl * smoothstep(0.86, 0.94, ax), c_dark, [0.0, 0.5, 0.5], h_delta=-0.06)

        # --- Sleeves & rolled oatmeal cuffs ---
        arm = is_arm.astype(np.float32)
        paint(arm * smoothstep(0.75, 0.79, ly), c_sec, [0.0, 1.0, 0.0], h_delta=0.10, r_val=0.86)
        paint(arm * band(ly, 0.71, 0.75, 0.01), c_brass, [0.0, 0.0, 1.0], h_delta=0.08, r_val=0.35, mt_val=0.7)
        paint(arm * band(ly, 0.43, 0.47, 0.01), c_lapel, [0.8, 0.2, 0.0], h_delta=-0.06)
        paint(arm * smoothstep(0.90, 0.94, ly), c_dark, [0.0, 0.6, 0.4], h_delta=-0.06)

        # --- Legs: trousers, reinforced knees, side stitch, leather boot gaiters ---
        lg = is_leg.astype(np.float32)
        paint(lg, c_trouser, [0.0, 1.0, 0.0], h_delta=0.0, r_val=0.82)
        paint(lg * band(ly, 0.38, 0.56, 0.025), c_tr_pad, [0.0, 0.88, 0.12], h_delta=0.08)
        paint(lg * smoothstep(0.82, 0.92, ax), c_stitch, [0.0, 0.25, 0.75], h_delta=-0.04)
        paint(lg * smoothstep(0.73, 0.77, ly), c_leather, [0.0, 0.2, 0.8], h_delta=0.12, r_val=0.45)
        paint(lg * band(ly, 0.71, 0.74, 0.01), c_brass, [0.0, 0.0, 1.0], h_delta=0.10, r_val=0.28, mt_val=0.88)

    elif style == "uniform":
        tu = is_tu.astype(np.float32)
        # Structured yoke & tailored vertical dart seams
        paint(tu * smoothstep(0.68, 0.73, ly), c_prim_hi, [0.0, 1.0, 0.0], h_delta=0.08)
        paint(tu * band(ly, 0.66, 0.70, 0.01), c_brass, [0.0, 0.0, 1.0], h_delta=0.10, r_val=0.26, mt_val=0.90)
        # Crisp mandarin collar with gold trim
        paint(tu * smoothstep(0.85, 0.89, ly), c_lapel, [0.0, 0.75, 0.25], h_delta=0.16)
        paint(tu * band(ly, 0.87, 0.91, 0.01), c_brass, [0.0, 0.0, 1.0], h_delta=0.18, r_val=0.24, mt_val=0.92)
        # Concealed center placket + brass buttons + gold piping
        plk = tu * front * smoothstep(0.085, 0.055, ax)
        paint(plk, c_lapel, [0.0, 0.8, 0.2], h_delta=0.10)
        paint(tu * front * band(ax, 0.065, 0.095, 0.01), c_brass, [0.0, 0.0, 1.0], h_delta=0.10, r_val=0.26, mt_val=0.90)
        for by in (0.24, 0.40, 0.56, 0.72):
            btn = tu * front * smoothstep(0.042, 0.020, np.hypot(lx, ly - by))
            paint(btn, c_brass, [0.0, 0.0, 1.0], h_delta=0.20, r_val=0.20, mt_val=0.95)
        # Fleet Ops chest badge (left) + 3-bar gold rank insignia (right)
        badge_bg = tu * front * box_mask(lx, ly, 0.24, 0.54, 0.42, 0.60, 0.015)
        paint(badge_bg, c_dark, [0.0, 0.4, 0.6], h_delta=0.10)
        badge_in = tu * front * box_mask(lx, ly, 0.28, 0.50, 0.46, 0.56, 0.012)
        paint(badge_in, c_accent, [0.0, 0.0, 1.0], h_delta=0.14, r_val=0.30, mt_val=0.4)
        for ry in (0.45, 0.51, 0.57):
            bar = tu * front * box_mask(lx, ly, -0.54, -0.24, ry - 0.018, ry + 0.018, 0.008)
            paint(bar, c_brass, [0.0, 0.0, 1.0], h_delta=0.16, r_val=0.22, mt_val=0.94)
        # Epaulettes on shoulders
        ep = tu * smoothstep(0.84, 0.88, ly) * smoothstep(0.45, 0.55, ax)
        paint(ep, c_brass, [0.0, 0.0, 1.0], h_delta=0.14, r_val=0.28, mt_val=0.88)

        tl = is_tl.astype(np.float32)
        paint(tl, c_trouser, [0.0, 1.0, 0.0], h_delta=0.0, r_val=0.72)
        belt = tl * band(ly, 0.64, 0.80, 0.014)
        paint(belt, c_leather, [0.0, 0.3, 0.7], h_delta=0.14, r_val=0.32)
        buckle = belt * front * smoothstep(0.24, 0.18, ax)
        paint(buckle, c_brass, [0.0, 0.0, 1.0], h_delta=0.24, r_val=0.18, mt_val=0.96)
        paint(tl * smoothstep(0.82, 0.88, ax), c_brass, [0.0, 0.0, 1.0], h_delta=0.06, r_val=0.28, mt_val=0.85)
        paint(tl * smoothstep(0.81, 0.84, ly), c_prim, [1.0, 0.0, 0.0], h_delta=0.08)

        arm = is_arm.astype(np.float32)
        paint(arm * smoothstep(0.18, 0.10, ly), c_prim_hi, [0.0, 1.0, 0.0], h_delta=0.08)
        paint(arm * band(ly, 0.68, 0.72, 0.01), c_brass, [0.0, 0.0, 1.0], h_delta=0.12, r_val=0.24, mt_val=0.92)
        paint(arm * band(ly, 0.75, 0.79, 0.01), c_accent, [0.0, 0.0, 1.0], h_delta=0.10, r_val=0.35, mt_val=0.3)
        paint(arm * smoothstep(0.82, 0.86, ly), c_sec, [0.0, 1.0, 0.0], h_delta=0.08)

        lg = is_leg.astype(np.float32)
        paint(lg, c_trouser, [0.0, 1.0, 0.0], h_delta=0.0, r_val=0.72)
        paint(lg * smoothstep(0.83, 0.90, ax), c_brass, [0.0, 0.0, 1.0], h_delta=0.06, r_val=0.28, mt_val=0.85)
        paint(lg * smoothstep(0.71, 0.75, ly), c_leather, [0.0, 0.3, 0.7], h_delta=0.14, r_val=0.30)
        paint(lg * band(ly, 0.69, 0.72, 0.01), c_brass, [0.0, 0.0, 1.0], h_delta=0.12, r_val=0.24, mt_val=0.90)

    else:  # workwear
        tu = is_tu.astype(np.float32)
        # Reinforced Cordura shoulder yoke & chest bib
        paint(tu * smoothstep(0.72, 0.78, ly), c_sec, [0.0, 1.0, 0.0], h_delta=0.10, r_val=0.84)
        bib = tu * front * box_mask(lx, ly, -0.58, 0.58, 0.14, 0.60, 0.02)
        paint(bib, c_sec, [0.0, 1.0, 0.0], h_delta=0.10, r_val=0.84)
        # Retro-reflective hi-vis tape (dark backing + amber borders + bright silver reflective core)
        def hivis_band(m_area, val, lo, hi):
            bk = m_area * band(val, lo, hi, 0.008)
            mid = (lo + hi) * 0.5
            hw = (hi - lo) * 0.18
            am = m_area * band(val, lo + 0.012, hi - 0.012, 0.006)
            rf = m_area * band(val, mid - hw, mid + hw, 0.006)
            paint(bk, c_dark, [0.0, 0.6, 0.4], h_delta=0.06)
            paint(am, c_brass, [0.0, 0.0, 1.0], h_delta=0.09, r_val=0.45)
            paint(rf, c_refl, [0.0, 0.0, 1.0], h_delta=0.11, r_val=0.18, mt_val=0.55)
        hivis_band(tu, ly, 0.59, 0.71)
        # Tool pocket + silver wrench/pen clip on bib
        tpk = tu * front * box_mask(lx, ly, -0.46, -0.06, 0.24, 0.49, 0.015)
        paint(tpk, c_dark, [0.0, 0.85, 0.15], h_delta=0.14)
        paint(tpk * band(ly, 0.43, 0.49, 0.01), c_brass, [0.0, 0.0, 1.0], h_delta=0.16)
        paint(tu * front * box_mask(lx, ly, -0.22, -0.14, 0.36, 0.55, 0.008), c_refl, [0.0, 0.0, 1.0], h_delta=0.18, r_val=0.22, mt_val=0.9)
        paint(tu * stitch_line_mask(ax, ly, 0.02, 0.16, 0.56, 0.16, 0.018, 0.05, 0.03), c_stitch, [0.0, 0.0, 1.0], h_delta=0.04)

        tl = is_tl.astype(np.float32)
        paint(tl, c_trouser, [0.0, 1.0, 0.0], h_delta=0.0, r_val=0.84)
        belt = tl * band(ly, 0.63, 0.80, 0.014)
        paint(belt, c_leather, [0.0, 0.45, 0.55], h_delta=0.14)
        buckle = belt * front * smoothstep(0.24, 0.18, ax)
        paint(buckle, c_refl, [0.0, 0.0, 1.0], h_delta=0.22, r_val=0.25, mt_val=0.85)
        paint(tl * smoothstep(0.62, 0.72, ax) * band(ly, 0.18, 0.58, 0.02), c_sec, [0.0, 1.0, 0.0], h_delta=0.10)

        arm = is_arm.astype(np.float32)
        paint(arm * band(ly, 0.34, 0.54, 0.022), c_sec, [0.0, 1.0, 0.0], h_delta=0.12)
        hivis_band(arm, ly, 0.62, 0.74)
        paint(arm * smoothstep(0.79, 0.83, ly), c_dark, [0.0, 0.85, 0.15], h_delta=0.08)

        lg = is_leg.astype(np.float32)
        paint(lg, c_trouser, [0.0, 1.0, 0.0], h_delta=0.0, r_val=0.84)
        kpad = lg * band(ly, 0.34, 0.55, 0.022)
        paint(kpad, c_tr_pad, [0.0, 1.0, 0.0], h_delta=0.14)
        # Articulated quilt ribs on knee pad
        paint(kpad * ((np.sin(ly * 75.0) > 0.6).astype(np.float32)), c_dark, [0.0, 0.8, 0.2], h_delta=-0.06)
        hivis_band(lg, ly, 0.61, 0.72)
        paint(lg * smoothstep(0.75, 0.79, ly), c_dark, [0.0, 0.8, 0.2], h_delta=0.10)

    # Extra realism: gentle grime near knees/cuffs/crevices (strongest on workwear).
    grime_amt = (fbm2d(xx * 0.015, yy * 0.015, base_freq=4.0, octaves=3, seed=71) * 0.55 + (1.0 - ao) * 0.5)
    grime_scale = 0.55 if style == "workwear" else 0.22
    shaded = shade_surface(
        col, height, ao, world_n=wn, metallic=float(np.mean(metal[valid])) if np.any(valid) else 0.0,
        roughness=0.68 if style == "uniform" else 0.78, bump_strength=2.8,
        edge_wear=0.18 if style != "uniform" else 0.12,
        grime_rgb=c_grime, grime_mask=grime_amt * grime_scale, valid=valid,
    )
    # Apply per-pixel metallic specular sheen over brass/silver hardware.
    hw_spec = clamp01(metal * (0.45 + 0.55 * (1.0 - rough)))
    shaded = clamp01(shaded + col * (hw_spec * 0.22)[:, :, None])

    rgba = np.zeros((h, w, 4), dtype=np.float32)
    rgba[:, :, :3] = np.where(valid[:, :, None], shaded, 0.0)
    rgba[:, :, 3] = valid.astype(np.float32)
    mrgba = np.zeros((h, w, 4), dtype=np.float32)
    mrgba[:, :, :3] = np.where(valid[:, :, None], clamp01(mask), 0.0)
    mrgba[:, :, 3] = valid.astype(np.float32)
    return rgba, mrgba

# ------------------------------------------------------------------ High-Fidelity Props & Droid Synthesizer

def synthesize_prop(name, layers_geom, size=1024):
    """Synthesize crisp high-res prop/droid textures from ordered Cycles geometry layers."""
    sc = size / 512.0
    yy, xx = np.mgrid[0:size, 0:size].astype(np.float32)
    u = xx / size
    v = yy / size
    out_rgb = np.zeros((size, size, 3), dtype=np.float32)
    out_valid = np.zeros((size, size), dtype=bool)

    for g in layers_geom:
        coord, wn, ao, valid = g["coord"], g["wn"], g["ao"], g["valid"]
        ox, oy, oz = coord[:, :, 0], coord[:, :, 1], coord[:, :, 2]
        ax, ay = np.abs(ox), np.abs(oy)
        height = np.full((size, size), 0.5, dtype=np.float32)
        rough = np.full((size, size), 0.45, dtype=np.float32)
        metal = np.full((size, size), 0.25, dtype=np.float32)
        col = np.zeros((size, size, 3), dtype=np.float32)
        emissive = np.zeros((size, size, 3), dtype=np.float32)

        def paint(m, c, h_d=0.0, r_v=None, mt_v=None, em_c=None):
            nonlocal col, height, rough, metal, emissive
            wgt = clamp01(m)[:, :, None]
            cc = c[None, None, :] if isinstance(c, np.ndarray) and c.ndim == 1 else c
            col = col * (1.0 - wgt) + cc * wgt
            if h_d != 0.0:
                height = height + wgt[:, :, 0] * h_d
            if r_v is not None:
                rough = rough * (1.0 - wgt[:, :, 0]) + r_v * wgt[:, :, 0]
            if mt_v is not None:
                metal = metal * (1.0 - wgt[:, :, 0]) + mt_v * wgt[:, :, 0]
            if em_c is not None:
                ec = em_c[None, None, :] if isinstance(em_c, np.ndarray) and em_c.ndim == 1 else em_c
                emissive = emissive * (1.0 - wgt) + ec * wgt

        if name == "prop_datapad":
            # Brushed anodized slate-aluminum chassis + corner Torx screws
            br = brushed_metal(xx / sc, yy / sc, axis="x", seed=17) * 0.06
            col[:] = hex_lin("#46505D") * (1.0 + br)[:, :, None]
            metal[:] = 0.68; rough[:] = 0.34
            height += br * 0.8
            # Chamfered perimeter groove on chassis
            border = valid & ((ax > 0.31) | (ay > 0.43))
            paint(border, hex_lin("#2F3640"), h_d=-0.10, r_v=0.45)
            # Corner Torx screws on chassis front/back
            for sx in (-0.30, 0.30):
                for sy in (-0.42, 0.42):
                    rh, rm = rivet_height_and_mask(ox, oy, sx, sy, 0.024)
                    height += rh * 0.22
                    paint(rm, hex_lin("#8A94A0"), r_v=0.22, mt_v=0.92)
            # Ribbed matte elastomer side grip rails (|x| > 0.335)
            is_rail = smoothstep(0.325, 0.345, ax)
            rail_rib = 0.5 + 0.5 * np.sin(oy * 130.0)
            rail_col = hex_lin("#1D2126") * (1.0 - rail_rib)[:, :, None] + hex_lin("#373E47") * rail_rib[:, :, None]
            paint(is_rail, rail_col, h_d=0.0, r_v=0.84, mt_v=0.02)
            height += is_rail * (rail_rib * 0.28 - 0.14)
            # Crisp glowing dark-glass telemetry UI screen on front (+Z) face!
            is_scr = (oz > 0.036) & (ax < 0.285) & (oy > -0.345) & (oy < 0.385)
            if np.any(is_scr):
                # Map screen local coords to [0..1]
                su = clamp01((ox + 0.285) / 0.57)
                sv = clamp01((oy + 0.345) / 0.73)
                sbg = hex_lin("#0A1A26")
                # Subtle scanline + grid matrix
                grid = ((np.abs(np.sin(su * 12.0 * math.pi)) < 0.05) | (np.abs(np.sin(sv * 16.0 * math.pi)) < 0.05)).astype(np.float32)
                s_col = sbg * (1.0 - grid * 0.35)[:, :, None] + hex_lin("#18455C") * (grid * 0.35)[:, :, None]
                # Top cyan header bar
                hdr = box_mask(su, sv, 0.04, 0.96, 0.87, 0.96, 0.01)
                s_col = s_col * (1.0 - hdr[:, :, None]) + hex_lin("#1E6F8E") * hdr[:, :, None]
                # Scrolling oscillograph waveform on upper-left
                wave_y = 0.65 + 0.09 * np.sin(su * 26.0) * np.cos(su * 7.5 + 0.4)
                wf_box = box_mask(su, sv, 0.05, 0.56, 0.50, 0.80, 0.01)
                wf_line = wf_box * smoothstep(0.018, 0.005, np.abs(sv - wave_y))
                s_col = s_col * (1.0 - wf_box[:, :, None] * 0.4) + hex_lin("#0E2A3A") * (wf_box[:, :, None] * 0.4)
                s_col = s_col * (1.0 - wf_line[:, :, None]) + hex_lin("#6CECF8") * wf_line[:, :, None]
                # Radar dial with target blips on upper-right
                rd = np.hypot((su - 0.77) * 1.1, sv - 0.65)
                r_rings = band(rd, 0.135, 0.155, 0.006) + band(rd, 0.075, 0.090, 0.006)
                r_blip = smoothstep(0.025, 0.008, np.hypot(su - 0.80, sv - 0.70)) + smoothstep(0.022, 0.007, np.hypot(su - 0.71, sv - 0.58))
                s_col = s_col * (1.0 - clamp01(r_rings)[:, :, None]) + hex_lin("#3AB4D0") * clamp01(r_rings)[:, :, None]
                s_col = s_col * (1.0 - clamp01(r_blip)[:, :, None]) + hex_lin("#F5B041") * clamp01(r_blip)[:, :, None]
                # System load horizontal bars
                for idx_b, (by0, frac, bc) in enumerate(((0.36, 0.72, "#54E6A4"), (0.27, 0.58, "#66E4F8"), (0.18, 0.84, "#F5B848"))):
                    trk = box_mask(su, sv, 0.06, 0.94, by0, by0 + 0.055, 0.008)
                    fil = box_mask(su, sv, 0.06, 0.06 + 0.88 * frac, by0, by0 + 0.055, 0.006)
                    s_col = s_col * (1.0 - trk[:, :, None] * 0.5) + hex_lin("#132F42") * (trk[:, :, None] * 0.5)
                    s_col = s_col * (1.0 - fil[:, :, None]) + hex_lin(bc) * fil[:, :, None]
                # Bottom pill buttons
                for px0 in (0.06, 0.30, 0.54, 0.78):
                    btn = box_mask(su, sv, px0, px0 + 0.18, 0.05, 0.12, 0.008)
                    s_col = s_col * (1.0 - btn[:, :, None]) + hex_lin("#1B5872") * btn[:, :, None]
                # Crisp bitmap UI labels painted into screen UV box!
                # Find screen bbox in pixel coords to render text sharply.
                ys, xs = np.where(is_scr)
                sx0, sx1 = xs.min(), xs.max()
                sy0, sy1 = ys.min(), ys.max()
                sw = max(1, sx1 - sx0)
                sh = max(1, sy1 - sy0)
                txt1 = draw_text_mask(size, size, "NAV-OS  O2 98%", sx0 + int(sw * 0.08), sy1 - int(sh * 0.05), scale=max(1, sw // 110))
                txt2 = draw_text_mask(size, size, "PWR 87%  OK", sx0 + int(sw * 0.08), sy0 + int(sh * 0.10), scale=max(1, sw // 120))
                t_all = clamp01(txt1 + txt2) * is_scr.astype(np.float32)
                s_col = s_col * (1.0 - t_all[:, :, None]) + hex_lin("#CCF9FF") * t_all[:, :, None]
                # Diagonal soft glass reflection
                glare = smoothstep(0.08, 0.0, np.abs((su - sv * 0.85) - 0.15)) * 0.10
                s_col = clamp01(s_col + glare[:, :, None])
                paint(is_scr.astype(np.float32), s_col, h_d=-0.06, r_v=0.10, mt_v=0.05, em_c=s_col * 0.55)

        elif name == "prop_mug":
            # Artisanal speckled stoneware ceramic + clean double stripe band (body only, not handle!).
            r_xy = np.hypot(ox, oy)
            speck = (value_noise2d(xx / sc, yy / sc, freq=0.45, seed=21) > 0.90).astype(np.float32) * 0.28
            throw_rib = np.sin(oz * 180.0) * 0.025
            col[:] = hex_lin("#DDD5C7") * (1.0 - speck * 0.35 + throw_rib)[:, :, None]
            rough[:] = 0.22; metal[:] = 0.0
            height += throw_rib - speck * 0.05
            on_body = smoothstep(0.184, 0.171, r_xy)
            # Clean terracotta mid band + hairline espresso pinstripes
            paint(on_body * band(oz, -0.055, 0.045, 0.008), hex_lin("#B85B2D"), h_d=0.04, r_v=0.20)
            paint(on_body * (band(oz, -0.072, -0.058, 0.004) + band(oz, 0.048, 0.062, 0.004)), hex_lin("#4F3526"), h_d=0.03)
            # Dark glazed rim lip
            paint(band(oz, 0.152, 0.176, 0.006), hex_lin("#583E2F"), h_d=0.03, r_v=0.18)
            # Rich espresso liquid disc with swirling golden-hazelnut crema ring!
            is_liq = band(oz, 0.095, 0.125, 0.006) * smoothstep(0.143, 0.132, r_xy)
            swirl = fbm2d(ox * 12.0, oy * 12.0, 2.5, 3, seed=37)
            crema = smoothstep(0.065, 0.128, r_xy + (swirl - 0.5) * 0.035)
            coffee = hex_lin("#2A1509") * (1.0 - crema)[:, :, None] + hex_lin("#9A6232") * crema[:, :, None]
            paint(is_liq, coffee, h_d=-0.04, r_v=0.08, mt_v=0.05)

        elif name == "prop_wrench":
            # Forged chrome-vanadium steel + directional brushed grind + recessed I-beam shaft
            br = brushed_metal(xx / sc, yy / sc, axis="y", seed=29) * 0.09
            col[:] = hex_lin("#B4BCC6") * (1.0 + br)[:, :, None]
            metal[:] = 0.88; rough[:] = 0.26
            height += br * 1.1
            # Recessed forged I-beam channel down shaft
            recess = box_mask(ox, oy, -0.032, 0.032, 0.18, 0.42, 0.008)
            paint(recess, hex_lin("#7B838D"), h_d=-0.16, r_v=0.40)
            # Stamped metric mark inside jaw head
            ys, xs = np.where(valid & (oy > 0.42) & (oy < 0.54))
            if len(xs) > 10:
                tx_s = max(1, int(round(2 * sc)))
                tx = draw_text_mask(size, size, "19MM", int(xs.mean()) - int(round(22 * sc)), int(ys.mean()) + int(round(7 * sc)), scale=tx_s)
                paint(tx, hex_lin("#58606A"), h_d=-0.10)
            # Molded diamond-knurled industrial amber rubber grip sleeve
            is_grip = band(oy, -0.27, 0.15, 0.012)
            kn_a = np.abs(np.sin((ox * 45.0 + oy * 45.0) * math.pi))
            kn_b = np.abs(np.sin((ox * 45.0 - oy * 45.0) * math.pi))
            knurl = clamp01(np.minimum(kn_a, kn_b) * 1.6)
            grip_c = hex_lin("#A85116") * (1.0 - knurl)[:, :, None] + hex_lin("#E08628") * knurl[:, :, None]
            paint(is_grip, grip_c, h_d=0.0, r_v=0.80, mt_v=0.04)
            height += is_grip * (knurl * 0.28 - 0.10)
            # Dark molded rubber collars at ends of grip
            paint(band(oy, -0.285, -0.255, 0.008) + band(oy, 0.135, 0.165, 0.008), hex_lin("#2A2E33"), h_d=0.14, r_v=0.72, mt_v=0.05)
            # Rear box-end collar
            paint(smoothstep(-0.39, -0.42, oy), hex_lin("#7E8791"), h_d=0.08, r_v=0.32, mt_v=0.88)

        elif name == "prop_crate":
            # Industrial corrugated steel cargo crate with corner brackets, bolts, hazard skirt & crisp stencil!
            grain = (fbm2d((xx / sc) * 0.03, (yy / sc) * 0.03, 5.0, 4, seed=43) - 0.5) * 0.10
            col[:] = hex_lin("#5B676E") * (1.0 + grain)[:, :, None]
            metal[:] = 0.34; rough[:] = 0.56
            height += grain * 0.6
            # Stamped vertical corrugation ribs along side walls (|n.z| < 0.5)
            is_side = (np.abs(wn[:, :, 2]) < 0.5).astype(np.float32)
            rib_pos = np.where(np.abs(wn[:, :, 1]) > 0.5, ox, oy)
            corr = np.sin(rib_pos * 28.0) * 0.5 + 0.5
            rib_mask = is_side * band(oz, -0.18, 0.34, 0.025) * smoothstep(0.45, 0.58, corr)
            paint(rib_mask, hex_lin("#6A777F"), h_d=0.18)
            # Dark gunmetal corner posts, lid rim & lift handles
            corner = smoothstep(0.48, 0.52, ax) * smoothstep(0.35, 0.39, ay)
            lid = smoothstep(0.415, 0.435, oz)
            handle = smoothstep(0.585, 0.60, ax)
            frame = clamp01(corner + lid + handle)
            paint(frame, hex_lin("#353C44"), h_d=0.14, r_v=0.44, mt_v=0.58)
            # Corner bolts along top & bottom frame
            for bx in (-0.42, 0.42):
                for bz in (-0.36, 0.36):
                    rh, rm = rivet_height_and_mask(ox, oz, bx, bz, 0.032)
                    height += is_side * rh * 0.24
                    paint(is_side * rm, hex_lin("#858E96"), r_v=0.28, mt_v=0.88)
            # Bold weathered yellow-black diagonal hazard stripe along lower skirt (all 4 vertical walls!)
            hz_area = is_side * band(oz, -0.35, -0.21, 0.012) * smoothstep(0.55, 0.15, corner)
            stripe_coord = (rib_pos + oz * 1.15) * 14.0
            chev = ((stripe_coord % 2.0) < 1.0).astype(np.float32)
            chip = smoothstep(0.66, 0.78, fbm2d((xx / sc) * 0.08, (yy / sc) * 0.08, 6.0, 3, seed=59))
            haz_c = hex_lin("#1D2024") * (1.0 - chev)[:, :, None] + hex_lin("#E0B228") * chev[:, :, None]
            haz_c = haz_c * (1.0 - chip[:, :, None] * 0.7) + hex_lin("#586168") * (chip[:, :, None] * 0.7)
            paint(hz_area, haz_c, h_d=0.06, r_v=0.52)
            # Crisp industrial stencil markings on side walls (rendered into main atlas box!)
            st_area = valid & (np.abs(wn[:, :, 2]) < 0.5) & (oz > -0.10) & (oz < 0.30)
            if np.any(st_area):
                ys, xs = np.where(valid & (u < 0.96) & (v < 0.66))
                if len(xs) > 100:
                    t1 = draw_text_mask(size, size, "CARGO-04", int(round(72 * sc)), int(round(236 * sc)), scale=max(1, int(round(6 * sc))))
                    t2 = draw_text_mask(size, size, "82 KG  ^ ^", int(round(72 * sc)), int(round(178 * sc)), scale=max(1, int(round(4 * sc))))
                    paint(st_area.astype(np.float32) * clamp01(t1 + t2) * 0.88, hex_lin("#DDE2E6"), h_d=0.02)

        else:  # rig_service_droid
            # Warm ceramic off-white hull panels + crisp seams + safety-orange livery + dark titanium vents!
            gr = (fbm2d((xx / sc) * 0.025, (yy / sc) * 0.025, 5.0, 3, seed=67) - 0.5) * 0.06
            col[:] = hex_lin("#DCDCD5") * (1.0 + gr)[:, :, None]
            rough[:] = 0.34; metal[:] = 0.22
            # Subtle horizontal hull panel seams & tiny flush screws
            p_seam = band(oz, 1.54, 1.57, 0.01) + band(oz, 2.02, 2.05, 0.01) + band(oz, 2.78, 2.805, 0.01)
            paint(p_seam, hex_lin("#4B535D"), h_d=-0.18, r_v=0.55)
            # Industrial safety-orange accent livery stripes + crisp dark hairline border
            s1 = band(oz, 1.24, 1.38, 0.015)
            s2 = band(oz, 2.84, 2.95, 0.014)
            s_border = band(oz, 1.21, 1.24, 0.008) + band(oz, 1.38, 1.41, 0.008)
            paint(s1 + s2, hex_lin("#DC6B20"), h_d=0.05, r_v=0.38)
            paint(s_border, hex_lin("#2A3038"), h_d=-0.04)
            # Hover skirt (z < 0.96) + shoulder/arm joints in brushed titanium + recessed louver vents!
            skirt = smoothstep(0.99, 0.93, oz)
            arm_j = smoothstep(0.70, 0.78, ax) * smoothstep(1.02, 0.92, ax)
            paint(clamp01(skirt + arm_j), hex_lin("#424A54"), h_d=0.06, r_v=0.40, mt_v=0.72)
            # Louver cooling vents around skirt mid-band
            louv = skirt * band(oz, 0.38, 0.72, 0.02) * (np.sin(oz * 105.0) > 0.35).astype(np.float32)
            paint(louv, hex_lin("#181C21"), h_d=-0.22, r_v=0.70)
            # Hover emitter glow ring at bottom of skirt
            paint(band(oz, 0.18, 0.24, 0.012), hex_lin("#6CE2FA"), h_d=-0.08, r_v=0.14, em_c=hex_lin("#4AD0F2") * 0.65)
            # Front chest telemetry service bay
            cb = smoothstep(0.60, 0.66, oy) * smoothstep(0.28, 0.24, ax) * band(oz, 1.36, 1.80, 0.015)
            paint(cb, hex_lin("#262C35"), h_d=0.12, r_v=0.42, mt_v=0.45)
            cb_in = smoothstep(0.64, 0.68, oy) * smoothstep(0.22, 0.19, ax) * band(oz, 1.42, 1.74, 0.012)
            paint(cb_in, hex_lin("#14191F"), h_d=-0.08, r_v=0.22)
            led_a = cb_in * box_mask(ox, oz, -0.15, 0.02, 1.60, 1.67, 0.008)
            led_g = cb_in * box_mask(ox, oz, 0.05, 0.15, 1.60, 1.67, 0.008)
            paint(led_a, hex_lin("#F5A631"), h_d=0.04, em_c=hex_lin("#F5A631") * 0.6)
            paint(led_g, hex_lin("#58D976"), h_d=0.04, em_c=hex_lin("#58D976") * 0.6)
            # Lower vent slots inside chest bay
            cb_v = cb_in * band(oz, 1.45, 1.56, 0.01) * (np.sin(ox * 130.0) > 0.2).astype(np.float32)
            paint(cb_v, hex_lin("#38424F"), h_d=-0.06)
            # Panoramic obsidian optic visor + glowing cyan stereo-optic lens bar! (disjoint UV slot [0.68..0.87, 0.32..0.50])
            vb = smoothstep(0.38, 0.44, oy) * smoothstep(0.30, 0.26, ax) * band(oz, 2.58, 2.78, 0.015)
            paint(vb, hex_lin("#121A22"), h_d=0.08, r_v=0.10, mt_v=0.15)
            vl = vb * band(oz, 2.645, 2.715, 0.008) * smoothstep(0.24, 0.20, ax)
            paint(vl, hex_lin("#86F0FF"), h_d=0.02, r_v=0.06, em_c=hex_lin("#5CE2FF") * 0.90)
            # Top beacon emitter cap + left arm scanner tip (disjoint UV slot [0.89..0.99, 0.32..0.50])
            bc = smoothstep(3.35, 3.39, oz)
            paint(bc, hex_lin("#7BEBFF"), h_d=0.06, r_v=0.10, em_c=hex_lin("#56DEFF") * 0.85)
            scan_tip = (ox < -0.90) & (oy > 0.74) & (oz > 1.40) & (oz < 1.68)
            paint(scan_tip.astype(np.float32), hex_lin("#4ED8F2"), h_d=0.04, r_v=0.16, em_c=hex_lin("#3AC4E8") * 0.65)
            # Chassis stencil ID on upper chest quadrant
            if np.any(valid & (u > 0.05) & (u < 0.65) & (v < 0.45)):
                tid = draw_text_mask(size, size, "SV-09", int(round(48 * sc)), int(round(178 * sc)), scale=max(1, int(round(4 * sc))))
                paint(tid * (oz > 1.78) * (oz < 2.15), hex_lin("#3A424D"), h_d=0.02)

        shaded = shade_surface(
            col, height, ao, world_n=wn,
            metallic=float(np.mean(metal[valid])) if np.any(valid) else 0.2,
            roughness=float(np.mean(rough[valid])) if np.any(valid) else 0.45,
            bump_strength=3.6, edge_wear=0.30 if name in ("prop_crate", "prop_wrench", "rig_service_droid") else 0.14,
            grime_rgb=hex_lin("#252320"), grime_mask=(1.0 - ao) * (0.45 if name == "prop_crate" else 0.22),
            valid=valid,
        )
        shaded = clamp01(shaded + emissive * 0.65)
        out_rgb[valid] = shaded[valid]
        out_valid |= valid

    # Fill unused gutter pixels cleanly with median valid color & dilate seams.
    if np.any(out_valid):
        med = np.median(out_rgb[out_valid], axis=0)
        out_rgb[~out_valid] = med
        out_rgb = dilate_rgb_bleed(out_rgb, out_valid, iters=5)
    rgba = np.ones((size, size, 4), dtype=np.float32)
    rgba[:, :, :3] = out_rgb
    return rgba

# ------------------------------------------------------------------ Assembly Helpers

def piece_xform(joint_world, connect_local, rot_x_deg=90.0, rot_y_deg=0.0, rot_z_deg=0.0, scale=DEFAULT_HUMAN_SCALE):
    rot = Euler((math.radians(rot_x_deg), math.radians(rot_y_deg), math.radians(rot_z_deg)), "XYZ").to_matrix().to_4x4()
    rs = rot @ Matrix.Scale(scale, 4)
    return Matrix.Translation(Vector(joint_world) - (rs @ Vector(connect_local))) @ rs


def uv_bbox(obj):
    uvl = obj.data.uv_layers.get("UVBake")
    if not uvl or len(uvl.data) == 0:
        return None
    pts = np.array([tuple(d.uv) for d in uvl.data], dtype=np.float32)
    return (float(pts[:, 0].min()), float(pts[:, 0].max()), float(pts[:, 1].min()), float(pts[:, 1].max()))


def same_uv_island(a, b, tol=0.01):
    ba, bb = uv_bbox(a), uv_bbox(b)
    if ba is None or bb is None:
        return False
    return max(abs(x - y) for x, y in zip(ba, bb)) < tol


def assemble_organic_species(bodies_dir, sp, origin_x, hero_col, bare_col, extra_col):
    u_shift = SKIN_FAMILY_OF[sp] * 0.25
    s = DEFAULT_HUMAN_SCALE

    def conn_of(fname):
        objs = read_3dsn(os.path.join(bodies_dir, fname))
        return tuple(_group_anchor(objs[0]["groups"], "ConnectPt")) if objs else (0.0, 0.0, 0.0)

    def arm_mat(joint, conn, deg_y):
        rot = Euler((math.radians(-90.0), math.radians(deg_y), math.radians(180.0)), "XYZ").to_matrix().to_4x4()
        rs = rot @ Matrix.Scale(s, 4)
        return Matrix.Translation(joint - rs @ Vector(conn)) @ rs

    hip_z = 3.05
    waist = Vector((origin_x, 0.0, hip_z))
    shoulder_z = hip_z + 1.48 * s
    shoulder_x = 0.72 * s
    hip_x = 0.34 * s
    neck_base = Vector((origin_x, 0.0, hip_z + 1.62 * s))
    head_pos = Vector((origin_x, 0.0, hip_z + 2.28 * s))

    placements = {
        "torso_upper": (waist + Vector((0, 0, 0.22 * s)), 90.0, 0.0, 180.0),
        "torso_lower": (waist + Vector((0, 0, -0.78 * s)), 90.0, 0.0, 180.0),
        "leg_left": (Vector((origin_x - hip_x, 0.0, hip_z)), -90.0, 0.0, 180.0),
        "leg_right": (Vector((origin_x + hip_x, 0.0, hip_z)), -90.0, 0.0, 180.0),
        "foot_left": (Vector((origin_x - hip_x, 0.0, hip_z - 3.00 * s)), 0.0, 0.0, 180.0),
        "foot_right": (Vector((origin_x + hip_x, 0.0, hip_z - 3.00 * s)), 0.0, 0.0, 180.0),
        "neck": (neck_base, 90.0, 0.0, 180.0),
        "head": (head_pos, 0.0, 0.0, 180.0),
    }

    hero_objs, bare_objs, extra_objs = [], [], []
    hero_names = set()
    for suffix, role in ORGANIC_CLOTHED_HERO:
        fname = f"{sp}{suffix}.3dsN"
        fpath = os.path.join(bodies_dir, fname)
        if not os.path.exists(fpath):
            continue
        hero_names.add(fname)
        c = conn_of(fname)
        if role == "arm_left":
            xf = arm_mat(Vector((origin_x - shoulder_x, 0.0, shoulder_z)), c, -9.0)
        elif role == "arm_right":
            xf = arm_mat(Vector((origin_x + shoulder_x, 0.0, shoulder_z)), c, 9.0)
        elif role == "torso_lower":
            xf = piece_xform(waist + Vector((0, 0, -0.78 * s)), c, 90.0, 0.0, 180.0, s * 0.995)
        else:
            j, rx, ry, rz = placements[role]
            xf = piece_xform(j, c, rx, ry, rz, s)
        obj, _ = build_3dsn_object(f"sp{sp}_{suffix}", fpath, hero_col, u_shift=u_shift, xform=xf, local_mode=role)
        obj["bake_hero"] = True
        obj["species"] = sp
        hero_objs.append(obj)

    # Skip mirrored Right hero pieces ONLY if their UV bbox actually overlaps the Left twin.
    left_map = {o["piece_role"]: o for o in hero_objs if "Left" in o.name}
    for o in hero_objs:
        if o["piece_role"] == "leg_right" and "leg_left" in left_map and same_uv_island(o, left_map["leg_left"]):
            o["bake_hero"] = False
        if o["piece_role"] == "arm_right" and "arm_left" in left_map and same_uv_island(o, left_map["arm_left"]):
            o["bake_hero"] = False

    for suffix, role in ORGANIC_BARE_HERO:
        fname = f"{sp}{suffix}.3dsN"
        fpath = os.path.join(bodies_dir, fname)
        if not os.path.exists(fpath):
            continue
        hero_names.add(fname)
        c = conn_of(fname)
        if role == "hand_left":
            xf = arm_mat(Vector((origin_x - shoulder_x - 0.36 * s, 0.0, shoulder_z - 2.34 * s)), c, -9.0)
        elif role == "hand_right":
            xf = arm_mat(Vector((origin_x + shoulder_x + 0.36 * s, 0.0, shoulder_z - 2.34 * s)), c, 9.0)
        else:
            j, rx, ry, rz = placements[role]
            xf = piece_xform(j, c, rx, ry, rz, s)
        obj, _ = build_3dsn_object(f"sp{sp}_{suffix}", fpath, bare_col, u_shift=u_shift, xform=xf, local_mode=role)
        obj["species"] = sp
        bare_objs.append(obj)

    # Attach facial preview parts (Eye/Ear/Nose/Mouth) strictly for crisp preview renders & .blend view!
    skull_conn = conn_of(f"{sp}Skull.3dsN")
    for fpart in FACE_PREVIEW_PARTS.get(sp, []):
        fp = os.path.join(bodies_dir, f"{sp}{fpart}.3dsN")
        if not os.path.exists(fp):
            continue
        xf = piece_xform(head_pos, skull_conn, 0.0, 0.0, 180.0, s)
        res = build_3dsn_object(f"face_sp{sp}_{fpart}", fp, bare_col, u_shift=u_shift, xform=xf, local_mode="head")
        if res:
            res[0]["species"] = sp
            res[0]["preview_only"] = True
            bare_objs.append(res[0])

    # Alternate torso/arm/leg variants spaced apart so Cycles AO never cross-occludes.
    var_idx = 0
    for fpath in sorted(glob.glob(os.path.join(bodies_dir, f"{sp}*.3dsN"))):
        fname = os.path.basename(fpath)
        if fname in hero_names:
            continue
        stem = fname[:-5]
        if any(k in stem for k in BARE_KEYWORDS):
            continue
        role = "arm_variant" if ("ArmLeft" in stem or "ArmRight" in stem) else ("leg_variant" if ("LegLeft" in stem or "LegRight" in stem) else "torso_variant")
        c = conn_of(fname)
        xf = piece_xform(Vector(((var_idx % 8) * 4.5 + origin_x, 14.0 + (var_idx // 8) * 4.5, hip_z)), c, 90.0, 0.0, 180.0, s)
        var_idx += 1
        res = build_3dsn_object(f"var_sp{sp}_{stem}", fpath, extra_col, u_shift=u_shift, xform=xf, local_mode=role)
        if res:
            res[0]["species"] = sp
            res[0].hide_render = True
            res[0].hide_viewport = True
            extra_objs.append(res[0])

    return hero_objs, bare_objs, extra_objs


# ------------------------------------------------------------------ Preview Materials & Studio Render

def load_packed_image(name, path, colorspace="sRGB"):
    old = bpy.data.images.get(name)
    if old:
        bpy.data.images.remove(old)
    img = bpy.data.images.load(path, check_existing=False)
    img.name = name
    img.colorspace_settings.name = colorspace
    img.pack()
    return img


def make_preview_mat(name, img=None, uv_name="UVMap", base_rgb=(180, 160, 140), roughness=0.62, metallic=0.0, alpha_over_rgb=None):
    mat = bpy.data.materials.new(name)
    _set_use_nodes(mat)
    nt = mat.node_tree
    nt.nodes.clear()
    out = nt.nodes.new("ShaderNodeOutputMaterial")
    bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
    bsdf.inputs["Roughness"].default_value = roughness
    bsdf.inputs["Metallic"].default_value = metallic
    if img is not None:
        uv = nt.nodes.new("ShaderNodeUVMap")
        uv.uv_map = uv_name
        tex = nt.nodes.new("ShaderNodeTexImage")
        tex.image = img
        nt.links.new(uv.outputs["UV"], tex.inputs["Vector"])
        if alpha_over_rgb is not None:
            mix = nt.nodes.new("ShaderNodeMix")
            mix.data_type = "RGBA"
            mix.inputs["A"].default_value = (*hex_lin(alpha_over_rgb), 1.0)
            nt.links.new(tex.outputs["Alpha"], mix.inputs["Factor"])
            nt.links.new(tex.outputs["Color"], mix.inputs["B"])
            nt.links.new(mix.outputs["Result"], bsdf.inputs["Base Color"])
        else:
            nt.links.new(tex.outputs["Color"], bsdf.inputs["Base Color"])
    else:
        bsdf.inputs["Base Color"].default_value = (*hex_lin(base_rgb), 1.0) if isinstance(base_rgb, str) else (*(c / 255.0 for c in base_rgb), 1.0)
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])
    return mat


def render_turnaround(scene, objs, out_path, cams, width=2100, height=760, samples=24, lens=52.0):
    bpy.context.view_layer.update()
    world = bpy.data.worlds.new("StudioWorld")
    scene.world = world
    _set_use_nodes(world)
    bg = world.node_tree.nodes.get("Background")
    if bg:
        bg.inputs["Color"].default_value = (0.048, 0.056, 0.072, 1.0)
        bg.inputs["Strength"].default_value = 0.90

    mins = Vector((1e9, 1e9, 1e9))
    maxs = Vector((-1e9, -1e9, -1e9))
    for o in objs:
        if o.hide_render:
            continue
        for c in o.bound_box:
            wc = o.matrix_world @ Vector(c)
            mins.x = min(mins.x, wc.x); mins.y = min(mins.y, wc.y); mins.z = min(mins.z, wc.z)
            maxs.x = max(maxs.x, wc.x); maxs.y = max(maxs.y, wc.y); maxs.z = max(maxs.z, wc.z)
    center = (mins + maxs) * 0.5
    span = maxs - mins

    lcol = bpy.data.collections.new("_StudioLights")
    scene.collection.children.link(lcol)
    for lname, off, energy, sz, tint in [
        ("Key", (span.x * 0.55 + 4.5, -span.x * 0.65 - 5.5, span.z * 0.8 + 4.0), 460.0, 5.5, (1.0, 0.96, 0.91)),
        ("Fill", (-span.x * 0.6 - 4.5, -span.x * 0.5 - 4.5, span.z * 0.35 + 2.0), 230.0, 6.5, (0.84, 0.91, 1.0)),
        ("Rim", (0.0, span.x * 0.5 + 5.5, span.z * 0.9 + 3.0), 340.0, 6.0, (0.90, 0.95, 1.0)),
    ]:
        ld = bpy.data.lights.new(lname, type="AREA")
        ld.energy = energy * max(1.0, (max(span.x, span.z) / 5.0) ** 1.4)
        ld.size = sz
        ld.color = tint
        lo = bpy.data.objects.new(lname, ld)
        lo.location = center + Vector(off)
        lo.rotation_euler = (center - lo.location).to_track_quat("-Z", "Y").to_euler()
        lcol.objects.link(lo)

    cam_d = bpy.data.cameras.new("_Cam")
    cam_d.lens = lens
    cam_o = bpy.data.objects.new("_Cam", cam_d)
    scene.collection.objects.link(cam_o)
    scene.camera = cam_o

    panel_w = width // len(cams)
    scene.cycles.samples = samples
    scene.render.resolution_x = panel_w
    scene.render.resolution_y = height
    aspect = panel_w / max(1.0, float(height))
    hfov_h = math.atan(math.tan(cam_d.angle * 0.5))
    vfov_h = math.atan(math.tan(hfov_h) / max(0.1, aspect))

    tiles = []
    tmp = out_path + ".panel.png"
    for _lbl, az_d, el_d, mul in cams:
        az, el = math.radians(az_d), math.radians(el_d)
        pw = abs(math.cos(az)) * span.x + abs(math.sin(az)) * span.y
        ph = span.z * abs(math.cos(el)) + (abs(math.sin(az)) * span.x + abs(math.cos(az)) * span.y) * abs(math.sin(el))
        dist = max((pw * 0.56) / max(0.1, math.tan(hfov_h)), (ph * 0.58) / max(0.1, math.tan(vfov_h)), 2.2) * mul
        pos = center + Vector((math.sin(az) * math.cos(el) * dist, -math.cos(az) * math.cos(el) * dist, math.sin(el) * dist))
        cam_o.location = pos
        cam_o.rotation_euler = (center - pos).to_track_quat("-Z", "Y").to_euler()
        scene.render.filepath = tmp
        bpy.ops.render.render(write_still=True)
        img = bpy.data.images.load(tmp, check_existing=False)
        px = np.empty(panel_w * height * 4, dtype=np.float32)
        img.pixels.foreach_get(px)
        tiles.append(px.reshape((height, panel_w, 4)))
        bpy.data.images.remove(img)
    if os.path.exists(tmp):
        os.remove(tmp)
    strip = np.concatenate(tiles, axis=1)
    for i in range(1, len(tiles)):
        x = i * panel_w
        strip[:, max(0, x - 1):min(strip.shape[1], x + 1), :3] = 0.20
        strip[:, max(0, x - 1):min(strip.shape[1], x + 1), 3] = 1.0
    save_png(out_path, strip, srgb_rgb=False)
    bpy.data.objects.remove(cam_o, do_unlink=True)
    bpy.data.cameras.remove(cam_d, do_unlink=True)
    for o in list(lcol.objects):
        bpy.data.objects.remove(o, do_unlink=True)
    bpy.data.collections.remove(lcol)
    print(f"  [PREVIEW] saved {out_path} ({strip.shape[1]}x{strip.shape[0]})")


def run_organic(args):
    print("\n=== JOB 1: Organic Outfits (2x supersampled Cycles geometry + PBR look-dev) ===")
    clear_scene()
    scene = bpy.context.scene
    setup_cycles(scene, args.samples)

    hero_col = bpy.data.collections.new("ClothedHero")
    bare_col = bpy.data.collections.new("BareSkin")
    extra_col = bpy.data.collections.new("ExtraVariants")
    scene.collection.children.link(hero_col)
    scene.collection.children.link(bare_col)
    scene.collection.children.link(extra_col)

    all_hero, all_bare, all_extra = [], [], []
    order = [2, 0, 1, 3, 7, 5, 6, 4]
    for idx, sp in enumerate(order):
        h, b, e = assemble_organic_species(args.bodies_dir, sp, (idx - 3.5) * 3.1, hero_col, bare_col, extra_col)
        all_hero.extend(h); all_bare.extend(b); all_extra.extend(e)

    bare_geom = [o for o in all_bare if not o.get("preview_only", False)]
    bare_excl_2k = rasterize_uv_exclusion_mask(bare_geom, 2048)
    bare_excl_1k = downsample_box_rgba(np.repeat(bare_excl_2k[:, :, None].astype(np.float32), 4, axis=2), 2)[:, :, 0] > 0.1
    bare_excl_512 = downsample_box_rgba(np.repeat(bare_excl_1k[:, :, None].astype(np.float32), 4, axis=2), 2)[:, :, 0] > 0.1
    print(f"  Bare-skin exclusion mask: 1024={bare_excl_1k.mean()*100:.2f}%, 512={bare_excl_512.mean()*100:.2f}%")

    bake_hero = [o for o in all_hero if o.get("bake_hero", True)]
    extra_boxes = {o.name: uv_bbox(o) for o in all_extra}
    bake_extra = []
    for o in all_extra:
        if "Right" in o.name:
            tw = o.name.replace("Right", "Left")
            br, bl = extra_boxes.get(o.name), extra_boxes.get(tw)
            if br and bl and max(abs(a - b) for a, b in zip(br, bl)) < 0.01:
                continue
        bake_extra.append(o)

    print(f"  Baking 2048x2048 geometry maps: {len(bake_hero)} hero + {len(bake_extra)} variant pieces...")
    g_hero = bake_geometry_maps(bake_hero, 2048, margin=6, ao_dist=0.45, ao_samples=max(12, args.samples))
    g_extra = bake_geometry_maps(bake_extra, 2048, margin=5, ao_dist=0.45, ao_samples=8)
    for o in all_extra:
        o.hide_viewport = True
        o.hide_render = True

    # Composite hero over extra (strictly excluding bare-skin UV islands).
    a_ok = g_hero["valid"] & (~bare_excl_2k)
    b_ok = g_extra["valid"] & (~a_ok) & (~bare_excl_2k)
    g_comp = {
        "coord": np.where(a_ok[:, :, None], g_hero["coord"], np.where(b_ok[:, :, None], g_extra["coord"], 0.0)),
        "wn": np.where(a_ok[:, :, None], g_hero["wn"], np.where(b_ok[:, :, None], g_extra["wn"], np.array([0, 0, 1], dtype=np.float32))),
        "ao": np.where(a_ok, g_hero["ao"], np.where(b_ok, g_extra["ao"], 1.0)),
        "role": np.where(a_ok, g_hero["role"], np.where(b_ok, g_extra["role"], 0)),
        "valid": a_ok | b_ok,
    }

    def verify_ref(name, rgba_2k, ref_tex_dir, family_col):
        if not ref_tex_dir:
            return
        ref_path = os.path.join(ref_tex_dir, f"{FAMILY_NAMES[family_col]}Clothes.png")
        if not os.path.exists(ref_path):
            return
        img = bpy.data.images.load(ref_path, check_existing=False)
        rw, rh = img.size
        px = np.empty(rw * rh * 4, dtype=np.float32)
        img.pixels.foreach_get(px)
        ref_a = px.reshape((rh, rw, 4))[:, :, 3] > 0.1
        bpy.data.images.remove(img)
        sz = rgba_2k.shape[0]
        if rw == sz and rh == sz:
            ref_s = ref_a
        else:
            yi = (np.arange(sz) * rh // sz)
            xi = (np.arange(sz) * rw // sz)
            ref_s = ref_a[np.ix_(yi, xi)]
        our_a = rgba_2k[:, :, 3] > 0.1
        cw = sz // 4
        rb, ob = ref_s[:, :cw], our_a[:, family_col * cw:(family_col + 1) * cw]
        print(f"  [UV-VERIFY] {name} col {family_col} ({FAMILY_NAMES[family_col]}): ref_cov={(rb & ob).sum()/max(1, rb.sum())*100:.1f}%, our_opaque={ob.mean()*100:.1f}%")

    saved = {}
    for idx_s, style in enumerate(("civilian", "uniform", "workwear")):
        print(f"  Synthesizing high-fidelity outfit_{style} (2048 albedo + 1024 mask)...")
        rgba_2k, m_2k = synthesize_organic(style, g_comp, seed_off=idx_s * 17)
        rgba_2k[bare_excl_2k] = 0.0
        op = rgba_2k[:, :, 3] > 0.1
        rgba_2k[:, :, :3] = np.where(op[:, :, None], dilate_rgb_bleed(rgba_2k[:, :, :3], op, iters=3), 0.0)
        rgba_2k[:, :, 3] = np.where(op, 1.0, 0.0)

        alb_path = os.path.join(args.out_dir, f"outfit_{style}.png")
        save_png(alb_path, rgba_2k, srgb_rgb=True)
        for col_i in range(4):
            verify_ref(f"outfit_{style}", rgba_2k, args.ref_tex_dir, family_col=col_i)

        m_1k = downsample_premult_rgba(m_2k, 2)
        alb_a_1k = downsample_box_rgba(rgba_2k, 2)[:, :, 3] > 0.25
        m_1k[:, :, 3] = np.where(alb_a_1k & (~bare_excl_1k), 1.0, 0.0)
        m_1k = quantize_mask_strict(m_1k)
        save_png(os.path.join(args.out_dir, f"outfit_{style}_mask.png"), m_1k, srgb_rgb=False)
        saved[style] = alb_path

    # Dress characters for preview & editable .blend workspace.
    skin_hex = {
        2: "#C9A186", 7: "#70965A",
        0: "#8E6346", 5: "#A85942",
        1: "#5C8A54", 6: "#54829C",
        3: "#C4B9A8", 4: "#826650",
    }
    for o in all_bare:
        o.data.materials.clear()
        o.data.materials.append(make_preview_mat(f"Skin_{o['species']}", base_rgb=skin_hex[o["species"]], roughness=0.58))
    baked_img = {s: load_packed_image(f"outfit_{s}.png", saved[s], "sRGB") for s in ("civilian", "uniform", "workwear")}
    style_map = {2: "civilian", 0: "uniform", 1: "workwear", 3: "civilian", 7: "workwear", 5: "civilian", 6: "uniform", 4: "workwear"}
    for o in all_hero:
        sp = o["species"]
        st = style_map[sp]
        o.data.materials.clear()
        o.data.materials.append(make_preview_mat(f"Baked_{st}_sp{sp}", img=baked_img[st], uv_name="UVBake", roughness=0.72, alpha_over_rgb=skin_hex[sp]))

    if args.preview_dir:
        os.makedirs(args.preview_dir, exist_ok=True)
        front = [o for o in all_hero + all_bare if o["species"] in (2, 0, 1, 3)]
        for o in all_hero + all_bare:
            o.hide_render = o["species"] not in (2, 0, 1, 3)
        render_turnaround(
            scene, front, os.path.join(args.preview_dir, "outfits_organic_preview.png"),
            [("Front", 0, 6, 1.04), ("3/4", 32, 10, 1.06), ("Back", 180, 6, 1.04)],
            width=3240, height=1200, samples=args.preview_samples,
        )
        for o in all_hero + all_bare:
            o.hide_render = False

    if args.blend_dir:
        os.makedirs(args.blend_dir, exist_ok=True)
        bp = os.path.join(args.blend_dir, "outfits_organic.blend")
        bpy.ops.wm.save_as_mainfile(filepath=bp)
        print(f"  [BLEND] saved {bp}")


def run_props(args):
    print("\n=== JOB 2: Props & Service Droid (Cycles geometry + high-fidelity PBR look-dev) ===")
    clear_scene()
    scene = bpy.context.scene
    setup_cycles(scene, args.samples)

    col = bpy.data.collections.new("PropsAndDroid")
    scene.collection.children.link(col)

    specs = [
        ("prop_datapad", (-4.4, 0.0, 1.40), (74, 0, 0), 2.2),
        ("prop_mug", (-2.6, 0.0, 1.05), (16, 0, 22), 3.5),
        ("prop_wrench", (-1.05, 0.0, 1.42), (90, 0, 0), 2.2),
        ("prop_crate", (0.75, 0.0, 0.85), (0, 0, 0), 1.45),
        ("rig_service_droid", (3.25, 0.0, 0.0), (0, 0, 180), 1.0),
    ]

    def subset_obj(mesh_src, poly_ids, tag):
        sub_m = mesh_src.copy()
        bm = bmesh.new()
        bm.from_mesh(sub_m)
        bm.faces.ensure_lookup_table()
        keep = set(poly_ids)
        bmesh.ops.delete(bm, geom=[f for f in bm.faces if f.index not in keep], context="FACES")
        bm.to_mesh(sub_m)
        bm.free()
        o = bpy.data.objects.new(tag, sub_m)
        col.objects.link(o)
        return o

    imported = []
    for name, d_loc, d_rot, d_sc in specs:
        obj = import_osmm_object(name, os.path.join(args.out_dir, f"{name}.osmm"), col)
        mesh = obj.data
        pts = np.array([tuple(v.co) for v in mesh.vertices], dtype=np.float32)
        pmin, pmax = pts.min(axis=0), pts.max(axis=0)
        all_ids = list(range(len(mesh.polygons)))

        if name == "prop_datapad":
            groups = [
                ([i for i, p in enumerate(mesh.polygons) if not (p.center.z > 0.032 and p.normal.z > 0.5)], 10),
                ([i for i, p in enumerate(mesh.polygons) if (p.center.z > 0.032 and p.normal.z > 0.5)], 8),
            ]
        elif name == "prop_crate":
            groups = [
                ([i for i, p in enumerate(mesh.polygons) if abs(p.normal.z) >= 0.5], 10),
                ([i for i, p in enumerate(mesh.polygons) if abs(p.normal.z) < 0.5], 8),
            ]
        elif name == "prop_mug":
            bot = [i for i, p in enumerate(mesh.polygons) if p.normal.z < -0.9 and p.center.z < -0.15]
            groups = [(bot, 6), ([i for i in all_ids if i not in set(bot)], 10)]
        elif name == "rig_service_droid":
            # Layer caps/undersides -> main chassis/skirt/arm walls -> flat front visor & chest box faces ONLY!
            cap_ids = [i for i, p in enumerate(mesh.polygons) if (abs(p.normal.z) > 0.85 and p.center.z < 3.30) or (abs(p.center.x) > 0.88 and p.center.y > 0.78)]
            hero_f = [i for i, p in enumerate(mesh.polygons) if abs(p.center.x) < 0.28 and p.normal.y > 0.95 and ((p.center.y > 0.50 and 2.58 < p.center.z < 2.78) or (p.center.y > 0.74 and 1.35 < p.center.z < 1.81))]
            s_c, s_h = set(caps := cap_ids), set(hero_f)
            groups = [(caps, 6), ([i for i in all_ids if i not in s_c and i not in s_h], 10), (hero_f, 8)]
        else:
            groups = [(all_ids, 10)]

        layers_geom = []
        for gi, (pids, mpx) in enumerate(groups):
            if not pids:
                continue
            so = subset_obj(mesh, pids, f"_sub_{name}_{gi}")
            gm = bake_geometry_maps([so], 1024, margin=mpx, ao_dist=0.28 if name != "rig_service_droid" else 0.55,
                                    ao_samples=max(12, args.samples), is_prop=True, pmin=pmin, pmax=pmax)
            layers_geom.append(gm)
            sm = so.data
            bpy.data.objects.remove(so, do_unlink=True)
            bpy.data.meshes.remove(sm, do_unlink=True)

        print(f"  Synthesizing high-fidelity {name}.png (1024x1024)...")
        rgba = synthesize_prop(name, layers_geom, size=1024)
        out_png = os.path.join(args.out_dir, f"{name}.png")
        save_png(out_png, rgba, srgb_rgb=True)

        packed = load_packed_image(f"{name}.png", out_png, "sRGB")
        pm = make_preview_mat(f"Baked_{name}", img=packed, uv_name="UVMap",
                              roughness=0.28 if name in ("prop_mug", "prop_wrench") else (0.36 if name == "rig_service_droid" else 0.46),
                              metallic=0.78 if name == "prop_wrench" else (0.32 if name == "rig_service_droid" else 0.22))
        obj.data.materials.clear()
        obj.data.materials.append(pm)
        obj.location = Vector(d_loc)
        obj.rotation_euler = Euler(tuple(math.radians(a) for a in d_rot), "XYZ")
        obj.scale = Vector((d_sc, d_sc, d_sc))
        imported.append(obj)

    if args.preview_dir:
        os.makedirs(args.preview_dir, exist_ok=True)
        render_turnaround(
            scene, imported, os.path.join(args.preview_dir, "props_droid_preview.png"),
            [("Front", 0, 12, 1.02), ("3/4", 32, 16, 1.05), ("Back", 180, 12, 1.02)],
            width=3240, height=1200, samples=args.preview_samples,
        )

    if args.blend_dir:
        os.makedirs(args.blend_dir, exist_ok=True)
        bp = os.path.join(args.blend_dir, "props_and_droid.blend")
        bpy.ops.wm.save_as_mainfile(filepath=bp)
        print(f"  [BLEND] saved {bp}")


def main():
    args = parse_args()
    os.makedirs(args.out_dir, exist_ok=True)
    if args.only in ("all", "organic"):
        run_organic(args)
    if args.only in ("all", "props"):
        run_props(args)
    print("\nDONE baking high-fidelity NPC assets.")


if __name__ == "__main__":
    main()
