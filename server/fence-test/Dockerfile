# fence-svc 镜像。构建上下文必须是仓库根目录（需要拷入 MQTT Schema 与向量）：
#   docker build -f server/fence-test/Dockerfile -t fence-svc .
# 运行时使用 Node 内置 node:sqlite，无需编译原生依赖。
FROM node:24-alpine AS build
WORKDIR /build
COPY server/fence-test/package.json server/fence-test/package-lock.json ./
RUN npm ci
COPY server/fence-test/ ./
RUN npm run build:server && npm run build:web && npm prune --omit=dev

FROM node:24-alpine
ENV NODE_ENV=production \
    HOST=0.0.0.0 \
    PORT=8080 \
    DB_PATH=/data/fence.sqlite \
    WEB_DIR=/app/web/dist \
    FENCE_SPEC_DIR=/app/spec
WORKDIR /app
COPY --from=build /build/node_modules ./node_modules
COPY --from=build /build/dist ./dist
COPY --from=build /build/web/dist ./web/dist
COPY --from=build /build/package.json ./package.json
# S0、CA3 与 v1.1 Schema/向量（只读拷贝，运行时直接加载）
COPY RTK_main/docs/protocol/mqtt /app/spec
RUN mkdir -p /data && chown node:node /data
USER node
VOLUME ["/data"]
EXPOSE 8080
HEALTHCHECK --interval=15s --timeout=3s --start-period=10s \
  CMD node -e "fetch('http://127.0.0.1:'+(process.env.PORT||8080)+'/healthz').then(r=>process.exit(r.ok?0:1),()=>process.exit(1))"
CMD ["node", "dist/src/main.js"]
