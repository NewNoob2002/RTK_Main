// @vitest-environment happy-dom
import { afterEach, expect, it } from "vitest";
import { sha256Hex, type CaAccepted, type CaInfo, type CaTarget, type HttpClient, type HttpResult } from "../../src/core/http";
import { Lifecycle } from "../../src/core/lifecycle";
import type { Route } from "../../src/core/router";
import { Store } from "../../src/core/store";
import type { Transport } from "../../src/core/transport";
import { certs } from "../../src/pages/certs";
import type { PageContext } from "../../src/pages/context";
import { ManualClock } from "../fixtures/manual-clock";

afterEach(() => { document.body.textContent = ""; });

type CaRequestKind = "info" | "upload" | "delete";

interface DeferredRequest {
    readonly kind: CaRequestKind;
    readonly target: CaTarget;
    resolveOk(info?: Partial<CaInfo>): void;
    resolveError(err?: string, status?: number, code?: number): void;
    reject(reason?: Error): void;
}

const VALID_PEM = "-----BEGIN CERTIFICATE-----\nMIIB\n-----END CERTIFICATE-----\n";

/** Mounts the certificates page on a controllable HTTP client tracking live concurrency. */
function mount() {
    const store = new Store();
    const queue: DeferredRequest[] = [];
    const log: string[] = [];
    let inFlight = 0;
    let maxInFlight = 0;

    /** Tracks one deferred CA request and records peak in-flight concurrency. */
    function track<T>(kind: CaRequestKind, target: CaTarget, okValue: (patch?: Partial<CaInfo>) => T): Promise<HttpResult<T>> {
        log.push(kind + ":" + target);
        inFlight += 1;
        maxInFlight = Math.max(maxInFlight, inFlight);
        return new Promise<HttpResult<T>>((resolve, reject) => {
            let settled = false;
            const release = () => {
                if (settled) return false;
                settled = true;
                inFlight -= 1;
                return true;
            };
            queue.push({
                kind, target,
                resolveOk(patch?: Partial<CaInfo>) {
                    if (release()) resolve({ kind: "ok", value: okValue(patch) });
                },
                resolveError(err = "http_error", status = 500, code?: number) {
                    if (release()) resolve({ kind: "error", err, status, code });
                },
                reject(reason = new Error("transport-failure")) {
                    if (release()) reject(reason);
                },
            });
        });
    }

    const http = {
        getCaInfo(target: CaTarget): Promise<HttpResult<CaInfo>> {
            return track("info", target, (patch) => ({ target, state: "none", ...patch }));
        },
        uploadCa(target: CaTarget): Promise<HttpResult<CaAccepted>> {
            return track("upload", target, () => ({ accepted: true }));
        },
        deleteCa(target: CaTarget): Promise<HttpResult<CaAccepted>> {
            return track("delete", target, () => ({ accepted: true }));
        },
    } as unknown as HttpClient<Blob>;
    const scope = new Lifecycle();
    const ctx: PageContext = {
        route: { page: "system", sub: "certs" } as unknown as Route, supported: true, lang: "en", scope,
        announce: () => {}, store, clock: new ManualClock(), transport: {} as Transport, http,
    };
    store.setConnection({ state: "online" });
    const page = certs(ctx);
    document.body.append(page.el);
    return {
        page, queue, log, store, scope,
        inFlight: () => inFlight,
        maxInFlight: () => maxInFlight,
    };
}

/** Lets promise continuations run. */
async function settle(): Promise<void> {
    for (let i = 0; i < 8; i += 1) await Promise.resolve();
}

