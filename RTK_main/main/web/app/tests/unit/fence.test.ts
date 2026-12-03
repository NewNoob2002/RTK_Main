// @vitest-environment happy-dom
import { afterEach, expect, it } from "vitest";
import { HttpClient } from "../../src/core/http";
import { Lifecycle } from "../../src/core/lifecycle";
import { decodeFrame, utf8Bytes } from "../../src/core/protocol";
import { Router, type HashPort } from "../../src/core/router";
import { Store } from "../../src/core/store";
import { Transport, type SocketEvents } from "../../src/core/transport";
import { formatLogTime, project, slotChanged, utf8Len, validBlink } from "../../src/pages/fence-model";
import { mountB } from "../../src/pages/routes-b";
import { ManualClock } from "../fixtures/manual-clock";

const FENCE_CAPS = { "gnss.rate": [1, 5], fence: { slots: 10, max_points: 40, types: 16, sounds: 2 } };
const decode = (value: unknown) => decodeFrame(JSON.stringify(value));

afterEach(() => { document.body.textContent = ""; });

it("projects polygons with equal metre scale, padding and a nice scale bar", () => {
    const side = 1e7 * 0.001; // 0.001° ≈ 111 m 南北、约 111 m·cos(lat) 东西
    const p = project([[300000000, 1200000000], [300000000 + side, 1200000000], [300000000 + side, 1200000000 + side]], 320, 240, 26);
    expect(p.pts).toHaveLength(3);
    for (const [x, y] of p.pts) {
        expect(x).toBeGreaterThanOrEqual(26 - 1e-6);
        expect(x).toBeLessThanOrEqual(320 - 26 + 1e-6);
        expect(y).toBeGreaterThanOrEqual(26 - 1e-6);
        expect(y).toBeLessThanOrEqual(240 - 26 + 1e-6);
    }
    expect([1, 2, 5]).toContain(p.barM / 10 ** Math.floor(Math.log10(p.barM)));
    expect(p.barPx).toBeGreaterThan(0);
    expect(p.spanNs).toBeGreaterThan(100);
    // 南在下：纬度增大 → y 变小
    expect(p.pts[1]![1]).toBeLessThan(p.pts[0]![1]);
    // 单点不除零
    expect(project([[1, 1]], 320, 240, 26).pts[0]!.every(Number.isFinite)).toBe(true);
});

it("validates names in UTF-8 bytes, blink periods, log time and slot conflicts", () => {
    expect(utf8Len("工地B")).toBe(7);
    expect(utf8Len("工".repeat(6))).toBe(18);
    expect([-1, 0, 100, 2000].every(validBlink)).toBe(true);
    expect([-2, 1, 99, 2001, 1.5, NaN].some(validBlink)).toBe(false);
    expect(formatLogTime(1_800_000_000, "browser")).toBe("2027-01-15 08:00:00");
    expect(formatLogTime(12_345, "uptime")).toBe("+12.3 s");
    expect(slotChanged(undefined, 1)).toBe(true);
    expect(slotChanged({ slot: 0, ver: 3, n: 4, src: "web" }, 3)).toBe(false);
    expect(slotChanged({ slot: 0, ver: 4, n: 4, src: "web" }, 3)).toBe(true);
});

