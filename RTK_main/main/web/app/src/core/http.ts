// OTA HTTP 独立于 WS 队列。状态与进度经注入的 XHR 端口获取。
import type { Clock } from "./lifecycle";
import { boolValue, intValue, objectValue, stringValue } from "./protocol";

const INFO_MS = 5000;
const ROLLBACK_MS = 15000;
const UPLOAD_STALL_MS = 45000;
const UPLOAD_TOTAL_MS = 180000;

export interface UploadProgress {
    readonly loaded: number;
    readonly total: number;
    readonly lengthComputable: boolean;
}
export interface XhrPort<Body> {
    readonly status: number;
    readonly responseText: string;
    timeout: number;
    readonly upload: {
        addEventListener(type: "progress", callback: (progress: UploadProgress) => void): void;
    };
    open(method: "GET" | "POST", path: string, async: true): void;
    setRequestHeader(name: string, value: string): void;
    addEventListener(type: "load" | "timeout" | "error" | "abort", callback: () => void): void;
    send(body?: Body): void;
    abort(): void;
}

export type HttpResult<T> = { readonly kind: "ok"; readonly value: T }
    | { readonly kind: "error"; readonly err: string; readonly status?: number };
export interface OtaInfo {
    readonly running: string;
    readonly project: string;
    readonly max: number;
    readonly other?: string | null;
    readonly part?: string;
    readonly state?: string;
    readonly busy?: boolean;
}
export interface RestartReply {
    readonly rebootMs: number;
    readonly version?: string;
}

/** Validates firmware information returned by the receiver. */
function otaInfo(value: Record<string, unknown>): OtaInfo | undefined {
    const running = stringValue(value.running);
    const project = stringValue(value.project);
    const max = intValue(value.max);
    if (running === undefined || project === undefined || max === undefined || max < 0) return undefined;
    return {
        running, project, max, other: value.other === null ? null : stringValue(value.other),
        part: stringValue(value.part), state: stringValue(value.state), busy: boolValue(value.busy),
    };
}

/** Validates acceptance of an update or rollback, before the reboot occurs. */
function restartReply(value: Record<string, unknown>): RestartReply | undefined {
    if (value.ok !== true) return undefined;
    const delay = intValue(value.reboot_ms);
    return { rebootMs: delay !== undefined && delay > 0 ? delay : 1500, version: stringValue(value.ver) };
}

export class HttpClient<Body> {
    /** Binds same-origin OTA requests to the host's XHR factory. */
    constructor(private readonly createXhr: () => XhrPort<Body>, private readonly clock: Clock) {}

    /** Reads OTA capabilities and installed versions. */
    getOtaInfo(): Promise<HttpResult<OtaInfo>> {
        return this.exchange("GET", "/ota/info", INFO_MS, otaInfo);
    }

    /** Requests rollback exactly once. */
    rollback(): Promise<HttpResult<RestartReply>> {
        return this.exchange("POST", "/ota/rollback", ROLLBACK_MS, restartReply);
    }

    /** Uploads an image exactly once and observes forward byte progress. */
    upload(file: Body, onProgress: (progress: UploadProgress) => void): Promise<HttpResult<RestartReply>> {
        return this.exchange("POST", "/ota", UPLOAD_TOTAL_MS, restartReply, { file, onProgress });
    }

    /** Runs one XHR and settles all completion paths exactly once. */
    private exchange<T>(method: "GET" | "POST", path: string, timeout: number,
        decode: (value: Record<string, unknown>) => T | undefined,
        upload?: { file: Body; onProgress: (progress: UploadProgress) => void },
    ): Promise<HttpResult<T>> {
        return new Promise((resolve) => {
            let done = false;
            let watchdog: number | undefined;
            let loaded = 0;

            /** Cancels the watchdog and publishes the first completion. */
            const finish = (result: HttpResult<T>) => {
                if (done) return;
                done = true;
                if (watchdog !== undefined) this.clock.clear(watchdog);
                resolve(result);
            };

            try {
                const xhr = this.createXhr();
                xhr.open(method, path, true);
                xhr.timeout = timeout;
                xhr.addEventListener("timeout", () => finish({ kind: "error", err: "timeout" }));
                xhr.addEventListener("error", () => finish({ kind: "error", err: "disconnected" }));
                xhr.addEventListener("abort", () => finish({ kind: "error", err: "aborted" }));
                xhr.addEventListener("load", () => {
                    if (done) return;
                    let object: Record<string, unknown> | undefined;
                    try {
                        const value: unknown = JSON.parse(xhr.responseText);
                        object = objectValue(value);
                    } catch { /* HTTP 错误页可能不是 JSON。 */ }
                    const status = xhr.status;
                    const value = status === 200 && object ? decode(object) : undefined;
                    if (value !== undefined) finish({ kind: "ok", value });
                    else finish({ kind: "error", status,
                        err: stringValue(object?.err) ?? (status === 200 ? "bad_json" : "http_error") });
                });
                if (upload) {
                    xhr.setRequestHeader("Content-Type", "application/octet-stream");

                    /** Restarts the stall deadline when the receiver is still receiving bytes. */
                    const armWatchdog = () => {
                        if (watchdog !== undefined) this.clock.clear(watchdog);
                        watchdog = this.clock.set(UPLOAD_STALL_MS, () => {
                            finish({ kind: "error", err: "timeout" });
                            try { xhr.abort(); } catch { /* 终态已发布。 */ }
                        });
                    };
                    xhr.upload.addEventListener("progress", (progress) => {
                        if (done) return;
                        if (progress.loaded > loaded) {
                            loaded = progress.loaded;
                            armWatchdog();
                        }
                        upload.onProgress(progress);
                    });
                    armWatchdog();
                }
                xhr.send(upload?.file);
            } catch {
                finish({ kind: "error", err: "disconnected" });
            }
        });
    }
}
