import { quantize, type PointView } from "../../protocol/record.js";

const DECIMAL = /^[+-]?(?:\d+(?:\.\d*)?|\.\d+)(?:[eE][+-]?\d+)?$/;

export function parsePoint(latText: string, lonText: string): PointView | null {
  const lat = latText.trim();
  const lon = lonText.trim();
  if (!DECIMAL.test(lat) || !DECIMAL.test(lon)) return null;
  const point = { lat: Number(lat), lon: Number(lon) };
  return pointInRange(point) ? point : null;
}

function pointInRange({ lat, lon }: PointView): boolean {
  return Math.abs(lat) <= 90 && Math.abs(lon) <= 180;
}

export function pointListError(points: readonly PointView[], maxPoints: number): string {
  if (points.length > maxPoints) return `最多允许 ${maxPoints} 个顶点`;
  if (points.some((p) => !pointInRange(p))) return "纬度需在 −90 至 90，经度需在 −180 至 180";
  if (points.length > 1) {
    const first = points[0];
    const last = points[points.length - 1];
    if (quantize(first.lat) === quantize(last.lat) && quantize(first.lon) === quantize(last.lon)) {
      return "首尾顶点不能重合，多边形会自动闭合";
    }
  }
  return "";
}

export function parsePointLines(text: string): PointView[] {
  const points: PointView[] = [];
  for (const [i, line] of text.split(/\r\n?|\n/).entries()) {
    if (!line.trim()) continue;
    const [lat, lon, ...extra] = line.split(",");
    const point = lon !== undefined && !extra.length ? parsePoint(lat, lon) : null;
    if (!point) throw new Error(`第 ${i + 1} 行需填写有效的 lat,lon（纬度 −90 至 90，经度 −180 至 180）`);
    points.push(point);
  }
  if (!points.length) throw new Error("请输入至少一行 lat,lon");
  return points;
}
