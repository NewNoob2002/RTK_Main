import { expect, it } from "vitest";
import { ManualClock } from "../../protocol/clock.js";
import { buildRequest } from "../../protocol/envelope.js";
import { SimDevice } from "../device.js";
import { makeLoop } from "./helpers.js";

it("同 ID 重放不延长远程报警，新的请求重启 10 分钟计时，重启解除报警", () => {
  const clock = new ManualClock();
  let data: Record<string, unknown> = {};
  const d = new SimDevice({ sn: "V11", clock }, (o) => { data = JSON.parse(o.payload).data; });
  const activate = buildRequest(1, "alarm.remote", { active: 1 });
  d.receive(activate);
  expect(data).toEqual({ active: 1 });
  clock.advance(300_000);
  d.receive(activate);
  expect(data).toEqual({ active: 1 });
  clock.advance(300_000);
  d.receive(buildRequest(2, "dev.status", {}));
  expect(data).toMatchObject({ remote_alarm: 0, uptime_s: 600 });

  d.receive(buildRequest(3, "alarm.remote", { active: 1 }));
  clock.advance(599_000);
  d.receive(buildRequest(4, "alarm.remote", { active: 1 }));
  clock.advance(599_000);
  d.receive(buildRequest(5, "dev.status", {}));
  expect(data.remote_alarm).toBe(1);
  d.reboot(false);
  d.receive(buildRequest(6, "dev.status", {}));
  expect(data).toMatchObject({ remote_alarm: 0, uptime_s: 0 });
});

it("服务器拒绝超过上行包长限制的档案列表", async () => {
  const l = makeLoop({
    maxUpBytes: 2048,
    mutateResponse: (op, resp) => op === "alarm.profile.list" ? { ...resp, padding: "中".repeat(60) } : undefined,
  });
  await l.client.getCaps();
  expect(await l.client.profileList()).toMatchObject({ kind: "rejected", reason: "应答超过 1024 B" });
});
