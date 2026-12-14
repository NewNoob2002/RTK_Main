// OTA HTTP 独立于 WS 队列。状态与进度经注入的 XHR 端口获取。
import type { Clock } from "./lifecycle";
import { boolValue, intValue, objectValue, stringValue } from "./protocol";

const INFO_MS = 5000;
const ROLLBACK_MS = 15000;
const UPLOAD_STALL_MS = 45000;
const UPLOAD_TOTAL_MS = 180000;
const CA_MS = 15000;

const SHA256_K = new Uint32Array([
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
]);

/** Computes SHA-256 without WebCrypto, which plain-HTTP origins do not expose. */
export function sha256Hex(data: Uint8Array): string {
    const padded = new Uint8Array((((data.length + 9) + 63) >> 6) << 6);
    padded.set(data);
    padded[data.length] = 0x80;
    const view = new DataView(padded.buffer);
    view.setUint32(padded.length - 8, Math.floor(data.length / 536870912));
    view.setUint32(padded.length - 4, (data.length * 8) >>> 0);
    const h = new Uint32Array([
        0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
    ]);
    const w = new Uint32Array(64);
    for (let offset = 0; offset < padded.length; offset += 64) {
        for (let i = 0; i < 16; i += 1) w[i] = view.getUint32(offset + i * 4);
        for (let i = 16; i < 64; i += 1) {
            const x = w[i - 15]!;
            const y = w[i - 2]!;
            const s0 = ((x >>> 7) | (x << 25)) ^ ((x >>> 18) | (x << 14)) ^ (x >>> 3);
            const s1 = ((y >>> 17) | (y << 15)) ^ ((y >>> 19) | (y << 13)) ^ (y >>> 10);
            w[i] = (w[i - 16]! + s0 + w[i - 7]! + s1) >>> 0;
        }
        let a = h[0]!, b = h[1]!, c = h[2]!, d = h[3]!, e = h[4]!, f = h[5]!, g = h[6]!, k = h[7]!;
        for (let i = 0; i < 64; i += 1) {
            const s1 = ((e >>> 6) | (e << 26)) ^ ((e >>> 11) | (e << 21)) ^ ((e >>> 25) | (e << 7));
            const ch = (e & f) ^ (~e & g);
            const t1 = (k + s1 + ch + SHA256_K[i]! + w[i]!) >>> 0;
            const s0 = ((a >>> 2) | (a << 30)) ^ ((a >>> 13) | (a << 19)) ^ ((a >>> 22) | (a << 10));
            const maj = (a & b) ^ (a & c) ^ (b & c);
            const t2 = (s0 + maj) >>> 0;
            k = g;
            g = f;
            f = e;
            e = (d + t1) >>> 0;
            d = c;
            c = b;
            b = a;
            a = (t1 + t2) >>> 0;
        }
        h[0] = (h[0]! + a) >>> 0;
        h[1] = (h[1]! + b) >>> 0;
        h[2] = (h[2]! + c) >>> 0;
        h[3] = (h[3]! + d) >>> 0;
        h[4] = (h[4]! + e) >>> 0;
        h[5] = (h[5]! + f) >>> 0;
        h[6] = (h[6]! + g) >>> 0;
        h[7] = (h[7]! + k) >>> 0;
    }
    let out = "";
    for (let i = 0; i < 8; i += 1) out += ("00000000" + h[i]!.toString(16)).slice(-8);
    return out;
}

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
    send(body?: Body | string): void;
    abort(): void;
}

export type HttpResult<T> = { readonly kind: "ok"; readonly value: T }
    | { readonly kind: "error"; readonly err: string; readonly status?: number; readonly code?: number; readonly retryAfter?: number };

export interface AuthMe {
    readonly user: string;
    readonly defaultPassword: boolean;
    readonly safeDefaults: boolean;
}

/** Decodes the receiver account status independently of the WS session. */
function authMe(value: Record<string, unknown>): AuthMe | undefined {
    const { user, default_pw, safe_defaults } = value;
    return value.ok === true && typeof user === "string" &&
        typeof default_pw === "boolean" && typeof safe_defaults === "boolean"
        ? { user, defaultPassword: default_pw, safeDefaults: safe_defaults } : undefined;
}

/** Accepts a successful auth mutation response. */
function authAccepted(value: Record<string, unknown>): true | undefined {
    return value.ok === true ? true : undefined;
}

export type CaTarget = "mqtt" | "ntrip" | "http";
export const CA_TARGETS: readonly CaTarget[] = ["mqtt", "ntrip", "http"];
export type CaState = "none" | "valid" | "expired" | "time_unknown";
export interface CaInfo {
    readonly target: CaTarget;
    readonly state: CaState;
    readonly size?: number;
    readonly sha256?: string;
    readonly notAfter?: string;
    readonly cn?: string;
}
export interface CaAccepted { readonly accepted: true; }
export interface OtaInfo {
    readonly running: string;
    readonly project: string;
    readonly max: number;
    readonly other?: string | null;
    readonly part?: string;
    readonly state?: string;
    readonly busy?: boolean;
    readonly git?: string;
    readonly build?: string;
    readonly otherBuild?: string | null;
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
        git: stringValue(value.git), build: stringValue(value.build),
        otherBuild: value.other_build === null ? null : stringValue(value.other_build),
    };
}