/** Selects a valid PEM file in a target card and waits for FileReader preflight to finish. */
async function choosePem(page: HTMLElement, target: CaTarget): Promise<HTMLButtonElement> {
    const card = page.querySelector<HTMLElement>('[data-card="ca-' + target + '"]')!;
    const picker = card.querySelector<HTMLInputElement>('input[type="file"]')!;
    const file = new File([VALID_PEM], "ca.pem", { type: "application/x-pem-file" });
    Object.defineProperty(picker, "files", { value: [file], configurable: true });
    picker.dispatchEvent(new Event("change"));
    const upload = Array.from(card.querySelectorAll<HTMLButtonElement>("button"))
        .find((btn) => btn.textContent?.includes("Upload CA"))!;
    for (let i = 0; i < 50 && upload.disabled; i += 1) {
        await new Promise((resolve) => setTimeout(resolve, 2));
    }
    return upload;
}

/** Finds the Delete CA button inside one target card. */
function deleteButton(page: HTMLElement, target: CaTarget): HTMLButtonElement {
    const card = page.querySelector<HTMLElement>('[data-card="ca-' + target + '"]')!;
    return Array.from(card.querySelectorAll<HTMLButtonElement>("button"))
        .find((btn) => btn.textContent?.includes("Delete CA"))!;
}

/** Clicks the confirmation button inside the open delete dialog. */
function confirmDeleteDialog(page: HTMLElement): void {
    const dialog = page.querySelector<HTMLElement>('[role="dialog"]')!;
    const confirm = Array.from(dialog.querySelectorAll<HTMLButtonElement>("button"))
        .find((btn) => btn.textContent?.includes("Delete CA"))!;
    confirm.click();
}

it("reads the three CA slots one request at a time so the WebSocket keeps its socket", async () => {
    const m = mount();
    await settle();
    expect(m.queue).toHaveLength(1);
    expect(m.inFlight()).toBe(1);
    for (let i = 0; i < 3; i += 1) {
        m.queue.shift()!.resolveOk();
        await settle();
    }
    expect(m.log).toEqual(["info:mqtt", "info:ntrip", "info:http"]);
    expect(m.inFlight()).toBe(0);
    expect(m.maxInFlight()).toBe(1);
    m.scope.dispose();
});

it("collapses overlapping refresh triggers into one follow-up pass without parallel requests", async () => {
    const m = mount();
    await settle();
    m.store.setConnection({ state: "online" });
    m.store.setConnection({ state: "online" });
    await settle();
    expect(m.maxInFlight()).toBe(1);
    while (m.queue.length > 0 && m.log.length < 6) {
        m.queue.shift()!.resolveOk();
        await settle();
    }
    while (m.queue.length > 0) {
        m.queue.shift()!.resolveOk();
        await settle();
    }
    expect(m.maxInFlight()).toBe(1);
    expect(m.inFlight()).toBe(0);
    expect(m.log.length).toBeLessThanOrEqual(6);
    m.scope.dispose();
});

it("does not run concurrent refreshes during upload and post-upload reload", async () => {
    const m = mount();
    await settle();
    for (let i = 0; i < 3; i += 1) {
        m.queue.shift()!.resolveOk();
        await settle();
    }
    expect(m.inFlight()).toBe(0);

    const uploadBtn = await choosePem(m.page.el, "mqtt");
    expect(uploadBtn.disabled).toBe(false);
    uploadBtn.click();
    await settle();

    expect(m.queue).toHaveLength(1);
    expect(m.queue[0]!.kind).toBe("upload");
    expect(m.queue[0]!.target).toBe("mqtt");

    // Connection / operation events during upload must NOT dispatch GET /ca/info concurrently.
    m.store.setConnection({ state: "online" });
    const op = m.store.beginOperation("ota.verifying")!;
    m.store.setOperation(op, "idle");
    await settle();
    expect(m.queue).toHaveLength(1);
    expect(m.inFlight()).toBe(1);
    expect(m.maxInFlight()).toBe(1);

    // Upload succeeds -> runs post-upload GET /ca/info?target=mqtt still exclusively.
    m.queue.shift()!.resolveOk();
    await settle();
    expect(m.queue).toHaveLength(1);
    expect(m.queue[0]!.kind).toBe("info");
    expect(m.queue[0]!.target).toBe("mqtt");
    expect(m.maxInFlight()).toBe(1);

    // Another refresh trigger during post-upload info reload also stays queued.
    m.store.setConnection({ state: "online" });
    await settle();
    expect(m.queue).toHaveLength(1);
    expect(m.maxInFlight()).toBe(1);

    // Drain post-upload info reload + the single coalesced follow-up refresh pass.
    while (m.queue.length > 0) {
        m.queue.shift()!.resolveOk({ state: "valid", cn: "Test CA" });
        await settle();
    }
    expect(m.inFlight()).toBe(0);
    expect(m.maxInFlight()).toBe(1);
    expect(m.log).toEqual([
        "info:mqtt", "info:ntrip", "info:http",
        "upload:mqtt", "info:mqtt",
        "info:mqtt", "info:ntrip", "info:http",
    ]);
    m.scope.dispose();
});

