import { api, onWs, onWsState, wsState } from "../api.js";
import { fmtDateTime, h, badge, toast, debounce } from "../dom.js";
import { DeviceAccounts } from "./deviceAccounts.js";
import { alarmBadges, battery, capabilityBadges, fixBadge, hasFenceAlarm, signal, type DeviceSummary } from "./deviceStatus.js";

export const SYNC_LABEL: Record<string, [string, string]> = {
  unknown: ["未知", "mut"],
  syncing: ["同步中", "pri"],
  synced: ["已同步", "ok"],
  stale: ["待对账", "warn"],
  conflict: ["冲突", "err"],
  offline: ["离线", "mut"],
  error: ["错误", "err"],
};
export const syncBadge = (s: string): HTMLElement => {
  const [t, k] = SYNC_LABEL[s] ?? [s, "mut"];
  return badge(t, k);
};

export function devicesPage(root: HTMLElement): () => void {
  const devices = new Map<string, DeviceSummary>();
  const body = h("tbody", { test: "device-rows" });
  const info = h("span", { class: "muted" });
  const online = h("strong");
  const offline = h("strong");
  const alarms = h("strong");
  const search = h("input", { type: "search", placeholder: "搜索 SN、别名或固件", "aria-label": "搜索设备", oninput: () => render() });
  const filter = h("select", { "aria-label": "筛选设备", onchange: () => render() },
    ...[["all", "全部设备"], ["online", "仅在线"], ["offline", "仅离线"], ["paused", "已暂停"], ["alarm", "有报警"], ["v11", "支持 v1.1"]].map(([value, text]) => h("option", { value, text })));
  const hasAlarm = (d: DeviceSummary) => d.online && (hasFenceAlarm(d) || d.health.remote_alarm === 1);
  let alive = true;
  let changesDuringLoad: Set<string> | undefined;
  const detail = (sn: string) => `#/devices/${encodeURIComponent(sn)}`;
  const deviceApi = (sn: string) => `/api/devices/${encodeURIComponent(sn)}`;
  const dialog = h("dialog", { class: "card manage-device-dialog", "aria-labelledby": "device-dialog-title" });
  const created = h("div", { class: "btn-group device-created", role: "status" });
  let createdSn: string | undefined;

  const batch = h("button", { text: "批量添加", test: "account-batch", hidden: "", onclick: () => accounts.batch(async (sn) => (await register(sn)).error) });
  const connection = h("button", { class: "sm", text: "设备接入信息", test: "account-connection", hidden: "", onclick: () => accounts.showConnection() });
  const withAccount = h("input", { type: "checkbox", checked: true, test: "device-create-account" });
  const withAccountRow = h("label", { class: "inline", hidden: "" }, withAccount, "同时创建 MQTT 账户并生成密码");
  const accounts = new DeviceAccounts(() => {
    if (!alive) return;
    for (const e of [batch, connection, withAccountRow]) e.hidden = !accounts.available;
    renderSoon();
  });

  /** 在平台登记设备；已登记（例如自动发现）视为成功。 */
  async function register(sn: string, alias = "", enabled = true): Promise<{ device?: DeviceSummary; error?: string }> {
    const r = await api("POST", "/api/devices", { sn, alias, enabled });
    if (r.status === 201) {
      if (alive) updateRow(sn, r.body.device);
      return { device: r.body.device };
    }
    return r.body?.error === "device-exists" ? {} : { error: r.body?.message ?? "创建设备失败" };
  }

  function updateRow(sn: string, device?: DeviceSummary): void {
    changesDuringLoad?.add(sn);
    if (device) devices.set(sn, device);
    else {
      devices.delete(sn);
      if (createdSn === sn) created.replaceChildren();
    }
    renderSoon();
  }

  async function changeDevice(sn: string, patch: { alias?: string; enabled?: boolean }): Promise<boolean> {
    const r = await api("PATCH", deviceApi(sn), patch);
    if (!alive) return false;
    if (r.status !== 200) {
      toast(r.body?.message ?? "更新设备失败", "err");
      return false;
    }
    updateRow(sn, r.body.device);
    return true;
  }

  function openDialog(title: string, submitLabel: string, submit: () => Promise<boolean>, fields: Array<HTMLElement | false>, danger = false): void {
    const save = h("button", { class: danger ? "danger" : "primary", text: submitLabel, test: "device-dialog-save" });
    const form = h("form", { onsubmit: async (e) => {
      e.preventDefault();
      save.disabled = true;
      if (await submit() && dialog.contains(form)) dialog.close();
      save.disabled = false;
    } },
    h("h3", { id: "device-dialog-title", text: title }), ...fields,
    h("div", { class: "btn-group" }, save,
      h("button", { type: "button", text: "取消", onclick: () => dialog.close() })));
    dialog.replaceChildren(form);
    dialog.showModal();
  }

  function editAlias(d: DeviceSummary): void {
    const alias = h("input", { value: d.alias, maxLength: 64, autofocus: "", test: "device-edit-alias" });
    openDialog(`编辑 ${d.sn} 的别名`, "保存别名", () => changeDevice(d.sn, { alias: alias.value }),
      [h("label", {}, "别名 / 备注", alias)]);
  }

  function deleteDevice(d: DeviceSummary): void {
    const retained = h("input", { type: "checkbox", checked: true, test: "device-clear-retained" });
    const logs = h("input", { type: "checkbox", test: "device-purge-logs" });
    openDialog(`删除设备 ${d.sn}？`, "确认删除", async () => {
      const r = await api("DELETE", deviceApi(d.sn), { clearRetained: retained.checked, purgeLogs: logs.checked });
      if (!alive) return false;
      if (r.status !== 200) {
        toast(r.body?.message ?? "删除设备失败", "err");
        return false;
      }
      updateRow(d.sn);
      return true;
    }, [
      h("p", { text: "将移除平台保存的围栏、报警档案、冲突与离线队列。" }),
      accounts.has(d.sn) && h("p", { class: "muted", text: "不会删除 MQTT 账户：设备仍可连接，并可能被自动发现。如需停用，请先在“MQTT 账户”中删除。" }),
      h("label", { class: "inline" }, retained, "同时清理 Broker 保留状态"),
      h("label", { class: "inline" }, logs, "清理历史日志"),
    ], true);
  }

  function render(): void {
    const all = [...devices.values()];
    const query = search.value.trim().toLowerCase();
    const list = all.filter((d) => {
      if (query && !`${d.sn} ${d.alias} ${d.fw ?? ""}`.toLowerCase().includes(query)) return false;
      if (filter.value === "online") return d.online;
      if (filter.value === "offline") return !d.online;
      if (filter.value === "paused") return !d.enabled;
      if (filter.value === "alarm") return hasAlarm(d);
      if (filter.value === "v11") return d.capabilities.supportsProfileList || d.capabilities.supportsRemoteAlarm || !!d.telemetry;
      return true;
    }).sort((a, b) => Number(b.online) - Number(a.online) || a.sn.localeCompare(b.sn));
    const live = all.filter((d) => d.online).length;
    online.textContent = String(live);
    offline.textContent = String(all.length - live);
    alarms.textContent = String(all.filter(hasAlarm).length);
    info.textContent = `${list.length} / ${all.length} 台`;
    const rows = list.map((d) => h("tr", { test: `dev-${d.sn}` },
      h("td", {}, h("a", { href: detail(d.sn), class: "device-link mono", text: d.sn }),
        d.alias && h("div", { class: "device-link", text: d.alias, test: "device-alias" }),
        h("div", { class: "badge-row" }, ...capabilityBadges(d)), h("small", { class: "muted", text: d.fw ?? "—" })),
      h("td", {}, d.enabled ? badge(d.online ? "在线" : "离线", d.online ? "ok" : "mut") : badge("已暂停", "warn"),
        h("div", { class: "badge-row", test: "sync", title: d.sync_note }, syncBadge(d.sync_state), d.conflicts_open > 0 && badge(`${d.conflicts_open} 冲突`, "err"))),
      h("td", {}, fixBadge(d.fix), h("div", { class: "badge-row" }, d.health.net_rtk === undefined ? null : badge(d.health.net_rtk ? "网络 RTK" : "无网络差分", d.health.net_rtk ? "ok" : "mut"))),
      h("td", {}, battery(d.health), h("div", {}, signal(d.health.csq))),
      h("td", {}, h("div", { class: "badge-row" }, ...alarmBadges(d))),
      h("td", { class: "mono" }, h("div", { text: `set ${d.telemetry?.set_ver ?? d.set_ver ?? "—"}` }), h("div", { text: `profile ${d.telemetry?.profile_rev ?? d.profile_rev ?? "—"}` })),
      h("td", { class: "timestamp", text: fmtDateTime(d.last_seen) }),
      h("td", {}, h("div", { class: "btn-group device-row-actions" },
        h("button", { class: "sm", text: "编辑别名", onclick: () => editAlias(d) }),
        h("button", { class: "sm", text: d.enabled ? "暂停监听" : "恢复监听", onclick: () => void changeDevice(d.sn, { enabled: !d.enabled }) }),
        accounts.available && h("button", { class: "sm", text: accounts.has(d.sn) ? "MQTT 账户" : "创建 MQTT 账户", test: "account-manage", onclick: () => accounts.manage(d.sn) }),
        h("button", { class: "sm danger", text: "删除", onclick: () => deleteDevice(d) }))),
    ));
    body.replaceChildren(...(rows.length ? rows : [h("tr", {}, h("td", { colspan: "8", class: "empty", text: "没有符合条件的设备" }))]));
  }

  const renderSoon = debounce(render);
  const load = async (): Promise<void> => {
    const changed = new Set<string>();
    changesDuringLoad = changed;
    try {
      const r = await api<{ devices: DeviceSummary[] }>("GET", "/api/devices");
      if (!alive || changesDuringLoad !== changed) return;
      if (r.status !== 200) return toast("读取设备列表失败", "err");
      for (const sn of devices.keys()) if (!changed.has(sn)) devices.delete(sn);
      for (const d of r.body.devices) {
        if (!changed.has(d.sn)) devices.set(d.sn, d);
      }
      render();
    } finally {
      if (changesDuringLoad === changed) changesDuringLoad = undefined;
    }
  };

  const sn = h("input", { required: "", maxLength: 64, class: "mono", test: "device-create-sn" });
  const alias = h("input", { maxLength: 64, test: "device-create-alias" });
  const enabled = h("input", { type: "checkbox", checked: true, test: "device-create-enabled" });
  const submit = h("button", { class: "primary", text: "创建设备", test: "device-create-save" });
  const form = h("form", { class: "card", hidden: "", test: "device-create-form", onsubmit: async (e) => {
    e.preventDefault();
    submit.disabled = true;
    const wantAccount = accounts.available && withAccount.checked;
    const issued = wantAccount ? await accounts.create([sn.value]) : undefined;
    if (wantAccount && !issued) {
      submit.disabled = false;
      return;
    }
    if (issued && alive) accounts.showIssued(issued);
    const { device: d, error } = await register(sn.value, alias.value, enabled.checked);
    submit.disabled = false;
    if (!alive) return;
    if (!d && (error || !issued)) return toast(error ?? `设备 ${sn.value} 已存在`, "err");
    if (!d) {
      form.reset();
      return toggleCreate(false);
    }
    createdSn = d.sn;
    created.replaceChildren(h("span", { text: `已登记 ${d.sn}` }),
      h("a", { class: "btn sm", href: `${detail(d.sn)}?tab=fences`, text: "进入详情预配围栏", test: "device-provision" }));
    form.reset();
    enabled.checked = true;
    toggleCreate(false);
  } },
  h("div", { class: "form-grid" }, h("label", {}, "设备 SN", sn), h("label", {}, "别名 / 备注", alias)),
  h("label", { class: "inline" }, enabled, "启用监听"), withAccountRow,
  h("div", { class: "btn-group" }, submit, h("button", { type: "button", text: "取消", onclick: () => toggleCreate(false) })));
  const add = h("button", { class: "primary", text: "+ 添加设备", test: "device-create", "aria-expanded": "false", onclick: () => toggleCreate(form.hidden) });
  function toggleCreate(show: boolean): void {
    form.hidden = !show;
    add.setAttribute("aria-expanded", String(show));
    (show ? sn : add).focus();
  }

  const kpi = (label: string, value: HTMLElement) => h("div", { class: "fleet-kpi" }, h("span", { text: label }), value);
  root.append(
    h("div", { class: "page-head" }, h("h2", { text: "设备总览" }),
      h("div", { class: "btn-group" }, add, batch, connection, h("a", { class: "btn sm", href: "#/mqtt", text: "MQTT 订阅管理", test: "manage-subscriptions" }),
        h("button", { class: "sm", text: "刷新", onclick: () => void load(), test: "refresh" }))),
    form, created, dialog, accounts.dialog,
    h("div", { class: "fleet-metrics" }, kpi("在线设备", online), kpi("离线设备", offline), kpi("报警中", alarms)),
    h("section", { class: "card" },
      h("div", { class: "card-head" }, h("div", { class: "device-filters" }, search, filter), info),
      h("div", { class: "table-wrap" }, h("table", { class: "fleet-table" },
        h("thead", {}, h("tr", {}, ...["设备 / 协议", "连接 / 同步", "定位", "电量 / 4G", "报警", "修订号", "最近活跃", "操作"].map((text) => h("th", { text })))), body))),
  );
  render();
  const off = onWs((m) => {
    if (m.t === "device" && m.device) updateRow(m.device.sn, m.device);
    if (m.t === "device_deleted") updateRow(m.sn);
  });
  const offState = onWsState(() => { if (wsState.connected) void load(); });
  void load();
  void accounts.load();
  return () => { alive = false; dialog.close(); accounts.dialog.close(); off(); offState(); renderSoon.cancel(); };
}
