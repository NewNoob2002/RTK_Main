import { parsePoint, parsePointLines, pointListError } from "./coordinates.js";
import { h } from "./dom.js";
import type { Pt } from "./map.js";

export function coordinateEditor(initial: Pt[], maxPoints: number, onChange: (points: Pt[]) => void, fit: (points: Pt[]) => void) {
  let points = initial;
  const rowErrors = new Map<number, string>();
  const count = h("b", { test: "pt-count" });
  const rows = h("div", { class: "coordinate-rows", test: "coordinate-rows" });
  const error = h("p", { class: "coordinate-error", test: "coordinate-error", role: "status" });
  const showError = (message = ""): void => { error.textContent = message; };

  function saveError(): string {
    return rowErrors.values().next().value ?? pointListError(points, maxPoints);
  }

  function commit(next: Pt[]): void {
    points = next;
    onChange(points);
    showError(saveError());
  }

  function apply(next: Pt[]): boolean {
    const message = rowErrors.values().next().value ?? pointListError(next, maxPoints);
    if (message) {
      showError(message);
      return false;
    }
    commit(next);
    renderRows();
    return true;
  }

  function renderRows(): void {
    count.textContent = `${points.length} 点 / ${maxPoints}`;
    rows.replaceChildren(...points.map((point, index) => {
      const n = index + 1;
      const lat = h("input", { value: String(point.lat), inputmode: "decimal", "aria-label": `顶点 ${n} 纬度`, test: `vertex-${n}-lat` });
      const lon = h("input", { value: String(point.lon), inputmode: "decimal", "aria-label": `顶点 ${n} 经度`, test: `vertex-${n}-lon` });
      lat.oninput = lon.oninput = () => {
        const parsed = parsePoint(lat.value, lon.value);
        const proposed = points.slice();
        if (parsed) proposed[index] = parsed;
        const issue = parsed ? pointListError(proposed, maxPoints) : "请填写有效纬度（−90 至 90）和经度（−180 至 180）";
        for (const input of [lat, lon]) input.setAttribute("aria-invalid", String(!!issue));
        if (!issue) {
          rowErrors.delete(index);
          commit(proposed);
        } else {
          rowErrors.set(index, `顶点 ${n}：${issue}`);
          showError(saveError());
        }
      };
      const move = (to: number): void => {
        const next = points.slice();
        [next[index], next[to]] = [next[to], next[index]];
        if (apply(next)) rows.querySelector<HTMLInputElement>(`[data-test="vertex-${to + 1}-lat"]`)?.focus();
      };
      return h("div", { class: "coordinate-row" },
        h("span", { class: "mono", text: String(n) }), lat, lon,
        h("div", { class: "coordinate-actions" },
          h("button", { text: "↑", title: "上移", "aria-label": `上移顶点 ${n}`, disabled: index === 0, onclick: () => move(index - 1) }),
          h("button", { text: "↓", title: "下移", "aria-label": `下移顶点 ${n}`, disabled: index === points.length - 1, onclick: () => move(index + 1) }),
          h("button", { class: "danger", text: "删除", "aria-label": `删除顶点 ${n}`, onclick: () => {
            const proposed = points.slice();
            proposed.splice(index, 1);
            if (apply(proposed)) {
              const next = Math.min(n, points.length);
              (rows.querySelector<HTMLInputElement>(`[data-test="vertex-${next}-lat"]`) ?? addLat).focus();
            }
          } }),
        ),
      );
    }));
  }

  const addLat = h("input", { inputmode: "decimal", test: "add-lat" });
  const addLon = h("input", { inputmode: "decimal", test: "add-lon" });
  const batch = h("textarea", { rows: 3, placeholder: "31.2300,121.4700\n31.2310,121.4720", test: "paste-coordinates" });
  const element = h("section", { class: "coordinate-editor", "aria-label": "坐标列表" },
    h("div", { class: "coordinate-heading" }, h("h4", { text: "坐标列表" }), count,
      h("button", { text: "定位顶点", onclick: () => fit(points) }),
      h("button", { text: "清空顶点", onclick: () => { rowErrors.clear(); apply([]); } })),
    h("p", { class: "muted", text: "地图上单击加点、拖动调位、双击顶点删除。编号与列表顺序一致。" }),
    h("div", { class: "coordinate-row muted", "aria-hidden": "true" },
      ...["#", "纬度 (lat)", "经度 (lon)", "顺序"].map((label) => h("span", { text: label }))),
    rows,
    h("form", { class: "coordinate-add", onsubmit: (e: SubmitEvent) => {
      e.preventDefault();
      const point = parsePoint(addLat.value, addLon.value);
      if (!point) return showError("请填写有效纬度（−90 至 90）和经度（−180 至 180）");
      if (apply([...points, point])) {
        addLat.value = addLon.value = "";
        fit(points);
        addLat.focus();
      }
    } }, h("label", {}, "新增纬度", addLat), h("label", {}, "新增经度", addLon), h("button", { text: "添加顶点", test: "add-vertex" })),
    h("div", { class: "coordinate-paste" }, h("label", {}, "批量粘贴（每行 lat,lon）", batch),
      h("button", { text: "批量添加", test: "paste-add", onclick: () => {
        try {
          if (apply([...points, ...parsePointLines(batch.value)])) {
            batch.value = "";
            fit(points);
          }
        } catch (e) {
          showError((e as Error).message);
        }
      } }),
    ),
    error,
  );
  renderRows();
  return { element, apply, saveError };
}
