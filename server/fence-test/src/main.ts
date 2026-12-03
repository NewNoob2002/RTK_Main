// fence-svc 入口：读取 .env → 启动。SIGINT/SIGTERM 优雅退出。
import { startApp } from "./app.js";
import { loadConfig, loadDotEnv } from "./config.js";

loadDotEnv();
const cfg = loadConfig();
const app = await startApp(cfg);
let closing = false;
const shutdown = (sig: string): void => {
  if (closing) return;
  closing = true;
  console.log(`收到 ${sig}，正在退出…`);
  app.close().then(
    () => process.exit(0),
    () => process.exit(1),
  );
  setTimeout(() => process.exit(1), 5000).unref();
};
process.on("SIGINT", () => shutdown("SIGINT"));
process.on("SIGTERM", () => shutdown("SIGTERM"));
