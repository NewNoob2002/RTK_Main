// 会话、设备确认值与界面编辑状态分开管理。
import { isCellularSetting, settingError } from "./caps";
import type { Caps, Catalog, Hello, Pos, Sats, StatusGroups, Values } from "./protocol";
import { settingFor, type ClearBy, type SettingValue } from "../schema/settings";

export type Conn = Readonly<{
    state: "connecting" | "online" | "offline" | "left";
    retryMs?: number;
    reason?: string;
}>;
export type Theme = "light" | "dark" | "system";
export type Language = "en" | "zh";
export type Operation = "idle" | "ota.uploading" | "ota.verifying" | "ota.rollback" | "rebooting" | "resetting";
export type Pending = Readonly<{ value?: string; reqId: number; clearBy: ClearBy; accepted?: boolean }>;
export type Draft = Readonly<{ value: string; baseline?: SettingValue; deviceChanged: boolean; invalidated?: boolean }>;

export interface Preferences {
    get(key: string): string | null;
    set(key: string, value: string): void;
    remove(key: string): void;
}

type Entries<T> = Readonly<Record<string, T>>;
interface Slices {
    conn: Conn;
    hello: Hello | undefined;
    caps: Caps;
    config: Values;
    status: StatusGroups;
    telemetry: Readonly<{ sats?: Sats; pos?: Pos }>;
    pending: Entries<Pending>;
    drafts: Entries<Draft>;
    catalog: Catalog | undefined;
    table: readonly string[] | undefined;
    op: Operation;
    ui: Readonly<{ theme: Theme; lang: Language; route: string; cards: Entries<boolean> }>;
    factory: boolean;
}
type Slice = keyof Slices;

/** Copies a dictionary without retaining inherited keys. */
function copyEntries<T>(entries: Entries<T>): Record<string, T> {
    return Object.assign(Object.create(null) as Record<string, T>, entries);
}

/** Compares confirmed scalar values and the write-only password marker. */
function sameValue(left: SettingValue | undefined, right: SettingValue | undefined): boolean {
    if (typeof left === "object" && typeof right === "object") return left.set === right.set;
    return left === right;
}

/** Identifies the two fields which bind an NTRIP source-table result. */
function casterKey(key: string): boolean {
    return key === "ntrip.host" || key === "ntrip.port";
}

/** Detects changes in the advertised domain instead of comparing frame object identities. */
function changedCap(previous: Caps, current: Caps, key: string): boolean {
    return JSON.stringify(previous[key]) !== JSON.stringify(current[key]);
}

/** Checks whether the latest whitelist already reflects an add or delete. */
function whitelistConfirms(key: string, edit: Pending, whitelist: readonly string[] | undefined): boolean {
    if (edit.clearBy !== "status:bt" || edit.value === undefined || !whitelist) return false;
    const target = edit.value.toUpperCase();
    const present = whitelist.some((mac) => mac.toUpperCase() === target);
    return key === "bt.wl.add" ? present : key === "bt.wl.del" && !present;
}

/** Checks a stored theme preference. */
export function isTheme(value: unknown): value is Theme {
    return value === "light" || value === "dark" || value === "system";
}

export class Store {
    private readonly listeners = new Map<Slice, Set<() => void>>();
    private readonly state: Slices;
    private gnssCaps: Caps = {};
    private cellularCaps: Caps = {};
    private cellularCapsSeen = false;
    private firstConfig = true;
    private catalogRequest?: { id: number; edits: [string, Pending][] };
    private casterRevision = 0;
    private gnssCapsVersion = 0;
    private configFrames = 0;
    private opOwner: symbol | undefined;

    /** Creates an isolated store and reads browser preferences through a port. */
    constructor(private readonly preferences?: Preferences, defaultLanguage: Language = "en") {
        const theme = this.readPreference("rtk.theme");
        const lang = this.readPreference("rtk.lang");
        this.state = {
            conn: { state: "connecting" }, hello: undefined, caps: {}, config: {}, status: {}, telemetry: {},
            pending: {}, drafts: {}, catalog: undefined, table: undefined, op: "idle", factory: false,
            ui: { theme: isTheme(theme) ? theme : "system", lang: lang === "en" || lang === "zh" ? lang : defaultLanguage,
                route: "overview", cards: {} },
        };
    }

