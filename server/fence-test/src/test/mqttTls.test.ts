import { describe, expect, it } from "vitest";
import { loadConfig, publicConfig } from "../config.js";
import { isMqttTlsUrl, mqttTlsOptions } from "../mqttTls.js";

const base = { mqttUrl: "mqtts://broker.example:8883", mqttRejectUnauthorized: true } as const;
const read = (f: string): Buffer => Buffer.from(`file:${f}`);

describe("mqttTlsOptions", () => {
  it("明文 URL 不产生 TLS 选项", () => {
    expect(isMqttTlsUrl("mqtt://127.0.0.1:1883")).toBe(false);
    expect(isMqttTlsUrl("ws://127.0.0.1:8083/mqtt")).toBe(false);
    expect(mqttTlsOptions({ ...base, mqttUrl: "mqtt://127.0.0.1:1883" }, read)).toBeUndefined();
  });

  it("mqtts 固定最低 TLS 1.2 且默认校验证书", () => {
    const o = mqttTlsOptions(base, read);
    expect(o).toEqual({ minVersion: "TLSv1.2", rejectUnauthorized: true });
    expect(o?.wsOptions).toBeUndefined();
  });

  it("读取 CA、客户端证书/私钥与服务器名", () => {
    const o = mqttTlsOptions(
      { ...base, mqttCaFile: "ca.crt", mqttCertFile: "c.crt", mqttKeyFile: "c.key", mqttServername: "1.2.3.4" },
      read,
    );
    expect(o?.ca?.toString()).toBe("file:ca.crt");
    expect(o?.cert?.toString()).toBe("file:c.crt");
    expect(o?.key?.toString()).toBe("file:c.key");
    expect(o?.servername).toBe("1.2.3.4");
    expect(o?.wsOptions).toBeUndefined();
  });

  it("wss 同时写入 wsOptions，确保 minVersion 与 servername 透传给 ws", () => {
    const o = mqttTlsOptions(
      {
        mqttUrl: "wss://broker.example:8084/mqtt",
        mqttCaFile: "ca.crt",
        mqttCertFile: "c.crt",
        mqttKeyFile: "c.key",
        mqttServername: "broker.internal",
        mqttRejectUnauthorized: true,
      },
      read,
    );
    expect(o?.minVersion).toBe("TLSv1.2");
    expect(o?.wsOptions).toEqual({
      minVersion: "TLSv1.2",
      rejectUnauthorized: true,
      ca: Buffer.from("file:ca.crt"),
      cert: Buffer.from("file:c.crt"),
      key: Buffer.from("file:c.key"),
      servername: "broker.internal",
    });
  });

  it("证书与私钥必须成对配置（缺其一均抛出明确错误）", () => {
    expect(() => mqttTlsOptions({ ...base, mqttCertFile: "c.crt" }, read)).toThrow(/同时配置/);
    expect(() => mqttTlsOptions({ ...base, mqttKeyFile: "c.key" }, read)).toThrow(/同时配置/);
  });

  it("读取证书文件失败时立即抛错，不静默降级", () => {
    const missing = (): Buffer => {
      throw new Error("ENOENT: missing ca");
    };
    expect(() => mqttTlsOptions({ ...base, mqttCaFile: "/nope/ca.pem" }, missing)).toThrow(/ENOENT/);
  });
});

describe("config TLS 环境变量与脱敏回显", () => {
  it("解析 TLS 环境变量且不在 publicConfig 暴露私钥路径", () => {
    const cfg = loadConfig({
      MQTT_URL: "mqtts://34.150.68.236:8883",
      MQTT_CA_FILE: "/certs/ca.pem",
      MQTT_CERT_FILE: "/certs/client.crt",
      MQTT_KEY_FILE: "/certs/client.key",
      MQTT_TLS_SERVERNAME: "34.150.68.236",
      MQTT_TLS_REJECT_UNAUTHORIZED: "false",
    });
    expect(cfg.mqttCaFile).toBe("/certs/ca.pem");
    expect(cfg.mqttCertFile).toBe("/certs/client.crt");
    expect(cfg.mqttKeyFile).toBe("/certs/client.key");
    expect(cfg.mqttServername).toBe("34.150.68.236");
    expect(cfg.mqttRejectUnauthorized).toBe(false);

    const pub = publicConfig(cfg);
    expect(pub.mqttTls).toEqual({
      enabled: true,
      caFile: "/certs/ca.pem",
      clientCert: true,
      servername: "34.150.68.236",
      rejectUnauthorized: false,
      minVersion: "TLSv1.2",
    });
    expect(JSON.stringify(pub)).not.toContain("client.key");
  });

  it("明文 mqtt:// 在 publicConfig 中标记 mqttTls.enabled=false 且默认 rejectUnauthorized=true", () => {
    const cfg = loadConfig({ MQTT_URL: "mqtt://127.0.0.1:1883" });
    expect(cfg.mqttRejectUnauthorized).toBe(true);
    expect(publicConfig(cfg).mqttTls).toEqual({
      enabled: false,
      caFile: null,
      clientCert: false,
      servername: null,
      rejectUnauthorized: true,
      minVersion: "TLSv1.2",
    });
  });
});
