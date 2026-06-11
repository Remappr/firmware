#!/usr/bin/env node
/*
 * remappr-config CLI: compile keymap JSON to a binary blob.
 *
 *   npx remappr-config compile keymap.json -o keymap.bin
 *
 * SPDX-License-Identifier: Apache-2.0
 */

import { readFileSync, writeFileSync } from 'node:fs';
import { compile, type KeymapJson } from './index.ts';

function usage(): never {
  process.stderr.write('usage: remappr-config compile <in.json> -o <out.bin>\n');
  process.exit(2);
}

const argv = process.argv.slice(2);
if (argv[0] !== 'compile') usage();

const input = argv[1];
const oFlag = argv.indexOf('-o');
if (!input || oFlag < 0 || !argv[oFlag + 1]) usage();
const output = argv[oFlag + 1];

const json = JSON.parse(readFileSync(input, 'utf8')) as KeymapJson;
const blob = compile(json);
writeFileSync(output, blob);
process.stderr.write(`wrote ${blob.length} bytes to ${output}\n`);
