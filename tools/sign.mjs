// SPDX-License-Identifier: MIT
// Makes the mods key, signs a mod or asset pack (API 1.3), and checks one (api/manifest.md, mod.sig). Node's own crypto, no other code.
//
//   node tools/sign.mjs make-key <file>                       a new key, locked with a passphrase that is typed; prints the public half
//   node tools/sign.mjs sign <mod folder>... --key <file>     fills in `files`, writes mod.json in its one form, writes mod.sig (one passphrase prompt)
//   node tools/sign.mjs check <mod folder>... --public <hex>  prints signed, not signed or broken; ends with 0, 1 or 2
//
// The public half is x and y, 64 bytes as 128 hex digits. The key file is PKCS #8 in PEM, encrypted; it is never written unlocked, and
// the passphrase comes from the terminal alone, never from an argument or a variable. For the tests the functions below take a key that is made there.
import { createHash, createPrivateKey, createPublicKey, generateKeyPairSync, sign, verify } from 'node:crypto';
import { closeSync, existsSync, fstatSync, openSync, readFileSync, readdirSync, rmSync, writeFileSync } from 'node:fs';
import { basename, dirname, join, relative, resolve, isAbsolute } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { oneForm, wrongIn } from './manifest.mjs';

export { oneForm };

const MOST_MANIFEST = 256 * 1024;
const SHORTEST = 12; // letters of a passphrase
const sha256 = (bytes) => createHash('sha256').update(bytes).digest('hex');

const publicHexOf = (key) => {
  const { x, y } = createPublicKey(key).export({ format: 'jwk' });
  return Buffer.concat([Buffer.from(x, 'base64url'), Buffer.from(y, 'base64url')]).toString('hex');
};
const publicKeyOf = (hex) => {
  if (!/^[0-9a-f]{128}$/i.test(hex)) throw new Error('the public half has to be 128 hex digits');
  const half = (from) => Buffer.from(hex.slice(from, from + 64), 'hex').toString('base64url');
  return createPublicKey({ format: 'jwk', key: { kty: 'EC', crv: 'P-256', x: half(0), y: half(64) } });
};

/** { privateKey, publicHex } */
export function makeKey() {
  const { privateKey } = generateKeyPairSync('ec', { namedCurve: 'P-256' });
  return { privateKey, publicHex: publicHexOf(privateKey) };
}

// The folder's files but mod.json and mod.sig, by name. Anything that isn't a plain file is an error.
function filesIn(folder) {
  const names = [];
  for (const entry of readdirSync(folder, { withFileTypes: true })) {
    if (entry.name === 'mod.json' || entry.name === 'mod.sig') continue;
    if (!entry.isFile()) throw new Error(`${entry.name} isn't a file; a mod has no folders and no links`);
    names.push(entry.name);
  }
  return names.sort((a, b) => (a < b ? -1 : 1));
}

/** Writes `files`, mod.json and mod.sig into the folder. */
export function signMod(folder, privateKey) {
  const place = join(folder, 'mod.json');
  const manifest = JSON.parse(readFileSync(place, 'utf8'));
  manifest.files = Object.fromEntries(filesIn(folder).map((name) => [name, sha256(readFileSync(join(folder, name)))]));
  const wrong = wrongIn(manifest);
  if (!wrong.length) {
    if (manifest.id !== basename(resolve(folder))) wrong.push(`the folder isn't named ${manifest.id}, as the mod is`);
    for (const name of [manifest.native, manifest.native_linux ?? null, manifest.wasm ?? null, manifest.preview]) {
      if (name !== null && !Object.hasOwn(manifest.files, name)) wrong.push(`${name} isn't in the folder`);
    }
  }
  const bytes = Buffer.from(oneForm(manifest), 'utf8');
  if (bytes.length > MOST_MANIFEST) wrong.push('mod.json is over 256 KB');
  if (wrong.length) throw new Error(`mod.json: ${wrong.join('; ')}`);
  // The old signature goes first: whatever stops this in the middle, no wrong one is left.
  rmSync(join(folder, 'mod.sig'), { force: true });
  writeFileSync(place, bytes);
  writeFileSync(join(folder, 'mod.sig'), `${sign('sha256', bytes, { key: privateKey, dsaEncoding: 'ieee-p1363' }).toString('base64')}\n`);
}

/** { is: 'signed' | 'unsigned' | 'broken', why: string } */
export function checkMod(folder, publicHex) {
  const broken = (why) => ({ is: 'broken', why });
  let text;
  try {
    text = readFileSync(join(folder, 'mod.sig'), 'latin1');
  } catch (e) {
    return e.code === 'ENOENT' ? { is: 'unsigned', why: '' } : broken("mod.sig can't be read");
  }
  if (!publicHex) return { is: 'unsigned', why: '' }; // there is no key to check it with
  const key = publicKeyOf(publicHex);
  const line = text.replace(/\r?\n$/, '');
  const signature = Buffer.from(line, 'base64');
  if (signature.length !== 64 || signature.toString('base64') !== line) return broken("mod.sig isn't a signature");
  let bytes;
  try {
    bytes = readFileSync(join(folder, 'mod.json'));
  } catch {
    return broken("mod.json can't be read");
  }
  if (bytes.length > MOST_MANIFEST) return broken('mod.json is over 256 KB');
  if (!verify('sha256', bytes, { key, dsaEncoding: 'ieee-p1363' }, signature)) return broken("the signature isn't right for this mod.json");
  let manifest, files, names;
  try {
    manifest = JSON.parse(bytes.toString('utf8'));
    files = manifest.files;
    names = filesIn(folder);
  } catch (e) {
    return broken(e.message);
  }
  const wrong = wrongIn(manifest);
  if (wrong.length) return broken(`mod.json: ${wrong.join('; ')}`);
  if (typeof files !== 'object' || files === null || Array.isArray(files)) return broken('mod.json has no files');
  for (const name of names) if (!Object.hasOwn(files, name)) return broken(`${name} isn't in mod.json`);
  for (const [name, sum] of Object.entries(files)) {
    if (!names.includes(name)) return broken(`${name} is missing`);
    if (sha256(readFileSync(join(folder, name))) !== sum) return broken(`${name} was changed`);
  }
  return { is: 'signed', why: '' };
}

