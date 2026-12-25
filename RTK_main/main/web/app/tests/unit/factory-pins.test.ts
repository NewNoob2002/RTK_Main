// @vitest-environment happy-dom
import { afterEach, describe, expect, it } from "vitest";
import { HttpClient } from "../../src/core/http";
import { Lifecycle } from "../../src/core/lifecycle";
import type { PinItem } from "../../src/core/protocol";
import { Store, type Language } from "../../src/core/store";
import { Transport, type SocketEvents } from "../../src/core/transport";
import { buildPinsPayload, formatPinError, parseGpioInput, pinsCard } from "../../src/pages/factory-pins";
import { ManualClock } from "../fixtures/manual-clock";

afterEach(() => { document.body.textContent = ""; });

/** Creates an isolated WebSocket session with deterministic clock control. */
function makeSession(options: { factory?: boolean; withCap?: boolean; lang?: Language } = {}) {
    const { factory = true, withCap = true, lang = "zh" } = options;
    const store = new Store(undefined, lang);
    const clock = new ManualClock();
    const scope = new Lifecycle();
    const sent: Record<string, unknown>[] = [];
    let events: SocketEvents | undefined;
    const transport = new Transport("ws://127.0.0.1/ws", (_url, cb) => {
        events = cb;
        return {
            send(raw) { sent.push(JSON.parse(raw) as Record<string, unknown>); return true; },
            close() {},
        };
    }, clock, store);
    transport.start();
    const emit = (frame: Record<string, unknown>) => events?.message(JSON.stringify(frame));
    const close = () => events?.close(1006);
    const caps = withCap ? { "factory.pins": { max: 14 } } : {};
    emit({ t: "hello", proto: 1, board: "P2", fw: "1.0.0", bt_name: "T", console: "dev", factory, caps });
    const http = new HttpClient<Blob>(() => ({}) as never, clock);
    const announced: string[] = [];
    const ctx = { store, transport, http, scope, lang, announce: (msg: string) => { announced.push(msg); } } as never;
    return { ctx, store, clock, scope, sent, emit, close, announced };
}

const settle = async () => { for (let i = 0; i < 6; i += 1) await Promise.resolve(); };
const buttonByText = (root: HTMLElement, text: string) =>
    Array.from(root.querySelectorAll("button")).find((btn) => btn.textContent?.includes(text))!;

describe("pin override helpers", () => {
    it("parses GPIO values strictly within 0..39 or empty for default", () => {
        expect(parseGpioInput("")).toBeUndefined();
        expect(parseGpioInput("0")).toBe(0);
        expect(parseGpioInput("39")).toBe(39);
        for (const bad of ["-1", "40", "01", "1a", " 5", "5 "]) {
            expect(parseGpioInput(bad)).toBe("bad");
        }
    });

    it("serializes only entries differing from defaults, including unregistered test board pins", () => {
        const items: readonly PinItem[] = [
            { f: 2, d: 10 },
            { f: 1, d: 9, v: 18 },
            { f: 12, d: -1 },
        ];
        expect(buildPinsPayload(items, { 1: "9", 2: "19", 12: "2" }))
            .toEqual({ ok: true, pins: "2=19,12=2", dirty: true, count: 2 });
        expect(buildPinsPayload(items, { 1: "" }))
            .toEqual({ ok: true, pins: "", dirty: true, count: 0 });
        expect(buildPinsPayload(items, {}))
            .toEqual({ ok: true, pins: "1=18", dirty: false, count: 1 });
        expect(buildPinsPayload(items, { 12: "-1" }))
            .toEqual({ ok: false, bad: [12] });
    });

    it("formats all pin error codes in English and Chinese with target function and GPIO", () => {
        const codes = ["pin_flash", "pin_psram", "pin_input_only", "pin_conflict", "pin_strapping", "pin_unsupported"] as const;
        for (const lang of ["zh", "en"] as const) {
            for (const err of codes) {
                const msg = formatPinError(lang, { kind: "error", err, f: 1, gpio: 10 });
                expect(msg).toContain("gnss.rx");
                expect(msg).toContain("GPIO10");
                expect(msg).toContain("(" + err + ")");
            }
        }
        expect(formatPinError("en", { kind: "error", err: "pin_conflict", f: 99 })).toContain("#99");
        expect(formatPinError("zh", { kind: "error", err: "bad_value" })).toContain("(bad_value)");
        expect(formatPinError("en", { kind: "unknown" })).toContain("Outcome unknown");
    });
});