it("decodes the fence frames, caps domain and status.fence while rejecting malformed ones", () => {
    expect(decode({ t: "hello", proto: 1, caps: FENCE_CAPS }).frame).toMatchObject({ caps: FENCE_CAPS });
    expect(decode({ t: "status", fence: { set_ver: 6, profile_rev: 3, alarm: 1, slot: -1 } }).frame)
        .toEqual({ t: "status", groups: { fence: { set_ver: 6, profile_rev: 3, alarm: 1, slot: -1 } } });
    const list = { t: "fence.list", id: 4, set_ver: 6, page: 0, pages: 2, items: [{ slot: 0, ver: 3, n: 40, src: "mqtt", name: "A", en: 1, led: 1, beep: 0, motor: 0, warn: 2, type: 0 }, { slot: 1, ver: 0, n: 0, src: "none" }] };
    expect(decode(list).frame).toMatchObject({ t: "fence.list", pages: 2 });
    expect(decode({ t: "fence.get", id: 5, slot: 0, ver: 3, page: 0, pages: 3, pts: [[300000000, 1200000000]] }).frame).toMatchObject({ t: "fence.get", ver: 3 });
    expect(decode({ t: "fence.log", id: 6, items: [[12, "uptime", "web", "patch", 0, 3, 0]] }).frame).toMatchObject({ t: "fence.log" });
    expect(decode({ t: "alarm.profile", id: 7, rev: 3, items: [[1, 0, -1, 0]] }).frame).toMatchObject({ t: "alarm.profile", rev: 3 });
    expect(decode({ t: "ack", id: 8, ok: true, ver: 4, set_ver: 7, rev: 5 }).frame).toMatchObject({ t: "ack", ver: 4, set_ver: 7, rev: 5 });
    // 整帧校验：任何一项畸形都丢弃整帧
    for (const bad of [{ ...list, items: [{ slot: "0", ver: 1, n: 1, src: "x" }] }, { ...list, pages: "2" },
        { t: "fence.get", id: 5, slot: 0, ver: 3, page: 0, pages: 3, pts: [[1]] },
        { t: "fence.log", id: 6, items: [[1, "uptime", "web", "patch", 0, 3]] },
        { t: "alarm.profile", id: 7, rev: 3, items: [[1, 0, -1]] }]) {
        expect(decode(bad).dropped).toBe(1);
    }
    expect(utf8Bytes(JSON.stringify(list))).toBeLessThanOrEqual(1024);
});

it("exposes the fence route only when hello caps carry fence", () => {
    const store = new Store();
    let hash = "#/fence";
    const port: HashPort = { read: () => hash, write: (next) => { hash = next; }, subscribe: () => () => {} };
    const router = new Router(port, store, () => ({ focusHeading: () => {} }));
    store.beginSession({ t: "hello", proto: 1, caps: { "gnss.rate": [1] } });
    expect(router.available()).not.toContain("fence");
    store.beginSession({ t: "hello", proto: 1, caps: FENCE_CAPS });
    expect(router.available()).toContain("fence");
    expect(store.get("caps").fence).toEqual({ slots: 10, max_points: 40, types: 16, sounds: 2 });
});

