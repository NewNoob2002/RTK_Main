// MQTT TLS 预留接口：从配置生成 mqtt.js 的 TLS 选项。最低协议固定为 TLS 1.2，禁止降级。
// 仅 mqtts:// / wss:// 使用；证书与私钥内容只读文件，不入日志。
import { readFileSync } from "node:fs";
import type { Config } from "./config.js";

export interface MqttTlsFields {
  minVersion: "TLSv1.2";
  rejectUnauthorized: boolean;
  ca?: Buffer;
  cert?: Buffer;
  key?: Buffer;
  servername?: string;
}

export interface MqttTlsOptions extends MqttTlsFields {
  /** wss:// 路径下 mqtt.js 不会转发顶层 minVersion/servername，须同步写入 wsOptions。 */
  wsOptions?: MqttTlsFields;
}

/** 判断 MQTT URL 是否启用 TLS（mqtts:// 或 wss://）。 */
export function isMqttTlsUrl(url: string): boolean {
  return /^(mqtts|wss):/i.test(url);
}

/** 返回 TLS 选项；非加密 URL 返回 undefined。读文件失败时抛出明确错误（启动即失败，避免静默降级）。 */
export function mqttTlsOptions(
  cfg: Pick<Config, "mqttUrl" | "mqttCaFile" | "mqttCertFile" | "mqttKeyFile" | "mqttServername" | "mqttRejectUnauthorized">,
  read: (file: string) => Buffer = readFileSync,
): MqttTlsOptions | undefined {
  if (!isMqttTlsUrl(cfg.mqttUrl)) return undefined;
  if (!!cfg.mqttCertFile !== !!cfg.mqttKeyFile) throw new Error("MQTT_CERT_FILE 与 MQTT_KEY_FILE 必须同时配置（双向认证）");
  const fields: MqttTlsFields = {
    minVersion: "TLSv1.2",
    rejectUnauthorized: cfg.mqttRejectUnauthorized,
    ...(cfg.mqttCaFile ? { ca: read(cfg.mqttCaFile) } : {}),
    ...(cfg.mqttCertFile && cfg.mqttKeyFile ? { cert: read(cfg.mqttCertFile), key: read(cfg.mqttKeyFile) } : {}),
    ...(cfg.mqttServername ? { servername: cfg.mqttServername } : {}),
  };
  return /^wss:/i.test(cfg.mqttUrl) ? { ...fields, wsOptions: { ...fields } } : fields;
}
