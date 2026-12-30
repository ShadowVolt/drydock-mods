// SPDX-License-Identifier: MIT
// Tests for tools/osm-sdk.mjs CLI, all 9 starter templates, CI workflow copy, and validation rejections.
import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import test from 'node:test';
import { fileURLToPath } from 'node:url';
import {
  TEMPLATE_DEFAULTS,
  initTemplate,
  packMod,
  validateMod,
} from '../tools/osm-sdk.mjs';

const HERE = path.dirname(fileURLToPath(import.meta.url));
const REPO_ROOT = path.resolve(HERE, '..');
const SDK_CLI = path.join(REPO_ROOT, 'tools', 'osm-sdk.mjs');

const ALL_TEMPLATES = Object.keys(TEMPLATE_DEFAULTS);
const CODE_TEMPLATES = ALL_TEMPLATES.filter((t) => TEMPLATE_DEFAULTS[t].kind === 'mod');
const ASSET_TEMPLATES = ALL_TEMPLATES.filter((t) => TEMPLATE_DEFAULTS[t].kind === 'assets');

function withTempDir(fn) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'osm-sdk-test-'));
  try {
    return fn(dir);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
}

function listZipEntryNames(zipBuf) {
  const names = [];
  let eocdOffset = -1;
  for (let i = zipBuf.length - 22; i >= 0; i--) {
    if (zipBuf.readUInt32LE(i) === 0x06054b50) {
      eocdOffset = i;
      break;
    }
  }
  assert.ok(eocdOffset >= 0, 'ZIP EOCD record found');
  const count = zipBuf.readUInt16LE(eocdOffset + 10);
  let ptr = zipBuf.readUInt32LE(eocdOffset + 16);
  for (let i = 0; i < count; i++) {
    assert.equal(zipBuf.readUInt32LE(ptr), 0x02014b50, 'central directory header signature');
    const nameLen = zipBuf.readUInt16LE(ptr + 28);
    const extraLen = zipBuf.readUInt16LE(ptr + 30);
    const commentLen = zipBuf.readUInt16LE(ptr + 32);
    names.push(zipBuf.subarray(ptr + 46, ptr + 46 + nameLen).toString('utf8'));
    ptr += 46 + nameLen + extraLen + commentLen;
  }
  return names;
}

test('has all 9 starter templates registered', () => {
  assert.deepEqual([...ALL_TEMPLATES].sort(), [
    'custom-object',
    'display-pack',
    'display-panel',
    'hologram',
    'klaxon-pack',
    'mixin',
    'model-pack',
    'ship-fx-audio',
    'voice-pack',
  ]);
});

for (const template of ALL_TEMPLATES) {
  test(`init + validate + deterministic pack succeeds for template "${template}"`, () => {
    withTempDir((tmp) => {
      const target = path.join(tmp, template);
      const initRes = initTemplate(template, target);
      const check = validateMod(target);
      assert.equal(check.ok, true, `${template} validation errors: ${check.errors.join('; ')}`);

      // CI workflow copy rules.
      const ciPath = path.join(target, '.github', 'workflows', 'build-mod.yml');
      if (CODE_TEMPLATES.includes(template)) {
        assert.ok(fs.existsSync(ciPath), `expected CI workflow in ${template}`);
        const ciText = fs.readFileSync(ciPath, 'utf8');
        assert.match(ciText, /osm-sdk\.mjs/);
        assert.match(ciText, /mingw-w64/);
        assert.match(ciText, /wasi-sdk/);
      } else {
        assert.equal(fs.existsSync(ciPath), false, `asset pack ${template} should not get CI workflow`);
      }

      // Pack twice and verify byte-for-byte determinism, SHA-256, POSIX paths, and catalog snippet.
      const zip1 = path.join(tmp, 'out1.zip');
      const zip2 = path.join(tmp, 'out2.zip');
      const p1 = packMod(target, { outPath: zip1 });
      const p2 = packMod(target, { outPath: zip2 });
      assert.equal(p1.ok, true, `pack errors: ${p1.errors.join('; ')}`);
      assert.equal(p2.ok, true);

      const b1 = fs.readFileSync(zip1);
      const b2 = fs.readFileSync(zip2);
      assert.ok(b1.equals(b2), 'packed zips must be deterministic');
      const expectedHash = createHash('sha256').update(b1).digest('hex');
      assert.equal(p1.sha256, expectedHash);
      assert.equal(p1.catalog.id, initRes.id);
      assert.equal(p1.catalog.sha256, expectedHash);

      const entries = listZipEntryNames(b1);
      assert.ok(entries.includes(`${initRes.id}/mod.json`), 'zip contains <id>/mod.json');
      for (const name of entries) {
        assert.ok(!name.includes('\\'), `zip entry "${name}" must use POSIX separators`);
        assert.ok(!name.includes('.github'), `zip entry "${name}" must exclude .github`);
      }

      // Asset packs must already have complete SHA-256 files map.
      if (ASSET_TEMPLATES.includes(template)) {
        const strictCheck = validateMod(target, { strict: true });
        assert.equal(strictCheck.ok, true, `${template} strict validation errors: ${strictCheck.errors.join('; ')}`);
      }
    });
  });
}

