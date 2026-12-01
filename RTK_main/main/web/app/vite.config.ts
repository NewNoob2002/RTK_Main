import { fileURLToPath } from "node:url";
import { defineConfig } from "vitest/config";
import { en, type MessageKey } from "./src/i18n/en";
import { zh } from "./src/i18n/zh";

const target = ["es2017", "safari12", "chrome61", "firefox60"];
const mock = "http://127.0.0.1:8080";
const previewMock = "http://127.0.0.1:" + (process.env.WV2_MOCK_PORT ?? "8787");
const root = fileURLToPath(new URL(".", import.meta.url));
const check = process.env.RTK_WEB_DIST_CHECK === "1";

export default defineConfig(({ command, mode }) => {
    const gallery = mode === "gallery";
    return {
        root,
        plugins: command === "serve" || gallery ? [{
            name: "rtk-gallery-styles",
            transformIndexHtml: {
                order: "pre",
                /** Links the sample layouts only in dev and the dedicated gallery build. */
                handler: () => [{ tag: "link", attrs: { rel: "stylesheet", href: "/src/styles/gallery.css" }, injectTo: "head" }],
            },
        }] : [],
        cacheDir: fileURLToPath(new URL("../../../builds/web-cache", import.meta.url)),
        base: "./",
        // Unicode 转义共享前缀，缩小内嵌双语词典的 gzip 体积。
        esbuild: { charset: "ascii" },
        server: {
            host: "127.0.0.1",
            proxy: { "/ws": { target: mock, ws: true }, "/ota": mock },
        },
        preview: { host: "127.0.0.1", proxy: { "/ws": { target: previewMock, ws: true }, "/ota": previewMock } },
        define: gallery ? { "import.meta.env.DEV": "true" } : command === "build" ? {
            RTK_INLINE_ZH: "true",
            RTK_ZH_VALUES: JSON.stringify((Object.keys(en) as MessageKey[]).map((key) => zh[key]).join("\0")),
        } : undefined,
        build: {
            target,
            cssTarget: target,
            outDir: fileURLToPath(new URL(gallery ? "../../../builds/web-gallery" :
                check ? "../../../builds/web-dist-check" : "../../../builds/web-dist", import.meta.url)),
            emptyOutDir: !check,
            sourcemap: false,
            cssCodeSplit: false,
            modulePreload: false,
            rollupOptions: {
                output: {
                    format: "iife",
                    inlineDynamicImports: true,
                    entryFileNames: "app.js",
                    assetFileNames: "app[extname]",
                },
            },
        },
        test: {
            include: ["tests/unit/**/*.test.ts", "tests/integration/**/*.test.ts"],
            environment: "node",
        },
    };
});