/** A tiny fake device speaking the §10 commands. */
function device() {
    const slots: Record<number, { ver: number; name: string; en: number; warn: number; type: number; led: number; beep: number; motor: number; pts: number }> = {
        0: { ver: 3, name: "Field-A", en: 1, warn: 2, type: 0, led: 1, beep: 1, motor: 0, pts: 40 },
        3: { ver: 1, name: "Gate", en: 1, warn: 1, type: 3, led: 0, beep: 0, motor: 1, pts: 4 },
    };
    const state = { setVer: 6, rev: 3, profile: Array.from({ length: 16 }, () => [1, 0, -1, 0]), log: [[5000, "uptime", "mqtt", "patch", 0, 3, 9]], patchFail: undefined as string | undefined };
    const point = (i: number, n: number) => [300000000 + Math.round(Math.sin(i / n * 6.283) * 5000), 1200000000 + Math.round(Math.cos(i / n * 6.283) * 5000)];
    const reply = (req: Record<string, unknown>): Record<string, unknown> | undefined => {
        const a = (req.args ?? {}) as Record<string, number | string>;
        const id = req.id as number;
        switch (req.name) {
            case "fence.list": {
                const page = Number(a.page ?? 0);
                const items = [0, 1, 2, 3, 4].map((k) => k + page * 5).map((s) => {
                    const it = slots[s];
                    return it ? { slot: s, ver: it.ver, n: it.pts, src: "web", name: it.name, en: it.en, led: it.led, beep: it.beep, motor: it.motor, warn: it.warn, type: it.type } : { slot: s, ver: 0, n: 0, src: "none" };
                });
                return { t: "fence.list", id, set_ver: state.setVer, page, pages: 2, items };
            }
            case "fence.get": {
                const it = slots[Number(a.slot)];
                if (!it) return { t: "ack", id, ok: false, err: "not_found" };
                const page = Number(a.page ?? 0);
                const pages = Math.ceil(it.pts / 16);
                const pts = Array.from({ length: Math.min(16, it.pts - page * 16) }, (_u, i) => point(i + page * 16, it.pts));
                return { t: "fence.get", id, slot: Number(a.slot), ver: it.ver, page, pages, pts };
            }
            case "fence.patch": {
                if (state.patchFail) return { t: "ack", id, ok: false, err: state.patchFail };
                const it = slots[Number(a.slot)];
                if (!it) return { t: "ack", id, ok: false, err: "not_found" };
                Object.assign(it, { name: String(a.name), en: a.en, warn: a.warn, type: a.type, led: a.led, beep: a.beep, motor: a.motor, ver: it.ver + 1 });
                state.setVer += 1;
                return { t: "ack", id, ok: true, ver: it.ver, set_ver: state.setVer };
            }
            case "fence.del":
                if (!slots[Number(a.slot)]) return { t: "ack", id, ok: false, err: "not_found" };
                delete slots[Number(a.slot)];
                state.setVer += 1;
                return { t: "ack", id, ok: true, ver: 0, set_ver: state.setVer };
            case "fence.log": return { t: "fence.log", id, items: state.log };
            case "alarm.profile.get": return { t: "alarm.profile", id, rev: state.rev, items: state.profile };
            case "alarm.profile.set":
                state.profile[Number(a.type)] = [a.mode as number, a.sound as number, a.blink_ms as number, a.motor as number];
                state.rev += 1;
                return { t: "ack", id, ok: true, rev: state.rev };
            default: return undefined; // time.sync 等：交给测试自己断言
        }
    };
    return { slots, state, reply };
}

/** Builds a session with an in-memory socket and the fake device attached. */
function session() {
    const store = new Store();
    const clock = new ManualClock();
    const sent: Record<string, unknown>[] = [];
    const dev = device();
    let events: SocketEvents | undefined;
    const emit = (frame: Record<string, unknown>) => events?.message(JSON.stringify(frame));
    const transport = new Transport("ws://127.0.0.1/ws", (_url, cb) => {
        events = cb;
        return { send(raw) { const req = JSON.parse(raw) as Record<string, unknown>; sent.push(req); return true; }, close() {} };
    }, clock, store);
    const http = new HttpClient<Blob>(() => ({}) as never, clock);
    transport.start();
    emit({ t: "hello", proto: 1, board: "P2", fw: "1.0.0", caps: FENCE_CAPS });
    emit({ t: "caps", cellular: false, caps: FENCE_CAPS });
    const status = (fence?: Record<string, number>) => emit({ t: "status", ...(fence ? { fence } : {}), dev: { uptime_s: 1 } });
    let answered = 0;
    /** Answers every new request via the fake device until the queue is quiet. */
    const pump = async () => {
        for (let round = 0; round < 40; round++) {
            for (let i = 0; i < 8; i++) await Promise.resolve();
            const fresh = sent.slice(answered);
            if (!fresh.length) return;
            answered = sent.length;
            for (const req of fresh) {
                const rep = dev.reply(req);
                if (rep) emit(rep);
                else if (req.t === "cmd") emit({ t: "ack", id: req.id, ok: true });
            }
        }
    };
    return { store, clock, transport, http, sent, dev, emit, status, pump };
}

const page = (s: ReturnType<typeof session>, scope = new Lifecycle()) =>
    mountB({ route: "fence", supported: true, lang: "en", scope, announce: () => {}, store: s.store, clock: s.clock, transport: s.transport, http: s.http })!;
const byText = (root: ParentNode, selector: string, text: string) =>
    Array.from(root.querySelectorAll<HTMLElement>(selector)).find((el) => el.textContent?.trim() === text)!;

