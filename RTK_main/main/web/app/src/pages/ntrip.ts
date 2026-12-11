// Correction 页面（原 NTRIP 页）：头部差分模式分段控件、链路卡、NTRIP 表单+底部保存条与实时状态卡。
import type { Lifecycle } from "../core/lifecycle";
import { t } from "../i18n";
import {
    capOptions, casterDirty, configBool, configString, getTableController, isFormSaving, subscribeFormSave,
} from "../services/config-service";
import { button, segmentedControl, select } from "../ui/components/controls";
import { badge, emptyState, errorState, loadingState, statusDot, type Tone } from "../ui/components/display";
import { h } from "../ui/dom";
import { icon, type IconName } from "../ui/icons";
import { correctionView, formatCorrAge } from "../ui/receiver-status";
import type { ShellPage } from "../ui/shell";
import type { PageContext } from "./context";
import {
    addCard, buildDraftForm, buildProfileBar, createPageHost, errorText, formatKb, muted, readoutList, stack, swapPanel, watch,
} from "./p4b-shared";

const NTRIP_KEYS = [
    "ntrip.enable", "ntrip.tls", "ntrip.host", "ntrip.port", "ntrip.mount",
    "ntrip.user", "ntrip.pass", "ntrip.gga_interval",
] as const;

/** Maps a protocol rtcm.source value to its localized label. */
function sourceLabel(lang: PageContext["lang"], value: string): string {
    if (value === "auto") return t(lang, "ntripAuto");
    if (value === "phone") return t(lang, "ntripPhone");
    if (value === "ntrip") return t(lang, "ntripNtrip");
    return value;
}

/** Builds a correction link status card with icon chip, pill and optional meta. */
function linkCard(glyph: IconName, title: string, via: string) {
    const pill = badge({ text: "", shape: "dot" });
    const meta = h("span", { attrs: { class: "link-meta" } });
    // 本机型不支持的链路：保留卡片、置灰并用红叉标注，避免用户误以为功能缺失是故障。
    const unsup = h("span", { attrs: { class: "link-unsup", hidden: true } }, [icon("x")]);
    const unsupText = h("span");
    unsup.appendChild(unsupText);
    const el = h("div", { attrs: { class: "link-card" } }, [
        h("div", { attrs: { class: "link-card-head" } }, [
            h("span", { attrs: { class: "link-icon" } }, [icon(glyph)]),
            h("div", {}, [
                h("span", { text: title, attrs: { class: "link-title" } }),
                h("span", { text: via, attrs: { class: "link-via" } }),
            ]),
        ]),
        h("div", { attrs: { class: "link-card-foot" } }, [pill.el, unsup, meta]),
    ]);
    return {
        el,
        /** Marks the link as not available on this model; the card stays visible but inert. */
        unsupported(text: string): void {
            el.dataset.unsupported = "true";
            el.dataset.active = "false";
            el.setAttribute("aria-disabled", "true");
            pill.el.hidden = true;
            unsup.hidden = false;
            if (unsupText.textContent !== text) unsupText.textContent = text;
            meta.textContent = "";
        },
        update(state: { text: string; tone: Tone; active?: boolean; meta?: string }): void {
            el.dataset.unsupported = "false";
            el.removeAttribute("aria-disabled");
            pill.el.hidden = false;
            unsup.hidden = true;
            el.dataset.active = state.active ? "true" : "false";
            el.dataset.tone = state.tone;
            pill.update({
                text: state.text,
                tone: state.tone,
                shape: state.tone === "primary" ? "check" : state.tone === "warn" ? "ring" : "dash",
            });
            const m = state.meta ?? "";
            if (meta.textContent !== m) meta.textContent = m;
        },
    };
}

