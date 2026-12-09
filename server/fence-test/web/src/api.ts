// REST / WebSocket 客户端。未登录（401）时回到登录页。
export interface ApiResult<T = any> {
  status: number;
  body: T;
}

let onUnauthorized: () => void = () => undefined;
export const setOnUnauthorized = (f: () => void): void => {
  onUnauthorized = f;
};

export async function api<T = any>(method: string, path: string, body?: unknown): Promise<ApiResult<T>> {
  const init: RequestInit = { method, credentials: "same-origin", headers: {} };
  if (body !== undefined) {
    (init.headers as Record<string, string>)["Content-Type"] = "application/json";
    init.body = JSON.stringify(body);
  }
  let r: Response;
  let text: string;
  try {
    r = await fetch(path, init);
    text = await r.text();
  } catch {
    return { status: 0, body: { error: "network", message: "无法连接服务器" } as T };
  }
  let parsed: any = undefined;
  try {
    parsed = text ? JSON.parse(text) : undefined;
  } catch {
    parsed = { error: "bad-response", message: text.slice(0, 200) };
  }
  if (r.status === 401 && path !== "/api/login" && path !== "/api/me") onUnauthorized();
  return { status: r.status, body: parsed };
}

export type WsMsg = { t: string; [k: string]: any };
type Listener = (m: WsMsg) => void;
const listeners = new Set<Listener>();
let ws: WebSocket | undefined;
let wantWs = false;
let retry: ReturnType<typeof setTimeout> | undefined;
export const wsState = { connected: false };
const stateListeners = new Set<() => void>();

export function onWs(f: Listener): () => void {
  listeners.add(f);
  return () => listeners.delete(f);
}
export function onWsState(f: () => void): () => void {
  stateListeners.add(f);
  return () => stateListeners.delete(f);
}

export function connectWs(): void {
  wantWs = true;
  if (ws && (ws.readyState === WebSocket.OPEN || ws.readyState === WebSocket.CONNECTING)) return;
  const url = `${location.protocol === "https:" ? "wss" : "ws"}://${location.host}/ws`;
  ws = new WebSocket(url);
  ws.onopen = () => {
    wsState.connected = true;
    stateListeners.forEach((f) => f());
  };
  ws.onmessage = (ev) => {
    try {
      const m = JSON.parse(String(ev.data)) as WsMsg;
      listeners.forEach((f) => f(m));
    } catch {
      /* 忽略 */
    }
  };
  ws.onclose = () => {
    wsState.connected = false;
    stateListeners.forEach((f) => f());
    ws = undefined;
    if (wantWs) retry = setTimeout(connectWs, 2000);
  };
  ws.onerror = () => ws?.close();
}
export function disconnectWs(): void {
  wantWs = false;
  if (retry) clearTimeout(retry);
  ws?.close();
}
