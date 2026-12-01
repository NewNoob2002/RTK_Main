// OTA 独占操作跨路由存活。重新接入 Wi-Fi 前只保存待核实的镜像标识。
import type { HttpClient, HttpResult, OtaInfo, RestartReply } from "../core/http";
import { objectValue, type Hello } from "../core/protocol";
import type { Store } from "../core/store";
import type { Transport } from "../core/transport";
import { OTA_HEADER_BYTES, parseOtaHeader } from "./ota-header";

const BOOT_KEY = "rtk.ota.boot";

export interface BootTarget {
    device: string;
    project: string;
    previousPart: string;
    version: string;
}

type Flight =
    | { stage: "idle" }
    | { stage: "uploading"; loaded: number; total: number }
    | { stage: "verifying" | "rollback" }
    | { stage: "accepted"; reply: RestartReply }
    | { stage: "failed"; error: Extract<HttpResult<never>, { kind: "error" }> };

type UploadTransport = Pick<Transport, "suspend" | "resume" | "leave">;
const operations = new WeakMap<Store, FirmwareOperation>();

/** Retains one OTA operation across page remounts. */
export function firmwareOperation(store: Store, http: Pick<HttpClient<Blob>, "upload" | "rollback">,
    transport: UploadTransport): FirmwareOperation {
    const existing = operations.get(store);
    if (existing) return existing;
    const operation = new FirmwareOperation(store, http, transport);
    operations.set(store, operation);
    return operation;
}

/** Reads the pending target only from this browser tab. */
export function bootTarget(): BootTarget | undefined {
    try {
        const value = objectValue(JSON.parse(window.sessionStorage.getItem(BOOT_KEY) ?? "null"));
        if (!value) return undefined;
        const { device, project, previousPart, version } = value;
        if (typeof device === "string" && typeof project === "string" &&
            typeof previousPart === "string" && typeof version === "string") {
            return { device, project, previousPart, version };
        }
    } catch { /* 门户窗口可能禁止存储。 */ }
    return undefined;
}

/** Clears a previous target or records a newly accepted one for a manual reconnect. */
function rememberBoot(target?: BootTarget): void {
    try {
        if (target) window.sessionStorage.setItem(BOOT_KEY, JSON.stringify(target));
        else window.sessionStorage.removeItem(BOOT_KEY);
    } catch { /* 缺少重连证据时不宣称启动已确认。 */ }
}

/** Requires a fresh handshake and a valid running image in a different slot. */
export function bootConfirmed(target: BootTarget, info: OtaInfo, hello?: Pick<Hello, "fw" | "bt_name">): boolean {
    return hello?.bt_name === target.device && hello.fw === target.version &&
        info.running === target.version && info.project === target.project &&
        Boolean(info.part && info.part !== target.previousPart) && info.state === "valid" && info.busy === false;
}

/** Verifies size, both magic values and the exact project bytes before allowing an upload. */
export function checkImage(info: OtaInfo, fileSize: number, header: ArrayBuffer):
    "fwShort" | "fwLarge" | "fwBadFile" | "fwWrongProject" | { version: string } {
    if (fileSize <= OTA_HEADER_BYTES || header.byteLength < OTA_HEADER_BYTES) return "fwShort";
    if (fileSize > info.max) return "fwLarge";
    const parsed = parseOtaHeader(header);
    if (!parsed) return "fwBadFile";
    try {
        if (unescape(encodeURIComponent(info.project)) === String.fromCharCode(...parsed.projectBytes)) {
            return { version: parsed.version };
        }
    } catch { /* JSON 中的孤立代理项不对应合法项目名。 */ }
    return "fwWrongProject";
}

/** Asks the browser to confirm navigation while an upload can still be interrupted. */
function protectUpload(event: BeforeUnloadEvent): void {
    event.preventDefault();
    event.returnValue = true;
}

class FirmwareOperation {
    private readonly listeners = new Set<() => void>();
    private flight: Flight = { stage: "idle" };

    /** Binds HTTP and operation ownership to the application session. */
    constructor(private readonly store: Store, private readonly http: Pick<HttpClient<Blob>, "upload" | "rollback">,
        private readonly transport: UploadTransport) {}

    /** Exposes the operation without retaining the selected file in view state. */
    get state(): Flight { return this.flight; }

    /** Observes the operation until the page is disposed. */
    subscribe(listener: () => void): () => void {
        this.listeners.add(listener);
        return () => { this.listeners.delete(listener); };
    }

    /** Publishes the current phase. */
    private publish(flight: Flight): void {
        this.flight = flight;
        for (const listener of this.listeners) listener();
    }

    /** Uploads or rolls back once, independently of the originating view. */
    async run(info: OtaInfo, version: string, file?: File): Promise<void> {
        if (this.store.get("conn").state !== "online" || info.busy) return;
        const device = this.store.get("hello")?.bt_name;
        const owner = this.store.beginOperation(file ? "ota.uploading" : "ota.rollback");
        if (!owner) return;
        if (file) {
            this.transport.suspend();
            window.addEventListener("beforeunload", protectUpload);
        }
        rememberBoot();
        this.publish(file ? { stage: "uploading", loaded: 0, total: file.size } : { stage: "rollback" });
        const result = await (file ? this.http.upload(file, ({ loaded }) => {
            if (this.flight.stage !== "uploading") return;
            if (loaded >= file.size) {
                this.store.setOperation(owner, "ota.verifying");
                this.publish({ stage: "verifying" });
            } else {
                this.publish({ stage: "uploading", loaded, total: file.size });
            }
        }) : this.http.rollback());

        if (file) window.removeEventListener("beforeunload", protectUpload);
        if (result.kind === "error") {
            this.store.setOperation(owner, "idle");
            if (file) this.transport.resume();
            this.publish({ stage: "failed", error: result });
            return;
        }
        const target = device && version && info.part && (!result.value.version || result.value.version === version)
            ? { device, project: info.project, previousPart: info.part, version } : undefined;
        rememberBoot(target);
        this.store.setOperation(owner, "rebooting");
        this.transport.leave();
        this.publish({ stage: "accepted", reply: result.value });
    }
}