it("does not run concurrent refreshes during delete and queues a single refresh afterwards", async () => {
    const m = mount();
    await settle();
    m.queue.shift()!.resolveOk({ state: "valid", cn: "MQTT CA", size: 512, sha256: "ab".repeat(32) });
    await settle();
    m.queue.shift()!.resolveOk();
    await settle();
    m.queue.shift()!.resolveOk();
    await settle();

    const del = deleteButton(m.page.el, "mqtt");
    expect(del.disabled).toBe(false);
    del.click();
    confirmDeleteDialog(m.page.el);
    await settle();

    expect(m.queue).toHaveLength(1);
    expect(m.queue[0]!.kind).toBe("delete");
    expect(m.queue[0]!.target).toBe("mqtt");

    // Multiple refresh triggers during delete must NOT overlap with POST /ca/delete.
    m.store.setConnection({ state: "online" });
    m.store.setConnection({ state: "online" });
    await settle();
    expect(m.queue).toHaveLength(1);
    expect(m.inFlight()).toBe(1);
    expect(m.maxInFlight()).toBe(1);

    // Delete completes -> single coalesced refresh runs serially.
    while (m.queue.length > 0) {
        m.queue.shift()!.resolveOk();
        await settle();
    }
    expect(m.inFlight()).toBe(0);
    expect(m.maxInFlight()).toBe(1);
    expect(m.log).toEqual([
        "info:mqtt", "info:ntrip", "info:http",
        "delete:mqtt",
        "info:mqtt", "info:ntrip", "info:http",
    ]);
    m.scope.dispose();
});

it("waits for an in-flight refresh request to finish before sending a triggered upload", async () => {
    const m = mount();
    await settle();
    // Initial mqtt info completes; ntrip info is now in flight.
    m.queue.shift()!.resolveOk();
    await settle();
    expect(m.queue).toHaveLength(1);
    expect(m.queue[0]!.target).toBe("ntrip");

    const uploadBtn = await choosePem(m.page.el, "mqtt");
    expect(uploadBtn.disabled).toBe(false);
    uploadBtn.click();
    await settle();

    // Upload must NOT overlap the in-flight ntrip GET /ca/info.
    expect(m.queue).toHaveLength(1);
    expect(m.queue[0]!.kind).toBe("info");
    expect(m.queue[0]!.target).toBe("ntrip");
    expect(m.maxInFlight()).toBe(1);

    // Once ntrip finishes, refresh yields to upload, then resumes a full refresh pass afterwards.
    m.queue.shift()!.resolveOk();
    await settle();
    expect(m.queue).toHaveLength(1);
    expect(m.queue[0]!.kind).toBe("upload");
    expect(m.queue[0]!.target).toBe("mqtt");
    expect(m.maxInFlight()).toBe(1);

    while (m.queue.length > 0) {
        m.queue.shift()!.resolveOk();
        await settle();
    }
    expect(m.inFlight()).toBe(0);
    expect(m.maxInFlight()).toBe(1);
    expect(m.log).toEqual([
        "info:mqtt", "info:ntrip",
        "upload:mqtt", "info:mqtt",
        "info:mqtt", "info:ntrip", "info:http",
    ]);
    m.scope.dispose();
});

