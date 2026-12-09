// 对账（S0 v1.0 §6.2）：caps → list → 比较 set_ver 与逐槽 ver/crc（含墓碑版本）→ 拉取变化槽（分页）
// → 再 list 确认期间未变（否则重算）；档案经 dev.status.profile_rev 对账。
// fence.changed / 遥测里的 fence_set_ver / profile_rev 只触发对账，本身不当作数据。
import type { ApiResult, FenceClient, Profile, SlotItem, SlotRecord, Caps, StatusData } from "./client.js";
import { describe } from "./client.js";
import { Code } from "./codes.js";
import type { RecordView } from "./record.js";

export interface SlotBase {
  slot: number;
  ver: number;
  /** 槽内容 CRC；空槽无 */
  crc?: number;
  /** 已拉取的记录（仅占用槽） */
  rec?: { raw: Uint8Array; view: RecordView };
}

export interface Baseline {
  caps: Caps;
  set_ver: number;
  slots: SlotBase[];
  profile_rev?: number;
  profiles: Record<number, Profile>;
  /** 对账完成时刻（ms） */
  at: number;
}

export interface ReconcileResult {
  ok: boolean;
  baseline?: Baseline;
  /** 本次相对旧基线发生变化（或首次得到）的槽 */
  changedSlots: number[];
  setVerChanged: boolean;
  profileChanged: boolean;
  /** 失败原因（ok=false 时） */
  error?: string;
  /** 本次对账过程中的步骤说明，用于诊断 */
  steps: string[];
}

function sameItem(a: SlotItem, b: SlotItem): boolean {
  return a.slot === b.slot && a.ver === b.ver && a.crc === b.crc;
}

export interface ReconcileOptions {
  prev?: Baseline;
  now?: () => number;
  onStatus?: (status: StatusData) => void;
  observedProfileRev?: number;
  /** 重算上限，防止设备持续被本地改写时死循环 */
  maxRounds?: number;
}