test('custom-object template uses #osm1-x-myfx-steam and substitutes custom --id cleanly', () => {
  withTempDir((tmp) => {
    const defDir = path.join(tmp, 'default');
    initTemplate('custom-object', defDir);
    const defManifest = JSON.parse(fs.readFileSync(path.join(defDir, 'mod.json'), 'utf8'));
    const defObj = defManifest.objects[0];
    assert.equal(defObj.icon, 'flame');
    assert.equal(defObj.gizmo.kind, 'cone');
    assert.equal(defObj.tag.prefix, '#osm1-x-myfx-steam');
    assert.ok(defObj.params.some((p) => p.id === 'reach'));
    assert.ok(defObj.params.some((p) => p.id === 'trigger'));
    const defCpp = fs.readFileSync(path.join(defDir, 'myfx.cpp'), 'utf8');
    assert.match(defCpp, /osm_parts_tagged/);
    assert.match(defCpp, /osm_particles_emit/);
    assert.match(defCpp, /#osm1-x-myfx-steam/);

    const customDir = path.join(tmp, 'custom');
    initTemplate('custom-object', customDir, { id: 'jet-fx', name: 'Jet FX' });
    const customManifest = JSON.parse(fs.readFileSync(path.join(customDir, 'mod.json'), 'utf8'));
    assert.equal(customManifest.objects[0].tag.prefix, '#osm1-x-jet-fx-steam');
    const customCpp = fs.readFileSync(path.join(customDir, 'jet-fx.cpp'), 'utf8');
    assert.match(customCpp, /#osm1-x-jet-fx-steam/);
    assert.equal(validateMod(customDir).ok, true);
  });
});

test('validate rejects custom tag prefix #osm1-other-foo and wrong mod id', () => {
  withTempDir((tmp) => {
    const dir = path.join(tmp, 'mod');
    initTemplate('custom-object', dir);
    const manifestPath = path.join(dir, 'mod.json');
    const manifest = JSON.parse(fs.readFileSync(manifestPath, 'utf8'));

    // Missing -x-<mod.id>- altogether.
    manifest.objects[0].tag.prefix = '#osm1-other-foo';
    manifest.objects[0].tag.format = '#osm1-other-foo';
    fs.writeFileSync(manifestPath, JSON.stringify(manifest, null, 2));
    const r1 = validateMod(dir);
    assert.equal(r1.ok, false);
    assert.ok(r1.errors.some((e) => e.includes('#osm1-x-myfx-')));

    // Has -x- but belongs to another mod id.
    manifest.objects[0].tag.prefix = '#osm1-x-other-foo';
    manifest.objects[0].tag.format = '#osm1-x-other-foo';
    fs.writeFileSync(manifestPath, JSON.stringify(manifest, null, 2));
    const r2 = validateMod(dir);
    assert.equal(r2.ok, false);
    assert.ok(r2.errors.some((e) => e.includes('#osm1-x-myfx-')));
  });
});

test('validate rejects hyphenated model rig ID', () => {
  withTempDir((tmp) => {
    const dir = path.join(tmp, 'models');
    initTemplate('model-pack', dir);
    const modelsPath = path.join(dir, 'models.json');
    const models = JSON.parse(fs.readFileSync(modelsPath, 'utf8'));
    models.rigs[0].id = 'warp-core';
    fs.writeFileSync(modelsPath, JSON.stringify(models, null, 2));
    const res = validateMod(dir);
    assert.equal(res.ok, false);
    assert.ok(res.errors.some((e) => e.includes('warp-core')));
  });
});

test('validate rejects hyphenated display kind', () => {
  withTempDir((tmp) => {
    const dir = path.join(tmp, 'displays');
    initTemplate('display-pack', dir);
    const displaysPath = path.join(dir, 'displays.json');
    const displays = JSON.parse(fs.readFileSync(displaysPath, 'utf8'));
    displays.displays[0].kind = 'ops-panel';
    fs.writeFileSync(displaysPath, JSON.stringify(displays, null, 2));
    const res = validateMod(dir);
    assert.equal(res.ok, false);
    assert.ok(res.errors.some((e) => e.includes('ops-panel')));
  });
});

test('validate rejects reserved display-pack IDs (x, anim, light, model)', () => {
  for (const reserved of ['x', 'anim', 'light', 'model']) {
    withTempDir((tmp) => {
      const dir = path.join(tmp, reserved);
      initTemplate('display-pack', dir);
      const manifestPath = path.join(dir, 'mod.json');
      const manifest = JSON.parse(fs.readFileSync(manifestPath, 'utf8'));
      manifest.id = reserved;
      fs.writeFileSync(manifestPath, JSON.stringify(manifest, null, 2));
      const res = validateMod(dir);
      assert.equal(res.ok, false, `expected reserved id "${reserved}" to fail`);
      assert.ok(res.errors.some((e) => e.toLowerCase().includes('reserved') || e.includes(reserved)));
    });
  }
});

test('validate rejects tampered file SHA-256 and invalid mod.sig', () => {
  withTempDir((tmp) => {
    const dir = path.join(tmp, 'voice');
    initTemplate('voice-pack', dir);
    fs.writeFileSync(path.join(dir, 'sample_alert.wav'), Buffer.from('corrupted'));
    const r1 = validateMod(dir);
    assert.equal(r1.ok, false);
    assert.ok(r1.errors.some((e) => e.includes('SHA-256 mismatch')));

    initTemplate('klaxon-pack', path.join(tmp, 'klaxon'));
    fs.writeFileSync(path.join(tmp, 'klaxon', 'mod.sig'), 'not-a-valid-sig\n');
    const r2 = validateMod(path.join(tmp, 'klaxon'));
    assert.equal(r2.ok, false);
    assert.ok(r2.errors.some((e) => e.includes('mod.sig')));
  });
});

test('CLI validate exits 0 for valid mod and non-zero for invalid mod', () => {
  withTempDir((tmp) => {
    const dir = path.join(tmp, 'dp');
    execFileSync(process.execPath, [SDK_CLI, 'init', 'display-pack', dir], { stdio: 'pipe' });
    const out = execFileSync(process.execPath, [SDK_CLI, 'validate', dir], { encoding: 'utf8' });
    assert.match(out, /OK:/);

    const manifestPath = path.join(dir, 'mod.json');
    const manifest = JSON.parse(fs.readFileSync(manifestPath, 'utf8'));
    manifest.id = 'x';
    fs.writeFileSync(manifestPath, JSON.stringify(manifest, null, 2));
    assert.throws(() => {
      execFileSync(process.execPath, [SDK_CLI, 'validate', dir], { stdio: 'pipe' });
    });
  });
});
