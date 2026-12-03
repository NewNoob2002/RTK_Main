// 坐标草稿保留用户输入的十进制度文本，预览和保存共用 E7 量化。
import type { Language } from "../core/store";
import { t } from "../i18n";
import { h } from "../ui/dom";
import { parseVertex, type FencePoint } from "./fence-model";

export function fenceVertices(lang: Language, limit: number, preview: (pts: readonly (FencePoint | undefined)[]) => void) {
    const latLabel = t(lang, "fxLat");
    const lonLabel = t(lang, "fxLon");
    const remove = t(lang, "fxRemovePoint");
    const list = h("div", { attrs: { class: "fx-vertices" } });
    const headings = h("div", { attrs: { class: "fx-vertex fx-columns muted", "aria-hidden": "true" } }, [
        h("span"), h("span", { text: latLabel }), h("span", { text: lonLabel }),
    ]);
    const error = h("small", { attrs: { class: "field-error", role: "alert", hidden: true } });
    const pasteError = h("small", { attrs: { class: "field-error", role: "alert", hidden: true } });
    const paste = h("textarea", { attrs: { class: "control fx-paste", rows: 3, "aria-label": t(lang, "fxPaste"),
        placeholder: "39.9000,116.4000" } });
    const count = h("small", { attrs: { class: "muted fx-point-count" } });
    let rows: [string, string][] = [];
    const action = (label: string, click: () => void) => h("button", {
        text: label, attrs: { class: "button button-secondary", type: "button" }, on: { click },
    });
    const add = action(t(lang, "fxAddPoint"), () => {
        rows.push(["", ""]);
        render();
        list.lastElementChild?.querySelector("input")?.focus();
    });
    const apply = action(t(lang, "fxApplyPoints"), () => {
        const lines = paste.value.trim().split(/\r?\n/).filter((line) => line.trim());
        const pairs = lines.map((line) => line.split(","));
        if (pairs.length < 3 || pairs.length > limit ||
            pairs.some((p) => p.length !== 2 || !parseVertex(p[0]!, p[1]!))) {
            pasteError.textContent = t(lang, "fxPasteBad");
            pasteError.hidden = false;
            return;
        }
        rows = pairs.map((p) => [p[0]!.trim(), p[1]!.trim()]);
        paste.value = "";
        pasteError.hidden = true;
        render();
    });
    paste.addEventListener("input", () => { pasteError.hidden = true; });

    function updatePreview(): void {
        error.hidden = true;
        preview(rows.map(([lat, lon]) => parseVertex(lat, lon)));
    }

    function render(): void {
        list.textContent = "";
        list.appendChild(headings);
        rows.forEach((row, i) => {
            const fields = [latLabel, lonLabel].map((label, j) => {
                const input = h("input", { attrs: { class: "control", inputmode: "decimal", value: row[j],
                    "aria-label": label + " " + (i + 1) } });
                input.addEventListener("input", () => { row[j] = input.value; updatePreview(); });
                return input;
            });
            const del = action("×", () => {
                rows.splice(i, 1);
                render();
                const next = list.children[1 + Math.min(i, rows.length - 1)]?.querySelector("button");
                (next ?? add).focus();
            });
            del.classList.add("button-icon");
            del.setAttribute("aria-label", remove + " " + (i + 1));
            list.appendChild(h("div", { attrs: { class: "fx-vertex" } }, [h("span", { text: i + 1 }), ...fields, del]));
        });
        add.disabled = rows.length >= limit;
        count.textContent = rows.length + " / " + limit;
        updatePreview();
    }

    const el = h("section", { attrs: { class: "pb-s fx-coords", "aria-label": t(lang, "fxCoords") } }, [
        h("div", { attrs: { class: "fx-coordinate-title" } }, [h("strong", { text: t(lang, "fxCoords") }), count]),
        list, add, error,
        h("details", {}, [h("summary", { text: t(lang, "fxPaste") }),
            h("div", { attrs: { class: "pb-s" } }, [h("small", { text: t(lang, "fxPasteHelp") }), paste, pasteError, apply])]),
    ]);

    function reset(points: readonly FencePoint[]): void {
        rows = points.length
            ? points.map(([lat, lon]) => [(lat / 1e7).toFixed(7), (lon / 1e7).toFixed(7)])
            : [["", ""], ["", ""], ["", ""]];
        paste.value = "";
        pasteError.hidden = true;
        render();
    }

    function read(): FencePoint[] | undefined {
        const pts = rows.map(([lat, lon]) => parseVertex(lat, lon)).filter((p) => p !== undefined);
        const first = pts[0];
        const last = pts[pts.length - 1];
        const key = pts.length !== rows.length ? "fxPointBad"
            : pts.length < 3 || pts.length > limit ? "fxPointCount"
            : first?.[0] === last?.[0] && first?.[1] === last?.[1] ? "fxClosedPoint" : undefined;
        if (!key) return pts;
        error.textContent = t(lang, key);
        error.hidden = false;
        return undefined;
    }
    return { el, reset, read };
}
