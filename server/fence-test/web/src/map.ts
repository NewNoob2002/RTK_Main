// Leaflet 地图封装：围栏显示、顶点编辑、设备定位、冲突叠加对比。使用在线 OSM 瓦片。
import L from "leaflet";
import "leaflet/dist/leaflet.css";

export interface Pt {
  lat: number;
  lon: number;
}
export interface FenceShape {
  slot: number;
  name: string;
  points: Pt[];
  enable: number;
}

const PALETTE = ["#2563eb", "#16a34a", "#d97706", "#9333ea", "#0891b2", "#be123c", "#4d7c0f", "#c2410c", "#0f766e", "#7c3aed"];
export const slotColor = (slot: number): string => PALETTE[slot % PALETTE.length];
const ll = (p: Pt): L.LatLngTuple => [p.lat, p.lon];

export class FenceMap {
  readonly map: L.Map;
  private readonly shapes = L.layerGroup();
  private readonly posLayer = L.layerGroup();
  private readonly editLayer = L.layerGroup();
  private readonly extra = L.layerGroup();
  private editPts: Pt[] = [];
  private editOn: ((pts: Pt[]) => void) | undefined;
  private editColor = "#dc2626";
  private clickHandler = (e: L.LeafletMouseEvent): void => {
    if (!this.editOn) return;
    this.editPts.push({ lat: round7(e.latlng.lat), lon: round7(e.latlng.lng) });
    this.redrawEdit();
    this.editOn(this.editPts.slice());
  };

  constructor(el: HTMLElement, center: Pt = { lat: 31.23, lon: 121.47 }, zoom = 13) {
    this.map = L.map(el, { zoomControl: true, attributionControl: true }).setView(ll(center), zoom);
    L.tileLayer("https://tile.openstreetmap.org/{z}/{x}/{y}.png", { maxZoom: 19, attribution: '© <a href="https://www.openstreetmap.org/copyright" target="_blank" rel="noopener noreferrer">OpenStreetMap</a>' }).addTo(this.map);
    this.shapes.addTo(this.map);
    this.extra.addTo(this.map);
    this.editLayer.addTo(this.map);
    this.posLayer.addTo(this.map);
    this.map.on("click", this.clickHandler);
  }

  destroy(): void {
    this.map.remove();
  }
  invalidate(): void {
    this.map.invalidateSize();
  }

  /** 显示全部已占用围栏；selected 高亮。 */
  setFences(list: FenceShape[], selected: number | null, onPick?: (slot: number) => void): void {
    this.shapes.clearLayers();
    for (const f of list) {
      if (f.points.length < 3) continue;
      const sel = f.slot === selected;
      const poly = L.polygon(f.points.map(ll), {
        color: slotColor(f.slot),
        weight: sel ? 4 : 2,
        opacity: sel ? 1 : 0.7,
        fillOpacity: sel ? 0.25 : 0.1,
        dashArray: f.enable ? undefined : "6 6",
      });
      poly.bindTooltip(`#${f.slot} ${f.name}`, { sticky: true }); // 文本型 tooltip：Leaflet 对字符串默认当 HTML，故下面改为节点
      const tip = document.createElement("span");
      tip.textContent = `#${f.slot} ${f.name}`;
      poly.unbindTooltip();
      poly.bindTooltip(tip, { sticky: true });
      if (onPick) poly.on("click", (e) => (L.DomEvent.stopPropagation(e), onPick(f.slot)));
      poly.addTo(this.shapes);
    }
  }

  setDevicePos(p: Pt | null, label?: string): void {
    this.posLayer.clearLayers();
    if (!p) return;
    const m = L.circleMarker(ll(p), { radius: 8, color: "#fff", weight: 3, fillColor: "#e11d48", fillOpacity: 1 });
    if (label) {
      const tip = document.createElement("span");
      tip.textContent = label;
      m.bindTooltip(tip, { direction: "top" });
    }
    m.addTo(this.posLayer);
  }

