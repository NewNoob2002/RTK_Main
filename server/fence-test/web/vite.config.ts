import { defineConfig } from "vite";
import path from "node:path";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
// 开发：vite 开发服务器把 /api 与 /ws 代理到本机 fence-svc（默认 8080）。
const target = process.env.DEV_API ?? "http://127.0.0.1:8080";
export default defineConfig({
  root: here,
  base: "/",
  build: { outDir: path.join(here, "dist"), emptyOutDir: true, sourcemap: false, target: "es2022" },
  server: { port: 5173, proxy: { "/api": target, "/ws": { target, ws: true } } },
});
