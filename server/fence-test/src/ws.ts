// WebSocket 推送：/ws 须带有效会话 Cookie 且 Origin 同源；服务端 → 浏览器单向广播。
import type { IncomingMessage, Server } from "node:http";
import type { Duplex } from "node:stream";
import { WebSocketServer, type WebSocket } from "ws";
import type { Auth } from "./auth.js";
import type { Config } from "./config.js";
import { originAllowed } from "./http.js";

const MAX_CLIENTS = 50;

export class WsHub {
  private readonly wss = new WebSocketServer({ noServer: true, maxPayload: 1024 });
  private readonly beat: NodeJS.Timeout;

  constructor(
    server: Server,
    private readonly auth: Auth,
    private readonly cfg: Pick<Config, "allowedOrigins" | "trustProxy">,
  ) {
    server.on("upgrade", (req: IncomingMessage, socket: Duplex, head: Buffer) => {
      const reject = (status: string): void => {
        socket.write(`HTTP/1.1 ${status}\r\nConnection: close\r\nContent-Length: 0\r\n\r\n`);
        socket.destroy();
      };
      const pathname = new URL(req.url ?? "/", "http://localhost").pathname;
      if (pathname !== "/ws") return reject("404 Not Found");
      if (!originAllowed(req, this.cfg)) return reject("403 Forbidden");
      if (!this.auth.sessionFor(req)) return reject("401 Unauthorized");
      if (this.wss.clients.size >= MAX_CLIENTS) return reject("503 Service Unavailable");
      this.wss.handleUpgrade(req, socket, head, (ws) => {
        (ws as WebSocket & { alive?: boolean }).alive = true;
        ws.on("pong", () => ((ws as WebSocket & { alive?: boolean }).alive = true));
        ws.on("error", () => ws.terminate());
        ws.send(JSON.stringify({ t: "hello" }));
      });
    });
    this.beat = setInterval(() => {
      for (const c of this.wss.clients) {
        const w = c as WebSocket & { alive?: boolean };
        if (w.alive === false) c.terminate();
        else {
          w.alive = false;
          c.ping();
        }
      }
    }, 30_000);
  }

  get clients(): number {
    return this.wss.clients.size;
  }

  broadcast = (msg: Record<string, unknown>): void => {
    if (this.wss.clients.size === 0) return;
    const text = JSON.stringify(msg);
    for (const c of this.wss.clients) if (c.readyState === c.OPEN && c.bufferedAmount < 1_000_000) c.send(text);
  };

  close(): void {
    clearInterval(this.beat);
    for (const c of this.wss.clients) c.terminate();
    this.wss.close();
  }
}
