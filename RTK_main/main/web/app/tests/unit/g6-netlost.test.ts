// @vitest-environment happy-dom
import { afterEach, expect, it, vi } from "vitest";
import { HttpClient } from "../../src/core/http";
import { Lifecycle } from "../../src/core/lifecycle";
import type { Caps } from "../../src/core/protocol";
import { Store } from "../../src/core/store";
import { Transport, type SocketEvents } from "../../src/core/transport";
import { mountA } from "../../src/pages/routes-a";
import { ManualClock } from "../fixtures/manual-clock";

const NETLOST_CAPS = {
    "ind.netlost.enable": [0, 1],
    "ind.netlost.threshold_s": { min: 10, max: 3600 },
    "ind.netlost.beep": [0, 1],
    "ind.netlost.mask": { min: 1, max: 7 },
} as const satisfies Caps;

const BASE_CAPS: Caps = {
    "gnss.rate": [1, 2, 5, 10, 20],
    ...NETLOST_CAPS,
};

const NETLOST_CONFIG = {
    "gnss.rate": 10,
    "factory.sn": "P2A0001",
    "ind.netlost.enable": true,
    "ind.netlost.threshold_s": 300,
    "ind.netlost.beep": false,
    "ind.netlost.mask": 7,
} as const;

afterEach(() => { document.body.textContent = ""; });

/** Creates a system-page harness with an in-memory WebSocket port. */
function harness(options: {
    readonly caps?: Caps;
    readonly config?: Record<string, unknown>;
    readonly lang?: "en" | "zh";
} = {}) {
    const lang = options.lang ?? "en";
    const store = new Store(undefined, lang);
    const clock = new ManualClock();
    const sent: Record<string, unknown>[] = [];
    let events: SocketEvents | undefined;
    const transport = new Transport("ws://127.0.0.1/ws", (_url, cb) => {
        events = cb;
        return {
            send(raw) { sent.push(JSON.parse(raw) as Record<string, unknown>); return true; },
            close() {},
        };
    }, clock, store);
    const http = new HttpClient<Blob>(() => ({}) as never, clock);
    transport.start();
    const emit = (frame: Record<string, unknown>) => events?.message(JSON.stringify(frame));
    emit({ t: "hello", proto: 1, board: "P2", fw: "1.0.0", bt_name: "P2-TEST", console: "dev",
        factory: false, caps: options.caps ?? BASE_CAPS });
    emit({ t: "config", ...(options.config ?? NETLOST_CONFIG) });
    emit({ t: "status" });
    const scope = new Lifecycle();
    const page = mountA({
        route: "system", supported: true, lang, scope, announce: () => {},
        store, clock, transport, http,
    })!;
    document.body.appendChild(page.el);
    return { store, clock, transport, http, sent, emit, page, scope, lang };
}

/** Finds the labeled toggle or checkbox input by its visible text. */
function toggleInput(root: ParentNode, text: string): HTMLInputElement {
    const label = Array.from(root.querySelectorAll<HTMLLabelElement>("label.toggle"))
        .find((item) => item.textContent?.trim() === text);
    if (!label) throw new Error("Missing toggle: " + text);
    return label.querySelector<HTMLInputElement>("input")!;
}

/** Changes a checkbox/switch and fires the shared control event. */
function setChecked(input: HTMLInputElement, checked: boolean): void {
    input.checked = checked;
    input.dispatchEvent(new Event("change", { bubbles: true }));
}

/** Finds the card's native number input. */
function thresholdInput(card: ParentNode): HTMLInputElement {
    return card.querySelector<HTMLInputElement>("input[type='number']")!;
}

/** Finds a card action button by exact visible text. */
function button(root: ParentNode, label: string): HTMLButtonElement {
    const found = Array.from(root.querySelectorAll<HTMLButtonElement>("button"))
        .find((item) => item.textContent?.trim() === label);
    if (!found) throw new Error("Missing button: " + label);
    return found;
}

/** Completes one serial set batch and mirrors the mock config broadcasts. */
async function acknowledge(sent: Record<string, unknown>[], emit: (frame: Record<string, unknown>) => void,
    config: Record<string, unknown>, expected: readonly (readonly [string, string])[]): Promise<void> {
    for (const [key, value] of expected) {
        await vi.waitFor(() => {
            expect(sent.at(-1)).toMatchObject({ t: "set", key, value });
        });
        const request = sent.at(-1)!;
        config[key] = key === "ind.netlost.threshold_s" || key === "ind.netlost.mask"
            ? Number(value) : value === "1";
        emit({ t: "ack", id: request.id, ok: true });
        emit({ t: "config", ...config });
        await Promise.resolve();
        await Promise.resolve();
    }
}

it("renders net-lost values from the device snapshot and maps the link mask bits", () => {
    const { page, scope, transport } = harness();
    try {
        const card = page.el.querySelector<HTMLElement>('[data-card="system-netlost"]')!;
        expect(card.hidden).toBe(false);
        expect(card.querySelector("h2")?.textContent).toContain("Net-lost alarm");
        expect(card.textContent).toContain("Alerts when the selected links stay offline past the threshold.");

        expect(toggleInput(card, "Enable net-lost alarm").getAttribute("aria-checked")).toBe("true");
        expect(thresholdInput(card).value).toBe("300");
        expect(toggleInput(card, "Beep").getAttribute("aria-checked")).toBe("false");
        for (const link of ["PDP", "NTRIP", "MQTT"]) {
            expect(toggleInput(card, link).checked).toBe(true);
        }
        expect(button(card, "Save").disabled).toBe(true);
    } finally {
        scope.dispose();
        transport.leave();
    }
});