// A line typed at the terminal and not shown.
function typed(question) {
  const { stdin, stdout } = process;
  if (!stdin.isTTY || !stdout.isTTY) throw new Error('the passphrase has to be typed at a terminal');
  return new Promise((done, stop) => {
    let line = '';
    stdout.write(question);
    stdin.setRawMode(true);
    stdin.setEncoding('utf8');
    stdin.resume();
    const end = (then) => {
      stdin.removeListener('data', more);
      stdin.setRawMode(false);
      stdin.pause();
      stdout.write('\n');
      then();
    };
    const more = (text) => {
      for (const c of text) {
        if (c === '\r' || c === '\n') return end(() => done(line));
        if (c === '\u0003' || c === '\u0004') return end(() => stop(new Error('stopped')));
        if (c === '\u007f' || c === '\b') line = [...line].slice(0, -1).join('');
        else if (c >= ' ') line += c;
      }
    };
    stdin.on('data', more);
  });
}

async function writeKey(file) {
  const place = resolve(file);
  const inRepo = relative(dirname(dirname(fileURLToPath(import.meta.url))), place);
  if (!inRepo.startsWith('..') && !isAbsolute(inRepo)) throw new Error('keep the key outside this repository');
  const to = openSync(place, 'wx', 0o600); // never over a file that is there
  let isWritten = false;
  try {
    const passphrase = await typed('Passphrase: ');
    if ([...passphrase].length < SHORTEST) throw new Error(`the passphrase needs ${SHORTEST} characters or more`);
    if ((await typed('Again: ')) !== passphrase) throw new Error("the two aren't the same");
    const { privateKey, publicHex } = makeKey();
    writeFileSync(to, privateKey.export({ type: 'pkcs8', format: 'pem', cipher: 'aes-256-cbc', passphrase }));
    isWritten = fstatSync(to).size > 0;
    return publicHex;
  } finally {
    closeSync(to);
    if (!isWritten) rmSync(place, { force: true });
  }
}

async function readKey(file) {
  const pem = readFileSync(file, 'utf8');
  if (!pem.startsWith('-----BEGIN ENCRYPTED PRIVATE KEY-----')) throw new Error("this key file isn't locked with a passphrase, and isn't used");
  const passphrase = await typed('Passphrase: ');
  let key;
  try {
    key = createPrivateKey({ key: pem, format: 'pem', passphrase });
  } catch {
    throw new Error("the passphrase isn't right, or the file is no key");
  }
  if (key.asymmetricKeyType !== 'ec' || key.asymmetricKeyDetails?.namedCurve !== 'prime256v1') throw new Error('the key has to be of the curve P-256');
  return key;
}

const USAGE = `node tools/sign.mjs make-key <file>
node tools/sign.mjs sign <mod folder>... --key <file>
node tools/sign.mjs check <mod folder>... --public <hex>`;

function parseFlag(rest, flag) {
  const places = [];
  let value = null;
  for (let i = 0; i < rest.length; i++) {
    const arg = rest[i];
    if (arg === flag) {
      if (value !== null || i + 1 >= rest.length) return null;
      value = rest[++i];
    } else if (arg.startsWith('--')) {
      return null;
    } else {
      places.push(arg);
    }
  }
  if (!places.length || value === null) return null;
  return { places, value };
}

async function main(args) {
  const [what] = args;
  if (what === 'make-key' && args.length === 2) {
    console.log(`Public half: ${await writeKey(args[1])}`);
    return 0;
  }
  if (what === 'sign') {
    const parsed = parseFlag(args.slice(1), '--key');
    if (!parsed) {
      console.error(USAGE);
      return 3;
    }
    for (const place of parsed.places) {
      if (!existsSync(join(place, 'mod.json'))) throw new Error(`${place}: missing mod.json`);
    }
    const key = await readKey(parsed.value);
    const pub = publicHexOf(key);
    for (const place of parsed.places) {
      signMod(place, key);
      const found = checkMod(place, pub);
      if (found.is !== 'signed') throw new Error(`${basename(resolve(place))}: the signed mod doesn't check: ${found.why}`);
      console.log(`${basename(resolve(place))}: signed`);
    }
    return 0;
  }
  if (what === 'check') {
    const parsed = parseFlag(args.slice(1), '--public');
    if (!parsed) {
      console.error(USAGE);
      return 3;
    }
    const codes = { signed: 0, unsigned: 1, broken: 2 };
    let worst = 0;
    for (const place of parsed.places) {
      const found = checkMod(place, parsed.value);
      const status = found.is === 'unsigned' ? 'not signed' : found.why ? `${found.is}: ${found.why}` : found.is;
      console.log(parsed.places.length === 1 ? status : `${basename(resolve(place))}: ${status}`);
      if (codes[found.is] > worst) worst = codes[found.is];
    }
    return worst;
  }
  console.error(USAGE);
  return 3;
}
if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
  try {
    process.exitCode = await main(process.argv.slice(2));
  } catch (e) {
    console.error(e.message);
    process.exitCode = 3;
  }
}
