import { describe, expect, it } from "vitest";
import { parsePoint, parsePointLines, pointListError } from "../src/coordinates.js";

describe("围栏坐标输入", () => {
  it("接受两极、经度边界及带空格的小数，保留输入精度", () => {
    expect(parsePoint(" -90 ", " +180 ")).toEqual({ lat: -90, lon: 180 });
    expect(parsePoint("90", "-180")).toEqual({ lat: 90, lon: -180 });
    expect(parsePoint(".123456789", "-1e-7")).toEqual({ lat: 0.123456789, lon: -1e-7 });
  });

  it.each([["", "1"], ["1", " "], ["NaN", "0"], ["0", "Infinity"], ["0x10", "0"], ["90.00000001", "0"], ["0", "-180.00000001"]])(
    "拒绝无效坐标 (%s,%s)", (lat, lon) => expect(parsePoint(lat, lon)).toBeNull(),
  );

  it("按原顺序读取多行坐标并在失败时报告来源行号", () => {
    expect(parsePointLines(" 31, 121\r\n\r\n31.1,121.1\n")).toEqual([
      { lat: 31, lon: 121 }, { lat: 31.1, lon: 121.1 },
    ]);
    expect(() => parsePointLines("31,121\n\n31,121,0")).toThrow("第 3 行");
    expect(() => parsePointLines("31,121\n31")).toThrow("第 2 行");
    expect(() => parsePointLines(" \n")).toThrow("至少一行");
  });

  it("检查追加后的总点数与坐标范围", () => {
    const points = parsePointLines("31,121\n32,122\n33,123");
    expect(pointListError(points, 3)).toBe("");
    expect(pointListError(points, 2)).toContain("最多允许 2");
    expect(pointListError([...points, { lat: 91, lon: 0 }], 4)).toContain("纬度");
  });

  it("按协议量化识别重复闭合点，负半值远离零取整", () => {
    const points = [{ lat: -0.00000005, lon: 121 }, { lat: 31, lon: 122 }];
    expect(pointListError([...points, { lat: -0.0000001, lon: 121 }], 3)).toContain("首尾");
    expect(pointListError([...points, { lat: 0, lon: 121 }], 3)).toBe("");
    expect(pointListError(points.slice(0, 1), 3)).toBe("");
  });
});