describe("factory pins card", () => {
    it("hides when locked or when factory.pins capability is absent", () => {
        const locked = makeSession({ factory: false, withCap: true });
        expect(pinsCard(locked.ctx).el.hidden).toBe(true);
        expect(locked.sent).toHaveLength(0);

        const noCap = makeSession({ factory: true, withCap: false });
        expect(pinsCard(noCap.ctx).el.hidden).toBe(true);
        expect(noCap.sent).toHaveLength(0);
    });

    it("loads snapshot on mount, sends only non-default edits, re-reads after save and shows restart hint", async () => {
        const { ctx, sent, emit } = makeSession();
        const panel = pinsCard(ctx);
        document.body.append(panel.el);

        expect(panel.el.hidden).toBe(false);
        expect(sent).toHaveLength(1);
        expect(sent[0]).toMatchObject({ t: "cmd", name: "factory.pins.get" });
        emit({
            t: "factory.pins", id: sent[0]!.id, state: "active", applied: true,
            items: [{ f: 1, d: 9, v: 18 }, { f: 2, d: 10 }, { f: 12, d: -1 }],
        });
        await settle();

        expect(panel.el.textContent).toContain("已生效");
        expect(panel.el.textContent).toContain("已套用");
        expect(panel.el.textContent).toContain("gnss.rx");
        expect(panel.el.textContent).toContain("GPIO9");
        expect(panel.el.textContent).toContain("GPIO18");
        expect(panel.el.textContent).toContain("led");

        const inputs = panel.el.querySelectorAll<HTMLInputElement>("input.pin-in");
        expect(inputs).toHaveLength(3);
        const edit = (index: number, value: string) => {
            inputs[index]!.value = value;
            inputs[index]!.dispatchEvent(new Event("input"));
        };
        // 将 gnss.rx 改为默认值 9（应省略）、gnss.tx 改为 19、led 改为 25。
        edit(0, "9");
        edit(1, "19");
        edit(2, "25");

        const write = buttonByText(panel.el, "写入覆盖");
        expect(write.disabled).toBe(false);
        write.click();
        // 重复点击在途请求不会重复发送。
        write.click();
        expect(sent).toHaveLength(2);
        expect(sent[1]).toMatchObject({ t: "cmd", name: "factory.pins.set", args: { pins: "2=19,12=25", confirm: 0 } });

        emit({ t: "ack", id: sent[1]!.id, ok: true });
        await settle();
        expect(sent).toHaveLength(3);
        expect(sent[2]).toMatchObject({ t: "cmd", name: "factory.pins.get" });
        emit({
            t: "factory.pins", id: sent[2]!.id, state: "pending", applied: false,
            items: [{ f: 1, d: 9 }, { f: 2, d: 10, v: 19 }, { f: 12, d: -1, v: 25 }],
        });
        await settle();

        expect(panel.el.textContent).toContain("待确认");
        expect(panel.el.textContent).toContain("未套用");
        expect(panel.el.textContent).toContain("重启设备后生效");
    });

    it("requires explicit confirmation before resending confirm=1 on pin_strapping", async () => {
        const { ctx, sent, emit } = makeSession();
        const panel = pinsCard(ctx);
        document.body.append(panel.el);
        emit({
            t: "factory.pins", id: sent[0]!.id, state: "none", applied: false,
            items: [{ f: 1, d: 9 }, { f: 2, d: 10 }],
        });
        await settle();

        const inputs = panel.el.querySelectorAll<HTMLInputElement>("input.pin-in");
        inputs[0]!.value = "12";
        inputs[0]!.dispatchEvent(new Event("input"));
        buttonByText(panel.el, "写入覆盖").click();
        expect(sent[1]).toMatchObject({ t: "cmd", name: "factory.pins.set", args: { pins: "1=12", confirm: 0 } });

        emit({ t: "ack", id: sent[1]!.id, ok: false, err: "pin_strapping", f: 1, gpio: 12 });
        await settle();

        const modal = panel.el.querySelector<HTMLElement>(".modal")!;
        expect(modal.hidden).toBe(false);
        expect(modal.textContent).toContain("gnss.rx");
        expect(modal.textContent).toContain("GPIO12");
        expect(sent).toHaveLength(2);

        // 取消不会重发。
        buttonByText(modal, "取消").click();
        expect(modal.hidden).toBe(true);
        expect(sent).toHaveLength(2);

        // 再次提交并确认后才发 confirm=1。
        buttonByText(panel.el, "写入覆盖").click();
        expect(sent[2]).toMatchObject({ t: "cmd", name: "factory.pins.set", args: { pins: "1=12", confirm: 0 } });
        emit({ t: "ack", id: sent[2]!.id, ok: false, err: "pin_strapping", f: 1, gpio: 12 });
        await settle();
        expect(modal.hidden).toBe(false);
        buttonByText(modal, "确认").click();
        await settle();

        expect(sent[3]).toMatchObject({ t: "cmd", name: "factory.pins.set", args: { pins: "1=12", confirm: 1 } });
        emit({ t: "ack", id: sent[3]!.id, ok: true });
        await settle();
        expect(sent[4]).toMatchObject({ t: "cmd", name: "factory.pins.get" });
        emit({
            t: "factory.pins", id: sent[4]!.id, state: "pending", applied: false,
            items: [{ f: 1, d: 9, v: 12 }, { f: 2, d: 10 }],
        });
        await settle();
        expect(panel.el.textContent).toContain("重启设备后生效");
    });

    it("supports single-row reset, clear all, error highlighting, timeout and disconnect cleanup", async () => {
        const { ctx, clock, sent, emit, close } = makeSession({ lang: "en" });
        const panel = pinsCard(ctx);
        document.body.append(panel.el);
        emit({
            t: "factory.pins", id: sent[0]!.id, state: "disabled", applied: false,
            items: [{ f: 1, d: 9, v: 18 }, { f: 2, d: 10 }],
        });
        await settle();

        // 校验失败标注具体功能与 GPIO 并标红输入框。
        const inputs = panel.el.querySelectorAll<HTMLInputElement>("input.pin-in");
        inputs[1]!.value = "6";
        inputs[1]!.dispatchEvent(new Event("input"));
        buttonByText(panel.el, "Write overrides").click();
        emit({ t: "ack", id: sent[1]!.id, ok: false, err: "pin_flash", f: 2, gpio: 6 });
        await settle();
        expect(panel.el.textContent).toContain("Flash pin cannot be used");
        expect(panel.el.textContent).toContain("gnss.tx");
        expect(panel.el.textContent).toContain("GPIO6");
        expect(inputs[1]!.getAttribute("aria-invalid")).toBe("true");

        // 逐项恢复默认。
        const rowResets = panel.el.querySelectorAll<HTMLButtonElement>("tbody button");
        rowResets[0]!.click();
        expect(inputs[0]!.value).toBe("");

        // 全部清除发送空串并回读。
        buttonByText(panel.el, "Clear all").click();
        expect(sent[2]).toMatchObject({ t: "cmd", name: "factory.pins.set", args: { pins: "", confirm: 0 } });
        emit({ t: "ack", id: sent[2]!.id, ok: true });
        await settle();
        emit({
            t: "factory.pins", id: sent[3]!.id, state: "none", applied: false,
            items: [{ f: 1, d: 9 }, { f: 2, d: 10 }],
        });
        await settle();
        expect(panel.el.textContent).toContain("Pin overrides cleared");
        expect(buttonByText(panel.el, "Clear all").disabled).toBe(true);

        // 超时处理。
        buttonByText(panel.el, "Refresh").click();
        clock.advance(3000);
        await settle();
        expect(panel.el.textContent).toContain("Outcome unknown");

        // 断线自动隐藏卡片并取消弹窗。
        close();
        await settle();
        expect(panel.el.hidden).toBe(true);
    });

    it("handles empty board items, readback failure after save, and strapping cancel on disconnect", async () => {
        const { ctx, sent, emit, close } = makeSession();
        const panel = pinsCard(ctx);
        document.body.append(panel.el);

        emit({ t: "factory.pins", id: sent[0]!.id, state: "invalid", applied: false, items: [] });
        await settle();
        expect(panel.el.textContent).toContain("记录无效");
        expect(panel.el.textContent).toContain("无可覆盖引脚");
        expect(buttonByText(panel.el, "写入覆盖").disabled).toBe(true);
        expect(buttonByText(panel.el, "全部清除").disabled).toBe(false);

        // 清除成功但回读失败时提示已保存但回读失败。
        buttonByText(panel.el, "全部清除").click();
        emit({ t: "ack", id: sent[1]!.id, ok: true });
        await settle();
        emit({ t: "ack", id: sent[2]!.id, ok: false, err: "failed" });
        await settle();
        expect(panel.el.textContent).toContain("回读失败");

        // 重新刷新拿回列表，触发 strapping 弹窗后断线应自动关闭弹窗。
        buttonByText(panel.el, "刷新").click();
        emit({ t: "factory.pins", id: sent[3]!.id, state: "none", applied: false, items: [{ f: 1, d: 9 }] });
        await settle();
        const field = panel.el.querySelector<HTMLInputElement>("input.pin-in")!;
        field.value = "0";
        field.dispatchEvent(new Event("input"));
        buttonByText(panel.el, "写入覆盖").click();
        emit({ t: "ack", id: sent[4]!.id, ok: false, err: "pin_strapping", f: 1, gpio: 0 });
        await settle();
        const modal = panel.el.querySelector<HTMLElement>(".modal")!;
        expect(modal.hidden).toBe(false);
        close();
        await settle();
        expect(modal.hidden).toBe(true);
        expect(panel.el.hidden).toBe(true);
    });
});
