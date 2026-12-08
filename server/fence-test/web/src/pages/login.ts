import { api } from "../api.js";
import { clear, h } from "../dom.js";

export function loginPage(root: HTMLElement, onOk: () => void): () => void {
  clear(root);
  const err = h("div", { class: "badge err", test: "login-error" });
  err.style.display = "none";
  const user = h("input", { type: "text", value: "", autocomplete: "username", test: "login-user", required: "" });
  const pass = h("input", { type: "password", value: "", autocomplete: "current-password", test: "login-pass", required: "" });
  const btn = h("button", { class: "primary", type: "submit", text: "登录", test: "login-submit" });
  const form = h(
    "form",
    {
      class: "card login",
      onsubmit: async (e: SubmitEvent) => {
        e.preventDefault();
        btn.disabled = true;
        err.style.display = "none";
        const r = await api("POST", "/api/login", { username: user.value, password: pass.value });
        btn.disabled = false;
        if (r.status === 200) return onOk();
        err.textContent = r.status === 429 ? `尝试过多，请 ${r.body?.retry_after ?? "稍后"} 秒后再试` : "用户名或口令错误";
        err.style.display = "";
      },
    },
    h("h2", { text: "RTK P2 测试控制台 · 登录" }),
    h("p", { class: "muted", text: "统一管理围栏、MQTT 接入、NTRIP 上游转接与 HTTP(S) 证书验证" }),
    h("label", { style: "width:100%;margin-right:0" }, "用户名", user),
    h("label", { style: "width:100%;margin-right:0" }, "口令", pass),
    err,
    h("div", { style: "margin-top:8px" }, btn),
  );
  root.appendChild(form);
  user.focus();
  return () => undefined;
}
