/*
 * Compiler tests. The headline check is byte-identity against the committed
 * golden fixture: the firmware CI decodes the same .bin, so if both pass the
 * wire ABI is locked (§21).
 *
 * Run: npm test   (node --test --experimental-strip-types)
 *
 * SPDX-License-Identifier: Apache-2.0
 */

import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { fileURLToPath } from 'node:url';
import { dirname, resolve } from 'node:path';
import { compile, crc32, BLOB_MAGIC, type KeymapJson } from '../src/index.ts';

const here = dirname(fileURLToPath(import.meta.url));
const fixtures = resolve(here, '../../../tests/fixtures');

test('compiles the golden fixture byte-for-byte', () => {
  const json = JSON.parse(
    readFileSync(resolve(fixtures, 'basic.keymap.json'), 'utf8'),
  ) as KeymapJson;
  const golden = new Uint8Array(readFileSync(resolve(fixtures, 'basic.bin')));
  const out = compile(json);

  assert.deepEqual(
    Array.from(out),
    Array.from(golden),
    'compiled blob diverged from tests/fixtures/basic.bin — regenerate or fix',
  );
});

test('header carries magic, schema, config version', () => {
  const json: KeymapJson = {
    schemaVersion: 3,
    meta: { configVersion: 99 },
    layers: [{ name: 'base', bindings: { K0: 'A', K1: 'B' } }],
  };
  const blob = compile(json);
  const view = new DataView(blob.buffer, blob.byteOffset, blob.byteLength);

  assert.equal(view.getUint32(0, true), BLOB_MAGIC);
  assert.equal(view.getUint16(4, true), 3, 'schema version');
  assert.equal(view.getUint16(6, true), 1, 'min reader version');
  assert.equal(view.getUint32(8, true), 99, 'config version');

  // body CRC matches a recomputation over the body.
  const bodyLen = view.getUint32(12, true);
  const body = blob.subarray(20, 20 + bodyLen);
  assert.equal(view.getUint32(16, true), crc32(body), 'body CRC');
});

test('de-duplicates identical behaviors', () => {
  const json: KeymapJson = {
    schemaVersion: 1,
    layers: [{ name: 'base', bindings: { K0: 'A', K1: 'A', K2: 'B' } }],
  };
  const blob = compile(json);
  // Find the BEHAVIOR table (id 4) and read its count.
  const view = new DataView(blob.buffer, blob.byteOffset, blob.byteLength);
  let off = 20;
  const bodyEnd = 20 + view.getUint32(12, true);
  let behaviorCount = -1;
  while (off < bodyEnd) {
    const id = view.getUint16(off, true);
    const len = view.getUint32(off + 4, true);
    if (id === 4) behaviorCount = view.getUint16(off + 8, true);
    off += 8 + len;
  }
  // Two distinct behaviors (A, B) despite three bindings.
  assert.equal(behaviorCount, 2);
});

test('rejects unknown key name', () => {
  const json: KeymapJson = {
    schemaVersion: 1,
    layers: [{ name: 'base', bindings: { K0: 'NOPE' } }],
  };
  assert.throws(() => compile(json), /unknown key name: NOPE/);
});

test('rejects unknown layer reference', () => {
  const json: KeymapJson = {
    schemaVersion: 1,
    layers: [{ name: 'base', bindings: { K0: '@mo' } }],
    behaviors: { mo: { type: 'momentary', hold: 'ghost' } },
  };
  assert.throws(() => compile(json), /unknown layer: ghost/);
});
