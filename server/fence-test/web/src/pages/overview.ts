import { api } from "../api.js";
import { badge, h, toast } from "../dom.js";
import { alarmBadges, battery, fixBadge, signal, type DeviceSummary } from "./deviceStatus.js";

export function deviceOverview(path: string, refresh: () => void, isAlive: () => boolean = () => true) {
  const metrics = h("dl", { class: "health-grid" });
  const healthCard = h("section", { class: "card" }, h("h3", { text: "定位与健康" }), metrics);
  const gga = h("pre", { class: "mono" });
  healthCard.append(h("details", { class: "gga" }, h("summary", { text: "原始 NMEA GGA" }), gga));
  const state = h("span", { role: "status" });
  const status = h("span", { class: "muted" });
  let device: DeviceSummary | undefined;
  let busy = false;

  async function setAlarm(active: 0 | 1): Promise<void> {
    if (!device?.online || busy) return;
    busy = true;
    state.textContent = "等待设备确认…";
    update(device);
    const r = await api("POST", `${path}/remote-alarm`, { active });
    busy = false;
    if (!isAlive()) return;
    if (r.status === 200) {
      state.textContent = r.body.active === 1 ? "设备已确认启动" : "设备已确认停止";
      toast(state.textContent);
    } else {
      state.textContent = `下发失败：${r.body?.message ?? r.body?.msg ?? r.body?.error ?? r.status}`;
      toast(state.textContent, "err");
    }
    if (device) update(device);
    refresh();
  }

  const start = h("button", { class: "primary", text: "启动报警", test: "remote-start", onclick: () => void setAlarm(1) });
  const stop = h("button", { text: "停止报警", test: "remote-stop", onclick: () => void setAlarm(0) });
  const actions = h("div", { class: "btn-group" }, start, stop);
  const remoteCard = h("section", { class: "card remote-card" },
    h("div", { class: "card-head" }, h("h3", { text: "远程报警" }), status),
    actions, state);

  function update(d: DeviceSummary): void {
    device = d;
    const { telemetry, health } = d;
    const metric = (name: string, value: string | number | HTMLElement) =>
      h("div", {}, h("dt", { text: name }), h("dd", {}, value));
    const pos = d.position ? `${d.position.lat.toFixed(7)}, ${d.position.lon.toFixed(7)}` : "—";
    const uptime = health.uptime_s;
    metrics.replaceChildren(
      metric("WGS‑84 经纬度", h("span", { class: "mono", test: "gga-pos", text: pos })),
      metric("GNSS 定位", fixBadge(d.fix)),
      metric("海拔", telemetry?.alt_m === undefined ? "—" : `${telemetry.alt_m.toFixed(2)} m`),
      metric("参与解算卫星", telemetry?.sats ?? "—"),
      metric("电量", battery(health)),
      metric("4G 信号", signal(health.csq)),
      metric("运行时间", uptime === undefined ? "—" : `${Math.floor(uptime / 3600)} h ${Math.floor(uptime / 60) % 60} m ${uptime % 60} s`),
      metric("网络 RTK", health.net_rtk === undefined ? "—" : badge(health.net_rtk ? "差分中" : "未差分", health.net_rtk ? "ok" : "mut")),
      metric("围栏状态", alarmBadges(d)[0]),
      metric("设备修订号", h("span", { class: "mono", text: `set ${telemetry?.set_ver ?? d.set_ver ?? "—"} · profile ${telemetry?.profile_rev ?? d.profile_rev ?? "—"}` })),
    );
    gga.textContent = d.gga ?? "—";
    const supported = d.capabilities.supportsRemoteAlarm;
    remoteCard.classList.toggle("alarming", health.remote_alarm === 1);
    status.replaceChildren(!supported ? "设备未宣告 alarm.remote"
      : !d.online ? "设备离线"
      : badge(health.remote_alarm === 1 ? "报警中" : health.remote_alarm === 0 ? "已停止" : "状态未知", health.remote_alarm === 1 ? "err" : "mut"));
    actions.hidden = !supported;
    start.disabled = !d.online || busy || health.remote_alarm === 1;
    stop.disabled = !d.online || busy || health.remote_alarm === 0;
  }

  return { element: h("div", { class: "overview-panel" }, healthCard, remoteCard), update };
}