it("sends a silent time.sync with epoch_ms on every hello that has caps.fence", async () => {
    const s = session();
    const first = s.sent.find((r) => r.name === "time.sync");
    expect(first).toMatchObject({ t: "cmd", name: "time.sync" });
    const ms = (first!.args as { epoch_ms: number }).epoch_ms;
    expect(ms).toBeGreaterThan(1_704_067_200_000);
    expect(ms).toBeLessThan(3_471_292_800_000);
    await s.pump();
    const before = s.sent.filter((r) => r.name === "time.sync").length;
    s.emit({ t: "hello", proto: 1, board: "P2", fw: "1.0.0", caps: { "gnss.rate": [1] } });
    await s.pump();
    expect(s.sent.filter((r) => r.name === "time.sync")).toHaveLength(before); // 无 caps.fence 不发送
    s.emit({ t: "hello", proto: 1, board: "P2", fw: "1.0.0", caps: FENCE_CAPS });
    await s.pump();
    expect(s.sent.filter((r) => r.name === "time.sync")).toHaveLength(before + 1);
});

it("lists slots, previews the polygon offline, edits and deletes with confirmation", async () => {
    const s = session();
    s.status({ set_ver: 6, profile_rev: 3, alarm: 1, slot: 0 });
    const scope = new Lifecycle();
    const view = page(s, scope);
    document.body.appendChild(view.el);
    await s.pump();
    const rows = view.el.querySelectorAll("[data-card=fx-sl] tbody tr");
    expect(rows).toHaveLength(10);
    expect(rows[0]!.textContent).toContain("Field-A");
    expect(rows[1]!.textContent).toContain("Slot is empty");
    expect(view.el.textContent).toContain("#0 Field-A");
    expect(view.el.querySelector("[data-card=fx-sl]")!.textContent).toContain("6");

    // 打开 slot0：分三页读取 40 点并画出带编号的闭合多边形和比例尺
    byText(rows[0]!, "button", "Open").click();
    await s.pump();
    expect(s.sent.filter((r) => r.name === "fence.get").map((r) => (r.args as { page: number }).page)).toEqual([0, 1, 2]);
    const svg = view.el.querySelector("svg.fx-svg")!;
    expect(svg.querySelectorAll("circle")).toHaveLength(40);
    expect(svg.querySelector("polygon")!.getAttribute("points")!.split(" ")).toHaveLength(40);
    expect(svg.querySelector("line.fx-bar")).not.toBeNull();
    expect(svg.textContent).toMatch(/\d+ (m|km)/);
    expect(svg.querySelectorAll("image,tile")).toHaveLength(0);

    // 名称非法（>16 字节）不发送；合法则 fence.patch
    const nameInp = view.el.querySelector<HTMLInputElement>("[data-card=fx-ed] input[type=text], [data-card=fx-ed] input:not([role=switch])")!;
    const patchCount = () => s.sent.filter((r) => r.name === "fence.patch").length;
    nameInp.value = "工".repeat(6);
    nameInp.dispatchEvent(new Event("change", { bubbles: true }));
    byText(view.el, "[data-card=fx-ed] button", "Save").click();
    await s.pump();
    expect(patchCount()).toBe(0);
    nameInp.value = "Renamed";
    nameInp.dispatchEvent(new Event("change", { bubbles: true }));
    byText(view.el, "[data-card=fx-ed] button", "Save").click();
    await s.pump();
    const patch = s.sent.find((r) => r.name === "fence.patch")!;
    expect(patch.args).toMatchObject({ slot: 0, name: "Renamed", en: 1, warn: 2, type: 0, led: 1, beep: 1, motor: 0 });
    expect(JSON.stringify(patch)).not.toMatch(/lat|lon|pts/);
    expect(s.dev.slots[0]!.name).toBe("Renamed");
    expect(view.el.querySelectorAll("[data-card=fx-sl] tbody tr")[0]!.textContent).toContain("Renamed");
    expect(view.el.querySelector("[data-card=fx-ed] [role=alert]")?.hasAttribute("hidden") ?? true).toBe(true);

    // dup_name 显示在名称字段，且不关闭编辑器
    s.dev.state.patchFail = "dup_name";
    byText(view.el, "[data-card=fx-ed] button", "Save").click();
    await s.pump();
    expect(view.el.querySelector("[data-card=fx-ed]")!.textContent).toContain("Name already in use");
    s.dev.state.patchFail = undefined;

    // 删除需要确认
    byText(view.el, "[data-card=fx-ed] button", "Delete").click();
    expect(s.sent.some((r) => r.name === "fence.del")).toBe(false);
    byText(document.body, ".modal-actions button", "Delete").click();
    await s.pump();
    expect(s.sent.find((r) => r.name === "fence.del")!.args).toEqual({ slot: 0 });
    expect(s.dev.slots[0]).toBeUndefined();
    expect(view.el.querySelectorAll("[data-card=fx-sl] tbody tr")[0]!.textContent).toContain("Slot is empty");
    scope.dispose();
});