it("prevents clearing the last link, saves changed net-lost keys, and confirms the readback", async () => {
    const { page, scope, transport, store, sent, emit } = harness();
    try {
        const card = page.el.querySelector<HTMLElement>('[data-card="system-netlost"]')!;
        const threshold = thresholdInput(card);
        threshold.value = "450";
        threshold.dispatchEvent(new Event("input", { bubbles: true }));
        setChecked(toggleInput(card, "Beep"), true);

        const ntrip = toggleInput(card, "NTRIP");
        const pdp = toggleInput(card, "PDP");
        const mqtt = toggleInput(card, "MQTT");
        setChecked(ntrip, false);
        setChecked(pdp, false);
        expect(store.get("drafts")["ind.netlost.mask"]?.value).toBe("4");

        // 取消最后一个勾选框被拒绝：保持勾选并给出内联错误。
        setChecked(mqtt, false);
        expect(mqtt.checked).toBe(true);
        expect(store.get("drafts")["ind.netlost.mask"]?.value).toBe("4");
        expect(card.textContent).toContain("Select at least one link.");

        setChecked(ntrip, true);
        expect(store.get("drafts")["ind.netlost.mask"]?.value).toBe("6");
        expect(card.textContent).not.toContain("Select at least one link.");

        button(card, "Save").click();
        const live = { ...NETLOST_CONFIG } as Record<string, unknown>;
        await acknowledge(sent, emit, live, [
            ["ind.netlost.threshold_s", "450"],
            ["ind.netlost.beep", "1"],
            ["ind.netlost.mask", "6"],
        ]);
        await vi.waitFor(() => expect(card.textContent).toContain("Saved"));
        expect(store.get("config")["ind.netlost.threshold_s"]).toBe(450);
        expect(store.get("config")["ind.netlost.beep"]).toBe(true);
        expect(store.get("config")["ind.netlost.mask"]).toBe(6);
        expect(store.get("drafts")["ind.netlost.mask"]).toBeUndefined();
        expect(button(card, "Save").disabled).toBe(true);
        expect(toggleInput(card, "PDP").checked).toBe(false);
        expect(toggleInput(card, "NTRIP").checked).toBe(true);
        expect(toggleInput(card, "MQTT").checked).toBe(true);
        expect(thresholdInput(card).value).toBe("450");
        expect(toggleInput(card, "Beep").getAttribute("aria-checked")).toBe("true");
    } finally {
        scope.dispose();
        transport.leave();
    }
});

it("blocks an out-of-range threshold locally without sending a set request", () => {
    const { page, scope, transport, sent } = harness();
    try {
        const card = page.el.querySelector<HTMLElement>('[data-card="system-netlost"]')!;
        const threshold = thresholdInput(card);
        threshold.value = "5";
        threshold.dispatchEvent(new Event("input", { bubbles: true }));
        button(card, "Save").click();
        expect(sent).toHaveLength(0);
        expect(card.textContent).toContain("Invalid value (bad_value)");
    } finally {
        scope.dispose();
        transport.leave();
    }
});

it("shows unavailable fields without defaults when the snapshot omits net-lost keys, then recovers", () => {
    const { page, scope, transport, sent, store, emit } = harness({
        config: { "gnss.rate": 10, "factory.sn": "P2A0001" },
    });
    try {
        const card = page.el.querySelector<HTMLElement>('[data-card="system-netlost"]')!;
        expect(card.hidden).toBe(false);
        const missing = Array.from(card.querySelectorAll<HTMLElement>(".field-unavailable"));
        expect(missing).toHaveLength(4);
        expect(missing.every((item) => !item.hidden && item.textContent?.includes("Unavailable"))).toBe(true);
        expect(thresholdInput(card).value).toBe("");
        expect(thresholdInput(card).closest("[hidden]")).not.toBeNull();
        expect(toggleInput(card, "Enable net-lost alarm").checked).toBe(false);
        expect(button(card, "Save").disabled).toBe(true);
        expect(sent).toHaveLength(0);
        expect(card.textContent).not.toContain("300");

        // 后续 config 帧补齐快照后恢复控件和读回值，不写入默认值。
        emit({ t: "config", ...NETLOST_CONFIG });
        expect(missing.every((item) => item.hidden)).toBe(true);
        expect(thresholdInput(card).value).toBe("300");
        expect(toggleInput(card, "Enable net-lost alarm").checked).toBe(true);
        expect(store.get("config")["ind.netlost.mask"]).toBe(7);
        expect(sent).toHaveLength(0);
    } finally {
        scope.dispose();
        transport.leave();
    }
});

it("uses Chinese copy, hides the card without capabilities, and reports no missing-snapshot error", () => {
    const zh = harness({ lang: "zh", config: { "gnss.rate": 10 } });
    try {
        const card = zh.page.el.querySelector<HTMLElement>('[data-card="system-netlost"]')!;
        expect(card.querySelector("h2")?.textContent).toContain("断网告警");
        expect(card.textContent).toContain("启用断网告警");
        expect(card.textContent).toContain("阈值");
        expect(card.textContent).toContain("蜂鸣");
        expect(card.textContent).toContain("监测链路");
        expect(card.querySelectorAll(".field-unavailable")).toHaveLength(4);
        expect(card.textContent).toContain("不可用");
        expect(zh.sent).toHaveLength(0);
    } finally {
        zh.scope.dispose();
        zh.transport.leave();
    }

    const legacy = harness({ caps: { "gnss.rate": [1, 2, 5, 10, 20] }, config: { "gnss.rate": 10 } });
    try {
        const card = legacy.page.el.querySelector<HTMLElement>('[data-card="system-netlost"]')!;
        expect(card.hidden).toBe(true);
    } finally {
        legacy.scope.dispose();
        legacy.transport.leave();
    }
});
