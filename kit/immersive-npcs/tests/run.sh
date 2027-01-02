#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Host C++17 unit test runner for kit/immersive-npcs.
# Usage: bash kit/immersive-npcs/tests/run.sh [identity|nav|dialogue|routine|live|all]
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
mod_dir="$(dirname "$here")"
kit_dir="$(dirname "$mod_dir")"
root="$(dirname "$kit_dir")"

target="${1:-all}"
case "$target" in
  identity|nav|dialogue|routine|live|all) ;;
  *)
    echo "Usage: $0 [identity|nav|dialogue|routine|live|all]" >&2
    exit 2
    ;;
esac

# Prefer MINGW_BIN when provided (Windows MSYS2), otherwise g++ on PATH.
cxx=""
if [ -n "${MINGW_BIN:-}" ]; then
  if [ -x "$MINGW_BIN/g++.exe" ]; then
    cxx="$MINGW_BIN/g++.exe"
  elif [ -x "$MINGW_BIN/g++" ]; then
    cxx="$MINGW_BIN/g++"
  else
    echo "tests/run.sh: MINGW_BIN set to '$MINGW_BIN' but g++ not found there" >&2
    exit 1
  fi
  export PATH="$MINGW_BIN:$PATH"
elif command -v g++ >/dev/null 2>&1; then
  cxx="g++"
else
  echo "tests/run.sh: no g++ compiler found (set MINGW_BIN or install g++)" >&2
  exit 1
fi

tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

exe_ext=""
case "$(uname -s)" in
  MINGW*|MSYS*|CYGWIN*) exe_ext=".exe" ;;
esac

cxxflags=(-std=c++17 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off -fno-fast-math -I"$root/api" -I"$mod_dir/src")
ran=0

run_cpp_suite() {
  local name="$1"
  shift
  local bin="$tmp/${name}_test${exe_ext}"
  echo "[run.sh] building $name..."
  "$cxx" "${cxxflags[@]}" "$@" -o "$bin"
  echo "[run.sh] running $name..."
  "$bin"
  ran=$((ran + 1))
}

