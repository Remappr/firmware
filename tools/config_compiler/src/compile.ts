/*
 * Remappr keymap JSON → binary config blob (architecture plan §21).
 *
 * The surface format follows §20 (camelCase, schemaVersion, defaults block).
 * Positions are referenced by friendly name and assigned stable indices; key
 * names resolve through src/keycodes.ts; behaviors are de-duplicated into the
 * behavior table that bindings/combos index into. This file owns all mapping
 * from the user-facing format to the wire layout — the firmware never sees JSON.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

import {
  type BehaviorRecord,
  BehaviorType,
  BHF_HOLD_WHILE_UNDECIDED,
  BHF_RETRO_TAP,
  BlobBuilder,
  BLOB_READER_VERSION,
  type ComboRecord,
  Flavor,
  MOD,
} from './blob.ts';
import { keyUsage } from './keycodes.ts';

const COMBO_ANY_LAYER = 0xff;

export interface BehaviorDef {
  type: 'key' | 'modTap' | 'layerTap' | 'momentary' | 'to' | 'stickyMod' | 'stickyLayer';
  tap?: string;
  hold?: string | string[];
  flavor?: string;
  tappingTermMs?: number;
  quickTapMs?: number;
  requirePriorIdleMs?: number;
  retroTap?: boolean;
  holdWhileUndecided?: boolean;
}

export interface ComboDef {
  keys: string[];
  binding: string;
  timeoutMs?: number;
  layers?: string[];
}

export interface KeymapJson {
  schemaVersion: number;
  meta?: { name?: string; configVersion?: number };
  defaults?: {
    tappingTermMs?: number;
    quickTapMs?: number;
    requirePriorIdleMs?: number;
    debounce?: { algorithm?: string; releaseMs?: number };
  };
  positions?: string[];
  layers: { name: string; bindings: Record<string, string> }[];
  behaviors?: Record<string, BehaviorDef>;
  combos?: ComboDef[];
}

const FLAVORS: Record<string, number> = {
  holdPreferred: Flavor.HoldPreferred,
  balanced: Flavor.Balanced,
  tapPreferred: Flavor.TapPreferred,
  tapUnlessInterrupted: Flavor.TapUnlessInterrupted,
};

function flavorVal(name: string | undefined): number {
  if (name === undefined) return Flavor.Balanced;
  const f = FLAVORS[name];
  if (f === undefined) throw new Error(`unknown tap-hold flavor: ${name}`);
  return f;
}

function modMask(hold: string | string[] | undefined): number {
  if (hold === undefined) return 0;
  const names = Array.isArray(hold) ? hold : [hold];
  let mask = 0;
  for (const n of names) {
    const bit = (MOD as Record<string, number>)[n];
    if (bit === undefined) throw new Error(`unknown modifier: ${n}`);
    mask |= bit;
  }
  return mask;
}

export function compile(config: KeymapJson): Uint8Array {
  if (!config.layers || config.layers.length === 0) {
    throw new Error('config must define at least one layer');
  }

  const defaults = config.defaults ?? {};
  const defaultTermMs = defaults.tappingTermMs ?? 200;
  const releaseMs = defaults.debounce?.releaseMs ?? 5;

  const layerIndex = new Map<string, number>();
  config.layers.forEach((l, i) => layerIndex.set(l.name, i));
  const layerNo = (name: string): number => {
    const i = layerIndex.get(name);
    if (i === undefined) throw new Error(`unknown layer: ${name}`);
    return i;
  };

  // Positions: explicit order, else union of binding keys in first-seen order.
  const positions: string[] = [];
  const posIndex = new Map<string, number>();
  const addPos = (name: string) => {
    if (!posIndex.has(name)) {
      posIndex.set(name, positions.length);
      positions.push(name);
    }
  };
  if (config.positions) {
    config.positions.forEach(addPos);
  } else {
    for (const layer of config.layers) {
      for (const key of Object.keys(layer.bindings)) addPos(key);
    }
  }
  const posNo = (name: string): number => {
    const i = posIndex.get(name);
    if (i === undefined) throw new Error(`unknown position: ${name}`);
    return i;
  };

  // De-duplicated behavior table.
  const behaviors: BehaviorRecord[] = [];
  const behaviorKey = new Map<string, number>();
  const getOrAdd = (r: BehaviorRecord): number => {
    const k = JSON.stringify(r);
    const existing = behaviorKey.get(k);
    if (existing !== undefined) return existing;
    const idx = behaviors.length;
    behaviorKey.set(k, idx);
    behaviors.push(r);
    return idx;
  };

  const rec = (p: Partial<BehaviorRecord> & { type: number }): BehaviorRecord => ({
    type: p.type,
    flavor: p.flavor ?? 0,
    flags: p.flags ?? 0,
    tap: p.tap ?? 0,
    hold: p.hold ?? 0,
    tappingTermMs: p.tappingTermMs ?? 0,
    quickTapMs: p.quickTapMs ?? 0,
    requirePriorIdleMs: p.requirePriorIdleMs ?? 0,
  });

  const fromDef = (name: string): BehaviorRecord => {
    const def = config.behaviors?.[name];
    if (!def) throw new Error(`unknown behavior: @${name}`);
    const flags =
      (def.retroTap ? BHF_RETRO_TAP : 0) |
      (def.holdWhileUndecided ? BHF_HOLD_WHILE_UNDECIDED : 0);
    const quick = def.quickTapMs ?? defaults.quickTapMs ?? 0;
    const prior = def.requirePriorIdleMs ?? defaults.requirePriorIdleMs ?? 0;
    switch (def.type) {
      case 'key':
        return rec({ type: BehaviorType.Key, tap: keyUsage(def.tap!) });
      case 'modTap':
        return rec({
          type: BehaviorType.ModTap,
          flavor: flavorVal(def.flavor),
          flags,
          tap: keyUsage(def.tap!),
          hold: modMask(def.hold),
          tappingTermMs: def.tappingTermMs ?? 0,
          quickTapMs: quick,
          requirePriorIdleMs: prior,
        });
      case 'layerTap':
        return rec({
          type: BehaviorType.LayerTap,
          flavor: flavorVal(def.flavor),
          flags,
          tap: keyUsage(def.tap!),
          hold: layerNo(def.hold as string),
          tappingTermMs: def.tappingTermMs ?? 0,
          quickTapMs: quick,
          requirePriorIdleMs: prior,
        });
      case 'momentary':
        return rec({ type: BehaviorType.Momentary, hold: layerNo(def.hold as string) });
      case 'to':
        return rec({ type: BehaviorType.To, hold: layerNo(def.hold as string) });
      case 'stickyMod':
        return rec({ type: BehaviorType.StickyMod, hold: modMask(def.hold) });
      case 'stickyLayer':
        return rec({ type: BehaviorType.StickyLayer, hold: layerNo(def.hold as string) });
      default:
        throw new Error(`unknown behavior type: ${(def as BehaviorDef).type}`);
    }
  };

  const fromBinding = (binding: string | undefined): BehaviorRecord => {
    if (binding === undefined || binding === 'trans') return rec({ type: BehaviorType.Trans });
    if (binding === 'none') return rec({ type: BehaviorType.None });
    if (binding.startsWith('@')) return fromDef(binding.slice(1));
    return rec({ type: BehaviorType.Key, tap: keyUsage(binding) });
  };

  // Cells: layer-major (layer 0 positions 0..N-1, then layer 1, …).
  const cells: number[] = [];
  for (const layer of config.layers) {
    for (const posName of positions) {
      cells.push(getOrAdd(fromBinding(layer.bindings[posName])));
    }
  }

  // Combos.
  const combos: ComboRecord[] = (config.combos ?? []).map((c) => ({
    positions: c.keys.map(posNo),
    timeoutMs: c.timeoutMs ?? 40,
    layer: c.layers && c.layers.length === 1 ? layerNo(c.layers[0]) : COMBO_ANY_LAYER,
    outputIndex: getOrAdd(fromBinding(c.binding)),
  }));

  const builder = new BlobBuilder()
    .layerTable(config.layers.length, positions.length, defaultTermMs, releaseMs)
    .behaviorTable(behaviors)
    .bindingTable(cells);
  if (combos.length > 0) builder.comboTable(combos);

  return builder.finalize(
    config.schemaVersion,
    BLOB_READER_VERSION,
    config.meta?.configVersion ?? 0,
  );
}
