// 模拟器控制面 HTTP（默认仅 127.0.0.1，可选 Bearer 令牌）：供脚本、集成测试和手工演示注入事件。
import http from "node:http";
import { SimFleet } from "./fleet.js";

export function startControl(fleet: SimFleet, port: number, host = "127.0.0.1", token?: string): Promise<http.Server> {
  const server = http.createServer(async (req, res) => {
    const send = (code: number, body: unknown) => {
      res.writeHead(code, { "content-type": "application/json" });
      res.end(JSON.stringify(body));
    };
    try {
      if (token && req.headers.authorization !== `Bearer ${token}`) return send(401, { error: "unauthorized" });
      const url = new URL(req.url ?? "/", "http://x");
      const parts = url.pathname.split("/").filter(Boolean).map(decodeURIComponent);
      let body: Record<string, unknown> = {};
      if (req.method === "POST") {
        const chunks: Buffer[] = [];
        for await (const c of req) chunks.push(c as Buffer);
        const txt = Buffer.concat(chunks).toString("utf8");
        body = txt ? (JSON.parse(txt) as Record<string, unknown>) : {};
      }
      if (parts[0] !== "sims") return send(404, { error: "not found" });
      if (parts.length === 1) return send(200, { sims: [...fleet.sims.keys()] });
      const sn = parts[1];
      if (parts.length === 2 && req.method === "GET") return send(200, fleet.summary(sn));
      if (req.method !== "POST") return send(405, { error: "method" });
      switch (parts[2]) {
        case "offline": await fleet.offline(sn, body.abnormal !== false); break;
        case "online": await fleet.online(sn); break;
        case "reboot": fleet.reboot(sn); break;
        case "local-put": fleet.localPut(sn, body.slot as number, body.view as never, (body.src as never) ?? "web"); break;
        case "local-delete": fleet.localDelete(sn, body.slot as number, (body.src as never) ?? "web"); break;
        case "alarm": fleet.alarm(sn, body as never); break;
        case "position": fleet.position(sn, body.lat as number, body.lon as number, body.fix as never); break;
        case "profile": fleet.localProfile(sn, body.type as number, body.profile as never); break;
        case "faults": fleet.faults(sn, body as never); break;
        case "ca": fleet.caConfig(sn, body as never); break;
        default: return send(404, { error: "unknown action" });
      }
      send(200, fleet.summary(sn));
    } catch (e) {
      send(400, { error: (e as Error).message });
    }
  });
  return new Promise((resolve) => server.listen(port, host, () => resolve(server)));
}
