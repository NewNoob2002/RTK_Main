/*
 * RTK 网页配置界面（协议见 docs/web/ws-protocol.md v1）。
 *
 * 结构：
 *   SCHEMA  —— 卡片与设置项的声明表。新增一个可改键 = 在对应卡片 items 里加一行，
 *              渲染、乐观更新、回滚、禁用、"不支持"提示全部由通用代码处理。
 *   widgets —— 每种控件类型（switch/select/seg/stepper/...）一个构造函数，返回 DOM 并注册刷新。
 *   请求队列 —— 设置逐条等待 ack，源表长请求可与设置并行。
 * 约束：离线、无框架、ES2017；存储失败（iOS 门户小窗）静默降级；不使用 alert/confirm/innerHTML。
 */
(function () {
  "use strict";

  // ---------------------------------------------------------------- 常量
  const ACK_MS = 2000;
  const OUTPUT_ACK_MS = 11000;
  const TABLE_ACK_MS = 33000;
  const MAX_FRAME = 1024;
  const BACKOFF_S = [1, 2, 4, 8];
  const ERR = {
    bad_json: "Malformed request", too_long: "Request too long", unknown_key: "Setting not recognised by firmware",
    bad_value: "Invalid value", locked: "Factory functions are locked", busy: "Receiver is busy, try again",
    unsupported: "Not supported by this receiver", failed: "Receiver rejected the change",
    timeout: "Request timed out", disconnected: "Connection lost"
  };
  const FIX = { none: ["NONE", "bad"], single: ["SINGLE", "warn"], dgps: ["DGPS", "info"], float: ["FLOAT", "info"], fixed: ["FIXED", "ok"] };
  const MAC_RE = /^([0-9A-F]{2}:){5}[0-9A-F]{2}$/;
  const SN_RE = /^[0-9A-Za-z-]{1,16}$/;
  const OTA_HDR_BYTES = 288;
  const OTA_IMG_MAGIC = 0xE9;
  const OTA_DESC_MAGIC = 0xABCD5432;
  const OTA_STALL_MS = 45000;
  const OTA_TOTAL_MS = 180000;
  const OTA_STATE = {
    valid: "Confirmed (valid)",
    pending_verify: "Awaiting confirmation (pending_verify)",
    "new": "New image (new)",
    invalid: "Invalid (invalid)",
    aborted: "Aborted (aborted)",
    "undefined": "Empty (undefined)"
  };
  const OTA_ERR = {
    busy: "Receiver is busy or shutting down, try again later",
    no_valid_other: "The other slot has no bootable firmware",
    state: "New firmware is not confirmed yet, try again about 30 s after boot",
    length: "Request has no length or the file is empty",
    too_large: "Firmware is larger than the partition limit",
    bad_image: "Image header check failed, not firmware for this receiver",
    validate: "Firmware verification failed (file may be corrupted)",
    timeout: "Upload timed out, the receiver stopped getting data",
    flash: "Flash write failed, the receiver is still running the old firmware",
    aborted: "Update aborted (receiver shutting down or connection lost)"
  };
  const ICONS = {
    gnss: "M12 2v4M12 18v4M2 12h4M18 12h4M12 8a4 4 0 1 0 0 8a4 4 0 1 0 0-8",
    gate: "M12 3l8 3v6c0 5-3.5 8-8 9c-4.5-1-8-4-8-9V6zM9 12l2 2l4-4",
    dev: "M7 3h10a1 1 0 0 1 1 1v16a1 1 0 0 1-1 1H7a1 1 0 0 1-1-1V4a1 1 0 0 1 1-1M10 18h4",
    bt: "M7 7l10 10l-5 4V3l5 4L7 17",
    fac: "M6 11h12v10H6zM9 11V7a3 3 0 0 1 6 0v4",
    ota: "M12 16V4M7 9l5-5l5 5M4 17v2a1 1 0 0 0 1 1h14a1 1 0 0 0 1-1v-2",
    sys: "M12 3v8M6.3 6.3a8 8 0 1 0 11.4 0"
  };

  // ---------------------------------------------------------------- 状态
  let ws = null;
  let ready = false;     // 收到 hello 之后为 true
  let configured = false; // 收到过 config
  let leaving = false;   // 收到 bye 或已发出 exit/freset
  let otaUploading = false; // 固件上传进行中
  let otaDone = false;   // 固件上传成功，等待重启
  let otaInfo = null;    // GET /ota/info 返回对象
  let otaStatus = "loading"; // loading | ready | unsupported
  let attempt = 0;
  let retryTimer = null;
  let hello = {};
  let caps = {};
  let cellularCaps = {};
  let config = {};
  const status = { dev: {}, gnss: {}, bt: {}, cellular: {} };
  let unlocked = false;
  let reqId = 0;
  const queue = [];
  let inflight = null;
  let ackTimer = null;
  let tableInflight = null;
  const optimistic = {}; // key -> 已发出但未确认的值
  const unsupported = {}; // key -> true（设备回 unsupported）
  const fields = [];     // 已注册设置项
  const views = [];      // 其它刷新函数

  // ---------------------------------------------------------------- 工具
  const byId = (id) => document.getElementById(id);
  const has = (o, k) => Object.prototype.hasOwnProperty.call(o, k);

  function h(tag, attrs, kids) {
    const e = document.createElement(tag);
    for (const k in attrs || {}) {
      const v = attrs[k];
      if (v === null || v === undefined || v === false) continue;
      if (k === "class") e.className = v;
      else if (k === "text") e.textContent = v;
      else if (k.slice(0, 2) === "on") e.addEventListener(k.slice(2), v);
      else e.setAttribute(k, v === true ? "" : v);
    }
    (kids || []).forEach((c) => {
      if (c !== null && c !== undefined && c !== false) e.appendChild(typeof c === "string" ? document.createTextNode(c) : c);
    });
    return e;
  }

  function svg(d, cls) {
    const ns = "http://www.w3.org/2000/svg";
    const s = document.createElementNS(ns, "svg");
    s.setAttribute("viewBox", "0 0 24 24");
    s.setAttribute("class", cls);
    s.setAttribute("aria-hidden", "true");
    const p = document.createElementNS(ns, "path");
    p.setAttribute("d", d);
    s.appendChild(p);
    return s;
  }

  function store(key, val) {
    try {
      if (val === undefined) return window.localStorage.getItem(key);
      window.localStorage.setItem(key, val);
    } catch (_e) { /* 门户小窗或隐私模式禁止存储：静默降级 */ }
    return null;
  }

  function utf8Len(s) {
    return unescape(encodeURIComponent(s)).length;
  }

  function fmtUptime(s) {
    if (typeof s !== "number") return "--";
    const d = Math.floor(s / 86400), hh = Math.floor(s / 3600) % 24, mm = Math.floor(s / 60) % 60;
    return (d ? d + "d " : "") + hh + "h " + mm + "m " + (s % 60) + "s";
  }

  const kb = (b) => (typeof b === "number" ? (b / 1024).toFixed(1) + " KB" : "--");
  const fmtSize = (b) => (typeof b !== "number" ? "--" : b >= 1048576 ? (b / 1048576).toFixed(2) + " MB" : b >= 1024 ? (b / 1024).toFixed(1) + " KB" : b + " B");
  const dash = (v, unit) => (v === undefined || v === null || v === "" ? "--" : String(v) + (unit || ""));

  /** 从 Uint8Array 指定区间提取到首个 \0（不含）为止的有界字节切片。 */
  function readCBytes(u8, off, len) {
    let end = off;
    const lim = Math.min(off + len, u8.length);
    while (end < lim && u8[end] !== 0) end += 1;
    return u8.subarray(off, end);
  }

  /** 按统一 UTF-8 策略解码（保留 BOM，非法/截断字节按最大合法前缀替换为单个 U+FFFD），与 mock 一致。 */
  function decodeUtf8(u8) {
    if (typeof TextDecoder === "function") return new TextDecoder("utf-8", { ignoreBOM: true }).decode(u8);
    let out = "";
    for (let i = 0; i < u8.length;) {
      const b0 = u8[i];
      if (b0 < 0x80) { out += String.fromCharCode(b0); i += 1; continue; }
      let need = 0, lo = 0x80, hi = 0xBF, cp = 0;
      if (b0 >= 0xC2 && b0 <= 0xDF) { need = 1; cp = b0 & 0x1F; }
      else if (b0 >= 0xE0 && b0 <= 0xEF) { need = 2; cp = b0 & 0x0F; if (b0 === 0xE0) lo = 0xA0; else if (b0 === 0xED) hi = 0x9F; }
      else if (b0 >= 0xF0 && b0 <= 0xF4) { need = 3; cp = b0 & 0x07; if (b0 === 0xF0) lo = 0x90; else if (b0 === 0xF4) hi = 0x8F; }
      else { out += "\uFFFD"; i += 1; continue; }
      let j = 1;
      for (; j <= need && i + j < u8.length; j += 1) {
        const bj = u8[i + j];
        if (bj < lo || bj > hi) break;
        cp = (cp << 6) | (bj & 0x3F);
        lo = 0x80; hi = 0xBF;
      }
      if (j > need) {
        if (cp <= 0xFFFF) out += String.fromCharCode(cp);
        else { const v = cp - 0x10000; out += String.fromCharCode(0xD800 | (v >> 10), 0xDC00 | (v & 0x3FF)); }
        i += need + 1;
      } else {
        out += "\uFFFD";
        i += j;
      }
    }
    return out;
  }

  /** 将字符串编码为 UTF-8 原始字节（用于精确比较 project_name）。 */
  function strToUtf8Bytes(s) {
    if (typeof TextEncoder === "function") return new TextEncoder().encode(s);
    const raw = unescape(encodeURIComponent(s));
    const out = new Uint8Array(raw.length);
    for (let i = 0; i < raw.length; i += 1) out[i] = raw.charCodeAt(i);
    return out;
  }

  function bytesEq(a, b) {
    if (a.length !== b.length) return false;
    for (let i = 0; i < a.length; i += 1) if (a[i] !== b[i]) return false;
    return true;
  }

  /** 解析 ESP-IDF 固件镜像头与 esp_app_desc_t（偏移 0/32/48/80）。 */
  function parseOtaHeader(buf) {
    if (!buf || buf.byteLength < OTA_HDR_BYTES) return null;
    const u8 = new Uint8Array(buf);
    if (u8[0] !== OTA_IMG_MAGIC) return null;
    const dv = new DataView(buf);
    if (dv.getUint32(32, true) !== OTA_DESC_MAGIC) return null;
    return {
      version: decodeUtf8(readCBytes(u8, 48, 32)),
      projectBytes: readCBytes(u8, 80, 32)
    };
  }

  // ---------------------------------------------------------------- 配置读取
  /** 读设备 config 中的值，统一成字符串；嵌套的 gga_gate 映射到 gnss.gga_gate.* 键。 */
  function cfgVal(key) {
    let v;
    if (has(config, key)) v = config[key];
    else {
      const m = /^gnss\.gga_gate\.(\w+)$/.exec(key);
      if (m && config.gga_gate && typeof config.gga_gate === "object") v = config.gga_gate[m[1]];
    }
    if (v === undefined || v === null) return undefined;
    if (v === true) return "1";
    if (v === false) return "0";
    return String(v);
  }

  function setCfg(key, v) {
    const m = /^gnss\.gga_gate\.(\w+)$/.exec(key);
    if (m && config.gga_gate && typeof config.gga_gate === "object" && !has(config, key)) {
      config.gga_gate[m[1]] = m[1] === "enabled" ? v === "1" : Number(v);
    } else config[key] = v;
  }

  const val = (key) => (has(optimistic, key) ? optimistic[key] : cfgVal(key));
  const keyBusy = (key) => (inflight && inflight.o.key === key) || queue.some((r) => r.o.key === key);
  const wsPending = () => !!(inflight || queue.length);

  function gateHeld() {
    if (val("gnss.gga_gate.enabled") !== "1") return false;
    const g = status.gnss;
    return !g.fix || g.fix === "none" || typeof g.sats !== "number" || g.sats < (Number(val("gnss.gga_gate.min_sats")) || 0);
  }

  // ---------------------------------------------------------------- SCHEMA
  let gnssCatalog = null;
  let catalogPending = false;
  let catalogDirty = false;
  let catalogBatch = false;
  let catalogStale = false;
  const baseMode = () => status.gnss.mode === "base" || status.gnss.mode === "smartbase";
  const constField = (k, l) => ({ type: "switch", key: "gnss.const." + k, label: l });

  const SCHEMA = [
    { id: "gnss", col: "a", title: "GNSS", icon: "gnss", badge: gnssBadge, items: [
      { type: "tiles" },
      { type: "kv", rows: [["Module", () => dash(status.gnss.state)], ["Model / FW", () => dash(status.gnss.model) + " / " + dash(status.gnss.fw)]] },
      { type: "heading", text: "Positioning rate", prefix: "gnss.rate" },
      { type: "seg", key: "gnss.rate", label: "Positioning rate" },
      { type: "catalog" },
      { type: "heading", text: "Constellations", prefix: "gnss.const." },
      { type: "group", cls: "cols",
        items: [constField("gps", "GPS"), constField("bds", "BeiDou"), constField("glo", "GLONASS"), constField("gal", "Galileo")] },
      { type: "heading", text: "Elevation mask", prefix: "gnss.cutoff" },
      { type: "stepper", key: "gnss.cutoff", label: "Elevation mask", hint: "0–90°", min: 0, max: 90 }
    ] },
    { id: "gate", col: "a", title: "GGA quality gate", icon: "gate", badge: gateBadge, items: [
      { type: "switch", key: "gnss.gga_gate.enabled", label: "Enable gate", hint: "Hold GGA to the phone and NTRIP caster while there is no fix or too few satellites" },
      { type: "stepper", key: "gnss.gga_gate.min_sats", label: "Minimum satellites", hint: "0–40", min: 0, max: 40 }
    ] },
    { id: "cellular", col: "b", title: "4G / NTRIP", icon: "gnss", items: [{ type: "cellular" }] },
    { id: "dev", col: "b", title: "Device", icon: "dev", badge: () => ["Wi-Fi", ""], items: [
      { type: "kv", rows: [
        ["Board", () => dash(hello.board)], ["Firmware", () => dash(hello.fw)], ["Serial number", () => dash(cfgVal("factory.sn"))],
        ["Bluetooth name", () => dash(hello.bt_name)], ["Uptime", () => fmtUptime(status.dev.uptime_s)],
        ["Free memory", () => kb(status.dev.heap_free) + (typeof status.dev.heap_min === "number" ? " (min " + kb(status.dev.heap_min) + ")" : "")],
        ["Largest free block", () => kb(status.dev.heap_largest)],
        ["Last reset", () => dash(status.dev.reset)]] }
    ] },
    { id: "bt", col: "b", title: "Bluetooth", icon: "bt", badge: btBadge, items: [
      { type: "heading", text: "Whitelist" },
      { type: "whitelist" },
      { type: "switch", key: "bt.pair_next", label: "Open pairing on next Bluetooth boot", hint: "Lets a new phone pair once after leaving this page" }
    ] },
    { id: "fac", col: "b", title: "Factory", icon: "fac", closed: true, badge: () => (unlocked ? ["UNLOCKED", "warn"] : ["LOCKED", ""]), items: [
      { type: "factory" }
    ] },
    { id: "ota", col: "b", title: "Firmware update", icon: "ota", badge: otaBadge, items: [
      { type: "ota" }
    ] },
    { id: "sys", col: "b", title: "System", icon: "sys", items: [
      { type: "kv", rows: [["Console", () => dash(hello.console)]] },
      { type: "action", text: "Exit and return to Bluetooth", cls: "pri", cmd: "exit", hint: "Stops the Wi-Fi access point and restarts the receiver in Bluetooth mode." }
    ] }
  ];

  function gnssBadge() {
    const s = status.gnss.state;
    if (!s) return null;
    return [s.toUpperCase(), s === "running" ? "ok" : s === "failed" ? "bad" : "warn"];
  }
  function gateBadge() {
    if (val("gnss.gga_gate.enabled") !== "1") return ["OFF", ""];
    return gateHeld() ? ["HOLDING", "bad"] : ["PASSING", "ok"];
  }
  function btBadge() {
    const wl = status.bt.whitelist;
    return Array.isArray(wl) ? [wl.length + " paired", ""] : null;
  }
  function otaBadge() {
    if (otaUploading) return ["UPDATING", "warn"];
    if (otaDone) return ["DONE", "ok"];
    if (otaStatus === "unsupported") return ["UNSUPPORTED", ""];
    if (!otaInfo) return null;
    if (otaInfo.state === "pending_verify") return ["PENDING", "warn"];
    if (otaInfo.busy) return ["BUSY", "warn"];
    return otaInfo.part ? [otaInfo.part, ""] : null;
  }

  // ---------------------------------------------------------------- 设置项通用部分
  /** 注册设置项：apply(v) 把值画到控件上；ctls 为需要统一禁用的控件。 */
  function reg(f, row, ctls, apply) {
    f.row = row;
    fields.push({ f, row, ctls, apply });
    return row;
  }

  function setKey(f, v) {
    if (v === val(f.key)) return;
    request({ t: "set", key: f.key, value: v }, { key: f.key, label: f.label, row: f.row, okText: f.label + ": " + showVal(f, v) + " saved" });
  }

  /** 设置成功提示里显示的值文本：选项取显示名，开关显示 On/Off。 */
  function showVal(f, v) {
    if (f.type === "seg") return v + " Hz";
    if (f.type === "switch") return v === "1" ? "On" : "Off";
    return v;
  }

  function label(f) {
    return h("span", { class: "lbl" }, [f.label, h("small", { text: f.hint || "" })]);
  }

  const W = {};

  W.switch = (f) => {
    const inp = h("input", { type: "checkbox", role: "switch", onchange: () => setKey(f, inp.checked ? "1" : "0") });
    return reg(f, h("label", { class: "row switch-row" }, [label(f), h("span", { class: "sw" }, [inp, h("i")])]), [inp], (v) => { inp.checked = v === "1"; });
  };

  function optionValues(key) {
    return Array.isArray(caps[key]) ? caps[key].map(String) : [];
  }

  const outputSeconds = (ms) => ms === 0 ? "Off" : (ms / 1000) + " s";

  W.catalog = () => {
    const restore = confirmBtn("Restore defaults", "", () => {
      request({ t: "cmd", name: "gnss.out.defaults" }, {
        label: "Restore defaults", okText: "Default rates restored", ok: refreshGnssCatalog,
        fail: refreshGnssCatalog, timeout: OUTPUT_ACK_MS
      });
    }, "Reset all rates?");
    const standard = confirmBtn("Standard", "", () => applyPreset("Standard", false), "Apply Standard?");
    const low = confirmBtn("Low bandwidth", "", () => applyPreset("Low bandwidth", true), "Apply Low bandwidth?");
    const nmea = h("div");
    const rtcm = h("div");
    const section = (title, rows, buttons) => h("div", { class: "rate-group" }, [
      h("div", { class: "rate-head" }, [
        h("h3", { text: title }), h("div", { class: "actions" }, buttons)
      ]),
      rows
    ]);
    const nmeaGroup = section("NMEA", nmea, [restore]);
    const rtcmGroup = section("RTCM", rtcm, [standard, low]);
    const summary = h("span", { class: "rates-count" });
    const stale = h("p", { class: "note rate-note", role: "status",
      text: "Could not refresh rates. Close and reopen Message rates to retry." });
    const panel = h("details", { class: "rates", hidden: true }, [
      h("summary", null, [h("strong", { text: "Message rates" }), summary]),
      stale, nmeaGroup, rtcmGroup
    ]);
    let shown = null;
    let controls = [];
    let presetProgress = "";

    function setRate(control, value, label, ok, fail) {
      request({ t: "set", key: control.key, value }, {
        key: control.key, label, timeout: OUTPUT_ACK_MS,
        ok: () => {
          control.data[0] = value === "default" ? -1 : Math.round(Number(value) * 1000);
          ok();
        },
        fail
      });
    }

    function applyPreset(title, lowBandwidth) {
      const changes = controls.filter((c) => c.rtcm).map((c) => {
        const [configured, dflt, applied] = c.data;
        const period = lowBandwidth && dflt === 1000 ? (c.name === "RTCM1005" ? 10000 : 2000) : dflt;
        const matches = configured === period ||
          (configured === -1 && dflt === period && applied === period && status.gnss.rtcm_tx);
        return { control: c, value: String(period / 1000), matches };
      }).filter((change) => !change.matches);
      if (changes.some(({ control, value }) =>
        !Array.from(control.select.options).some((option) => option.value === value && !option.disabled))) {
        toast(title + ": preset contains an unsupported period", "err");
        return;
      }
      const finish = () => {
        catalogBatch = false;
        presetProgress = "";
        refreshGnssCatalog();
      };
      const next = (i) => {
        if (i === changes.length) {
          toast(title + " applied", "ok");
          finish();
          return;
        }
        const progress = title + " (" + i + "/" + changes.length + " saved)";
        if (!baseMode()) {
          toast(progress + ": receiver left base mode", "err");
          finish();
          return;
        }
        const { control, value } = changes[i];
        presetProgress = title + " · " + i + "/" + changes.length + " saved";
        setRate(control, value, progress + ", " + control.name, () => next(i + 1), finish);
      };
      catalogBatch = true;
      next(0);
    }

    views.push(() => {
      const base = baseMode();
      const off = !ready || leaving || otaUploading || otaDone;
      let focusKey;
      if (shown !== gnssCatalog) {
        focusKey = controls.find(({ select }) => select === document.activeElement)?.key;
        shown = gnssCatalog;
        const dictionary = shown ? shown.periods : [];
        const classes = shown?.cls || [];
        controls = [];
        Object.entries(shown ? shown.rows : {}).forEach(([name, data]) => {
          const [configured, dflt, applied, mask, cls] = data;
          const kind = classes[cls];
          if (kind !== "nmea" && kind !== "log" && kind !== "rtcm") return;
          const key = "gnss.out." + name.toLowerCase();
          const current = configured === -1 ? "default" : String(configured / 1000);
          const options = dictionary.filter((_period, i) => (mask & (1 << i)) !== 0)
            .sort((a, b) => a - b)
            .map((period) => h("option", { value: String(period / 1000), text: outputSeconds(period) }));
          if (configured !== -1 && !options.some((option) => option.value === current)) {
            options.push(h("option", { value: current, text: outputSeconds(configured), disabled: true }));
          }
          const select = h("select", { "aria-label": name }, [
            h("option", { value: "default", text: "Default (" + outputSeconds(dflt) + ")" }), ...options
          ]);
          const override = h("span", { class: "rate-override",
            title: "Overrides the receiver default", "aria-label": "Overridden" });
          const row = h("label", { class: "rate-row" }, [
            h("span", { class: "rate-name" }, [name, override]),
            select, h("small", { text: "Applied: " + outputSeconds(applied) })
          ]);
          const control = { key, name, data, select, row, override, rtcm: kind === "rtcm" };
          select.addEventListener("change", () => setRate(control, select.value, name, refreshGnssCatalog));
          controls.push(control);
        });
        nmea.replaceChildren(...controls.filter((c) => !c.rtcm).map((c) => c.row));
        rtcm.replaceChildren(...controls.filter((c) => c.rtcm).map((c) => c.row));
      }
      const nmeaCount = nmea.childElementCount;
      const rtcmCount = base ? rtcm.childElementCount : 0;
      let overrides = 0;
      const updating = off || catalogBatch || catalogPending || wsPending();
      controls.forEach(({ key, data, select, override, rtcm: isRtcm }) => {
        const [configured, dflt] = data;
        override.hidden = configured === -1 || configured === dflt;
        if (!override.hidden && (!isRtcm || base)) overrides += 1;
        select.value = optimistic[key] ?? (configured === -1 ? "default" : String(configured / 1000));
        select.disabled = updating || (isRtcm && !base);
        if (key === focusKey && !select.disabled) select.focus({ preventScroll: true });
      });
      panel.hidden = nmeaCount + rtcmCount === 0 && !catalogStale;
      nmeaGroup.hidden = nmeaCount === 0;
      rtcmGroup.hidden = rtcmCount === 0;
      const info = presetProgress || [
        nmeaCount && nmeaCount + " NMEA", rtcmCount && rtcmCount + " RTCM",
        overrides + " overridden"
      ].filter(Boolean).join(" · ");
      if (summary.textContent !== info) summary.textContent = info;
      stale.hidden = !catalogStale;
      restore.disabled = updating;
      standard.disabled = low.disabled = updating || !base || catalogStale;
      [restore, standard, low].forEach((button) => {
        if (button.disabled || !panel.open) button._reset();
      });
    });
    panel.addEventListener("toggle", () => {
      if (panel.open && catalogStale) refreshGnssCatalog();
      else [restore, standard, low].forEach((button) => button._reset());
    });
    return panel;
  };

  function catalogBehind() {
    const current = gnssCatalog?.catalog_rev;
    const latest = status.gnss.catalog_rev;
    // 用序号差判断新旧，目录 ACK 可能早于相同版本的周期状态。
    return Number.isInteger(current) && Number.isInteger(latest) && ((latest - current) | 0) > 0;
  }

  function refreshGnssCatalog() {
    if (!ready || leaving || otaUploading || catalogBatch || catalogPending) return;
    catalogPending = true;
    catalogDirty = false;
    request({ t: "cmd", name: "gnss.catalog" }, {
      ok: (reply) => {
        gnssCatalog = reply;
        catalogPending = false;
        catalogStale = false;
        if (catalogDirty || catalogBehind()) refreshGnssCatalog();
      },
      fail: () => {
        catalogPending = false;
        catalogDirty = false;
        if (ready && !leaving && (gnssCatalog || status.gnss.model)) {
          catalogStale = true;
          toast("Message rates could not refresh", "err");
        }
      },
      silent: true
    });
  }

  W.seg = (f) => {
    const btns = [];
    const row = h("div", { class: "seg", role: "group", "aria-label": f.label });
    let shown = "";
    return reg(f, row, btns, (v) => {
      const values = optionValues(f.key);
      const signature = values.join(",");
      if (signature !== shown) {
        shown = signature;
        btns.splice(0, btns.length, ...values.map((value) => h("button", {
          type: "button", text: showVal(f, value), onclick: () => setKey(f, value)
        })));
        row.replaceChildren(...btns);
      }
      btns.forEach((b, i) => b.setAttribute("aria-pressed", String(values[i] === v)));
    });
  };

  W.stepper = (f) => {
    const inp = h("input", { type: "number", inputmode: "numeric", min: f.min, max: f.max, step: 1, "aria-label": f.label });
    let timer = null;
    const bounds = () => {
      const domain = caps[f.key];
      if (domain && Number.isInteger(domain.min) && Number.isInteger(domain.max) && domain.min <= domain.max) {
        return domain;
      }
      return f;
    };
    const commit = () => {
      clearTimeout(timer);
      timer = null;
      if (!has(caps, f.key) || !ready || leaving || otaUploading || otaDone) return;
      const { min, max } = bounds();
      const n = Number(inp.value);
      if (inp.value === "" || !Number.isInteger(n) || n < min || n > max) {
        toast(f.label + ": enter " + min + "–" + max, "err");
        inp.value = val(f.key) || "";
        return;
      }
      setKey(f, String(n));
    };
    const bump = (d) => {
      const { min, max } = bounds();
      const n = Math.min(max, Math.max(min, (Number(inp.value) || 0) + d));
      inp.value = String(n);
      clearTimeout(timer);
      timer = setTimeout(commit, 700); // 连点时合并为一次设置
    };
    inp.addEventListener("keydown", (e) => { if (e.key === "Enter") inp.blur(); });
    inp.addEventListener("change", commit);
    const minus = h("button", { type: "button", text: "−", "aria-label": "Decrease", onclick: () => bump(-1) });
    const plus = h("button", { type: "button", text: "+", "aria-label": "Increase", onclick: () => bump(1) });
    return reg(f, h("div", { class: "row" }, [label(f), h("div", { class: "step" }, [minus, inp, plus])]), [inp, minus, plus],
      (v) => {
        const { min, max } = bounds();
        inp.min = min;
        inp.max = max;
        if (document.activeElement !== inp && !timer) inp.value = v;
      });
  };

  W.group = (f) => {
    const box = h("div", { class: f.cls || "" }, f.items.map((it) => W[it.type](it)));
    const note = h("p", { class: "note", text: f.empty || "", hidden: true });
    const subs = f.items;
    views.push(() => {
      const none = configured && subs.every((it) => it.row.hidden);
      note.hidden = !none || !f.empty;
      box.hidden = none;
    });
    return h("div", null, [box, note]);
  };

  W.heading = (f) => {
    const title = h("h3", { class: "gh", text: f.text });
    if (f.prefix) views.push(() => { title.hidden = !Object.keys(caps).some((key) => key.startsWith(f.prefix)); });
    return title;
  };

  W.hint = (f) => {
    const p = h("p", { class: "hint" });
    views.push(() => { p.textContent = f.text(); });
    return p;
  };

  W.kv = (f) => {
    const dl = h("dl", { class: "kv" });
    const dds = f.rows.map((r) => {
      const dd = h("dd");
      dl.appendChild(h("dt", { text: r[0] }));
      dl.appendChild(dd);
      return dd;
    });
    views.push(() => f.rows.forEach((r, i) => { dds[i].textContent = r[1](); }));
    return dl;
  };

  W.tiles = () => {
    const mk = (name) => {
      const b = h("b", { text: "--" });
      return [h("div", { class: "tile" }, [h("small", { text: name }), b]), b];
    };
    const t = [mk("Fix"), mk("Satellites"), mk("H. accuracy"), mk("Rate")];
    views.push(() => {
      const g = status.gnss;
      const fx = FIX[g.fix];
      t[0][1].textContent = fx ? fx[0] : "--";
      t[0][1].className = fx ? fx[1] : "";
      t[1][1].textContent = dash(g.sats);
      t[2][1].textContent = typeof g.hacc_mm === "number" ? (g.hacc_mm >= 1000 ? (g.hacc_mm / 1000).toFixed(2) + " m" : g.hacc_mm + " mm") : "--";
      t[3][1].textContent = dash(g.hz, " Hz");
    });
    return h("div", { class: "tiles" }, t.map((x) => x[0]));
  };

  /** 二次确认按钮：第一次点击进入 3 s 倒计时，期间再点才执行。 */
  function confirmBtn(text, cls, fire, armText) {
    let left = 0;
    let timer = null;
    const prompt = armText || "Tap again to confirm";
    const b = h("button", { type: "button", class: "btn full " + cls, text });
    const reset = () => { clearInterval(timer); timer = null; b.textContent = text; b.classList.remove("arm"); };
    b._reset = reset;
    b.addEventListener("click", () => {
      if (!timer) {
        left = 3;
        b.classList.add("arm");
        b.textContent = prompt + " (" + left + ")";
        timer = setInterval(() => {
          left -= 1;
          if (left <= 0) reset();
          else b.textContent = prompt + " (" + left + ")";
        }, 1000);
        return;
      }
      reset();
      fire();
    });
    return b;
  }

  function command(name, btn, okText) {
    request({ t: "cmd", name }, {
      btn,
      okText,
      ok: () => {
        if (otaUploading || otaDone) return;
        leaving = true;
        banner("The receiver is restarting. You can close this page.");
      }
    });
  }

  W.action = (f) => {
    const b = confirmBtn(f.text, f.cls, () => command(f.cmd, b, "Restarting…"));
    views.push(() => { b.disabled = !ready || leaving || otaUploading; });
    return h("div", null, [b, h("p", { class: "hint", text: f.hint })]);
  };

  /** MAC 输入：去掉非十六进制字符、转大写、每两位补冒号。 */
  function fmtMac(s) {
    const hex = s.toUpperCase().replace(/[^0-9A-F]/g, "").slice(0, 12);
    return hex.replace(/(..)(?=.)/g, "$1:");
  }

  W.cellular = () => {
    const controls = [
      ["net.enable", "Enable 4G", "select"], ["net.apn", "APN", "text"],
      ["net.user", "4G username", "text"], ["net.pass", "4G password", "password"],
      ["net.auth", "Authentication (0–3)", "number"],
      ["ntrip.enable", "Enable NTRIP", "select"], ["ntrip.host", "Caster host", "text"],
      ["ntrip.port", "Port", "number"], ["ntrip.mount", "Mountpoint", "text"],
      ["ntrip.user", "Username", "text"], ["ntrip.pass", "Password", "password"],
      ["ntrip.gga_interval", "GGA interval (s)", "number"], ["rtcm.source", "RTCM source", "select"]
    ].map(([key, name, type]) => {
      const input = type === "select" ? h("select", { "aria-label": name })
        : h("input", { class: "in", type, autocomplete: "off", "aria-label": name });
      const item = { key, name, type, input, dirty: false, domain: "" };
      input.addEventListener("input", () => { item.dirty = true; refresh(); });
      item.row = h("label", { class: "row" }, [h("span", { class: "lbl", text: name }), input]);
      return item;
    });
    const save = h("button", { type: "button", class: "btn pri", text: "Save 4G / NTRIP" });
    const summary = h("p", { class: "hint" });
    const fetchMounts = h("button", { type: "button", class: "btn", text: "Fetch mountpoints" });
    const picker = h("select", { "aria-label": "Fetched mountpoints", hidden: true });
    const mount = controls.find((c) => c.key === "ntrip.mount");
    const casterFields = controls.filter((c) => c.key === "ntrip.host" || c.key === "ntrip.port");
    const caster = () => JSON.stringify(casterFields.map((c) => cfgVal(c.key)));
    let fetching = false;
    let resultCaster = "";
    picker.addEventListener("change", () => {
      if (!picker.value) return;
      mount.input.value = picker.value;
      mount.dirty = true;
      refresh();
    });
    fetchMounts.addEventListener("click", () => {
      const requestedCaster = caster();
      resultCaster = "";
      fetching = true;
      request({ t: "cmd", name: "ntrip.table" }, {
        table: true,
        label: "Mountpoints",
        ok: (reply) => {
          fetching = false;
          if (requestedCaster !== caster()) return;
          const names = Array.isArray(reply.mounts) ? reply.mounts : [];
          picker.replaceChildren(h("option", { value: "", text: "Choose a mountpoint" }),
            ...names.map((name) => h("option", { value: name, text: name })));
          resultCaster = names.length ? requestedCaster : "";
          if (!names.length) toast("Caster returned no selectable mountpoints", "ok");
        },
        fail: () => { fetching = false; }
      });
    });
    let saving = false;
    const stop = () => { saving = false; refresh(); };
    save.addEventListener("click", () => {
      const edits = controls.filter((c) => c.dirty && has(caps, c.key));
      const netSwitch = edits.findIndex((c) => c.key === "net.enable");
      if (netSwitch >= 0 && edits[netSwitch].input.value === "1") {
        // 先保存 APN 组的各字段，再用最新配置拨号。
        edits.push(...edits.splice(netSwitch, 1));
      }
      if (edits.some((c) => !c.input.checkValidity())) {
        toast("Enter values within their allowed ranges", "err");
        return;
      }
      if (!edits.length) return;
      saving = true;
      const next = (index) => {
        if (index === edits.length) {
          const enabling = edits.some((c) => c.key === "net.enable" && c.input.value === "1");
          toast(enabling ? "4G enable requested" : "4G / NTRIP saved", "ok");
          stop();
          return;
        }
        const c = edits[index];
        request({ t: "set", key: c.key, value: c.input.value }, {
          label: c.name,
          ok: () => { c.dirty = false; if (c.type === "password") c.input.value = ""; next(index + 1); },
          fail: stop
        });
      };
      next(0);
    });
    views.push(() => {
      const visible = has(caps, "net.enable");
      const card = byId("card-cellular");
      if (card) card.hidden = !visible;
      const off = !ready || leaving || otaUploading || saving;
      controls.forEach((c) => {
        const domain = caps[c.key];
        c.row.hidden = !domain;
        if (!domain) return;
        c.input.disabled = off;
        if (Array.isArray(domain)) {
          const signature = domain.join(",");
          if (signature !== c.domain) {
            c.domain = signature;
            c.input.replaceChildren(...domain.map((value) => h("option", {
              value: String(value), text: value === 1 ? "On" : value === 0 ? "Off" : String(value)
            })));
          }
        } else {
          if (Number.isInteger(domain.maxLen)) c.input.maxLength = domain.maxLen;
          if (Number.isInteger(domain.min)) { c.input.min = domain.min; c.input.max = domain.max; }
        }
        if (!c.dirty) {
          c.input.value = c.type === "password" ? "" : (val(c.key) ?? "");
        }
        if (c.type === "password") {
          c.input.placeholder = config[c.key]?.set ? "Password set" : "";
        }
      });
      save.disabled = off;
      const info = status.cellular;
      const casterEdited = casterFields.some((c) => c.dirty);
      fetchMounts.disabled = off || fetching || info.phase !== "ready" ||
        cfgVal("net.enable") !== "1" || !cfgVal("ntrip.host") || casterEdited;
      fetchMounts.textContent = fetching ? "Fetching mountpoints…" : "Fetch mountpoints";
      picker.hidden = !resultCaster || resultCaster !== caster() || casterEdited;
      picker.disabled = off || fetching;
      if (!ready) resultCaster = "";
      const csq = Number.isInteger(info.csq) && info.csq >= 0 && info.csq <= 31 ? info.csq : "--";
      summary.textContent = "4G " + (info.phase || "--") + " · SIM " + (info.sim || "--") +
        " · CSQ " + csq + " · IP " + (info.ip || "--") + " · NTRIP " + (info.ntrip || "--") +
        (info.enable_pending ? " · Enable pending" : "");
    });
    return h("div", null, [
      ...controls.map((c) => c.row),
      h("div", { class: "actions cellular-actions" }, [save, fetchMounts, picker]),
      h("p", { class: "hint", text: "Save the caster host and port before fetching mountpoints. 4G enable is stored after a successful connection." }),
      summary
    ]);
  };

  W.whitelist = () => {
    const list = h("ul", { class: "list" });
    const inp = h("input", { class: "in", placeholder: "AA:BB:CC:DD:EE:FF", maxlength: 17, autocapitalize: "characters", autocomplete: "off", spellcheck: "false", "aria-label": "Phone Bluetooth MAC" });
    const add = h("button", { type: "button", class: "btn pri", text: "Add" });
    const tip = h("p", { class: "hint", text: "Bluetooth MAC address of the phone, 12 hex digits." });
    let shown = "";
    inp.addEventListener("input", () => {
      inp.value = fmtMac(inp.value);
      inp.classList.toggle("bad", inp.value.length === 17 && !MAC_RE.test(inp.value));
      add.disabled = !ready || leaving || otaUploading || !MAC_RE.test(inp.value);
    });
    const doAdd = () => {
      const mac = inp.value;
      if (!MAC_RE.test(mac)) return;
      if ((status.bt.whitelist || []).indexOf(mac) >= 0) { toast("Already in the whitelist", "warn"); return; }
      request({ t: "set", key: "bt.wl.add", value: mac }, { btn: add, label: "Whitelist", okText: mac + " added", ok: () => { inp.value = ""; add.disabled = true; } });
    };
    add.addEventListener("click", doAdd);
    inp.addEventListener("keydown", (e) => { if (e.key === "Enter") doAdd(); });
    views.push(() => {
      const off = !ready || leaving || otaUploading;
      const wl = status.bt.whitelist;
      const sig = JSON.stringify(wl || null) + ready;
      add.disabled = off || !MAC_RE.test(inp.value);
      inp.disabled = off;
      if (sig === shown) {
        list.querySelectorAll("button").forEach((b) => { b.disabled = off; });
        return;
      }
      shown = sig;
      list.textContent = "";
      if (!Array.isArray(wl)) list.appendChild(h("li", { class: "empty", text: "--" }));
      else if (!wl.length) list.appendChild(h("li", { class: "empty", text: "Empty — any phone may connect while pairing is open." }));
      else wl.forEach((mac) => {
        const rm = h("button", { type: "button", class: "btn sm danger", text: "Remove", disabled: off, "aria-label": "Remove " + mac });
        rm.addEventListener("click", () => request({ t: "set", key: "bt.wl.del", value: mac }, { btn: rm, label: "Whitelist", okText: mac + " removed" }));
        list.appendChild(h("li", null, [h("span", { text: mac }), rm]));
      });
    });
    return h("div", null, [list, h("div", { class: "line" }, [inp, add]), tip]);
  };

  W.factory = () => {
    const tok = h("input", { class: "in", type: "password", placeholder: "Unlock token", autocomplete: "off", "aria-label": "Factory unlock token" });
    const unlockBtn = h("button", { type: "button", class: "btn pri", text: "Unlock" });
    const doUnlock = () => {
      if (!tok.value) return;
      request({ t: "unlock", token: tok.value }, { btn: unlockBtn, okText: "Factory functions unlocked", ok: () => { unlocked = true; tok.value = ""; } });
    };
    unlockBtn.addEventListener("click", doUnlock);
    tok.addEventListener("keydown", (e) => { if (e.key === "Enter") doUnlock(); });
    const lockedBox = h("div", null, [h("p", { class: "hint", text: "Enter the factory token to change the serial number or reset the receiver. Unlock ends when this page disconnects." }), h("div", { class: "line" }, [tok, unlockBtn])]);

    const sn = h("input", { class: "in", maxlength: 16, placeholder: "Serial number", autocapitalize: "characters", autocomplete: "off", "aria-label": "Serial number" });
    const snBtn = h("button", { type: "button", class: "btn pri", text: "Write" });
    const snTip = h("p", { class: "hint", text: "1–16 characters: letters, digits and '-'." });
    sn.addEventListener("input", () => {
      sn.classList.toggle("bad", sn.value !== "" && !SN_RE.test(sn.value));
      snBtn.disabled = !ready || leaving || otaUploading || !SN_RE.test(sn.value) || sn.value === cfgVal("factory.sn");
    });
    snBtn.addEventListener("click", () => {
      if (!SN_RE.test(sn.value)) return;
      request({ t: "set", key: "factory.sn", value: sn.value }, { btn: snBtn, label: "Serial number", okText: "Serial number written" });
    });
    const reset = confirmBtn("Factory reset", "danger", () => command("freset", reset, "Factory reset started"));
    const openBox = h("div", null, [h("h3", { class: "gh", text: "Serial number" }), h("div", { class: "line" }, [sn, snBtn]), snTip,
      h("h3", { class: "gh", text: "Reset" }), reset, h("p", { class: "hint", text: "Erases all settings and restarts the receiver." })]);

    views.push(() => {
      const off = !ready || leaving || otaUploading;
      lockedBox.hidden = unlocked;
      openBox.hidden = !unlocked;
      tok.disabled = unlockBtn.disabled = off;
      if (document.activeElement !== sn && !sn.value) sn.value = cfgVal("factory.sn") || "";
      sn.disabled = off;
      snBtn.disabled = off || !SN_RE.test(sn.value) || sn.value === cfgVal("factory.sn");
      reset.disabled = off;
    });
    return h("div", null, [lockedBox, openBox]);
  };

  W.ota = () => {
    let selectedFile = null;
    let fileValid = false;
    let pickSeq = 0;

    const note = h("p", { class: "note", text: "Reading firmware info…" });
    const infoKv = W.kv({ rows: [
      ["Current version", () => dash(otaInfo && otaInfo.running)],
      ["Running partition", () => dash(otaInfo && otaInfo.part)],
      ["State", () => (otaInfo && otaInfo.state ? (OTA_STATE[otaInfo.state] || otaInfo.state) : "--")],
      ["Other slot version", () => (!otaInfo ? "--" : (otaInfo.other === null || otaInfo.other === undefined || otaInfo.other === "" ? "None" : String(otaInfo.other)))]
    ] });
    const fileInp = h("input", { type: "file", accept: ".bin", class: "ota-file", "aria-label": "Choose firmware file" });
    const cmpLine = h("p", { class: "ota-msg", hidden: true });
    const sameHint = h("p", { class: "ota-msg warn", text: "Same version", hidden: true });
    const errLine = h("p", { class: "ota-msg", hidden: true });
    const progFill = h("div", { class: "prog-fill" });
    const progLeft = h("span", { text: "0%" });
    const progRight = h("span", { text: "" });
    const progBox = h("div", { class: "prog", hidden: true }, [
      h("div", { class: "prog-bar" }, [progFill]),
      h("div", { class: "prog-txt" }, [progLeft, progRight])
    ]);
    const setMsg = (el, text, cls) => {
      el.hidden = !text;
      el.textContent = text || "";
      el.className = "ota-msg" + (cls ? " " + cls : "");
    };
    const setProg = (pct, leftText, rightText) => {
      progBox.hidden = false;
      progFill.style.width = pct + "%";
      progLeft.textContent = leftText;
      progRight.textContent = rightText || "";
    };
    const uploadBtn = confirmBtn("Upload and update", "pri", () => startUpload(), "Tap again to confirm: replaces current firmware");
    const tip = h("p", { class: "hint", text: "This replaces the current firmware. Keep the receiver powered and stay on its Wi-Fi until it restarts." });
    const rollbackBtn = confirmBtn("Switch to the other version", "danger", () => startRollback(), "Tap again to confirm: switch firmware");
    const panel = h("div", { hidden: true }, [infoKv, fileInp, cmpLine, sameHint, progBox, errLine, uploadBtn, tip, rollbackBtn]);

    fileInp.addEventListener("change", () => {
      pickSeq += 1;
      const seq = pickSeq;
      uploadBtn._reset();
      selectedFile = null;
      fileValid = false;
      progBox.hidden = true;
      setMsg(cmpLine, "", "");
      sameHint.hidden = true;
      setMsg(errLine, "", "");
      refresh();
      const file = fileInp.files && fileInp.files[0];
      if (!file || !otaInfo) return;

      const reader = new FileReader();
      reader.onerror = () => {
        if (seq !== pickSeq) return;
        setMsg(errLine, "Cannot read the selected file", "bad");
        refresh();
      };
      reader.onload = () => {
        if (seq !== pickSeq) return;
        const parsed = parseOtaHeader(reader.result);
        const hdrOk = !!(parsed && file.size > OTA_HDR_BYTES && bytesEq(parsed.projectBytes, strToUtf8Bytes(otaInfo.project)));
        const maxBytes = typeof otaInfo.max === "number" ? otaInfo.max : 0;
        const sizeOk = !(maxBytes > 0 && file.size > maxBytes);
        if (!hdrOk && !sizeOk) {
          setMsg(errLine, "File too large (" + fmtSize(file.size) + ", limit " + fmtSize(maxBytes) + "). Not firmware for this receiver", "bad");
        } else if (!hdrOk) {
          setMsg(errLine, "Not firmware for this receiver", "bad");
        } else if (!sizeOk) {
          setMsg(errLine, "File too large (" + fmtSize(file.size) + ", limit " + fmtSize(maxBytes) + ")", "bad");
        } else {
          selectedFile = file;
          fileValid = true;
          const curVer = otaInfo.running || "(unknown)";
          const newVer = parsed.version || "(unknown)";
          setMsg(cmpLine, "Current " + curVer + " → new " + newVer + " (" + fmtSize(file.size) + ")", "");
          sameHint.hidden = parsed.version !== otaInfo.running;
        }
        refresh();
      };
      reader.readAsArrayBuffer(file.slice(0, OTA_HDR_BYTES));
    });

    function finishUpload(ok, msg, showProgress = true) {
      otaUploading = false;
      if (ok) {
        otaDone = true;
        leaving = true;
        clearTimeout(retryTimer);
        if (showProgress) setProg(100, "100% · Update complete", fmtSize(selectedFile ? selectedFile.size : 0));
        setMsg(errLine, msg, "ok");
        banner(msg);
        toast(msg, "ok");
        setConn("ok", "Rebooting");
      } else {
        progBox.hidden = true;
        progFill.style.width = "0%";
        progLeft.textContent = "0%";
        progRight.textContent = "";
        setMsg(errLine, msg, "bad");
        toast(msg, "err");
        if (!ws && !leaving) connect();
      }
      refresh();
    }

    function startUpload() {
      if (!fileValid || !selectedFile || otaUploading || otaDone || leaving || wsPending()) return;
      const file = selectedFile;
      clearTimeout(retryTimer);
      retryTimer = null;
      otaUploading = true;
      setMsg(errLine, "", "");
      setProg(0, "0% · Uploading…", "0 B / " + fmtSize(file.size));
      refresh();

      const xhr = new XMLHttpRequest();
      let settled = false;
      let stallTimer = null;
      let lastLoaded = -1;
      const timeoutMsg = "Upload timed out with no reply. Check the receiver and try again";
      const clearWatch = () => { clearTimeout(stallTimer); stallTimer = null; };
      const armWatch = () => {
        clearWatch();
        stallTimer = setTimeout(() => {
          if (settled) return;
          settled = true;
          clearWatch();
          try { xhr.abort(); } catch (_e) { /* 忽略中止异常 */ }
          finishUpload(false, timeoutMsg);
        }, OTA_STALL_MS);
      };

      xhr.open("POST", "/ota", true);
      xhr.timeout = OTA_TOTAL_MS;
      xhr.setRequestHeader("Content-Type", "application/octet-stream");
      xhr.upload.onprogress = (e) => {
        if (!otaUploading || settled) return;
        if (typeof e.loaded === "number" && e.loaded > lastLoaded) {
          lastLoaded = e.loaded;
          armWatch();
        }
        const total = e.lengthComputable && e.total > 0 ? e.total : file.size;
        const pct = total > 0 ? Math.min(100, Math.round((e.loaded * 100) / total)) : 0;
        setProg(pct, pct >= 100 ? "100% · Verifying…" : pct + "% · Uploading…", fmtSize(e.loaded) + " / " + fmtSize(total));
      };
      xhr.onload = () => {
        if (settled) return;
        settled = true;
        clearWatch();
        let res = null;
        try { res = JSON.parse(xhr.responseText); } catch (_e) { /* 非 JSON 应答 */ }
        if (xhr.status === 200 && res && res.ok === true) {
          const ms = typeof res.reboot_ms === "number" && res.reboot_ms > 0 ? res.reboot_ms : 1500;
          const sec = ms % 1000 === 0 ? String(ms / 1000) : String(Number((ms / 1000).toFixed(1)));
          finishUpload(true, "Update complete. The receiver restarts in Bluetooth mode in about " + sec + " s and the access point closes");
          return;
        }
        const code = res && typeof res.err === "string" ? res.err : "";
        const text = OTA_ERR[code] || ("Update failed (" + (code || ("HTTP " + xhr.status)) + ")");
        finishUpload(false, text);
      };
      xhr.ontimeout = () => {
        if (settled) return;
        settled = true;
        clearWatch();
        finishUpload(false, timeoutMsg);
      };
      xhr.onerror = () => {
        if (settled) return;
        settled = true;
        clearWatch();
        finishUpload(false, "Connection lost, the receiver is still running the old firmware");
      };
      xhr.onabort = () => {
        if (settled) return;
        settled = true;
        clearWatch();
        finishUpload(false, "Connection lost, the receiver is still running the old firmware");
      };
      armWatch();
      xhr.send(file);
    }

    function startRollback() {
      if (!otaInfo || otaInfo.other == null || otaInfo.busy || otaUploading || otaDone || leaving || wsPending()) return;
      clearTimeout(retryTimer);
      otaUploading = true;
      setMsg(errLine, "", "");
      refresh();

      const xhr = new XMLHttpRequest();
      xhr.open("POST", "/ota/rollback", true);
      xhr.timeout = 15000;
      xhr.onload = () => {
        let res = null;
        try { res = JSON.parse(xhr.responseText); } catch (_e) { /* 非 JSON 应答 */ }
        if (xhr.status === 200 && res && res.ok === true) {
          finishUpload(true, "Switching to " + (res.ver || "the other firmware") + ". The receiver is restarting", false);
          return;
        }
        const code = res && res.err;
        finishUpload(false, OTA_ERR[code] || ("Firmware switch failed (HTTP " + xhr.status + ")"), false);
        if (code === "no_valid_other" || code === "busy") fetchOtaInfo();
      };
      xhr.onerror = xhr.ontimeout = () => finishUpload(false, "No reply to the firmware switch. Check the receiver", false);
      xhr.send();
    }

    views.push(() => {
      if (otaStatus === "ready" && otaInfo) {
        note.hidden = true;
        panel.hidden = false;
      } else {
        note.hidden = false;
        note.textContent = otaStatus === "unsupported" ? "This receiver does not support web updates" : "Reading firmware info…";
        panel.hidden = true;
      }
      const locked = otaUploading || otaDone || leaving;
      fileInp.disabled = locked;
      uploadBtn.disabled = locked || !fileValid || wsPending();
      if (uploadBtn.disabled) uploadBtn._reset();
      rollbackBtn.disabled = locked || !otaInfo || otaInfo.other == null || otaInfo.busy || wsPending();
      if (rollbackBtn.disabled) rollbackBtn._reset();
    });
    return h("div", null, [note, panel]);
  };

  // ---------------------------------------------------------------- 卡片
  function buildCards() {
    SCHEMA.forEach((c) => {
      const badge = h("span", { class: "badge", hidden: true });
      const card = h("details", { class: "card", id: "card-" + c.id }, [
        h("summary", null, [svg(ICONS[c.icon], "ic"), h("h2", { text: c.title }), badge, svg("M6 9l6 6l6-6", "chev")]),
        h("div", { class: "body" }, c.items.map((it) => W[it.type](it)))
      ]);
      const saved = store("rtk.card." + c.id);
      card.open = saved === null ? !c.closed : saved === "1";
      card.addEventListener("toggle", () => store("rtk.card." + c.id, card.open ? "1" : "0"));
      if (c.badge) {
        views.push(() => {
          const b = c.badge();
          badge.hidden = !b;
          if (b) { badge.textContent = b[0]; badge.className = "badge " + b[1]; }
        });
      }
      byId("col-" + c.col).appendChild(card);
    });
  }

  // ---------------------------------------------------------------- 刷新
  function refresh() {
    const off = !ready || leaving || otaUploading;
    document.body.classList.toggle("offline", !ready && !leaving && !otaUploading);
    fields.forEach((x) => {
      const v = val(x.f.key);
      x.row.hidden = !has(caps, x.f.key) || (configured && v === undefined);
      if (v !== undefined) x.apply(v);
      const unsup = !!unsupported[x.f.key];
      const busy = keyBusy(x.f.key);
      x.row.classList.toggle("unsup", unsup);
      x.row.classList.toggle("pending", busy);
      x.ctls.forEach((c) => { c.disabled = off || unsup || busy || v === undefined; });
    });
    views.forEach((fn) => fn());
    topBar();
  }

  function pill(id, text, cls) {
    const p = byId(id);
    p.className = "pill " + (cls || "");
    p.lastChild.textContent = text;
  }

  function topBar() {
    const g = status.gnss;
    const fx = FIX[g.fix];
    pill("p-fix", "Fix " + (fx ? fx[0] : "--"), fx ? fx[1] : "");
    pill("p-sats", "Sats " + dash(g.sats), "");
    byId("p-gate").hidden = !gateHeld();
    byId("dev-name").textContent = hello.bt_name || "--";
  }

  function setConn(kind, text) {
    pill("p-conn", text, kind);
    byId("p-conn").firstChild.className = "dot";
  }

  function banner(text) {
    const b = byId("banner");
    b.hidden = !text;
    b.textContent = text || "";
  }

  function toast(msg, kind) {
    const box = byId("toasts");
    while (box.childNodes.length >= 3) box.removeChild(box.firstChild);
    const t = h("div", { class: "toast " + (kind || ""), text: msg, role: kind === "err" ? "alert" : "status" });
    box.appendChild(t);
    setTimeout(() => { if (t.parentNode) t.parentNode.removeChild(t); }, kind === "err" ? 4500 : 3000);
  }

  // ---------------------------------------------------------------- 请求队列
  function request(payload, o) {
    if (!ready || leaving || otaUploading) { toast(otaUploading ? "Firmware update in progress, settings are locked" : "Not connected", "err"); if (o.fail) o.fail(); return; }
    if (o.key) optimistic[o.key] = payload.value;
    if (o.btn) o.btn.disabled = true;
    queue.push({ payload, o });
    refresh();
    pump();
  }

  function pump() {
    if (inflight || !queue.length || !ws || ws.readyState !== 1 || otaUploading || otaDone || leaving) return;
    const r = queue.shift();
    reqId = (reqId % 65535) + 1;
    r.payload.id = reqId;
    const raw = JSON.stringify(r.payload);
    if (utf8Len(raw) > MAX_FRAME) { settle(r, "too_long"); pump(); return; }
    if (r.o.table) {
      tableInflight = r;
      r.timer = setTimeout(() => {
        tableInflight = null;
        settle(r, "timeout");
      }, TABLE_ACK_MS);
    } else {
      inflight = r;
      ackTimer = setTimeout(() => {
        inflight = null;
        settle(r, "timeout");
        pump();
      }, r.o.timeout || ACK_MS);
    }
    try {
      ws.send(raw);
    } catch (_e) {
      if (r.o.table) { clearTimeout(r.timer); tableInflight = null; }
      else { clearTimeout(ackTimer); inflight = null; }
      settle(r, "disconnected");
    }
    if (r.o.table) pump();
  }

  /** 结束一条请求：失败则丢弃乐观值（控件回到 config 值）并提示。 */
  function settle(r, err, quiet, reply) {
    const o = r.o;
    if (o.btn) o.btn.disabled = false;
    if (err) {
      if (o.key) {
        delete optimistic[o.key];
        if (err === "unsupported") unsupported[o.key] = true;
      }
      if (o.fail) o.fail();
      if (!quiet && !o.silent) toast((o.label ? o.label + ": " : "") + (ERR[err] || "Failed (" + err + ")"), "err");
    } else {
      // 成功：先把值写入本地 config，随后设备推送的 config 帧再覆盖为真值。
      if (o.key && has(optimistic, o.key) && !keyBusy(o.key)) {
        setCfg(o.key, optimistic[o.key]);
        delete optimistic[o.key];
      }
      if (o.okText) toast(o.okText, "ok");
      if (o.ok) o.ok(reply);
    }
    refresh();
  }

  function dropAll() {
    clearTimeout(ackTimer);
    const all = (inflight ? [inflight] : []).concat(queue.splice(0));
    inflight = null;
    if (tableInflight) {
      clearTimeout(tableInflight.timer);
      all.push(tableInflight);
      tableInflight = null;
    }
    all.forEach((r) => settle(r, "disconnected", true));
    if (all.length && !otaUploading) toast("Connection lost, pending changes were not applied", "err");
  }

  // ---------------------------------------------------------------- 消息
  function onMessage(m) {
    if (otaDone) return;
    switch (m.t) {
      case "hello":
        hello = m;
        gnssCatalog = null;
        catalogStale = false;
        status.gnss = {};
        caps = m.caps || {};
        cellularCaps = {};
        unlocked = !!m.factory;
        ready = true;
        attempt = 0;
        banner("");
        setConn("ok", "Connected");
        break;
      case "caps":
        if (m.cellular) {
          cellularCaps = m.caps || {};
          caps = { ...caps, ...cellularCaps };
        } else {
          caps = { ...(m.caps || {}), ...cellularCaps };
        }
        Object.keys(unsupported).forEach((key) => delete unsupported[key]);
        break;
      case "config":
        config = m;
        configured = true;
        Object.keys(optimistic).forEach((k) => { if (!keyBusy(k)) delete optimistic[k]; });
        break;
      case "status": {
        const previous = status.gnss;
        // 只带变化的组；组内缺失字段表示不可得，所以整组替换而不是合并。
        ["dev", "gnss", "bt", "cellular"].forEach((g) => { if (m[g] && typeof m[g] === "object") status[g] = m[g]; });
        const current = status.gnss;
        if (previous.model !== current.model || previous.mode !== current.mode ||
            previous.rtcm_tx !== current.rtcm_tx || (!previous.state && current.state)) {
          catalogDirty = true;
        }
        if (catalogDirty || (previous.catalog_rev !== current.catalog_rev && catalogBehind())) {
          refreshGnssCatalog();
        }
        break;
      }
      case "ack": {
        if (tableInflight && m.id === tableInflight.payload.id) {
          const r = tableInflight;
          tableInflight = null;
          clearTimeout(r.timer);
          settle(r, m.ok ? null : (m.err || "failed"), false, m);
          return;
        }
        if (!inflight || m.id !== inflight.payload.id) return; // 迟到的 ack（已超时）忽略
        clearTimeout(ackTimer);
        const r = inflight;
        inflight = null;
        settle(r, m.ok ? null : (m.err || "failed"), false, m);
        pump();
        return;
      }
      case "bye":
        if (otaUploading) return;
        leaving = true;
        dropAll();
        banner(m.reason === "freset" ? "Factory reset done. The receiver is restarting; you can close this page."
          : m.reason === "idle" ? "Closed after inactivity. The receiver is back in Bluetooth mode."
            : "The receiver is returning to Bluetooth mode. You can close this page.");
        setConn("", "Closed");
        if (ws) ws.close();
        break;
      default:
        return;
    }
    refresh();
  }

  // ---------------------------------------------------------------- OTA 信息查询
  function fetchOtaInfo() {
    const xhr = new XMLHttpRequest();
    xhr.open("GET", "/ota/info", true);
    xhr.timeout = 5000;
    const fail = () => {
      otaInfo = null;
      otaStatus = "unsupported";
      refresh();
    };
    xhr.onload = () => {
      if (xhr.status !== 200) { fail(); return; }
      let d = null;
      try { d = JSON.parse(xhr.responseText); } catch (_e) { fail(); return; }
      if (!d || typeof d.running !== "string" || typeof d.project !== "string" || typeof d.max !== "number") {
        fail();
        return;
      }
      otaInfo = d;
      otaStatus = "ready";
      refresh();
    };
    xhr.onerror = fail;
    xhr.ontimeout = fail;
    xhr.send();
  }

  // ---------------------------------------------------------------- 连接
  function connect() {
    clearTimeout(retryTimer);
    if (leaving || otaUploading) return;
    setConn("warn", attempt ? "Reconnecting" : "Connecting");
    const host = location.host || "192.168.10.12";
    let s;
    try {
      s = new WebSocket((location.protocol === "https:" ? "wss://" : "ws://") + host + "/ws");
    } catch (_e) {
      retry();
      return;
    }
    ws = s;
    s.onmessage = (e) => {
      let m;
      try { m = JSON.parse(e.data); } catch (_e) { return; }
      if (m && typeof m.t === "string") onMessage(m);
    };
    s.onerror = () => { try { s.close(); } catch (_e) { /* 已关闭 */ } };
    s.onclose = () => {
      if (ws !== s) return;
      ws = null;
      ready = false;
      unlocked = false; // 协议：断开即失效
      dropAll();
      if (otaUploading) {
        setConn("warn", "Upgrading");
      } else if (!leaving) {
        retry();
      }
      refresh();
    };
  }

  function retry() {
    if (leaving || otaUploading) return;
    const d = BACKOFF_S[Math.min(attempt, BACKOFF_S.length - 1)];
    attempt += 1;
    setConn("bad", "Offline · retry in " + d + " s");
    banner("Connection to the receiver lost. Check that this phone is still on the receiver's Wi-Fi.");
    retryTimer = setTimeout(connect, d * 1000);
  }

  buildCards();
  refresh();
  fetchOtaInfo();
  connect();
})();
