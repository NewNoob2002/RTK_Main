import { expect, it } from "vitest";
import type { OtaInfo } from "../../src/core/http";
import { bootConfirmed, checkImage } from "../../src/services/firmware-service";

const info: OtaInfo = { project: "rtk_main", running: "v2", part: "ota_1", state: "valid", max: 4096, busy: false };

it("requires a fresh version handshake, a changed slot and valid boot state, even for an equal version", () => {
    const target = { device: "Test-Receiver", project: "rtk_main", previousPart: "ota_0", version: "v2" };
    const hello = { fw: "v2", bt_name: target.device };
    expect(bootConfirmed(target, info, hello)).toBe(true);
    expect(bootConfirmed(target, info)).toBe(false);
    expect(bootConfirmed(target, info, { ...hello, fw: "old" })).toBe(false);
    expect(bootConfirmed(target, info, { ...hello, bt_name: "Another-Receiver" })).toBe(false);
    for (const override of [
        { running: "old" }, { project: "different" }, { part: "ota_0" },
        { part: undefined }, { state: "pending_verify" }, { busy: true },
    ]) expect(bootConfirmed(target, { ...info, ...override }, hello)).toBe(false);
});

it("checks exact project bytes and bounds the version field at 32 bytes", () => {
    const header = new Uint8Array(288);
    header[0] = 0xe9;
    new DataView(header.buffer).setUint32(32, 0xabcd5432, true);
    header.fill(0x56, 48, 80);
    header.set(new TextEncoder().encode(info.project), 80);
    expect(checkImage(info, 4096, header.buffer)).toEqual({ version: "V".repeat(32) });
    expect(checkImage(info, 4097, header.buffer)).toBe("fwLarge");
    expect(checkImage(info, 288, header.buffer)).toBe("fwShort");
    expect(checkImage(info, 289, header.buffer.slice(0, 287))).toBe("fwShort");
    expect(checkImage({ ...info, project: "\ufeffrtk_main" }, 4096, header.buffer)).toBe("fwWrongProject");
    expect(checkImage({ ...info, project: "\ud800" }, 4096, header.buffer)).toBe("fwWrongProject");
    new DataView(header.buffer).setUint32(32, 0, true);
    expect(checkImage(info, 4096, header.buffer)).toBe("fwBadFile");
});