/** Mounts the Correction source configuration and source-table query page. */
export function ntripPage(ctx: PageContext): ShellPage {
    const { lang, supported, scope, store, transport } = ctx;
    if (!supported) {
        return { el: h("div", { attrs: { class: "page-stack" } }, [
            emptyState({ lang, title: t(lang, "unsupported"), description: t(lang, "unsupportedHelp") }).el,
        ]) };
    }

    const host = createPageHost(ctx);
    const tableCtrl = getTableController(store);

    // 标题右侧分段控件编辑 rtcm.source 草稿，与 caster 字段共用 Save/Discard（审查 R1C #1）：
    // 立即下发会让 Discard 无法撤销，且 Wi-Fi 模式下切到手簿会中断正在使用的 4G 差分。
    const sourceBox = h("div", { attrs: { class: "page-head-end" } });
    let srcScope: Lifecycle | undefined;
    let srcSig = "";
    let srcCtl: ReturnType<typeof segmentedControl> | undefined;
    scope.add(() => srcScope?.dispose());

    const cellLink = linkCard("signal", t(lang, "ntripNtrip"), t(lang, "ntripCell"));
    const wifiLink = linkCard("wifi", t(lang, "ntripNtrip"), t(lang, "corrWifiSta"));
    const radioLink = linkCard("radio", t(lang, "corrRadio"), t(lang, "corrRadioVia"));
    const btLink = linkCard("bluetooth", t(lang, "ntripPhone"), t(lang, "ntripBt"));
    const linkGrid = h("section", { attrs: { class: "link-grid", "aria-label": t(lang, "ntrip") } }, [
        cellLink.el, wifiLink.el, radioLink.el, btLink.el,
    ]);
    host.controls.appendChild(linkGrid);

    let tblScope: Lifecycle | undefined;
    let tblSig = "";
    let pickerCtl: ReturnType<typeof select> | undefined;
    scope.add(() => tblScope?.dispose());

    const fetchBtn = button({ label: t(lang, "ntripF"), icon: "refresh-cw", onClick: () => { void fetchTable(); } });
    scope.add(fetchBtn.destroy);
    const tblBody = stack([]);
    // 前提提示只在无法获取时显示；4G 就绪且已保存主机时不再提示（HIL 2026-12-01）
    const fetchHint = muted(t(lang, "ntripFH"));
    const mountExtra = stack([fetchHint, tblBody]);

    const form = buildDraftForm(ctx, host, [
        ["ntrip.enable", t(lang, "ntripOn"), "switch", { full: true }],
        ["ntrip.host", t(lang, "ntripH"), "text", { full: true }],
        ["ntrip.port", t(lang, "ntripP"), "number"],
        ["ntrip.tls", t(lang, "ntripTls"), "switch"],
        ["ntrip.gga_interval", t(lang, "ntripG"), "number", { unit: "s", hint: "0–60 s" }],
        ["ntrip.mount", t(lang, "ntripM"), "text", { full: true, inlineAction: fetchBtn.el, after: mountExtra }],
        ["ntrip.user", t(lang, "netUsr"), "text"],
        ["ntrip.pass", t(lang, "netPwd"), "password"],
    ], { enableLastKey: "ntrip.enable", externalKeys: [{ key: "rtcm.source", label: t(lang, "ntripR") }] });

    const liveStatus = statusDot({ text: t(lang, "ntripUnk"), tone: "neutral" });
    // Live 行顺序：0 当前来源 1 龄期 2 NTRIP 3 4G 阶段 4 挂载点 5 差分模式 6 GGA 间隔 7 IP 8/9 累计字节 10 拒收
    const liveList = readoutList([
        t(lang, "corrSrc"), t(lang, "corrAge"),
        t(lang, "ntripNtrip"), t(lang, "netPh"), t(lang, "ntripM"),
        t(lang, "ntripR"), t(lang, "ntripG"), "IP",
        t(lang, "corrRxN"), t(lang, "corrRxP"), t(lang, "corrDrop"),
    ]);
    liveList.values[4]!.classList.add("pb-m");
    liveList.values[7]!.classList.add("pb-m");

    const split = h("div", { attrs: { class: "pb-split" } });
    const certLink = h("a", { text: t(lang, "caNav") + " →", attrs: { class: "button button-ghost", href: "#/system/certs" } });
    const ntripProfiles = buildProfileBar(ctx, host, "ntrip");
    const clientCard = addCard(ctx, split, "t-fg", t(lang, "ntripClient"), "radio-tower",
        h("div", {}, [ntripProfiles, form.el]),
        { meta: t(lang, "ntripOver4g"), actions: certLink, flush: true }).el;
    addCard(ctx, split, "t-st", t(lang, "ntripLive"), "activity", liveList.el, { status: liveStatus.el });
    host.controls.appendChild(split);

    const canFetch = () => {
        if (tableCtrl.loading || isFormSaving(store, NTRIP_KEYS) || store.get("conn").state !== "online" || casterDirty(store)) {
            return false;
        }
        const cfg = store.get("config");
        return store.get("status").cellular?.phase === "ready" &&
            configBool(cfg["net.enable"]) === true && Boolean(configString(cfg["ntrip.host"]));
    };

    /** Triggers the shared 33 s source-table fetch and notifies only if still mounted. */
    async function fetchTable(): Promise<void> {
        if (!canFetch()) return;
        const st = await tableCtrl.fetch(store, transport.requests);
        if (!host.alive()) return;
        if (st.kind === "success") host.notify(t(lang, "ntripT") + ": " + st.mounts.length);
        else if (st.kind === "empty") host.notify(t(lang, "ntripEm"));
        else if (st.kind === "timeout") host.notify(t(lang, "ntripTm"), true);
        else if (st.kind === "disconnected") host.notify(t(lang, "ntripDc"), true);
        else if (st.kind === "error") host.notify(errorText(lang, st.err), true);
    }

    /** Renders the shared source-table state and locks picker while NTRIP form saves. */
    function renderTable(): void {
        if (!host.alive()) return;
        tableCtrl.sync(store);
        const st = tableCtrl.state;
        const formSaving = isFormSaving(store, NTRIP_KEYS);
        const fetchable = canFetch();
        fetchBtn.update({ loading: tableCtrl.loading, disabled: !fetchable });
        fetchHint.hidden = fetchable || tableCtrl.loading;
        const nextSig = st.kind + "|" + (st.kind === "success" ? st.mounts.join(",") : st.kind === "error" ? st.err : "");
        if (nextSig === tblSig) {
            pickerCtl?.update({ value: "", disabled: formSaving });
            return;
        }
        tblSig = nextSig;
        pickerCtl = undefined;
        const retry = () => { void fetchTable(); };
        if (st.kind === "idle" || st.kind === "stale") {
            tblScope?.dispose();
            tblScope = undefined;
            tblBody.textContent = "";
            if (st.kind === "stale") tblBody.appendChild(muted(t(lang, "ntripSl")));
            return;
        }
        if (st.kind === "success") {
            pickerCtl = select({
                label: t(lang, "ntripPk"), value: "", disabled: formSaving,
                choices: [{ value: "", label: t(lang, "ntripPk") }, ...st.mounts.map((m) => ({ value: m, label: m }))],
                onChange: (v) => {
                    if (v && !isFormSaving(store, NTRIP_KEYS)) {
                        store.editDraft("ntrip.mount", v);
                        host.notify(t(lang, "ntripM") + ": " + v);
                    }
                },
            });
            tblScope = swapPanel(tblBody, tblScope, pickerCtl, host.alive);
            return;
        }
        const panel = st.kind === "loading" ? loadingState({ lang, description: t(lang, "ntripF") })
            : st.kind === "empty" ? emptyState({ lang, description: t(lang, "ntripEm"), retry })
                : st.kind === "timeout" ? errorState({ lang, title: t(lang, "cfgUnk"), description: t(lang, "ntripTm"), retry })
                    : st.kind === "disconnected" ? errorState({ lang, title: t(lang, "offline"), description: t(lang, "ntripDc"), retry })
                        : errorState({ lang, description: errorText(lang, st.kind === "error" ? st.err : "failed"), retry });
        tblScope = swapPanel(tblBody, tblScope, panel, host.alive);
    }

    /** Updates an optional live readout row, hiding it if empty. */
    function setLiveRow(index: number, value: string | undefined): void {
        const empty = !value;
        liveList.rows[index]!.hidden = empty;
        if (!empty && liveList.values[index]!.textContent !== value) liveList.values[index]!.textContent = value;
    }

    /** Returns the draft rtcm.source when edited, otherwise the device-confirmed/pending value. */
    function sourceValue(): string {
        const d = store.get("drafts")["rtcm.source"];
        if (d && !d.invalidated) return d.value;
        return configString(store.displayValue("rtcm.source")) ?? "";
    }

    /** Synchronizes header source selector, link cards, Live card and source-table view. */
    function sync(): void {
        if (!host.alive()) return;
        const caps = store.get("caps");
        const cfg = store.get("config");
        const cell = store.get("status").cellular;
        const drafts = store.get("drafts");
        const locked = store.get("conn").state !== "online" || store.get("op") !== "idle";

        const sources = capOptions(caps, "rtcm.source");
        const sig = sources.join(",");
        if (sig !== srcSig) {
            srcSig = sig;
            if (!sources.length) {
                srcScope?.dispose();
                srcScope = undefined;
                srcCtl = undefined;
                sourceBox.textContent = "";
            } else {
                srcCtl = segmentedControl({
                    label: t(lang, "ntripR"),
                    value: sourceValue(),
                    choices: sources.map((v) => ({ value: v, label: sourceLabel(lang, v) })),
                    onChange: (v) => {
                        // 选回设备已确认的值等同撤销草稿，避免留下“未保存 1 项”的空改动。
                        if (v === configString(store.get("config")["rtcm.source"])) store.discardDraft("rtcm.source");
                        else store.editDraft("rtcm.source", v);
                    },
                });
                srcScope = swapPanel(sourceBox, srcScope, srcCtl, host.alive);
            }
        }
        // 保存期间整组禁用；选择本身不再触发请求，焦点不会因 pending 禁用而丢失（审查 R1C #4）。
        srcCtl?.update({
            value: sourceValue(),
            disabled: locked || isFormSaving(store, ["rtcm.source"]),
        });
        srcCtl?.el.classList.toggle("is-dirty", Boolean(drafts["rtcm.source"] && !drafts["rtcm.source"].invalidated));

        // 链路能力：新固件看 corr.links，旧固件仅有 net.enable 时按 4G+手簿处理。
        const links = Array.isArray(caps["corr.links"]) ? caps["corr.links"] as readonly unknown[] : undefined;
        const hasNet = Object.prototype.hasOwnProperty.call(caps, "net.enable") && caps["net.enable"] !== false;
        const hasCell = links ? links.includes("cell") : hasNet;
        const hasBt = links ? links.includes("bt") : hasNet;
        const hasWifi = links ? links.includes("wifi") : false;
        const hasRadio = links ? links.includes("radio") : false;
        const unsupText = t(lang, "notSupported");
        // 能力表未到达前不判定"不支持"，避免连接瞬间闪红叉。
        const capsKnown = Object.keys(caps).length > 0;
        linkGrid.hidden = !capsKnown;
        if (!hasWifi) wifiLink.unsupported(unsupText);
        else wifiLink.update({ text: t(lang, "ntripUnk"), tone: "neutral" });
        if (!hasRadio) radioLink.unsupported(unsupText);
        else radioLink.update({ text: t(lang, "ntripUnk"), tone: "neutral" });
        clientCard.hidden = !hasNet;
        split.classList.toggle("pb-single", !hasNet);

        const corr = store.get("status").corr;
        const view = correctionView(lang, corr);
        // corr 组存在时以组内字段为准（缺失即不可用）；仅旧固件从未提供 corr 时回退到配置。
        const mode = corr ? corr.mode : configString(cfg["rtcm.source"]);
        const rxMeta = (bytes?: number) => bytes !== undefined && bytes > 0 ? formatKb(bytes) : undefined;
        const joinMeta = (...parts: (string | undefined)[]) => parts.filter(Boolean).join(" · ") || undefined;

        const ntripVal = cell?.ntrip;
        const ntripTone: Tone = !ntripVal || ntripVal === "off" || ntripVal === "idle" ? "neutral"
            : ntripVal === "streaming" ? "primary"
                : ntripVal === "error" || ntripVal === "failed" || ntripVal === "power-fault" ? "danger" : "warn";
        if (view) {
            // 以仲裁结果为准：只有真正通过仲裁的来源才标"当前链路"。
            const age = view.age;
            if (view.source === "ntrip") {
                cellLink.update({ text: t(lang, "ntripAct"), tone: "primary", active: true,
                    meta: joinMeta(age, rxMeta(corr?.rx?.ntrip)) });
            } else if (mode === "phone") {
                cellLink.update({ text: t(lang, "outOff"), tone: "neutral", meta: cell?.phase });
            } else if (ntripVal === "streaming") {
                cellLink.update({ text: t(lang, "corrNoData"), tone: "warn", meta: cell?.phase });
            } else {
                cellLink.update({
                    text: !ntripVal || ntripVal === "idle" || ntripVal === "off" ? t(lang, "ntripStb") : ntripVal,
                    tone: ntripTone === "primary" ? "neutral" : ntripTone,
                    meta: cell?.phase,
                });
            }
            if (view.source === "phone") {
                btLink.update({ text: t(lang, "ntripAct"), tone: "primary", active: true,
                    meta: joinMeta(age, rxMeta(corr?.rx?.phone)) });
            } else {
                btLink.update({ text: mode === "ntrip" ? t(lang, "outOff") : t(lang, "ntripStb"), tone: "neutral",
                    meta: rxMeta(corr?.rx?.phone) });
            }
            liveStatus.update({ text: view.label, tone: view.tone });
        } else {
            cellLink.update({
                text: !ntripVal ? t(lang, "ntripUnk") : ntripVal === "streaming" ? t(lang, "ntripAct") :
                    ntripVal === "idle" ? t(lang, "ntripStb") : ntripVal,
                tone: ntripTone,
                active: ntripVal === "streaming",
                meta: cell?.phase,
            });
            const curCfg = configString(cfg["rtcm.source"]);
            btLink.update({
                text: curCfg === "phone" ? t(lang, "ntripAct") : curCfg === "auto" ? t(lang, "ntripStb") :
                    curCfg === "ntrip" ? t(lang, "outOff") : t(lang, "ntripUnk"),
                tone: curCfg === "phone" ? "primary" : "neutral",
                active: curCfg === "phone",
            });
            liveStatus.update({ text: ntripVal || t(lang, "ntripUnk"), tone: ntripTone });
        }

        // 网页只在 Wi-Fi 配置模式下可达，P2 此时关闭蓝牙，手簿无法供数；设置仍对退出后的蓝牙模式生效。
        if (hasBt && view?.source !== "phone") {
            btLink.update({ text: t(lang, "corrBtOff"), tone: "neutral", meta: rxMeta(corr?.rx?.phone) });
        }
        if (!hasCell) cellLink.unsupported(unsupText);
        if (!hasBt) btLink.unsupported(unsupText);

        setLiveRow(0, view?.label);
        setLiveRow(1, view?.source ? formatCorrAge(corr?.age_ms) : undefined);
        setLiveRow(2, hasCell ? ntripVal || t(lang, "ntripUnk") : undefined);
        setLiveRow(3, hasCell ? cell?.phase || t(lang, "ntripUnk") : undefined);
        setLiveRow(4, hasCell ? configString(cfg["ntrip.mount"]) || undefined : undefined);
        setLiveRow(5, mode ? sourceLabel(lang, mode) : undefined);
        const ggaInt = configString(cfg["ntrip.gga_interval"]);
        setLiveRow(6, hasCell && ggaInt ? ggaInt + " s" : undefined);
        setLiveRow(7, hasCell ? cell?.ip || undefined : undefined);
        setLiveRow(8, hasCell && corr?.rx?.ntrip !== undefined ? formatKb(corr.rx.ntrip) : undefined);
        setLiveRow(9, hasBt && corr?.rx?.phone !== undefined ? formatKb(corr.rx.phone) : undefined);
        setLiveRow(10, corr?.drop !== undefined ? String(corr.drop) : undefined);

        renderTable();
    }

    scope.add(tableCtrl.subscribe(renderTable));
    scope.add(subscribeFormSave(store, renderTable));
    scope.add(store.subscribe("caps", sync));
    scope.add(store.subscribe("op", sync));
    watch(ctx, ["status", "config", "drafts", "pending", "conn"], sync);
    sync();
    return host.finish(sourceBox);
}
