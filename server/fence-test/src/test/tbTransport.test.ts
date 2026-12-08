import { EventEmitter } from "node:events";
import { afterEach, describe, expect, it, vi } from "vitest";
import { ManualClock } from "../../protocol/clock.js";
import { PROTO } from "../../protocol/codes.js";
import { buildRequest, buildResponse } from "../../protocol/envelope.js";
import { DeviceSession } from "../../protocol/session.js";
import { topics } from "../../protocol/topics.js";
import { loadConfig, publicConfig } from "../config.js";
import { Logger } from "../log.js";
import { TbTransport } from "../tbTransport.js";

vi.mock("ws", () => ({ default: function (url: URL) { return new MockSocket(url); } }));

class MockSocket extends EventEmitter {
  static instances: MockSocket[] = [];
  readonly send = vi.fn();
  readonly ping = vi.fn();
  constructor(readonly url: URL) {
    super();
    MockSocket.instances.push(this);
  }
  terminate(): void { this.emit("close"); }
  update(id: number, data: Record<string, unknown>): void {
    this.emit("message", Buffer.from(JSON.stringify({ subscriptionId: id, errorCode: 0, data })));
  }
}

const SN = "SN000001";
const DEVICE = "784f394c-42b6-435a-983c-b7beff2784f9";
const ENV = {
  TRANSPORT: "tb",
  TB_URL: "https://tb.example.invalid",
  TB_USERNAME: "tenant-test",
  TB_PASSWORD: "test-password",
  TB_DEVICES: `${SN}=${DEVICE}`,
};
const JWT = { token: "test-jwt", refreshToken: "test-refresh-token" };
const RPC_PATH = `${ENV.TB_URL}/api/rpc/twoway/${DEVICE}`;
let transport: TbTransport | undefined;

afterEach(async () => {
  await transport?.stop();
  transport = undefined;
  MockSocket.instances.length = 0;
  vi.useRealTimers();
  vi.unstubAllGlobals();
});

function start(devices = ENV.TB_DEVICES) {
  const fetch = vi.fn<typeof globalThis.fetch>().mockImplementation(async (url) => {
    if (url === `${ENV.TB_URL}/api/auth/login`) return Response.json(JWT);
    throw new Error("unexpected mock request");
  });
  vi.stubGlobal("fetch", fetch);
  const log = vi.fn();
  const onMessage = vi.fn<(topic: string, payload: Buffer, qos: number, retain: boolean) => void>();
  const onState = vi.fn();
  const cfg = loadConfig({ ...ENV, TB_DEVICES: devices });
  const tb = new TbTransport(cfg.tb!, { log: new Logger("debug", [], log), onMessage, onState });
  transport = tb;
  tb.start();
  return { cfg, tb, fetch, log, onMessage, onState };
}

async function open(index = 0): Promise<MockSocket> {
  const ws = await vi.waitFor(() => {
    expect(MockSocket.instances[index]).toBeDefined();
    return MockSocket.instances[index];
  });
  ws.emit("open");
  ws.update(1, { active: [[1, "true"]] });
  return ws;
}

function rpcCalls(fetch: ReturnType<typeof start>["fetch"]) {
  return fetch.mock.calls.filter(([url]) => url === RPC_PATH);
}