/** Validates acceptance of an update or rollback, before the reboot occurs. */
function restartReply(value: Record<string, unknown>): RestartReply | undefined {
    if (value.ok !== true) return undefined;
    const delay = intValue(value.reboot_ms);
    return { rebootMs: delay !== undefined && delay > 0 ? delay : 1500, version: stringValue(value.ver) };
}

/** Decodes CA metadata for the requested target, including the empty state. */
function caInfo(target: CaTarget, value: Record<string, unknown>): CaInfo | undefined {
    if (value.ok !== true || stringValue(value.target) !== target) return undefined;
    const state = stringValue(value.state);
    if (state !== "none" && state !== "valid" && state !== "expired" && state !== "time_unknown") return undefined;
    if (state === "none") return { target, state };
    return {
        target, state, size: intValue(value.size), sha256: stringValue(value.sha256),
        notAfter: stringValue(value.not_after), cn: stringValue(value.cn),
    };
}

/** Treats a successful CA write or delete as a settled acknowledgement. */
function caAccepted(value: Record<string, unknown>): CaAccepted | undefined {
    return value.ok === true ? { accepted: true } : undefined;
}

export class HttpClient<Body> {
    private caBusy = false;
    private readonly caWaiters: (() => boolean)[] = [];

    /** Binds same-origin OTA requests to the host's XHR factory. */
    constructor(private readonly createXhr: () => XhrPort<Body>, private readonly clock: Clock,
        private readonly onUnauthorized?: () => void) {}

    /** Reads the current cookie-authenticated account. */
    getAuthMe(): Promise<HttpResult<AuthMe>> {
        return this.exchange("GET", "/auth/me", INFO_MS, authMe);
    }

    /** Invalidates the current session and clears its cookie. */
    logout(): Promise<HttpResult<true>> {
        return this.exchange("POST", "/auth/logout", INFO_MS, authAccepted);
    }

    /** Changes only the current account password and receives a rotated cookie. */
    changePassword(oldPass: string, newPass: string): Promise<HttpResult<true>> {
        return this.exchange("POST", "/auth/password", INFO_MS, authAccepted, undefined,
            JSON.stringify({ old: oldPass, new: newPass }));
    }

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

    /** Reads one target's CA metadata without exposing the stored PEM. */
    getCaInfo(target: CaTarget): Promise<HttpResult<CaInfo>> {
        return this.enqueueCa(() =>
            this.exchange("GET", "/ca/info?target=" + target, INFO_MS, (value) => caInfo(target, value)));
    }

    /** Uploads one PEM bundle with an optional digest the receiver can verify. */
    uploadCa(target: CaTarget, pem: Body, digest: string): Promise<HttpResult<CaAccepted>> {
        return this.enqueueCa(() => this.exchange("POST", "/ca?target=" + target, CA_MS, caAccepted, {
            file: pem, onProgress: () => {}, headers: {
                "Content-Type": "application/x-pem-file", "X-Ca-Sha256": digest,
            },
        }));
    }

    /** Deletes one target's stored CA after the caller confirms. */
    deleteCa(target: CaTarget): Promise<HttpResult<CaAccepted>> {
        return this.enqueueCa(() => this.exchange("POST", "/ca/delete?target=" + target, INFO_MS, caAccepted));
    }

    /** Serializes CA HTTP requests so at most one CA XHR is in flight per client. */
    private enqueueCa<T>(task: () => Promise<T>): Promise<T> {
        return new Promise<T>((resolve, reject) => {
            this.caWaiters.push(() => {
                let result: Promise<T>;
                try {
                    result = task();
                } catch (error) {
                    reject(error);
                    return false;
                }
                result.then(
                    (value) => { resolve(value); this.caBusy = false; this.drainCa(); },
                    (error: unknown) => { reject(error); this.caBusy = false; this.drainCa(); },
                );
                return true;
            });
            if (!this.caBusy) this.drainCa();
        });
    }

    /** Dispatches queued CA requests strictly one at a time without recursion. */
    private drainCa(): void {
        while (!this.caBusy && this.caWaiters.length > 0) {
            this.caBusy = true;
            const next = this.caWaiters.shift()!;
            if (!next()) this.caBusy = false;
        }
    }

    /** Runs one XHR and settles all completion paths exactly once. */
    private exchange<T>(method: "GET" | "POST", path: string, timeout: number,
        decode: (value: Record<string, unknown>) => T | undefined,
        upload?: { file: Body; onProgress: (progress: UploadProgress) => void;
            headers?: Readonly<Record<string, string>> },
        json?: string,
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
                    else {
                        const retryAfter = intValue(object?.retry_after);
                        finish({ kind: "error", status, code: intValue(object?.code),
                            err: stringValue(object?.err) ?? (status === 200 ? "bad_json" : "http_error"),
                            ...(retryAfter === undefined ? {} : { retryAfter }) });
                    }
                    if (status === 401) this.onUnauthorized?.();
                });
                if (upload) {
                    const headers = upload.headers ?? {};
                    const hasContentType = Object.keys(headers).some((name) => name.toLowerCase() === "content-type");
                    if (!hasContentType) xhr.setRequestHeader("Content-Type", "application/octet-stream");
                    for (const [name, value] of Object.entries(headers)) xhr.setRequestHeader(name, value);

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
                if (json !== undefined) xhr.setRequestHeader("Content-Type", "application/json");
                xhr.send(json ?? upload?.file);
            } catch {
                finish({ kind: "error", err: "disconnected" });
            }
        });
    }
}
