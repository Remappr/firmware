/*
 * @remappr/config-compiler public API (architecture plan §21). Consumed by the
 * Remappr app as a library and by the CLI.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

export { compile } from './compile.ts';
export type { KeymapJson, BehaviorDef, ComboDef } from './compile.ts';
export { crc32, BLOB_MAGIC, BLOB_READER_VERSION } from './blob.ts';
