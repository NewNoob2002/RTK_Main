// NMEA GGA 解析：只取位置与定位质量；校验和不符返回 null。
export interface Gga {
  lat: number;
  lon: number;
  quality: number;
  sats?: number;
  hdop?: number;
  alt?: number;
  utc?: string;
}
export const FIX_NAME: Record<number, string> = { 0: "none", 1: "single", 2: "dgps", 4: "fixed", 5: "float" };

export function parseGga(s: string): Gga | null {
  const m = /^\$([A-Z]{2}GGA,[^*]*)\*([0-9A-Fa-f]{2})$/.exec(s.trim());
  if (!m) return null;
  let x = 0;
  for (const ch of m[1]) x ^= ch.charCodeAt(0);
  if (x !== parseInt(m[2], 16)) return null;
  const f = m[1].split(",");
  const coord = (v: string, hemi: string, degLen: number): number | null => {
    if (!v || v.length < degLen + 2) return null;
    const d = Number(v.slice(0, degLen));
    const min = Number(v.slice(degLen));
    if (!Number.isFinite(d) || !Number.isFinite(min) || min >= 60) return null;
    const val = d + min / 60;
    return hemi === "S" || hemi === "W" ? -val : val;
  };
  const lat = coord(f[2], f[3], 2);
  const lon = coord(f[4], f[5], 3);
  const quality = Number(f[6]);
  if (lat === null || lon === null || !Number.isInteger(quality) || Math.abs(lat) > 90 || Math.abs(lon) > 180) return null;
  const n = (v: string): number | undefined => (v !== "" && Number.isFinite(Number(v)) ? Number(v) : undefined);
  return { lat, lon, quality, sats: n(f[7]), hdop: n(f[8]), alt: n(f[9]), utc: f[1] || undefined };
}