it("shows a conflict banner on an external slot change and reloads or overwrites locally", async () => {
    const s = session();
    s.status({ set_ver: 6, profile_rev: 3, alarm: 0, slot: -1 });
    const scope = new Lifecycle();
    const view = page(s, scope);
    document.body.appendChild(view.el);
    await s.pump();
    byText(view.el.querySelectorAll("[data-card=fx-sl] tbody tr")[0]!, "button", "Open").click();
    await s.pump();
    const banner = () => view.el.querySelector("[data-card=fx-ed] .pb-s[hidden]") as HTMLElement | null;
    const hiddenBefore = banner();
    expect(hiddenBefore).not.toBeNull();

    // 另一端（MQTT）修改 slot0：set_ver 与 slot ver 都变
    s.dev.slots[0]!.name = "MQTT-Edit";
    s.dev.slots[0]!.ver += 1;
    s.dev.state.setVer += 1;
    s.status({ set_ver: s.dev.state.setVer, profile_rev: 3, alarm: 0, slot: -1 });
    await s.pump();
    expect(view.el.querySelector("[data-card=fx-ed]")!.textContent).toContain("hanged externally");
    expect(banner()).toBeNull(); // 横幅不再 hidden
    // 本地覆盖：横幅消失，表单仍是旧名称
    byText(view.el, "[data-card=fx-ed] button", "Overwrite").click();
    expect(banner()).not.toBeNull();
    expect(view.el.querySelector<HTMLInputElement>("[data-card=fx-ed] input")!.value).toBe("Field-A");

    // 再次外部修改后选择重新载入：表单换成设备值
    s.dev.slots[0]!.ver += 1;
    s.dev.state.setVer += 1;
    s.status({ set_ver: s.dev.state.setVer, profile_rev: 3, alarm: 0, slot: -1 });
    await s.pump();
    byText(view.el, "[data-card=fx-ed] button", "Reload").click();
    await s.pump();
    expect(view.el.querySelector<HTMLInputElement>("[data-card=fx-ed] input")!.value).toBe("MQTT-Edit");
    expect(banner()).not.toBeNull();
    scope.dispose();
});

