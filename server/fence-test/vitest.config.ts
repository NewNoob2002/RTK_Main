import { defineConfig } from "vitest/config";

export default defineConfig({
  test: {
    include: ["protocol/test/**/*.test.ts", "sim/test/**/*.test.ts", "conformance/test/**/*.test.ts", "src/test/**/*.test.ts", "web/test/**/*.test.ts"],
    testTimeout: 30000,
    hookTimeout: 30000,
    pool: "forks",
    coverage: { provider: "v8", include: ["protocol/*.ts"] },
  },
});
