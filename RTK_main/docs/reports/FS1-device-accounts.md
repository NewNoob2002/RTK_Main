# FS1 实施报告
分支：`feat/fence-device-accounts`；基线：`main@f1d00d87`

## 改动
- 新增 `server/fence-test/accounts/`：与 broker 同机的设备账户服务及 systemd 单元。
- fence-svc 新增 `/api/accounts*`；网页可单台或批量创建 MQTT 账户、重置、删除，一次性显示密码，导出 CSV，下载 CA。
- `mqtt-self-hosting/examples/add-device.sh` 拒绝 ACL 中有 `user` 段的后端账户名。此前误用 `fence-svc` 会覆盖网页自身的 MQTT 密码。

## 验证
| 项 | 结果 | 证据 |
| --- | --- | --- |
| 主机门禁 `run_gates.sh --skip-idf --prefix fs1` | 47 PASS，1 FAIL | `G2-webui` 因新 worktree 未装 npm 依赖失败；`npm ci` 后该项各步骤逐一复跑均 PASS |
| G2-fence-test | PASS，342 项 | 含新增 `accounts.test.ts` 23 项 |
| Playwright e2e（不在门禁内） | PASS，24/24 | 新增“批量创建设备账户”步骤 |
| 临时 mosquitto 2.1.4 | PASS | 重置后旧密码失效，已连接的旧会话立即断开；删除后拒绝登录 |
| 测试 VPS 验收（2026-12-24） | PASS | 经网页 API 创建临时账户并以 TLS 登录 8883，重置、删除后旧密码均被拒；临时账户已删 |
| G3/G5b/G7x IDF 门禁 | NOT_RUN | 未改固件 |
| CI | PASS | PR #36，合入 `7be29105` |
| 实体设备填入网页生成的密码 | NOT_RUN | 待用户试用 |

## 白名单与预算变更
无

## 文档影响
已更新 `server/fence-test/README.md`、`.env.example`。协议、Schema 与交接包接口无变化。

## 未完成与风险
- 仅用于测试与中试，ThingsBoard 的设备账户不受影响。
- 不要在网页操作的同时运行 `add-device.sh`：两者没有共用文件锁，后写入者可能覆盖前者。
