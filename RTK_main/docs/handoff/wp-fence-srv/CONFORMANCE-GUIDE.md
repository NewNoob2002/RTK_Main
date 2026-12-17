# MQTT 围栏一致性测试

## 1. Spec 自检

在交接包解包根目录按 [README](README.md) 校验冻结文件，然后用带 `jsonschema>=4.18` 和 `referencing` 的 Python 3.10+ 执行。

```sh
python3 -I RTK_main/tools/mqtt_spec_check/check_spec.py
```

使用 `uv` 的隔离环境也可执行 `uv run --with 'jsonschema>=4.18' --with referencing python3 -I RTK_main/tools/mqtt_spec_check/check_spec.py`。预期 **8** 组 `PASS`，覆盖 6 份 Draft-07 Schema（基础 3 份 + `ca3.json` + `v1_1.json` + `cfg.json`）及引用、3 条有效记录与 6 个反例、JSON 往返和 CRC（含 Nav `0x61`）、255 点线格式上限、12 个基础操作的 37 个向量及分页重组、18 个事件/在线状态/兼容向量、10 个 CA3 向量、25 个 v1.1 向量及 34 个 G6 `cfg.*` 向量。`request_valid:true` 的请求可以因版本、存储或其他业务条件失败，按向量的预期应答判定。

JSON Schema 通过后，仍须检查严格 UTF-8、重复键、整数词法、实际 payload 字节数、CRC、动态 caps 和跨包状态。静态自检不连接 broker，联调使用下列双向工具。

## 2. 准备独立运行包

可选的 conformance 运行包使用 Node.js 22.13+。测试方从同一 S3 提交构建工具，在内部仓库的 `server/fence-test/` 执行 `npm ci` 和 `npm run build:server`，按原相对路径收集以下运行文件。

```text
package.json
package-lock.json
dist/conformance/*.js
dist/protocol/*.js
dist/sim/{device,fleet,mqttSim}.js
dist/src/redact.js
```

`dist/src/redact.js` 是 CLI 共用的凭证打码模块。文件清单即独立运行包的范围，服务实现、前端、配置、源码映射和凭证均留在内部仓库。收件方在运行包根目录执行 `npm ci --omit=dev`，用 `node dist/conformance/cli.js --help` 核对参数。以下命令假定已将 `FENCE_SPEC_DIR` 指向交接包内 `RTK_main/docs/protocol/mqtt` 的绝对路径（其下含 `schema/`、`vectors/`）。也可使用 `--spec-dir` 显式指定。

测试用隔离 broker、独立 SN 和测试凭证。TLS 使用部署认可的 CA，Node 进程启动前可通过 `NODE_EXTRA_CA_CERTS` 指定 PEM 文件。账号口令通过环境配置注入，报告共享前核查打码。

## 3. 测服务器（工具扮演设备）

在环境中设置 `MQTT_URL`、工具扮演设备的 `MQTT_USERNAME`/`MQTT_PASSWORD`、被测平台的 `FENCE_SERVER_URL`/`FENCE_USER`/`FENCE_PASSWORD`。被测平台和 CLI 必须连到同一 broker。带 `--sn` 时为模拟器预分配该测试 SN 的 ACL，省略时工具分配随机测试 SN。运行会写入并尝试清理被测平台上的这个测试 SN。

```sh
node dist/conformance/cli.js server --sn S3TEST01 --slow \
  --json server-conformance.json --text server-conformance.txt
```

当前 `server` 驱动经 fence-svc 的测试 REST 接口触发操作，并观测设备收到的 MQTT 请求。公司平台可为测试提供等价适配层，或按用例手动驱动公司平台的 API/UI 并保留 MQTT 抓取与最终状态。fence-svc 的登录、HTTP 路径和响应体是测试驱动约定，线上协议是冻结的 MQTT 规范。

参考驱动应通过 **12/12** 项（含 `--slow` 的应答丢失后原 ID 重试）。验收涵盖鉴权、上线对账、请求结构与 ID、CRUD 和版本前提、`code=9` 不覆盖设备、事件触发重读、批量事务、档案修订、畸形消息处理和 LWT 离线后排队。平台另验证 5 分钟到期和原前提失效均使待发项停止下发，以及跨页不一致能触发重读。

## 4. 测设备（工具扮演服务器）

在环境中设置 `MQTT_URL`、有权向设备发布请求的 `MQTT_USERNAME`/`MQTT_PASSWORD`。测试期间由 CLI 独占该 SN 的服务器写入权。先跑读取及预期无副作用的反例。

```sh
node dist/conformance/cli.js device --sn S3TEST01 \
  --json device-readonly.json --text device-readonly.txt
```

全量验收使用可写的测试设备或模拟器。预置至少两个空槽与一个已占用槽，建议在最先被读取的占用槽放 40 点记录以覆盖 P2 分页。运行前备份围栏及档案，停掉其他写入方。`--write` 会写槽、提交批量事务并改动档案，清理会尝试移除测试记录并恢复档案内容。成功测试和清理仍会推进设备版本。

```sh
node dist/conformance/cli.js device --sn S3TEST01 --write --slow \
  --json device-conformance.json --text device-conformance.txt
```

具备完整能力和测试前置数据时预期 **31/31** 项通过，包括 caps、版本、CRC、分页和反例、同 ID 幂等、批量提交/中止/计数/冲突/60 s 无进展超时、档案改写/冲突及清理。清理后回读确认测试槽为空、原有记录和档案值符合预期。N3a 等旧设备按宣告能力及兼容场景验收。

## 5. 判定与留档

- 归档 JSON、文本报告、固件/平台版本和 broker 配置版本。CLI 报表标题 `S0 v1.0` 沿用线路版本，验收所用规范精确到文档 v1.0.1 及冻结散列。
- 退出码 0 表示无 `FAIL`，存在 `FAIL` 时为 1。结合 `summary.total/passed/fail/skip` 和每个用例 ID 判定，必测项须全部 `PASS`。`--only <regex>` 会直接过滤其他用例，仅用于定位。只读运行、未加 `--slow`、缺测试槽或未宣告能力会跳过部分用例，报告应给出原因与补测安排。
- 生产接入另验证实际 broker 的 TLS 1.2、证书 SAN、跨 SN ACL 隔离、非保留请求、目标 caps 及实机边界事件。已跑的 HIL 范围和待测项见 [KNOWN-LIMITATIONS.md](KNOWN-LIMITATIONS.md)。