    /** Returns the current immutable view of one slice. */
    get<K extends Slice>(slice: K): Slices[K] {
        return this.state[slice];
    }

    /** Subscribes to later changes to a slice and returns the disposer. */
    subscribe<K extends Slice>(slice: K, listener: (value: Slices[K]) => void): () => void {
        const listeners = this.listeners.get(slice) ?? new Set<() => void>();
        const notify = () => listener(this.get(slice));
        listeners.add(notify);
        this.listeners.set(slice, listeners);
        return () => { listeners.delete(notify); };
    }

    /** Counts active subscriptions for development diagnostics. */
    get subscriptionCount(): number {
        let count = 0;
        for (const listeners of this.listeners.values()) count += listeners.size;
        return count;
    }

    /** Publishes a coherent update before notifying slice subscribers. */
    private update(patch: Partial<Slices>): void {
        const keys = (Object.keys(patch) as Slice[]).filter((key) => patch[key] !== this.state[key]);
        Object.assign(this.state, patch);
        for (const key of keys) this.listeners.get(key)?.forEach((listener) => listener());
    }

    /** Publishes a connection transition. */
    setConnection(conn: Conn): void {
        this.update({ conn });
    }

    /** Starts a new session, waiting for the separate cellular capability bucket. */
    beginSession(hello: Hello): void {
        const previousGnssCaps = this.gnssCaps;
        this.gnssCaps = hello.caps ?? {};
        this.cellularCapsSeen = false;
        this.firstConfig = true;
        this.catalogRequest = undefined;
        this.casterRevision++;
        this.gnssCapsVersion++;
        this.update({
            hello, factory: hello.factory === true, status: {}, telemetry: {}, config: {}, pending: {},
            catalog: undefined, table: undefined, caps: this.gnssCaps,
            drafts: this.validateDrafts(this.gnssCaps, (key) =>
                !isCellularSetting(key) && changedCap(previousGnssCaps, this.gnssCaps, key)),
            conn: { state: "online" },
        });
    }

    /** Clears state that must not outlive a WebSocket session. */
    endSession(conn: Conn): void {
        this.catalogRequest = undefined;
        this.casterRevision++;
        this.update({ conn, status: {}, telemetry: {}, pending: {}, factory: false, catalog: undefined, table: undefined });
    }

    /** Replaces the corresponding stream snapshot without merging fields from old frames. */
    applyTelemetry(frame: Sats | Pos): void {
        this.update({ telemetry: { ...this.state.telemetry, [frame.t]: frame } });
    }

    /** Replaces one capability bucket and publishes the combined view. */
    applyCaps(caps: Caps, cellular: boolean): void {
        const previous = cellular ? this.cellularCaps : this.gnssCaps;
        if (cellular) {
            this.cellularCaps = caps;
            this.cellularCapsSeen = true;
        } else {
            this.gnssCaps = caps;
            this.gnssCapsVersion++;
        }
        const merged = { ...this.gnssCaps, ...(this.cellularCapsSeen && this.cellularCaps) };
        const drafts = this.validateDrafts(merged, (key) =>
            isCellularSetting(key) === cellular && changedCap(previous, caps, key));
        this.update({ caps: merged, drafts });
    }

