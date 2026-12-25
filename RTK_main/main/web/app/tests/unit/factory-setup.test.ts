// @vitest-environment happy-dom
import { afterEach, expect, it } from "vitest";
import { HttpClient } from "../../src/core/http";
import { Lifecycle } from "../../src/core/lifecycle";
import { Store } from "../../src/core/store";
import { Transport, type SocketEvents } from "../../src/core/transport";
import { hardwareCard, setupNotice } from "../../src/pages/factory-hw";
import { ManualClock } from "../fixtures/manual-clock";

afterEach(() => { document.body.textContent = ""; });

/** Creates a session whose hello frame may carry a first-configuration reason. */
function session(setup?: string, factory = true) {
    const store = new Store();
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
    emit({
        t: "hello", proto: 1, board: "unknown", fw: "1.0.0", bt_name: "T", console: "dev", factory,
        ...(setup ? { setup } : {}), caps: { "factory.hw_rev": { maxLen: 12 } },
    });
    const http = new HttpClient<Blob>(() => ({}) as never, clock);
    const ctx = { store, transport, http, scope, lang: "zh", announce() {} } as never;
    return { ctx, sent, emit };
}

const settle = async () => { for (let i = 0; i < 4; i += 1) await Promise.resolve(); };

it("shows the first-configuration reason only when the receiver reports one", () => {
    expect(setupNotice(session().ctx).el.hidden).toBe(true);
    const reasons = ["empty", "unsupported", "malformed", "read_error", "pins_disabled", "pins_invalid"] as const;
    const texts = reasons.map((reason) => {
        const notice = setupNotice(session(reason).ctx);
        expect(notice.el.hidden).toBe(false);
        return notice.el.textContent;
    });
    expect(new Set(texts).size).toBe(reasons.length);
    expect(texts[4]).toContain("修改或清除引脚覆盖");
    expect(texts[5]).toContain("修改或清除引脚覆盖");
});

it("asks for a restart once a new PN is read back, without overriding pin setup guidance", () => {
    const blank = session("empty");
    const first = setupNotice(blank.ctx);
    blank.emit({ t: "config", "factory.pn": "" });
    expect(first.el.textContent).not.toContain("PN 已保存");
    blank.emit({ t: "config", "factory.pn": "0000000000000" });
    expect(first.el.textContent).toContain("PN 已保存");

    const wrong = session("unsupported");
    const second = setupNotice(wrong.ctx);
    wrong.emit({ t: "config", "factory.pn": "1121170900030" });
    expect(second.el.textContent).not.toContain("PN 已保存");
    wrong.emit({ t: "config", "factory.pn": "0000000000000" });
    expect(second.el.textContent).toContain("PN 已保存");

    const pins = session("pins_disabled");
    const third = setupNotice(pins.ctx);
    pins.emit({ t: "config", "factory.pn": "1221160311112" });
    expect(third.el.textContent).not.toContain("PN 已保存");
    expect(third.el.textContent).toContain("引脚覆盖");
});

it("writes hw_rev only after a valid edit and follows the device readback", async () => {
    const { ctx, sent, emit } = session("empty");
    const panel = hardwareCard(ctx);
    document.body.append(panel.el);
    emit({ t: "config", "factory.hw_rev": "" });
    const field = panel.el.querySelector("input")!;
    const buttons = panel.el.querySelectorAll("button");
    const write = buttons[buttons.length - 1]!;
    const edit = (value: string) => { field.value = value; field.dispatchEvent(new Event("input")); };
    const writes = () => sent.filter((frame) => frame.key === "factory.hw_rev");

    expect(panel.el.hidden).toBe(false);
    expect(write.disabled).toBe(true);
    edit("V 2");
    expect(write.disabled).toBe(true);
    edit("V2.0");
    expect(write.disabled).toBe(false);
    write.click();
    expect(writes()).toHaveLength(1);
    expect(writes()[0]).toMatchObject({ t: "set", value: "V2.0" });
    emit({ t: "ack", id: writes()[0]!.id, ok: true });
    emit({ t: "config", "factory.hw_rev": "V2.0" });
    await settle();
    expect(panel.el.textContent).toContain("V2.0");
    expect(write.disabled).toBe(true);
});

it("hides the hw_rev editor until the factory area is unlocked", () => {
    expect(hardwareCard(session("empty", false).ctx).el.hidden).toBe(true);
});
