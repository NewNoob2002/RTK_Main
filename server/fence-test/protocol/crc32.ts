// CRC-32/IEEE（反射多项式 0xEDB88320，初值与终值异或 0xFFFFFFFF），等价于 zlib.crc32。
const TABLE = (() => {
  const t = new Uint32Array(256);
  for (let n = 0; n < 256; n++) {
    let c = n;
    for (let k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1;
    t[n] = c >>> 0;
  }
  return t;
})();

/** 计算字节序列的 CRC32，返回无符号 32 位整数。 */
export function crc32(raw: Uint8Array): number {
  let crc = 0xffffffff;
  for (let i = 0; i < raw.length; i++) crc = TABLE[(crc ^ raw[i]) & 0xff] ^ (crc >>> 8);
  return (crc ^ 0xffffffff) >>> 0;
}