    /** Applies confirmed configuration while retaining form edits and their baselines. */
    applyConfig(config: Values): void {
        this.configFrames++;
        const pending = copyEntries(this.state.pending);
        for (const key of Object.keys(config)) {
            const edit = pending[key];
            if (edit?.accepted && edit.clearBy === "config") delete pending[key];
        }
        // 蜂窝 caps 在首个 config 前发送。此时才能确认设备没有蜂窝能力。
        let currentDrafts = this.state.drafts;
        if (this.firstConfig && !this.cellularCapsSeen) {
            currentDrafts = this.validateDrafts(this.state.caps, (key) =>
                isCellularSetting(key) && changedCap(this.cellularCaps, {}, key));
            this.cellularCaps = {};
        }
        this.firstConfig = false;
        const drafts = copyEntries(currentDrafts);
        for (const [key, draft] of Object.entries(drafts)) {
            if (!draft.invalidated) drafts[key] = { ...draft, deviceChanged: !sameValue(draft.baseline, config[key]) };
        }
        const casterChanged = ["ntrip.host", "ntrip.port"].some((key) => !sameValue(this.state.config[key], config[key]));
        if (casterChanged) this.casterRevision++;
        this.update({ config, pending, drafts, ...(casterChanged && { table: undefined }) });
    }

    /** Replaces each supplied status group and confirms acknowledged whitelist edits. */
    applyStatus(groups: StatusGroups): void {
        const whitelist = groups.bt?.whitelist;
        const pending = copyEntries(this.state.pending);
        if (whitelist) {
            for (const key of ["bt.wl.add", "bt.wl.del"]) {
                const edit = pending[key];
                if (edit?.accepted && whitelistConfirms(key, edit, whitelist)) {
                    delete pending[key];
                }
            }
        }
        this.update({ status: { ...this.state.status, ...groups }, pending });
    }

    /** Sets or replaces a dirty edit, recording the confirmed value it started from. */
    editDraft(key: string, value: string): void {
        if (!settingFor(key)) return;
        const current = this.state.drafts[key];
        const baseline = current && !current.invalidated ? current.baseline : this.state.config[key];
        const draft = { value, baseline, deviceChanged: !sameValue(baseline, this.state.config[key]) };
        const invalidateTable = casterKey(key) && (current?.value !== value || current.invalidated);
        if (invalidateTable) this.casterRevision++;
        this.update({ drafts: { ...this.state.drafts, [key]: draft }, ...(invalidateTable && { table: undefined }) });
    }

    /** Removes a saved or explicitly discarded draft. */
    discardDraft(key: string): void {
        if (!Object.prototype.hasOwnProperty.call(this.state.drafts, key)) return;
        const drafts = copyEntries(this.state.drafts);
        delete drafts[key];
        this.update({ drafts });
    }

    /** Discards unsupported values and leaves a marker the form can explain. */
    private validateDrafts(caps: Caps, affected: (key: string) => boolean): Entries<Draft> {
        let drafts: Record<string, Draft> | undefined;
        for (const [key, draft] of Object.entries(this.state.drafts)) {
            if (draft.invalidated || !affected(key)) continue;
            if (settingError(caps, this.state.catalog, key, draft.value)) {
                drafts ??= copyEntries(this.state.drafts);
                drafts[key] = { value: "", deviceChanged: false, invalidated: true };
            }
        }
        return drafts ?? this.state.drafts;
    }

    /** Returns the display value, without exposing write-only values. */
    displayValue(key: string): SettingValue | undefined {
        return this.state.pending[key]?.value ?? this.state.config[key];
    }

    /** Records a transmitted setting and the event that will confirm it. */
    beginPending(key: string, value: string, reqId: number, clearBy: ClearBy): void {
        this.update({ pending: { ...this.state.pending, [key]: {
            reqId, clearBy, value: clearBy === "ack" ? undefined : value,
        } } });
    }

    /** Resolves the ACK phase and ignores responses for superseded pending entries. */
    finishPending(key: string, reqId: number, accepted: boolean): void {
        const edit = this.state.pending[key];
        if (edit?.reqId !== reqId) return;
        const pending = copyEntries(this.state.pending);
        if (!accepted || edit.clearBy === "ack" || whitelistConfirms(key, edit, this.state.status.bt?.whitelist)) {
            delete pending[key];
        }
        else pending[key] = { ...edit, accepted: true };
        this.update({ pending });
    }