describe("ThingsBoard transport", () => {
  it("logs in over REST and subscribes over /api/ws with the JWT", async () => {
    const { cfg, tb, fetch, log, onState } = start();
    const ws = await open();
    expect(fetch.mock.calls[0]).toEqual([`${ENV.TB_URL}/api/auth/login`, expect.objectContaining({
      method: "POST",
      redirect: "error",
      body: JSON.stringify({ username: ENV.TB_USERNAME, password: ENV.TB_PASSWORD }),
    })]);
    expect(ws.url.href).toBe("wss://tb.example.invalid/api/ws");
    expect(JSON.parse(ws.send.mock.calls[0][0])).toEqual({
      authCmd: { cmdId: 0, token: JWT.token },
      cmds: [
        { cmdId: 1, type: "ATTRIBUTES", entityType: "DEVICE", entityId: DEVICE, keys: "active,lastConnectTime,lastDisconnectTime", scope: "SERVER_SCOPE" },
        { cmdId: 2, type: "TIMESERIES", entityType: "DEVICE", entityId: DEVICE, scope: "LATEST_TELEMETRY", keys: "evt,gga,warn_status,fence_set_ver,profile_rev,net_rtk" },
      ],
    });
    expect(tb.connected).toBe(true);
    expect(onState).toHaveBeenCalledExactlyOnceWith(true);
    const output = JSON.stringify([publicConfig(cfg), log.mock.calls]);
    for (const secret of [ENV.TB_USERNAME, ENV.TB_PASSWORD, JWT.token, JWT.refreshToken]) expect(output).not.toContain(secret);
  });

  it("sends the full S0 envelope and delivers the RPC reply to DeviceSession", async () => {
    const { tb, fetch, onMessage } = start();
    await open();
    const reply = buildResponse(1, 0, { example: true });
    fetch.mockResolvedValueOnce(new Response(reply));
    const session = new DeviceSession({ sn: SN, publisher: tb });
    onMessage.mockImplementation((topic, p) => { if (topic === topics.resp(SN)) session.handleResponse(p); });
    expect(await session.request("dev.status", {})).toMatchObject({ kind: "response", attempts: 1, resp: JSON.parse(reply) });
    expect(rpcCalls(fetch)).toEqual([[RPC_PATH, expect.objectContaining({
      method: "POST",
      headers: { "X-Authorization": `Bearer ${JWT.token}`, "Content-Type": "application/json" },
      body: JSON.stringify({ method: "dev.status", params: JSON.parse(buildRequest(1, "dev.status", {})), timeout: 10_000 }),
    })]]);
    expect(onMessage).toHaveBeenCalledWith(topics.resp(SN), Buffer.from(reply), 1, false);
  });

  it.each([408, 504])("leaves HTTP %i to the S0 timeout and retries with the same ID", async (status) => {
    const { tb, fetch, onMessage } = start();
    await open();
    fetch.mockImplementation(async () => new Response(null, { status }));
    const clock = new ManualClock();
    const session = new DeviceSession({ sn: SN, publisher: tb, clock, maxRetries: 1 });
    const outcome = session.request("dev.status", {});
    await vi.waitFor(() => expect(rpcCalls(fetch)).toHaveLength(1));
    clock.advance(PROTO.RESP_TIMEOUT_MS);
    await vi.waitFor(() => expect(rpcCalls(fetch)).toHaveLength(2));
    expect(rpcCalls(fetch)[1][1]?.body).toBe(rpcCalls(fetch)[0][1]?.body);
    clock.advance(PROTO.RESP_TIMEOUT_MS);
    expect(await outcome).toMatchObject({ kind: "unknown", attempts: 2 });
    expect(tb.connected).toBe(true);
    expect(onMessage).not.toHaveBeenCalledWith(topics.resp(SN), expect.anything(), expect.anything(), expect.anything());
  });

  it("reuses the original RPC body after renewing an expired JWT", async () => {
    const { tb, fetch, onMessage } = start();
    await open();
    const reply = buildResponse(1, 0);
    fetch.mockResolvedValueOnce(new Response(null, { status: 401 }))
      .mockResolvedValueOnce(Response.json({ token: "new-test-jwt" }))
      .mockResolvedValueOnce(new Response(reply));
    tb.publish(topics.req(SN), buildRequest(1, "dev.status", {}));
    await vi.waitFor(() => expect(onMessage).toHaveBeenCalledWith(topics.resp(SN), Buffer.from(reply), 1, false));
    const [first, second] = rpcCalls(fetch);
    expect(second[1]?.body).toBe(first[1]?.body);
    expect(second[1]?.headers).toMatchObject({ "X-Authorization": "Bearer new-test-jwt" });
    expect(fetch.mock.calls.filter(([url]) => url === `${ENV.TB_URL}/api/auth/login`)).toHaveLength(2);
  });

  it("cancels an RPC awaiting JWT renewal when the subscription disconnects", async () => {
    const { tb, fetch, onMessage } = start();
    const ws = await open();
    let finishLogin!: (response: Response) => void;
    const login = new Promise<Response>((resolve) => { finishLogin = resolve; });
    fetch.mockResolvedValueOnce(new Response(null, { status: 401 })).mockReturnValueOnce(login);
    tb.publish(topics.req(SN), buildRequest(1, "dev.status", {}));
    await vi.waitFor(() => expect(fetch).toHaveBeenCalledTimes(3));
    ws.terminate();
    finishLogin(Response.json({ token: "new-test-jwt" }));
    await new Promise<void>((resolve) => setImmediate(resolve));
    expect(rpcCalls(fetch)).toHaveLength(1);
    expect(onMessage).toHaveBeenCalledTimes(1);
  });

  it("maps active, evt objects and strings, and partial telemetry to the existing inputs", async () => {
    const { onMessage } = start();
    const ws = await open();
    expect(onMessage).toHaveBeenCalledWith(topics.online(SN), Buffer.from('{"online":true}'), 1, true);
    const evt = { v: 1, evt: "dev.boot", ts: 12, fw: "test" };
    const t = Date.now() + 1000;
    ws.update(2, { evt: [[t, evt], [t + 1, JSON.stringify(evt)]] });
    ws.update(2, { evt: [[t + 1, JSON.stringify(evt)]] });
    const events = onMessage.mock.calls.filter(([topic]) => topic === topics.evt(SN));
    expect(events.map(([, value]) => JSON.parse(value.toString()))).toEqual([evt, evt]);
    ws.update(2, { warn_status: [[1, "2"]], gga: [[1, "$GPGGA,TEST"]], client_id: [[1, "other-device"]] });
    ws.update(2, { fence_set_ver: [[2, "13"]], profile_rev: [[2, "2"]] });
    expect(onMessage).toHaveBeenLastCalledWith(topics.legacyTelemetry, expect.any(Buffer), 0, false);
    expect(JSON.parse(onMessage.mock.lastCall![1].toString())).toEqual({
      client_id: SN, warn_status: "2", gga: "$GPGGA,TEST", fence_set_ver: 13, profile_rev: 2,
    });
    ws.update(1, { active: [[3, false]] });
    expect(onMessage).toHaveBeenLastCalledWith(topics.online(SN), Buffer.from('{"online":false}'), 1, true);
    ws.update(1, { active: [[2, "true"]] });
    expect(onMessage).toHaveBeenLastCalledWith(topics.online(SN), Buffer.from('{"online":false}'), 1, true);
  });

  it("does not replay the latest evt TB stored before the service started", async () => {
    const { onMessage } = start();
    const ws = await open();
    const events = () => onMessage.mock.calls.filter(([topic]) => topic === topics.evt(SN)).map(([, v]) => JSON.parse(v.toString()));
    const old = { v: 1, evt: "fence.alarm", ts: 1 };
    ws.update(2, { evt: [[Date.now() - 86_400_000, old]] });
    expect(events()).toEqual([]);
    const fresh = { v: 1, evt: "dev.boot", ts: 2 };
    ws.update(2, { evt: [[Date.now() + 1000, fresh]] });
    expect(events()).toEqual([fresh]);
  });

  it("reports offline as soon as TB records a disconnect, before active times out", async () => {
    const { onMessage } = start();
    const ws = await open();
    const online = () => onMessage.mock.calls.filter(([topic]) => topic === topics.online(SN)).map(([, v]) => v.toString());
    ws.update(1, { lastConnectTime: [[10, 1000]] });
    ws.update(1, { lastDisconnectTime: [[11, 1100]] });
    ws.update(1, { lastConnectTime: [[12, 1200]] });
    expect(online()).toEqual(['{"online":true}', '{"online":false}', '{"online":true}']);
  });

  it("discovers device names as SNs and renews subscriptions after disconnect", async () => {
    vi.useFakeTimers();
    const { tb, onState, fetch } = start("");
    const firstPage = () => Response.json({ hasNext: true, data: [] });
    const lastPage = () => Response.json({ hasNext: false, data: [{ name: SN, id: { id: DEVICE } }] });
    fetch.mockImplementation(async (url) => {
      if (url === `${ENV.TB_URL}/api/tenant/devices?pageSize=100&page=0`) return firstPage();
      if (url === `${ENV.TB_URL}/api/tenant/devices?pageSize=100&page=1`) return lastPage();
      return Response.json(JWT);
    });
    const ws = await open();
    expect(JSON.parse(ws.send.mock.calls[0][0]).cmds[0].entityId).toBe(DEVICE);
    ws.terminate();
    expect(tb.connected).toBe(false);
    await vi.advanceTimersByTimeAsync(2000);
    const next = await open(1);
    expect(JSON.parse(next.send.mock.calls[0][0])).toEqual(JSON.parse(ws.send.mock.calls[0][0]));
    expect(onState.mock.calls).toEqual([[true], [false], [true]]);
  });

  it("keeps MQTT as the default and rejects invalid TB configuration without exposing credentials", () => {
    expect(loadConfig({ TB_URL: "unused-invalid" }).tb).toBeUndefined();
    expect(() => loadConfig({ ...ENV, TB_URL: "https://user:example-password@local" })).toThrow(/^TB_URL 必须是 HTTP/);
    expect(() => loadConfig({ ...ENV, TB_DEVICES: `${SN}=${DEVICE},OTHER=${DEVICE}` })).toThrow(/^TB_DEVICES 必须是/);
  });
});
