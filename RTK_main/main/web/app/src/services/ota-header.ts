// ESP-IDF 镜像头预检，偏移与 V1 及固件契约一致。
export const OTA_HEADER_BYTES = 288;
const IMAGE_MAGIC = 0xe9;
const APP_DESC_MAGIC = 0xabcd5432;

/** Reads a C string field without crossing its declared width. */
function cBytes(bytes: Uint8Array, start: number, size: number): Uint8Array {
    const field = bytes.subarray(start, start + size);
    const nul = field.indexOf(0);
    return nul === -1 ? field : field.subarray(0, nul);
}

/** Decodes UTF-8 using maximal valid prefixes and preserves a leading BOM. */
export function decodeUtf8(bytes: Uint8Array): string {
    let result = "";
    for (let index = 0; index < bytes.length;) {
        const first = bytes[index]!;
        if (first < 0x80) {
            result += String.fromCharCode(first);
            index++;
            continue;
        }
        const width = first >= 0xc2 && first <= 0xdf ? 2 :
            first >= 0xe0 && first <= 0xef ? 3 : first >= 0xf0 && first <= 0xf4 ? 4 : 0;
        let used = 1;
        let point = first & (0x7f >> width);
        for (; used < width && index + used < bytes.length; used++) {
            const next = bytes[index + used]!;
            const min = used === 1 && first === 0xe0 ? 0xa0 : used === 1 && first === 0xf0 ? 0x90 : 0x80;
            const max = used === 1 && first === 0xed ? 0x9f : used === 1 && first === 0xf4 ? 0x8f : 0xbf;
            if (next < min || next > max) break;
            point = (point << 6) | (next & 0x3f);
        }
        result += used === width ? String.fromCodePoint(point) : "\ufffd";
        index += used;
    }
    return result;
}

/** Reads the version and raw project bytes from a valid ESP-IDF image header. */
export function parseOtaHeader(buffer: ArrayBuffer): { version: string; projectBytes: Uint8Array } | undefined {
    if (buffer.byteLength < OTA_HEADER_BYTES) return undefined;
    const bytes = new Uint8Array(buffer);
    if (bytes[0] !== IMAGE_MAGIC || new DataView(buffer).getUint32(32, true) !== APP_DESC_MAGIC) return undefined;
    return { version: decodeUtf8(cBytes(bytes, 48, 32)), projectBytes: cBytes(bytes, 80, 32) };
}
