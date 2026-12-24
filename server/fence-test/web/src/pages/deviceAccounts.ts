// 设备 MQTT 账户：创建、批量创建、重置、删除，以及一次性展示密码与 CA 下载。
import { accountsCsv, parseSnList, type IssuedAccount } from "../accounts.js";
import { api } from "../api.js";
import { h, toast } from "../dom.js";

interface AccountInfo {
  configured: boolean;
  host: string | null;
  port: number;
  cert_lab: boolean;
  accounts: string[];
}

export class DeviceAccounts {
  /** 弹窗自成一体，由页面挂载。 */
  readonly dialog = h("dialog", { class: "card manage-device-dialog", "aria-labelledby": "account-dialog-title", test: "account-dialog" });
  private info?: AccountInfo;
  private names = new Set<string>();

  constructor(private readonly onChange: () => void) {}

  get available(): boolean {
    return this.info?.configured === true;
  }
  has(sn: string): boolean {
    return this.names.has(sn);
  }

  async load(): Promise<void> {
    const r = await api<AccountInfo & { message?: string }>("GET", "/api/accounts");
    if (r.status !== 200) {
      if (r.status !== 401) toast(r.body?.message ?? "读取设备账户失败", "err");
      return;
    }
    this.info = r.body;
    this.names = new Set(r.body.accounts ?? []);
    this.onChange();
  }

  /** 创建账户；失败时已提示用户并返回 undefined。 */
  async create(sns: string[]): Promise<IssuedAccount[] | undefined> {
    return this.issue("/api/accounts", { sns });
  }

  private async issue(path: string, body: unknown): Promise<IssuedAccount[] | undefined> {
    const r = await api("POST", path, body);
    if (r.status !== 200 && r.status !== 201) {
      toast(r.body?.message ?? "设备账户操作失败", "err");
      return undefined;
    }
    const issued = r.body.accounts as IssuedAccount[];
    for (const a of issued) this.names.add(a.sn);
    this.onChange();
    return issued;
  }

  private show(title: string, ...content: HTMLElement[]): void {
    this.dialog.oncancel = null;
    this.dialog.replaceChildren(h("h3", { id: "account-dialog-title", text: title }), ...content);
    if (!this.dialog.open) this.dialog.showModal();
  }
  private closeButton(text = "关闭"): HTMLElement {
    return h("button", { type: "button", text, test: "account-close", onclick: () => this.dialog.close() });
  }

  private connection(): HTMLElement {
    const i = this.info;
    const ca = (href: string, text: string) => h("a", { class: "btn sm", href, download: "", text });
    return h("div", {},
      h("p", {}, "MQTT 地址 ", h("strong", { class: "mono", text: i?.host ?? "（未配置）" }), "，端口 ", h("strong", { class: "mono", text: String(i?.port ?? "") }), "，开启 TLS，用户名留空或填 SN。"),
      h("p", { class: "muted", text: "CA 为所有设备共用。首次接入时，请在设备网页的“证书”页导入 MQTT CA；NTRIP 与 HTTP CA 仅用于本服务器的测试服务。" }),
      h("div", { class: "btn-group" },
        ca("/api/accounts/ca", "下载 MQTT CA"),
        i?.cert_lab && ca("/api/lab/ca/ntrip", "下载 NTRIP CA"),
        i?.cert_lab && ca("/api/lab/ca/http", "下载 HTTP CA")));
  }

  showConnection(): void {
    this.show("设备接入信息", this.connection(), h("div", { class: "btn-group" }, this.closeButton()));
  }

