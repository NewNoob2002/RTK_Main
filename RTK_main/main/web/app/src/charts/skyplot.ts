// 天空图以北为上，方位角顺时针递增。
/** Projects one valid above-horizon observation into plot coordinates. */
export function projectSky(elevationDeg: number, azimuthDeg: number, radius: number):
    { x: number; y: number } | undefined {
    if (!Number.isFinite(elevationDeg) || elevationDeg < 0 || elevationDeg > 90 ||
        !Number.isFinite(azimuthDeg) || azimuthDeg < 0 || azimuthDeg > 360 ||
        !Number.isFinite(radius) || radius < 0) return undefined;
    const distance = radius * (90 - elevationDeg) / 90;
    const angle = azimuthDeg * Math.PI / 180;
    return { x: distance * Math.sin(angle), y: -distance * Math.cos(angle) };
}
