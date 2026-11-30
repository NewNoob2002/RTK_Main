// WGS84 坐标换算。LLH 高度为椭球高，角度单位为度。
const SEMI_MAJOR_M = 6378137;
const FLATTENING = 1 / 298.257223563;
const ECCENTRICITY_SQUARED = FLATTENING * (2 - FLATTENING);
const RAD = Math.PI / 180;

export type Llh = Readonly<{ latDeg: number; lonDeg: number; heightM: number }>;
export type Ecef = Readonly<{ x: number; y: number; z: number }>;
export type Enu = Readonly<{ east: number; north: number; up: number }>;

/** Converts geodetic latitude, longitude and ellipsoidal height to ECEF meters. */
export function llhToEcef({ latDeg, lonDeg, heightM }: Llh): Ecef {
    const lat = latDeg * RAD;
    const lon = lonDeg * RAD;
    const sinLat = Math.sin(lat);
    const radius = SEMI_MAJOR_M / Math.sqrt(1 - ECCENTRICITY_SQUARED * sinLat * sinLat);
    const horizontal = (radius + heightM) * Math.cos(lat);
    return {
        x: horizontal * Math.cos(lon),
        y: horizontal * Math.sin(lon),
        z: (radius * (1 - ECCENTRICITY_SQUARED) + heightM) * sinLat,
    };
}

/** Projects an ECEF point into a local east/north/up frame. */
export function ecefToEnu(point: Ecef, origin: Llh): Enu {
    const center = llhToEcef(origin);
    const dx = point.x - center.x;
    const dy = point.y - center.y;
    const dz = point.z - center.z;
    const lat = origin.latDeg * RAD;
    const lon = origin.lonDeg * RAD;
    const radial = Math.cos(lon) * dx + Math.sin(lon) * dy;
    return {
        east: -Math.sin(lon) * dx + Math.cos(lon) * dy,
        north: -Math.sin(lat) * radial + Math.cos(lat) * dz,
        up: Math.cos(lat) * radial + Math.sin(lat) * dz,
    };
}
