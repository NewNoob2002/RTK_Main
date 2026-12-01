// P4 页面挂载上下文：两路并行实现共享的唯一入口类型，页面只经 transport.requests 与 http 访问设备。
import type { Clock, Lifecycle } from "../core/lifecycle";
import type { HttpClient } from "../core/http";
import type { Route } from "../core/router";
import type { Language, Store } from "../core/store";
import type { Transport } from "../core/transport";
import type { ShellPage } from "../ui/shell";

export interface PageContext {
    readonly route: Route;
    readonly supported: boolean;
    readonly lang: Language;
    readonly scope: Lifecycle;
    readonly announce: (result: string) => void;
    readonly store: Store;
    readonly clock: Clock;
    readonly transport: Transport;
    readonly http: HttpClient<Blob>;
}

/** Mounts a page owned by one P4 slice, or returns null when the route belongs to another slice. */
export type PageMounter = (ctx: PageContext) => ShellPage | null;