  showIssued(issued: IssuedAccount[]): void {
    const copy = async (text: string): Promise<void> => {
      try {
        await navigator.clipboard.writeText(text);
        toast("已复制");
      } catch {
        toast("浏览器不允许复制，请手动选择", "warn");
      }
    };
    const download = (): void => {
      const url = URL.createObjectURL(new Blob([accountsCsv(issued, this.info?.host ?? "", this.info?.port ?? 8883)], { type: "text/csv" }));
      const a = document.createElement("a");
      a.href = url;
      a.download = "mqtt-accounts.csv";
      a.click();
      setTimeout(() => URL.revokeObjectURL(url), 1000);
    };
    this.show(`已生成 ${issued.length} 个 MQTT 账户`,
      h("p", { class: "account-once", text: "密码只显示这一次，关闭后无法再查看，只能重置。" }),
      h("div", { class: "table-wrap account-list" }, h("table", {},
        h("thead", {}, h("tr", {}, h("th", { text: "SN / 用户名" }), h("th", { text: "密码" }), h("th", { text: "" }))),
        h("tbody", { test: "account-issued" }, ...issued.map((a) => h("tr", {},
          h("td", { class: "mono", text: a.sn }), h("td", { class: "mono", text: a.password }),
          h("td", {}, h("button", { type: "button", class: "sm", text: "复制密码", onclick: () => void copy(a.password) }))))))),
      this.connection(),
      h("div", { class: "btn-group" },
        h("button", { type: "button", class: "primary", text: "导出 CSV", test: "account-csv", onclick: download }),
        this.closeButton("已保存，关闭")));
    this.dialog.oncancel = (e) => e.preventDefault(); // 防止误按 Esc 丢失密码
  }

  /** 单台设备的账户管理。 */
  manage(sn: string): void {
    const exists = this.has(sn);
    const act = (text: string, cls: string, test: string, run: () => Promise<void>): HTMLElement => {
      const b = h("button", { type: "button", class: cls, text, test, onclick: async () => {
        b.disabled = true;
        await run();
        b.disabled = false;
      } });
      return b;
    };
    const issue = async (path: string, body: unknown): Promise<void> => {
      const issued = await this.issue(path, body);
      if (issued) this.showIssued(issued);
    };
    const path = `/api/accounts/${encodeURIComponent(sn)}`;
    this.show(`${sn} 的 MQTT 账户`,
      h("p", { text: exists ? "重置后旧密码立即失效，设备需要填入新密码才能重新连接。删除账户后设备无法连接。" : "该设备还没有 MQTT 账户，无法连接本服务器的 broker。" }),
      h("div", { class: "btn-group" },
        exists ? act("重置密码", "primary", "account-reset", () => issue(`${path}/reset`, {})) : act("创建账户", "primary", "account-create", () => issue("/api/accounts", { sns: [sn] })),
        exists && act("删除账户", "danger", "account-delete", async () => {
          const r = await api("DELETE", path);
          if (r.status !== 200) return toast(r.body?.message ?? "删除账户失败", "err");
          this.names.delete(sn);
          this.onChange();
          this.dialog.close();
          toast(`已删除 ${sn} 的 MQTT 账户`);
        }),
        this.closeButton("取消")));
  }

  /** 批量创建；register 负责在平台登记单台设备，返回错误说明或 undefined。 */
  batch(register: (sn: string) => Promise<string | undefined>): void {
    const list = h("textarea", { rows: 10, class: "mono", required: "", autofocus: "", test: "account-batch-list", placeholder: "每行一个 SN" });
    const save = h("button", { class: "primary", text: "批量创建", test: "account-batch-save" });
    const form = h("form", { onsubmit: async (e) => {
      e.preventDefault();
      const sns = parseSnList(list.value);
      if (!sns.length) return toast("请填写 SN", "warn");
      save.disabled = true;
      const issued = await this.create(sns);
      save.disabled = false;
      if (!issued) return;
      this.showIssued(issued); // 先展示密码，登记失败不影响保存
      const failed: string[] = [];
      for (const { sn } of issued) {
        const error = await register(sn);
        if (error) failed.push(`${sn}：${error}`);
      }
      if (failed.length) toast(`账户已创建，但 ${failed.length} 台未登记到平台。${failed.slice(0, 3).join("；")}`, "warn");
    } },
    h("p", { class: "muted", text: "每行一个 SN，一次最多 200 个。任何一个 SN 无效或已有账户时，整批都不会创建。" }),
    h("label", {}, "SN 列表", list),
    h("div", { class: "btn-group" }, save, this.closeButton("取消")));
    this.show("批量添加设备", form);
  }
}