  /** 进入编辑：点击地图加点；拖拽移点；双击顶点删除。 */
  startEdit(points: Pt[], color: string, onChange: (pts: Pt[]) => void): void {
    this.editPts = points.map((p) => ({ ...p }));
    this.editColor = color;
    this.editOn = onChange;
    this.redrawEdit();
    this.map.getContainer().classList.add("editing");
  }
  stopEdit(): void {
    this.editOn = undefined;
    this.editPts = [];
    this.editLayer.clearLayers();
    this.map.getContainer().classList.remove("editing");
  }
  setEditPoints(points: Pt[]): void {
    this.editPts = points.map((p) => ({ ...p }));
    this.redrawEdit();
    this.editOn?.(this.editPts.slice());
  }
  getEditPoints(): Pt[] {
    return this.editPts.map((p) => ({ ...p }));
  }
  private redrawEdit(): void {
    this.editLayer.clearLayers();
    if (this.editPts.length >= 2) {
      const shape = this.editPts.length >= 3 ? L.polygon(this.editPts.map(ll), { color: this.editColor, weight: 3, fillOpacity: 0.2, interactive: false }) : L.polyline(this.editPts.map(ll), { color: this.editColor, weight: 3, interactive: false });
      shape.addTo(this.editLayer);
    }
    this.editPts.forEach((p, i) => {
      const icon = L.divIcon({ className: "vtx", html: "", iconSize: [14, 14] });
      const m = L.marker(ll(p), { draggable: true, icon, keyboard: false });
      const tip = document.createElement("span");
      tip.textContent = String(i + 1);
      m.bindTooltip(tip, { permanent: true, direction: "top", offset: [0, -8], className: "vtx-n" });
      m.on("drag", (e) => {
        const at = (e.target as L.Marker).getLatLng();
        this.editPts[i] = { lat: round7(at.lat), lon: round7(at.lng) };
      });
      m.on("dragend", () => {
        this.redrawEdit();
        this.editOn?.(this.editPts.slice());
      });
      m.on("dblclick", (e) => {
        L.DomEvent.stopPropagation(e);
        this.editPts.splice(i, 1);
        this.redrawEdit();
        this.editOn?.(this.editPts.slice());
      });
      m.on("click", (e) => L.DomEvent.stopPropagation(e));
      m.addTo(this.editLayer);
    });
  }

  /** 冲突对比叠加：mine 红色虚线，theirs 蓝色实线。 */
  setCompare(mine: Pt[] | null, theirs: Pt[] | null): void {
    this.extra.clearLayers();
    const all: L.LatLngTuple[] = [];
    if (theirs && theirs.length >= 3) {
      L.polygon(theirs.map(ll), { color: "#2563eb", weight: 3, fillOpacity: 0.15 }).addTo(this.extra);
      all.push(...theirs.map(ll));
    }
    if (mine && mine.length >= 3) {
      L.polygon(mine.map(ll), { color: "#dc2626", weight: 3, dashArray: "8 6", fillOpacity: 0.1 }).addTo(this.extra);
      all.push(...mine.map(ll));
    }
    if (all.length) this.map.fitBounds(L.latLngBounds(all), { padding: [30, 30], maxZoom: 18 });
  }

  fit(list: FenceShape[], pos?: Pt | null): void {
    const pts: L.LatLngTuple[] = [];
    for (const f of list) pts.push(...f.points.map(ll));
    if (pos) pts.push(ll(pos));
    if (pts.length) this.map.fitBounds(L.latLngBounds(pts), { padding: [30, 30], maxZoom: 17 });
  }
  fitPoints(pts: Pt[]): void {
    if (pts.length) this.map.fitBounds(L.latLngBounds(pts.map(ll)), { padding: [30, 30], maxZoom: 18 });
  }
}

const round7 = (x: number): number => Math.round(x * 1e7) / 1e7;