    /** Records the output edits covered by an already-sent catalog request. */
    beginCatalog(reqId: number): void {
        this.catalogRequest = { id: reqId, edits: Object.entries(this.state.pending)
            .filter(([, edit]) => edit.clearBy === "catalog" && edit.accepted) };
    }

    /** Publishes a catalog and clears only output edits covered by this response. */
    applyCatalog(catalog: Catalog, reqId: number): void {
        const pending = copyEntries(this.state.pending);
        if (this.catalogRequest?.id === reqId) {
            for (const [key, edit] of this.catalogRequest.edits) {
                if (pending[key]?.reqId === edit.reqId) delete pending[key];
            }
            this.catalogRequest = undefined;
        }
        this.update({ catalog, pending });
    }

    /** Captures the generation of the caster when a table request is sent. */
    get tableRevision(): number {
        return this.casterRevision;
    }

    /** Counts device config frames; store notifications alone do not imply a new frame. */
    get configRevision(): number {
        return this.configFrames;
    }

    /** Counts ordinary (non-cellular) capability updates for catalog coordination. */
    get gnssCapsRevision(): number {
        return this.gnssCapsVersion;
    }

    /** Applies a table response only if the caster stayed unchanged. */
    applyTable(mounts: readonly string[], revision: number): void {
        if (revision === this.casterRevision) this.update({ table: mounts });
    }

    /** Updates the session-scoped factory lock after an unlock reply. */
    setFactory(unlocked: boolean): void {
        this.update({ factory: unlocked });
    }

    /** Claims the exclusive operation slot and returns its ownership token. */
    beginOperation(op: Exclude<Operation, "idle">): symbol | undefined {
        if (this.opOwner !== undefined) return undefined;
        const owner = Symbol();
        this.opOwner = owner;
        this.update({ op });
        return owner;
    }

    /** Allows only the current owner to transition or release its operation. */
    setOperation(owner: symbol, op: Operation): boolean {
        if (this.opOwner !== owner) return false;
        if (op === "idle") this.opOwner = undefined;
        this.update({ op });
        return true;
    }

    /** Reads a preference or falls back when browser storage is unavailable. */
    private readPreference(key: string): string | null {
        try { return this.preferences?.get(key) ?? null; } catch { return null; }
    }

    /** Persists a UI preference without interrupting the active session. */
    private writePreference(key: string, value?: string): void {
        try {
            if (value === undefined) this.preferences?.remove(key);
            else this.preferences?.set(key, value);
        } catch { /* 门户窗口可能禁用存储，界面仍保留内存状态。 */ }
    }

    /** Applies and saves the three-state theme. */
    setTheme(theme: Theme): void {
        this.writePreference("rtk.theme", theme);
        this.update({ ui: { ...this.state.ui, theme } });
    }

    /** Applies and saves the language preference. */
    setLanguage(lang: Language): void {
        this.writePreference("rtk.lang", lang);
        this.update({ ui: { ...this.state.ui, lang } });
    }

    /** Records the active route already persisted by the browser URL. */
    setRoute(route: string): void {
        if (this.state.ui.route !== route) this.update({ ui: { ...this.state.ui, route } });
    }

    /** Reads a card preference on first use. */
    cardOpen(id: string, fallback: boolean): boolean {
        if (Object.prototype.hasOwnProperty.call(this.state.ui.cards, id)) {
            return this.state.ui.cards[id] ?? fallback;
        }
        const value = this.readPreference("rtk.card." + id);
        return value === "1" || (value !== "0" && fallback);
    }

    /** Sets the card preference or clears it to restore the default. */
    setCard(id: string, open?: boolean): void {
        const cards = copyEntries(this.state.ui.cards);
        if (open === undefined) delete cards[id];
        else cards[id] = open;
        this.writePreference("rtk.card." + id, open === undefined ? undefined : open ? "1" : "0");
        this.update({ ui: { ...this.state.ui, cards } });
    }
}