export async function reconcile(client: FenceClient, opt: ReconcileOptions = {}): Promise<ReconcileResult> {
  const steps: string[] = [];
  const now = opt.now ?? Date.now;
  const fail = (error: string): ReconcileResult => ({ ok: false, changedSlots: [], setVerChanged: false, profileChanged: false, error, steps });
  const capsR = await client.getCaps();
  if (capsR.kind !== "ok") return fail(`dev.caps 失败：${describe(capsR)}`);
  const caps = client.caps!;
  steps.push(`caps fw=${caps.fw} slots=${caps.limits.slots}`);
  const prev = opt.prev;
  const slotsOut: SlotBase[] = [];
  let setVer = 0;
  let profileRev: number | undefined;
  const hasFence = client.supports("fence.list");
  if (hasFence) {
    const rounds = opt.maxRounds ?? 5;
    let stable = false;
    for (let round = 1; round <= rounds && !stable; round++) {
      const l1 = await client.list();
      if (l1.kind !== "ok") return fail(`fence.list 失败：${describe(l1)}`);
      const items = l1.data.items;
      slotsOut.length = 0;
      const prevBySlot = new Map(prev?.slots.map((s) => [s.slot, s]));
      for (const it of items) {
        const old = prevBySlot.get(it.slot);
        const base: SlotBase = { slot: it.slot, ver: it.ver, crc: it.crc };
        if (it.crc !== undefined) {
          if (old && old.ver === it.ver && old.crc === it.crc && old.rec) base.rec = old.rec;
          else if (client.supports("fence.get")) {
            const g = await client.readSlot(it.slot);
            if (g.kind !== "ok") {
              if (g.kind === "error" && g.code === 9) {
                steps.push(`槽 ${it.slot} 拉取期间变化，重算`);
                slotsOut.length = 0;
                break;
              }
              return fail(`fence.get 槽 ${it.slot} 失败：${describe(g)}`);
            }
            const rec: SlotRecord = g.data;
            base.rec = { raw: rec.raw, view: rec.view };
          }
        }
        slotsOut.push(base);
      }
      if (slotsOut.length !== items.length) continue;
      const l2 = await client.list();
      if (l2.kind !== "ok") return fail(`确认 fence.list 失败：${describe(l2)}`);
      stable = l2.data.set_ver === l1.data.set_ver && l2.data.items.length === items.length && l2.data.items.every((x, i) => sameItem(x, items[i]));
      steps.push(`round ${round}: set_ver=${l1.data.set_ver} ${stable ? "确认稳定" : "期间变化，重算"}`);
      if (stable) setVer = l1.data.set_ver;
    }
    if (!stable) return fail("设备持续变化，对账未能稳定");
  }
  let profiles: Record<number, Profile> = {};
  let profileChanged = false;
  if (client.supports("dev.status")) {
    const st = await client.status();
    if (st.kind !== "ok") return fail(`dev.status 失败：${describe(st)}`);
    opt.onStatus?.(st.data);
    profileRev = st.data.profile_rev;
    if (!hasFence) setVer = st.data.set_ver;
  }
  if (client.supports("alarm.profile.list") || client.supports("alarm.profile.get")) {
    const reuse = profileRev !== undefined && prev?.profile_rev === profileRev &&
      (opt.observedProfileRev === undefined || opt.observedProfileRev === profileRev) &&
      Object.keys(prev.profiles).length === caps.limits.types;
    if (reuse) profiles = prev.profiles;
    else {
      const p = await readProfiles(client);
      if (p.kind !== "ok") return fail(`报警档案拉取失败：${describe(p)}`);
      profileRev = p.data.profile_rev ?? profileRev;
      profiles = p.data.profiles;
      profileChanged = true;
    }
  }
  const baseline: Baseline = { caps, set_ver: setVer, slots: slotsOut, profile_rev: profileRev, profiles, at: now() };
  const prevBySlot = new Map(prev?.slots.map((s) => [s.slot, s]));
  const changed = slotsOut.filter((s) => {
    const o = prevBySlot.get(s.slot);
    return !o || o.ver !== s.ver || o.crc !== s.crc;
  }).map((s) => s.slot);
  return { ok: true, baseline, changedSlots: changed, setVerChanged: prev?.set_ver !== setVer, profileChanged, steps };
}

export async function readProfiles(client: FenceClient): Promise<ApiResult<{ profile_rev?: number; profiles: Record<number, Profile> }>> {
  if (client.supports("alarm.profile.list")) {
    const r = await client.profileList();
    if (r.kind === "ok") {
      const { profile_rev, items } = r.data;
      const profiles = Object.fromEntries(items.map((p) => [p.type, { ...p, profile_rev }]));
      return { ...r, data: { profile_rev, profiles } };
    }
    if (r.kind !== "error" || r.code !== Code.UNSUPPORTED || !client.supports("alarm.profile.get")) return r;
  }
  const profiles: Record<number, Profile> = {};
  let profile_rev: number | undefined;
  let attempts = 0;
  if (!client.supports("alarm.profile.get") || !client.caps) return { kind: "rejected", reason: "设备未宣告档案读取操作" };
  for (let type = 0; type < client.caps.limits.types; type++) {
    const r = await client.profileGet(type);
    if (r.kind !== "ok") return r;
    if (r.schemaErrors.length || r.data.type !== type || (profile_rev !== undefined && profile_rev !== r.data.profile_rev)) {
      return { kind: "rejected", reason: "档案应答非法或拉取期间修订号变化" };
    }
    profiles[type] = r.data;
    profile_rev = r.data.profile_rev;
    attempts += r.attempts;
  }
  return { kind: "ok", data: { profile_rev, profiles }, attempts, schemaErrors: [] };
}

export function slotBase(b: Baseline, slot: number): SlotBase | undefined {
  return b.slots.find((s) => s.slot === slot);
}

export type { ApiResult };
