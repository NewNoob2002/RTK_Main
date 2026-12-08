import type { Publisher } from "../protocol/session.js";
import type { Logger } from "./log.js";

export interface TransportCallbacks {
  log: Logger;
  // 传输适配为现有 S0 主题和载荷，供会话、设备管理和流水统一处理。
  onMessage: (topic: string, payload: Buffer, qos: 0 | 1 | 2, retain: boolean) => void;
  onState: (connected: boolean) => void;
}

export interface Transport extends Publisher {
  readonly connected: boolean;
  start(): void;
  stop(): Promise<void>;
}
