// 路由解析与页面生命周期独立于浏览器 Hash 事件。
import { hasCap } from "./caps";
import { Lifecycle } from "./lifecycle";
import { hasTelemetry } from "./protocol";
import type { Store } from "./store";

const DEFAULT_ROUTE = "overview";
const ROUTES = {
    overview: undefined,
    gnss: undefined,
    satellites: undefined,
    position: undefined,
    output: undefined,
    network: undefined,
    // 差分页：新固件按 corr.links 显示（含仅蓝牙手簿的机型），旧固件退回 net.enable。
    ntrip: ["corr.links", "net.enable"],
    bluetooth: undefined,
    fence: "fence",
    diagnostics: undefined,
    firmware: undefined,
    system: undefined,
    "system/certs": undefined,
    "system/factory": undefined,
} as const;
export type Route = keyof typeof ROUTES;

export interface HashPort {
    read(): string;
    write(hash: string): void;
    subscribe(listener: () => void): () => void;
}
export interface RouteView {
    focusHeading(): void;
    setVisible?(visible: boolean): void;
}
type Mount<Extra extends string> = (route: Route | Extra, supported: boolean, lifecycle: Lifecycle) => RouteView;

/** Maps a hash to a known route, falling back to Overview. */
export function resolveRoute(hash: string): Route {
    const path = hash.startsWith("#/") ? hash.slice(2) : "";
    return Object.prototype.hasOwnProperty.call(ROUTES, path) ? path as Route : DEFAULT_ROUTE;
}

export class Router<Extra extends string = never> {
    private scope?: Lifecycle;
    private page?: Lifecycle;
    private view?: RouteView;
    private current?: { route: Route | Extra; supported: boolean };
    private visible = true;

    /** Binds routing to a hash port, store and page mounting callback. */
    constructor(private readonly hash: HashPort, private readonly store: Store, private readonly mount: Mount<Extra>,
        private readonly extra?: Extra) {}

    /** Subscribes to navigation and capability changes. */
    start(): void {
        if (this.scope) return;
        this.scope = new Lifecycle();
        this.scope.add(this.hash.subscribe(() => this.render()));
        this.scope.add(this.store.subscribe("caps", () => this.render()));
        this.render();
    }

    /** Returns routes available in navigation for the current receiver. */
    available(): Route[] {
        return (Object.keys(ROUTES) as Route[]).filter((route) => this.supported(route));
    }

    /** Remounts the current page after a locale change. */
    refresh(): void {
        if (this.scope) this.render(true);
    }

    /** Changes the hash through the runtime port. */
    go(route: Route | Extra): void {
        this.hash.write("#/" + route);
    }

    /** Forwards visibility changes to the mounted page. */
    setVisible(visible: boolean): void {
        if (visible === this.visible) return;
        this.visible = visible;
        this.view?.setVisible?.(visible);
    }

    /** Removes all router and page subscriptions. */
    stop(): void {
        this.scope?.dispose();
        this.scope = undefined;
        this.page?.dispose();
        this.page = this.view = this.current = undefined;
    }

    /** Checks whether a route's required capability is advertised. */
    private supported(route: Route): boolean {
        if (route === "satellites" || route === "position") {
            return hasTelemetry(this.store.get("hello")?.caps, route === "satellites" ? "sats" : "pos");
        }
        const guard: undefined | string | readonly string[] = ROUTES[route];
        if (guard === undefined) return true;
        const caps = this.store.get("caps");
        const keys = typeof guard === "string" ? [guard] : guard;
        return keys.some((key) => hasCap(caps, key) && caps[key] !== false);
    }

    /** Replaces the mounted page when its route or guard changes. */
    private render(force = false): void {
        const hash = this.hash.read();
        // 首次配置时，未指定页面的访问直接进入工厂页。
        const baseRoute = hash === "" && this.store.get("hello")?.setup ? "system/factory" : resolveRoute(hash);
        const isExtra = this.extra !== undefined && hash === "#/" + this.extra;
        const route = isExtra ? this.extra : baseRoute;
        const supported = isExtra || this.supported(baseRoute);
        if (!force && route === this.current?.route && supported === this.current.supported) return;
        this.page?.dispose();
        this.page = new Lifecycle();
        this.current = { route, supported };
        this.store.setRoute(route);
        this.view = this.mount(route, supported, this.page);
        this.view.setVisible?.(this.visible);
        this.view.focusHeading();
    }
}