it("releases the lock and advances queued requests after rejections and HTTP errors", async () => {
    const m = mount();
    await settle();

    // 1. Reject first info, return HTTP error for second, succeed on third.
    m.queue.shift()!.reject(new Error("boom-info"));
    await settle();
    expect(m.queue).toHaveLength(1);
    expect(m.queue[0]!.target).toBe("ntrip");

    m.queue.shift()!.resolveError("timeout");
    await settle();
    expect(m.queue).toHaveLength(1);
    expect(m.queue[0]!.target).toBe("http");

    m.queue.shift()!.resolveOk({ state: "valid", cn: "HTTP CA", size: 600, sha256: "cd".repeat(32) });
    await settle();
    expect(m.inFlight()).toBe(0);

    // 2. Reject an upload while a refresh is queued; lock must release and follow-up refresh must run.
    const uploadBtn = await choosePem(m.page.el, "mqtt");
    expect(uploadBtn.disabled).toBe(false);
    uploadBtn.click();
    await settle();
    expect(m.queue).toHaveLength(1);
    expect(m.queue[0]!.kind).toBe("upload");

    m.store.setConnection({ state: "online" });
    await settle();
    m.queue.shift()!.reject(new Error("boom-upload"));
    await settle();

    // Follow-up refresh proceeds serially after upload rejection.
    expect(m.queue).toHaveLength(1);
    expect(m.queue[0]!.kind).toBe("info");
    expect(m.queue[0]!.target).toBe("mqtt");
    while (m.queue.length > 0) {
        m.queue.shift()!.resolveOk({ state: "valid", cn: "Recovered CA", size: 500, sha256: "ef".repeat(32) });
        await settle();
    }
    expect(m.inFlight()).toBe(0);
    expect(uploadBtn.disabled).toBe(false);

    // 3. Reject a delete; pending state must clear so subsequent operations are not blocked.
    const del = deleteButton(m.page.el, "mqtt");
    expect(del.disabled).toBe(false);
    del.click();
    confirmDeleteDialog(m.page.el);
    await settle();
    expect(m.queue).toHaveLength(1);
    expect(m.queue[0]!.kind).toBe("delete");

    m.queue.shift()!.reject(new Error("boom-delete"));
    await settle();
    expect(m.inFlight()).toBe(0);
    expect(del.disabled).toBe(false);
    expect(m.maxInFlight()).toBe(1);
    m.scope.dispose();
});

it("previews the selected PEM SHA-256, flags an identical installed CA, and links to protocol pages", async () => {
    const m = mount();
    await settle();
    const expectedSha = sha256Hex(new TextEncoder().encode(VALID_PEM));
    m.queue.shift()!.resolveOk({ state: "valid", cn: "MQTT CA", size: 512, sha256: expectedSha });
    await settle();
    m.queue.shift()!.resolveOk({ state: "none" });
    await settle();
    m.queue.shift()!.resolveOk({ state: "none" });
    await settle();

    await choosePem(m.page.el, "mqtt");
    const mqttCard = m.page.el.querySelector<HTMLElement>('[data-card="ca-mqtt"]')!;
    const codes = Array.from(mqttCard.querySelectorAll<HTMLElement>("code.cert-sha")).map((el) => el.textContent);
    expect(codes).toEqual([expectedSha, expectedSha]);
    expect(mqttCard.textContent).toContain("Same as installed");
    expect(mqttCard.querySelector<HTMLAnchorElement>('a[href="#/network"]')).not.toBeNull();
    expect(m.page.el.querySelector<HTMLAnchorElement>('[data-card="ca-ntrip"] a[href="#/ntrip"]')).not.toBeNull();
    m.scope.dispose();
});