run_manifest_check() {
  if ! command -v node >/dev/null 2>&1; then
    echo "[run.sh] node not found; skipping mod.json validation" >&2
    return 1
  fi
  echo "[run.sh] validating mod.json and portable headers..."
  NODE_OPTIONS="" node --input-type=module - "$root" "$mod_dir" <<'EOF'
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { pathToFileURL } from 'node:url';

const [root, modDir] = process.argv.slice(2);
const { wrongIn } = await import(pathToFileURL(path.join(root, 'tools/manifest.mjs')).href);

const modJsonPath = path.join(modDir, 'mod.json');
assert.ok(fs.existsSync(modJsonPath), `Missing ${modJsonPath}`);
const raw = fs.readFileSync(modJsonPath, 'utf8');
const manifest = JSON.parse(raw);

// Strict schema & tools/manifest.mjs validation.
assert.deepEqual(wrongIn(manifest), [], `mod.json failed wrongIn: ${wrongIn(manifest).join('; ')}`);

// Identity & opt-in contract.
assert.equal(manifest.id, 'immersive-npcs');
assert.deepEqual(manifest.api, [1, 3]);
assert.equal(manifest.default_enabled, false);
assert.equal(manifest.kind ?? 'mod', 'mod');
assert.equal(manifest.native, 'immersivenpcs.dll');
assert.equal(manifest.native_linux, 'immersivenpcs.so');
assert.equal(manifest.preview, 'immersivenpcs.wasm');
assert.deepEqual(manifest.displays, []);
assert.deepEqual(manifest.mixins, []);

// Capabilities: exact required set, zero effects, zero mixins.
const expectedUses = ['ship', 'events', 'combat', 'contacts', 'actors', 'world', 'ui', 'storage', 'audio', 'packs', 'parts'];
assert.ok(!manifest.uses.includes('effects'), 'uses must not contain "effects"');
assert.ok(!manifest.uses.includes('mixins'), 'uses must not contain "mixins"');
for (const u of expectedUses) {
  assert.ok(manifest.uses.includes(u), `uses missing "${u}"`);
}
assert.equal(manifest.uses.length, expectedUses.length, `unexpected extra uses: ${manifest.uses.join(', ')}`);

// All 11 mod options.
const expectedOptions = {
  'density': { default: 'medium', values: ['low', 'medium', 'high', 'crowded'] },
  'ship-npcs': { default: 'on', values: ['on', 'off'] },
  'city-npcs': { default: 'on', values: ['on', 'off'] },
  'chatter': { default: 'normal', values: ['normal', 'sparse', 'quiet', 'off'] },
  'ambient-audio': { default: 'on', values: ['on', 'off'] },
  'shadows': { default: 'near', values: ['near', 'off'] },
  'interact-key': { default: 'auto-e', values: ['auto-e', 'b', 'k', 'l', 'f6'] },
  'server-city-walkers': { default: 'off', values: ['off', 'takeover', 'hide'] },
  'day-cycle': { default: '36m', values: ['24m', '36m', '60m', 'realtime'] },
  'night-crowd': { default: 'normal', values: ['off', 'low', 'normal', 'high'] },
  'ship-crew': { default: 'auto', values: ['auto', '0', '1', '2', '4', '8', '12', '16', '24', '32', '48', '64', '96', '120'] },
};
assert.equal(manifest.options.length, 11, 'expected exactly 11 options');
for (const [optId, spec] of Object.entries(expectedOptions)) {
  const opt = manifest.options.find((o) => o.id === optId);
  assert.ok(opt, `missing option "${optId}"`);
  assert.equal(opt.default, spec.default, `option "${optId}" default mismatch`);
  assert.deepEqual(opt.choices.map((c) => c.value), spec.values, `option "${optId}" choices mismatch`);
}

// Authoring markers: -seat, -work, -wp, -zone.
const customBase = '#osm1-x-immersive-npcs-';
assert.equal(Buffer.byteLength(customBase, 'utf8'), 23);

const maxRoomPrefix = 'R'.repeat(31) + ' ';
const maxParamToken = (p) => {
  switch (p.type) {
    case 'number':
    case 'range': {
      const scaledMin = Math.round(p.min * (p.scale ?? 1));
      const scaledMax = Math.round(p.max * (p.scale ?? 1));
      assert.ok(p.min >= 0 && p.default >= 0, `numeric param "${p.id}" must be non-negative`);
      const sMin = String(scaledMin);
      const sMax = String(scaledMax);
      return sMax.length >= sMin.length ? sMax : sMin;
    }
    case 'choice':
      return p.choices.map((c) => c.value).reduce((a, b) => (Buffer.byteLength(b, 'utf8') > Buffer.byteLength(a, 'utf8') ? b : a));
    case 'toggle':
      return p.on_token ?? '';
    case 'color':
      return 'ffffff';
    case 'axis':
      return 'z';
    case 'trigger':
      return 'always';
    case 'text':
      return 'x'.repeat(32);
    default:
      return '';
  }
};

const worstCaseGroupBytes = (item) => {
  const paramsById = new Map((item.params ?? []).map((p) => [p.id, p]));
  let expanded = item.tag.format.replace(/\[([^\[\]]+)\]/g, (_, inner) => inner);
  expanded = expanded.replace(/\{([a-z][a-z0-9_-]*)\}/g, (_, pid) => {
    const p = paramsById.get(pid);
    assert.ok(p, `format references unknown param "${pid}" in "${item.id}"`);
    return maxParamToken(p);
  });
  return Buffer.byteLength(maxRoomPrefix + expanded, 'utf8');
};

assert.ok(Array.isArray(manifest.objects) && manifest.objects.length === 5, 'expected 5 objects[] markers');
assert.ok(Array.isArray(manifest.behaviors) && manifest.behaviors.length >= 2, 'expected >= 2 behaviors[] markers');

const seenIds = new Set();
const objectPrefixes = new Set();
for (const obj of manifest.objects) {
  assert.ok(!seenIds.has(obj.id), `duplicate item id "${obj.id}"`);
  seenIds.add(obj.id);
  assert.equal(obj.runtime_hidden, true, `object "${obj.id}" must set runtime_hidden: true`);
  assert.equal(obj.tag.family, 'custom', `object "${obj.id}" must use custom tag family`);
  assert.ok(obj.tag.prefix.startsWith(customBase), `object "${obj.id}" prefix must start with ${customBase}`);
  assert.ok(obj.tag.format.startsWith(obj.tag.prefix), `object "${obj.id}" format must start with prefix`);
  objectPrefixes.add(obj.tag.prefix);
  const bytes = worstCaseGroupBytes(obj);
  assert.ok(bytes <= 127, `object "${obj.id}" worst-case group is ${bytes} bytes (> 127)`);
}
for (const suffix of ['seat', 'work', 'wp', 'zone', 'crew']) {
  const want = `${customBase}${suffix}`;
  assert.ok(objectPrefixes.has(want), `missing object marker with prefix ${want}`);
  const obj = manifest.objects.find((o) => o.tag.prefix === want);
  if (suffix === 'seat' || suffix === 'work') {
    const facing = (obj.params ?? []).find((p) => p.id === 'facing');
    assert.ok(facing, `marker ${want} must declare explicit facing param`);
    if (facing.type === 'number' || facing.type === 'range') {
      assert.ok(facing.min >= 0 && facing.default >= 0, `marker ${want} facing must be non-negative`);
    } else if (facing.type === 'choice') {
      const allowed = new Set(['auto', 'n', 's', 'e', 'w']);
      assert.ok(facing.choices.every((c) => allowed.has(c.value)), `marker ${want} invalid facing choice`);
    } else {
      assert.fail(`marker ${want} unexpected facing param type ${facing.type}`);
    }
  }
  if (suffix === 'zone') {
    const rule = (obj.params ?? []).find((p) => p.id === 'rule');
    assert.ok(rule && rule.type === 'choice', `marker ${want} must declare choice rule param`);
    const ruleVals = new Set((rule.choices ?? []).map((c) => c.value));
    for (const reqRule of ['private', 'crew', 'busy', 'quiet', 'gather', 'meal', 'sleep']) {
      assert.ok(ruleVals.has(reqRule), `marker ${want} missing rule choice "${reqRule}"`);
    }
  }
}

for (const beh of manifest.behaviors) {
  assert.ok(!seenIds.has(beh.id), `duplicate item id across objects/behaviors: "${beh.id}"`);
  seenIds.add(beh.id);
  assert.equal(beh.runtime_hidden, undefined, `behavior "${beh.id}" must not define runtime_hidden`);
  assert.equal(beh.tag.family, 'custom', `behavior "${beh.id}" must use custom tag family`);
  assert.ok(beh.tag.prefix.startsWith(customBase), `behavior "${beh.id}" prefix must start with ${customBase}`);
  assert.ok(beh.tag.format.startsWith(beh.tag.prefix), `behavior "${beh.id}" format must start with prefix`);
  const bytes = worstCaseGroupBytes(beh);
  assert.ok(bytes <= 127, `behavior "${beh.id}" worst-case group is ${bytes} bytes (> 127)`);
}

// Verify pure portable C++17 (zero osm_native.h, zero Qt includes).
const srcDir = path.join(modDir, 'src');
if (fs.existsSync(srcDir)) {
  for (const name of fs.readdirSync(srcDir)) {
    if (!/\.(h|hpp|c|cpp)$/.test(name)) continue;
    const content = fs.readFileSync(path.join(srcDir, name), 'utf8');
    assert.ok(!content.includes('osm_native.h'), `${name} must not include osm_native.h`);
    assert.ok(!/#\s*include\s*<Q[A-Za-z]/.test(content), `${name} must not include Qt headers`);
  }
}

console.log('[run.sh] mod.json and portability checks PASSED');
EOF
  ran=$((ran + 1))
}

if [ "$target" = "identity" ] || [ "$target" = "all" ]; then
  run_cpp_suite identity \
    "$here/identity_and_packs_test.cpp" \
    "$mod_dir/src/identity.cpp" \
    "$mod_dir/src/pack_loader.cpp"
  if command -v node >/dev/null 2>&1; then
    run_manifest_check
  else
    echo "[run.sh] node not found; skipping mod.json validation" >&2
  fi
fi

if [ "$target" = "nav" ] || [ "$target" = "all" ]; then
  if [ -f "$here/nav_and_sim_test.cpp" ]; then
    run_cpp_suite nav \
      "$here/nav_and_sim_test.cpp" \
      "$mod_dir/src/nav_ship.cpp" \
      "$mod_dir/src/nav_city.cpp" \
      "$mod_dir/src/sim_clock.cpp" \
      "$mod_dir/src/routine.cpp" \
      "$mod_dir/src/social.cpp" \
      "$mod_dir/src/prop_cache.cpp" \
      "$mod_dir/src/sim_crowd.cpp" \
      "$mod_dir/src/identity.cpp" \
      "$mod_dir/src/pack_loader.cpp"
  elif [ "$target" = "nav" ]; then
    echo "[run.sh] nav_and_sim_test.cpp not found" >&2
    exit 1
  fi
fi

if [ "$target" = "dialogue" ] || [ "$target" = "all" ]; then
  if [ -f "$here/dialogue_and_sound_test.cpp" ]; then
    run_cpp_suite dialogue \
      "$here/dialogue_and_sound_test.cpp" \
      "$mod_dir/src/dialogue.cpp" \
      "$mod_dir/src/soundscape.cpp" \
      "$mod_dir/src/main.cpp" \
      "$mod_dir/src/identity.cpp" \
      "$mod_dir/src/pack_loader.cpp" \
      "$mod_dir/src/nav_ship.cpp" \
      "$mod_dir/src/nav_city.cpp" \
      "$mod_dir/src/sim_clock.cpp" \
      "$mod_dir/src/routine.cpp" \
      "$mod_dir/src/social.cpp" \
      "$mod_dir/src/prop_cache.cpp" \
      "$mod_dir/src/sim_crowd.cpp" \
      "$mod_dir/src/live_crowd.cpp" \
      "$mod_dir/src/street_net.cpp"
  elif [ -f "$here/dialogue_test.cpp" ]; then
    run_cpp_suite dialogue "$here/dialogue_test.cpp" "$mod_dir/src/dialogue.cpp"
  elif [ "$target" = "dialogue" ]; then
    echo "[run.sh] dialogue_and_sound_test.cpp not found" >&2
    exit 1
  fi
fi

if [ "$target" = "routine" ] || [ "$target" = "all" ]; then
  if [ -f "$here/routine_test.cpp" ]; then
    run_cpp_suite routine \
      "$here/routine_test.cpp" \
      "$mod_dir/src/sim_clock.cpp" \
      "$mod_dir/src/routine.cpp" \
      "$mod_dir/src/social.cpp" \
      "$mod_dir/src/prop_cache.cpp" \
      "$mod_dir/src/nav_ship.cpp" \
      "$mod_dir/src/nav_city.cpp" \
      "$mod_dir/src/sim_crowd.cpp" \
      "$mod_dir/src/dialogue.cpp" \
      "$mod_dir/src/identity.cpp" \
      "$mod_dir/src/pack_loader.cpp"
  elif [ "$target" = "routine" ]; then
    echo "[run.sh] routine_test.cpp not found" >&2
    exit 1
  fi
fi

if [ "$target" = "live" ] || [ "$target" = "all" ]; then
  if [ -f "$here/live_city_test.cpp" ]; then
    run_cpp_suite live \
      "$here/live_city_test.cpp" \
      "$mod_dir/src/live_crowd.cpp" \
      "$mod_dir/src/street_net.cpp" \
      "$mod_dir/src/nav_city.cpp" \
      "$mod_dir/src/nav_ship.cpp" \
      "$mod_dir/src/sim_clock.cpp" \
      "$mod_dir/src/routine.cpp" \
      "$mod_dir/src/social.cpp" \
      "$mod_dir/src/prop_cache.cpp" \
      "$mod_dir/src/sim_crowd.cpp" \
      "$mod_dir/src/identity.cpp" \
      "$mod_dir/src/pack_loader.cpp"
  elif [ "$target" = "live" ]; then
    echo "[run.sh] live_city_test.cpp not found" >&2
    exit 1
  fi
fi

if [ "$ran" -eq 0 ]; then
  echo "[run.sh] no test suites ran" >&2
  exit 1
fi
echo "[run.sh] OK ($ran check(s) passed)"