it("edits alarm profiles per type, validates custom blink, and flags external revision changes", async () => {
    const s = session();
    s.status({ set_ver: 6, profile_rev: 3, alarm: 0, slot: -1 });
    const scope = new Lifecycle();
    const view = page(s, scope);
    document.body.appendChild(view.el);
    await s.pump();
    const pro = view.el.querySelector("[data-card=fx-pr]")!;
    const selects = pro.querySelectorAll("select");
    expect(selects).toHaveLength(4); // type / mode / sound / blink
    expect(selects[2]!.querySelectorAll("option")).toHaveLength(2); // caps.fence.sounds = 2
    const setSel = (el: HTMLSelectElement, v: string) => { el.value = v; el.dispatchEvent(new Event("change", { bubbles: true })); };
    setSel(selects[0]!, "4");
    setSel(selects[1]!, "3");
    setSel(selects[3]!, "custom");
    const blink = pro.querySelector<HTMLInputElement>('input[type="number"]')!;
    blink.value = "50";
    blink.dispatchEvent(new Event("change", { bubbles: true }));
    byText(pro, "button", "Save").click();
    await s.pump();
    expect(s.sent.some((r) => r.name === "alarm.profile.set")).toBe(false);
    blink.value = "800";
    blink.dispatchEvent(new Event("change", { bubbles: true }));
    byText(pro, "button", "Save").click();
    await s.pump();
    const set = s.sent.find((r) => r.name === "alarm.profile.set")!;
    expect(set.args).toEqual({ type: 4, mode: 3, sound: 0, blink_ms: 800, motor: 0 });
    expect(s.dev.state.profile[4]).toEqual([3, 0, 800, 0]);
    expect(pro.textContent).toContain("4");

    // steady / default 映射到 0 / -1
    setSel(selects[3]!, "steady");
    byText(pro, "button", "Save").click();
    await s.pump();
    expect((s.sent.filter((r) => r.name === "alarm.profile.set").pop()!.args as { blink_ms: number }).blink_ms).toBe(0);

    // 外部修改 profile_rev → 横幅；重新载入把表单恢复为设备值
    s.dev.state.profile[4] = [2, 1, -1, 1];
    s.dev.state.rev += 3;
    s.status({ set_ver: 6, profile_rev: s.dev.state.rev, alarm: 0, slot: -1 });
    await s.pump();
    expect(pro.textContent).toContain("hanged externally");
    byText(pro, "button", "Reload").click();
    expect(selects[1]!.value).toBe("2");
    scope.dispose();
});

it("renders the change log newest first with formatted time, source and a highlighted code 9", async () => {
    const s = session();
    s.dev.state.log = [[5000, "uptime", "web", "patch", 1, 2, 0], [1_800_000_000, "browser", "mqtt", "del", 255, 3, 9]];
    const scope = new Lifecycle();
    const view = page(s, scope);
    document.body.appendChild(view.el);
    await s.pump();
    const rows = view.el.querySelectorAll("[data-card=fx-lg] tbody tr");
    expect(rows).toHaveLength(2);
    expect(rows[0]!.textContent).toContain("2027-01-15 08:00:00");
    expect(rows[0]!.textContent).toContain("browser");
    expect(rows[0]!.textContent).toContain("mqtt");
    expect(rows[0]!.textContent).toContain("All");
    expect(rows[0]!.querySelector(".badge, [class*=badge]")?.textContent).toContain("9");
    expect(rows[1]!.textContent).toContain("+5.0 s");
    expect(rows[1]!.querySelector(".badge, [class*=badge]")).toBeNull();
    scope.dispose();
});

it("mounts without leaking subscriptions or timers and falls back on unsupported devices", async () => {
    const s = session();
    await s.pump();
    const base = s.store.subscriptionCount;
    const timers = s.clock.count;
    for (let i = 0; i < 20; i++) {
        const scope = new Lifecycle();
        const view = page(s, scope);
        document.body.appendChild(view.el);
        await s.pump();
        scope.dispose();
        view.el.remove();
    }
    expect(s.store.subscriptionCount).toBe(base);
    expect(s.clock.count).toBe(timers);
    const plain = session();
    plain.emit({ t: "hello", proto: 1, board: "P2", fw: "1.0.0", caps: { "gnss.rate": [1] } });
    const scope = new Lifecycle();
    const view = mountB({ route: "fence", supported: false, lang: "en", scope, announce: () => {}, store: plain.store, clock: plain.clock, transport: plain.transport, http: plain.http })!;
    expect(view.el.textContent?.length).toBeGreaterThan(0);
    expect(view.el.querySelector("[data-card=fx-sl]")).toBeNull();
    scope.dispose();
});
