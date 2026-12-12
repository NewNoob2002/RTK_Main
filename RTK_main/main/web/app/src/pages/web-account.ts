import type { AuthMe } from "../core/http";
import { t } from "../i18n";
import { card } from "../ui/components/display";
import { listen } from "../ui/components/shared";
import { h } from "../ui/dom";
import type { PageContext } from "./context";

const PASSWORD_MIN = 6;
const PASSWORD_MAX = 63;

/** Mirrors the receiver's printable ASCII password rule. */
export function validWebPassword(value: string): boolean {
    return value.length >= PASSWORD_MIN && value.length <= PASSWORD_MAX &&
        [...value].every((char) => char >= " " && char <= "~");
}

/** Mounts Web account status and a password form independent of the device control session. */
export function webAccount({ lang, scope, http, store }: PageContext) {
    const user = h("p", { attrs: { hidden: true } });
    const defaults = h("p", { text: t(lang, "authDefault"), attrs: { hidden: true } });
    const safe = h("p", { text: t(lang, "authSafe"), attrs: { hidden: true } });
    const message = h("p", { attrs: { role: "status", "aria-live": "polite" } });
    const old = h("input", { attrs: { type: "password", autocomplete: "current-password",
        maxlength: PASSWORD_MAX, required: true, class: "control" } });
    const next = h("input", { attrs: { type: "password", autocomplete: "new-password",
        minlength: PASSWORD_MIN, maxlength: PASSWORD_MAX, required: true, class: "control",
        "aria-describedby": "auth-password-rule" } });
    const fields = h("fieldset", { attrs: { class: "device-controls", disabled: true } }, [
        h("div", { attrs: { class: "page-stack" } }, [
            h("label", { attrs: { class: "field" } }, [t(lang, "authOld"), old]),
            h("label", { attrs: { class: "field" } }, [t(lang, "authNew"), next]),
            h("p", { text: t(lang, "authPasswordRule"), attrs: { id: "auth-password-rule", class: "muted" } }),
            h("div", { attrs: { class: "pb-a" } }, [
                h("button", { text: t(lang, "authChange"), attrs: { type: "submit", class: "button" } }),
            ]),
        ]),
    ]);
    const form = h("form", {}, [fields]);
    let account: AuthMe | undefined;
    let busy = false;
    let disposed = false;

    /** Updates account affordances after a query or password change. */
    function render(): void {
        user.hidden = !account;
        user.textContent = account ? t(lang, "authUser") + " · " + account.user : "";
        defaults.hidden = !account?.defaultPassword;
        safe.hidden = !account?.safeDefaults;
        fields.disabled = !account || account.safeDefaults || busy;
    }

    /** Submits one validated change and clears input secrets. */
    async function submit(): Promise<void> {
        if (!account || fields.disabled) return;
        if (!validWebPassword(next.value)) {
            message.textContent = t(lang, "authPasswordRule");
            return;
        }
        busy = true;
        message.textContent = "";
        const oldPass = old.value;
        const newPass = next.value;
        form.reset();
        render();
        const result = await http.changePassword(oldPass, newPass);
        if (disposed) return;
        busy = false;
        if (result.kind === "ok") {
            account = { ...account, defaultPassword: false };
            message.textContent = t(lang, "authChanged");
        } else if (result.err === "invalid_credentials") {
            message.textContent = t(lang, "authWrongPassword");
        } else if (result.err === "locked" && result.retryAfter !== undefined) {
            message.textContent = t(lang, "authLocked") + " " + result.retryAfter;
        } else if (result.err === "safe_defaults") {
            account = { ...account, safeDefaults: true };
        } else {
            message.textContent = t(lang, "authError");
        }
        render();
    }

    listen(scope, form, "submit", (event) => {
        event.preventDefault();
        void submit();
    });
    scope.add(() => { disposed = true; form.reset(); });
    void http.getAuthMe().then((result) => {
        if (disposed) return;
        if (result.kind === "ok") account = result.value;
        else message.textContent = t(lang, "authError");
        render();
    });

    return card({ title: t(lang, "authAccount"), icon: "shield-check",
        body: h("div", { attrs: { class: "page-stack" } }, [user, defaults, safe, form, message]),
        memory: { store, id: "system-account" } });
}
