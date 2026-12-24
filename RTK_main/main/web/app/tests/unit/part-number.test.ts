import { expect, it } from "vitest";
import { PN_DIGITS, PN_FIELDS, pnCode, pnPosition, pnText, withPnCode } from "../../src/i18n/part-number";

it("covers all thirteen digits once and in order", () => {
    let next = 0;
    for (const field of PN_FIELDS) {
        expect(field.start).toBe(next);
        next += field.length;
        expect(Object.keys(field.codes).every((code) => code.length === field.length)).toBe(true);
    }
    expect(next).toBe(PN_DIGITS);
});

it("decodes the example of the coding rule document", () => {
    const pn = "1221160211131";
    const names = PN_FIELDS.map((field) => pnText("zh", field.codes[pnCode(pn, field)]!));
    expect(names).toEqual(["测地型接收机", "RTK 一体机", "UM980", "X1", "倾斜测量（菲曼）", "通用收发一体电台",
        "EC600", "Wi-Fi+蓝牙", "LED"]);
});

it("builds a PN digit by digit and keeps missing digits visible", () => {
    let pn = withPnCode("", PN_FIELDS[3]!, "03");
    expect(pn).toBe("______03_____");
    expect(pnCode(pn, PN_FIELDS[0]!)).toBe("");
    for (const [index, code] of ["12", "21", "16", "03", "0", "0", "1", "3", "2"].entries()) {
        pn = withPnCode(pn, PN_FIELDS[index]!, code);
    }
    expect(pn).toBe("1221160300132");
});

it("names one-based positions", () => {
    expect(pnPosition("zh", PN_FIELDS[0]!)).toBe("第 1–2 位");
    expect(pnPosition("en", PN_FIELDS[8]!)).toBe("digit 13");
});
